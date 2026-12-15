#include "objc_lsp_decl.h"
#include <ctype.h>

#include "objc_lsp_doc.h"
#include "objc_lsp_expr.h"
#include "objc_lsp_stream.h"

static StrView raw_token(StrView source, const ObjcToken *token) {
    return sv_sub(source, token->off, token->end_off - token->off);
}

static void scan_macro(StrView source, const ObjcLex *lex, size_t index, StrView body,
                       ObjcPreprocessorVisitor visitor) {
    size_t start = 6;
    while (start < body.len && (body.ptr[start] == ' ' || body.ptr[start] == '\t')) ++start;
    size_t end = start;
    while (end < body.len && objc_ident_char((unsigned char)body.ptr[end])) ++end;
    if (end == start) return;
    const StrView name = sv_sub(body, start, end - start);
    if (sv_starts_with(name, SV_LIT("__")) || sv_ends_with(name, SV_LIT("_H")) ||
        sv_ends_with(name, SV_LIT("_H_")) || sv_ends_with(name, SV_LIT("_INCLUDED"))) return;

    Str signature = objc_collapse_whitespace(body);
    for (size_t pos = sv_find(str_view(&signature), SV_LIT("\\ "), 0); pos != SV_NPOS;
         pos = sv_find(str_view(&signature), SV_LIT("\\ "), pos)) str_erase(&signature, pos, 1);
    if (signature.len > 160) {
        str_truncate(&signature, 157);
        str_append_cstr(&signature, "...");
    }
    str_insert(&signature, 0, SV_LIT("#"));
    Str doc = objc_doc_above_token(source, lex, (int)index);
    const ObjcToken range = lex->tokens.items[index];
    const size_t offset = sv_find(raw_token(source, &range), name, 0);
    const int col = range.col + (offset == SV_NPOS ? 0 : (int)offset);
    visitor.macro(visitor.context, (ObjcMacro){name, str_view(&signature), str_view(&doc), range, col});
    str_free(&doc);
    str_free(&signature);
}

void objc_scan_preprocessor(StrView source, const ObjcLex *lex, ObjcPreprocessorVisitor visitor) {
    for (size_t i = 0; i < lex->tokens.len; ++i) {
        const ObjcToken *token = &lex->tokens.items[i];
        if (token->kind != OBJC_TOKEN_PREPROC) continue;
        const StrView body = objc_trim_whitespace(sv_tail(raw_token(source, token), 1));
        if (sv_starts_with(body, SV_LIT("import")) || sv_starts_with(body, SV_LIT("include"))) {
            const size_t open = sv_find_any(body, "<\"", 0);
            if (open == SV_NPOS) continue;
            const size_t close = sv_find_char(body, body.ptr[open] == '<' ? '>' : '"', open + 1);
            if (close != SV_NPOS) visitor.import_file(visitor.context, sv_sub(body, open, close - open + 1));
        } else if (sv_starts_with(body, SV_LIT("define"))) {
            scan_macro(source, lex, i, body, visitor);
        }
    }
}

static const ObjcToken *at(const ObjcLex *lex, int index) {
    if (index < 0 || (size_t)index >= lex->significant.len) return NULL;
    return &lex->tokens.items[lex->significant.items[index]];
}

static bool identifier(const ObjcLex *lex, int index) {
    const ObjcToken *token = at(lex, index);
    return token && token->kind == OBJC_TOKEN_IDENT;
}

static bool is(StrView source, const ObjcLex *lex, int index, const char *word) {
    const ObjcToken *token = at(lex, index);
    return token && sv_eq_cstr(raw_token(source, token), word);
}

int objc_skip_to(StrView source, const ObjcLex *lex, int start, int limit, StrView word) {
    const bool semicolon = sv_eq_cstr(word, ";");
    for (int i = start; i < limit;) {
        const ObjcToken *token = at(lex, i);
        const StrView spelling = raw_token(source, token);
        if (sv_eq(spelling, word)) return i;
        const int partner = lex->match.items[i];
        if (partner > i) {
            i = partner + 1;
        } else if (semicolon && token->kind == OBJC_TOKEN_AT_WORD &&
                   (sv_eq_cstr(spelling, "@end") || sv_eq_cstr(spelling, "@interface") ||
                    sv_eq_cstr(spelling, "@implementation"))) {
            return i;
        } else {
            ++i;
        }
    }
    return limit;
}

