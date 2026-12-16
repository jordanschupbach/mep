#ifndef MEP_RUST_LSP_H
#define MEP_RUST_LSP_H

// The analysis half of mep's own Rust language server (the wire half is
// rust_lsp_server.c, the `mep-rust-lsp` binary; the `rust_ls` entry
// in the builtin LSP table spawns it). Everything here is a function of the
// document text plus the workspace index, so the whole server is testable
// without a client (rust_lsp_test.c). Positions are 0-based lines and 0-based
// byte columns (`positionEncoding: "utf-8"`).
//
//   diagnostics   the parser's (rust_parse.h, rustc's messages);
//   declarations  items of the document and of the workspace's Cargo packages
//                 (workspace members and path dependencies; target/, build
//                 trees and symlinks are not walked) and MEP_RUST_PATH, with
//                 their /// docs (rust_lsp_index.h); the standard library from
//                 rust_lsp_vocab.h;
//   types         receivers are typed from `let x: T`, `let x = T::new(..)`,
//                 `= recv.method(..)` through the declared return type, `?`,
//                 `.unwrap()` / `.expect(..)`, fields, parameters, `self`,
//                 `for x in v`, `if let Some(x) = ..`, Deref targets, chains;
//   features      completion (members after `.`, items after `::`, else
//                 scope + items + keywords), hover, signature help,
//                 definition (into other files), references/rename
//                 (document-wide, by name), outline, folding, formatting.
//
// Memory: a query takes an Arena; what it returns (and every string in it)
// lives in that arena, or borrows the document or the static std tables, so
// it stays valid until the arena is freed and the document released.

#include <stdbool.h>
#include <stddef.h>

#include "base/mem.h"
#include "base/str.h"

typedef struct RustLspRange {
    int line, col, end_line, end_col;
} RustLspRange;

typedef struct RustLspDocument RustLspDocument;

/** @brief Parses and analyses a document (`path` its file, "" if none); every query below runs on
 *  the result. `lines` may be NULL or empty (one empty line). Release with rust_lsp_document_free. */
RustLspDocument *rust_lsp_analyze(const StrList *lines, StrView path);
void rust_lsp_document_free(RustLspDocument *doc);
/** @brief The document's lines (as analysed). */
const StrList *rust_lsp_document_lines(const RustLspDocument *doc);

// --- The workspace index --------------------------------------------------------------

/**
 * @brief Indexes the Cargo packages under `roots`: a root's Cargo.toml, its workspace members and
 * path dependencies (a root without one: every .rs file below it), plus MEP_RUST_PATH entries.
 * target/, build/, CMake trees, dot directories and symlinks are not walked. Replaces the index.
 */
void rust_lsp_set_workspace(const StrView *roots, size_t count);
/** @brief Indexes the Cargo workspace holding FILE when it is not indexed yet (a file opened from elsewhere). */
void rust_lsp_ensure_indexed(StrView file);
/** @brief Adds (or re-reads) one file in the index, e.g. after it was saved. */
void rust_lsp_index_file(StrView path);
/** @brief The number of items in the index (tests, diagnostics). */
size_t rust_lsp_index_size(void);

/**
 * @brief Markdown documentation of NAME (`DataFrame`, `DataFrame::select`, `datamunge::DataFrame`,
 * `select`, `Vec::push`, `println`): the matching items with signature and docs; a type also lists
 * its members. With `line` >= 0 and `doc`, NAME's occurrence on that line is resolved first (so
 * `df.select` finds the select of df's type). "" when nothing matches. `doc` may be NULL.
 */
StrView rust_lsp_doc_for(Arena *arena, StrView name, const RustLspDocument *doc, int line);

typedef struct RustLspOutlineRow {
    StrView kind;       // mod struct enum trait impl fn method field variant const static type macro
    StrView name;       // for an impl: its self type
    StrView signature;  // the declaration's header, whitespace collapsed
    StrView summary;    // the doc's first sentence
    int line;           // 0-based
    int depth;
} RustLspOutlineRow;

typedef struct RustLspOutlineRows {
    RustLspOutlineRow *items;
    size_t len, cap;
} RustLspOutlineRows;

