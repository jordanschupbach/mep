#ifndef MEP_MEPML_LSP_H
#define MEP_MEPML_LSP_H

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// The analysis half of mep's own mepml language server (the wire half is
// mepml_lsp_server.c, the `mep-mepml-lsp` binary; kBuiltinLsp's
// `mepml_ls` registry entry in builtin_lua.c is what spawns it).
//
// Everything here is a pure function over the document's lines, answered
// from mepml_doc.h's own parser -- the same one the editor renders from
// and the exporters write from -- so the server can never disagree with
// the rest of mep about what a document means. mepml_lsp_test.c drives
// all of it directly, with no process and no JSON-RPC client.
//
// What the server knows, beyond the parser's own structural diagnostics:
//   - Cross-references: citation keys (\cite / \citep against \citation
//     entries, including those of @imported files), heading anchors
//     (`[text|#anchor]` against the headings' slugs), footnotes.
//   - The filesystem, when MepmlLspOpts::check_files is on: \image and
//     \import paths, relative link targets, figures a code block wrote.
//   - Document structure: headings (nested), figures, tables and code
//     blocks as symbols; the same fold ranges the editor folds.
//
// Scope, named rather than silently omitted:
//   - Code inside a code block is not analysed: that is its own language's
//     business (a server for that language, or running it).
//   - Maths is not parsed. TeX is checked by the renderer that typesets
//     it; a syntax error there shows up where the formula is drawn.
//   - Nothing is spell- or grammar-checked.
//
// Positions are 0-based lines and 0-based *byte* columns, not UTF-16 code
// units, the same convention as org_lsp.h (and the server declares
// `positionEncoding: "utf-8"`).
//
// C conventions: a document is `const StrView *lines, size_t n`; result
// lists are appended to (initialize them empty), result structs are filled
// (initialize them with their _init). Free each with its _free.

// --- Options ----------------------------------------------------------

typedef struct MepmlLspOpts {
    // The document's own absolute path. \import and relative paths resolve
    // against its directory; empty (an unsaved buffer) turns off every
    // check that would need one.
    StrView doc_path;
    // Whether to touch the filesystem at all (\import expansion, missing
    // images and link targets, path completion). Off in tests.
    bool check_files;
} MepmlLspOpts;

// --- Diagnostics ------------------------------------------------------

typedef enum MepmlLspSev {
    MEPML_LSP_ERROR = 1,
    MEPML_LSP_WARNING = 2,
    MEPML_LSP_INFORMATION = 3,
    MEPML_LSP_HINT = 4,
} MepmlLspSev;

typedef struct MepmlLspDiag {
    int line;       // 0-based
    int col_start;  // 0-based byte column, half-open [col_start, col_end)
    int col_end;
    MepmlLspSev severity;
    // Stable machine-readable id ("unknown-citation", "unclosed-code",
    // ...), the LSP Diagnostic.code; tests and code actions key off it.
    Str code;
    Str message;
} MepmlLspDiag;

typedef struct MepmlLspDiags {
    MepmlLspDiag *items;
    size_t len;
    size_t cap;
} MepmlLspDiags;
void mepml_lsp_diags_free(MepmlLspDiags *l);

/**
 * @brief Lints a mepml document: the parser's structural problems plus cross-reference and filesystem checks.
 * Every diagnostic, in ascending (line, col_start) order, is appended to *out.
 */
void mepml_lsp_diagnostics(const StrView *lines, size_t n, const MepmlLspOpts *opts, MepmlLspDiags *out);

// --- Completion -------------------------------------------------------

// LSP CompletionItemKind, the ones this server emits.
typedef enum MepmlLspItemKind {
    MEPML_LSP_KIND_TEXT = 1,
    MEPML_LSP_KIND_FUNCTION = 3,
    MEPML_LSP_KIND_FIELD = 5,
    MEPML_LSP_KIND_VARIABLE = 6,
    MEPML_LSP_KIND_MODULE = 9,
    MEPML_LSP_KIND_PROPERTY = 10,
    MEPML_LSP_KIND_VALUE = 12,
    MEPML_LSP_KIND_KEYWORD = 14,
    MEPML_LSP_KIND_COLOR = 16,
    MEPML_LSP_KIND_FILE = 17,
    MEPML_LSP_KIND_REFERENCE = 18,
    MEPML_LSP_KIND_FOLDER = 19,
    MEPML_LSP_KIND_CONSTANT = 21,
} MepmlLspItemKind;

