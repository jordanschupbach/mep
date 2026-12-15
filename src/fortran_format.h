#pragma once

// mep's own Fortran formatter: the builtin behind `gf` in a free-form Fortran
// buffer, and textDocument/formatting in mep's Fortran language server.
//
// It lays code out the way fprettify 0.3.7 does at its default settings
// (indent 3, whitespace level 2, no case changes, line length 132), byte for
// byte -- `just format-compare fortran` measures it. The rules were rebuilt
// from fprettify's documented and observed behaviour; no code was taken from
// it. Like fprettify it never re-wraps lines: an over-long line is pushed
// left to end at the limit, or left exactly as written when even that does
// not fit.
//
// It refuses (ok = false, text = the input) rather than return something it
// has not checked: fixed-form source (fprettify mangles it), input that is not
// UTF-8, the cases where fprettify itself gives up (bad `!&<`/`!&>` pairs,
// unbalanced continuations it cannot map back), and any result whose tokens,
// re-read by its own free-form lexer, differ from the input's.

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranFormatOptions {
    int width, indent;
    bool fixed_form;
} FortranFormatOptions;

typedef struct FortranFormatResult {
    bool ok;
    Str text, error;
    int error_line;
} FortranFormatResult;

FortranFormatResult fortran_format(StrView input, const FortranFormatOptions *options);
void fortran_format_result_free(FortranFormatResult *result);

#ifdef __cplusplus
}
#endif
