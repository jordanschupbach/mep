#ifndef MEP_SWIFT_LSP_H
#define MEP_SWIFT_LSP_H

// The analysis half of mep's own Swift language server (the wire half is
// swift_lsp_server.cpp, the `mep-swift-lsp` binary; the `swift_ls` entry in
// main.cpp's kBuiltinLsp spawns it). Everything here is a function of the
// document text plus the workspace index, so the whole server is testable
// without a client (swift_lsp_test.cpp). Positions are 0-based lines and
// 0-based byte columns (`positionEncoding: "utf-8"`).
//
//   diagnostics   syntax errors (tree-sitter-swift ERROR/MISSING nodes), and
//                 `swiftc -parse`'s verdict on a saved file when swiftc is
//                 on PATH;
//   declarations  classes, structs, enums, actors, protocols, extensions,
//                 functions, initializers, subscripts, properties, enum
//                 cases, typealiases, with their DocC comments (`///` and
//                 `/** */`: summary, discussion, `- Parameters:`,
//                 `- Returns:`, `- Throws:`), read from the document, the
//                 workspace's .swift files and MEP_SWIFT_PATH (colon-separated
//                 directories or files) by a token walk (swift_format.h's
//                 lexer), fast enough for a generated 60k-line binding at
//                 startup;
//   types         receivers are typed from declarations: `let x = T(...)`,
//                 `let x: T`, `x = try f()` / `T.make()` / `y.m()` through the
//                 declared return or property type (optionals unwrapped by
//                 `!`, `?`, `if let`/`guard let`), parameters, `self`,
//                 `for x in xs` over `[T]`, subscripts, `as T`, chains;
//                 members come from the type, its extensions and what it
//                 inherits;
//   features      completion (members after `.`, else locals, members of
//                 the enclosing type, declarations, keywords), hover,
//                 signature help, definition (across files), references/
//                 rename (document-wide; locals within their scope),
//                 outline, folding, formatting (swift_format.h).

#include <memory>
#include <string>
#include <vector>

struct SwiftLspRange {
    int line = 0, col = 0, end_line = 0, end_col = 0;
};

class SwiftLspDocument;

/** @brief Parses and analyses a document (`path` its file, "" if none); every query below runs on the result. */
std::shared_ptr<const SwiftLspDocument> SwiftLspAnalyze(const std::vector<std::string> &lines, const std::string &path = "");

// --- The workspace index --------------------------------------------------------------

/**
 * @brief Indexes the .swift files under `roots` (recursively; build/, target/, node_modules/, hidden and
 * symlinked directories skipped) and every entry of MEP_SWIFT_PATH (a directory, scanned the same way,
 * or a file). Replaces the previous index. An analysed document shadows its own file's entry.
 */
void SwiftLspSetWorkspace(const std::vector<std::string> &roots);
/** @brief Adds (or re-reads) one file in the index, e.g. after it was saved. */
void SwiftLspIndexFile(const std::string &path);
/** @brief The number of declarations in the index (tests, diagnostics). */
size_t SwiftLspIndexSize();

/**
 * @brief Markdown documentation of NAME (`DataFrame`, `DataFrame.select`, `select`, `Data.iris`,
 * `Datamunge.DataFrame`): the declarations whose qualified name ends with it, each with its
 * signature and DocC comment; a class also lists its members. "" when none. `doc` (may be
 * null) is searched before the index.
 */
std::string SwiftLspDocFor(const std::string &name, const SwiftLspDocument *doc);

struct SwiftLspOutlineRow {
    std::string kind;       // class struct enum actor protocol extension func init subscript var let case typealias
    std::string name;
    std::string qualified;  // Type.member, Outer.Type, function
    std::string signature;  // the declaration's header, whitespace collapsed
    std::string summary;    // the doc comment's first sentence
    int line = 0;           // 0-based
    int depth = 0;
};

/** @brief The document's declarations in order, for the UI mode's Members panel (`--outline FILE`). */
std::vector<SwiftLspOutlineRow> SwiftLspOutline(const SwiftLspDocument &doc);

// --- Diagnostics ------------------------------------------------------------------

enum class SwiftLspSeverity { Error = 1, Warning = 2, Information = 3, Hint = 4 };

struct SwiftLspDiagnostic {
    SwiftLspRange range;
    SwiftLspSeverity severity = SwiftLspSeverity::Error;
    std::string code;  // stable id: syntax-error, missing, swiftc
    std::string message;
    bool unnecessary = false;  // LSP DiagnosticTag.Unnecessary
    bool deprecated = false;   // LSP DiagnosticTag.Deprecated
};