static int angle_end(StrView source, const ObjcLex *lex, int open) {
    int end = open + 1;
    while (at(lex, end) && !is(source, lex, end, ">")) ++end;
    return end;
}

static int read_protocols(StrView source, const ObjcLex *lex, int start, StrList *protocols) {
    if (!is(source, lex, start, "<")) return start;
    const int end = angle_end(source, lex, start);
    for (int i = start + 1; i < end; ++i) {
        if (identifier(lex, i)) strlist_push(protocols, raw_token(source, at(lex, i)));
    }
    return end + 1;
}

ObjcClassHead objc_class_head(StrView source, const ObjcLex *lex, int start) {
    ObjcClassHead head = {.name = -1, .body = start + 1};
    int index = head.body;
    if (!identifier(lex, index)) return head;
    head.name = index++;
    head.implementation = is(source, lex, start, "@implementation");

    if (!head.implementation && is(source, lex, index, "<")) {
        const int end = angle_end(source, lex, index);
        if (is(source, lex, end + 1, ":") || is(source, lex, end + 1, "(")) index = end + 1;
    }
    if (is(source, lex, index, ":") && identifier(lex, index + 1)) {
        head.superclass = raw_token(source, at(lex, index + 1));
        index += 2;
        if (is(source, lex, index, "<")) {
            const int end = angle_end(source, lex, index);
            if (at(lex, end)) {
                for (int i = index + 1; i < end; ++i) {
                    if (is(source, lex, i, "*")) {
                        index = end + 1;
                        break;
                    }
                }
            }
        }
    }
    if (is(source, lex, index, "(")) {
        const int match = lex->match.items[index];
        head.category = true;
        if (match == index + 2 && identifier(lex, index + 1))
            head.category_name = raw_token(source, at(lex, index + 1));
        index = match > index ? match + 1 : index + 1;
    }
    head.body = read_protocols(source, lex, index, &head.protocols);
    return head;
}

ObjcClassHead objc_protocol_head(StrView source, const ObjcLex *lex, int start) {
    const int name = start + 1;
    ObjcClassHead head = {.name = -1, .body = name};
    if (!identifier(lex, name)) return head;
    if (is(source, lex, name + 1, ";") || is(source, lex, name + 1, ",")) {
        head.body = objc_skip_to(source, lex, name, (int)lex->significant.len, SV_LIT(";")) + 1;
    } else {
        head.name = name;
        head.body = read_protocols(source, lex, name + 1, &head.protocols);
    }
    return head;
}

static bool is_macro_name(StrView name) {
    if (name.len < 3) return false;
    bool upper = false;
    for (size_t i = 0; i < name.len; ++i) {
        const unsigned char byte = (unsigned char)name.ptr[i];
        if (islower(byte)) return false;
        if (isupper(byte)) upper = true;
    }
    return upper;
}

static bool unqualified_name(StrView source, const ObjcLex *lex, int index) {
    return identifier(lex, index) && !objc_is_qualifier(raw_token(source, at(lex, index)));
}

ObjcMemberDecl objc_next_ivar(StrView source, const ObjcLex *lex, int start, int limit) {
    ObjcMemberDecl result = {.start = start, .next = start + 1, .name = -1, .type_start = -1};
    if (at(lex, start)->kind == OBJC_TOKEN_AT_WORD) return result;
    const int end = objc_skip_to(source, lex, start, limit, SV_LIT(";"));
    result.end = end;
    result.next = end + 1;
    int name = -1;
    for (int i = start; i < end; ++i) {
        if (is(source, lex, i, "[") || is(source, lex, i, ":")) break;
        if (unqualified_name(source, lex, i) && !is_macro_name(raw_token(source, at(lex, i)))) name = i;
    }
    if (name > start) {
        result.name = name;
        result.type_start = start;
        result.type_end = name;
    }
    return result;
}

