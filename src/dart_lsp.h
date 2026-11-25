#ifndef MEP_DART_LSP_H
#define MEP_DART_LSP_H

// The analysis half of mep's own Dart language server (the wire half is
// dart_lsp_server.cpp, the `mep-dart-lsp` binary; the `dart_ls` entry in
// main.cpp's kBuiltinLsp spawns it). Everything here is a function of the
// document text plus the workspace index, so the whole server is testable
// without a client (dart_lsp_test.cpp). Positions are 0-based lines and
// 0-based byte columns (`positionEncoding: "utf-8"`).
//
//   diagnostics   syntax errors (tree-sitter-dart ERROR/MISSING nodes), and
//                 `dart analyze`'s errors and warnings for a saved file when
//                 a dart executable is on PATH (MEP_DART_LINT=0 turns it off);
//   declarations  classes, mixins, enums and their values, extensions,
//                 extension types, typedefs, functions, methods,
//                 constructors (named and factory), getters, setters,
//                 operators, fields and top-level variables, with their
//                 dartdoc comments (`///` and `/** */`, `[Name]` references
//                 shown as code), read by a token walk from the document,
//                 the workspace's .dart files and MEP_DART_PATH
//                 (colon-separated directories or files), fast enough for
//                 a generated 40k-line binding at startup;
//   imports       `package:` URIs through the nearest
//                 .dart_tool/package_config.json (else pubspec.yaml's own
//                 name and `path:` dependencies), relative URIs, and
//                 `dart:` libraries from the SDK next to the dart
//                 executable (MEP_DART_SDK names one); dart:core always;
//                 a library's `part` files with it;
//   types         receivers are typed from declarations: `final x =
//                 T(...)`, `T.named(...)`, `T x`, `f()` / `T.make()` /
//                 `y.m()` through the declared return, getter or field type
//                 (`!`, `?.`, `await`, `as T`, `..` cascades, `[i]` of a
//                 List or Map, `for (final x in xs)` over a List or
//                 Iterable), parameters, `this`; members come from the
//                 type, its superclass, mixins, interfaces and extensions;
//   features      completion (members after `.`, `?.` and `..`, else
//                 locals, members of the enclosing type, declarations,
//                 keywords), hover, signature help, definition (across
//                 files), references/rename (document-wide; locals within
//                 their scope), outline, folding, and formatting through
//                 `dart format` when a dart executable is found.

#include <memory>
#include <string>
#include <vector>

struct DartLspRange {
    int line = 0, col = 0, end_line = 0, end_col = 0;
};

class DartLspDocument;

/** @brief Parses and analyses a document (`path` its file, "" if none); every query below runs on the result. */
std::shared_ptr<const DartLspDocument> DartLspAnalyze(const std::vector<std::string> &lines, const std::string &path = "");

// --- The workspace index --------------------------------------------------------------

/**
 * @brief Indexes the .dart files under `roots` (recursively; build/, .dart_tool/, node_modules/, hidden
 * and symlinked directories skipped) and every entry of MEP_DART_PATH (a directory, scanned the same way,
 * or a file). Replaces the previous index. An analysed document shadows its own file's entry.
 */
void DartLspSetWorkspace(const std::vector<std::string> &roots);
/** @brief Adds (or re-reads) one file in the index, e.g. after it was saved. */
void DartLspIndexFile(const std::string &path);
/** @brief The number of declarations in the index (tests, diagnostics). */
size_t DartLspIndexSize();

/**
 * @brief Markdown documentation of NAME (`DataFrame`, `DataFrame.select`, `select`, `df.select`):
 * the declarations whose qualified name ends with it, each with its signature and dartdoc comment;
 * a class also lists its members. "" when none. `doc` (may be null) and the libraries it imports
 * are searched before the index.
 */
std::string DartLspDocFor(const std::string &name, const DartLspDocument *doc);

struct DartLspOutlineRow {
    std::string kind;       // class mixin enum extension type typedef function method constructor get set operator field var value
    std::string name;
    std::string qualified;  // Type.member, function
    std::string signature;  // the declaration's header, whitespace collapsed
    std::string summary;    // the doc comment's first sentence
    int line = 0;           // 0-based
    int depth = 0;
};

/** @brief The document's declarations in order (`--outline FILE`). */
std::vector<DartLspOutlineRow> DartLspOutline(const DartLspDocument &doc);

// --- Diagnostics ------------------------------------------------------------------

enum class DartLspSeverity { Error = 1, Warning = 2, Information = 3, Hint = 4 };

struct DartLspDiagnostic {
    DartLspRange range;
    DartLspSeverity severity = DartLspSeverity::Error;
    std::string code;  // stable id: syntax-error, missing, or dart analyze's (lower-case) diagnostic code
    std::string message;
    bool unnecessary = false;  // LSP DiagnosticTag.Unnecessary
    bool deprecated = false;   // LSP DiagnosticTag.Deprecated
};

