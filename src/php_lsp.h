#ifndef MEP_PHP_LSP_H
#define MEP_PHP_LSP_H

// The analysis half of mep's own PHP language server (the wire half is
// php_lsp_server.cpp, the `mep-php-lsp` binary; the `php_ls` entry in
// main.cpp's kBuiltinLsp spawns it). Everything here is a function of the
// document text plus the workspace index, so the whole server is testable
// without a client (php_lsp_test.cpp). Positions are 0-based lines and
// 0-based byte columns (`positionEncoding: "utf-8"`).
//
//   diagnostics   syntax errors (tree-sitter-php ERROR/MISSING nodes), and
//                 `php -l`'s verdict on a saved file when php is on PATH;
//   declarations  namespaces, classes/interfaces/traits/enums, methods,
//                 properties (also promoted constructor parameters),
//                 constants, enum cases, functions, with their PHPDoc
//                 (description, @param, @return, @throws, @var, @see,
//                 @deprecated, ...), read from the document, the workspace's
//                 .php files and MEP_PHP_PATH (colon-separated directories
//                 or files) by a token walk (php_format.h's lexer), fast
//                 enough for a generated 50k-line binding at startup;
//   types         receivers are typed from declarations: `$x = new T(...)`,
//                 `$x = T::make()` / `$x = f()` / `$x = $y->m()` through the
//                 declared or @return type (self/static/$this/?T/T|null),
//                 typed and @param parameters, `@var T $x`, `$this`,
//                 properties, `foreach ($xs as $x)` over T[] / list<T>,
//                 `catch (T $e)`, chains; names resolve through the file's
//                 namespace and `use` imports;
//   features      completion (members after `->` / `?->` / `::`, else
//                 variables, functions, classes, keywords), hover, signature
//                 help, definition (across files), references/rename
//                 (document-wide; variables within their function), outline,
//                 folding, formatting (php_format.h).

#include <memory>
#include <string>
#include <vector>

struct PhpLspRange {
    int line = 0, col = 0, end_line = 0, end_col = 0;
};

class PhpLspDocument;

/** @brief Parses and analyses a document (`path` its file, "" if none); every query below runs on the result. */
std::shared_ptr<const PhpLspDocument> PhpLspAnalyze(const std::vector<std::string> &lines, const std::string &path = "");

// --- The workspace index --------------------------------------------------------------

/**
 * @brief Indexes the .php files under `roots` (recursively; build/, target/, node_modules/, hidden and
 * symlinked directories skipped) and every entry of MEP_PHP_PATH (a directory, scanned the same way,
 * or a file). Replaces the previous index. An analysed document shadows its own file's entry.
 */
void PhpLspSetWorkspace(const std::vector<std::string> &roots);
/** @brief Adds (or re-reads) one file in the index, e.g. after it was saved. */
void PhpLspIndexFile(const std::string &path);
/** @brief The number of declarations in the index (tests, diagnostics). */
size_t PhpLspIndexSize();

/**
 * @brief Markdown documentation of NAME (`Datamunge\DataFrame`, `DataFrame`, `DataFrame::select`,
 * `DataFrame->select`, `select`, `strlen`): the declarations whose qualified name ends with it,
 * each with its signature and PHPDoc; a class also lists its members. "" when none. `doc` (may be
 * null) is searched before the index.
 */
std::string PhpLspDocFor(const std::string &name, const PhpLspDocument *doc);

struct PhpLspOutlineRow {
    std::string kind;       // namespace class interface trait enum function method property const case
    std::string name;
    std::string qualified;  // Ns\Class::member, Ns\Class, Ns\function
    std::string signature;  // the declaration's header, whitespace collapsed
    std::string summary;    // the doc comment's first sentence
    int line = 0;           // 0-based
    int depth = 0;
};

/** @brief The document's declarations in order, for the UI mode's Members panel (`--outline FILE`). */
std::vector<PhpLspOutlineRow> PhpLspOutline(const PhpLspDocument &doc);

// --- Diagnostics ------------------------------------------------------------------

enum class PhpLspSeverity { Error = 1, Warning = 2, Information = 3, Hint = 4 };

struct PhpLspDiagnostic {
    PhpLspRange range;
    PhpLspSeverity severity = PhpLspSeverity::Error;
    std::string code;  // stable id: syntax-error, missing, php-lint
    std::string message;
    bool unnecessary = false;  // LSP DiagnosticTag.Unnecessary
    bool deprecated = false;   // LSP DiagnosticTag.Deprecated
};

