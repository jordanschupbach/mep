#pragma once
#include "base/arena_array.h"
#include "csharp_parser.h"
#include "csharp_lsp_features.h"
#include "csharp_lsp_inference.h"
#include "csharp_lsp_source_tables.h"
#include "csharp_lsp_bcl_index.h"
#include "csharp_lsp_bcl.h"

// The file and project layers borrow their rows from the parsed document
// and project store. Refresh the project layer whenever the store changes.
typedef struct {
    const CsLspSourceTypeRow *row;
    StrView path, full;
} CsTypeEntry;
typedef struct {
    const CsLspSourceMemberRow *row;
    StrView path;
} CsMemberEntry;
typedef struct {
    Arena arena;
    CsLspSourceTables *tables;
    ARRAY(CsTypeEntry) types;
    ARRAY(CsMemberEntry) members;
} CsLayer;

typedef struct {
    CsParsedTree tree;
    CsLspBindings *bindings;
    CsLspSourceRows rows;
    CsLayer file;
    const CsLayer *layers[2];
    size_t count;
    Arena arena;
    ARRAY(CsLspTypeName *) names;
    ARRAY(CsLspContext *) contexts;
} CsAnalysis;
typedef struct {
    StrView ns;
    StrView *imports, *owners;
    size_t import_count, owner_count;
} CsScope;
typedef struct CsArgument {
    StrView key;
    const CsLspTypeName *value;
    const struct CsArgument *next;
} CsArgument;
typedef struct {
    const CsLspTypeName *name;
    const CsBclType *bcl;
    const CsTypeEntry *source;
    StrView full, ns;
    const CsArgument *args;
    bool is_static;
} CsResolved;
typedef struct {
    const CsBclMember *bcl;
    const CsMemberEntry *source;
    StrView name, kind, signature, params, doc;
    const CsLspTypeName *type;
    bool is_static, is_extension;
} CsMember;
typedef ARRAY(CsMember) CsMembers;
static inline bool known(CsResolved t) {
    return t.source || t.bcl;
}
static inline bool is_array(CsResolved t) {
    return t.name && t.name->ranks.len;
}
static inline bool empty_name(const CsLspTypeName *t) {
    return !t || (!t->name.len && !t->tuple.len);
}
static inline StrView type_kind(CsResolved t) {
    return sv_from_cstr(t.bcl ? t.bcl->kind : t.source ? t.source->row->kind : "");
}
static inline StrView keep(CsAnalysis *a, StrView s) {
    return sv_make(arena_strndup(&a->arena, s.ptr ? s.ptr : "", s.len), s.len);
}
static inline StrView take_text(CsAnalysis *a, Str *s) {
    StrView v = keep(a, str_view(s));
    str_free(s);
    return v;
}
static inline StrView node_text(CsAnalysis *a, const CsPositionedNode *n) {
    Str t = cs_text_utf8(cs_source_slice(&a->tree, cs_span(n)));
    return take_text(a, &t);
}
void cs_analysis_start(CsAnalysis *a, const void *project, const StrList *lines);
void cs_analysis_free(CsAnalysis *a);
CsScope cs_scope_at(CsAnalysis *a, const CsPositionedNode *node);
const CsLspSourceTables *cs_layer_at(const void *data, size_t index);
CsLspTypeName *cs_read_type(CsAnalysis *a, StrView text);
StrView cs_display_type(CsAnalysis *a, const CsLspTypeName *name);
CsResolved cs_resolve_text(CsAnalysis *a, StrView text, const CsPositionedNode *node);
CsResolved cs_declared_type(CsAnalysis *a, const CsPositionedNode *node);
CsResolved cs_infer_type(CsAnalysis *a, const CsPositionedNode *node, int depth);
CsResolved cs_local_type(CsAnalysis *a, int symbol, int depth);
CsMembers cs_members(CsAnalysis *a, CsResolved type, StrView name, bool inherited);
CsMembers cs_accessible(CsAnalysis *a, CsResolved type, StrView name, const CsPositionedNode *node);
CsMembers cs_enclosing(CsAnalysis *a, const CsPositionedNode *node, StrView name);
bool cs_namespace_exists(const CsAnalysis *a, StrView name);
