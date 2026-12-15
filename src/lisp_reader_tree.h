#ifndef MEP_LISP_READER_TREE_H
#define MEP_LISP_READER_TREE_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LispReaderRange {
    int line, col, end_line, end_col;  // Zero-based lines and byte columns, end-exclusive.
} LispReaderRange;

typedef ARRAY(int) LispReaderIndices;

typedef enum LispReaderNodeKind {
    LISP_READER_ERROR,      // a token the reader could not make sense of; `text` is what was there
    LISP_READER_SYMBOL,     // see `name`/`package` below
    LISP_READER_NUMBER,     // `text` as written: 42, -1/2, 1.5d0, #x1F, #b101, #36rZZ
    LISP_READER_STRING,     // `text` as written (quotes included); `name` holds the decoded value
    LISP_READER_CHARACTER,  // `text` as written: #\a, #\Space, #\(
    LISP_READER_BIT_VECTOR,  // #*1011
    LISP_READER_LABEL_REF,   // #1#
    LISP_READER_LIST,       // ( ... ): kids are the elements; when `dotted`, the last kid is the cdr
    LISP_READER_VECTOR,     // #( ... ) or #3( ... ): kids are the elements
    LISP_READER_QUOTE,      // 'x            kids = {operand}
    LISP_READER_BACKQUOTE,  // `x            kids = {operand}
    LISP_READER_UNQUOTE,    // ,x            kids = {operand}
    LISP_READER_SPLICE,     // ,@x or ,.x    kids = {operand}
    LISP_READER_FUNCTION,   // #'x           kids = {operand}
    LISP_READER_READ_EVAL,   // #.x           kids = {operand}
    LISP_READER_FEATURE,    // #+f x / #-f x text = "#+" or "#-", kids = {feature expression, form}
    // Every other dispatch macro that takes a following form: #p"...",
    // #S(...), #2A(...), #c(...), #1=... -- `text` is the prefix exactly
    // as written ("#P", "#S", "#2A", "#C", "#1="), kids = {operand}.
    LISP_READER_DISPATCH,
} LispReaderNodeKind;

typedef struct LispReaderNode {
    LispReaderNodeKind kind;
    LispReaderRange range;
    // The original spelling for atoms; the prefix for the prefix kinds
    // ("'", "`", ",", ",@", "#'", "#.", "#+", "#P", ...).
    Str text;
    // Symbol: the canonical name the standard reader would intern --
    // unescaped ASCII upcased, `|...|` and `\` escapes resolved -- with
    // no package prefix. String: the decoded value.
    Str name;
    // Symbol: the canonical package prefix ("" for none, "KEYWORD" for a
    // leading colon, otherwise the upcased package name as written).
    Str package;
    int name_col;         // Symbol: byte column where the symbol-name part starts (after any prefix)
    bool internal;    // Symbol: written with `::`
    bool uninterned;  // Symbol: written `#:name`
    bool escaped;     // Symbol: contained a `|` or `\` escape
    bool dotted;      // List: the last kid is a dotted cdr
    // The form is the operand of a `#+`/`#-` feature expression, so it
    // only exists on implementations whose features satisfy it.
    bool conditional;
    int parent;  // index of the enclosing node, -1 at top level
    LispReaderIndices kids;
} LispReaderNode;

typedef struct LispReaderComment {
    LispReaderRange range;
    Str text;    // the whole comment, delimiters included
    bool block;  // `#| ... |#` rather than `;`
} LispReaderComment;

typedef struct LispReaderError {
    LispReaderRange range;
    // Stable id: "unbalanced-paren", "stray-close-paren",
    // "unterminated-string", "unterminated-comment",
    // "unterminated-escape", "unknown-dispatch", "bad-number",
    // "bad-symbol", "bad-dot", "unknown-character-name",
    // "comma-outside-backquote", "missing-form", "unreadable-object",
    // "too-deep".
    Str code;
    Str message;  // human wording, free to improve
} LispReaderError;

typedef struct LispReaderTree {
    ARRAY(LispReaderNode) nodes;
    LispReaderIndices top;
    ARRAY(LispReaderComment) comments;
    ARRAY(LispReaderError) errors;
} LispReaderTree;

/** @brief Nodes are referenced by index. Adding a node can invalidate borrowed pointers. */
int lisp_reader_tree_add_node(LispReaderTree *tree, LispReaderNodeKind kind, LispReaderRange range);
void lisp_reader_tree_add_child(LispReaderTree *tree, int parent, int child);
void lisp_reader_tree_add_root(LispReaderTree *tree, int node);
void lisp_reader_tree_add_comment(LispReaderTree *tree, LispReaderRange range, StrView text, bool block);
void lisp_reader_tree_add_error(LispReaderTree *tree, LispReaderRange range, StrView code, StrView message);
void lisp_reader_tree_free(LispReaderTree *tree);

#ifdef __cplusplus
}
#endif
#endif
