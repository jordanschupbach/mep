#ifndef MEP_HASKELL_LSP_H
#define MEP_HASKELL_LSP_H

// The analysis half of mep's own Haskell language server (the wire half is
// haskell_lsp_server.c, the `mep-haskell-lsp` binary; the `haskell_ls`
// entry in main.cpp's kBuiltinLsp spawns it). Everything here is a function of
// the document text plus the workspace index, so the whole server is testable
// without a client (haskell_lsp_test.c). Positions are 0-based lines and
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

#include "haskell_lsp_complete.h"
#include "haskell_lsp_outline.h"
#include "haskell_lsp_signature.h"
#include "haskell_lsp_syntax.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct HaskellLspCore HaskellLspCore;
typedef struct HaskellLspDocument HaskellCoreDocument;

typedef struct HaskellCoreHover {
    Str text;
    HaskellSymbolRange range;
} HaskellCoreHover;

HaskellLspCore *haskell_core_new(void);
void haskell_core_free(HaskellLspCore *core);
void haskell_core_set_workspace(HaskellLspCore *core, StrView extra, const StrView *roots, size_t count);
void haskell_core_index_file(HaskellLspCore *core, StrView path);
size_t haskell_core_index_size(const HaskellLspCore *core);

/** @brief Copies the line contents and path. Release the result with haskell_core_document_free. */
HaskellCoreDocument *haskell_core_analyze(const StrView *lines, size_t count, StrView path);
void haskell_core_document_free(HaskellCoreDocument *doc);

Str haskell_core_doc_for(const HaskellLspCore *core, const HaskellCoreDocument *doc, StrView name);
HaskellOutline haskell_core_outline(const HaskellCoreDocument *doc);
HaskellSyntaxDiags haskell_core_diagnostics(const HaskellCoreDocument *doc);
HaskellSymbols haskell_core_symbols(const HaskellCoreDocument *doc);
HaskellSyntaxFolds haskell_core_folds(const HaskellCoreDocument *doc);

HaskellCoreHover haskell_core_hover(const HaskellLspCore *core, const HaskellCoreDocument *doc, int line, int col);
HaskellCompletions haskell_core_complete(const HaskellLspCore *core, const HaskellCoreDocument *doc, int line, int col);
HaskellSignatureHelp haskell_core_signature(const HaskellLspCore *core, const HaskellCoreDocument *doc, int line, int col);
/** @brief Result paths borrow the current workspace index until it is updated or freed. */
HaskellDefinitions haskell_core_definitions(const HaskellLspCore *core, const HaskellCoreDocument *doc, int line, int col);
HaskellReferences haskell_core_references(const HaskellLspCore *core, const HaskellCoreDocument *doc, int line, int col);
/** @brief The rename site name borrows the document text. */
HaskellRenameSite haskell_core_rename_site(const HaskellLspCore *core, const HaskellCoreDocument *doc, int line, int col);
HaskellReferences haskell_core_rename(const HaskellLspCore *core, const HaskellCoreDocument *doc, int line, int col, StrView name, Str *error);

Str haskell_core_format_diagnostic(StrView path, int line, int col, int severity, StrView code, StrView message);
bool haskell_core_diagnostic_fails(int severity);

#ifdef __cplusplus
}
#endif

#endif  // MEP_HASKELL_LSP_H
