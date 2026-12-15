#include "objc_lsp_type.h"

#include "objc_lsp_stream.h"

static ObjcType none(void) {
    return (ObjcType){0};
}

ObjcType objc_type_from_spelling(StrView spelling) {
    ObjcType type = {.spelling = str_from(spelling)};
    const StrView name = objc_type_name(spelling);
    if (!sv_eq_cstr(name, "instancetype") && !sv_eq_cstr(name, "void") &&
        !sv_eq_cstr(name, "id") && !sv_eq_cstr(name, "__auto_type"))
        type.class_name = str_from(name);
    return type;
}

void objc_type_free(ObjcType *type) {
    str_free(&type->class_name);
    str_free(&type->spelling);
    type->is_class = false;
}

static ObjcType pointer_type(StrView element) {
    Str spelling = str_from(element);
    str_append_cstr(&spelling, " *");
    ObjcType type = objc_type_from_spelling(str_view(&spelling));
    str_free(&spelling);
    return type;
}

ObjcType objc_type_result(StrView spelling, StrView container, const ObjcType *receiver) {
    const StrView name = objc_type_name(spelling);
    if (sv_eq_cstr(name, "instancetype")) {
        const StrView cls = receiver->class_name.len ? str_view(&receiver->class_name) : container;
        ObjcType type = {.class_name = str_from(cls), .spelling = str_from(cls)};
        str_append_cstr(&type.spelling, " *");
        return type;
    }

    const StrView element = objc_element_type_name(str_view(&receiver->spelling));
    if (sv_eq_cstr(name, "ObjectType") || sv_eq_cstr(name, "KeyType"))
        return element.len ? pointer_type(element) : none();

    ObjcType type = objc_type_from_spelling(spelling);
    const size_t position = sv_find(spelling, SV_LIT("ObjectType"), 0);
    if (position != SV_NPOS && element.len) {
        str_erase(&type.spelling, position, sizeof("ObjectType") - 1);
        str_insert(&type.spelling, position, element);
        str_insert(&type.spelling, position + element.len, SV_LIT(" *"));
    }
    return type;
}

static ObjcTokenKind kind_at(ObjcExpr expr, int index) {
    return expr.lex->tokens.items[expr.lex->significant.items[index]].kind;
}

static Str selector_at(ObjcExpr expr, int receiver_end, int close) {
    ObjcSelectorParts parts = objc_selector_parts(expr, receiver_end, close);
    Str out = STR_INIT;
    const bool keywords = parts.len > 1 || (parts.len && objc_expr_token_is(expr, parts.items[0] + 1, ":"));
    for (size_t i = 0; i < parts.len; ++i) {
        const int index = parts.items[i];
        if (kind_at(expr, index) == OBJC_TOKEN_IDENT) str_append(&out, objc_expr_token_text(expr, index));
        if (keywords) str_push(&out, ':');
    }
    array_free(&parts);
    return out;
}

static bool returns_instance(StrView selector) {
    static const char *const names[] = {"alloc", "new", "init", "copy", "autorelease", "retain", "self"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        if (sv_eq_cstr(selector, names[i])) return true;
    }
    return sv_starts_with(selector, SV_LIT("initWith"));
}

static ObjcType message_type(ObjcExpr expr, ObjcTypeLookup lookup, int open, int close, int depth) {
    const int receiver_end = objc_receiver_end(expr, open + 1, close);
    if (receiver_end < open + 1) return none();
    ObjcType receiver = objc_type_of_end(expr, lookup, receiver_end, depth + 1);
    Str selector = selector_at(expr, receiver_end, close);
    const StrView name = str_view(&selector);
    if (!selector.len) {
        objc_type_free(&receiver);
        str_free(&selector);
        return none();
    }
    if (receiver.class_name.len && returns_instance(name)) {
        receiver.is_class = false;
        if (!receiver.spelling.len) {
            str_set(&receiver.spelling, str_view(&receiver.class_name));
            str_append_cstr(&receiver.spelling, " *");
        }
        str_free(&selector);
        return receiver;
    }
    if (receiver.class_name.len && sv_eq_cstr(name, "class")) {
        receiver.is_class = true;
        str_free(&selector);
        return receiver;
    }
    ObjcType result = lookup.message(lookup.context, &receiver, name);
    objc_type_free(&receiver);
    str_free(&selector);
    return result;
}

