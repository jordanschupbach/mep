#ifndef MEP_LISP_INDENT_H
#define MEP_LISP_INDENT_H

#include "base/str.h"

/** @brief Computes the indent column of a zero-based line.
 * Lines after the target are ignored. Inside strings and block comments,
 * use the previous line's leading whitespace.
 */
int lisp_indent_for_line(const StrView *lines, size_t count, int line);

/** @brief Reindents the lines without changing their count. Free with strlist_free. */
StrList lisp_reindent_lines(const StrView *lines, size_t count);

#endif
