#ifndef MEP_VB_LSP_H
#define MEP_VB_LSP_H

// The analysis half of mep's own Visual Basic (VB.NET) language server (the
// wire half is vb_lsp_server.cpp, the `mep-vb-lsp` binary; the `vb_ls` entry
// in main.cpp's kBuiltinLsp spawns it). Everything here is a function of the
// document text plus the workspace index, so the whole server is testable
// without a client (vb_lsp_test.cpp). Positions are 0-based lines and 0-based
// byte columns (`positionEncoding: "utf-8"`).
//
//   diagnostics   syntax errors (tree-sitter-vb ERROR/MISSING nodes);
//   declarations  namespaces, types, members, enum members, Declare/Delegate,
//                 with their XML doc comments (''' <summary>, <param>,
//                 <returns>, <exception>, <remarks>, <example>/<code>),
//                 read from the document, the workspace's .vb files and
//                 MEP_VB_PATH (colon-separated directories or files);
//   types         receivers are typed from declarations: `Dim x As T`,
//                 `Dim x As New T(...)`, `Dim x = New T(...)`, `Dim x = F()`
//                 / `= A.B()` through the documented return type, parameters,
//                 fields and properties, `Me`, `For Each x As T`, chains;
//   features      completion (members after `.`, else scope + keywords),
//                 hover, signature help, definition, references/rename
//                 (document-wide, by name), outline, folding, formatting.

#include <memory>
#include <string>
#include <vector>

struct VbLspRange {
    int line = 0, col = 0, end_line = 0, end_col = 0;
};

class VbLspDocument;

/** @brief Parses and analyses a document (`path` its file, "" if none); every query below runs on the result. */
std::shared_ptr<const VbLspDocument> VbLspAnalyze(const std::vector<std::string> &lines, const std::string &path = "");

// --- The workspace index --------------------------------------------------------------

/**
 * @brief Indexes the .vb files under `roots` (recursively; bin/, obj/ and dot directories skipped)
 * and every entry of MEP_VB_PATH (a directory, scanned the same way, or a file). Replaces the
 * previous index. An analysed document shadows its own file's entry.
 */
void VbLspSetWorkspace(const std::vector<std::string> &roots);
/** @brief Adds (or re-reads) one file in the index, e.g. after it was saved. */
void VbLspIndexFile(const std::string &path);
/** @brief The number of declarations in the index (tests, diagnostics). */
size_t VbLspIndexSize();

/**
 * @brief Markdown documentation of NAME (`Datamunge.DataFrame`, `DataFrame.SortBy`, `SortBy`):
 * the declarations whose qualified name ends with it (dot-separated parts, ignoring case),
 * each with its signature and doc comment; a type also lists its members. "" when none.
 * `doc` (may be null) is searched before the index.
 */
std::string VbLspDocFor(const std::string &name, const VbLspDocument *doc);

struct VbLspOutlineRow {
    std::string kind;       // namespace class structure module interface enum sub function property field event ...
    std::string name;
    std::string qualified;  // Namespace.Type.Member
    std::string signature;  // the declaration's header, whitespace collapsed
    std::string summary;    // the doc comment's first sentence
    int line = 0;           // 0-based
    int depth = 0;
};

/** @brief The document's declarations in order, for the UI mode's Members panel (`--outline FILE`). */
std::vector<VbLspOutlineRow> VbLspOutline(const VbLspDocument &doc);

// --- Diagnostics ------------------------------------------------------------------

enum class VbLspSeverity { Error = 1, Warning = 2, Information = 3, Hint = 4 };

struct VbLspDiagnostic {
    VbLspRange range;
    VbLspSeverity severity = VbLspSeverity::Error;
    std::string code;  // stable id: syntax-error, missing
    std::string message;
    bool unnecessary = false;  // LSP DiagnosticTag.Unnecessary
    bool deprecated = false;   // LSP DiagnosticTag.Deprecated
};

std::vector<VbLspDiagnostic> VbLspDiagnostics(const VbLspDocument &doc);
/** @brief `path:line:col: severity: message [code]`, 1-based, as `--lint` prints it. */
std::string VbLspFormatDiagnostic(const std::string &path, const VbLspDiagnostic &d);
/** @brief Whether a diagnostic makes `--lint` exit non-zero (an error or a warning). */
bool VbLspDiagnosticFails(const VbLspDiagnostic &d);

