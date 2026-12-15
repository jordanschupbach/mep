#ifndef MEP_LISP_INDENT_H
#define MEP_LISP_INDENT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Computes the indent column of a zero-based line.
 * Lines after the target are ignored. Inside strings and block comments,
 * use the previous line's leading whitespace.
 */
int lisp_indent_for_line(const StrView *lines, size_t count, int line);

/** @brief Reindents the lines without changing their count. Free with strlist_free. */
StrList lisp_reindent_lines(const StrView *lines, size_t count);

#ifdef __cplusplus
}

// --- C++ shim
#include "base/cxx_shim.h"

inline int LispIndentForLine(const std::vector<std::string> &lines, int line) {
    const auto views = mepc::views(lines);
    return lisp_indent_for_line(views.data(), views.size(), line);
}

inline std::vector<std::string> LispReindent(const std::vector<std::string> &lines) {
    const auto views = mepc::views(lines);
    struct OwnedLines {
        StrList value;
        ~OwnedLines() { strlist_free(&value); }
    } result{lisp_reindent_lines(views.data(), views.size())};
    return mepc::to_std(result.value);
}
#endif

#endif
