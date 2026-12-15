#ifndef MEP_OCTAVE_LSP_PATHS_H
#define MEP_OCTAVE_LSP_PATHS_H

#include "octave_lexer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum OctaveLspPathKind {
    OCTAVE_PATH_MISSING, OCTAVE_PATH_FILE, OCTAVE_PATH_METHOD
} OctaveLspPathKind;

void octave_lsp_set_search_path(const StrView *dirs, size_t count);
void octave_lsp_search_path(const OctaveTokenBuffer *tokens, StrView path, StrList *dirs);
void octave_lsp_imports(const OctaveTokenBuffer *tokens, StrList *imports);
void octave_lsp_package_names(const StrView *dirs, size_t count, StrList *names);
/** Sets path to the first package directory named by a dotted name. */
bool octave_lsp_package_directory(StrView name, const StrView *dirs, size_t count, Str *path);
/** Sets path for a file, or owner for a class-method lookup. Member borrows the name. */
OctaveLspPathKind octave_lsp_path_lookup(StrView name, const StrView *dirs, size_t count,
                                        Str *path, StrView *owner, StrView *member);

#ifdef __cplusplus
}
#endif
#endif
