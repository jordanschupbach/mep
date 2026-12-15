#ifndef MEP_TS_GENERATE_GRAMMAR_JS_H
#define MEP_TS_GENERATE_GRAMMAR_JS_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// Evaluate grammar.js with the built-in tree-sitter DSL. Replaces the
// initialized output strings. On failure, error contains the CLI diagnostic.
bool tsgen_evaluate_grammar_js(const char *path, Str *json, Str *error);

#ifdef __cplusplus
}
#endif
#endif
