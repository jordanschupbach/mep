#ifndef MEP_HASKELL_LSP_H
#define MEP_HASKELL_LSP_H

// The analysis half of mep's own Haskell language server (the wire half is
// haskell_lsp_server.cpp, the `mep-haskell-lsp` binary; the `haskell_ls`
// entry in main.cpp's kBuiltinLsp spawns it). Everything here is a function of
// the document text plus the workspace index, so the whole server is testable
// without a client (haskell_lsp_test.cpp). Positions are 0-based lines and
// 0-based byte columns (`positionEncoding: "utf-8"`).
//
//   diagnostics   syntax errors (tree-sitter-haskell ERROR/MISSING nodes); no
//                 compiler check: GHC has no parse-only mode, and `ghc
//                 -fno-code` stops at the first import it cannot find;
//   declarations  the module and its export list, imports (qualified, `as`
//                 aliases), type signatures, function and pattern bindings,
//                 data/newtype declarations with their constructors and record
//                 fields, type synonyms and families, classes and their
//                 methods, instances, foreign imports, pattern synonyms, each
//                 with its Haddock comment (`-- |` and `{-| -}` before, `-- ^`
//                 after a constructor, field or argument), read by a layout-
//                 aware token walk from the document, the workspace's .hs
//                 files and MEP_HASKELL_PATH (colon-separated directories or
//                 files): a generated 60k-line binding indexes in well under a
//                 second;
//   scope         names resolve through the imports: `M.x` / `Alias.x` look in
//                 that module (its own declarations and what its export list
//                 re-exports), unqualified names in the locals (equation
//                 arguments, where/let bindings, `<-` binds, lambda and case
//                 patterns), the document, the unqualified imports and the
//                 Prelude; the library modules come from haskell_lsp_stdlib.h;
//   features      completion (after `Module.`/`Alias.` that module's names,
//                 after `value.` record fields, in an import a module name,
//                 else locals, declarations, imported names, keywords),
//                 hover (`name :: Type` plus the Haddock as Markdown, argument
//                 docs), signature help (the type with the argument under the
//                 cursor, by its position in the application), definition
//                 (across files), references/rename (document-wide; locals
//                 within their declaration), outline, folding. No formatting.

#include <memory>
#include <string>
#include <vector>

struct HaskellLspRange {
    int line = 0, col = 0, end_line = 0, end_col = 0;
};

class HaskellLspDocument;

/** @brief Parses and analyses a document (`path` its file, "" if none); every query below runs on the result. */
std::shared_ptr<const HaskellLspDocument> HaskellLspAnalyze(const std::vector<std::string> &lines,
                                                            const std::string &path = "");

// --- The workspace index --------------------------------------------------------------

/**
 * @brief Indexes the Haskell files (.hs .hs-boot) under `roots` (recursively; build/, dist-newstyle/,
 * node_modules/, hidden and symlinked directories skipped) and every entry of MEP_HASKELL_PATH (a
 * directory, scanned the same way, or a file). Replaces the previous index. An analysed document
 * shadows its own file's entry.
 */
void HaskellLspSetWorkspace(const std::vector<std::string> &roots);
/** @brief Adds (or re-reads) one file in the index, e.g. after it was saved. */
void HaskellLspIndexFile(const std::string &path);
/** @brief The number of declarations in the index (tests, diagnostics). */
size_t HaskellLspIndexSize();

/**
 * @brief Markdown documentation of NAME (`dataFrameSelect`, `Datamunge.dataFrameSelect`, `DataFrame`,
 * `R.call` through `doc`'s imports, `Data.Map.Strict.insertWith`, `foldr`): each declaration with
 * its signature and Haddock comment; a data type also lists its constructors and fields, a class its
 * methods, a module its header comment. "" when none. `doc` (may be null) is searched first.
 */
std::string HaskellLspDocFor(const std::string &name, const HaskellLspDocument *doc);

struct HaskellLspOutlineRow {
    std::string kind;       // module function data newtype type family class method instance constructor field
                            // pattern foreign
    std::string name;
    std::string signature;  // `name :: Type`, `data T a`, whitespace collapsed
    std::string summary;    // the Haddock comment's first sentence
    int line = 0;           // 0-based
    int depth = 0;
};

/** @brief The document's declarations in order, for the UI mode's Members panel (`--outline FILE`). */
std::vector<HaskellLspOutlineRow> HaskellLspOutline(const HaskellLspDocument &doc);

// --- Diagnostics ------------------------------------------------------------------

enum class HaskellLspSeverity { Error = 1, Warning = 2, Information = 3, Hint = 4 };

