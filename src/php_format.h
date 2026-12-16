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

#include "base/str.h"

typedef struct PhpFormatOptions {
    int width /* default: 120 */;
    int indent /* default: 4 */;
} PhpFormatOptions;

typedef struct {
    bool ok;
    Str text, error;
    int error_line;
} PhpFormatResult;

void php_format(StrView source, const PhpFormatOptions *options, PhpFormatResult *result);
void php_format_result_free(PhpFormatResult *result);

