#ifndef MEP_APL_LSP_BINDINGS_H
#define MEP_APL_LSP_BINDINGS_H

#include "apl_lsp_brackets.h"
#include "apl_lsp_docs.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AplAssignment {
    bool defines;
    AplDefinitionKind kind;
    StrView name, header;
    Str qualified, doc;
} AplAssignment;

typedef bool (*AplBindingExists)(StrView qualified, const void *context);
/** @brief Classifies a statement-start assignment and collects definition metadata.
 * Header and name borrow from the input. Free the owned fields after use.
 */
AplAssignment apl_lsp_assignment(const AplTokens *lines, size_t count, size_t row, StrView source, size_t name_index,
                                 StrView namespace_name, bool inside_function, AplBindingExists exists,
                                 const void *context);
void apl_lsp_assignment_free(AplAssignment *assignment);

typedef enum AplDfnUseKind {
    APL_DFN_USE_NONE, APL_DFN_USE_LEFT, APL_DFN_USE_DEFAULT_LEFT, APL_DFN_USE_LEFT_OPERAND, APL_DFN_USE_RIGHT_OPERAND,
} AplDfnUseKind;

typedef struct AplDfnUse {
    AplDfnUseKind kind;
    int definition;
} AplDfnUse;

/** @brief Classifies a special token's use in the currently open dfn. */
AplDfnUse apl_lsp_dfn_use(const AplBracketStack *stack, const AplToken *token, const AplToken *next);

#ifdef __cplusplus
}
#endif
#endif