std::vector<PhpLspDiagnostic> PhpLspDiagnostics(const PhpLspDocument &doc);
/**
 * @brief `php -l`'s parse error for the text, when a php executable is on PATH (MEP_PHP_LINT=0
 * turns it off); empty when it parses, php is missing or did not answer.
 */
std::vector<PhpLspDiagnostic> PhpLspPhpLint(const std::vector<std::string> &lines);
/** @brief `path:line:col: severity: message [code]`, 1-based, as `--lint` prints it. */
std::string PhpLspFormatDiagnostic(const std::string &path, const PhpLspDiagnostic &d);
/** @brief Whether a diagnostic makes `--lint` exit non-zero (an error or a warning). */
bool PhpLspDiagnosticFails(const PhpLspDiagnostic &d);

// --- Completion / hover / signature help -------------------------------------------

enum class PhpLspKind {
    Text = 1, Method = 2, Function = 3, Constructor = 4, Field = 5, Variable = 6, Class = 7, Interface = 8,
    Module = 9, Property = 10, Value = 12, Enum = 13, Keyword = 14, Snippet = 15, EnumMember = 20, Constant = 21,
    Struct = 22,
};

struct PhpLspCompletionItem {
    std::string label;
    std::string insert_text;
    PhpLspKind kind = PhpLspKind::Text;
    std::string detail;
    std::string documentation;
    int replace_start = 0, replace_end = 0;  // byte columns on the request's line
};

std::vector<PhpLspCompletionItem> PhpLspCompletions(const PhpLspDocument &doc, int line, int col);

struct PhpLspHoverInfo {
    bool found = false;
    std::string text;  // markdown
    PhpLspRange range;
};

PhpLspHoverInfo PhpLspHover(const PhpLspDocument &doc, int line, int col);

struct PhpLspSignatureHelp {
    bool found = false;
    std::string label;
    std::vector<std::string> params;  // substrings of label
    std::string documentation;
    int active_param = 0;
};

PhpLspSignatureHelp PhpLspSignatureAt(const PhpLspDocument &doc, int line, int col);

// --- Navigation -------------------------------------------------------------------------

struct PhpLspLocation {
    std::string path;  // "" for the document itself
    PhpLspRange range;
};

std::vector<PhpLspLocation> PhpLspDefinition(const PhpLspDocument &doc, int line, int col);

struct PhpLspReference {
    PhpLspRange range;
    bool is_definition = false;
};

std::vector<PhpLspReference> PhpLspReferences(const PhpLspDocument &doc, int line, int col);

struct PhpLspTextEdit {
    PhpLspRange range;
    std::string new_text;
};

struct PhpLspRenameTarget {
    bool found = false;
    PhpLspRange range;
    std::string placeholder;
};

PhpLspRenameTarget PhpLspPrepareRename(const PhpLspDocument &doc, int line, int col);
std::vector<PhpLspTextEdit> PhpLspRename(const PhpLspDocument &doc, int line, int col, const std::string &new_name,
                                         std::string *error);

// --- Outline / folding --------------------------------------------------------------------

enum class PhpLspSymbolKind {
    File = 1, Module = 2, Namespace = 3, Class = 5, Method = 6, Property = 7, Field = 8, Constructor = 9,
    Enum = 10, Interface = 11, Function = 12, Variable = 13, Constant = 14, EnumMember = 22, Struct = 23,
};

struct PhpLspSymbol {
    std::string name;
    std::string detail;
    PhpLspSymbolKind kind = PhpLspSymbolKind::Variable;
    PhpLspRange range;
    PhpLspRange sel_range;
    int parent = -1;
};

std::vector<PhpLspSymbol> PhpLspSymbols(const PhpLspDocument &doc);

struct PhpLspFold {
    int start_line = 0, end_line = 0;
    std::string kind;  // "" or "comment" or "imports"
};

std::vector<PhpLspFold> PhpLspFolds(const PhpLspDocument &doc);

// --- Formatting ------------------------------------------------------------------------------

/**
 * @brief The formatter (php_format.h) as edits, one per changed line; none when already formatted.
 * With 0 <= `first_line` <= `last_line` (0-based, inclusive) only those lines are changed
 * (rangeFormatting); the whole file is still read for the block structure.
 */
std::vector<PhpLspTextEdit> PhpLspFormat(const std::vector<std::string> &lines, int indent, std::string *error,
                                         int first_line = -1, int last_line = -1);

#endif  // MEP_PHP_LSP_H