static ObjcType subscript_type(ObjcExpr expr, ObjcTypeLookup lookup, int open, int depth) {
    ObjcType base = objc_type_of_end(expr, lookup, open - 1, depth + 1);
    const StrView name = str_view(&base.class_name), spelling = str_view(&base.spelling);
    const size_t comma = sv_find_char(spelling, ',', 0);
    ObjcType result;
    if (comma != SV_NPOS && (sv_eq_cstr(name, "NSDictionary") || sv_eq_cstr(name, "NSMutableDictionary"))) {
        result = objc_type_from_spelling(sv_tail(spelling, comma + 1));
    } else {
        const StrView element = objc_element_type_name(spelling);
        result = element.len ? pointer_type(element) : none();
    }
    objc_type_free(&base);
    return result;
}

ObjcType objc_type_of_end(ObjcExpr expr, ObjcTypeLookup lookup, int end, int depth) {
    if (end < 0 || (size_t)end >= expr.lex->significant.len || depth > 24) return none();
    const StrView text = objc_expr_token_text(expr, end);
    const ObjcTokenKind kind = kind_at(expr, end);
    if (kind == OBJC_TOKEN_STRING) {
        return objc_type_from_spelling(text.ptr[0] == '@' ? SV_LIT("NSString *") : SV_LIT("const char *"));
    }
    if (kind == OBJC_TOKEN_NUMBER || kind == OBJC_TOKEN_IDENT) {
        if (objc_expr_token_is(expr, end - 1, "@")) return objc_type_from_spelling(SV_LIT("NSNumber *"));
        if (kind == OBJC_TOKEN_NUMBER) return none();

        const bool arrow = objc_expr_token_is(expr, end - 1, "->");
        if (end >= 2 && (arrow || objc_expr_token_is(expr, end - 1, "."))) {
            ObjcType base = objc_type_of_end(expr, lookup, end - 2, depth + 1);
            ObjcType result = lookup.member(lookup.context, &base, text, arrow);
            objc_type_free(&base);
            return result;
        }
        if (objc_expr_token_is(expr, end - 1, ")")) {
            const int open = objc_expr_partner(expr, end - 1);
            if (open >= 0 && objc_looks_like_type(expr, open + 1, end - 1)) {
                Str spelling = objc_token_text(expr.source, expr.lex, open + 1, end - 1);
                ObjcType result = objc_type_from_spelling(str_view(&spelling));
                str_free(&spelling);
                return result;
            }
        }
        return lookup.name(lookup.context, text, end, depth);
    }

    const int open = objc_expr_partner(expr, end);
    if (open < 0) return none();
    if (sv_eq_cstr(text, "]")) {
        if (objc_expr_token_is(expr, open - 1, "@")) return objc_type_from_spelling(SV_LIT("NSArray *"));
        if (open > 0 && (kind_at(expr, open - 1) == OBJC_TOKEN_IDENT || objc_expr_token_is(expr, open - 1, "]") ||
                         objc_expr_token_is(expr, open - 1, ")")) && !objc_is_message_start(expr, open))
            return subscript_type(expr, lookup, open, depth);
        return message_type(expr, lookup, open, end, depth);
    }
    if (sv_eq_cstr(text, "}")) {
        return open > 0 && objc_expr_token_is(expr, open - 1, "@") ?
               objc_type_from_spelling(SV_LIT("NSDictionary *")) : none();
    }
    if (sv_eq_cstr(text, ")")) {
        if (objc_expr_token_is(expr, open - 1, "@")) return objc_type_from_spelling(SV_LIT("NSNumber *"));
        if (open > 0 && kind_at(expr, open - 1) == OBJC_TOKEN_IDENT) {
            const StrView name = objc_expr_token_text(expr, open - 1);
            if (!objc_is_reserved(name)) return lookup.function(lookup.context, name);
        }
        return objc_type_of_end(expr, lookup, end - 1, depth + 1);
    }
    return none();
}

ObjcType objc_local_type(ObjcExpr expr, ObjcTypeLookup lookup, StrView spelling, int initializer, int depth) {
    const StrView base = objc_type_name(spelling);
    if (initializer >= 0 && depth < 20 &&
        (!spelling.len || sv_eq_cstr(base, "id") || sv_eq_cstr(base, "__auto_type"))) {
        int end = initializer;
        while ((size_t)end < expr.lex->significant.len && !objc_expr_token_is(expr, end, ";") &&
               !objc_expr_token_is(expr, end, ",")) {
            const int match = objc_expr_partner(expr, end);
            end = match > end ? match + 1 : end + 1;
        }
        ObjcType inferred = objc_type_of_end(expr, lookup, end - 1, depth + 1);
        if (inferred.class_name.len) return inferred;
        objc_type_free(&inferred);
    }
    return objc_type_from_spelling(spelling);
}
