#ifndef MEP_SWIFT_FORMAT_H
#define MEP_SWIFT_FORMAT_H

// mep's own Swift formatter: the builtin behind `gf` in a .swift buffer
// (mep.format_swift) and textDocument/formatting in mep-swift-lsp.
//
// It changes only whitespace, never line breaks:
//   - every line re-indented from the bracket structure: one level per line
//     that opened an unclosed `{` `(` `[`; `case`/`default` at the level of
//     their `switch` and their statements one deeper; a statement continued
//     on the next line (a line ending in a binary operator, `,` or `:`, or
//     the next line starting with one or with a `.member` chain) one level
//     deeper, and the body of a `{` that ends such a continued header (a
//     multi-line `guard`/`if` condition) one level inside the statement's
//     first line; `#if`/`#else`/`#endif` branches each start from the
//     brackets open at their `#if`;
//   - one space around a binary operator written with no space on either
//     side (`a+b`, `x=1`, `(Int)->Int`; only `=`, the compound assignments,
//     `==` `!=` `===` `!==` `<=` `>=` `&&` `||` `??` `->` `+` `-` `*` `%`),
//     after a comma and after a `:` written against the next word
//     (`x:Int`), before a `{` written against the previous token; none
//     before a comma or semicolon, after `(` `[` or before `)` `]`; any other
//     run of blanks between two tokens collapsed to one, except before a
//     trailing comment;
//   - trailing whitespace removed, the file ending in one newline.
// Swift reads an operator's role from the whitespace around it (`a - b` and
// `a-b` are binary, `a -b` a prefix minus), so an operator with space on
// only one side is never touched, and the result is checked: every
// operator must keep its role (prefix, postfix, binary).
// Strings (also multi-line, raw and interpolated ones), regex literals,
// comments and `#if` lines are kept; a multi-line string's lines move with
// its first line (its closing `"""` with them, so its value is unchanged)
// and a block comment's lines likewise. The output is lexed again and must
// hold the same tokens as the input; otherwise the formatter refuses with an
// error, as it does for an unterminated string or comment or unbalanced
// brackets. Formatting its own output changes nothing.

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/str.h"

typedef struct SwiftFormatOptions {
    int width;   // unused: lines are never broken
    int indent;  // columns per level; outside 1..16 means 4
} SwiftFormatOptions;

#define SWIFT_FORMAT_OPTIONS_INIT {100, 4}

typedef struct SwiftFormatResult {
    bool ok;
    Str text;        // the formatted text; the input unchanged on failure
    Str error;
    int error_line;  // 1-based; 0 when not tied to a line
} SwiftFormatResult;

/** @brief Formats Swift source (NULL options: the defaults); free with swift_format_result_free. */
SwiftFormatResult swift_format_source(StrView src, const SwiftFormatOptions *options);
void swift_format_result_free(SwiftFormatResult *result);

// --- The lexer (shared with mep-swift-lsp) ---------------------------------------------

typedef enum SwiftTokKind {
    SWIFT_TOK_IDENTIFIER,   // a name, `escaped`, $0, $name; also a contextual keyword (get, set, actor, ...)
    SWIFT_TOK_KEYWORD,      // a reserved word (class, func, let, if, ...)
    SWIFT_TOK_POUND,        // #selector, #available, #file, ... (not the #if family)
    SWIFT_TOK_ATTRIBUTE,    // @name
    SWIFT_TOK_NUMBER,
    SWIFT_TOK_STRING,       // "...", """...""", #"..."#, with any interpolations inside it
    SWIFT_TOK_REGEX,        // /.../ and #/.../#
    SWIFT_TOK_OPERATOR,     // an operator (+, ->, ==, ..<, ?, !, ...)
    SWIFT_TOK_PUNCT,        // ( ) [ ] { } , ; : . \ and a lone @ or #
    SWIFT_TOK_COMMENT,      // // ... and /* ... */ (also a #! line)
    SWIFT_TOK_DOC_COMMENT,  // /// ... and /** ... */
    SWIFT_TOK_DIRECTIVE,    // a whole #if / #elseif / #else / #endif / #sourceLocation / #error / #warning line
    SWIFT_TOK_NEWLINE,
} SwiftTokKind;

typedef struct SwiftToken {
    SwiftTokKind kind;
    StrView text;     // a view into the lexed source
    size_t offset;    // byte offset in the source
    int line;         // 0-based line of the first character
    int col;          // byte column
    int end_line;     // line of the last character (strings and comments may span lines)
} SwiftToken;

typedef ARRAY(SwiftToken) SwiftTokenList;

typedef struct SwiftLexResult {
    SwiftTokenList toks;  // views into the source, newlines included
    Str error;            // an unterminated string or comment ("" when none)
    int error_line;       // 0-based
} SwiftLexResult;

/** @brief Tokens of `src`; an unterminated literal or comment is reported and runs to the end. */
SwiftLexResult swift_lex_checked(StrView src);
void swift_lex_result_free(SwiftLexResult *result);
/** @brief Tokens of `src` (views into it), newlines included; never fails. Free with array_free. */
SwiftTokenList swift_lex(StrView src);
/** @brief Whether `word` is a reserved Swift keyword. */
bool swift_is_keyword(StrView word);

#endif  // MEP_SWIFT_FORMAT_H
