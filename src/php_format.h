#pragma once

// mep's own PHP formatter: the builtin behind `gf` in a .php buffer
// (mep.format_php) and textDocument/formatting in mep-php-lsp.
//
// It changes only whitespace, never line breaks (PSR-12's layout where a
// line's breaks already are):
//   - every line re-indented from the bracket structure: one level per line
//     that opened an unclosed `{` `(` `[` `#[`, a statement continued on the
//     next line one level deeper (a method chain, a long expression, a
//     multi-line `implements` list), `case`/`default` one level inside a
//     switch and their statements one more, the alternative syntax
//     (`if (...):` ... `endif;`) like braces; a braced namespace's body
//     indented only when the file already indents it;
//   - one space around binary operators (`=`, `=>`, `.`, `??`, `&&`, ...),
//     after commas, after `if`/`foreach`/`while`/`switch`/`catch`/`match`,
//     between the words of a declaration and after a cast; none inside
//     brackets, before `(` of a call, around `->`, `?->`, `::`, after unary
//     operators and `...`, before `:` of a return type, named argument or
//     `case`, inside `declare(strict_types=1)`;
//   - trailing whitespace removed, the file ending in one newline.
// Where PHP's spacing is a matter of taste it is left as written (`fn ()`
// vs `fn()`, `function ()` vs `function()`, `&` and `|`, which are also
// by-reference and union-type markers), only runs of blanks collapsed.
// Strings, heredocs/nowdocs, inline HTML before the first `<?php` and after
// the last `?>`, and comments are kept: a block comment's lines move with
// its first line. A file mixing PHP with HTML (a template: `?>` ... `<?php`)
// is refused. The output is lexed again and must hold the same tokens as
// the input; otherwise Format refuses with an error. Formatting its own
// output changes nothing.

#include "base/defaults.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PhpFormatOptions {
    int width MEP_DEFAULT(120);
    int indent MEP_DEFAULT(4);
} PhpFormatOptions;

typedef struct {
    bool ok;
    Str text, error;
    int error_line;
} PhpFormatResult;

void php_format(StrView source, const PhpFormatOptions *options, PhpFormatResult *result);
void php_format_result_free(PhpFormatResult *result);

#ifdef __cplusplus
}
#include <string>
#include <string_view>
#include <vector>

namespace phpfmt {

using Options = PhpFormatOptions;

struct Result {
    bool ok = false;
    std::string text;
    std::string error;
    int error_line = 0;  // 1-based; 0 when not tied to a line
};

/** @brief Formats PHP source; on failure `ok` is false and `text` is the input unchanged. */
Result Format(std::string_view src, const Options &opts = {});

// --- The lexer (shared with mep-php-lsp) ---------------------------------------------

enum class TokKind {
    InlineHtml,  // text outside <?php ... ?>
    OpenTag,     // <?php, <?=, <?
    CloseTag,    // ?>
    Variable,    // $name
    Name,        // a name, qualified (Foo\Bar, \Foo) or not; also a keyword used as a name (after -> :: function const)
    Keyword,     // a reserved word (lower-case in `lower`)
    Number,
    String,      // '...', "...", `...`
    Heredoc,     // <<<ID ... ID and <<<'ID' ... ID (the whole literal)
    Comment,     // // ..., # ..., /* ... */
    DocComment,  // /** ... */
    Operator,    // operators and punctuation (also #[ and $)
    Newline,
};

struct Token {
    TokKind kind = TokKind::Operator;
    std::string_view text;
    size_t offset = 0;  // byte offset in the source
    int line = 0;       // 0-based line of the first character
    int col = 0;        // byte column
    int end_line = 0;   // line of the last character (strings, comments, heredocs may span lines)
};

/** @brief Tokens of `src` (views into it), newlines included; never fails. Starts in HTML mode. */
std::vector<Token> Lex(std::string_view src);
/** @brief The same, starting in PHP mode (a fragment of code without `<?php`). */
std::vector<Token> LexCode(std::string_view src);
/** @brief Whether `word` is a reserved PHP keyword (case-insensitive). */
bool IsKeyword(std::string_view word);
/** @brief Lower-case ASCII copy. */
std::string Lower(std::string_view s);

}  // namespace phpfmt

#endif  // __cplusplus
