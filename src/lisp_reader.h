#ifndef MEP_LISP_READER_H
#define MEP_LISP_READER_H

// The Common Lisp reader behind mep's own Common Lisp language server: a
// hand-written implementation of the standard readtable (CLHS 2.4)
// producing a small syntax tree with source ranges, plus the reader
// errors found on the way. the Lisp analyzer turns that tree into diagnostics
// and editor features; lisp_lsp_server.c puts it on the wire as
// `mep-lisp-lsp`.
//
// The language's own reader is the parser, and each implementation's
// reader lives inside a running image. A grammar approximation would
// disagree with that reader exactly where it
// matters -- `#\(` is a character and not an open paren, `a#b` is one
// symbol, `|foo bar|` is one symbol, `1.` is an integer and `.5` a
// float -- so this follows the standard's token and dispatch-macro
// rules directly.
//
// Scope, named rather than silently omitted:
//   - This reads *source*, not Lisp data. Symbols are not interned
//     anywhere and nothing is evaluated: `#.` keeps its form unevaluated
//     and `#+`/`#-` keep both the feature expression and the form, with
//     the form marked `conditional` so the analysis half can decide what
//     to do with code that may not exist on a given implementation.
//   - The readtable is the standard one. A file that installs reader
//     macros of its own (`set-dispatch-macro-character`,
//     named-readtables' `in-readtable`) reads differently in a real
//     image; the Lisp analyzer notices those files and stops reporting the
//     dispatch characters it does not know.
//   - *read-base* is 10 and readtable-case is :upcase, the defaults.
//     Symbol names are canonicalized the way that reader would (ASCII
//     upcased, escaped characters kept verbatim), and the original
//     spelling is kept alongside for display.
//   - Errors never stop the read. An unbalanced paren, a stray `)`, an
//     unterminated string or `#|` comment, an unknown `#` dispatch
//     character -- every one is recorded and the reader carries on,
//     because an editor sees broken code constantly and a server that
//     gave up at the first error would go blank while the user types.
//
// Positions are 0-based lines and 0-based *byte* columns, the convention
// every other mep server uses and what its LSP client reads.

#include "lisp_reader_tokens.h"
#include "lisp_reader_tree.h"

#define LISP_READER_MAX_NESTING 1000

/** @brief Parses one document supplied as lines. Release the result with lisp_reader_tree_free. */
LispReaderTree lisp_reader_read(const StrView *lines, size_t count);
bool lisp_reader_range_contains(LispReaderRange range, int line, int col);

#endif
