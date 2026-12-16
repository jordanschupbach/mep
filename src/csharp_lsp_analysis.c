#include "csharp_lsp_analysis.h"
#include "csharp_lsp_doc_text.h"

typedef struct {
    CsLspProject *store;
    CsLayer cache;
    size_t version;
} Project;
static void layer_free(CsLayer *l) {
    if (l->tables) cs_lsp_source_tables_free(l->tables);
    arena_free(&l->arena);
    *l = (CsLayer){0};
}
static void layer_add(CsLayer *l, const CsLspSourceRows *rows, StrView path) {
    for (size_t i = 0; i < rows->types.len; i++) {
        const CsLspSourceTypeRow *r = &rows->types.items[i];
        CsLspSourceTypeCandidate c = {str_view(&r->name), str_view(&r->namespace_name), str_view(&r->owner),
                                      r->type_parameters.len, r};
        cs_lsp_source_add_type(l->tables, c.name, c.arity, c.namespace_name, c.owner, l->types.len);
        Str full = STR_INIT;
        cs_lsp_source_type_full_name(&c, &full);
        CsTypeEntry entry = {r, path, sv_make(arena_strndup(&l->arena, str_cstr(&full), full.len), full.len)};
        arena_push(&l->arena, &l->types, entry);
        str_free(&full);
    }
    for (size_t i = 0; i < rows->members.len; i++) {
        const CsLspSourceMemberRow *r = &rows->members.items[i];
        cs_lsp_source_add_member(l->tables, str_view(&r->owner), l->members.len, r->is_extension);
        CsMemberEntry entry = {r, path};
        arena_push(&l->arena, &l->members, entry);
    }
}
void *cs_lsp_project_create(void) {
    Project *p = xcalloc(1, sizeof(*p));
    p->store = cs_lsp_project_store_create();
    return p;
}
void cs_lsp_project_free(void *data) {
    Project *p = data;
    if (!p) return;
    layer_free(&p->cache);
    cs_lsp_project_store_free(p->store);
    free(p);
}
CsLspProject *cs_lsp_project_storage(void *data) {
    Project *p = data;
    return p->store;
}
static const CsLayer *project_layer(Project *p) {
    size_t version = cs_lsp_project_store_version(p->store);
    if (!p->cache.tables || version != p->version) {
        layer_free(&p->cache);
        arena_init(&p->cache.arena);
        p->cache.tables = cs_lsp_source_tables_create();
        for (size_t i = 0; i < cs_lsp_project_store_count(p->store); i++) {
            CsLspProjectFile file = cs_lsp_project_store_file(p->store, i);
            layer_add(&p->cache, file.declarations, file.path);
        }
        p->version = version;
    }
    return &p->cache;
}
const CsLspSourceTables *cs_layer_at(const void *data, size_t index) {
    const CsAnalysis *a = data;
    return a->layers[index]->tables;
}
StrView cs_stored_line(const void *context, size_t index) {
    const StrList *lines = context;
    return str_view(&lines->items[index]);
}

bool cs_parse_lines(const StrList *lines, CsParsedTree *tree) {
    Str text = STR_INIT;
    if (lines) cs_lsp_doc_join_lines(lines, lines->len, cs_stored_line, &text);
    bool parsed = cs_parse_language_utf8(tree, str_cstr(&text), text.len);
    str_free(&text);
    return parsed;
}

void cs_analysis_start(CsAnalysis *a, const void *project, const StrList *lines) {
    *a = (CsAnalysis){0};
    arena_init(&a->arena);
    arena_init(&a->file.arena);
    cs_parse_lines(lines, &a->tree);
    a->bindings = cs_lsp_bindings_create();
    cs_lsp_analyze_tree(&a->tree, a->bindings, &a->rows);
    a->file.tables = cs_lsp_source_tables_create();
    layer_add(&a->file, &a->rows, SV_LIT(""));
    a->layers[a->count++] = &a->file;
    if (project) a->layers[a->count++] = project_layer((Project *)project);
}
void cs_analysis_free(CsAnalysis *a) {
    for (size_t i = 0; i < a->names.len; i++)
        cs_lsp_free_type_name(a->names.items[i]);
    for (size_t i = 0; i < a->contexts.len; i++)
        cs_lsp_context_free(a->contexts.items[i]);
    layer_free(&a->file);
    cs_lsp_source_rows_free(&a->rows);
    cs_lsp_bindings_free(a->bindings);
    cs_parsed_tree_free(&a->tree);
    arena_free(&a->arena);
}
static StrView *views(CsAnalysis *a, const StrList *list) {
    StrView *out = arena_calloc(&a->arena, list->len, sizeof(*out));
    for (size_t i = 0; i < list->len; i++)
        out[i] = str_view(&list->items[i]);
    return out;
}
CsScope cs_scope_at(CsAnalysis *a, const CsPositionedNode *node) {
    CsLspContext *ctx = arena_calloc(&a->arena, 1, sizeof(*ctx));
    arena_push(&a->arena, &a->contexts, ctx);
    cs_lsp_context_at(&cs_lsp_symbol_ops, cs_lsp_context_fields, cs_source_text(&a->tree), a->tree.root, node, ctx);
    return (CsScope){str_view(&ctx->namespace_name), views(a, &ctx->usings), views(a, &ctx->enclosing), ctx->usings.len,
                     ctx->enclosing.len};
}
