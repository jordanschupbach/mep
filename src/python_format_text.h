#ifndef MEP_PYTHON_FORMAT_TEXT_H
#define MEP_PYTHON_FORMAT_TEXT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

bool python_format_string_prefix_char(char c);
Str python_format_normalize_string(StrView token);
Str python_format_normalize_number(StrView token);
Str python_format_normalize_comment(StrView token);
bool python_format_has_lone_cr(StrView source);

typedef struct {
    int line;  // 1-based physical line
    int level;
} PythonFormatIndent;

Str python_format_reindent_text(StrView source, const PythonFormatIndent *indents, size_t count, int width);

#ifdef __cplusplus
}
#endif
#endif
