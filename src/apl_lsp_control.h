#ifndef MEP_APL_LSP_CONTROL_H
#define MEP_APL_LSP_CONTROL_H

#include "apl_lsp_diagnostics.h"
#include "apl_lsp_docs.h"
#include "base/array.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AplControlFrame {
    const AplControlPair *pair;
    const AplToken *token;
    int line;
    int definition;
} AplControlFrame;

typedef ARRAY(AplControlFrame) AplControlStack;

typedef struct AplControlStep {
    bool opens_scope, closes;
    AplDefinitionKind scope_kind;
    AplControlFrame closed;
    AplDiagnosticSeverity severity;
    const char *code;
    Str message;
} AplControlStep;

typedef struct AplScopeHeader {
    StrView name, header;
    const AplToken *selection;
} AplScopeHeader;

/** @brief Applies a statement-start control word. The caller frees the message. */
AplControlStep apl_lsp_control_step(AplControlStack *stack, const AplToken *token, int line,
                                    bool in_dfn, bool in_tradfn, size_t tradfn_base);
/** @brief Returns the namespace/class definition enclosing the current statement. */
int apl_lsp_control_namespace(const AplControlStack *stack);
void apl_lsp_control_set_definition(AplControlStack *stack, int definition);
bool apl_lsp_control_pop_to(AplControlStack *stack, size_t base, AplControlFrame *popped);
void apl_lsp_control_free(AplControlStack *stack);
/** @brief Extracts the name and source views for an opening namespace/class declaration. */
AplScopeHeader apl_lsp_scope_header(const AplToken *opener, const AplToken *next, StrView line, StrView path);

#ifdef __cplusplus
}
#endif
#endif
