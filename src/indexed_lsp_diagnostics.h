#ifndef MEP_INDEXED_LSP_DIAGNOSTICS_H
#define MEP_INDEXED_LSP_DIAGNOSTICS_H
#include "indexed_lsp_text.h"
#include <tree_sitter/api.h>
IndexedDiagnostics indexed_syntax(Arena *a, IndexedStrings lines, TSTree *tree);
IndexedDiagnostics indexed_compiler_output(Arena *a, StrView source, StrView rest, StrView prefix, int status,
                                           bool *ran);
#endif
