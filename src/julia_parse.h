#ifndef MEP_JULIA_PARSE_H
#define MEP_JULIA_PARSE_H

// JuliaSyntax green trees and diagnostics. Tree spans are byte-based and
// zero-based. Diagnostic positions are one-based and inclusive.
#include "julia_parse_kinds.h"
#include "julia_tokenize.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { JULIA_MAX_NESTING_DEPTH = 4000 };

typedef struct JuliaParseResult {
    JuliaGreenTree tree;
    JuliaDiagnostics diagnostics;
    bool depth_limited;
} JuliaParseResult;

/** @brief Parses the input into an owned tree and diagnostics, including on malformed input. */
void julia_parse(StrView text, JuliaParseResult *result);
void julia_parse_result_free(JuliaParseResult *result);

#ifdef __cplusplus
}
#endif
#endif