typedef struct MepmlLspItem {
    Str label;
    // What replaces [replace_start, replace_end) on the request's line.
    // Single-line, and aligned to the letters/digits/underscores right
    // before the cursor -- mep's client replaces exactly that word (see
    // org_lsp.h) -- so completing `squares.pn` inserts only what follows
    // the word being typed.
    Str insert_text;
    MepmlLspItemKind kind;
    Str detail;
    Str documentation;
    int replace_start;
    int replace_end;
} MepmlLspItem;

typedef struct MepmlLspItems {
    MepmlLspItem *items;
    size_t len;
    size_t cap;
} MepmlLspItems;
void mepml_lsp_items_free(MepmlLspItems *l);

/**
 * @brief Completions for a cursor position: directives, inline commands, citation keys, colours, fonts, heading anchors, paths, metadata keys, callout keywords, code languages and options.
 * The candidates, already filtered against what has been typed, are appended to *out. `opts`'s
 * filesystem resolution lets path completion list the document's directory.
 */
void mepml_lsp_completions(const StrView *lines, size_t n, int line, int col, const MepmlLspOpts *opts, MepmlLspItems *out);

// --- Hover ------------------------------------------------------------

// mepml_lsp_hover_init: not found, all zero.
typedef struct MepmlLspHoverResult {
    bool found;
    Str text;  // plain text, possibly multi-line
    int line;
    int col_start;
    int col_end;
} MepmlLspHoverResult;
void mepml_lsp_hover_init(MepmlLspHoverResult *h);
void mepml_lsp_hover_free(MepmlLspHoverResult *h);

/**
 * @brief Explains what is under the cursor: a citation's entry, a footnote, a link's target, a colour, a directive, a metadata key, a code block, a heading.
 * Fills *out (the explanation and the range it covers), or leaves `found` false.
 */
void mepml_lsp_hover(const StrView *lines, size_t n, int line, int col, const MepmlLspOpts *opts, MepmlLspHoverResult *out);

// --- Locations: definition, references, rename --------------------------

// mepml_lsp_loc_init: not found, all zero.
typedef struct MepmlLspLoc {
    bool found;
    Str path;  // absolute path of another file, "" for this document
    int line;
    int col_start;
    int col_end;
} MepmlLspLoc;
void mepml_lsp_loc_init(MepmlLspLoc *l);
void mepml_lsp_loc_free(MepmlLspLoc *l);

/**
 * @brief Where the thing under the cursor is defined: a citation's \citation entry (here or in an imported file), a link's heading or file, an \import/\image file.
 */
void mepml_lsp_definition(const StrView *lines, size_t n, int line, int col, const MepmlLspOpts *opts, MepmlLspLoc *out);

typedef struct MepmlLspRef {
    int line;
    int col_start;
    int col_end;
    bool is_definition;  // the \citation key / the heading title itself
} MepmlLspRef;

// mepml_lsp_ref_set_init: not found, empty.
typedef struct MepmlLspRefSet {
    bool found;
    struct {
        MepmlLspRef *items;
        size_t len;
        size_t cap;
    } refs;  // document order
    // Non-empty when the thing can be found but not renamed here (a
    // citation defined in an @imported file), saying why.
    Str rename_blocked_reason;
    // What a rename replaces each reference's range with, given the new
    // name (a heading's links take its slug, its title the name itself).
    bool is_heading;
} MepmlLspRefSet;
void mepml_lsp_ref_set_init(MepmlLspRefSet *s);
void mepml_lsp_ref_set_free(MepmlLspRefSet *s);

/**
 * @brief Every mention of the citation key or heading under the cursor in this document (the \cite uses and the \citation entry; the heading and every link to its anchor).
 */
void mepml_lsp_references(const StrView *lines, size_t n, int line, int col, const MepmlLspOpts *opts, MepmlLspRefSet *out);

typedef struct MepmlLspEdit {
    int start_line, start_col;
    int end_line, end_col;
    Str new_text;  // may contain '\n'
} MepmlLspEdit;

typedef struct MepmlLspEdits {
    MepmlLspEdit *items;
    size_t len;
    size_t cap;
} MepmlLspEdits;
void mepml_lsp_edits_free(MepmlLspEdits *l);

