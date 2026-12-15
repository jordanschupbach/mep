#include "fortran_lsp_document.h"

#include "base/mem.h"

typedef struct ModelBuild {
    FortranLspDocument *doc;
    const FortranDocumentProvider *provider;
    FortranDeclarationModel declarations;
    bool fixed;
} ModelBuild;

static FortranOutlineConstruct source_construct(const void *ctx, size_t index) {
    const FortranConstruct *c = &((const FortranParsedSource *)ctx)->constructs.items[index];
    return (FortranOutlineConstruct){c->kind, c->open, c->close, c->parent};
}

static FortranScopeStmt source_statement(const void *ctx, int index) {
    const FortranParsedSourceStmt *s = &((const FortranParsedSource *)ctx)->statements.items[index];
    return (FortranScopeStmt){str_view(&s->parsed.unit_name), str_view(&s->parsed.unit_prefix), s->pos.line, s->end.line};
}

static int statement_construct(const void *ctx, size_t index) {
    return ((const FortranParsedSource *)ctx)->statements.items[index].construct;
}

static void import_module(void *ctx, StrView name) {
    ModelBuild *build = ctx;
    if (!build->provider || !build->provider->module || strmap_has(&build->doc->imports, name)) return;
    FortranDocumentImport imported = build->provider->module(build->provider->ctx, name);
    if (imported.document) {
        *(FortranDocumentImport *)strmap_put(&build->doc->imports, name, NULL) = imported;
    } else if (imported.release) {
        imported.release(imported.owner);
    }
}

static void declare(void *ctx, int statement, int scope) {
    fortran_model_declare(&((ModelBuild *)ctx)->declarations, statement, scope);
}

static FortranModelComment source_comment(void *ctx, size_t index) {
    const FortranLspDocument *doc = ((ModelBuild *)ctx)->doc;
    const FortranParsedComment *comment = &doc->src.comments.items[index];
    size_t row = (size_t)comment->pos.line;
    StrView line = row < doc->lines.len ? str_view(&doc->lines.items[row]) : SV_LIT("");
    return (FortranModelComment){line, str_view(&comment->text), comment->pos.line, comment->pos.col};
}

static void trailing_doc(void *ctx, int row, StrView text) {
    fortran_lsp_set_trailing_doc(&((ModelBuild *)ctx)->doc->indexes, row, text);
}

static void seal(void *ctx) {
    FortranLspDocument *doc = ((ModelBuild *)ctx)->doc;
    fortran_lsp_seal_components(&doc->indexes);
    doc->import_order = strmap_sorted_order(&doc->imports);
}

static void resolve(void *ctx) { fortran_model_resolve(&((ModelBuild *)ctx)->declarations); }

static void lint(void *ctx) {
    ModelBuild *build = ctx;
    fortran_model_lint(&build->declarations, build->fixed, &build->doc->diags);
}

FortranLspDocument *fortran_lsp_analyze(const StrList *lines, StrView path, const FortranDocumentProvider *provider) {
    FortranLspDocument *doc = xcalloc(1, sizeof *doc);
    fortran_lsp_indexes_init(&doc->indexes);
    fortran_model_scopes_init(&doc->scopes);
    strmap_init(&doc->imports, sizeof(FortranDocumentImport));
    doc->path = str_from(path);
    for (size_t i = 0; i < lines->len; i++) strlist_push(&doc->lines, str_view(&lines->items[i]));
    bool fixed = fortran_path_fixed_form(path);
    fortran_source_read(&doc->lines, (FortranReaderOptions){fixed, 72, 0}, &doc->src);

    const FortranScopeSource source = {
        &doc->src, doc->src.constructs.len, doc->src.statements.len, (int)doc->lines.len,
        source_construct, source_statement, statement_construct,
    };
    ModelBuild build = {.doc = doc, .provider = provider, .fixed = fixed};
    build.declarations = (FortranDeclarationModel){
        &doc->src, &doc->lines, &doc->syms, &doc->scopes, &doc->indexes, import_module, &build,
    };
    static const FortranModelBuildOps ops = {declare, source_comment, trailing_doc, seal, resolve, lint};
    fortran_build_model(&source, doc->src.comments.len, &doc->scopes, &ops, &build);
    if (provider && provider->module_names) doc->known_modules = provider->module_names(provider->ctx);
    return doc;
}

void fortran_lsp_document_free(FortranLspDocument *doc) {
    if (!doc) return;
    for (size_t i = 0; i < strmap_len(&doc->imports); i++) {
        const FortranDocumentImport *imported = strmap_value_at(&doc->imports, i);
        if (imported->release) imported->release(imported->owner);
    }
    free(doc->import_order);
    strmap_free(&doc->imports);
    strlist_free(&doc->known_modules);
    fortran_lsp_indexes_free(&doc->indexes);
    fortran_model_symbols_free(&doc->syms);
    fortran_model_scopes_free(&doc->scopes);
    fortran_source_free(&doc->src);
    fortran_diagnostics_free(&doc->diags);
    strlist_free(&doc->lines);
    str_free(&doc->path);
    free(doc);
}

StrView fortran_lsp_document_path(const FortranLspDocument *doc) { return str_view(&doc->path); }

const FortranLspDocument *fortran_lsp_import(const FortranLspDocument *doc, StrView name) {
    const FortranDocumentImport *imported = strmap_get(&doc->imports, name);
    return imported ? imported->document : NULL;
}

const FortranDocumentImport *fortran_lsp_import_at(const FortranLspDocument *doc, size_t index, StrView *name) {
    size_t position = doc->import_order[index];
    *name = strmap_key_at(&doc->imports, position);
    return strmap_value_at(&doc->imports, position);
}
