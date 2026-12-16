#pragma once

// mep's own Fish formatter: the builtin behind `gf` in a Fish buffer
// (mep.format_fish), and textDocument/formatting in mep-fish-lsp.
// It lays code out the way fish_indent does (fish 4.x), byte for byte --
// `just format-compare fish` measures it -- and refuses (returning the input)
// when the result would not read back as the same words and comments, which
// fish_indent itself gets wrong in a few broken files. Like fish_indent it
// never breaks long lines, so `width` is accepted and ignored.

#include "base/str.h"

typedef struct FishFormatResult {
    bool ok;
    Str text, error;
    int error_line;
} FishFormatResult;

FishFormatResult fish_format(StrView input, int indent_width);
void fish_format_result_free(FishFormatResult *result);

