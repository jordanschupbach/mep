#ifndef MEP_PERL_LSP_H
#define MEP_PERL_LSP_H

// The analysis half of mep's own Perl language server (the wire half is
// perl_lsp_server.cpp, the `mep-perl-lsp` binary; the `perl_ls` entry in
// main.cpp's kBuiltinLsp spawns it). Everything here is a function of the
// document text plus the workspace index, so the whole server is testable
// without a client (perl_lsp_test.cpp). Positions are 0-based lines and
// 0-based byte columns (`positionEncoding: "utf-8"`).
//
//   diagnostics   syntax errors (tree-sitter-perl ERROR/MISSING nodes); with
//                 MEP_PERL_CHECK=1 also `perl -c`'s verdict on a saved file
//                 (off by default: -c runs BEGIN blocks and `use`);
//   declarations  packages (`package X;`, `package X {...}`, `class`), subs
//                 and methods, `use constant` names, the bases of a package
//                 (`our @ISA`, `use parent`, `use base`, `:isa`), each with
//                 its POD: the =head2 block right before a sub (Rosetta's
//                 generated bindings), an `=head2 name` / `=item name`
//                 section anywhere in the file (CPAN style), else the `#`
//                 comments above it; read from the document, the workspace's
//                 Perl files and MEP_PERL_PATH (colon-separated directories or
//                 files) by a walk of the tree-sitter-perl tree;
//   types         receivers are typed from assignments: `my $x = P->new`,
//                 `= $y->m()` / `= f()` / `= P::f()` through the sub's return
//                 type (its POD's "Returns P::Q", `return $self`, `bless`, a
//                 constructor), `my ($self) = @_` / `shift` in a package's sub,
//                 chains; a method is looked up in the class and its bases;
//   features      completion (methods after `->`, names after `P::`,
//                 variables after a sigil, else subs, packages, builtins and
//                 keywords), hover (POD as Markdown), signature help,
//                 definition (across files), references/rename (subs
//                 document-wide, variables within their sub), outline,
//                 folding, formatting (perl_format.h).
//
// A .pl file is Perl unless it reads as Prolog (pl_dialect.h): a Prolog
// document gets no Perl diagnostics, and the index skips Prolog files.

#include <memory>
#include <string>
#include <vector>

struct PerlLspRange {
    int line = 0, col = 0, end_line = 0, end_col = 0;
};

class PerlLspDocument;

/** @brief Parses and analyses a document (`path` its file, "" if none); every query below runs on the result. */
std::shared_ptr<const PerlLspDocument> PerlLspAnalyze(const std::vector<std::string> &lines, const std::string &path = "");

// --- The workspace index --------------------------------------------------------------

/**
 * @brief Indexes the Perl files (.pm, .pl, .t; a .pl/.t that reads as Prolog is skipped) under `roots`
 * (recursively; build/, target/, node_modules/, blib/, hidden and symlinked directories skipped) and
 * every entry of MEP_PERL_PATH (a directory, scanned the same way, or a file). Replaces the previous
 * index. An analysed document shadows its own file's entry.
 */
void PerlLspSetWorkspace(const std::vector<std::string> &roots);
/** @brief Adds (or re-reads) one file in the index, e.g. after it was saved. */
void PerlLspIndexFile(const std::string &path);
/** @brief The number of declarations in the index (tests, diagnostics). */
size_t PerlLspIndexSize();

/**
 * @brief Markdown documentation of NAME (`Datamunge::DataFrame`, `DataFrame`, `DataFrame::select`,
 * `DataFrame->select`, `$df->select`, `select`, `read_csv`): the declarations whose qualified name ends
 * with it, each with its signature and POD; a package also lists its subs. "" when none. `doc` (may be
 * null) is searched before the index.
 */
std::string PerlLspDocFor(const std::string &name, const PerlLspDocument *doc);

struct PerlLspOutlineRow {
    std::string kind;       // package class sub method constant
    std::string name;
    std::string qualified;  // Pkg::name, Pkg
    std::string signature;
    std::string summary;    // the POD's first sentence
    int line = 0;           // 0-based
    int depth = 0;
};

/** @brief The document's declarations in order, for the UI mode's Members panel (`--outline FILE`). */
std::vector<PerlLspOutlineRow> PerlLspOutline(const PerlLspDocument &doc);

// --- Diagnostics ------------------------------------------------------------------

enum class PerlLspSeverity { Error = 1, Warning = 2, Information = 3, Hint = 4 };

struct PerlLspDiagnostic {
    PerlLspRange range;
    PerlLspSeverity severity = PerlLspSeverity::Error;
    std::string code;  // stable id: syntax-error, missing, perl-c
    std::string message;
};