/** @brief The document's items in order, for the UI mode's Members panel (`--outline FILE`). */
RustLspOutlineRows rust_lsp_outline(Arena *arena, const RustLspDocument *doc);

/** @brief The cargo command line for FILE (`cd PKG && cargo run --example x`), "" without a Cargo.toml. Owned. */
Str rust_lsp_cargo_command(StrView file, StrView verb);

// --- Diagnostics ------------------------------------------------------------------

typedef enum RustLspSeverity {
    RUST_LSP_SEVERITY_ERROR = 1,
    RUST_LSP_SEVERITY_WARNING = 2,
    RUST_LSP_SEVERITY_INFORMATION = 3,
    RUST_LSP_SEVERITY_HINT = 4,
} RustLspSeverity;

typedef struct RustLspDiagnostic {
    RustLspRange range;
    RustLspSeverity severity;
    StrView code;  // stable id: syntax-error, ...
    StrView message;
    bool unnecessary;  // LSP DiagnosticTag.Unnecessary
    bool deprecated;   // LSP DiagnosticTag.Deprecated
} RustLspDiagnostic;

/** @brief The document's diagnostics (owned by the document); `*count` receives their number. */
const RustLspDiagnostic *rust_lsp_diagnostics(const RustLspDocument *doc, size_t *count);
/** @brief Appends `path:line:col: severity: message [code]`, 1-based, as `--lint` prints it. */
void rust_lsp_format_diagnostic(Str *out, StrView path, const RustLspDiagnostic *d);
/** @brief Whether a diagnostic makes `--lint` exit non-zero (an error or a warning). */
bool rust_lsp_diagnostic_fails(const RustLspDiagnostic *d);

// --- Completion / hover / signature help -------------------------------------------

typedef enum RustLspKind {
    RUST_LSP_KIND_TEXT = 1,
    RUST_LSP_KIND_METHOD = 2,
    RUST_LSP_KIND_FUNCTION = 3,
    RUST_LSP_KIND_FIELD = 5,
    RUST_LSP_KIND_VARIABLE = 6,
    RUST_LSP_KIND_CLASS = 7,
    RUST_LSP_KIND_INTERFACE = 8,
    RUST_LSP_KIND_MODULE = 9,
    RUST_LSP_KIND_PROPERTY = 10,
    RUST_LSP_KIND_VALUE = 12,
    RUST_LSP_KIND_ENUM = 13,
    RUST_LSP_KIND_KEYWORD = 14,
    RUST_LSP_KIND_SNIPPET = 15,
    RUST_LSP_KIND_ENUM_MEMBER = 20,
    RUST_LSP_KIND_CONSTANT = 21,
    RUST_LSP_KIND_STRUCT = 22,
    RUST_LSP_KIND_TYPE_PARAMETER = 25,
} RustLspKind;

typedef struct RustLspCompletionItem {
    StrView label;
    StrView insert_text;
    RustLspKind kind;
    StrView detail;
    StrView documentation;
    int replace_start, replace_end;  // byte columns on the request's line
} RustLspCompletionItem;

typedef struct RustLspCompletionItems {
    RustLspCompletionItem *items;
    size_t len, cap;
} RustLspCompletionItems;

RustLspCompletionItems rust_lsp_completions(Arena *arena, const RustLspDocument *doc, int line, int col);

typedef struct RustLspHoverInfo {
    bool found;
    StrView text;  // markdown
    RustLspRange range;
} RustLspHoverInfo;

RustLspHoverInfo rust_lsp_hover(Arena *arena, const RustLspDocument *doc, int line, int col);

typedef struct RustLspStrings {
    StrView *items;
    size_t len, cap;
} RustLspStrings;

typedef struct RustLspSignatureHelp {
    bool found;
    StrView label;
    RustLspStrings params;  // substrings of label
    StrView documentation;
    int active_param;
} RustLspSignatureHelp;

RustLspSignatureHelp rust_lsp_signature_at(Arena *arena, const RustLspDocument *doc, int line, int col);

// --- Navigation -------------------------------------------------------------------------

typedef struct RustLspLocation {
    StrView path;  // "" for the document itself
    RustLspRange range;
} RustLspLocation;

typedef struct RustLspLocations {
    RustLspLocation *items;
    size_t len, cap;
} RustLspLocations;

