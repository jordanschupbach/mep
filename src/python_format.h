#ifndef MEP_PYTHON_FORMAT_H
#define MEP_PYTHON_FORMAT_H

// mep's own in-house Python code formatter -- TODO.org's "python formatter"
// ("I'd like an inhouse version of a formatter for python ... entirely
// inhouse"). Nothing here shells out: there is no `black`, no `ruff format`,
// and no Python interpreter. The C formatter uses the project's base
// string and array utilities.
//
// What it is modeled on is black, because black's output is what a Python
// buffer is expected to look like: 4-space indents, double quotes, 88-column
// lines, one argument per line with a trailing comma once a call has to be
// exploded, two blank lines around top-level defs. Where this differs from
// black is in *how* it gets there, and that difference bounds what it can do.
// black parses Python into a full lib2to3 syntax tree and reformats the tree;
// this reformats the *token stream* -- tokenize, group into logical lines,
// re-render each one under a spacing table, split the ones that are too long
// at their brackets. That is enough for the overwhelming majority of real
// code and it is dramatically less machinery, but it means constructs whose
// formatting depends on knowing the grammar rather than the token shape are
// deliberately left alone rather than guessed at. The known gaps, so nobody
// has to rediscover them:
//
//   - No "invisible parens". black wraps a too-long `return a and b` or
//     `x = a + b` in parentheses it invents in order to split it. This never
//     invents brackets, so an over-long line with no bracket in it is emitted
//     over-long rather than restructured.
//   - No `match`/`case` splitting. They are soft keywords (`match = 1` is a
//     valid assignment), so telling a match *statement* from a name needs the
//     grammar; both are left as written rather than risk mangling the latter.
//   - Backslash continuations are joined into their logical line and re-split
//     at brackets; a logical line that only fits *because* of a backslash
//     stays long rather than have the backslash re-invented.
//   - Comments are normalized and kept attached to the token they follow, but
//     are not moved between lines the way black's comment placement does.
//
// Safety is the other half of the design. A formatter that silently changes
// what code *means* is far worse than no formatter at all, so Format() never
// returns text it has not proof-read: the output is re-tokenized and its
// token stream compared against the input's (VerifyEquivalent, modulo exactly
// the normalizations this is allowed to make -- whitespace, string quoting,
// numeric literal case, and the trailing commas an exploded bracket gains).
// Any mismatch, like any tokenizer error, is reported as a failure with the
// original text left untouched. The caller ("gf" via mep.format_python) shows
// the message and does not write the buffer.

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int line_length, indent_width;
    bool normalize_strings, normalize_numbers, verify;
} PythonFormatOptions;

typedef struct {
    bool ok;
    Str text, error;
    int error_line;
} PythonFormatResult;

PythonFormatOptions python_format_defaults(void);
PythonFormatResult python_format(StrView source, PythonFormatOptions opts);
PythonFormatResult python_format_realign(StrView source, PythonFormatOptions opts);
void python_format_result_free(PythonFormatResult *result);

#ifdef __cplusplus
}
#endif
#endif
