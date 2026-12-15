#ifndef MEP_APL_LSP_WALK_H
#define MEP_APL_LSP_WALK_H

#include "apl_lsp_bindings.h"
#include "apl_lsp_diagnostics.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AplWalkSink {
    void *context;
    void (*diagnostic)(void *context, int row, int col, int end, AplDiagnosticSeverity severity,
                       const char *code, StrView message);
    void (*open_tradfn)(void *context, int row, size_t count, size_t from);
    void (*close_tradfn)(void *context, int row, size_t delimiter);
    void (*unclosed_brackets)(void *context);
    void (*keyword)(void *context, int row, size_t count, size_t index);
    void (*label)(void *context, int row, size_t index);
    int (*assignment)(void *context, int row, size_t index);
    void (*dfn_use)(void *context, AplDfnUse use, StrView spelling);
    void (*close_dfn)(void *context, const AplOpenBracket *open, int row, int end);
} AplWalkSink;

/** @brief Returns the number of tokens preceding any trailing comment. */
size_t apl_lsp_code_count(const AplTokens *tokens);
/** @brief Walks one document line in statement order and emits analyzer events.
 * Event strings and pointers are borrowed for the duration of each callback.
 */
void apl_lsp_walk_line(const AplTokens *tokens, int row, bool tradfn, bool file_function,
                      AplBracketStack *brackets, const AplWalkSink *sink);

#ifdef __cplusplus
}
#endif
#endif
