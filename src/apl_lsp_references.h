#ifndef MEP_APL_LSP_REFERENCES_H
#define MEP_APL_LSP_REFERENCES_H

#include "apl_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AplNameSpan {
    StrView text;
    int col, end;
} AplNameSpan;

/** @brief Finds a token at a byte column. With allow_end, a token ending there
 * is a fallback when the position is outside all tokens.
 */
const AplToken *apl_lsp_token_at(const AplTokens *line, int col, bool allow_end);
/** @brief Finds a name at a byte column, including a dotted prefix through the selected segment. */
bool apl_lsp_name_at(const AplTokens *line, int col, AplNameSpan *name);
/** @brief Finds the selected segment and adjusts the replacement range to cover only that segment. */
bool apl_lsp_rename_target(const AplTokens *line, int col, AplNameSpan *name);
bool apl_lsp_valid_rename(StrView name);

typedef void (*AplReferenceVisit)(size_t line, int col, int end, bool qualified, void *context);
/** @brief Visits references to an unqualified name in document order. */
void apl_lsp_visit_references(const AplTokens *lines, size_t count, StrView name,
                              AplReferenceVisit visit, void *context);

#ifdef __cplusplus
}
#endif
#endif