static int strip_attributes(StrView source, const ObjcLex *lex, int start, int end) {
    while (end > start) {
        const int last = end - 1;
        if (is(source, lex, last, ")")) {
            const int open = lex->match.items[last];
            if (open > start && identifier(lex, open - 1)) {
                const StrView text = raw_token(source, at(lex, open - 1));
                if (is_macro_name(text) || sv_starts_with(text, SV_LIT("__"))) {
                    end = open - 1;
                    continue;
                }
            }
            break;
        }
        if (last <= start || !identifier(lex, last) || !is_macro_name(raw_token(source, at(lex, last)))) break;
        --end;
    }
    return end;
}

ObjcMemberDecl objc_property(StrView source, const ObjcLex *lex, int start) {
    ObjcMemberDecl result = {.start = start, .name = -1, .type_start = -1};
    int type = start + 1;
    if (is(source, lex, type, "(")) {
        const int close = lex->match.items[type];
        for (int i = type + 1; i < close; ++i) {
            if (is(source, lex, i, "class")) result.class_member = true;
        }
        type = close > type ? close + 1 : type + 1;
    }
    result.end = objc_skip_to(source, lex, type, (int)lex->significant.len, SV_LIT(";"));
    result.next = result.end + 1;
    const int stop = strip_attributes(source, lex, type, result.end);
    for (int i = type; i + 2 < stop; ++i) {
        if (is(source, lex, i, "(") && (is(source, lex, i + 1, "^") || is(source, lex, i + 1, "*")) &&
            identifier(lex, i + 2)) {
            result.name = i + 2;
            break;
        }
    }
    if (result.name < 0) {
        for (int i = stop - 1; i >= type; --i) {
            if (unqualified_name(source, lex, i)) {
                result.name = i;
                break;
            }
        }
    }
    if (result.name >= type) {
        result.type_start = type;
        result.type_end = result.name + 1 < stop && is(source, lex, result.name - 1, "^") ? stop : result.name;
    }
    return result;
}

static bool read_method_type(StrView source, const ObjcLex *lex, int *index, int *start, int *end) {
    if (!is(source, lex, *index, "(")) return true;
    const int close = lex->match.items[*index];
    if (close < 0) return false;
    *start = *index + 1;
    *end = close;
    *index = close + 1;
    return true;
}

ObjcMethodDecl objc_method(StrView source, const ObjcLex *lex, int start, bool resolve_locals) {
    ObjcMethodDecl result = {
        .member = {.start = start, .name = -1, .type_start = -1, .class_member = is(source, lex, start, "+")},
        .body = -1,
    };
    int index = start + 1;
    if (!read_method_type(source, lex, &index, &result.member.type_start, &result.member.type_end)) {
        result.member.next = index + 1;
        return result;
    }
    const int count = (int)lex->significant.len;
    while (index < count) {
        ObjcMethodParam param = {.keyword = -1, .name = -1, .type_start = -1, .local_token = -1};
        if (identifier(lex, index) && is(source, lex, index + 1, ":")) {
            param.keyword = index;
            if (result.member.name < 0) result.member.name = index;
            index += 2;
        } else if (result.params.len && is(source, lex, index, ":")) {
            ++index;
        } else {
            if (result.params.len == 0 && identifier(lex, index)) {
                result.member.name = index;
                str_append(&result.selector, raw_token(source, at(lex, index++)));
            }
            break;
        }
        if (!read_method_type(source, lex, &index, &param.type_start, &param.type_end)) break;
        if (identifier(lex, index)) param.name = index++;
        if (param.keyword >= 0) str_append(&result.selector, raw_token(source, at(lex, param.keyword)));
        str_push(&result.selector, ':');
        array_push(&result.params, param);
    }
    result.member.next = index;
    if (result.member.name < 0) return result;
    if (is(source, lex, index, ",") && is(source, lex, index + 1, "...")) {
        result.variadic = true;
        index += 2;
    }
    result.signature_end = index;

    int end = index;
    while (end < count && !is(source, lex, end, ";") && !is(source, lex, end, "{") &&
           !is(source, lex, end, "-") && !is(source, lex, end, "+") && at(lex, end)->kind != OBJC_TOKEN_AT_WORD) {
        const int match = lex->match.items[end];
        end = match > end ? match + 1 : end + 1;
    }
    if (is(source, lex, end, "{")) {
        result.body = end;
        const int close = lex->match.items[end];
        if (close > end) {
            if (resolve_locals) {
                for (size_t i = 0; i < result.params.len; ++i) {
                    ObjcMethodParam *param = &result.params.items[i];
                    if (param->name < 0) continue;
                    const StrView name = raw_token(source, at(lex, param->name));
                    for (int j = start; j < end; ++j) {
                        if (identifier(lex, j) && sv_eq(raw_token(source, at(lex, j)), name) &&
                            !is(source, lex, j + 1, ":")) param->local_token = j;
                    }
                }
            }
            end = close;
        }
    }
    result.member.end = end;
    result.member.next = is(source, lex, end, "{") || is(source, lex, end, ";") || is(source, lex, end, "}") ?
                         end + 1 : end;
    return result;
}

