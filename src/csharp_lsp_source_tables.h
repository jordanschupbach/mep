#ifndef MEP_CSHARP_LSP_SOURCE_TABLES_H
#define MEP_CSHARP_LSP_SOURCE_TABLES_H

#include "base/str.h"
#include "csharp_lsp_type_name.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CsLspSourceTables CsLspSourceTables;

typedef struct {
    const size_t* items;
    size_t length;
} CsLspSourceMatches;

CsLspSourceTables* cs_lsp_source_tables_create(void);
void cs_lsp_source_tables_free(CsLspSourceTables* tables);
void cs_lsp_source_add_type(CsLspSourceTables* tables, StrView name, size_t arity, StrView namespace_name,
                            StrView owner, size_t index);
void cs_lsp_source_add_member(CsLspSourceTables* tables, StrView owner, size_t index, bool extension);
CsLspSourceMatches cs_lsp_source_find_types(const CsLspSourceTables* tables, StrView name);
CsLspSourceMatches cs_lsp_source_find_members(const CsLspSourceTables* tables, StrView owner);
bool cs_lsp_source_has_namespace(const CsLspSourceTables* tables, StrView name);
size_t cs_lsp_source_namespace_count(const CsLspSourceTables* tables);
StrView cs_lsp_source_namespace_at(const CsLspSourceTables* tables, size_t index);

typedef struct {
    const void* source_type;
    size_t bcl_type;
} CsLspTypeMatch;

CsLspTypeMatch cs_lsp_resolve_indexed_type(StrView name, StrView namespace_name,
                                         const StrView* imports, size_t import_count,
                                         const StrView* owners, size_t owner_count,
                                         const void* context, size_t layer_count,
                                         const CsLspSourceTables* (*layer)(const void*, size_t),
                                         CsLspSourceTypeCandidate (*candidate)(const void*, size_t, size_t));

void cs_lsp_child_namespaces(StrView parent, const void* context, size_t layer_count,
                             const CsLspSourceTables* (*layer)(const void*, size_t), StrList* output);

void cs_lsp_namespace_types(StrView namespace_name, const void* context, size_t layer_count,
                             const CsLspSourceTables* (*layer)(const void*, size_t),
                             void (*emit)(void*, size_t layer, size_t index), void* output);

typedef struct CsLspMemberSearch CsLspMemberSearch;

typedef struct {
    StrView name;
    StrView kind;
    StrView signature;
} CsLspSourceMemberView;

typedef struct {
    const CsLspSourceTables* (*layer)(const void*, size_t);
    CsLspSourceMemberView (*member)(const void*, size_t layer, size_t index);
    void (*emit)(void*, size_t layer, size_t index);
} CsLspMemberSearchOps;

CsLspMemberSearch* cs_lsp_member_search_create(StrView name);
void cs_lsp_member_search_free(CsLspMemberSearch* search);
void cs_lsp_member_search_type(CsLspMemberSearch* search, StrView owner, bool bcl, bool inherited,
                               size_t layer_count, const CsLspMemberSearchOps* ops, void* context);

typedef struct {
    const CsLspSourceTables* (*layer)(const void*, size_t);
    void (*source)(const void*, size_t layer, size_t index, StrView* name, StrView* parameters);
    void (*emit)(void*, size_t layer, size_t index, StrView receiver);
} CsLspExtensionSearchOps;

void cs_lsp_extension_candidates(StrView name, const StrView* imports, size_t import_count, size_t layer_count,
                                 const CsLspExtensionSearchOps* ops, void* context);

#ifdef __cplusplus
}
#endif
#endif
