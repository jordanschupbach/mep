#ifndef MEP_CLOJURE_READER_H
#define MEP_CLOJURE_READER_H

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/str.h"
#include "clojure_reader_tree.h"

// The Clojure reader behind mep's own Clojure language server: a
// hand-written implementation of clojure.lang.LispReader producing a
// small syntax tree with source ranges, plus the reader errors found on
// the way. clojure_lsp.c turns the tree into diagnostics and editor
// features; clojure_lsp_server.c puts it on the wire as
// `mep-clojure-lsp`.
//
// It follows LispReader's own rules, not a grammar's approximation of
// them: what ends a token (`a#b'c` is one symbol, `a"b` two forms), which
// tokens are invalid (`a:`, `:a/`, `08`, `1.5.5`), how `\` reads a
// character (`\(` is one, `\abc` an error), what a map must hold (an even
// number of forms, no two equal keys -- after `#?` has chosen its
// branch), and every reader macro. Its error messages are the JVM
// reader's own words, checked against Clojure 1.12 on a corpus of real
// code and damaged copies of it (tools/clojure_reader_check.clj).
//
// Scope, named rather than silently omitted:
//   - It reads source, it evaluates nothing: `#=(...)` keeps its form,
//     a tagged literal (`#inst "..."`) keeps its tag and value unchecked,
//     and `::alias/kw` is kept as written -- whether the alias exists is
//     the analysis's question, not the reader's.
//   - Reader conditionals keep every branch (the analysis looks at all of
//     them); the checks that depend on the platform -- a map's size and
//     duplicate keys -- are made the way the JVM reads it, with the :clj
//     branch (else :default).
//   - Errors never stop the read. An unclosed form, a stray closer, an
//     unterminated string -- every one is recorded and the reader carries
//     on, because an editor sees broken code constantly. A `(` at column 0
//     inside an unclosed top-level form is taken as where the missing
//     closers belong, so one forgotten `)` does not swallow the file.
//
// Positions are 0-based lines and 0-based byte columns.

#ifdef __cplusplus
extern "C" {
#endif

enum { CLJ_MAX_NESTING = 1000 };

typedef struct CljRange {
    int line, col, end_line, end_col;
} CljRange;

// One form. Kinds (CljNodeKind, clojure_reader_tree.h): ERROR a token the
// reader could not make sense of (`text` is what was there); SYMBOL and
// KEYWORD `ns`/`name` (a keyword without its colons, `auto_resolve` for
// `::`); NUMBER, CHARACTER, REGEX `text` as written; STRING `text` as
// written, `name` the decoded value; LIST/VECTOR/MAP/SET/FN collections
// (a map's kids alternate key, value); QUOTE, SYNTAX_QUOTE, UNQUOTE,
// UNQUOTE_SPLICING, DEREF, VAR, READ_EVAL and TAGGED (`text` the tag) hold
// their form as their one kid; READ_COND(_SPLICING) kids alternate feature
// keyword, form; NS_MAP `text` the prefix ("#:ns"), kids alternate key,
// value.
typedef struct CljNode {
    CljNodeKind kind;
    CljRange range;
    Str text, ns, name;
    bool auto_resolve;
    int parent;                 // the enclosing node, -1 at top level
    CljNodeIndices kids;
    CljNodeIndices meta;        // ^meta forms applied to this node, in source order
} CljNode;

typedef struct CljComment {
    CljRange range;
    Str text;  // `;...` or `#!...`
} CljComment;

typedef struct CljReadError {
    CljRange range;
    // Stable id: "eof", "unmatched-delimiter", "odd-map", "duplicate-key",
    // "invalid-token", "invalid-number", "invalid-character",
    // "string-escape", "eof-string", "eof-regex", "no-dispatch",
    // "bad-metadata", "metadata-target", "read-cond", "splice",
    // "nested-fn", "arg-literal", "symbolic-value", "ns-map",
    // "unreadable", "reader-tag", "regex", "too-deep".
    const char *code;
    Str message;  // the JVM reader's message
} CljReadError;

typedef struct CljReadResult {
    ARRAY(CljNode) nodes;          // the arena
    CljNodeIndices top;            // top-level forms, in order
    CljNodeIndices discarded;      // forms read and dropped by #_ (and their own subtrees)
    ARRAY(CljComment) comments;
    ARRAY(CljReadError) errors;
} CljReadResult;

/** @brief Reports whether (line, col) lies inside a range, end-exclusive. */
bool clj_range_contains(CljRange r, int line, int col);
/** @brief Reports whether (line, col) lies inside a range or right at its end. */
bool clj_range_touches(CljRange r, int line, int col);

/**
 * @brief Reads Clojure source into a syntax tree, recording and recovering from every reader error.
 * @param lines the document, one entry per line (no trailing newlines)
 * @param recover close an unclosed top-level form at the next `(def...` at column 0 (false: read on to the
 *        end of the file, as the JVM reader does -- for comparing with it)
 */
CljReadResult clj_read(const StrView *lines, size_t count, bool recover);
void clj_read_result_free(CljReadResult *result);

/** @brief Borrows a node by index (-1 or out of range yields a shared empty node). */
const CljNode *clj_at(const CljReadResult *r, int index);

/**
 * @brief The forms a collection holds the way the JVM reads it: `#?(...)` replaced by its :clj (else
 *        :default) branch or dropped, `#?@(...)` spliced. The caller frees the array.
 */
CljNodeIndices clj_read_effective_kids(const CljReadResult *r, int node);

/** @brief Reports whether a node is the symbol `name` with no namespace (or `clojure.core/name`). */
bool clj_is_symbol(const CljNode *n, const char *name);

#ifdef __cplusplus
}
#endif

#endif  // MEP_CLOJURE_READER_H
