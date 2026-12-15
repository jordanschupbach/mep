#include "c_lsp_macros.h"

Str c_lsp_render_macro(StrView name, bool function_like, const StrList *parameters, StrView body) {
    Str result = str_from_cstr("#define ");
    str_append(&result, name);
    if (function_like) {
        str_push(&result, '(');
        for (size_t i = 0; i < parameters->len; ++i) {
            if (i) str_append_cstr(&result, ", ");
            str_append(&result, str_view(&parameters->items[i]));
        }
        str_push(&result, ')');
    }
    if (body.len) {
        str_push(&result, ' ');
        str_append(&result, body);
    }
    return result;
}

const CAstDirective *c_lsp_last_macro(const CAstFrontend *frontend, StrView name) {
    for (size_t i = frontend->directives.len; i > 0; --i) {
        const CAstDirective *directive = &frontend->directives.items[i - 1].parsed;
        if (directive->kind == C_AST_PP_DEFINE && sv_eq(directive->name, name)) return directive;
    }
    return NULL;
}

static void macro_free(CLspMacro *macro) {
    str_free(&macro->body);
    strlist_free(&macro->parameters);
}

void c_lsp_macros_init(StrMap *macros) {
    strmap_init(macros, sizeof(CLspMacro));
}

void c_lsp_macros_collect(StrMap *macros, const CAstFrontend *frontend, bool overwrite) {
    for (size_t i = 0; i < frontend->directives.len; ++i) {
        const CAstFrontendDirective *record = &frontend->directives.items[i];
        const CAstDirective *directive = &record->parsed;
        if (directive->kind != C_AST_PP_DEFINE || !directive->name.len) continue;
        bool added;
        CLspMacro *macro = strmap_put(macros, directive->name, &added);
        if (!added && !overwrite) continue;
        macro_free(macro);
        macro->position = (CPos){record->span.start.line, directive->name_col};
        macro->function_like = directive->function_like;
        macro->body = str_from(directive->body);
        for (size_t j = 0; j < directive->params.len; ++j)
            strlist_push(&macro->parameters, str_view(&directive->params.items[j]));
    }
}

void c_lsp_macros_free(StrMap *macros) {
    for (size_t i = 0; i < strmap_len(macros); ++i) macro_free(strmap_value_at(macros, i));
    strmap_free(macros);
}

StrMap c_lsp_unanalyzed_names(const CAstFrontend *frontend) {
    StrMap names;
    strmap_init(&names, sizeof(bool));
    for (size_t i = 0; i < frontend->tokens.len; ++i) {
        const CAstFrontendToken *record = &frontend->tokens.items[i];
        if (record->token.kind == C_AST_IDENT && (!record->active || record->token.directive >= 0))
            strmap_put(&names, record->token.text, NULL);
    }
    for (size_t i = 0; i < frontend->directives.len; ++i) {
        const CAstDirective *directive = &frontend->directives.items[i].parsed;
        if (directive->kind != C_AST_PP_DEFINE) continue;
        StrView body = directive->body;
        size_t at = 0;
        while (at < body.len) {
            if (!c_ast_ident_char((unsigned char)body.ptr[at])) {
                ++at;
                continue;
            }
            size_t start = at++;
            while (at < body.len && c_ast_ident_char((unsigned char)body.ptr[at])) ++at;
            strmap_put(&names, sv_sub(body, start, at - start), NULL);
        }
    }
    return names;
}
