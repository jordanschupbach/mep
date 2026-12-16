#ifndef MEP_ORG_LSP_H
#define MEP_ORG_LSP_H

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/str.h"

// The analysis half of mep's own org-mode language server (the wire half
// is org_lsp_server.c, the `mep-org-lsp` binary; kBuiltinLsp's
// `org_ls` registry entry in builtin_lua.c is what spawns it).
//
// Deliberately raylib-free and I/O-light, for the same reason org_doc.h
// is: everything here is a pure function over plain lines (StrView arrays), so
// it is testable without a GL context, without a language-server client,
// and without a process (org_lsp_test.c drives all of it directly). The
// one exception is the on-disk existence check behind
// OrgLspOpts::check_files, which is why that is a flag rather than
// unconditional -- the test suite runs with it off.
//
// Scope, named rather than silently omitted (the same convention
// org_doc.h uses):
//   - This is a *linter plus completer*, not a full org parser producing
//     an AST. Nothing here builds an element tree; every check is a
//     line-oriented scan carrying a small structural state (the open
//     block stack, the open drawer, the current headline).
//   - Contents of a "literal" block (src/example/export/comment, and the
//     verbatim parts of verse) are never scanned for links, timestamps,
//     footnotes or emphasis: org treats them as literal text, and a help
//     page writing `[[file:x]]` inside `#+begin_example` to *show* the
//     syntax must not be told its link target is missing.
//   - Emphasis (`*bold*`, `/italic/`, ...) is never diagnosed. Org does
//     not treat an unmatched marker as an error -- it just renders
//     literally -- so every "unclosed emphasis" report would be a false
//     positive on ordinary prose.
//   - Table structure (column counts, `#+TBLFM:` references) is not
//     checked. Org tables are lenient about ragged rows and the formula
//     language is its own evaluator's business (formula.h).
//   - `#+SETUPFILE:` is not followed, so keywords/TODO sequences/macros
//     defined in another file are invisible here. A `#+TODO:` line in the
//     document itself is honored (via org_doc.h's org_parse_outline).
//
// Positions are 0-based lines and 0-based *byte* columns, not UTF-16 code
// units. That is what mep's own LSP client consumes (it feeds
// `range.start.character` straight to a byte column, see
// mep.lsp_render_diagnostics), and org_lsp_server.c declares
// `positionEncoding: "utf-8"` in its ServerCapabilities so a 3.17 client
// agrees rather than silently mis-scaling a line with non-ASCII in it.

// --- Options ----------------------------------------------------------

typedef struct OrgLspOpts {
    // Directory the document lives in. Relative `file:` link targets and
    // `#+INCLUDE:` paths resolve against this; empty disables both checks
    // regardless of `check_files`.
    StrView doc_dir;
    // Whether to touch the filesystem at all (missing `file:` link
    // target, missing `#+INCLUDE:` file). Off in tests, and off for an
    // unsaved buffer that has no directory to resolve against.
    bool check_files;
} OrgLspOpts;

// --- Diagnostics ------------------------------------------------------

// LSP DiagnosticSeverity, spelled out so callers don't have to remember
// which end of the scale is which.
typedef enum OrgLspSev {
    ORG_LSP_SEV_ERROR = 1,
    ORG_LSP_SEV_WARNING = 2,
    ORG_LSP_SEV_INFORMATION = 3,
    ORG_LSP_SEV_HINT = 4
} OrgLspSev;

typedef struct OrgLspDiag {
    int line;       // 0-based
    int col_start;  // 0-based byte column, half-open [col_start, col_end)
    int col_end;
    OrgLspSev severity;
    const char *code;  // a static string ("unclosed-block", ...)
    Str message;
} OrgLspDiag;

typedef ARRAY(OrgLspDiag) OrgLspDiagArray;

void org_lsp_diags_free(OrgLspDiagArray *diags);

/**
 * @brief Lints an org document, reporting structural and syntax problems.
 * @param lines the document's text, one entry per line (no trailing newlines)
 * @param n the number of lines
 * @param opts filesystem-resolution options (see OrgLspOpts)
 * @param out appended with every diagnostic found, in ascending (line, col_start) order
 */
