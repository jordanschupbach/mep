#ifndef MEP_PROLOG_LSP_H
#define MEP_PROLOG_LSP_H

// The analysis half of mep's own Prolog language server (the wire half is
// prolog_lsp_server.cpp, the `mep-prolog-lsp` binary; the `prolog_ls` entry
// in main.cpp's kBuiltinLsp spawns it for .pro and .prolog files and for a
// .pl that reads as Prolog -- pl_dialect.h tells Prolog from Perl).
// Everything here is a function of the document text plus the workspace
// index, so the whole server is testable without a client
// (prolog_lsp_test.cpp). Positions are 0-based lines and 0-based byte
// columns (`positionEncoding: "utf-8"`). Predicates are name/arity: a
// grammar rule name//N is the predicate name/N+2.
//
//   diagnostics   syntax errors (tree-sitter-prolog ERROR/MISSING nodes), or,
//                 when swipl is on PATH (MEP_PROLOG_SWIPL, else `swipl`;
//                 MEP_PROLOG_LINT=0 turns it off), SWI-Prolog's own reader:
//                 a separate swipl reads every term with read_term/3 and
//                 executes nothing of the file -- only its op/3 directives
//                 (and the op/3 exports of its module) are applied, and the
//                 use_module of a library inside SWI-Prolog's own home is
//                 loaded, so its operators (clpfd's #=) read; its errors then
//                 replace tree-sitter's. Also singleton variables, a
//                 `_Name` variable used twice, and a predicate whose clauses
//                 are not together (no discontiguous/1 declaration) --
//                 warnings, as swipl gives them when it loads the file;
//   declarations  the module and its export list, use_module/ensure_loaded/
//                 consult imports (library(...) and relative paths),
//                 predicates (name/arity, clauses grouped; grammar rules,
//                 `Module:Head` clauses of multifile hooks), dynamic and
//                 other declarations, with their PlDoc comments (`%!` mode
//                 lines and `/** */` blocks; @arg/@param/@throws/@see tags,
//                 == code blocks ==), read from the tree-sitter tree of the
//                 document, the workspace's Prolog files and MEP_PROLOG_PATH
//                 (colon-separated directories or files) -- datamunge's 45k-
//                 line generated binding indexes in a fraction of a second;
//   features      completion (after `module:` that module's exports; in a
//                 clause its variables; else the document's predicates, the
//                 exports of the workspace's modules and SWI-Prolog's built-in
//                 and library predicates, each as name/arity with its mode
//                 line and doc; after `library(` the library modules),
//                 hover (the PlDoc mode lines and text as Markdown), signature
//                 help (the mode line with the argument under the cursor; one
//                 signature per arity), definition (across files, through the
//                 use_module imports: the workspace's modules and SWI-Prolog's
//                 own library), references/highlight/rename of a predicate
//                 (all its clauses, calls, closures passed to maplist/call/...,
//                 and name/arity indicators; document-wide) and of a variable
//                 (within its clause), outline (predicates with their clauses
//                 grouped, directives), folding (clauses, comment blocks, runs
//                 of imports). No formatting.

#include <memory>
#include <string>
#include <vector>

struct PrologLspRange {
    int line = 0, col = 0, end_line = 0, end_col = 0;
};

class PrologLspDocument;

/** @brief Parses and analyses a document (`path` its file, "" if none); every query below runs on the result. */
std::shared_ptr<const PrologLspDocument> PrologLspAnalyze(const std::vector<std::string> &lines,
                                                          const std::string &path = "");

// --- The workspace index --------------------------------------------------------------

/**
 * @brief Indexes the Prolog files (.pro .prolog .plt, and a .pl that reads as Prolog, pl_dialect.h) under
 * `roots` (recursively; build/, node_modules/, hidden and symlinked directories skipped) and every entry of
 * MEP_PROLOG_PATH (a directory, scanned the same way, or a file). Replaces the previous index. An analysed
 * document shadows its own file's entry.
 */
void PrologLspSetWorkspace(const std::vector<std::string> &roots);
/** @brief Adds (or re-reads) one file in the index, e.g. after it was saved. */
void PrologLspIndexFile(const std::string &path);
/** @brief The number of predicates in the index (tests, diagnostics). */
size_t PrologLspIndexSize();

/**
 * @brief Markdown documentation of NAME: a predicate as `name`, `name/arity`, `name//arity` or
 * `module:name[/arity]` (`data_frame_new`, `datamunge:lm_new/3`, `append/3`, `digits//1`), or a module
 * (`datamunge`, `lists`). Each predicate with its PlDoc mode lines and comment, or a built-in's mode line
 * and summary. "" when none. `doc` (may be null) is searched before the index and the built-ins.
 */
std::string PrologLspDocFor(const std::string &name, const PrologLspDocument *doc);

/** @brief PlDoc comment text (the lines after the mode lines, `%` stripped) as Markdown. */
std::string PrologLspPlDocToMarkdown(const std::string &pldoc);

struct PrologLspOutlineRow {
    std::string kind;       // module import directive predicate dcg
    std::string name;       // name/arity (name//arity for a grammar rule), a module's name, the directive
    std::string signature;  // the PlDoc mode line, else the first clause's head
    std::string summary;    // the PlDoc comment's first sentence
    int line = 0;           // 0-based
    int depth = 0;
};

/** @brief The document's declarations in order, for the UI mode's Members panel (`--outline FILE`). */
std::vector<PrologLspOutlineRow> PrologLspOutline(const PrologLspDocument &doc);

// --- Diagnostics ------------------------------------------------------------------

