#ifndef MEP_R_FORMAT_TEXT_H
#define MEP_R_FORMAT_TEXT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

StrView r_format_trim_right(StrView text);
int r_format_width(StrView text);
Str r_format_normalize_comment(StrView text);
Str r_format_normalize_leaf(StrView text);
Str r_format_string_value(StrView text);
int r_format_binary_precedence(StrView op);
bool r_format_right_associative(StrView op);
bool r_format_tight_operator(StrView op);

#ifdef __cplusplus
}
#endif
#endif