void org_lsp_diagnostics(const StrView *lines, size_t n, const OrgLspOpts *opts, OrgLspDiagArray *out);

// --- Completion -------------------------------------------------------

// LSP CompletionItemKind, only the handful this server actually emits.
typedef enum OrgLspItemKind {
    ORG_LSP_KIND_TEXT = 1,
    ORG_LSP_KIND_METHOD = 2,
    ORG_LSP_KIND_FUNCTION = 3,
    ORG_LSP_KIND_FIELD = 5,
    ORG_LSP_KIND_VARIABLE = 6,
    ORG_LSP_KIND_CLASS = 7,
    ORG_LSP_KIND_MODULE = 9,
    ORG_LSP_KIND_PROPERTY = 10,
    ORG_LSP_KIND_VALUE = 12,
    ORG_LSP_KIND_ENUM = 13,
    ORG_LSP_KIND_KEYWORD = 14,
    ORG_LSP_KIND_SNIPPET = 15,
    ORG_LSP_KIND_COLOR = 16,
    ORG_LSP_KIND_FILE = 17,
    ORG_LSP_KIND_REFERENCE = 18,
    ORG_LSP_KIND_FOLDER = 19,
    ORG_LSP_KIND_ENUM_MEMBER = 20,
    ORG_LSP_KIND_CONSTANT = 21,
    ORG_LSP_KIND_STRUCT = 22,
    ORG_LSP_KIND_EVENT = 23,
    ORG_LSP_KIND_OPERATOR = 24,
} OrgLspItemKind;

typedef struct OrgLspItem {
    // What the list shows.
    Str label;
    // What replacing [replace_start, replace_end) with this produces.
    // Always single-line: mep's ed_accept_completion splices the text
    // into one Buffer line with a plain string insert, so an embedded
    // '\n' would corrupt the line model rather than open a new line. That
    // rules out multi-line "structure template" items (`<s TAB`'s full
    // begin/end pair); the `#+end_<name>` completion offered while a
    // block is open covers the same need one line at a time.
    Str insert_text;
    OrgLspItemKind kind;
    Str detail;         // short right-hand annotation
    Str documentation;  // longer plain-text explanation
    // Byte columns on the request's own line. Always aligned to the
    // alnum/underscore word immediately before the cursor, never wider:
    // mep's client ignores textEdit and replaces exactly that word (see
    // ed_update_completion_popup), so an item whose range reached back
    // over the `#+` would duplicate it.
    int replace_start;
    int replace_end;
} OrgLspItem;

typedef ARRAY(OrgLspItem) OrgLspItemArray;

void org_lsp_items_free(OrgLspItemArray *items);

/**
 * @brief Computes org-aware completions for a cursor position.
 * @param lines the document's text, one entry per line
 * @param n the number of lines
 * @param line 0-based cursor line
 * @param col 0-based cursor byte column
 * @param opts filesystem-resolution options (directory listing for `file:` link targets)
 * @param out appended with the candidates for this context, already filtered against the typed word
 * prefix; none where org offers nothing
 */
void org_lsp_completions(const StrView *lines, size_t n, int line, int col, const OrgLspOpts *opts, OrgLspItemArray *out);

// --- Hover ------------------------------------------------------------

typedef struct OrgLspHoverResult {
    bool found;
    Str text;   // plain text, possibly multi-line
    int line;   // range the hover applies to
    int col_start;
    int col_end;
} OrgLspHoverResult;

void org_lsp_hover_init(OrgLspHoverResult *h);
void org_lsp_hover_free(OrgLspHoverResult *h);

/**
 * @brief Explains the org construct under a cursor position (keyword, block, header argument, link, timestamp, entity).
 * @param lines the document's text, one entry per line
 * @param n the number of lines
 * @param line 0-based cursor line
 * @param col 0-based cursor byte column
 * @param out an initialized result, filled in with the explanation and the range it covers (left with
 * `found == false` when there is none)
 */
void org_lsp_hover(const StrView *lines, size_t n, int line, int col, OrgLspHoverResult *out);

// --- Document symbols -------------------------------------------------

