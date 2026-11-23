#ifndef MEP_RUST_LSP_H
#define MEP_RUST_LSP_H

// The analysis half of mep's own Rust language server (the wire half is
// rust_lsp_server.cpp, the `mep-rust-lsp` binary; the `rust_ls` entry
// in main.cpp's kBuiltinLsp spawns it). Everything here is a function of the
// document text plus the workspace index, so the whole server is testable
// without a client (rust_lsp_test.cpp). Positions are 0-based lines and 0-based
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

#include <memory>
#include <string>
#include <vector>

struct RustLspRange {
    int line = 0, col = 0, end_line = 0, end_col = 0;
};

class RustLspDocument;

/** @brief Parses and analyses a document (`path` its file, "" if none); every query below runs on the result. */
std::shared_ptr<const RustLspDocument> RustLspAnalyze(const std::vector<std::string> &lines,
                                                      const std::string &path = "");

// --- The workspace index --------------------------------------------------------------

/**
 * @brief Indexes the Cargo packages under `roots`: a root's Cargo.toml, its workspace members and
 * path dependencies (a root without one: every .rs file below it), plus MEP_RUST_PATH entries.
 * target/, build/, CMake trees, dot directories and symlinks are not walked. Replaces the index.
 */
void RustLspSetWorkspace(const std::vector<std::string> &roots);
/** @brief Indexes the Cargo workspace holding FILE when it is not indexed yet (a file opened from elsewhere). */
void RustLspEnsureIndexed(const std::string &file);
/** @brief Adds (or re-reads) one file in the index, e.g. after it was saved. */
void RustLspIndexFile(const std::string &path);
/** @brief The number of items in the index (tests, diagnostics). */
size_t RustLspIndexSize();

/**
 * @brief Markdown documentation of NAME (`DataFrame`, `DataFrame::select`, `datamunge::DataFrame`,
 * `select`, `Vec::push`, `println`): the matching items with signature and docs; a type also lists
 * its members. With `line` >= 0 and `doc`, NAME's occurrence on that line is resolved first (so
 * `df.select` finds the select of df's type). "" when nothing matches.
 */
std::string RustLspDocFor(const std::string &name, const RustLspDocument *doc, int line = -1);

struct RustLspOutlineRow {
    std::string kind;       // mod struct enum trait impl fn method field variant const static type macro
    std::string name;       // for an impl: its self type
    std::string signature;  // the declaration's header, whitespace collapsed
    std::string summary;    // the doc's first sentence
    int line = 0;           // 0-based
    int depth = 0;
};

/** @brief The document's items in order, for the UI mode's Members panel (`--outline FILE`). */
std::vector<RustLspOutlineRow> RustLspOutline(const RustLspDocument &doc);

/** @brief The cargo command line for FILE (`cd PKG && cargo run --example x`), "" without a Cargo.toml. */
std::string RustLspCargoCommand(const std::string &file, const std::string &verb);

// --- Diagnostics ------------------------------------------------------------------

enum class RustLspSeverity { Error = 1, Warning = 2, Information = 3, Hint = 4 };

struct RustLspDiagnostic {
    RustLspRange range;
    RustLspSeverity severity = RustLspSeverity::Error;
    std::string code;  // stable id: syntax-error, ...
    std::string message;
    bool unnecessary = false;  // LSP DiagnosticTag.Unnecessary
    bool deprecated = false;   // LSP DiagnosticTag.Deprecated
};

std::vector<RustLspDiagnostic> RustLspDiagnostics(const RustLspDocument &doc);
/** @brief `path:line:col: severity: message [code]`, 1-based, as `--lint` prints it. */
std::string RustLspFormatDiagnostic(const std::string &path, const RustLspDiagnostic &d);
/** @brief Whether a diagnostic makes `--lint` exit non-zero (an error or a warning). */
bool RustLspDiagnosticFails(const RustLspDiagnostic &d);

// --- Completion / hover / signature help -------------------------------------------

enum class RustLspKind {
    Text = 1, Method = 2, Function = 3, Field = 5, Variable = 6, Class = 7, Module = 9, Property = 10,
    Value = 12, Enum = 13, Keyword = 14, Snippet = 15, EnumMember = 20, Constant = 21, Struct = 22,
    TypeParameter = 25, Interface = 8,
};

struct RustLspCompletionItem {
    std::string label;
    std::string insert_text;
    RustLspKind kind = RustLspKind::Text;
    std::string detail;
    std::string documentation;
    int replace_start = 0, replace_end = 0;  // byte columns on the request's line
};

std::vector<RustLspCompletionItem> RustLspCompletions(const RustLspDocument &doc, int line, int col);

struct RustLspHoverInfo {
    bool found = false;
    std::string text;  // markdown
    RustLspRange range;
};

RustLspHoverInfo RustLspHover(const RustLspDocument &doc, int line, int col);

struct RustLspSignatureHelp {
    bool found = false;
    std::string label;
    std::vector<std::string> params;  // substrings of label
    std::string documentation;
    int active_param = 0;
};

RustLspSignatureHelp RustLspSignatureAt(const RustLspDocument &doc, int line, int col);

// --- Navigation -------------------------------------------------------------------------

struct RustLspLocation {
    std::string path;  // "" for the document itself
    RustLspRange range;
};

std::vector<RustLspLocation> RustLspDefinition(const RustLspDocument &doc, int line, int col);

struct RustLspReference {
    RustLspRange range;
    bool is_definition = false;
};

std::vector<RustLspReference> RustLspReferences(const RustLspDocument &doc, int line, int col);

struct RustLspTextEdit {
    RustLspRange range;
    std::string new_text;
};

struct RustLspRenameTarget {
    bool found = false;
    RustLspRange range;
    std::string placeholder;
};

RustLspRenameTarget RustLspPrepareRename(const RustLspDocument &doc, int line, int col);
std::vector<RustLspTextEdit> RustLspRename(const RustLspDocument &doc, int line, int col,
                                               const std::string &new_name, std::string *error);

// --- Outline / folding --------------------------------------------------------------------

enum class RustLspSymbolKind {
    File = 1, Module = 2, Namespace = 3, Class = 5, Method = 6, Property = 7, Field = 8, Enum = 10,
    Interface = 11, Function = 12, Variable = 13, Constant = 14, String = 15, Number = 16, Boolean = 17, Array = 18,
    Object = 19, Key = 20, Null = 21, EnumMember = 22, Struct = 23, TypeParameter = 26,
};

struct RustLspSymbol {
    std::string name;
    std::string detail;
    RustLspSymbolKind kind = RustLspSymbolKind::Variable;
    RustLspRange range;
    RustLspRange sel_range;
    int parent = -1;
};

std::vector<RustLspSymbol> RustLspSymbols(const RustLspDocument &doc);

struct RustLspFold {
    int start_line = 0, end_line = 0;
    std::string kind;  // "" or "comment"
};

std::vector<RustLspFold> RustLspFolds(const RustLspDocument &doc);

// --- Formatting ------------------------------------------------------------------------------

/**
 * @brief The formatter as one edit over the changed lines; none when already formatted. With `path`,
 * the crate's edition (rustfmt::DetectEdition) and the nearest rustfmt.toml / .rustfmt.toml's
 * `max_width`, `tab_spaces` and `edition` apply.
 */
std::vector<RustLspTextEdit> RustLspFormat(const std::vector<std::string> &lines, int width, std::string *error,
                                           const std::string &path = "");

#endif  // MEP_RUST_LSP_H