// --- Completion / hover / signature help -------------------------------------------

enum class VbLspKind {
    Text = 1, Method = 2, Function = 3, Constructor = 4, Field = 5, Variable = 6, Class = 7, Interface = 8,
    Module = 9, Property = 10, Value = 12, Enum = 13, Keyword = 14, Snippet = 15, EnumMember = 20, Constant = 21,
    Struct = 22, Event = 23,
};

struct VbLspCompletionItem {
    std::string label;
    std::string insert_text;
    VbLspKind kind = VbLspKind::Text;
    std::string detail;
    std::string documentation;
    int replace_start = 0, replace_end = 0;  // byte columns on the request's line
};

std::vector<VbLspCompletionItem> VbLspCompletions(const VbLspDocument &doc, int line, int col);

struct VbLspHoverInfo {
    bool found = false;
    std::string text;  // markdown
    VbLspRange range;
};

VbLspHoverInfo VbLspHover(const VbLspDocument &doc, int line, int col);

struct VbLspSignatureHelp {
    bool found = false;
    std::string label;
    std::vector<std::string> params;  // substrings of label
    std::string documentation;
    int active_param = 0;
};

VbLspSignatureHelp VbLspSignatureAt(const VbLspDocument &doc, int line, int col);

// --- Navigation -------------------------------------------------------------------------

struct VbLspLocation {
    std::string path;  // "" for the document itself
    VbLspRange range;
};

std::vector<VbLspLocation> VbLspDefinition(const VbLspDocument &doc, int line, int col);

struct VbLspReference {
    VbLspRange range;
    bool is_definition = false;
};

std::vector<VbLspReference> VbLspReferences(const VbLspDocument &doc, int line, int col);

struct VbLspTextEdit {
    VbLspRange range;
    std::string new_text;
};

struct VbLspRenameTarget {
    bool found = false;
    VbLspRange range;
    std::string placeholder;
};

VbLspRenameTarget VbLspPrepareRename(const VbLspDocument &doc, int line, int col);
std::vector<VbLspTextEdit> VbLspRename(const VbLspDocument &doc, int line, int col, const std::string &new_name,
                                       std::string *error);

// --- Outline / folding --------------------------------------------------------------------

enum class VbLspSymbolKind {
    File = 1, Module = 2, Namespace = 3, Class = 5, Method = 6, Property = 7, Field = 8, Constructor = 9,
    Enum = 10, Interface = 11, Function = 12, Variable = 13, Constant = 14, EnumMember = 22, Struct = 23,
    Event = 24, Operator = 25,
};

struct VbLspSymbol {
    std::string name;
    std::string detail;
    VbLspSymbolKind kind = VbLspSymbolKind::Variable;
    VbLspRange range;
    VbLspRange sel_range;
    int parent = -1;
};

std::vector<VbLspSymbol> VbLspSymbols(const VbLspDocument &doc);

struct VbLspFold {
    int start_line = 0, end_line = 0;
    std::string kind;  // "" or "comment" or "region"
};

std::vector<VbLspFold> VbLspFolds(const VbLspDocument &doc);

// --- Formatting ------------------------------------------------------------------------------

/**
 * @brief The formatter (vb_format.h) as edits, one per changed line; none when already formatted.
 * With 0 <= `first_line` <= `last_line` (0-based, inclusive) only those lines are changed
 * (rangeFormatting); the whole file is still read for the block structure.
 */
std::vector<VbLspTextEdit> VbLspFormat(const std::vector<std::string> &lines, int indent, std::string *error,
                                       int first_line = -1, int last_line = -1);

/**
 * @brief The project `dotnet run --project` should run for FILE: the nearest .vbproj in its
 * directory or an ancestor (up to the filesystem root); else a generated one (an Exe compiling
 * just FILE) written under `cache_dir`. "" with `error` set on failure.
 */
std::string VbLspRunProject(const std::string &file, const std::string &cache_dir, std::string *error);

#endif  // MEP_VB_LSP_H
