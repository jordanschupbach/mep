#ifndef MEP_ADA_LSP_H
#define MEP_ADA_LSP_H

// The analysis half of mep's own Ada language server (the wire half is
// ada_lsp_server.cpp, the `mep-ada-lsp` binary; the `ada_ls` entry in
// main.cpp's kBuiltinLsp spawns it). Everything here is a function of the
// document text plus the workspace index, so the whole server is testable
// without a client (ada_lsp_test.cpp). Positions are 0-based lines and
// 0-based byte columns (`positionEncoding: "utf-8"`).
//
// Ada is case-insensitive: every name lookup here is too (`data_frame.nrows`
// finds `Data_Frame.Nrows`).
//
//   diagnostics   syntax errors (tree-sitter-ada ERROR/MISSING nodes), and
//                 `gcc -c -gnats` (GNAT's syntax check) on a document when a
//                 GNAT toolchain is on PATH (MEP_ADA_LINT=0 turns it off);
//   declarations  packages (specs, bodies, generic, instances, renamings),
//                 types and subtypes (records and their components, tagged
//                 and derived types, private views, access, array and
//                 enumeration types and their literals, task and protected
//                 types and their entries), subprograms (declarations,
//                 bodies, expression functions, instances, renamings),
//                 objects, constants, named numbers and exceptions, with
//                 their GNATdoc comments (the `--` lines right after a
//                 declaration, else just above it; @param, @return and
//                 @exception tags, indented lines as code), read by a token
//                 walk from the document, the workspace's .ads/.adb/.ada
//                 files and MEP_ADA_PATH (colon-separated directories or
//                 files), fast enough for a generated 40k-line binding (and
//                 its 60k-line body) at startup;
//   types         receivers are typed from declarations: objects, components,
//                 parameters, function results (overloads ranked by argument
//                 count and the first argument's type), access types
//                 dereferenced implicitly, subtypes followed, `Pkg.` through
//                 package renamings and generic instances (the Ada.Containers
//                 vectors of a binding); members are a record's components
//                 and a tagged type's primitive operations (`Obj.Op (...)`,
//                 the subprograms of its package whose first parameter is of
//                 the type, its 'Class or an access to it), the parent type's
//                 included;
//   features      completion (members after `.`, attributes after `'`, else
//                 locals, declarations, keywords, Standard and Ada.* names),
//                 hover, signature help (the first parameter dropped for an
//                 `Obj.Op` call), definition (across files; a spec's
//                 declaration and its body in the .adb, either way),
//                 references/rename (document-wide; locals within their
//                 subprogram), outline and folding. No formatting.

#include <memory>
#include <string>
#include <vector>

struct AdaLspRange {
    int line = 0, col = 0, end_line = 0, end_col = 0;
};

class AdaLspDocument;

/** @brief Parses and analyses a document (`path` its file, "" if none); every query below runs on the result. */
std::shared_ptr<const AdaLspDocument> AdaLspAnalyze(const std::vector<std::string> &lines, const std::string &path = "");

// --- The workspace index --------------------------------------------------------------

/**
 * @brief Indexes the Ada files (.ads .adb .ada) under `roots` (recursively; build/, obj/, lib/, bin/,
 * node_modules/, hidden and symlinked directories skipped) and every entry of MEP_ADA_PATH (a
 * directory, scanned the same way, or a file). Replaces the previous index. An analysed document
 * shadows its own file's entry.
 */
void AdaLspSetWorkspace(const std::vector<std::string> &roots);
/** @brief Adds (or re-reads) one file in the index, e.g. after it was saved. */
void AdaLspIndexFile(const std::string &path);
/** @brief The number of declarations in the index (tests, diagnostics). */
size_t AdaLspIndexSize();

/**
 * @brief Markdown documentation of NAME (`Data_Frame`, `Data_Frame_Record.Nrows`, `Nrows`,
 * `Datamunge.Data.Iris`, `Ada.Text_IO.Put_Line`), any case: the declarations whose qualified name
 * ends with it (a type's primitive operations count as its members), each with its signature and
 * GNATdoc comment; a package or type also lists its members. "" when none. `doc` (may be null) is
 * searched before the index.
 */
std::string AdaLspDocFor(const std::string &name, const AdaLspDocument *doc);

struct AdaLspOutlineRow {
    std::string kind;       // package type subtype record enum procedure function entry task protected
                            // component object constant exception value
    std::string name;
    std::string qualified;  // Pkg.Name
    std::string signature;  // the declaration's header, whitespace collapsed
    std::string summary;    // the doc comment's first sentence
    int line = 0;           // 0-based
    int depth = 0;
};

/** @brief The document's declarations in order, for the UI mode's Members panel (`--outline FILE`). */
std::vector<AdaLspOutlineRow> AdaLspOutline(const AdaLspDocument &doc);

// --- Diagnostics ------------------------------------------------------------------

enum class AdaLspSeverity { Error = 1, Warning = 2, Information = 3, Hint = 4 };

