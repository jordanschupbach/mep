// The live document has its own declarations and shadows its indexed copy.
#include "swift_lsp_internal.h"
#include "indexed_lsp_scan.h"
#include "base/fs.h"

const TSLanguage *tree_sitter_swift(void);
const IndexedLanguage indexed_language = INDEXED_SWIFT;
const char indexed_name[] = "swift";

static void file_free(FileDecls *f) {
    if (!f) return;
    strmap_free(&f->by_name);
    strmap_free(&f->by_container);
    arena_free(&f->arena);
    free(f);
}
static void build_maps(FileDecls *f) {
    strmap_init(&f->by_name, sizeof(DeclIds));
    strmap_init(&f->by_container, sizeof(DeclIds));
    for (size_t i = 0; i < f->decls.len; i++) {
        Decl *d = &f->decls.items[i];
        DeclIds *names = strmap_put(&f->by_name, d->name, NULL);
        DeclIds *containers = strmap_put(&f->by_container, last_segment(d->container), NULL);
        arena_push(&f->arena, names, (int)i);
        arena_push(&f->arena, containers, (int)i);
    }
}
static FileDecls *new_file(StrView path) {
    FileDecls *f = xcalloc(1, sizeof(*f));
    if (path.len) {
        Str abs = indexed_absolute(path), real = indexed_real(str_cstr(&abs));
        f->path = indexed_take(&f->arena, &abs);
        f->real = indexed_take(&f->arena, &real);
    }
    return f;
}
// Only declarations survive a workspace scan. In particular, keep no token
// arrays or source buffers from generated bindings.
static void extract_index(FileDecls *f, StrView source) {
    FileDecls tmp = {0};
    Tokens toks = swift_lex(source);
    swift_extract(&tmp, NULL, source, toks);
    array_free(&toks);
    Arena *a = &f->arena;
    f->decls.len = f->decls.cap = tmp.decls.len;
    f->decls.items = arena_calloc(a, tmp.decls.len, sizeof(Decl));
    for (size_t i = 0; i < tmp.decls.len; i++) {
        Decl d = tmp.decls.items[i];
        d.name = indexed_keep(a, d.name);
        d.container = indexed_keep(a, d.container);
        d.signature = indexed_keep(a, d.signature);
        d.type = indexed_keep(a, d.type);
        d.doc = indexed_keep(a, d.doc);
        Params params = {0};
        for (size_t j = 0; j < d.params.len; j++) {
            Param p = d.params.items[j];
            p.name = indexed_keep(a, p.name);
            p.label = indexed_keep(a, p.label);
            p.type = indexed_keep(a, p.type);

            arena_push(a, &params, p);
        }
        d.params = params;
        IndexedStrings inherits = {0};
        for (size_t j = 0; j < d.inherits.len; j++)
            arena_push(a, &inherits, indexed_keep(a, d.inherits.items[j]));
        d.inherits = inherits;
        f->decls.items[i] = d;
    }
    arena_free(&tmp.arena);
    build_maps(f);
}
IndexedWorkspace *indexed_workspace_new(void) {
    IndexedWorkspace *w = xcalloc(1, sizeof(*w));
    strmap_init(&w->files, sizeof(FileDecls *));
    w->parser = ts_parser_new();
    ts_parser_set_language(w->parser, tree_sitter_swift());
    return w;
}
static void clear_files(IndexedWorkspace *w) {
    for (size_t i = 0; i < strmap_len(&w->files); i++)
        file_free(*(FileDecls **)strmap_value_at(&w->files, i));
    strmap_clear(&w->files);
}
void indexed_workspace_free(IndexedWorkspace *w) {
    if (!w) return;
    clear_files(w);
    strmap_free(&w->files);
    ts_parser_delete(w->parser);
    free(w);
}
static void index_file(IndexedWorkspace *w, StrView path, bool replace) {
    FileDecls *f = new_file(path);
    Str source = {0};
    if (!fs_read_file(f->path.ptr, &source)) {
        file_free(f);
        str_free(&source);
        return;
    }
    if (replace) {
        for (size_t i = 0; i < strmap_len(&w->files); i++) {
            FileDecls *old = *(FileDecls **)strmap_value_at(&w->files, i);
            if (sv_eq(f->real, old->real)) {
                f->path = indexed_keep(&f->arena, old->path);
                break;
            }
        }
    }
    extract_index(f, str_view(&source));
    str_free(&source);
    FileDecls **slot = strmap_put(&w->files, f->path, NULL);
    file_free(*slot);
    *slot = f;
}
void indexed_index_file(IndexedWorkspace *w, StrView path) {
    if (path.len) index_file(w, path, true);
}
void indexed_set_workspace(IndexedWorkspace *w, const StrList *roots) {
    clear_files(w);
    StrList paths = indexed_sources(roots, getenv("MEP_SWIFT_PATH"));
    for (size_t i = 0; i < paths.len; i++)
        index_file(w, str_view(&paths.items[i]), false);
    strlist_free(&paths);
}
size_t indexed_index_size(const IndexedWorkspace *w) {
    size_t n = 0;
    for (size_t i = 0; i < strmap_len(&w->files); i++)
        n += (*(FileDecls **)strmap_value_at(&w->files, i))->decls.len;
    return n;
}
IndexedDocument *indexed_analyze(IndexedWorkspace *w, StrView source, StrView path) {
    FileDecls *f = new_file(path);
    Arena *a = &f->arena;
    IndexedDocument *d = arena_calloc(a, 1, sizeof(*d));
    d->workspace = w;
    d->decls = f;
    d->path = f->path;
    d->real = f->real;
    d->text = indexed_keep(a, source);
    d->lines = indexed_lines(a, d->text);
    d->toks = swift_interpolations(a, d->text);
    swift_extract(f, d, d->text, d->toks);
    build_maps(f);
    size_t first = 0;
    for (size_t i = 0; i <= d->lines.len; i++) {
        while (first < d->toks.len && d->toks.items[first].line < (int)i)
            first++;
        arena_push(a, &d->line_first_tok, first);
    }
    d->tree = ts_parser_parse_string(w->parser, NULL, d->text.ptr, (uint32_t)d->text.len);
    return d;
}
void indexed_document_free(IndexedDocument *d) {
    if (!d) return;
    if (d->tree) ts_tree_delete(d->tree);
    file_free(d->decls);
}
