#ifndef MEP_PASCAL_LSP_H
#define MEP_PASCAL_LSP_H

// The analysis half of mep's own Pascal language server (Free Pascal, Delphi;
// the wire half is pascal_lsp_server.cpp, the `mep-pascal-lsp` binary; the
// `pascal_ls` entry in main.cpp's kBuiltinLsp spawns it). Everything here is a
// function of the document text plus the workspace index, so the whole server
// is testable without a client (pascal_lsp_test.cpp). Positions are 0-based
// lines and 0-based byte columns (`positionEncoding: "utf-8"`).
//
// Pascal is case-insensitive: every name lookup here is too (`tdataframe.select`
// finds `TDataFrame.Select`).
//
//   diagnostics   syntax errors (tree-sitter-pascal ERROR/MISSING nodes);
//   declarations  units and programs, classes, records, objects, interfaces,
//                 helpers, enumerations and their values, type aliases and
//                 procedural types, routines (also methods declared in a class
//                 and their bodies in the implementation section), properties,
//                 fields, variables and constants, with their doc comments
//                 (`///` XML documentation: <summary>, <remarks>, <param>,
//                 <returns>, <c>, <code>, <see cref>; `{** }` and plain
//                 comments just above as a fallback), read from the document,
//                 the workspace's .pas/.pp/.lpr/.dpr/.inc files and
//                 MEP_PASCAL_PATH (colon-separated directories or files) by a
//                 token walk (pascal_format.h's lexer), fast enough for a
//                 generated 95k-line unit at startup;
//   types         receivers are typed from declarations: variables, fields,
//                 parameters, `Self`, `Result`, routine results, property
//                 types, `TFoo.Create(...)`, casts `TFoo(x)` and `x as TFoo`,
//                 array elements `a[i]`, chains; members come from the type,
//                 its ancestors (TObject's last) and its helpers;
//   features      completion (members after `.`, else locals, members of the
//                 enclosing class, declarations, keywords, System routines),
//                 hover, signature help, definition (across files; a method's
//                 declaration and its body), references/rename
//                 (document-wide; locals within their routine), outline,
//                 folding, formatting (pascal_format.h).

#include <memory>
#include <string>
#include <vector>

struct PascalLspRange {
    int line = 0, col = 0, end_line = 0, end_col = 0;
};

class PascalLspDocument;

/** @brief Parses and analyses a document (`path` its file, "" if none); every query below runs on the result. */
std::shared_ptr<const PascalLspDocument> PascalLspAnalyze(const std::vector<std::string> &lines,
                                                          const std::string &path = "");

// --- The workspace index --------------------------------------------------------------

/**
 * @brief Indexes the Pascal files (.pas .pp .lpr .dpr .inc) under `roots` (recursively; build/, target/,
 * lib/, backup/, node_modules/, hidden and symlinked directories skipped) and every entry of
 * MEP_PASCAL_PATH (a directory, scanned the same way, or a file). Replaces the previous index. An
 * analysed document shadows its own file's entry.
 */
void PascalLspSetWorkspace(const std::vector<std::string> &roots);
/** @brief Adds (or re-reads) one file in the index, e.g. after it was saved. */
void PascalLspIndexFile(const std::string &path);
/** @brief The number of declarations in the index (tests, diagnostics). */
size_t PascalLspIndexSize();

/**
 * @brief Markdown documentation of NAME (`TDataFrame`, `TDataFrame.Select`, `Select`, `DataFrame.select`,
 * `datamunge.TDataFrame`), any case: the declarations whose qualified name ends with it, each with its
 * signature and doc comment; a class also lists its members. "" when none. `doc` (may be null) is
 * searched before the index.
 */
std::string PascalLspDocFor(const std::string &name, const PascalLspDocument *doc);

struct PascalLspOutlineRow {
    std::string kind;       // unit program class record object interface helper enum type function procedure
                            // constructor destructor operator property field var const value
    std::string name;
    std::string qualified;  // TFoo.Bar, TFoo.Bar for a method body, Foo for a routine
    std::string signature;  // the declaration's header, whitespace collapsed
    std::string summary;    // the doc comment's first sentence
    int line = 0;           // 0-based
    int depth = 0;
};

/** @brief The document's declarations in order, for the UI mode's Members panel (`--outline FILE`). */
std::vector<PascalLspOutlineRow> PascalLspOutline(const PascalLspDocument &doc);

// --- Diagnostics ------------------------------------------------------------------

enum class PascalLspSeverity { Error = 1, Warning = 2, Information = 3, Hint = 4 };

struct PascalLspDiagnostic {
    PascalLspRange range;
    PascalLspSeverity severity = PascalLspSeverity::Error;
    std::string code;  // stable id: syntax-error, missing
    std::string message;
    bool unnecessary = false;  // LSP DiagnosticTag.Unnecessary
    bool deprecated = false;   // LSP DiagnosticTag.Deprecated
};