/**
 * @brief The edits renaming the citation key or heading under the cursor, appended to *out.
 * `new_name` is the new key, or the heading's new title (its links follow the new slug). When the
 * rename is refused nothing is appended and *error (when not NULL) is set to why.
 */
void mepml_lsp_rename(const StrView *lines, size_t n, int line, int col, StrView new_name, const MepmlLspOpts *opts,
                      Str *error, MepmlLspEdits *out);

// --- Structure ----------------------------------------------------------

// LSP SymbolKind, the ones this server emits.
typedef enum MepmlLspSymKind {
    MEPML_LSP_SYM_MODULE = 2,
    MEPML_LSP_SYM_NAMESPACE = 3,
    MEPML_LSP_SYM_FUNCTION = 12,
    MEPML_LSP_SYM_ARRAY = 18,
    MEPML_LSP_SYM_OBJECT = 19,
    MEPML_LSP_SYM_KEY = 20,
    MEPML_LSP_SYM_STRUCT = 23,
} MepmlLspSymKind;

typedef struct MepmlLspSym {
    Str name;
    Str detail;
    MepmlLspSymKind kind;
    int line_start;  // the whole construct (a heading: its section)
    int line_end;
    int sel_line;  // the name itself
    int sel_col_start;
    int sel_col_end;
    int parent;  // index into the returned list, -1 at top level
} MepmlLspSym;

typedef struct MepmlLspSyms {
    MepmlLspSym *items;
    size_t len;
    size_t cap;
} MepmlLspSyms;
void mepml_lsp_syms_free(MepmlLspSyms *l);

/**
 * @brief Headings (nested by depth) with the figures, tables and code blocks of each section under it.
 */
void mepml_lsp_symbols(const StrView *lines, size_t n, MepmlLspSyms *out);

typedef struct MepmlLspFoldRange {
    int start_line;
    int end_line;
    const char *kind;  // "" or "comment"
} MepmlLspFoldRange;

typedef struct MepmlLspFoldList {
    MepmlLspFoldRange *items;
    size_t len;
    size_t cap;
} MepmlLspFoldList;

/**
 * @brief Fold ranges: heading sections, document headers, code blocks, citations, display maths, tables, lists and comment runs -- the editor's own folds.
 */
void mepml_lsp_folds(const StrView *lines, size_t n, MepmlLspFoldList *out);

// --- Code actions and formatting ------------------------------------------

typedef struct MepmlLspAction {
    Str title;
    const char *kind;  // "quickfix" or "source"
    MepmlLspEdits edits;
    // The diagnostic code this action fixes, "" for one that fixes none.
    Str fixes;
} MepmlLspAction;

typedef struct MepmlLspActions {
    MepmlLspAction *items;
    size_t len;
    size_t cap;
} MepmlLspActions;
void mepml_lsp_actions_free(MepmlLspActions *l);

/**
 * @brief The fixes on offer for the cursor's line: add a missing \citation entry, correct a misspelt directive, anchor or colour, pad a ragged table, align a table, rename @printbibliography.
 */
void mepml_lsp_code_actions(const StrView *lines, size_t n, int line, const MepmlLspOpts *opts, MepmlLspActions *out);

/**
 * @brief Formats the document: every table's pipes lined up (honouring column alignment) and ragged rows padded. Nothing else is touched.
 * One edit per table whose text changes is appended; none when the document is already formatted.
 */
void mepml_lsp_format(const StrView *lines, size_t n, MepmlLspEdits *out);

// --- Style sheets (.mepss) ---------------------------------------------
// The same server answers for a mepml style sheet (docs/mepml-spec/style.md):
// `lines` is the sheet's text.

/**
 * @brief What is wrong in a sheet: what its parser could not use (an unknown property, a value a property does not take, a malformed selector), and selectors naming an element or a part mepml has none of.
 */
void mepss_lsp_diagnostics(const StrView *lines, size_t n, MepmlLspDiags *out);
/**
 * @brief Completion in a sheet: element names, `[attributes]` and their values, `::parts` and `:states` in a selector; property names and each property's values (colour functions, theme groups, colour names) in a rule; media tags after `@media`.
 */
void mepss_lsp_completions(const StrView *lines, size_t n, int line, int col, MepmlLspItems *out);
/**
 * @brief Explains the property, part or function under the cursor.
 */
void mepss_lsp_hover(const StrView *lines, size_t n, int line, int col, MepmlLspHoverResult *out);

#endif  // MEP_MEPML_LSP_H