void objc_method_free(ObjcMethodDecl *method) {
    array_free(&method->params);
    str_free(&method->selector);
}

ObjcDeclExtent objc_c_extent(StrView source, const ObjcLex *lex, int start, int limit) {
    const ObjcToken *first = at(lex, start);
    const ObjcToken *before = at(lex, start - 1);
    const ObjcToken *after = at(lex, start + 1);
    ObjcDeclExtent extent = {.body = -1};
    if (first->kind == OBJC_TOKEN_IDENT && is_macro_name(raw_token(source, first)) &&
        (start + 1 >= limit || after->line > first->line) && (!before || before->line < first->line)) {
        // A standalone annotation such as NS_ASSUME_NONNULL_BEGIN.
        extent.standalone_macro = true;
        extent.next = start + 1;
        return extent;
    }

    int end = start;
    bool paren = false, assignment = false;
    while (end < limit) {
        const ObjcToken *token = at(lex, end);
        const StrView text = raw_token(source, token);
        if ((token->kind == OBJC_TOKEN_AT_WORD && end > start) || sv_eq_cstr(text, ";")) break;
        if (sv_eq_cstr(text, "=")) assignment = true;
        const bool has_paren = sv_eq_cstr(text, "(");
        if (has_paren) paren = true;
        const int match = lex->match.items[end];
        if (sv_eq_cstr(text, "{")) {
            const StrView head = raw_token(source, first);
            if (paren && !assignment && !sv_eq_cstr(head, "typedef") && !sv_eq_cstr(head, "struct") &&
                !sv_eq_cstr(head, "enum") && !sv_eq_cstr(head, "union")) {
                extent.body = end;
                end = match > end ? match : limit - 1;
                break;
            }
            end = match > end ? match + 1 : end + 1;
        } else {
            end = match > end && (has_paren || sv_eq_cstr(text, "[")) ? match + 1 : end + 1;
        }
    }
    extent.end = end < limit ? end : limit;
    extent.next = extent.end;
    if (extent.end < limit && (is(source, lex, extent.end, ";") || is(source, lex, extent.end, "}")))
        ++extent.next;
    return extent;
}

static int next_comma(StrView source, const ObjcLex *lex, int start, int limit) {
    int index = start;
    while (index < limit && !is(source, lex, index, ",")) {
        const int match = lex->match.items[index];
        index = match > index ? match + 1 : index + 1;
    }
    return index;
}

static bool export_specifier(StrView word) {
    return sv_eq_cstr(word, "static") || sv_eq_cstr(word, "extern") || sv_eq_cstr(word, "inline") ||
           sv_eq_cstr(word, "__inline") || sv_eq_cstr(word, "__inline__") ||
           sv_starts_with(word, SV_LIT("FOUNDATION_EXPORT")) || sv_eq_cstr(word, "GS_EXPORT");
}

static Str function_return_type(StrView source, const ObjcLex *lex, int start, int name) {
    Str type = STR_INIT;
    for (int i = start; i < name; ++i) {
        const StrView word = raw_token(source, at(lex, i));
        if (export_specifier(word)) continue;
        if (type.len) {
            const char last = type.ptr[type.len - 1];
            if ((objc_ident_char((unsigned char)last) || last == '*') && !(last == '*' && sv_eq_cstr(word, "*")))
                str_push(&type, ' ');
        }
        str_append(&type, word);
    }
    return type;
}

