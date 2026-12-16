#ifndef MEP_SCHEME_READER_H
#define MEP_SCHEME_READER_H

#include "base/arena_array.h"
#include "base/str.h"

// The Scheme reader behind mep's own Scheme language server (scheme_lsp.h)
// and formatter (scheme_format.h): a hand-written reader that makes the
// decisions Guile's `read` makes (Guile 3.0's ice-9/read.scm, with its
// default read options: square brackets on, no keyword prefix, no curly
// infix), producing a small syntax tree with source ranges, the comments,
// and the reader errors.
//
// Guile is the oracle (tools/scheme_read_check.py runs this reader and
// Guile's `read` over a corpus and its damaged copies): a file this reader
// rejects is one Guile rejects, with the same message at the same
// line:column. Two things follow from reading the way Guile does rather
// than the way a report's grammar reads:
//   - a token is a number when Guile's string->number accepts it and a
//     symbol otherwise (`1+`, `...`, `->x`, `vars'` are symbols: `'` is
//     not a delimiter), so only `#`-prefixed numbers (`#x1G`) are errors;
//   - `#!r6rs`, `#!fold-case`, `#!no-fold-case`, `#!curly-infix` and
//     `#!curly-infix-and-bracket-lists` change the reader for the rest of
//     the file, any other `#!` opens a comment that runs to `!#`, and
//     Guix's G-expression syntax (`#~` `#$` `#$@` `#+` `#+@`) is read as
//     `(guix gexp)` installs it.
//
// Errors do not stop the read: Guile stops at the first one, which is what
// `first_error` reports, but an editor sees broken code constantly, so the
// reader recovers (a stray `)` is skipped, a list left open at the end of
// the file is closed) and keeps building the tree.
//
// Positions are 0-based lines and 0-based *byte* columns.

typedef struct {
    int line, col, end_line, end_col;
} SchemeRange;
typedef enum {
    SCM_ERROR,
    SCM_SYMBOL,
    SCM_NUMBER,
    SCM_STRING,
    SCM_CHARACTER,
    SCM_BOOLEAN,
    SCM_KEYWORD,
    SCM_NIL,
    SCM_BIT_VECTOR,
    SCM_LIST,
    SCM_VECTOR,
    SCM_BYTEVECTOR,
    SCM_PREFIX
} SchemeNodeKind;
typedef ARRAY(int) SchemeIndices;
typedef struct {
    SchemeNodeKind kind;
    SchemeRange range;
    StrView text, name;
    char open;
    bool dotted, closed;
    int parent;
    SchemeIndices kids;
} SchemeNode;
typedef enum {
    SCM_COMMENT_LINE,
    SCM_COMMENT_BLOCK,
    SCM_COMMENT_DATUM,
    SCM_COMMENT_SHEBANG,
    SCM_COMMENT_DIRECTIVE
} SchemeCommentKind;
typedef struct {
    SchemeCommentKind kind;
    SchemeRange range;
    int datum;
} SchemeComment;
typedef struct {
    SchemeRange range;
    // Guile uses one-based character columns with eight-column tab stops.
    int guile_line, guile_col;
    StrView message, code;
} SchemeReadError;
enum { SCHEME_MAX_NESTING = 1000 };
// The result owns its source and nodes. References between nodes are
// indices so growing the node array does not invalidate child links.
typedef struct {
    Arena arena;
    ARRAY(SchemeNode) nodes;
    SchemeIndices top;
    ARRAY(SchemeComment) comments;
    ARRAY(SchemeReadError) errors;
    bool fold_case, r6rs;
} SchemeReadResult;
bool scheme_range_contains(SchemeRange r, int line, int col);
SchemeReadResult scheme_read(StrView text);
void scheme_read_free(SchemeReadResult *result);
const SchemeNode *scheme_at(const SchemeReadResult *result, int index);
bool scheme_is_number(StrView token);
bool scheme_number_out_of_range(StrView token, long *exponent);
#endif
