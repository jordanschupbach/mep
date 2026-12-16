#include "dart_lsp_resolve.h"
// The live document has its own declarations and shadows its indexed copy.
#include "dart_lsp_internal.h"
#include "indexed_lsp_scan.h"
#include "base/fs.h"

const TSLanguage *tree_sitter_dart(void);
const IndexedLanguage indexed_language = INDEXED_DART;
const char indexed_name[] = "dart";

static void file_free(FileDecls *f) {
    if (!f || --f->refs) return;
    strmap_free(&f->by_name);
    strmap_free(&f->by_container);
    arena_free(&f->arena);
    free(f);
}
static void build_maps(FileDecls *f) {
    strmap_init(&f->by_name, sizeof(Indices));
    strmap_init(&f->by_container, sizeof(Indices));
    for (size_t i = 0; i < f->decls.len; i++) {
        Decl *d = &f->decls.items[i];
        Indices *names = strmap_put(&f->by_name, d->name, NULL);

        arena_push(&f->arena, names, (int)i);
        if (d->container.len) {
            Indices *containers = strmap_put(&f->by_container, d->container, NULL);
            arena_push(&f->arena, containers, (int)i);
        }
    }
}
static FileDecls *new_file(StrView path) {
    FileDecls *f = xcalloc(1, sizeof(*f));
    f->refs = 1;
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
    dart_extract(&tmp, NULL, source);
    Arena *a = &f->arena;
    f->decls.len = f->decls.cap = tmp.decls.len;
    f->decls.items = arena_calloc(a, tmp.decls.len, sizeof(Decl));
    for (size_t i = 0; i < tmp.decls.len; i++) {
        Decl d = tmp.decls.items[i];
        d.ext_on = indexed_keep(a, d.ext_on);
        d.name = indexed_keep(a, d.name);
        d.container = indexed_keep(a, d.container);
        d.signature = indexed_keep(a, d.signature);
        d.type = indexed_keep(a, d.type);
        d.doc = indexed_keep(a, d.doc);
        Params params = {0};
        for (size_t j = 0; j < d.params.len; j++) {
            Param p = d.params.items[j];
            p.name = indexed_keep(a, p.name);
            p.text = indexed_keep(a, p.text);
            p.type = indexed_keep(a, p.type);

            arena_push(a, &params, p);
        }
        d.params = params;
        IndexedStrings supers = {0};
        for (size_t j = 0; j < d.supers.len; j++)
            arena_push(a, &supers, indexed_keep(a, d.supers.items[j]));
        d.supers = supers;
        f->decls.items[i] = d;
    }
    for (size_t i = 0; i < tmp.parts.len; i++)
        arena_push(a, &f->parts, indexed_keep(a, tmp.parts.items[i]));
    for (size_t i = 0; i < tmp.imports.len; i++) {
        Import im = tmp.imports.items[i];
        im.uri = indexed_keep(a, im.uri);
        im.prefix = indexed_keep(a, im.prefix);
        arena_push(a, &f->imports, im);
    }
    arena_free(&tmp.arena);
    build_maps(f);
}
IndexedWorkspace *indexed_workspace_new(void) {
    IndexedWorkspace *w = xcalloc(1, sizeof(*w));
    strmap_init(&w->files, sizeof(FileDecls *));
    strmap_init(&w->cache, sizeof(FileDecls *));
    strmap_init(&w->packages, sizeof(StrMap));
    w->sdk = dart_sdk();
    w->parser = ts_parser_new();
    ts_parser_set_language(w->parser, tree_sitter_dart());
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
    for (size_t i = 0; i < strmap_len(&w->cache); i++)
        file_free(*(FileDecls **)strmap_value_at(&w->cache, i));
    strmap_free(&w->cache);
    dart_packages_free(w);
    str_free(&w->sdk);
    ts_parser_delete(w->parser);
    free(w);
}
static FileDecls *read_file(StrView path) {
    FileDecls *f = new_file(path);
    Str source = {0};
    if (!fs_read_file(f->path.ptr, &source)) {
        file_free(f);
        str_free(&source);
        return NULL;
    }
    extract_index(f, str_view(&source));
    str_free(&source);
    return f;
}
static void index_file(IndexedWorkspace *w, StrView path, bool replace) {
    FileDecls **cached = strmap_get(&w->cache, path);
    FileDecls *f = NULL;
    if (!replace && cached && *cached) {
        f = *cached;
        f->refs++;
    } else
        f = read_file(path);
    if (!f) return;
    if (replace) {
        for (size_t i = 0; i < strmap_len(&w->files); i++) {
            FileDecls *old = *(FileDecls **)strmap_value_at(&w->files, i);
            if (sv_eq(f->real, old->real)) {
                f->path = indexed_keep(&f->arena, old->path);
                break;
            }
        }
    }
    if (replace) {
        cached = strmap_get(&w->cache, f->path);
        if (cached) {
            file_free(*cached);
            *cached = f;
            f->refs++;
        }
    }
    FileDecls **slot = strmap_put(&w->files, f->path, NULL);
    file_free(*slot);
    *slot = f;
}
void indexed_index_file(IndexedWorkspace *w, StrView path) {
    if (path.len) index_file(w, path, true);
}
void indexed_set_workspace(IndexedWorkspace *w, const StrList *roots) {
    clear_files(w);
    StrList paths = indexed_sources(roots, getenv("MEP_DART_PATH"));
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
// Documents hold references to imported libraries across save notifications.
// Replacing a cached entry must not invalidate an already open document.
static void add_library(Doc *d, StrMap *seen, StrView uri, StrView dir, int depth) {
    if (depth > 6) return;
    IndexedWorkspace *w = d->workspace;
    Str file = dart_resolve_uri(w, uri, dir);
    if (!file.len) return;
    Str path = indexed_absolute(str_view(&file));
    str_free(&file);
    bool added;
    strmap_put(seen, str_view(&path), &added);
    if (!added) {
        str_free(&path);
        return;
    }
    FileDecls **cached = strmap_put(&w->cache, str_view(&path), &added);
    if (added) *cached = read_file(str_view(&path));
    FileDecls *f = *cached;
    str_free(&path);
    if (!f) return;
    f->refs++;
    arena_push(&d->decls->arena, &d->libs, f);
    StrView root = path_dirname(f->path);
    for (size_t i = 0; i < f->parts.len; i++)
        add_library(d, seen, f->parts.items[i], root, depth + 1);
    for (size_t i = 0; i < f->imports.len; i++) {
        Import im = f->imports.items[i];
        if (im.is_export) add_library(d, seen, im.uri, root, depth + 1);
    }
}
Doc *indexed_analyze(IndexedWorkspace *w, StrView source, StrView path) {
    FileDecls *f = new_file(path);
    Arena *a = &f->arena;
    Doc *d = arena_calloc(a, 1, sizeof(*d));
    d->workspace = w;
    d->decls = f;
    d->path = f->path;
    d->real = f->real;
    d->dir = path.len ? path_dirname(f->path) : SV_LIT("");
    d->text = indexed_keep(a, source);
    d->lines = indexed_lines(a, d->text);
    dart_extract(f, d, d->text);
    build_maps(f);
    d->tree = ts_parser_parse_string(w->parser, NULL, d->text.ptr, (uint32_t)d->text.len);
    StrMap seen;
    strmap_init(&seen, 1);
    if (d->real.len) strmap_put(&seen, d->path, NULL);
    if (w->sdk.len) add_library(d, &seen, SV_LIT("dart:core"), d->dir, 0);
    for (size_t i = 0; i < f->imports.len; i++)
        add_library(d, &seen, f->imports.items[i].uri, d->dir, 0);
    for (size_t i = 0; i < f->parts.len; i++)
        add_library(d, &seen, f->parts.items[i], d->dir, 0);
    strmap_free(&seen);
    return d;
}
void indexed_document_free(Doc *d) {
    if (!d) return;
    if (d->tree) ts_tree_delete(d->tree);
    for (size_t i = 0; i < d->libs.len; i++)
        file_free(d->libs.items[i]);
    file_free(d->decls);
}
Files prefix_files(Analyzer *x, StrView prefix) {
    Files out = {0};
    const Doc *d = x->doc;
    for (size_t i = 0; i < d->decls->imports.len; i++) {
        Import im = d->decls->imports.items[i];
        if (!sv_eq(im.prefix, prefix)) continue;
        FileDecls tmp = {0};
        Doc view = {.workspace = d->workspace, .decls = &tmp};
        StrMap seen;
        strmap_init(&seen, 1);
        add_library(&view, &seen, im.uri, d->dir, 0);
        for (size_t j = 0; j < view.libs.len; j++) {
            FileDecls *f = view.libs.items[j];
            arena_push(x->arena, &out, f);
            file_free(f); // The library cache retains its own reference.
        }
        strmap_free(&seen);
        arena_free(&tmp.arena);
    }
    return out;
}