static void function_declarators(ObjcCDecl *out, StrView source, const ObjcLex *lex, int start, int open) {
    const int name = open - 1;
    bool typed = false;
    for (int i = start; i < name; ++i) {
        if (identifier(lex, i) || is(source, lex, i, "*")) typed = true;
    }
    const int close = lex->match.items[open];
    if (!typed || close < 0) return;
    out->function_name = name;
    out->signature_end = close + 1;
    out->return_type = function_return_type(source, lex, start, name);
    for (int a = open + 1; a < close;) {
        const int b = next_comma(source, lex, a, close);
        if (is(source, lex, a, "...")) {
            out->variadic = true;
        } else if (b > a && !(b == a + 1 && is(source, lex, a, "void"))) {
            int param = -1;
            for (int i = a; i < b; ++i) {
                if (is(source, lex, i, "(") && (is(source, lex, i + 1, "^") || is(source, lex, i + 1, "*")) &&
                    identifier(lex, i + 2)) {
                    param = i + 2;
                    break;
                }
            }
            if (param < 0 && b - 1 > a && unqualified_name(source, lex, b - 1)) param = b - 1;
            const int type_end = param >= 0 && !is(source, lex, param - 1, "^") && !is(source, lex, param - 1, "*") ?
                                 param : b;
            const ObjcCDeclarator declarator = {param, a, type_end};
            array_push(&out->declarators, declarator);
        }
        a = b + 1;
    }
}

static void variable_declarators(ObjcCDecl *out, StrView source, const ObjcLex *lex, int start, int end) {
    for (int a = start; a < end;) {
        const int b = next_comma(source, lex, a, end);
        int stop = a;
        while (stop < b && !is(source, lex, stop, "=") && !is(source, lex, stop, "[")) ++stop;
        stop = strip_attributes(source, lex, a, stop);
        int name = stop - 1;
        while (name >= a && !unqualified_name(source, lex, name)) --name;
        if (name < a || (a == start && name == a) || objc_is_reserved(raw_token(source, at(lex, name)))) return;
        const ObjcCDeclarator declarator = {name, a, name};
        array_push(&out->declarators, declarator);
        a = b + 1;
    }
}

ObjcCDecl objc_c_declarators(StrView source, const ObjcLex *lex, int start, int end, int body) {
    ObjcCDecl out = {.function_name = -1};
    int open = -1;
    for (int i = start; i < end && at(lex, i); ++i) {
        if (is(source, lex, i, "(")) {
            open = i;
            break;
        }
        if (is(source, lex, i, "=") || is(source, lex, i, "[") || is(source, lex, i, "{")) break;
    }
    if (open > start + 1 && identifier(lex, open - 1) &&
        !objc_is_reserved(raw_token(source, at(lex, open - 1))) && !is(source, lex, open - 2, "^")) {
        function_declarators(&out, source, lex, start, open);
    } else if (body < 0) {
        variable_declarators(&out, source, lex, start, end);
    }
    return out;
}

void objc_c_decl_free(ObjcCDecl *decl) {
    str_free(&decl->return_type);
    array_free(&decl->declarators);
}

static ObjcAggregateKind aggregate_kind(StrView source, const ObjcLex *lex, int index) {
    if (is(source, lex, index, "enum")) return OBJC_AGGREGATE_ENUM;
    if (is(source, lex, index, "struct") || is(source, lex, index, "union")) return OBJC_AGGREGATE_STRUCT;
    return OBJC_AGGREGATE_NONE;
}

static bool is_enum_macro(StrView source, const ObjcLex *lex, int index) {
    if (!identifier(lex, index)) return false;
    const StrView text = raw_token(source, at(lex, index));
    static const char *const macros[] = {
        "NS_ENUM", "NS_OPTIONS", "NS_CLOSED_ENUM", "NS_ERROR_ENUM", "CF_ENUM", "CF_OPTIONS", "CF_CLOSED_ENUM",
    };
    for (size_t i = 0; i < sizeof(macros) / sizeof(*macros); ++i) {
        if (sv_eq_cstr(text, macros[i])) return true;
    }
    return false;
}

