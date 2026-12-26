#ifndef MEP_HASKELL_FORMAT_H
#define MEP_HASKELL_FORMAT_H

// mep's Haskell formatter, in ormolu's style (help/formatting.org). It prints
// the file from its tree-sitter-haskell parse, the way ormolu prints GHC's
// AST: a construct that sat on one line stays on one line, one that spanned
// several is laid out vertically, indentation is in steps of two, imports
// are sorted and merged, LANGUAGE pragmas are split and sorted. There are
// no options: ormolu has none that change layout.
//
// The result is checked before it is returned: the output is parsed again
// and must give the same tree (modulo the changes the formatter makes on
// purpose: import order, pragma splitting, commas, parentheses around a
// single constraint) and the same comments. A file with a syntax error, a
// CPP directive, or anything the check rejects is refused: ok is false,
// error says why and the caller keeps the buffer unchanged.

#include "base/str.h"

typedef struct HaskellFormatResult {
    bool ok;
    Str text;
    Str error;
    int error_line; // 1-based; 0 when the refusal has no line
} HaskellFormatResult;

/** @brief Formats Haskell source; free the result with haskell_format_free. */
HaskellFormatResult haskell_format(StrView source);
void haskell_format_free(HaskellFormatResult *result);

#endif
