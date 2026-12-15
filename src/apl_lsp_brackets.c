#include "apl_lsp_brackets.h"

#include "base/array.h"

void apl_lsp_bracket_push(AplBracketStack *stack, const AplToken *token, int line, int dfn_def) {
    const AplOpenBracket entry = {token, line, dfn_def};
    array_push(stack, entry);
    if (token->kind == APL_TOK_LBRACE) stack->brace_count++;
}

const AplOpenBracket *apl_lsp_bracket_top(const AplBracketStack *stack) {
    return stack->len ? &stack->items[stack->len - 1] : NULL;
}

int apl_lsp_bracket_dfn(const AplBracketStack *stack) {
    for (size_t i = stack->len; i > 0; i--) {
        const AplOpenBracket *opener = &stack->items[i - 1];
        if (opener->token->kind == APL_TOK_LBRACE) return opener->dfn_def;
    }
    return -1;
}

static void truncate_stack(AplBracketStack *stack, size_t len) {
    while (stack->len > len) {
        if (stack->items[--stack->len].token->kind == APL_TOK_LBRACE) stack->brace_count--;
    }
}

static Str quoted(StrView token) {
    Str text = str_from(SV_LIT("'"));
    str_append(&text, token);
    str_push(&text, '\'');
    return text;
}

AplBracketClose apl_lsp_bracket_close(AplBracketStack *stack, const AplToken *closing) {
    AplBracketClose result = {0};
    const AplTok want = closing->kind == APL_TOK_RPAREN ? APL_TOK_LPAREN :
                        closing->kind == APL_TOK_RBRACKET ? APL_TOK_LBRACKET : APL_TOK_LBRACE;
    const AplOpenBracket *top = apl_lsp_bracket_top(stack);
    if (top && top->token->kind == want) {
        result.matched = true;
        result.opener = *top;
        truncate_stack(stack, stack->len - 1);
        return result;
    }
    result.error = quoted(closing->text);
    if (!top) {
        str_append(&result.error, SV_LIT(" without a matching opening bracket"));
        return result;
    }
    str_append(&result.error, SV_LIT(" does not match '"));
    str_append(&result.error, top->token->text);
    str_appendf(&result.error, "' on line %lld:%lld", (long long)top->line + 1, (long long)top->token->col + 1);
    for (size_t i = stack->len; i > 0; i--) {
        if (stack->items[i - 1].token->kind == want) {
            truncate_stack(stack, i - 1);
            break;
        }
    }
    return result;
}

Str apl_lsp_bracket_unclosed(const AplOpenBracket *bracket, StrView where) {
    Str text = quoted(bracket->token->text);
    str_append(&text, SV_LIT(" is not closed before "));
    str_append(&text, where);
    return text;
}

void apl_lsp_brackets_clear(AplBracketStack *stack) {
    stack->len = 0;
    stack->brace_count = 0;
}

void apl_lsp_brackets_free(AplBracketStack *stack) {
    array_free(stack);
    stack->brace_count = 0;
}
