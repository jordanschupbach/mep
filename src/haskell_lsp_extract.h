#ifndef MEP_HASKELL_LSP_EXTRACT_H
#define MEP_HASKELL_LSP_EXTRACT_H

#include "haskell_lsp_layout.h"
#include "base/map.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct HaskellExtractInput {
    const HaskellTokens *tokens;
    const HaskellCodeTokens *code;
} HaskellExtractInput;

typedef ARRAY(StrView) HaskellNames;

typedef struct HaskellParsedImport {
    StrView module, alias;
    int line, col, end_col;
    bool qualified, hiding, has_list, list_has_subs;
    HaskellNames names;
} HaskellParsedImport;

typedef struct HaskellReexport {
    StrView qualifier, name;
} HaskellReexport;

typedef ARRAY(HaskellReexport) HaskellReexports;

typedef struct HaskellBinding {
    StrView name;
    size_t token, scope_start, scope_end;
    Str type;
} HaskellBinding;

typedef ARRAY(HaskellBinding) HaskellBindings;

typedef enum HaskellDeclKind {
    HS_DECL_MODULE, HS_DECL_FUNCTION, HS_DECL_DATA, HS_DECL_NEWTYPE,
    HS_DECL_TYPE, HS_DECL_FAMILY, HS_DECL_CLASS, HS_DECL_METHOD,
    HS_DECL_INSTANCE, HS_DECL_CONSTRUCTOR, HS_DECL_FIELD, HS_DECL_PATTERN,
    HS_DECL_FOREIGN,
} HaskellDeclKind;

typedef struct HaskellDecl {
    HaskellDeclKind kind;
    Str name, signature, type, doc, container;
    HaskellTypeParts parts;
    int line, col, end_line, end_col, def_line, def_col;
    bool has_sig;
} HaskellDecl;

typedef ARRAY(int) HaskellDeclIndices;

typedef struct HaskellDeclTable {
    ARRAY(HaskellDecl) declarations;
    StrMap by_name;
} HaskellDeclTable;

typedef struct HaskellFileDecls {
    StrView path;
    StrView module;
    Str module_doc;
    int module_line, module_col;
    bool no_prelude;
    ARRAY(HaskellParsedImport) imports;
    HaskellReexports reexports;
    HaskellBindings locals;
    HaskellDeclTable table;
} HaskellFileDecls;

/** @brief Returns owned declaration data. Views borrow the input source text. */
HaskellFileDecls haskell_extract_file(StrView source, HaskellExtractInput input, bool want_locals);
const HaskellDeclIndices *haskell_file_find_decls(const HaskellDeclTable *table, StrView name);
void haskell_decl_table_free(HaskellDeclTable *table);
void haskell_file_decls_free(HaskellFileDecls *file);

#ifdef __cplusplus
}
#endif
#endif
