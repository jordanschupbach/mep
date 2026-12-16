#pragma once

// TODO.org's "r formatter": mep's own R source formatter, with no
// dependency on an external binary -- no `air`, no `styler`, no R
// installation at all. Everything from tokenizing to line breaking is
// in this module, the same "keep dependencies to an absolute minimum"
// ethos as spell.h's in-house checker and the in-house PDF stack.
//
// The style is tidyverse/air's: two-space indent, spaces around binary
// operators (except the tight ones -- ^ : :: ::: $ @), `<-` for
// assignment, double-quoted strings, and an 80-column margin that calls,
// argument lists and operator chains are broken across lines to respect.
// Formatting is width-driven rather than layout-preserving: the input's
// own line breaks inside an expression are discarded and recomputed, so
// the same code always comes out the same way. What *is* preserved is
// everything the parse tree cannot re-derive -- comments (with their
// attachment to the construct they precede or trail), and blank lines
// between statements (collapsed to at most one).
//
// Safety: Format() never returns text it is not sure about. A file it
// cannot parse comes back unchanged with `ok == false` and the offending
// line in `error`, and even a file it *can* parse is re-tokenized after
// formatting and compared against the input token-for-token (see
// r_format_tokens_equivalent) -- a mismatch means a formatter bug, and the
// original text is returned rather than a mangled buffer.

#include "base/str.h"

typedef struct {
    int width, indent;
} RFFormatOptions;

typedef struct {
    bool ok;
    Str text, error;
    int error_line;
} RFFormatResult;

/* A null options pointer selects width 80 and indentation 2.
 * The caller owns the result's text and error. */
RFFormatResult r_format(StrView source, const RFFormatOptions *options);

