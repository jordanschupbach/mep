#ifndef MEP_FORTRAN_LSP_MODULE_FILES_H
#define MEP_FORTRAN_LSP_MODULE_FILES_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

bool fortran_module_source_name(StrView name);
StrList fortran_module_workspace_files(StrView root);
StrList fortran_module_directory_files(StrView directory);
StrList fortran_module_search_dirs(StrView root, StrView from_path, const char *module_path,
                                  const char *fflags, const char *fcflags);

#ifdef __cplusplus
}
#endif

#endif
