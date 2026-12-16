#pragma once

// mep's own C formatter: the builtin behind `gf` in a .c buffer
// (mep.format_c) and behind mep-c-lsp's textDocument/formatting. No
// clang-format binary, no libclang.
//
// The layout is clang-format's, in LLVM style -- what `clang-format` gives a
// .c file that has no .clang-format of its own: two-space indents, an
// 80-column limit, `int *p`, braces on the line of the statement or function
// that opens them, `case` labels at the switch's own indent, a short function
// (`int f(void) { return 1; }`) kept on one line, continuation lines aligned
// after the open bracket, runs of trailing comments lined up, the
// backslashes of a multi-line #define lined up at the column limit, comments
// that run past the limit reflowed and long strings split.
//
// It gets there the way clang-format does, because it is a port of
// clang-format's own pipeline, restricted to C:
// the same parser into unwrapped lines, the same token annotation, the same
// penalty-based search for line breaks, the same whitespace pass.
//
// clang-format is part of LLVM, licensed under the Apache License v2.0
// with LLVM Exceptions (https://llvm.org/LICENSE.txt).
//
// Differences from clang-format, by design:
//   - #include lines are never reordered (clang-format's LLVM style sorts
//     them within each block; the order of includes can matter in C).
//
// It never returns text it has not proof-read: the result is lexed again and
// compared with the input token for token -- only whitespace may differ,
// plus what reflowing a comment or splitting a string literal changes (the
// words of every comment and the bytes of every string stay the same, in
// order), and no token may move into or out of a preprocessor directive.
// When the check fails, `ok` is false and the input is returned unchanged.

#include "base/str.h"

typedef struct CFmtOptions {
    unsigned column_limit;
    unsigned indent_width;
    unsigned continuation_indent_width;
    bool use_tabs;
    unsigned tab_width;
    bool indent_case_labels;
    bool verify;
    // Limit token count times the number of branch combinations, or zero for no limit.
    size_t max_work;
} CFmtOptions;

typedef struct CFmtResult {
    bool ok;
    Str text;
    Str error;
    int error_line;
} CFmtResult;

void cfmt_options_default(CFmtOptions *options);
// False signals an out-of-range token. Otherwise result owns its strings,
// including the original source when formatting is declined.
bool cfmt_format(StrView source, const CFmtOptions *options, CFmtResult *result);
void cfmt_result_free(CFmtResult *result);

