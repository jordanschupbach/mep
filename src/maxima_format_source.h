#ifndef MEP_MAXIMA_FORMAT_SOURCE_H
#define MEP_MAXIMA_FORMAT_SOURCE_H

#include "maxima_parser.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(StrView) MxFormatLines;

// Splits borrowed source and drops one trailing CR from each line.
void mx_format_split_lines(StrView source, MxFormatLines *lines);
// Checks tokens and normalized comment text against the original read.
bool mx_format_preserves_tokens(const MxDocument *original, StrView formatted);

#ifdef __cplusplus
}
#endif

#endif
