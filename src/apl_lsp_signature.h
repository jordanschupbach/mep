#ifndef MEP_APL_LSP_SIGNATURE_H
#define MEP_APL_LSP_SIGNATURE_H

#include "apl_lsp_docs.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AplFunctionFields {
    AplDefinitionKind kind;
    StrView name, header, result, left, right, left_operand, right_operand;
    bool left_optional;
} AplFunctionFields;

typedef struct AplSignature {
    Str label;
    StrView params[2];
    size_t param_count;
    int active_param;
} AplSignature;

/** @brief Renders a signature with an owned label and borrowed parameter names. */
AplSignature apl_lsp_function_signature(const AplFunctionFields *function, bool right_argument);
/** @brief Returns a static description of the name's role, or an empty string. */
const char *apl_lsp_local_role(const AplFunctionFields *function, const StrView *locals, size_t count, StrView name);

typedef bool (*AplSignatureVisit)(const AplToken *token, bool right_argument, void *context);
/** @brief Visits eligible call tokens near the cursor until the visitor returns true. */
void apl_lsp_visit_signature_names(const AplTokens *line, int col, AplSignatureVisit visit, void *context);

#ifdef __cplusplus
}
#endif
#endif
