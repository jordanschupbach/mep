#include "apl_lsp_control.h"

#include <ctype.h>

#include "apl_lsp_vocab.h"

static StrView trim(StrView text) {
    size_t first = 0, end = text.len;
    while (first < end && isspace((unsigned char)text.ptr[first])) first++;
    while (end > first && isspace((unsigned char)text.ptr[end - 1])) end--;
    return sv_sub(text, first, end - first);
}

AplControlStep apl_lsp_control_step(AplControlStack *stack, const AplToken *token, int line,
                                    bool in_dfn, bool in_tradfn, size_t tradfn_base) {
    AplControlStep result = {.severity = APL_DIAGNOSTIC_ERROR, .code = "control-structure"};
    if (in_dfn) {
        result.message = str_from(token->text);
        str_append(&result.message, SV_LIT(" can't be used inside a dfn"));
        return result;
    }
    if (!apl_find_control_word(token->text)) {
        result.severity = APL_DIAGNOSTIC_WARNING;
        result.code = "unknown-keyword";
        result.message = str_from(SV_LIT("unknown control word "));
        str_append(&result.message, token->text);
        return result;
    }

    Str name = str_from(sv_tail(token->text, 1));
    for (size_t i = 0; i < name.len; i++) name.ptr[i] = (char)toupper((unsigned char)name.ptr[i]);
    const StrView word = str_view(&name);
    const AplControlPair *pair = apl_control_pair(word);
    if (pair) {
        const bool is_namespace = sv_eq(word, SV_LIT("NAMESPACE"));
        result.opens_scope = is_namespace || sv_eq(word, SV_LIT("CLASS")) || sv_eq(word, SV_LIT("INTERFACE"));
        result.scope_kind = is_namespace ? APL_DEF_NAMESPACE : APL_DEF_CLASS;
        if (result.opens_scope && in_tradfn) {
            result.message = str_from(token->text);
            str_append(&result.message, SV_LIT(" can't be used inside a function"));
        }
        const AplControlFrame frame = {pair, token, line, -1};
        array_push(stack, frame);
    } else {
        const AplControlFrame *top = stack->len ? &stack->items[stack->len - 1] : NULL;
        bool in_loop = false;
        if (sv_eq(word, SV_LIT("LEAVE")) || sv_eq(word, SV_LIT("CONTINUE"))) {
            for (size_t i = 0; i < stack->len && !in_loop; i++) in_loop = stack->items[i].pair->loop;
        }
        const size_t base = in_tradfn ? tradfn_base : 0;
        const AplControlDiagnostic decision = apl_lsp_check_control(word, token->text, top ? top->pair : NULL,
            top ? top->token->text : (StrView){0}, top ? top->line : 0, stack->len > base, in_loop);
        result.message = decision.message;
        result.closes = decision.closes;
        if (decision.closes) result.closed = stack->items[--stack->len];
    }
    str_free(&name);
    return result;
}

int apl_lsp_control_namespace(const AplControlStack *stack) {
    for (size_t i = stack->len; i > 0; i--) {
        if (stack->items[i - 1].definition >= 0) return stack->items[i - 1].definition;
    }
    return -1;
}

void apl_lsp_control_set_definition(AplControlStack *stack, int definition) {
    stack->items[stack->len - 1].definition = definition;
}

bool apl_lsp_control_pop_to(AplControlStack *stack, size_t base, AplControlFrame *popped) {
    if (stack->len <= base) return false;
    *popped = stack->items[--stack->len];
    return true;
}

void apl_lsp_control_free(AplControlStack *stack) {
    array_free(stack);
}

AplScopeHeader apl_lsp_scope_header(const AplToken *opener, const AplToken *next, StrView line, StrView path) {
    AplScopeHeader header = {0};
    if (next && (next->kind == APL_TOK_NAME || next->kind == APL_TOK_QUAL_NAME)) {
        header.selection = next;
        header.name = next->text;
    } else {
        header.selection = opener;
        size_t first = path.len;
        while (first && path.ptr[first - 1] != '/' && path.ptr[first - 1] != '\\') first--;
        const StrView basename = sv_tail(path, first);
        header.name = sv_sub(basename, 0, sv_find_char(basename, '.', 0));
        if (!header.name.len) header.name = SV_LIT("#");
    }
    header.header = trim(sv_sub(line, 0, sv_find(line, SV_LIT("⍝"), 0)));
    return header;
}
