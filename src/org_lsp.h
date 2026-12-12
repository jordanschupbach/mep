#ifndef MEP_ORG_LSP_H
#define MEP_ORG_LSP_H

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/str.h"

// The analysis half of mep's own org-mode language server (the wire half
// is org_lsp_server.c, the `mep-org-lsp` binary; kBuiltinLsp's
// `org_ls` registry entry in main.cpp is what spawns it).
//
// Deliberately raylib-free and I/O-light, for the same reason org_doc.h
// is: everything here is a pure function over plain lines (StrView arrays), so
// it is testable without a GL context, without a language-server client,
// and without a process (org_lsp_test.cpp drives all of it directly). The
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

#ifdef __cplusplus
extern "C" {
#endif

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
    // Always single-line: mep's Editor::AcceptCompletion splices the text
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
    // Editor::UpdateCompletionPopup), so an item whose range reached back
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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The old names and std:: signatures for org_lsp_test.cpp and
// mepml_lsp.cpp; see the C declarations above for what each does.

#include <string>
#include <vector>

#include "base/cxx_shim.h"

struct OrgLspOptions {
    std::string doc_dir;      // see OrgLspOpts
    bool check_files = true;
};

enum class OrgLspSeverity {
    Error = ORG_LSP_SEV_ERROR,
    Warning = ORG_LSP_SEV_WARNING,
    Information = ORG_LSP_SEV_INFORMATION,
    Hint = ORG_LSP_SEV_HINT
};

struct OrgLspDiagnostic {
    int line = 0;       // 0-based
    int col_start = 0;  // 0-based byte column, half-open [col_start, col_end)
    int col_end = 0;
    OrgLspSeverity severity = OrgLspSeverity::Error;
    std::string code;
    std::string message;
};

enum class OrgLspKind {
    Text = ORG_LSP_KIND_TEXT,
    Method = ORG_LSP_KIND_METHOD,
    Function = ORG_LSP_KIND_FUNCTION,
    Field = ORG_LSP_KIND_FIELD,
    Variable = ORG_LSP_KIND_VARIABLE,
    Class = ORG_LSP_KIND_CLASS,
    Module = ORG_LSP_KIND_MODULE,
    Property = ORG_LSP_KIND_PROPERTY,
    Value = ORG_LSP_KIND_VALUE,
    Enum = ORG_LSP_KIND_ENUM,
    Keyword = ORG_LSP_KIND_KEYWORD,
    Snippet = ORG_LSP_KIND_SNIPPET,
    Color = ORG_LSP_KIND_COLOR,
    File = ORG_LSP_KIND_FILE,
    Reference = ORG_LSP_KIND_REFERENCE,
    Folder = ORG_LSP_KIND_FOLDER,
    EnumMember = ORG_LSP_KIND_ENUM_MEMBER,
    Constant = ORG_LSP_KIND_CONSTANT,
    Struct = ORG_LSP_KIND_STRUCT,
    Event = ORG_LSP_KIND_EVENT,
    Operator = ORG_LSP_KIND_OPERATOR,
};

struct OrgLspCompletionItem {
    std::string label;        // see OrgLspItem
    std::string insert_text;
    OrgLspKind kind = OrgLspKind::Keyword;
    std::string detail;
    std::string documentation;
    int replace_start = 0;
    int replace_end = 0;
};

struct OrgLspHoverInfo {
    bool found = false;
    std::string text;  // plain text, possibly multi-line
    int line = 0;      // range the hover applies to
    int col_start = 0;
    int col_end = 0;
};

struct OrgLspSymbol {
    std::string name;
    std::string detail;     // TODO keyword / priority / tags, when present
    int line_start = 0;     // whole subtree, for the symbol's `range`
    int line_end = 0;
    int sel_col_start = 0;  // the title text itself, for `selectionRange`
    int sel_col_end = 0;
    int parent = -1;        // index into the returned vector, -1 for top level
};

struct OrgLspFold {
    int start_line = 0;
    int end_line = 0;
    std::string kind;  // "" (a plain region) or "comment"
};

struct OrgLspLocation {
    bool found = false;
    std::string path;  // absolute path of the target file, or "" meaning "this document"
    int line = 0;
    int col = 0;
};

namespace orglspshim {

inline OrgLspOpts ToC(const OrgLspOptions &o) {
    OrgLspOpts c;
    c.doc_dir = mepc::sv(o.doc_dir);
    c.check_files = o.check_files;
    return c;
}

inline std::vector<OrgLspVocabEntry> Copy(const OrgLspVocabEntry *(*get)(size_t *)) {
    size_t n = 0;
    const OrgLspVocabEntry *v = get(&n);
    return std::vector<OrgLspVocabEntry>(v, v + n);
}

}  // namespace orglspshim

inline std::vector<OrgLspDiagnostic> OrgLspDiagnostics(const std::vector<std::string> &lines, const OrgLspOptions &opts) {
    const std::vector<StrView> v = mepc::views(lines);
    const OrgLspOpts o = orglspshim::ToC(opts);
    OrgLspDiagArray diags = ARRAY_INIT;
    org_lsp_diagnostics(v.data(), v.size(), &o, &diags);
    std::vector<OrgLspDiagnostic> out;
    out.reserve(diags.len);
    for (size_t i = 0; i < diags.len; i++) {
        OrgLspDiagnostic d;
        d.line = diags.items[i].line;
        d.col_start = diags.items[i].col_start;
        d.col_end = diags.items[i].col_end;
        d.severity = static_cast<OrgLspSeverity>(diags.items[i].severity);
        d.code = diags.items[i].code;
        d.message = mepc::to_std(diags.items[i].message);
        out.push_back(std::move(d));
    }
    org_lsp_diags_free(&diags);
    return out;
}

inline std::vector<OrgLspCompletionItem> OrgLspCompletions(const std::vector<std::string> &lines, int line, int col,
                                                           const OrgLspOptions &opts) {
    const std::vector<StrView> v = mepc::views(lines);
    const OrgLspOpts o = orglspshim::ToC(opts);
    OrgLspItemArray items = ARRAY_INIT;
    org_lsp_completions(v.data(), v.size(), line, col, &o, &items);
    std::vector<OrgLspCompletionItem> out;
    out.reserve(items.len);
    for (size_t i = 0; i < items.len; i++) {
        const OrgLspItem &c = items.items[i];
        OrgLspCompletionItem it;
        it.label = mepc::to_std(c.label);
        it.insert_text = mepc::to_std(c.insert_text);
        it.kind = static_cast<OrgLspKind>(c.kind);
        it.detail = mepc::to_std(c.detail);
        it.documentation = mepc::to_std(c.documentation);
        it.replace_start = c.replace_start;
        it.replace_end = c.replace_end;
        out.push_back(std::move(it));
    }
    org_lsp_items_free(&items);
    return out;
}

inline OrgLspHoverInfo OrgLspHover(const std::vector<std::string> &lines, int line, int col) {
    const std::vector<StrView> v = mepc::views(lines);
    OrgLspHoverResult h;
    org_lsp_hover_init(&h);
    org_lsp_hover(v.data(), v.size(), line, col, &h);
    OrgLspHoverInfo out;
    out.found = h.found;
    out.text = mepc::to_std(h.text);
    out.line = h.line;
    out.col_start = h.col_start;
    out.col_end = h.col_end;
    org_lsp_hover_free(&h);
    return out;
}

inline std::vector<OrgLspSymbol> OrgLspSymbols(const std::vector<std::string> &lines) {
    const std::vector<StrView> v = mepc::views(lines);
    OrgLspSymArray syms = ARRAY_INIT;
    org_lsp_symbols(v.data(), v.size(), &syms);
    std::vector<OrgLspSymbol> out;
    out.reserve(syms.len);
    for (size_t i = 0; i < syms.len; i++) {
        const OrgLspSym &c = syms.items[i];
        OrgLspSymbol s;
        s.name = mepc::to_std(c.name);
        s.detail = mepc::to_std(c.detail);
        s.line_start = c.line_start;
        s.line_end = c.line_end;
        s.sel_col_start = c.sel_col_start;
        s.sel_col_end = c.sel_col_end;
        s.parent = c.parent;
        out.push_back(std::move(s));
    }
    org_lsp_symbols_free(&syms);
    return out;
}

inline std::vector<OrgLspFold> OrgLspFolds(const std::vector<std::string> &lines) {
    const std::vector<StrView> v = mepc::views(lines);
    OrgLspFoldRangeArray folds = ARRAY_INIT;
    org_lsp_folds(v.data(), v.size(), &folds);
    std::vector<OrgLspFold> out;
    out.reserve(folds.len);
    for (size_t i = 0; i < folds.len; i++) {
        out.push_back({folds.items[i].start_line, folds.items[i].end_line, folds.items[i].kind});
    }
    array_free(&folds);
    return out;
}

inline OrgLspLocation OrgLspDefinition(const std::vector<std::string> &lines, int line, int col,
                                       const OrgLspOptions &opts) {
    const std::vector<StrView> v = mepc::views(lines);
    const OrgLspOpts o = orglspshim::ToC(opts);
    OrgLspLoc loc;
    org_lsp_location_init(&loc);
    org_lsp_definition(v.data(), v.size(), line, col, &o, &loc);
    OrgLspLocation out;
    out.found = loc.found;
    out.path = mepc::to_std(loc.path);
    out.line = loc.line;
    out.col = loc.col;
    org_lsp_location_free(&loc);
    return out;
}

inline const std::vector<OrgLspVocabEntry> &OrgLspKeywordVocab() {
    static const std::vector<OrgLspVocabEntry> v = orglspshim::Copy(org_lsp_keyword_vocab);
    return v;
}
inline const std::vector<OrgLspVocabEntry> &OrgLspBlockVocab() {
    static const std::vector<OrgLspVocabEntry> v = orglspshim::Copy(org_lsp_block_vocab);
    return v;
}
inline const std::vector<OrgLspVocabEntry> &OrgLspHeaderArgVocab() {
    static const std::vector<OrgLspVocabEntry> v = orglspshim::Copy(org_lsp_header_arg_vocab);
    return v;
}
inline const std::vector<OrgLspVocabEntry> &OrgLspOptionVocab() {
    static const std::vector<OrgLspVocabEntry> v = orglspshim::Copy(org_lsp_option_vocab);
    return v;
}
inline const std::vector<OrgLspVocabEntry> &OrgLspStartupVocab() {
    static const std::vector<OrgLspVocabEntry> v = orglspshim::Copy(org_lsp_startup_vocab);
    return v;
}
inline const std::vector<OrgLspVocabEntry> &OrgLspPropertyVocab() {
    static const std::vector<OrgLspVocabEntry> v = orglspshim::Copy(org_lsp_property_vocab);
    return v;
}
inline const std::vector<OrgLspVocabEntry> &OrgLspBabelLangVocab() {
    static const std::vector<OrgLspVocabEntry> v = orglspshim::Copy(org_lsp_babel_lang_vocab);
    return v;
}
inline const std::vector<OrgLspVocabEntry> &OrgLspEntityVocab() {
    static const std::vector<OrgLspVocabEntry> v = orglspshim::Copy(org_lsp_entity_vocab);
    return v;
}

#endif  // __cplusplus

#endif  // MEP_ORG_LSP_H
