#ifndef MEP_APL_LSP_BRACKETS_H
#define MEP_APL_LSP_BRACKETS_H

#include "apl_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AplOpenBracket {
    const AplToken *token;
    int line;
    int dfn_def;
} AplOpenBracket;

typedef struct AplBracketStack {
    AplOpenBracket *items;
    size_t len, cap;
    size_t brace_count;
} AplBracketStack;

typedef struct AplBracketClose {
    bool matched;
    AplOpenBracket opener;
    Str error;
} AplBracketClose;

/** @brief Pushes an opening delimiter. The stack borrows the token. */
void apl_lsp_bracket_push(AplBracketStack *stack, const AplToken *token, int line, int dfn_def);
const AplOpenBracket *apl_lsp_bracket_top(const AplBracketStack *stack);
/** @brief The innermost dfn's definition, or -1 if absent or anonymous. */
int apl_lsp_bracket_dfn(const AplBracketStack *stack);
/** @brief Matches a closing delimiter, recovering through a matching opener on mismatch.
 * The caller frees the returned error string.
 */
AplBracketClose apl_lsp_bracket_close(AplBracketStack *stack, const AplToken *closing);
Str apl_lsp_bracket_unclosed(const AplOpenBracket *bracket, StrView where);
void apl_lsp_brackets_clear(AplBracketStack *stack);
void apl_lsp_brackets_free(AplBracketStack *stack);

#ifdef __cplusplus
}
#endif
#endif
