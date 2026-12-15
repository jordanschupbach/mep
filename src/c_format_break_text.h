#ifndef MEP_C_FORMAT_BREAK_TEXT_H
#define MEP_C_FORMAT_BREAK_TEXT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtTextSplit {
    size_t offset;
    unsigned whitespace;
} CFmtTextSplit;

CFmtTextSplit cfmt_comment_split(StrView text, unsigned column, unsigned limit, unsigned tab_width,
                                 bool decoration_ends_with_star);
CFmtTextSplit cfmt_string_split(StrView text, unsigned column, unsigned limit, unsigned tab_width);
StrView cfmt_comment_indent_prefix(StrView text);
bool cfmt_comment_may_reflow(StrView text);
bool cfmt_comment_pragma(StrView text);

#ifdef __cplusplus
}
#endif

#endif
