#ifndef MEP_CPP_FORMAT_COMMENTS_H
#define MEP_CPP_FORMAT_COMMENTS_H

#include "cpp_format_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Aligns runs of trailing comments. If original is NULL, use the rendered token columns. */
void cpp_fmt_align_comments(Str *text, const CppFmtLexTokens *original, const int *standalone_lines,
                            size_t standalone_count, int column_limit, int gap);

#ifdef __cplusplus
}
#endif
#endif
