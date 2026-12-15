#ifndef MEP_LISP_LSP_LIBRARY_SELECT_H
#define MEP_LISP_LSP_LIBRARY_SELECT_H

#include "lisp_lsp_library_asd.h"
#include "lisp_lsp_library_discover.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LispLibSelectedFile {
    void *value;
    StrList packages;  // Package names and nicknames introduced by the file.
} LispLibSelectedFile;

typedef struct LispLibSelectionOps {
    LispLibCachedWalk walk;
    LispLibNormalizePath normalize;
    LispAsdSystems (*systems)(StrView asd);
    LispLibSelectedFile (*file)(StrView path, StrView system);
    void (*free_file)(void *value);
} LispLibSelectionOps;

typedef ARRAY(void *) LispLibSelectedFiles;

LispLibSelectedFiles lisp_lib_select_files(StrView document, const StrView *packages, size_t package_count,
                                          const StrView *systems, size_t system_count,
                                          const LispLibSelectionOps *ops);
void lisp_lib_selected_files_free(LispLibSelectedFiles *files, const LispLibSelectionOps *ops);

#ifdef __cplusplus
}
#endif
#endif