std::vector<SwiftLspDiagnostic> SwiftLspDiagnostics(const SwiftLspDocument &doc);
/**
 * @brief `swiftc -parse`'s errors for the text, when a swiftc executable is on PATH or in
 * MEP_SWIFTC (MEP_SWIFT_LINT=0 turns it off); empty when it parses, swiftc is missing or did not
 * answer. `*ran` (may be null) tells whether swiftc checked the text: its verdict then replaces
 * tree-sitter's syntax errors, which include a few false ones on valid code.
 */
std::vector<SwiftLspDiagnostic> SwiftLspSwiftcLint(const std::vector<std::string> &lines, bool *ran = nullptr);
/** @brief `path:line:col: severity: message [code]`, 1-based, as `--lint` prints it. */
std::string SwiftLspFormatDiagnostic(const std::string &path, const SwiftLspDiagnostic &d);
/** @brief Whether a diagnostic makes `--lint` exit non-zero (an error or a warning). */
bool SwiftLspDiagnosticFails(const SwiftLspDiagnostic &d);

// --- Completion / hover / signature help -------------------------------------------

enum class SwiftLspKind {
    Text = 1, Method = 2, Function = 3, Constructor = 4, Field = 5, Variable = 6, Class = 7, Interface = 8,
    Module = 9, Property = 10, Value = 12, Enum = 13, Keyword = 14, Snippet = 15, EnumMember = 20, Constant = 21,
    Struct = 22, TypeParameter = 25,
};

struct SwiftLspCompletionItem {
    std::string label;
    std::string insert_text;
    SwiftLspKind kind = SwiftLspKind::Text;
    std::string detail;
    std::string documentation;
    int replace_start = 0, replace_end = 0;  // byte columns on the request's line
};

std::vector<SwiftLspCompletionItem> SwiftLspCompletions(const SwiftLspDocument &doc, int line, int col);

struct SwiftLspHoverInfo {
    bool found = false;
    std::string text;  // markdown
    SwiftLspRange range;
};

SwiftLspHoverInfo SwiftLspHover(const SwiftLspDocument &doc, int line, int col);

struct SwiftLspSignatureHelp {
    bool found = false;
    std::string label;
    std::vector<std::string> params;  // substrings of label
    std::string documentation;
    int active_param = 0;
};

SwiftLspSignatureHelp SwiftLspSignatureAt(const SwiftLspDocument &doc, int line, int col);

// --- Navigation -------------------------------------------------------------------------

struct SwiftLspLocation {
    std::string path;  // "" for the document itself
    SwiftLspRange range;
};

std::vector<SwiftLspLocation> SwiftLspDefinition(const SwiftLspDocument &doc, int line, int col);

struct SwiftLspReference {
    SwiftLspRange range;
    bool is_definition = false;
};

std::vector<SwiftLspReference> SwiftLspReferences(const SwiftLspDocument &doc, int line, int col);

struct SwiftLspTextEdit {
    SwiftLspRange range;
    std::string new_text;
};

struct SwiftLspRenameTarget {
    bool found = false;
    SwiftLspRange range;
    std::string placeholder;
};

SwiftLspRenameTarget SwiftLspPrepareRename(const SwiftLspDocument &doc, int line, int col);
std::vector<SwiftLspTextEdit> SwiftLspRename(const SwiftLspDocument &doc, int line, int col, const std::string &new_name,
                                         std::string *error);

// --- Outline / folding --------------------------------------------------------------------

enum class SwiftLspSymbolKind {
    File = 1, Module = 2, Namespace = 3, Class = 5, Method = 6, Property = 7, Field = 8, Constructor = 9,
    Enum = 10, Interface = 11, Function = 12, Variable = 13, Constant = 14, EnumMember = 22, Struct = 23,
    Operator = 25, TypeParameter = 26,
};

struct SwiftLspSymbol {
    std::string name;
    std::string detail;
    SwiftLspSymbolKind kind = SwiftLspSymbolKind::Variable;
    SwiftLspRange range;
    SwiftLspRange sel_range;
    int parent = -1;
};

std::vector<SwiftLspSymbol> SwiftLspSymbols(const SwiftLspDocument &doc);

struct SwiftLspFold {
    int start_line = 0, end_line = 0;
    std::string kind;  // "" or "comment" or "imports"
};

std::vector<SwiftLspFold> SwiftLspFolds(const SwiftLspDocument &doc);

// --- Formatting ------------------------------------------------------------------------------

/**
 * @brief The formatter (swift_format.h) as edits, one per changed line; none when already formatted.
 * With 0 <= `first_line` <= `last_line` (0-based, inclusive) only those lines are changed
 * (rangeFormatting); the whole file is still read for the block structure.
 */
std::vector<SwiftLspTextEdit> SwiftLspFormat(const std::vector<std::string> &lines, int indent, std::string *error,
                                         int first_line = -1, int last_line = -1);

#endif  // MEP_SWIFT_LSP_H
