#ifndef MEP_APL_LSP_COMPLETION_H
#define MEP_APL_LSP_COMPLETION_H

#include "apl_lsp_resolve.h"
#include "base/array.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum AplCompletionMode {
    APL_COMPLETE_NONE, APL_COMPLETE_NAME, APL_COMPLETE_MEMBER, APL_COMPLETE_KEY,
    APL_COMPLETE_SYSTEM, APL_COMPLETE_COMMAND, APL_COMPLETE_CONTROL,
} AplCompletionMode;

typedef struct AplCompletionContext {
    AplCompletionMode mode;
    int start, end;
    StrView prefix, namespace_name;
    char key;
} AplCompletionContext;

/** @brief Classifies a completion request and returns its byte replacement range. */
AplCompletionContext apl_lsp_completion_context(StrView line, const AplTokens *tokens, int col);
/** @brief Returns a matching direct member, borrowed from qualified, or an empty view. */
StrView apl_lsp_completion_member(const AplCompletionContext *context, StrView qualified);

typedef enum AplBuiltinCompletionKind {
    APL_COMPLETE_KIND_FUNCTION = 3, APL_COMPLETE_KIND_VARIABLE = 6, APL_COMPLETE_KIND_CLASS = 7,
    APL_COMPLETE_KIND_MODULE = 9,
    APL_COMPLETE_KIND_KEYWORD = 14, APL_COMPLETE_KIND_CONSTANT = 21, APL_COMPLETE_KIND_OPERATOR = 24,
} AplBuiltinCompletionKind;

typedef struct AplBuiltinCompletion {
    Str label, insert_text, filter_text, detail, documentation;
    AplBuiltinCompletionKind kind;
} AplBuiltinCompletion;

typedef ARRAY(AplBuiltinCompletion) AplBuiltinCompletions;

/** @brief Returns completions for the built-in vocabulary in display order. */
AplBuiltinCompletions apl_lsp_builtin_completions(const AplCompletionContext *context);
void apl_lsp_builtin_completions_free(AplBuiltinCompletions *completions);

typedef struct AplDefinitionCompletion {
    const AplResolveDocument *doc;
    size_t definition;
    StrView insert_text, filter_text;
    AplBuiltinCompletionKind kind;
} AplDefinitionCompletion;

typedef void (*AplDefinitionCompletionVisit)(const AplDefinitionCompletion *candidate, void *context);
/** @brief Visits matching document and workspace definitions in display order. */
void apl_lsp_visit_definition_completions(const AplCompletionContext *completion, const AplResolveDocument *doc,
                                          const AplResolveDocument *const *workspace, size_t count,
                                          AplDefinitionCompletionVisit visit, void *context);

#ifdef __cplusplus
}
#endif
#endif