RustLspLocations rust_lsp_definition(Arena *arena, const RustLspDocument *doc, int line, int col);

typedef struct RustLspReference {
    RustLspRange range;
    bool is_definition;
} RustLspReference;

typedef struct RustLspReferences {
    RustLspReference *items;
    size_t len, cap;
} RustLspReferences;

RustLspReferences rust_lsp_references(Arena *arena, const RustLspDocument *doc, int line, int col);

typedef struct RustLspTextEdit {
    RustLspRange range;
    StrView new_text;
} RustLspTextEdit;

typedef struct RustLspTextEdits {
    RustLspTextEdit *items;
    size_t len, cap;
} RustLspTextEdits;

typedef struct RustLspRenameTarget {
    bool found;
    RustLspRange range;
    StrView placeholder;
} RustLspRenameTarget;

RustLspRenameTarget rust_lsp_prepare_rename(Arena *arena, const RustLspDocument *doc, int line, int col);
/** @brief The edits renaming the name at (line, col) to `new_name`; on failure none, and `*error`
 *  is set to the reason (it is left alone on success). */
RustLspTextEdits rust_lsp_rename(Arena *arena, const RustLspDocument *doc, int line, int col, StrView new_name,
                                 Str *error);

// --- Outline / folding --------------------------------------------------------------------

typedef enum RustLspSymbolKind {
    RUST_LSP_SYMBOL_FILE = 1,
    RUST_LSP_SYMBOL_MODULE = 2,
    RUST_LSP_SYMBOL_NAMESPACE = 3,
    RUST_LSP_SYMBOL_CLASS = 5,
    RUST_LSP_SYMBOL_METHOD = 6,
    RUST_LSP_SYMBOL_PROPERTY = 7,
    RUST_LSP_SYMBOL_FIELD = 8,
    RUST_LSP_SYMBOL_ENUM = 10,
    RUST_LSP_SYMBOL_INTERFACE = 11,
    RUST_LSP_SYMBOL_FUNCTION = 12,
    RUST_LSP_SYMBOL_VARIABLE = 13,
    RUST_LSP_SYMBOL_CONSTANT = 14,
    RUST_LSP_SYMBOL_STRING = 15,
    RUST_LSP_SYMBOL_NUMBER = 16,
    RUST_LSP_SYMBOL_BOOLEAN = 17,
    RUST_LSP_SYMBOL_ARRAY = 18,
    RUST_LSP_SYMBOL_OBJECT = 19,
    RUST_LSP_SYMBOL_KEY = 20,
    RUST_LSP_SYMBOL_NULL = 21,
    RUST_LSP_SYMBOL_ENUM_MEMBER = 22,
    RUST_LSP_SYMBOL_STRUCT = 23,
    RUST_LSP_SYMBOL_TYPE_PARAMETER = 26,
} RustLspSymbolKind;

typedef struct RustLspSymbol {
    StrView name;
    StrView detail;
    RustLspSymbolKind kind;
    RustLspRange range;
    RustLspRange sel_range;
    int parent;  // index of the enclosing symbol, -1 for none
} RustLspSymbol;

typedef struct RustLspSymbols {
    RustLspSymbol *items;
    size_t len, cap;
} RustLspSymbols;

RustLspSymbols rust_lsp_symbols(Arena *arena, const RustLspDocument *doc);

typedef struct RustLspFold {
    int start_line, end_line;
    const char *kind;  // "", "comment" or "imports"
} RustLspFold;

typedef struct RustLspFolds {
    RustLspFold *items;
    size_t len, cap;
} RustLspFolds;

RustLspFolds rust_lsp_folds(Arena *arena, const RustLspDocument *doc);

// --- Formatting ------------------------------------------------------------------------------

/**
 * @brief The formatter as one edit over the changed lines; none when already formatted. With `path`,
 * the crate's edition (rust_format_edition_for) and the nearest rustfmt.toml / .rustfmt.toml's
 * `max_width`, `tab_spaces` and `edition` apply. On failure none, and `*error` is set to the reason
 * (it is left alone on success; a failure without a reason leaves it empty).
 */
RustLspTextEdits rust_lsp_format(Arena *arena, const StrList *lines, int width, Str *error, StrView path);

#endif  // MEP_RUST_LSP_H
