#ifndef MEP_HASKELL_LSP_LOOKUP_H
#define MEP_HASKELL_LSP_LOOKUP_H

#include "haskell_lsp_extract.h"
#include "haskell_lsp_stdlib.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(const HaskellStdEntry *) HaskellStdEntries;
typedef struct HaskellStdIndex {
    StrMap by_module, by_name;
    HaskellNames modules;
} HaskellStdIndex;

typedef struct HaskellLookup {
    const HaskellFileDecls *const *files;  /* Current document first, if present. */
    size_t count;
    const HaskellStdIndex *stdlib;
} HaskellLookup;

typedef struct HaskellDeclRef {
    size_t file;
    int index;
} HaskellDeclRef;

typedef struct HaskellMatches {
    ARRAY(HaskellDeclRef) declarations;
    HaskellStdEntries stdlib;
} HaskellMatches;

typedef struct HaskellTarget {
    HaskellMatches matches;
    const HaskellBinding *local;
    StrView module;
} HaskellTarget;

typedef struct HaskellNameRange {
    int line, col, end_col;
} HaskellNameRange;

typedef struct HaskellReference {
    HaskellNameRange range;
    bool is_definition;
} HaskellReference;

typedef struct HaskellDefinition {
    StrView path;
    HaskellNameRange range;
} HaskellDefinition;

typedef ARRAY(HaskellReference) HaskellReferences;
typedef ARRAY(HaskellDefinition) HaskellDefinitions;

typedef struct HaskellRenameSite {
    StrView name;
    HaskellNameRange range;
} HaskellRenameSite;

HaskellTarget haskell_resolve_token(HaskellLookup lookup, const HaskellTokens *tokens, size_t index);
HaskellDefinitions haskell_definitions(HaskellLookup lookup, const HaskellTokens *tokens, size_t index, int line, int col);
void haskell_definitions_free(HaskellDefinitions *definitions);
HaskellReferences haskell_references(HaskellLookup lookup, HaskellExtractInput input, size_t index);
void haskell_references_free(HaskellReferences *references);
HaskellRenameSite haskell_rename_site(HaskellLookup lookup, const HaskellTokens *tokens, size_t index);
bool haskell_rename_valid(StrView current, StrView replacement);

HaskellStdIndex haskell_std_index(void);
void haskell_std_index_free(HaskellStdIndex *index);
const HaskellStdEntries *haskell_std_module(const HaskellStdIndex *index, StrView module);
const HaskellStdEntries *haskell_std_name(const HaskellStdIndex *index, StrView name);

HaskellNames haskell_modules_for(const HaskellFileDecls *file, StrView qualifier);
void haskell_names_free(HaskellNames *names);
bool haskell_import_brings(const HaskellParsedImport *import, StrView name);
bool haskell_implicit_prelude(const HaskellFileDecls *file);
HaskellMatches haskell_lookup_module(HaskellLookup lookup, StrView module, StrView name);
void haskell_lookup_module_append(HaskellLookup lookup, StrView module, StrView name, HaskellMatches *out, int depth);
HaskellMatches haskell_lookup_unqualified(HaskellLookup lookup, StrView name);
HaskellMatches haskell_lookup_qualified(HaskellLookup lookup, StrView qualifier, StrView name);
/** @brief Collects declarations and re-exports, sharing the traversal limit across calls. */
HaskellMatches haskell_module_names(HaskellLookup lookup, StrView module, StrMap *seen);
void haskell_matches_free(HaskellMatches *matches);

#ifdef __cplusplus
}
#endif
#endif
