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

#include "base/defaults.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PascalFormatOptions {
    int width MEP_DEFAULT(100);
    int indent MEP_DEFAULT(2);
} PascalFormatOptions;

typedef struct PascalFormatResult {
    bool ok;
    Str text, error;
    int error_line;
} PascalFormatResult;

/** The result owns the formatted text, or the original input and a diagnostic on failure. */
void pascal_format(StrView source, const PascalFormatOptions *options, PascalFormatResult *result);
void pascal_format_result_free(PascalFormatResult *result);

#ifdef __cplusplus
}

// --- C++ shim
#include <string>
#include <string_view>
#include <vector>

namespace pasfmt {

using Options = PascalFormatOptions;

struct Result {
    bool ok = false;
    std::string text;
    std::string error;
    int error_line = 0;  // 1-based; 0 when not tied to a line
};

/** @brief Formats Pascal source; on failure `ok` is false and `text` is the input unchanged. */
Result Format(std::string_view src, const Options &opts = {});

// --- The lexer (shared with mep-pascal-lsp) ---------------------------------------------

enum class TokKind {
    Identifier,  // a name or a keyword (Pascal's directives are contextual: see IsReserved); &name too
    Number,      // 12, 1.5e3, $FF, %101, &17
    String,      // 'text' (with '' inside)
    Char,        // #10, #$0A
    Operator,    // := += -= *= /= <= >= <> .. + - * / = < > @ ^ **
    Punct,       // ( ) [ ] , ; : .
    Comment,     // // ..., { ... }, (* ... *)
    DocComment,  // /// ..., {** ... }, (** ... *)
    Directive,   // {$...} and (*$...*)
    Newline,
};

struct Token {
    TokKind kind = TokKind::Punct;
    std::string_view text;
    size_t offset = 0;  // byte offset in the source
    int line = 0;       // 0-based line of the first character
    int col = 0;        // byte column
    int end_line = 0;   // line of the last character (comments may span lines)
};

struct LexResult {
    std::vector<Token> toks;  // views into the source, newlines included
    std::string error;        // an unterminated string or comment ("" when none)
    int error_line = 0;       // 0-based
};

/** @brief Tokens of `src`; an unterminated literal or comment is reported and runs to the end of its line/file. */
LexResult LexChecked(std::string_view src);
/** @brief Tokens of `src` (views into it), newlines included; never fails. */
std::vector<Token> Lex(std::string_view src);
/** @brief Lower-cased ASCII copy of `s` (Pascal names compare case-insensitively). */
std::string Lower(std::string_view s);
/** @brief Whether `word` (any case) is a reserved word of Free Pascal's objfpc mode (`begin`, `class`, `of`, ...). */
bool IsReserved(std::string_view word);

}  // namespace pasfmt

#endif  // __cplusplus
