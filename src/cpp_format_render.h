#ifndef MEP_CPP_FORMAT_RENDER_H
#define MEP_CPP_FORMAT_RENDER_H

#include "cpp_format_lines.h"

#ifdef __cplusplus
extern "C" {
#endif

bool cpp_fmt_magic_comma(const CppFmtAnnotatedToken *tokens, size_t open, size_t close);
bool cpp_fmt_has_magic_comma(const CppFmtAnnotatedToken *tokens, size_t lo, size_t hi);
bool cpp_fmt_interior_line_comment(const CppFmtAnnotatedToken *tokens, size_t lo, size_t hi);
Str cpp_fmt_render_flat(const CppFmtAnnotatedToken *tokens, size_t lo, size_t hi, int gap);
size_t cpp_fmt_join_span(const CppFmtAnnotatedToken *tokens, const CppFmtLine *lines, size_t count,
                         size_t start, int indent_width, int column_limit, int gap);

#ifdef __cplusplus
}
#endif
#endif
