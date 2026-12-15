#ifndef MEP_APL_LSP_DOCS_H
#define MEP_APL_LSP_DOCS_H

#include "apl_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum AplDefinitionKind {
    APL_DEF_TRADFN, APL_DEF_TRADOP, APL_DEF_DFN, APL_DEF_DOP,
    APL_DEF_NAMESPACE, APL_DEF_CLASS, APL_DEF_VARIABLE, APL_DEF_LABEL,
} AplDefinitionKind;

typedef struct AplDefinitionDoc {
    AplDefinitionKind kind;
    StrView name, qualified, header, doc, path;
    int declaration_line;
} AplDefinitionDoc;

/** @brief Borrows the comment body, dropping its marker and one leading space. */
StrView apl_lsp_comment_text(StrView comment);
/** @brief Returns owned Markdown from a contiguous comment block next to a definition. */
Str apl_lsp_comment_doc(const AplTokens *lines, size_t count, size_t line, bool above);
/** @brief Returns owned Markdown describing a definition. */
Str apl_lsp_definition_markdown(const AplDefinitionDoc *definition);

typedef void (*AplCommentFoldVisit)(size_t first, size_t last, void *context);
/** @brief Visits comment blocks of two or more lines, with inclusive endpoints. */
void apl_lsp_visit_comment_folds(const AplTokens *lines, size_t count, AplCommentFoldVisit visit, void *context);

#ifdef __cplusplus
}
#endif
#endif