static void aggregate_body(StrView source, const ObjcLex *lex, int index, ObjcAggregateDecl *out) {
    if (!is(source, lex, index, "{")) return;
    const int close = lex->match.items[index];
    if (close <= index) return;
    out->members_start = index + 1;
    out->members_end = close;
}

static ObjcAggregateDecl typedef_decl(StrView source, const ObjcLex *lex, int start, int end) {
    ObjcAggregateDecl result = {.kind = OBJC_AGGREGATE_TYPEDEF, .name = -1, .signature_end = end,
                                .type_start = -1, .members_start = -1, .members_end = -1};
    if (is_enum_macro(source, lex, start + 1) && is(source, lex, start + 2, "(")) {
        const int close = lex->match.items[start + 2];
        result.kind = OBJC_AGGREGATE_ENUM;
        for (int i = start + 3; i < close; ++i) {
            if (is(source, lex, i, ",") && identifier(lex, i + 1)) result.name = i + 1;
        }
        if (result.name >= 0) {
            result.type_start = start + 3;
            result.type_end = result.name - 1;
            result.signature_end = close + 1;
            aggregate_body(source, lex, close + 1, &result);
        }
        return result;
    }

    const ObjcAggregateKind kind = aggregate_kind(source, lex, start + 1);
    if (kind != OBJC_AGGREGATE_NONE) {
        result.kind = kind;
        int open = start + 2;
        if (identifier(lex, open)) ++open;
        if (is(source, lex, open, ":")) {
            while (open < end && !is(source, lex, open, "{")) ++open;
        }
        int after = open;
        if (is(source, lex, open, "{")) {
            const int match = lex->match.items[open];
            after = match > open ? match + 1 : open + 1;
            result.abbreviated_signature = true;
            result.signature_end = open;
            aggregate_body(source, lex, open, &result);
        }
        for (int i = after; i < end; ++i) {
            if (unqualified_name(source, lex, i)) {
                result.name = i;
                break;
            }
        }
        if (result.name < 0 && identifier(lex, start + 2)) result.name = start + 2;
        return result;
    }

    // A block or function-pointer alias, or the last unqualified name.
    for (int i = start + 1; i + 2 < end; ++i) {
        if (is(source, lex, i, "(") && (is(source, lex, i + 1, "^") || is(source, lex, i + 1, "*")) &&
            identifier(lex, i + 2)) {
            result.name = i + 2;
            break;
        }
    }
    if (result.name < 0) {
        const int stop = strip_attributes(source, lex, start + 1, end);
        for (int i = stop - 1; i > start; --i) {
            if (unqualified_name(source, lex, i)) {
                result.name = i;
                break;
            }
        }
    }
    if (result.name >= 0) {
        result.type_start = start + 1;
        result.type_end = result.name;
    }
    return result;
}

ObjcAggregateDecl objc_aggregate_decl(StrView source, const ObjcLex *lex, int start, int end) {
    if (is(source, lex, start, "typedef")) return typedef_decl(source, lex, start, end);

    ObjcAggregateDecl result = {.name = -1, .type_start = -1, .members_start = -1, .members_end = -1};
    const ObjcAggregateKind kind = aggregate_kind(source, lex, start);
    if (kind != OBJC_AGGREGATE_NONE && identifier(lex, start + 1) && is(source, lex, start + 2, "{")) {
        result.kind = kind;
        result.name = start + 1;
        result.signature_end = start + 2;
        aggregate_body(source, lex, start + 2, &result);
    }
    return result;
}

ObjcAggregateMember objc_aggregate_member(StrView source, const ObjcLex *lex, int start, int limit,
                                         ObjcAggregateKind kind) {
    ObjcAggregateMember result = {.declaration = {.start = start, .next = start + 1, .name = -1, .type_start = -1}};
    ObjcMemberDecl *decl = &result.declaration;
    if (kind == OBJC_AGGREGATE_ENUM) {
        if (!identifier(lex, start)) return result;
        const int end = next_comma(source, lex, start, limit);
        decl->name = start;
        decl->end = end - 1;
        decl->next = end + 1;
        result.signature_end = strip_attributes(source, lex, start, end);
        result.trailing_doc = end < limit ? end : end - 1;
        return result;
    }

    const int end = objc_skip_to(source, lex, start, limit, SV_LIT(";"));
    decl->end = end;
    decl->next = end + 1;
    int name = -1;
    for (int i = start; i < end; ++i) {
        if (is(source, lex, i, "[") || is(source, lex, i, ":")) break;
        if (is(source, lex, i, "{")) {
            const int close = lex->match.items[i];
            if (close > i) i = close;
            continue;
        }
        if (unqualified_name(source, lex, i)) name = i;
    }
    if (name > start) {
        decl->name = name;
        decl->type_start = start;
        decl->type_end = name;
        result.signature_end = end;
        result.trailing_doc = end;
    }
    return result;
}

