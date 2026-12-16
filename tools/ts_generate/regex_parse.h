#ifndef MEP_TS_GENERATE_REGEX_PARSE_H
#define MEP_TS_GENERATE_REGEX_PARSE_H

#include "regex_hir.h"

// Replaces initialized output on success. On failure, writes the full diagnostic.
bool ts_regex_parse(StrView pattern, bool case_insensitive, TsRegexHir *out, Str *error);

#endif
