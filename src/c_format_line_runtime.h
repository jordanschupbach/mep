#ifndef MEP_C_FORMAT_LINE_RUNTIME_H
#define MEP_C_FORMAT_LINE_RUNTIME_H

#include "c_format_continuation.h"

#ifdef __cplusplus
extern "C" {
#endif

unsigned cfmt_format_layout_lines(const CFmtLayoutLines *lines, StrView source, const CFmtStyle *style,
                                  CFmtWhitespaceRuntime *whitespace);

#ifdef __cplusplus
}
#endif
#endif