void objc_local_add(ObjcLocals *locals, StrView name, StrView type, int decl_tok, int scope_end, int line, int col) {
    const ObjcLocal local = {name, str_from(type), -1, decl_tok, scope_end, line, col};
    array_push(locals, local);
}

static bool type_word(StrView word) {
    static const char *const words[] = {
        "int", "char", "short", "long", "float", "double", "unsigned", "signed", "void", "_Bool", "bool", "id",
        "__auto_type", "instancetype", "Class", "SEL", "BOOL", "IMP", "size_t", "struct", "enum",
    };
    for (size_t i = 0; i < sizeof(words) / sizeof(*words); ++i) {
        if (sv_eq_cstr(word, words[i])) return true;
    }
    return false;
}

static bool qualifier_at(StrView source, const ObjcLex *lex, int index) {
    return identifier(lex, index) && objc_is_qualifier(raw_token(source, at(lex, index)));
}

typedef ARRAY(int) LocalScopeStack;

static int local_scope_end(StrView source, const ObjcLex *lex, const LocalScopeStack *stack, int close) {
    for (size_t i = stack->len; i-- > 0;) {
        const int open = stack->items[i];
        const int match = lex->match.items[open];
        if (is(source, lex, open, "{")) return match > open ? match : close;
        if (match > open && (is(source, lex, open - 1, "for") || is(source, lex, open - 1, "^") ||
                             is(source, lex, open - 1, "@catch") || is(source, lex, open - 1, "while"))) {
            int after = match + 1;
            if (identifier(lex, after) && is(source, lex, open - 1, "^")) ++after;
            if (is(source, lex, after, "{")) {
                const int end = lex->match.items[after];
                return end > after ? end : close;
            }
            return objc_skip_to(source, lex, after, close, SV_LIT(";"));
        }
    }
    return close;
}

static int local_decl_name(StrView source, const ObjcLex *lex, int start, int close, int open) {
    const int prev = start - 1;
    const bool comma = is(source, lex, prev, ","), paren = is(source, lex, prev, "(");
    if (!comma && !paren && !is(source, lex, prev, "{") && !is(source, lex, prev, ";") &&
        !is(source, lex, prev, "}") && !(qualifier_at(source, lex, prev) && !is(source, lex, prev, "in"))) return -1;
    const StrView type = raw_token(source, at(lex, start));
    if (objc_is_qualifier(type) || (objc_is_reserved(type) && !type_word(type))) return -1;
    if (comma || paren) {
        const bool block_or_catch = is(source, lex, open - 1, "^") || is(source, lex, open - 1, "@catch");
        const bool for_loop = is(source, lex, open - 1, "for");
        if (!is(source, lex, open, "(") || (!block_or_catch && !for_loop) || (comma && for_loop)) return -1;
    }

    int name = start + 1;
    if (sv_eq_cstr(type, "struct") || sv_eq_cstr(type, "enum")) {
        if (!identifier(lex, name)) return -1;
        ++name;
    }
    while (is(source, lex, name, "int") || is(source, lex, name, "long") || is(source, lex, name, "short") ||
           is(source, lex, name, "char") || is(source, lex, name, "double")) ++name;
    if (is(source, lex, name, "<")) {
        int depth = 0;
        int end = name;
        for (; end < close; ++end) {
            if (is(source, lex, end, "<")) ++depth;
            if (is(source, lex, end, ">") && --depth == 0) break;
            if (is(source, lex, end, ">>")) {
                depth -= 2;
                if (depth <= 0) break;
            }
            if (is(source, lex, end, ";") || is(source, lex, end, "{") || is(source, lex, end, "=")) break;
        }
        if (!is(source, lex, end, ">") && !is(source, lex, end, ">>")) return -1;
        name = end + 1;
    }
    while (is(source, lex, name, "*") || qualifier_at(source, lex, name)) ++name;
    if (!identifier(lex, name) || objc_is_reserved(raw_token(source, at(lex, name)))) return -1;
    return name;
}

