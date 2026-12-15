#ifndef MEP_NIX_FORMAT_STRING_H
#define MEP_NIX_FORMAT_STRING_H

#include "nix_format_syntax.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum NixFmtStringMode {
    NIX_FMT_STRING_PATH, NIX_FMT_STRING_SIMPLE, NIX_FMT_STRING_INDENTED,
} NixFmtStringMode;

// The text runs keep the source bytes and stop before interpolation or an
// unescaped delimiter. They return the input position when no text is read.
size_t nixfmt_string_text_end(StrView source, size_t pos, bool indented);
size_t nixfmt_uri_end(StrView source, size_t pos);
size_t nixfmt_path_text_end(StrView source, size_t pos);

// Returned arrays and joined or converted text belong to arena. Unchanged
// text and interpolation pointers borrow from input. When simple_string is
// supplied for indented mode, it also converts eligible one-line strings.
NixFmtStrLines nixfmt_normalize_string(Arena *arena, NixFmtStrLines input, NixFmtStringMode mode,
                                           bool *simple_string);

#ifdef __cplusplus
}
#endif
#endif
