#ifndef MEP_JULIA_PACKAGE_PATHS_H
#define MEP_JULIA_PACKAGE_PATHS_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Finds a package source file, or returns an empty string. */
Str julia_package_locate(StrView name, StrView from, const StrView *load_path, size_t count,
                         bool override_load_path);
StrView julia_package_defined_name(StrView signature, bool *qualified);
StrList julia_package_doc_signatures(StrView doc);

#ifdef __cplusplus
}
#endif
#endif
