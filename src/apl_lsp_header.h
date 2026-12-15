#ifndef MEP_APL_LSP_HEADER_H
#define MEP_APL_LSP_HEADER_H

#include "apl_lex.h"
#include "base/array.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum AplHeaderIssueKind {
    APL_HEADER_MALFORMED,
    APL_HEADER_EXPECTED_LOCAL,
    APL_HEADER_UNEXPECTED_TOKEN,
    APL_HEADER_SYSTEM_LOCAL,
} AplHeaderIssueKind;

typedef struct AplHeaderIssue {
    AplHeaderIssueKind kind;
    size_t token_index;
} AplHeaderIssue;

typedef struct AplTradfnHeader {
    StrView name, left, right, left_operand, right_operand;
    Str result;
    bool is_operator, left_optional, shy_result;
    const AplToken *name_token;
    StrList locals;
    ARRAY(AplHeaderIssue) issues;
} AplTradfnHeader;

/** @brief Parses a tradfn header after its delimiter, if present.
 * The result borrows from the tokens and owns result, locals, and issues.
 * Free the owned members with apl_lsp_tradfn_header_free.
 */
AplTradfnHeader apl_lsp_parse_tradfn_header(const AplToken *tokens, size_t count, size_t from);
void apl_lsp_tradfn_header_free(AplTradfnHeader *header);

#ifdef __cplusplus
}
#endif
#endif
