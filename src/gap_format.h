#pragma once

// mep's own GAP formatter: the builtin behind `gf` in a GAP buffer
// (mep.format_gap), and textDocument/formatting in mep-gap-lsp.
// GAP has no standard formatter, so this one re-indents: block bodies one
// step in, the way GAP's own function printer (`Print(f)`) lays a function
// out, continuation lines one step deeper, trailing blanks dropped. Tokens,
// comments and line breaks are kept exactly (gap_format.c).

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GapFormatResult {
    bool ok;
    Str text, error;
    int error_line;
} GapFormatResult;

GapFormatResult gap_format(StrView source, int indent);
void gap_format_result_free(GapFormatResult *result);

#ifdef __cplusplus
}

#endif
