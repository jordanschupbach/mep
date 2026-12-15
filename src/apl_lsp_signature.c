#include "apl_lsp_signature.h"

#include <ctype.h>

static StrView trim(StrView text) {
    size_t first = 0, end = text.len;
    while (first < end && isspace((unsigned char)text.ptr[first])) first++;
    while (end > first && isspace((unsigned char)text.ptr[end - 1])) end--;
    return sv_sub(text, first, end - first);
}

const char *apl_lsp_local_role(const AplFunctionFields *function, const StrView *locals, size_t count, StrView name) {
    if (sv_eq(name, function->result)) return "result";
    if (sv_eq(name, function->left)) return function->left_optional ? "optional left argument" : "left argument";
    if (sv_eq(name, function->right)) return "right argument";
    if (sv_eq(name, function->left_operand)) return "left operand";
    if (sv_eq(name, function->right_operand)) return "right operand";
    for (size_t i = 0; i < count; i++) {
        if (sv_eq(name, locals[i])) return "local";
    }
    return "";
}

AplSignature apl_lsp_function_signature(const AplFunctionFields *function, bool right_argument) {
    AplSignature signature = {0};
    if (function->kind == APL_DEF_TRADFN || function->kind == APL_DEF_TRADOP) {
        StrView header = function->header;
        const size_t semi = sv_find_char(header, ';', 0);
        if (semi != SV_NPOS) header = trim(sv_sub(header, 0, semi));
        signature.label = str_from(header);
    } else {
        if (function->left.len)
            str_append_cstr(&signature.label, function->left_optional ? "{⍺} " : "⍺ ");
        const bool operator = function->left_operand.len || function->right_operand.len;
        if (operator) str_append(&signature.label, SV_LIT("(⍺⍺ "));
        str_append(&signature.label, function->name);
        if (operator) {
            if (function->right_operand.len) str_append(&signature.label, SV_LIT(" ⍵⍵"));
            str_push(&signature.label, ')');
        }
        str_append(&signature.label, SV_LIT(" ⍵"));
    }
    const StrView args[] = {function->left, function->right};
    const StrView active = right_argument ? function->right : function->left;
    for (size_t i = 0; i < sizeof(args) / sizeof(*args); i++) {
        if (!args[i].len || sv_find(str_view(&signature.label), args[i], 0) == SV_NPOS) continue;
        if (sv_eq(args[i], active)) signature.active_param = (int)signature.param_count;
        signature.params[signature.param_count++] = args[i];
    }
    return signature;
}

static bool is_name(const AplToken *token) {
    return token->kind == APL_TOK_NAME || token->kind == APL_TOK_QUAL_NAME;
}

void apl_lsp_visit_signature_names(const AplTokens *line, int col, AplSignatureVisit visit, void *context) {
    size_t lo = 0, hi = line->len;
    for (size_t i = 0; i < line->len; i++) {
        const AplToken *token = &line->items[i];
        if (token->kind != APL_TOK_DIAMOND && token->kind != APL_TOK_COMMENT) continue;
        if (token->end <= col) lo = i + 1;
        else if (hi == line->len) hi = i;
    }
    // Start with names on the left: the cursor may be in a right argument.
    for (size_t i = hi; i > lo; i--) {
        const AplToken *token = &line->items[i - 1];
        if (token->end <= col && is_name(token) && visit(token, true, context)) return;
    }
    for (size_t i = lo; i < hi; i++) {
        const AplToken *token = &line->items[i];
        if (token->col >= col && is_name(token) && visit(token, false, context)) return;
    }
}