static ObjcLocal make_local(StrView source, const ObjcLex *lex, int name, int scope_end, Str type) {
    const ObjcToken *token = at(lex, name);
    const int init = is(source, lex, name + 1, "=") ? name + 2 : -1;
    return (ObjcLocal){raw_token(source, token), type, init, name, scope_end, token->line, token->col};
}

static void more_locals(StrView source, const ObjcLex *lex, int first, int close, const ObjcLocal *local,
                        ObjcLocals *locals) {
    const StrView base = objc_type_name(str_view(&local->type));
    for (int index = first + 1; index < close && !is(source, lex, index, ";");) {
        if (is(source, lex, index, ",")) {
            int name = index + 1;
            while (is(source, lex, name, "*")) ++name;
            if (identifier(lex, name) &&
                (is(source, lex, name + 1, "=") || is(source, lex, name + 1, ",") ||
                 is(source, lex, name + 1, ";") || is(source, lex, name + 1, "["))) {
                Str type = str_from(base);
                if (name > index + 1) str_append_cstr(&type, " *");
                const ObjcLocal item = make_local(source, lex, name, local->scope_end, type);
                array_push(locals, item);
            }
        }
        const int match = lex->match.items[index];
        index = match > index ? match + 1 : index + 1;
    }
}

void objc_collect_locals(StrView source, const ObjcLex *lex, int open, int close, ObjcLocals *locals) {
    LocalScopeStack stack = ARRAY_INIT;
    array_push(&stack, open);
    for (int index = open + 1; index < close; ++index) {
        const ObjcToken *token = at(lex, index);
        if (token->kind == OBJC_TOKEN_PUNCT && token->end_off - token->off == 1) {
            const char byte = source.ptr[token->off];
            if (byte == '{' || byte == '(' || byte == '[') array_push(&stack, index);
            else if ((byte == '}' || byte == ')' || byte == ']') && stack.len > 1) --stack.len;
        }
        if (token->kind != OBJC_TOKEN_IDENT) continue;
        const int enclosing = stack.items[stack.len - 1];
        const int name = local_decl_name(source, lex, index, close, enclosing);
        if (name < 0) continue;
        const bool in_parens = is(source, lex, enclosing, "(");
        const bool parameter = in_parens && (is(source, lex, enclosing - 1, "^") || is(source, lex, enclosing - 1, "@catch"));
        const bool fast_enum = is(source, lex, name + 1, "in");
        if (!is(source, lex, name + 1, "=") && !is(source, lex, name + 1, ";") &&
            !is(source, lex, name + 1, "[") && !fast_enum &&
            !(is(source, lex, name + 1, ",") && !is(source, lex, enclosing, "[")) &&
            !(is(source, lex, name + 1, ")") && parameter)) continue;

        const int scope_end = local_scope_end(source, lex, &stack, close);
        Str type = objc_token_text(source, lex, index, name);
        const ObjcLocal local = make_local(source, lex, name, scope_end, type);
        array_push(locals, local);
        if (!parameter && !(in_parens && is(source, lex, enclosing - 1, "for") && fast_enum))
            more_locals(source, lex, name, close, &local, locals);
        index = name;
    }
    array_free(&stack);
}

const ObjcLocal *objc_local_at(const ObjcLocals *locals, StrView name, int token) {
    const ObjcLocal *best = NULL;
    for (size_t i = 0; i < locals->len; ++i) {
        const ObjcLocal *local = &locals->items[i];
        if (!sv_eq(local->name, name) || local->decl_tok > token || local->scope_end < token) continue;
        if (!best || local->decl_tok >= best->decl_tok) best = local;
    }
    return best;
}

void objc_locals_free(ObjcLocals *locals) {
    for (size_t i = 0; i < locals->len; ++i) str_free(&locals->items[i].type);
    array_free(locals);
}
