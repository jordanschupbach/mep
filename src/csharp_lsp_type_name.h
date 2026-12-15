#ifndef MEP_CSHARP_LSP_TYPE_NAME_H
#define MEP_CSHARP_LSP_TYPE_NAME_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CsLspTypeName {
    Str name;
    ARRAY(struct CsLspTypeName) args;
    ARRAY(int) ranks;
    bool nullable;
    int pointer;
    ARRAY(struct CsLspTypeName) tuple;
    StrList tuple_names;
} CsLspTypeName;

void cs_lsp_parse_type_name(StrView text, CsLspTypeName* type);
void cs_lsp_free_type_name(CsLspTypeName* type);
StrView cs_lsp_keyword_type_full_name(StrView name);
StrView cs_lsp_full_name_keyword(StrView name);

typedef struct {
    StrView name;
    size_t arguments;
    size_t tuple_count;
    size_t tuple_names;
    const int* ranks;
    size_t rank_count;
    bool nullable;
    int pointer;
} CsLspTypeView;

typedef struct {
    CsLspTypeView (*view)(const void* node);
    const void* (*child)(const void* node, bool tuple, size_t index);
    StrView (*tuple_name)(const void* node, size_t index);
} CsLspTypeViewOps;

void cs_lsp_show_type(const CsLspTypeViewOps* ops, const void* node, Str* output);
void cs_lsp_substitute_type(const CsLspTypeViewOps* ops, const void* node, const void* context,
                            const void* (*lookup)(const void*, StrView), CsLspTypeName* output);
StrView cs_lsp_bcl_namespace(StrView normalized_name);

typedef struct {
    StrView name;
    StrView namespace_name;
    StrView owner;
    size_t arity;
    const void* source;
} CsLspSourceTypeCandidate;

StrView cs_lsp_simple_type_name(StrView full_name);
void cs_lsp_source_type_full_name(const CsLspSourceTypeCandidate* candidate, Str* output);
const void* cs_lsp_choose_source_type(StrView name, StrView namespace_name, const StrView* imports, size_t import_count,
                                      const StrView* enclosing, size_t enclosing_count,
                                      const CsLspSourceTypeCandidate* candidates, size_t candidate_count);
size_t cs_lsp_resolve_bcl_type(StrView name, StrView namespace_name, const StrView* imports, size_t import_count);
bool cs_lsp_bcl_type_in_namespace(StrView full_name, StrView namespace_name);

void cs_lsp_method_type_params(StrView signature, StrView name, StrList* output);
bool cs_lsp_extension_receiver(StrView parameters, bool from_bcl, StrView* receiver);
void cs_lsp_visible_namespaces(StrView namespace_name, const StrView* imports, size_t count, StrList* output);

#ifdef __cplusplus
}
#endif

#endif
