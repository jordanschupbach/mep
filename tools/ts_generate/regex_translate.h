#ifndef MEP_TS_GENERATE_REGEX_TRANSLATE_H
#define MEP_TS_GENERATE_REGEX_TRANSLATE_H

#include "regex_ast.h"
#include "regex_hir.h"

// Replaces an initialized output on success, or returns a static diagnostic.
const char *ts_regex_translate(const TsRegexAst *ast, bool case_insensitive, TsRegexHir *out);

#endif
