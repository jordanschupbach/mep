#pragma once

// mep's own Fish formatter: the builtin behind `gf` in a Fish buffer
// (mep.format_fish), and textDocument/formatting in mep-fish-lsp.
// It lays code out the way fish_indent does (fish 4.x), byte for byte --
// `just format-compare fish` measures it -- and refuses (returning the input)
// when the result would not read back as the same words and comments, which
// fish_indent itself gets wrong in a few broken files. Like fish_indent it
// never breaks long lines, so `width` is accepted and ignored.

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FishFormatResult {
    bool ok;
    Str text, error;
    int error_line;
} FishFormatResult;

FishFormatResult fish_format(StrView input, int indent_width);
void fish_format_result_free(FishFormatResult *result);

#ifdef __cplusplus
}  // extern "C"

// --- C++ shim
#include <string>
#include <string_view>

namespace fishfmt {

struct Options {
    int width = 100;
    int indent = 4;  // spaces per level (fish_indent always uses 4)
};

struct Result {
    bool ok = false;
    std::string text;
    std::string error;
    int error_line = 0;  // 1-based; 0 when not tied to a line
};

/** @brief Formats Fish source; on failure `ok` is false and `text` is the input unchanged. */
inline Result Format(std::string_view src, const Options &opts = {}) {
    struct Owner {
        FishFormatResult result;
        ~Owner() { fish_format_result_free(&result); }
    } owner{fish_format(sv_make(src.data(), src.size()), opts.indent)};
    const auto &result = owner.result;
    return {result.ok, std::string(str_cstr(&result.text), result.text.len),
            std::string(str_cstr(&result.error), result.error.len), result.error_line};
}

}  // namespace fishfmt

#endif
