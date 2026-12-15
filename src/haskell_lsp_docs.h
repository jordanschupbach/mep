#ifndef MEP_HASKELL_LSP_DOCS_H
#define MEP_HASKELL_LSP_DOCS_H

#include "haskell_lsp_lookup.h"
#include "haskell_lsp_stdlib.h"

#ifdef __cplusplus
extern "C" {
#endif

Str haskell_decl_markdown(const HaskellDecl *decl, StrView module);
Str haskell_members_markdown(const HaskellDeclTable *table, const HaskellDecl *owner);
Str haskell_std_markdown(const HaskellStdEntry *entry);
Str haskell_parameter_markdown(StrView doc);
Str haskell_hover_markdown(HaskellLookup lookup, const HaskellTokens *tokens, size_t index, int line, int col, HaskellNameRange *range, int *end_line);
Str haskell_doc_for(HaskellLookup lookup, bool current_document, StrView name);

#ifdef __cplusplus
}
#endif

#endif