std::vector<PerlLspDiagnostic> PerlLspDiagnostics(const PerlLspDocument &doc);
/**
 * @brief `perl -c`'s first error for the file at `path`, only when MEP_PERL_CHECK=1 and a perl is on
 * PATH (-c compiles, which runs BEGIN blocks and `use`d modules); empty otherwise.
 */
std::vector<PerlLspDiagnostic> PerlLspPerlCheck(const std::string &path, const std::vector<std::string> &lines);
/** @brief `path:line:col: severity: message [code]`, 1-based, as `--lint` prints it. */
std::string PerlLspFormatDiagnostic(const std::string &path, const PerlLspDiagnostic &d);
/** @brief Whether a diagnostic makes `--lint` exit non-zero (an error or a warning). */
bool PerlLspDiagnosticFails(const PerlLspDiagnostic &d);
/** @brief Whether the document reads as Prolog rather than Perl (pl_dialect.h). */
bool PerlLspIsProlog(const PerlLspDocument &doc);

// --- Completion / hover / signature help -------------------------------------------

enum class PerlLspKind {
    Text = 1, Method = 2, Function = 3, Constructor = 4, Field = 5, Variable = 6, Class = 7, Interface = 8,
    Module = 9, Property = 10, Value = 12, Enum = 13, Keyword = 14, Snippet = 15, EnumMember = 20, Constant = 21,
    Struct = 22,
};

struct PerlLspCompletionItem {
    std::string label;
    std::string insert_text;
    PerlLspKind kind = PerlLspKind::Text;
    std::string detail;
    std::string documentation;
    int replace_start = 0, replace_end = 0;  // byte columns on the request's line
};

std::vector<PerlLspCompletionItem> PerlLspCompletions(const PerlLspDocument &doc, int line, int col);

struct PerlLspHoverInfo {
    bool found = false;
    std::string text;  // markdown
    PerlLspRange range;
};

PerlLspHoverInfo PerlLspHover(const PerlLspDocument &doc, int line, int col);

struct PerlLspSignatureHelp {
    bool found = false;
    std::string label;
    std::vector<std::string> params;  // substrings of label
    std::string documentation;
    int active_param = 0;
};

PerlLspSignatureHelp PerlLspSignatureAt(const PerlLspDocument &doc, int line, int col);

// --- Navigation -------------------------------------------------------------------------

struct PerlLspLocation {
    std::string path;  // "" for the document itself
    PerlLspRange range;
};

std::vector<PerlLspLocation> PerlLspDefinition(const PerlLspDocument &doc, int line, int col);

struct PerlLspReference {
    PerlLspRange range;
    bool is_definition = false;
};

std::vector<PerlLspReference> PerlLspReferences(const PerlLspDocument &doc, int line, int col);

struct PerlLspTextEdit {
    PerlLspRange range;
    std::string new_text;
};

struct PerlLspRenameTarget {
    bool found = false;
    PerlLspRange range;
    std::string placeholder;
};

PerlLspRenameTarget PerlLspPrepareRename(const PerlLspDocument &doc, int line, int col);
std::vector<PerlLspTextEdit> PerlLspRename(const PerlLspDocument &doc, int line, int col, const std::string &new_name,
                                           std::string *error);

// --- Outline / folding --------------------------------------------------------------------

enum class PerlLspSymbolKind {
    File = 1, Module = 2, Namespace = 3, Package = 4, Class = 5, Method = 6, Property = 7, Field = 8,
    Constructor = 9, Function = 12, Variable = 13, Constant = 14,
};

struct PerlLspSymbol {
    std::string name;
    std::string detail;
    PerlLspSymbolKind kind = PerlLspSymbolKind::Function;
    PerlLspRange range;
    PerlLspRange sel_range;
    int parent = -1;
};

std::vector<PerlLspSymbol> PerlLspSymbols(const PerlLspDocument &doc);

struct PerlLspFold {
    int start_line = 0, end_line = 0;
    std::string kind;  // "" or "comment" or "imports"
};

std::vector<PerlLspFold> PerlLspFolds(const PerlLspDocument &doc);

// --- POD --------------------------------------------------------------------------------------

/** @brief POD (=head1 ... =cut) as Markdown: headings, lists, verbatim blocks, B<> I<> C<> L<> E<>. */
std::string PerlLspPodToMarkdown(const std::string &pod);

// --- Formatting ------------------------------------------------------------------------------

/**
 * @brief The formatter (perl_format.h) as edits, one per changed line; none when already formatted.
 * With 0 <= `first_line` <= `last_line` (0-based, inclusive) only those lines are changed
 * (rangeFormatting); the whole file is still read for the block structure. `indent` 0 reads the
 * step off the file.
 */
std::vector<PerlLspTextEdit> PerlLspFormat(const std::vector<std::string> &lines, int indent, std::string *error,
                                           int first_line = -1, int last_line = -1);

#endif  // MEP_PERL_LSP_H
