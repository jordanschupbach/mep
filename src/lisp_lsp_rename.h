#ifndef MEP_LISP_LSP_RENAME_H
#define MEP_LISP_LSP_RENAME_H

#include "lisp_lsp_scope.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LispRenameTarget {
    bool found;
    LispReaderRange range;
    Str placeholder;
} LispRenameTarget;

typedef struct LispRenameResult {
    LispScopeReferences references;
    Str error;
} LispRenameResult;

/** @brief Finds the document references at a byte position. Release with array_free. */
LispScopeReferences lisp_lsp_references(const StrView *lines, size_t count, int line, int col);
/** @brief Finds an editable name. Release its placeholder with str_free. */
LispRenameTarget lisp_lsp_prepare_rename(const StrView *lines, size_t count, int line, int col);
/** @brief Finds ranges to replace with new_name or returns an error. */
LispRenameResult lisp_lsp_rename(const StrView *lines, size_t count, int line, int col, StrView new_name);
void lisp_lsp_rename_result_free(LispRenameResult *result);

#ifdef __cplusplus
}
#endif
#endif
