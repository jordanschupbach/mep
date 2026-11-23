#pragma once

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
// hold the same tokens as the input; otherwise Format refuses with an error,
// as it does for an unterminated string or comment or unbalanced brackets.
// Formatting its own output changes nothing.

#include <string>
#include <string_view>
#include <vector>

namespace swiftfmt {

struct Options {
    int width = 100;  // unused: lines are never broken
    int indent = 4;
};

struct Result {
    bool ok = false;
    std::string text;
    std::string error;
    int error_line = 0;  // 1-based; 0 when not tied to a line
};

/** @brief Formats Swift source; on failure `ok` is false and `text` is the input unchanged. */
Result Format(std::string_view src, const Options &opts = {});

// --- The lexer (shared with mep-swift-lsp) ---------------------------------------------

enum class TokKind {
    Identifier,  // a name, `escaped`, $0, $name; also a contextual keyword (get, set, actor, ...)
    Keyword,     // a reserved word (class, func, let, if, ...)
    Pound,       // #selector, #available, #file, ... (not the #if family)
    Attribute,   // @name
    Number,
    String,      // "...", """...""", #"..."#, with any interpolations inside it
    Regex,       // /.../ and #/.../#
    Operator,    // an operator (+, ->, ==, ..<, ?, !, ...)
    Punct,       // ( ) [ ] { } , ; : . \ and a lone @ or #
    Comment,     // // ... and /* ... */ (also a #! line)
    DocComment,  // /// ... and /** ... */
    Directive,   // a whole #if / #elseif / #else / #endif / #sourceLocation / #error / #warning line
    Newline,
};

struct Token {
    TokKind kind = TokKind::Punct;
    std::string_view text;
    size_t offset = 0;  // byte offset in the source
    int line = 0;       // 0-based line of the first character
    int col = 0;        // byte column
    int end_line = 0;   // line of the last character (strings and comments may span lines)
};

struct LexResult {
    std::vector<Token> toks;  // views into the source, newlines included
    std::string error;        // an unterminated string or comment ("" when none)
    int error_line = 0;       // 0-based
};

/** @brief Tokens of `src`; an unterminated literal or comment is reported and runs to the end. */
LexResult LexChecked(std::string_view src);
/** @brief Tokens of `src` (views into it), newlines included; never fails. */
std::vector<Token> Lex(std::string_view src);
/** @brief Whether `word` is a reserved Swift keyword. */
bool IsKeyword(std::string_view word);

}  // namespace swiftfmt