typedef struct OrgLspSym {
    Str name;
    Str detail;          // TODO keyword / priority / tags, when present
    int line_start;      // whole subtree, for the symbol's `range`
    int line_end;
    int sel_col_start;   // the title text itself, for `selectionRange`
    int sel_col_end;
    int parent;          // index into the returned array, -1 for top level
} OrgLspSym;

typedef ARRAY(OrgLspSym) OrgLspSymArray;

void org_lsp_symbols_free(OrgLspSymArray *syms);

/**
 * @brief Lists every headline as a document symbol, in document order with parent links.
 * @param lines the document's text, one entry per line
 * @param n the number of lines
 * @param out appended with one symbol per headline
 */
void org_lsp_symbols(const StrView *lines, size_t n, OrgLspSymArray *out);

// --- Folding ----------------------------------------------------------

typedef struct OrgLspFoldRange {
    int start_line;
    int end_line;
    const char *kind;  // "" (a plain region) or "comment"
} OrgLspFoldRange;

typedef ARRAY(OrgLspFoldRange) OrgLspFoldRangeArray;

/**
 * @brief Computes folding ranges for headline subtrees, blocks and drawers.
 * @param lines the document's text, one entry per line
 * @param n the number of lines
 * @param out appended with every foldable range, in ascending start-line order
 */
void org_lsp_folds(const StrView *lines, size_t n, OrgLspFoldRangeArray *out);

// --- Definition -------------------------------------------------------

typedef struct OrgLspLoc {
    bool found;
    // Absolute path of the target file, or "" meaning "this document".
    Str path;
    int line;
    int col;
} OrgLspLoc;

void org_lsp_location_init(OrgLspLoc *loc);
void org_lsp_location_free(OrgLspLoc *loc);

/**
 * @brief Resolves the link under a cursor position to a location (an internal headline/target/name, or another file).
 * @param lines the document's text, one entry per line
 * @param n the number of lines
 * @param line 0-based cursor line
 * @param col 0-based cursor byte column
 * @param opts filesystem-resolution options (`doc_dir` anchors a relative `file:` target)
 * @param out an initialized location, filled in (left with `found == false` when the link resolves nowhere)
 */
void org_lsp_definition(const StrView *lines, size_t n, int line, int col, const OrgLspOpts *opts, OrgLspLoc *out);

// --- Shared vocabulary (exposed for tests and for hover) ---------------

// One entry of the server's built-in org vocabulary: a keyword, block
// name, header argument, `#+OPTIONS:` switch, `#+STARTUP:` word or node
// property, with the one-line explanation hover and completion both show.
// (Plain data, one type for both languages.)
typedef struct OrgLspVocabEntry {
    const char *name;
    const char *detail;
    const char *doc;
} OrgLspVocabEntry;

/** @brief The `#+KEYWORD:` vocabulary (document/export keywords), canonical uppercase; `*n` gets its length. */
const OrgLspVocabEntry *org_lsp_keyword_vocab(size_t *n);
/** @brief The `#+begin_...`/`#+end_...` block-name vocabulary, canonical lowercase. */
const OrgLspVocabEntry *org_lsp_block_vocab(size_t *n);
/** @brief The babel `:header-argument` vocabulary (names carry no leading colon). */
const OrgLspVocabEntry *org_lsp_header_arg_vocab(size_t *n);
/** @brief The `#+OPTIONS:` switch vocabulary (names carry their trailing colon, e.g. "toc:"). */
const OrgLspVocabEntry *org_lsp_option_vocab(size_t *n);
/** @brief The `#+STARTUP:` word vocabulary. */
const OrgLspVocabEntry *org_lsp_startup_vocab(size_t *n);
/** @brief The node-property vocabulary for a `:PROPERTIES:` drawer (names carry no colons). */
const OrgLspVocabEntry *org_lsp_property_vocab(size_t *n);
/** @brief The babel source languages mep can execute (mep.org_babel_langs' own key set). */
const OrgLspVocabEntry *org_lsp_babel_lang_vocab(size_t *n);
/** @brief The `\name` entity vocabulary (names carry no leading backslash). */
const OrgLspVocabEntry *org_lsp_entity_vocab(size_t *n);

#endif  // MEP_ORG_LSP_H