struct AdaLspDiagnostic {
    AdaLspRange range;
    AdaLspSeverity severity = AdaLspSeverity::Error;
    std::string code;  // stable id: syntax-error, missing, gnat
    std::string message;
    bool unnecessary = false;  // LSP DiagnosticTag.Unnecessary
    bool deprecated = false;   // LSP DiagnosticTag.Deprecated
};

std::vector<AdaLspDiagnostic> AdaLspDiagnostics(const AdaLspDocument &doc);
/**
 * @brief GNAT's syntax check (`gcc -c -gnats -gnat2022`) of the text, when a GNAT toolchain is found
 * (MEP_GNAT_GCC naming a gcc with Ada support, else the gcc beside a gnatmake on PATH;
 * MEP_ADA_LINT=0 turns it off); empty when it parses or GNAT is missing. `path` gives the file's
 * name (its .ads/.adb extension says spec or body). `*ran` (may be null) tells whether GNAT checked
 * the text: its verdict then replaces tree-sitter's syntax errors.
 */
std::vector<AdaLspDiagnostic> AdaLspGnatLint(const std::vector<std::string> &lines, const std::string &path,
                                             bool *ran = nullptr);
/** @brief `path:line:col: severity: message [code]`, 1-based, as `--lint` prints it. */
std::string AdaLspFormatDiagnostic(const std::string &path, const AdaLspDiagnostic &d);
/** @brief Whether a diagnostic makes `--lint` exit non-zero (an error or a warning). */
bool AdaLspDiagnosticFails(const AdaLspDiagnostic &d);

// --- Completion / hover / signature help -------------------------------------------

enum class AdaLspKind {
    Text = 1, Method = 2, Function = 3, Constructor = 4, Field = 5, Variable = 6, Class = 7, Interface = 8,
    Module = 9, Property = 10, Value = 12, Enum = 13, Keyword = 14, Snippet = 15, EnumMember = 20, Constant = 21,
    Struct = 22, Event = 23, TypeParameter = 25,
};

struct AdaLspCompletionItem {
    std::string label;
    std::string insert_text;
    AdaLspKind kind = AdaLspKind::Text;
    std::string detail;
    std::string documentation;
    int replace_start = 0, replace_end = 0;  // byte columns on the request's line
};

std::vector<AdaLspCompletionItem> AdaLspCompletions(const AdaLspDocument &doc, int line, int col);

struct AdaLspHoverInfo {
    bool found = false;
    std::string text;  // markdown
    AdaLspRange range;
};

AdaLspHoverInfo AdaLspHover(const AdaLspDocument &doc, int line, int col);

struct AdaLspSignatureHelp {
    bool found = false;
    std::string label;
    std::vector<std::string> params;  // substrings of label
    std::string documentation;
    int active_param = 0;
};

AdaLspSignatureHelp AdaLspSignatureAt(const AdaLspDocument &doc, int line, int col);

// --- Navigation -------------------------------------------------------------------------

struct AdaLspLocation {
    std::string path;  // "" for the document itself
    AdaLspRange range;
};

std::vector<AdaLspLocation> AdaLspDefinition(const AdaLspDocument &doc, int line, int col);

struct AdaLspReference {
    AdaLspRange range;
    bool is_definition = false;
};

std::vector<AdaLspReference> AdaLspReferences(const AdaLspDocument &doc, int line, int col);

struct AdaLspTextEdit {
    AdaLspRange range;
    std::string new_text;
};

struct AdaLspRenameTarget {
    bool found = false;
    AdaLspRange range;
    std::string placeholder;
};

AdaLspRenameTarget AdaLspPrepareRename(const AdaLspDocument &doc, int line, int col);
std::vector<AdaLspTextEdit> AdaLspRename(const AdaLspDocument &doc, int line, int col, const std::string &new_name,
                                         std::string *error);

// --- Outline / folding --------------------------------------------------------------------

enum class AdaLspSymbolKind {
    File = 1, Module = 2, Namespace = 3, Package = 4, Class = 5, Method = 6, Property = 7, Field = 8,
    Constructor = 9, Enum = 10, Interface = 11, Function = 12, Variable = 13, Constant = 14, EnumMember = 22,
    Struct = 23, Event = 24, Operator = 25, TypeParameter = 26,
};

struct AdaLspSymbol {
    std::string name;
    std::string detail;
    AdaLspSymbolKind kind = AdaLspSymbolKind::Variable;
    AdaLspRange range;
    AdaLspRange sel_range;
    int parent = -1;
};

std::vector<AdaLspSymbol> AdaLspSymbols(const AdaLspDocument &doc);

struct AdaLspFold {
    int start_line = 0, end_line = 0;
    std::string kind;  // "" or "comment" or "imports"
};

std::vector<AdaLspFold> AdaLspFolds(const AdaLspDocument &doc);

#endif  // MEP_ADA_LSP_H