struct HaskellLspDiagnostic {
    HaskellLspRange range;
    HaskellLspSeverity severity = HaskellLspSeverity::Error;
    std::string code;  // stable id: syntax-error, missing
    std::string message;
};

std::vector<HaskellLspDiagnostic> HaskellLspDiagnostics(const HaskellLspDocument &doc);
/** @brief `path:line:col: severity: message [code]`, 1-based, as `--lint` prints it. */
std::string HaskellLspFormatDiagnostic(const std::string &path, const HaskellLspDiagnostic &d);
/** @brief Whether a diagnostic makes `--lint` exit non-zero (an error or a warning). */
bool HaskellLspDiagnosticFails(const HaskellLspDiagnostic &d);

// --- Completion / hover / signature help -------------------------------------------

enum class HaskellLspKind {
    Text = 1, Method = 2, Function = 3, Constructor = 4, Field = 5, Variable = 6, Class = 7, Interface = 8,
    Module = 9, Property = 10, Value = 12, Enum = 13, Keyword = 14, Snippet = 15, EnumMember = 20, Constant = 21,
    Struct = 22, Operator = 24, TypeParameter = 25,
};

struct HaskellLspCompletionItem {
    std::string label;
    std::string insert_text;
    HaskellLspKind kind = HaskellLspKind::Text;
    std::string detail;
    std::string documentation;
    int replace_start = 0, replace_end = 0;  // byte columns on the request's line
};

std::vector<HaskellLspCompletionItem> HaskellLspCompletions(const HaskellLspDocument &doc, int line, int col);

struct HaskellLspHoverInfo {
    bool found = false;
    std::string text;  // markdown
    HaskellLspRange range;
};

HaskellLspHoverInfo HaskellLspHover(const HaskellLspDocument &doc, int line, int col);

struct HaskellLspSignatureHelp {
    bool found = false;
    std::string label;  // `name :: Ctx => A -> B -> R`
    struct Param {
        int start = 0, end = 0;  // byte offsets of the argument's type in label
        std::string doc;         // its `-- ^` comment, as Markdown
    };
    std::vector<Param> params;
    std::string documentation;
    int active_param = 0;
};

HaskellLspSignatureHelp HaskellLspSignatureAt(const HaskellLspDocument &doc, int line, int col);

// --- Navigation -------------------------------------------------------------------------

struct HaskellLspLocation {
    std::string path;  // "" for the document itself
    HaskellLspRange range;
};

std::vector<HaskellLspLocation> HaskellLspDefinition(const HaskellLspDocument &doc, int line, int col);

struct HaskellLspReference {
    HaskellLspRange range;
    bool is_definition = false;
};

std::vector<HaskellLspReference> HaskellLspReferences(const HaskellLspDocument &doc, int line, int col);

struct HaskellLspTextEdit {
    HaskellLspRange range;
    std::string new_text;
};

struct HaskellLspRenameTarget {
    bool found = false;
    HaskellLspRange range;
    std::string placeholder;
};

HaskellLspRenameTarget HaskellLspPrepareRename(const HaskellLspDocument &doc, int line, int col);
std::vector<HaskellLspTextEdit> HaskellLspRename(const HaskellLspDocument &doc, int line, int col,
                                                 const std::string &new_name, std::string *error);

// --- Outline / folding --------------------------------------------------------------------

enum class HaskellLspSymbolKind {
    File = 1, Module = 2, Namespace = 3, Class = 5, Method = 6, Property = 7, Field = 8, Constructor = 9,
    Enum = 10, Interface = 11, Function = 12, Variable = 13, Constant = 14, EnumMember = 22, Struct = 23,
    Operator = 25, TypeParameter = 26,
};

struct HaskellLspSymbol {
    std::string name;
    std::string detail;
    HaskellLspSymbolKind kind = HaskellLspSymbolKind::Variable;
    HaskellLspRange range;
    HaskellLspRange sel_range;
    int parent = -1;
};

std::vector<HaskellLspSymbol> HaskellLspSymbols(const HaskellLspDocument &doc);

struct HaskellLspFold {
    int start_line = 0, end_line = 0;
    std::string kind;  // "" or "comment" or "imports"
};

std::vector<HaskellLspFold> HaskellLspFolds(const HaskellLspDocument &doc);

// --- Haddock -------------------------------------------------------------------------------

/** @brief Haddock markup (`@code@`, `'ident'`, `/emph/`, `__bold__`, `>>>` examples, bird tracks) as Markdown. */
std::string HaskellLspHaddockToMarkdown(const std::string &haddock);

#endif  // MEP_HASKELL_LSP_H
