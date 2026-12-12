#include "path_util.h"

/**
 * @brief A path's file extension, lowercased (ASCII) and without the dot:
 * everything after the last '.' anywhere in `path` -- not just in its last
 * component -- or "" if there is none.
 */
Str path_util_lower_ext(StrView path) {
    const size_t dot = sv_rfind_char(path, '.');
    Str ext = STR_INIT;
    if (dot == SV_NPOS) return ext;
    str_append(&ext, sv_tail(path, dot + 1));
    str_ascii_lower(&ext);
    return ext;
}
