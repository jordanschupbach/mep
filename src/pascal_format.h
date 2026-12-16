#pragma once

// mep's own Pascal formatter (Free Pascal, Delphi): the builtin behind `gf` in
// a .pas/.pp/.lpr/.dpr/.inc buffer (mep.format_pascal) and
// textDocument/formatting in mep-pascal-lsp.
//
// It changes only whitespace, never line breaks:
//   - every line re-indented (two spaces a level by default) from the block
//     structure: `begin`/`try`/`case`/`repeat`/`asm` ... `end`/`until`, with
//     `except`/`finally` and a case's `else` at the level of their block;
//     class, record, object and interface bodies with their visibility
//     sections (`private`, `public`, ...) at the level of the type and the
//     members one deeper; `uses`/`type`/`var`/`const`/`label` sections with
//     their declarations one deeper; a routine's `var` and `begin` at the
//     level of its header, nested routines one deeper; the single statement
//     after a `then`/`do`/`else` (or a case label) ending a line one level
//     deeper, a `begin` on the next line at the level of the statement, an
//     `else` at the level of its `if`; a statement continued on the next line
//     one level deeper, and one level per line that opened an unclosed `(` or
//     `[`;
//   - `:=` and the compound assignments get a space on each side when written
//     with none (`a:=b`), a comma one space after it, and no blank before a
//     comma or semicolon;
//   - trailing whitespace removed (tabs in indentation too), the file ending
//     in one newline.
// Comments, strings and `{$...}` directive lines are kept as written (a
// directive line keeps its indentation; the lines of a block comment move with
// its first line); `asm` blocks are not touched. `{$IF...}`/`{$ELSE}` branches
// each start from the structure open at their `{$IF...}`. The output is lexed
// again and must hold the same tokens as the input; otherwise Format refuses
// with an error, as it does for an unterminated string or comment or an `end`
// with no block. Formatting its own output changes nothing.
//
// Pascal is case-insensitive: keywords are recognised in any case.

#include "base/str.h"

typedef struct PascalFormatOptions {
    int width /* default: 100 */;
    int indent /* default: 2 */;
} PascalFormatOptions;

typedef struct PascalFormatResult {
    bool ok;
    Str text, error;
    int error_line;
} PascalFormatResult;

/** The result owns the formatted text, or the original input and a diagnostic on failure. */
void pascal_format(StrView source, const PascalFormatOptions *options, PascalFormatResult *result);
void pascal_format_result_free(PascalFormatResult *result);

