#ifndef MEP_RUST_FORMAT_H
#define MEP_RUST_FORMAT_H

// mep's own Rust formatter: the builtin behind `gf` in a Rust buffer
// (mep.format_rust), and textDocument/formatting in mep-rust-lsp.
//
// A structure-for-structure port of rustfmt 1.97.1 (rust-lang/rust
// src/tools/rustfmt, MIT OR Apache-2.0) over mep's rustc_parse port
// (rust_parse.h), default configuration: max_width 100, 4-space indent,
// style_edition from the edition (2015/2018/2021 -> style 2015, 2024 -> 2024).
// The result is checked before it is returned: the output is re-lexed and
// its tokens compared with the input's (rust_format_check.c), allowing only
// the token changes rustfmt makes; anything else is refused with a reason.

#include <stdbool.h>

#include "base/str.h"

typedef struct RustFormatOptions {
    int width;
    int indent;
    int edition;
    bool no_check;
} RustFormatOptions;

#define RUST_FORMAT_OPTIONS_DEFAULT ((RustFormatOptions){.width = 100, .indent = 4, .edition = 2021, .no_check = false})

typedef struct RustFormatResult {
    bool ok;
    Str text;       // the formatted text; the input unchanged when !ok
    Str error;      // the reason when !ok
    int error_line; // 1-based; 0 when not tied to a line
} RustFormatResult;

/** @brief Formats Rust source; on failure `ok` is false and `text` is the input unchanged.
 *  `opts` may be NULL for the defaults. Release with rust_format_result_free. */
RustFormatResult rust_format(StrView src, const RustFormatOptions *opts);
void rust_format_result_free(RustFormatResult *r);

/** @brief The edition of the crate holding `path`: a compiletest `//@ edition:` header in
 *  `head` (the file's start), else the nearest Cargo.toml's `edition` (following
 *  `edition.workspace = true`), else 2015 for a package that names none, else 2021.
 *  A relative `path` is taken from the current directory. */
int rust_format_edition_for(StrView path, StrView head);

/** @brief Options for the file at `path`: its edition (rust_format_edition_for) and the
 *  nearest rustfmt.toml / .rustfmt.toml above it, up to the checkout's root (`max_width`,
 *  `tab_spaces`, `edition`), over `opts`. An empty `path` returns `opts` unchanged. */
RustFormatOptions rust_format_options_for(StrView path, StrView head, RustFormatOptions opts);

#endif
