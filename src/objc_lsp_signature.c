#include "objc_lsp_signature.h"

#include "objc_lsp_doc.h"

void objc_signature_consider(ObjcSignatureCandidates *candidates, ObjcSignatureDecl decl) {
    if (!sv_starts_with(decl.name, candidates->prefix)) return;
    // The first exact selector wins; otherwise prefer the shortest extension.
    if (!candidates->count || (!sv_eq(candidates->best.name, candidates->prefix) &&
                               (sv_eq(decl.name, candidates->prefix) || decl.name.len < candidates->best.name.len))) {
        candidates->best = decl;
    }
    ++candidates->count;
}

static void append_name(Str *text, StrView name) {
    if (text->len && text->ptr[text->len - 1] != '*') str_push(text, ' ');
    str_append(text, name);
}

static ObjcSignature render(ObjcSignatureDecl decl, bool method, int active_param) {
    ObjcSignature result = {.found = true, .active_param = active_param};
    if (method) {
        str_append_cstr(&result.label, decl.class_member ? "+ (" : "- (");
        str_append(&result.label, decl.type);
        str_push(&result.label, ')');
    } else {
        str_append(&result.label, decl.type);
        append_name(&result.label, decl.name);
        str_push(&result.label, '(');
    }

    for (size_t i = 0; i < decl.count; ++i) {
        ObjcSignatureParam param = decl.param_at(decl.params, i);
        Str part = STR_INIT;
        if (method) {
            str_append(&part, param.keyword);
            str_append_cstr(&part, ":(");
            str_append(&part, param.type);
            str_push(&part, ')');
            str_append(&part, param.name);
        } else {
            str_append(&part, param.type);
            if (param.name.len && sv_find(param.type, param.name, 0) == SV_NPOS) append_name(&part, param.name);
        }
        if (i) str_append_cstr(&result.label, method ? " " : ", ");
        str_append(&result.label, str_view(&part));
        strlist_push(&result.params, str_view(&part));
        str_free(&part);
    }
    if (decl.variadic) str_append_cstr(&result.label, method || decl.count ? ", ..." : "...");
    if (!method) str_push(&result.label, ')');
    result.documentation = objc_doc_markdown(decl.doc);
    return result;
}

static ObjcSignature method_signature(ObjcExpr expr, ObjcTypeLookup types, ObjcSignatureLookup lookup,
                                      ObjcMessagePosition message, const ObjcSelectorParts *parts) {
    Str prefix = STR_INIT;
    for (size_t i = 0; i < parts->len; ++i) {
        const StrView word = objc_expr_token_text(expr, parts->items[i]);
        if (!sv_eq_cstr(word, ":")) str_append(&prefix, word);
        str_push(&prefix, ':');
    }
    ObjcType receiver = objc_type_of_end(expr, types, message.receiver_end, 0);
    ObjcSignatureCandidates candidates = {.prefix = str_view(&prefix)};
    lookup.methods(lookup.context, &receiver, &candidates);
    objc_type_free(&receiver);
    str_free(&prefix);
    if (!candidates.count) return (ObjcSignature){0};
    return render(candidates.best, true, (int)parts->len - 1);
}

static ObjcSignature function_signature(ObjcExpr expr, ObjcSignatureLookup lookup, int before) {
    const int open = objc_open_bracket_before(expr, before, "(");
    if (open <= 0 || expr.lex->tokens.items[expr.lex->significant.items[open - 1]].kind != OBJC_TOKEN_IDENT)
        return (ObjcSignature){0};
    ObjcSignatureDecl decl = {0};
    if (!lookup.function(lookup.context, objc_expr_token_text(expr, open - 1), &decl)) return (ObjcSignature){0};
    int commas = 0;
    for (int i = open + 1; i < before; ++i) {
        const int match = objc_expr_partner(expr, i);
        if (match > i && match < before) i = match;
        else if (objc_expr_token_is(expr, i, ",")) ++commas;
    }
    return render(decl, false, commas);
}

ObjcSignature objc_signature_at(ObjcExpr expr, ObjcTypeLookup types, ObjcSignatureLookup lookup, int before) {
    const ObjcMessagePosition message = objc_message_position(expr, before);
    if (message.receiver_end >= 0) {
        ObjcSelectorParts parts = objc_selector_parts(expr, message.receiver_end, before);
        if (parts.len && objc_expr_token_is(expr, parts.items[0] + 1, ":")) {
            ObjcSignature result = method_signature(expr, types, lookup, message, &parts);
            array_free(&parts);
            return result;
        }
        array_free(&parts);
    }
    return function_signature(expr, lookup, before);
}

void objc_signature_free(ObjcSignature *signature) {
    str_free(&signature->label);
    str_free(&signature->documentation);
    strlist_free(&signature->params);
}