std::vector<PascalLspDiagnostic> PascalLspDiagnostics(const PascalLspDocument &doc);
/** @brief `path:line:col: severity: message [code]`, 1-based, as `--lint` prints it. */
std::string PascalLspFormatDiagnostic(const std::string &path, const PascalLspDiagnostic &d);
/** @brief Whether a diagnostic makes `--lint` exit non-zero (an error or a warning). */
bool PascalLspDiagnosticFails(const PascalLspDiagnostic &d);

// --- Completion / hover / signature help -------------------------------------------

enum class PascalLspKind {
    Text = 1, Method = 2, Function = 3, Constructor = 4, Field = 5, Variable = 6, Class = 7, Interface = 8,
    Module = 9, Property = 10, Value = 12, Enum = 13, Keyword = 14, Snippet = 15, EnumMember = 20, Constant = 21,
    Struct = 22, TypeParameter = 25,
};

struct PascalLspCompletionItem {
    std::string label;
    std::string insert_text;
    PascalLspKind kind = PascalLspKind::Text;
    std::string detail;
    std::string documentation;
    int replace_start = 0, replace_end = 0;  // byte columns on the request's line
};

std::vector<PascalLspCompletionItem> PascalLspCompletions(const PascalLspDocument &doc, int line, int col);

struct PascalLspHoverInfo {
    bool found = false;
    std::string text;  // markdown
    PascalLspRange range;
};

PascalLspHoverInfo PascalLspHover(const PascalLspDocument &doc, int line, int col);

struct PascalLspSignatureHelp {
    bool found = false;
    std::string label;
    std::vector<std::string> params;  // substrings of label
    std::string documentation;
    int active_param = 0;
};

PascalLspSignatureHelp PascalLspSignatureAt(const PascalLspDocument &doc, int line, int col);

// --- Navigation -------------------------------------------------------------------------

struct PascalLspLocation {
    std::string path;  // "" for the document itself
    PascalLspRange range;
};

std::vector<PascalLspLocation> PascalLspDefinition(const PascalLspDocument &doc, int line, int col);

struct PascalLspReference {
    PascalLspRange range;
    bool is_definition = false;
};

std::vector<PascalLspReference> PascalLspReferences(const PascalLspDocument &doc, int line, int col);

struct PascalLspTextEdit {
    PascalLspRange range;
    std::string new_text;
};

struct PascalLspRenameTarget {
    bool found = false;
    PascalLspRange range;
    std::string placeholder;
};

PascalLspRenameTarget PascalLspPrepareRename(const PascalLspDocument &doc, int line, int col);
std::vector<PascalLspTextEdit> PascalLspRename(const PascalLspDocument &doc, int line, int col,
                                               const std::string &new_name, std::string *error);

// --- Outline / folding --------------------------------------------------------------------

enum class PascalLspSymbolKind {
    File = 1, Module = 2, Namespace = 3, Class = 5, Method = 6, Property = 7, Field = 8, Constructor = 9,
    Enum = 10, Interface = 11, Function = 12, Variable = 13, Constant = 14, EnumMember = 22, Struct = 23,
    Operator = 25, TypeParameter = 26,
};

struct PascalLspSymbol {
    std::string name;
    std::string detail;
    PascalLspSymbolKind kind = PascalLspSymbolKind::Variable;
    PascalLspRange range;
    PascalLspRange sel_range;
    int parent = -1;
};

std::vector<PascalLspSymbol> PascalLspSymbols(const PascalLspDocument &doc);

struct PascalLspFold {
    int start_line = 0, end_line = 0;
    std::string kind;  // "" or "comment" or "imports"
};

std::vector<PascalLspFold> PascalLspFolds(const PascalLspDocument &doc);

// --- Formatting ------------------------------------------------------------------------------

/**
 * @brief The formatter (pascal_format.h) as edits, one per changed line; none when already formatted.
 * With 0 <= `first_line` <= `last_line` (0-based, inclusive) only those lines are changed
 * (rangeFormatting); the whole file is still read for the block structure.
 */
std::vector<PascalLspTextEdit> PascalLspFormat(const std::vector<std::string> &lines, int indent, std::string *error,
                                               int first_line = -1, int last_line = -1);

// --- Running ---------------------------------------------------------------------------------

/**
 * @brief The shell command that compiles FILE with Free Pascal into a cache directory and runs it
 * (`mep-pascal-lsp --run FILE`): fpc from MEP_FPC or PATH, `-Fu`/`-Fi` for the file's directory and
 * the MEP_PASCAL_PATH directories, units and the program under $XDG_CACHE_HOME/mep/pascal.
 */
std::string PascalLspRunCommand(const std::string &file);

#endif  // MEP_PASCAL_LSP_H