std::vector<DartLspDiagnostic> DartLspDiagnostics(const DartLspDocument &doc);
/**
 * @brief `dart analyze`'s diagnostics for the file at `path`, when a dart executable is on PATH or
 * in MEP_DART (MEP_DART_LINT=0 turns it off); empty when it is clean, dart is missing or did not
 * answer. `*ran` (may be null) tells whether the analyzer checked the file: its verdict then
 * replaces tree-sitter's syntax errors, which include a few false ones on valid code. The file is
 * analysed in place (its package's imports resolve), so the caller passes a path whose contents
 * are the document's text.
 */
std::vector<DartLspDiagnostic> DartLspAnalyzerLint(const std::string &path, bool *ran = nullptr);
/** @brief `path:line:col: severity: message [code]`, 1-based, as `--lint` prints it. */
std::string DartLspFormatDiagnostic(const std::string &path, const DartLspDiagnostic &d);
/** @brief Whether a diagnostic makes `--lint` exit non-zero (an error or a warning). */
bool DartLspDiagnosticFails(const DartLspDiagnostic &d);

// --- Completion / hover / signature help -------------------------------------------

enum class DartLspKind {
    Text = 1, Method = 2, Function = 3, Constructor = 4, Field = 5, Variable = 6, Class = 7, Interface = 8,
    Module = 9, Property = 10, Value = 12, Enum = 13, Keyword = 14, Snippet = 15, EnumMember = 20, Constant = 21,
    Struct = 22, Operator = 24, TypeParameter = 25,
};

struct DartLspCompletionItem {
    std::string label;
    std::string insert_text;
    DartLspKind kind = DartLspKind::Text;
    std::string detail;
    std::string documentation;
    int replace_start = 0, replace_end = 0;  // byte columns on the request's line
};

std::vector<DartLspCompletionItem> DartLspCompletions(const DartLspDocument &doc, int line, int col);

struct DartLspHoverInfo {
    bool found = false;
    std::string text;  // markdown
    DartLspRange range;
};

DartLspHoverInfo DartLspHover(const DartLspDocument &doc, int line, int col);

struct DartLspSignatureHelp {
    bool found = false;
    std::string label;
    std::vector<std::string> params;  // substrings of label
    std::string documentation;
    int active_param = 0;
};

DartLspSignatureHelp DartLspSignatureAt(const DartLspDocument &doc, int line, int col);

// --- Navigation -------------------------------------------------------------------------

struct DartLspLocation {
    std::string path;  // "" for the document itself
    DartLspRange range;
};

std::vector<DartLspLocation> DartLspDefinition(const DartLspDocument &doc, int line, int col);

struct DartLspReference {
    DartLspRange range;
    bool is_definition = false;
};

std::vector<DartLspReference> DartLspReferences(const DartLspDocument &doc, int line, int col);

struct DartLspTextEdit {
    DartLspRange range;
    std::string new_text;
};

struct DartLspRenameTarget {
    bool found = false;
    DartLspRange range;
    std::string placeholder;
};

DartLspRenameTarget DartLspPrepareRename(const DartLspDocument &doc, int line, int col);
std::vector<DartLspTextEdit> DartLspRename(const DartLspDocument &doc, int line, int col, const std::string &new_name,
                                           std::string *error);

// --- Outline / folding --------------------------------------------------------------------

enum class DartLspSymbolKind {
    File = 1, Module = 2, Namespace = 3, Class = 5, Method = 6, Property = 7, Field = 8, Constructor = 9,
    Enum = 10, Interface = 11, Function = 12, Variable = 13, Constant = 14, EnumMember = 22, Struct = 23,
    Operator = 25, TypeParameter = 26,
};

struct DartLspSymbol {
    std::string name;
    std::string detail;
    DartLspSymbolKind kind = DartLspSymbolKind::Variable;
    DartLspRange range;
    DartLspRange sel_range;
    int parent = -1;
};

std::vector<DartLspSymbol> DartLspSymbols(const DartLspDocument &doc);

struct DartLspFold {
    int start_line = 0, end_line = 0;
    std::string kind;  // "" or "comment" or "imports"
};

std::vector<DartLspFold> DartLspFolds(const DartLspDocument &doc);

// --- Formatting ------------------------------------------------------------------------------

/** @brief Whether `dart format` is available (a dart executable on PATH or in MEP_DART). */
bool DartLspCanFormat();

/**
 * @brief `dart format` (the Dart SDK's own formatter, run on the text through stdin) as edits, one per
 * changed line; none when already formatted. `path` (may be "") is the document's file: dart format
 * reads its package's language version and analysis_options.yaml page width through it, as it does
 * formatting the file in place. `*error` is set when dart is missing or the text does not parse
 * (dart format's first message).
 */
std::vector<DartLspTextEdit> DartLspFormat(const std::vector<std::string> &lines, std::string *error,
                                           const std::string &path = "");

/** @brief `dart format`'s output for `text` (whole file), or "" with `*error` set; `path` as above. */
std::string DartLspFormatText(const std::string &text, std::string *error, const std::string &path = "");

#endif  // MEP_DART_LSP_H