enum class PrologLspSeverity { Error = 1, Warning = 2, Information = 3, Hint = 4 };

struct PrologLspDiagnostic {
    PrologLspRange range;
    PrologLspSeverity severity = PrologLspSeverity::Error;
    std::string code;  // stable id: syntax-error, missing, swipl, singleton, multiton, discontiguous
    std::string message;
};

/** @brief tree-sitter's syntax errors and the singleton/discontiguous warnings. */
std::vector<PrologLspDiagnostic> PrologLspDiagnostics(const PrologLspDocument &doc);
/**
 * @brief SWI-Prolog's syntax check of the text (see the header comment), when swipl is found and
 * MEP_PROLOG_LINT is not 0. `path` (may be "") is the file, whose directory the check runs in.
 * `*ran` (may be null) tells whether swipl read the text: its errors then replace tree-sitter's.
 */
std::vector<PrologLspDiagnostic> PrologLspSwiplLint(const std::vector<std::string> &lines, const std::string &path,
                                                    bool *ran = nullptr);
/** @brief The document's diagnostics: PrologLspDiagnostics with swipl's syntax errors replacing tree-sitter's. */
std::vector<PrologLspDiagnostic> PrologLspAllDiagnostics(const PrologLspDocument &doc);
/** @brief `path:line:col: severity: message [code]`, 1-based, as `--lint` prints it. */
std::string PrologLspFormatDiagnostic(const std::string &path, const PrologLspDiagnostic &d);
/** @brief Whether a diagnostic makes `--lint` exit non-zero (an error or a warning). */
bool PrologLspDiagnosticFails(const PrologLspDiagnostic &d);

// --- Completion / hover / signature help -------------------------------------------

enum class PrologLspKind {
    Text = 1, Method = 2, Function = 3, Constructor = 4, Field = 5, Variable = 6, Class = 7, Interface = 8,
    Module = 9, Property = 10, Value = 12, Enum = 13, Keyword = 14, Snippet = 15, EnumMember = 20, Constant = 21,
    Struct = 22, Operator = 24, TypeParameter = 25,
};

struct PrologLspCompletionItem {
    std::string label;        // name/arity, a variable, a module
    std::string insert_text;  // the name (quoted when it must be)
    PrologLspKind kind = PrologLspKind::Text;
    std::string detail;
    std::string documentation;
    int replace_start = 0, replace_end = 0;  // byte columns on the request's line
};

std::vector<PrologLspCompletionItem> PrologLspCompletions(const PrologLspDocument &doc, int line, int col);

struct PrologLspHoverInfo {
    bool found = false;
    std::string text;  // markdown
    PrologLspRange range;
};

PrologLspHoverInfo PrologLspHover(const PrologLspDocument &doc, int line, int col);

struct PrologLspSignature {
    std::string label;  // `name(+Arg:type, -Out) is det`
    struct Param {
        int start = 0, end = 0;  // byte offsets of the argument in label
        std::string doc;         // its @arg text, as Markdown
    };
    std::vector<Param> params;
    std::string documentation;
};

struct PrologLspSignatureHelp {
    bool found = false;
    std::vector<PrologLspSignature> signatures;  // one per arity, smallest first
    int active_signature = 0;                     // the smallest arity with room for the argument
    int active_param = 0;
};

PrologLspSignatureHelp PrologLspSignatureAt(const PrologLspDocument &doc, int line, int col);

// --- Navigation -------------------------------------------------------------------------

struct PrologLspLocation {
    std::string path;  // "" for the document itself
    PrologLspRange range;
};

std::vector<PrologLspLocation> PrologLspDefinition(const PrologLspDocument &doc, int line, int col);

struct PrologLspReference {
    PrologLspRange range;
    bool is_definition = false;  // a clause head (or a variable's first occurrence)
};

/** @brief The predicate (all its clauses, calls, closures, indicators) or the clause's variable at the position. */
std::vector<PrologLspReference> PrologLspReferences(const PrologLspDocument &doc, int line, int col);

struct PrologLspTextEdit {
    PrologLspRange range;
    std::string new_text;
};

struct PrologLspRenameTarget {
    bool found = false;
    PrologLspRange range;
    std::string placeholder;
};

PrologLspRenameTarget PrologLspPrepareRename(const PrologLspDocument &doc, int line, int col);
std::vector<PrologLspTextEdit> PrologLspRename(const PrologLspDocument &doc, int line, int col,
                                               const std::string &new_name, std::string *error);

// --- Outline / folding ---------------------------------------------------------

enum class PrologLspSymbolKind {
    File = 1, Module = 2, Namespace = 3, Package = 4, Class = 5, Method = 6, Property = 7, Field = 8,
    Constructor = 9, Enum = 10, Interface = 11, Function = 12, Variable = 13, Constant = 14, Key = 20,
    EnumMember = 22, Struct = 23, Event = 24, Operator = 25, TypeParameter = 26,
};

struct PrologLspSymbol {
    std::string name;
    std::string detail;
    PrologLspSymbolKind kind = PrologLspSymbolKind::Function;
    PrologLspRange range;
    PrologLspRange sel_range;
    int parent = -1;
};

/** @brief Directives and predicates (one per name/arity, spanning its clauses; a multi-clause one lists them). */
std::vector<PrologLspSymbol> PrologLspSymbols(const PrologLspDocument &doc);

struct PrologLspFold {
    int start_line = 0, end_line = 0;
    std::string kind;  // "" or "comment" or "imports"
};

std::vector<PrologLspFold> PrologLspFolds(const PrologLspDocument &doc);

#endif  // MEP_PROLOG_LSP_H
