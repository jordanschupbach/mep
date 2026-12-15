#ifndef MEP_COBOL_LSP_COPY_H
#define MEP_COBOL_LSP_COPY_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Returns the parent of an absolute spelling of path. */
Str cobol_lsp_copy_parent(StrView path);
/** @brief Returns the canonical document path used for COPY cycle detection. */
Str cobol_lsp_copy_identity(StrView path);
StrList cobol_lsp_copy_dirs(StrView path, const StrView *includes, size_t count);
Str cobol_lsp_resolve_copy(StrView name, const StrView *dirs, size_t count);
StrList cobol_lsp_copy_names(const StrView *dirs, size_t count, StrView prefix);
bool cobol_lsp_read_copy(const char *path, StrList *out);

#ifdef __cplusplus
}
#endif
#endif
