#ifndef MEP_PATH_UTIL_H
#define MEP_PATH_UTIL_H

// Shared by doc_export.c/office_doc.c/sheet_doc.c, which each used to
// carry their own identical copy of this -- harmless until
// BUILD_PERFORMANCE_PLAN.md Round 2 Phase C's unity build merges several
// .cpp files into one translation unit, where duplicate same-named
// anonymous-namespace helpers collide (`-Werror=unused-function` on
// whichever copy loses name lookup). One `inline` definition here avoids
// that. (It was briefly a C++20 module; C_MIGRATION_PLAN.md Stage 0 made
// it a header again.)

#include "base/str.h"

/**
 * @brief A path's file extension, lowercased (ASCII) and without the dot:
 * everything after the last '.' anywhere in `path` -- not just in its last
 * component -- or "" if there is none.
 */
Str path_util_lower_ext(StrView path);

#endif  // MEP_PATH_UTIL_H
