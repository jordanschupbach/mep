// Editor queries over a request-local syntax tree, bindings and type model.
#include "csharp_lsp_analysis.h"
#include "csharp_lsp_doc_text.h"

typedef struct {
    CsAnalysis *a;
    CsResolved receiver, type;
    CsMembers members;
} Query;
static const CsPositionedNode *token_at(const CsAnalysis *a, int line, int col) {
    int pos = cs_source_offset_of(&a->tree.source.index, line, col);
    return cs_lsp_token_at(&cs_tree_token_reader, a->tree.tokens.data, a->tree.tokens.count, pos);
}
static void local_type(void *data, int symbol, Str *out) {
    Query *q = data;
    CsAnalysis *a = q->a;
    CsLspLocalBindingView binding = cs_lsp_binding_at(a->bindings, (size_t)symbol);
    CsLspBindingDecl decl = binding.declaration;
    if (decl.kind == CS_LSP_LOCAL_LOCAL_FUNCTION) {
        if (decl.declaration)
            cs_lsp_declaration_signature(&cs_lsp_symbol_ops, cs_source_text(&a->tree), decl.declaration, out);
        else
            str_append(out, binding.name);
        return;
    }
    StrView text = decl.type ? node_text(a, decl.type) : SV_LIT("");
    if (!decl.type || sv_eq_cstr(text, "var")) {
        CsResolved t = cs_local_type(a, symbol, 0);
        if (known(t)) text = cs_display_type(a, empty_name(t.name) ? cs_read_type(a, t.full) : t.name);
    }
    str_append(out, text);
}
static StrView member_name(const void *data, size_t i) {
    const Query *q = data;
    return q->members.items[i].name;
}
static StrView member_display(const void *data, size_t i) {
    const Query *q = data;
    const CsMember *m = &q->members.items[i];
    if (m->signature.len) return m->signature;
    Str s = STR_INIT;
    str_append(&s, cs_display_type(q->a, m->type));
    str_append_cstr(&s, " ");
    str_append(&s, m->name);
    str_append(&s, m->params);
    return take_text(q->a, &s);
}
static StrView member_doc(const void *data, size_t i) {
    const Query *q = data;
    return q->members.items[i].doc;
}
static CsLspMemberDisplay member_view(const void *data, size_t i) {
    const Query *q = data;
    const CsMember *m = &q->members.items[i];
    return (CsLspMemberDisplay){m->name, m->kind, member_display(data, i), m->doc, m->is_extension};
}
static CsLspCompletionReceiver receiver(void *data, const CsPositionedNode *node) {
    Query *q = data;
    CsResolved t = cs_infer_type(q->a, node, 0);
    q->receiver = t;
    return (CsLspCompletionReceiver){t.ns, t.is_static ? t.full : SV_LIT(""), known(t), t.is_static};
}
static bool find_members(void *data, const CsPositionedNode *node, StrView name, bool qualified) {
    Query *q = data;
    q->members = qualified ? cs_accessible(q->a, q->receiver, name, node) : cs_enclosing(q->a, node, name);
    return q->members.len > 0;
}
static void complete_members(void *data, CsLspCompletion *out, const CsPositionedNode *node, bool qualified) {
    Query *q = data;
    find_members(q, node, SV_LIT(""), qualified);
    cs_lsp_completion_members(out, q->members.len, q, member_name, member_view);
}
typedef struct {
    CsAnalysis *a;
    CsLspCompletion *out;
    CsLspCompletionType kind;
} TypeList;
static StrView type_signature(CsResolved t) {
    return t.bcl ? sv_from_cstr(t.bcl->signature) : str_view(&t.source->row->signature);
}
static StrView type_doc(CsResolved t) {
    return t.bcl ? sv_from_cstr(t.bcl->doc) : str_view(&t.source->row->documentation);
}
static void complete_type(void *data, size_t layer, size_t i) {
    TypeList *list = data;
    CsResolved t = {0};
    if (layer == SV_NPOS) {
        size_t count;
        t.bcl = &CsBclTypes(&count)[i];
        t.full = cs_bcl_normalized_type_name(i);
    } else {
        t.source = &list->a->layers[layer]->types.items[i];
        t.full = t.source->full;
    }
    CsLspTypeName name = {0};
    cs_lsp_parse_type_name(t.full, &name);
    cs_lsp_completion_type(list->out, list->kind, cs_display_type(list->a, &name), type_kind(t), type_signature(t),
                           type_doc(t));
    cs_lsp_free_type_name(&name);
}
static void complete_types(void *data, CsLspCompletion *out, const CsPositionedNode *node, StrView ns,
                           CsLspCompletionType kind) {
    Query *q = data;
    CsAnalysis *a = q->a;
    TypeList list = {a, out, kind};
    if (kind != CS_LSP_COMPLETION_VISIBLE_TYPE) {
        cs_lsp_namespace_types(ns, a, a->count, cs_layer_at, complete_type, &list);
        return;
    }
    CsScope scope = cs_scope_at(a, node);
    StrList names = STRLIST_INIT;
    cs_lsp_visible_namespaces(scope.ns, scope.imports, scope.import_count, &names);
    for (size_t i = 0; i < names.len; i++)
        cs_lsp_namespace_types(str_view(&names.items[i]), a, a->count, cs_layer_at, complete_type, &list);
    strlist_free(&names);
}
static void complete_namespaces(void *data, CsLspCompletion *out, StrView parent) {
    Query *q = data;
    StrList names = STRLIST_INIT;
    cs_lsp_child_namespaces(parent, q->a, q->a->count, cs_layer_at, &names);
    for (size_t i = 0; i < names.len; i++)
        cs_lsp_completion_namespace(out, parent, str_view(&names.items[i]));
    strlist_free(&names);
}
CsLspCompletion *cs_lsp_feature_completion(const void *project, const StrList *lines, int line, int col) {
    CsAnalysis a;
    cs_analysis_start(&a, project, lines);
    Query q = {.a = &a};
    static const CsLspCompletionOps ops = {receiver, complete_members, complete_types, complete_namespaces, local_type};
    StrView text = lines && line >= 0 && (size_t)line < lines->len ? str_view(&lines->items[line]) : SV_LIT("");
    CsLspCompletion *result = cs_lsp_completions_at(&a.tree, a.bindings, text, line, col, &ops, &q);
    cs_analysis_free(&a);
    return result;
}
static CsLspNameReceiver name_receiver(void *data, const CsPositionedNode *node) {
    CsLspCompletionReceiver r = receiver(data, node);
    return (CsLspNameReceiver){r.namespace_name, r.is_static};
}
static bool resolve_type(void *data, const CsPositionedNode *node, StrView text) {
    Query *q = data;
    CsResolved t = cs_resolve_text(q->a, text, node);
    if (!known(t)) return false;
    q->type = t;
    return true;
}
static bool namespace_exists(const void *data, StrView name) {
    const Query *q = data;
    return cs_namespace_exists(q->a, name);
}
static CsLspHoverTarget lookup(void *data, const CsPositionedNode *node) {
    Query *q = data;
    Str ns = STR_INIT;
    static const CsLspNameResolveOps ops = {name_receiver, find_members, resolve_type, namespace_exists};
    const CsPositionedNode *decl = cs_lsp_resolve_name_site(node, cs_source_text(&q->a->tree), &ops, q, &ns);
    return (CsLspHoverTarget){decl, q->members.len, known(q->type), take_text(q->a, &ns)};
}
static void hover_type(void *data, Str *out) {
    Query *q = data;
    CsResolved t = q->type;
    cs_lsp_hover_type(type_signature(t), t.bcl ? sv_from_cstr(t.bcl->name) : t.full, type_doc(t), t.bcl != NULL, out);
}
static bool predefined(void *data, const CsPositionedNode *node, Str *out) {
    Str name = STR_INIT;
    cs_lsp_doc_token_value(node ? node->green : NULL, &name);
    bool found = resolve_type(data, node, str_view(&name));
    str_free(&name);
    if (found) hover_type(data, out);
    return found;
}
static void hover_members(void *data, Str *out) {
    Query *q = data;
    cs_lsp_hover_members(q->members.len, q, member_display, member_doc, out);
}
bool cs_lsp_feature_hover(const void *project, const StrList *lines, int line, int col, CsSourceRange *range,
                          Str *text) {
    CsAnalysis a;
    cs_analysis_start(&a, project, lines);
    Query q = {.a = &a};
    static const CsLspHoverOps ops = {predefined, local_type, lookup, hover_type, hover_members};
    bool found = cs_lsp_hover_at(&a.tree, token_at(&a, line, col), a.bindings, &ops, &q, range, text);
    cs_analysis_free(&a);
    return found;
}
static bool source_member(const void *data, size_t i, CsLspDefinitionTarget *result) {
    const Query *q = data;
    const CsMemberEntry *src = q->members.items[i].source;
    if (!src) return false;
    *result = (CsLspDefinitionTarget){src->path, src->row->range};
    return true;
}
static bool source_type(const void *data, CsLspDefinitionTarget *result) {
    const Query *q = data;
    const CsTypeEntry *src = q->type.source;
    if (!src) return false;
    *result = (CsLspDefinitionTarget){src->path, src->row->range};
    return true;
}
bool cs_lsp_feature_definition(const void *project, const StrList *lines, int line, int col, CsSourceRange *range,
                               Str *path) {
    CsAnalysis a;
    cs_analysis_start(&a, project, lines);
    Query q = {.a = &a};
    static const CsLspDefinitionOps ops = {lookup, source_member, source_type};
    CsLspDefinitionTarget result = {0};
    bool found = cs_lsp_definition_at(&a.tree, token_at(&a, line, col), a.bindings, &ops, &q, &result);
    if (found) {
        *range = result.range;
        str_append(path, result.path);
    }
    cs_analysis_free(&a);
    return found;
}
static size_t candidates(void *data, CsLspCallPosition call, StrView name) {
    Query *q = data;
    CsAnalysis *a = q->a;
    switch (call.kind) {
        case CS_LSP_CALL_MEMBER:
            q->members = cs_accessible(a, cs_infer_type(a, call.receiver, 0), name, call.target);
            break;
        case CS_LSP_CALL_NAME: q->members = cs_enclosing(a, call.target, name); break;
        case CS_LSP_CALL_CONSTRUCTOR:
            q->members = cs_members(a, cs_declared_type(a, call.target), SV_LIT(""), false);
            break;
        case CS_LSP_CALL_INDEXER:
            q->members = cs_members(a, cs_infer_type(a, call.receiver, 0), SV_LIT(""), true);
            break;
        case CS_LSP_CALL_NONE: break;
    }
    return q->members.len;
}
static CsLspSignatureView signature(const void *data, size_t i) {
    const Query *q = data;
    const CsMember *m = &q->members.items[i];
    StrView type =
        sv_eq_cstr(m->kind, "method") || sv_eq_cstr(m->kind, "indexer") ? cs_display_type(q->a, m->type) : SV_LIT("");
    return (CsLspSignatureView){m->name, type, m->kind, m->params, m->doc, m->is_extension, m->bcl != NULL};
}
void cs_lsp_feature_signatures(const void *project, const StrList *lines, int line, int col, CsLspSignatureRows *out) {
    CsAnalysis a;
    cs_analysis_start(&a, project, lines);
    Query q = {.a = &a};
    static const CsLspSignatureQueryOps ops = {candidates, signature};
    cs_lsp_signatures_at(&a.tree, line, col, a.bindings, &ops, &q, out);
    cs_analysis_free(&a);
}
