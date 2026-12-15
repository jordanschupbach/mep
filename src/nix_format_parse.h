#ifndef MEP_NIX_FORMAT_PARSE_H
#define MEP_NIX_FORMAT_PARSE_H

#include "nix_format_syntax.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NixFmtParseResult {
    NixFmtWhole file;
    StrView error;
    int error_line;
} NixFmtParseResult;

// The syntax tree borrows unchanged text from source. Both source and arena
// must outlive use of the result. An empty error indicates success.
NixFmtParseResult nixfmt_read_file(Arena *arena, StrView source, bool strict);

#ifdef __cplusplus
}
#endif
#endif
