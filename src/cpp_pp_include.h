#ifndef MEP_CPP_PP_INCLUDE_H
#define MEP_CPP_PP_INCLUDE_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// Returns an owned path or an empty string when no search root contains the header.
Str cpp_pp_resolve_include(StrView header, bool angled, StrView doc_dir,
                           const StrView *include_dirs, size_t include_count);

#ifdef __cplusplus
}
#endif
#endif
