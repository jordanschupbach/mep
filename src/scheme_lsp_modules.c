// Scheme module discovery and definition cache. Each server owns its search path.
#include "scheme_lsp_internal.h"
#include "base/fs.h"
#include "base/map.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

typedef struct {
    int64_t mtime;
    Arena arena;
    ARRAY(SchemeDefDoc) defs;
} Module;
struct IndexedWorkspace {
    Arena arena;
    IndexedStrings dirs;
    StrMap files;
};
IndexedWorkspace *indexed_workspace_new(void) {
    IndexedWorkspace *ws = xcalloc(1, sizeof(*ws));
    strmap_init(&ws->files, sizeof(Module));
    return ws;
}
void indexed_workspace_free(IndexedWorkspace *ws) {
    if (!ws) return;
    for (size_t i = 0; i < strmap_len(&ws->files); i++) {
        Module *m = strmap_value_at(&ws->files, i);
        arena_free(&m->arena);
    }
    strmap_free(&ws->files);
    arena_free(&ws->arena);
    free(ws);
}
void scheme_env_dirs(Arena *a, IndexedStrings *dirs) {
#ifdef _WIN32
    const char sep = ';';
#else
    const char sep = ':';
#endif
    const char *vars[] = {"GUILE_LOAD_PATH", "MEP_GUILE_PATH"};
    for (size_t i = 0; i < 2; i++) {
        const char *value = getenv(vars[i]);
        if (!value) continue;
        StrView paths = sv_from_cstr(value), dir;
        while (sv_split_next(&paths, sep, &dir))
            if (dir.len) arena_push(a, dirs, indexed_keep(a, dir));
    }
}
void indexed_set_workspace(IndexedWorkspace *ws, const StrList *roots) {
    arena_free(&ws->arena);
    ws->dirs = (IndexedStrings){0};
    for (size_t i = 0; i < roots->len; i++)
        arena_push(&ws->arena, &ws->dirs, indexed_keep(&ws->arena, str_view(&roots->items[i])));
    scheme_env_dirs(&ws->arena, &ws->dirs);
}
StrView scheme_uri_to_path(Arena *a, StrView uri) {
    if (!sv_starts_with(uri, SV_LIT("file://"))) return indexed_keep(a, uri);
    Str out = {0};
    for (size_t i = 7; i < uri.len; i++) {
        if (uri.ptr[i] == '%' && i + 2 < uri.len && isxdigit((unsigned char)uri.ptr[i + 1]) &&
            isxdigit((unsigned char)uri.ptr[i + 2])) {
            char buf[3] = {uri.ptr[i + 1], uri.ptr[i + 2], 0};
            str_push(&out, (char)strtol(buf, NULL, 16));
            i += 2;
        } else
            str_push(&out, uri.ptr[i]);
    }
#ifdef _WIN32
    if (out.len > 2 && out.ptr[0] == '/' && out.ptr[2] == ':') str_erase(&out, 0, 1);
#endif
    return indexed_take(a, &out);
}
static StrView join(Arena *a, StrView dir, StrView rel) {
    return !dir.len || !rel.len || rel.ptr[0] == '/' ? indexed_keep(a, rel) : indexed_concat(a, dir, SV_LIT("/"), rel);
}
StrView scheme_module_file(Arena *a, StrView module, IndexedStrings dirs) {
    Str rel = {0};
    bool split = false;
    for (size_t i = 0; i < module.len; i++) {
        char c = module.ptr[i];
        if (c == '(' || c == ')') continue;
        if (c == ' ' || c == '\t') {
            split = rel.len > 0;
            continue;
        }
        if (split) {
            str_push(&rel, '/');
            split = false;
        }
        str_push(&rel, c);
    }
    if (!rel.len) return SV_LIT("");
    StrView base = indexed_take(a, &rel);
    const char *const ext[] = {".scm", ".sls", ".sld", ".ss"};
    for (size_t i = 0; i < dirs.len; i++)
        for (size_t j = 0; j < 4; j++) {
            StrView path = join(a, dirs.items[i], indexed_concat(a, base, sv_from_cstr(ext[j])));
            if (fs_is_file(path.ptr)) return path;
        }
    return SV_LIT("");
}
static void literal_forms(IndexedQuery q, StrView open, StrView own, IndexedStrings *out) {
    for (size_t k = 0; k < q.doc->lines.len; k++) {
        StrView line = q.doc->lines.items[k];
        for (size_t at = sv_find(line, open, 0); at != SV_NPOS; at = sv_find(line, open, at + 1)) {
            size_t i = at + open.len;
            while (i < line.len && line.ptr[i] == ' ')
                i++;
            if (i < line.len && line.ptr[i] == '"') {
                size_t end = sv_find_char(line, '"', i + 1);
                if (end != SV_NPOS) arena_push(q.arena, out, join(q.arena, own, sv_sub(line, i + 1, end - i - 1)));
            } else if (own.len && sv_starts_with(sv_sub(line, i, SV_NPOS), SV_LIT("(dirname (current-filename)))")))
                arena_push(q.arena, out, own);
        }
    }
}
IndexedStrings scheme_search_files(IndexedQuery q) {
    const IndexedDocument *d = q.doc;
    StrView own = {0};
    for (size_t i = d->path.len; i-- > 0;)
        if (d->path.ptr[i] == '/' || d->path.ptr[i] == '\\') {
            own = i ? sv_sub(d->path, 0, i) : SV_LIT("/");
            break;
        }
    IndexedStrings dirs = {0}, files = {0}, loaded = {0};
    literal_forms(q, SV_LIT("(add-to-load-path "), own, &dirs);
    if (own.len) arena_push(q.arena, &dirs, own);
    if (d->workspace)
        for (size_t i = 0; i < d->workspace->dirs.len; i++)
            arena_push(q.arena, &dirs, d->workspace->dirs.items[i]);
    for (size_t i = 0; i < d->other_modules.len; i++) {
        StrView path = scheme_module_file(q.arena, d->other_modules.items[i], dirs);
        if (path.len && !sv_eq(path, d->path) && !scheme_has(files, path)) arena_push(q.arena, &files, path);
    }
    literal_forms(q, SV_LIT("(load "), own, &loaded);
    literal_forms(q, SV_LIT("(include "), own, &loaded);
    literal_forms(q, SV_LIT("(primitive-load "), own, &loaded);
    for (size_t i = 0; i < loaded.len; i++)
        if (!scheme_has(files, loaded.items[i])) arena_push(q.arena, &files, loaded.items[i]);
    return files;
}
static Module *definitions(IndexedWorkspace *ws, StrView path) {
    Str file = str_from(path);
    int64_t mtime;
    if (!fs_mtime_ns(str_cstr(&file), &mtime)) {
        str_free(&file);
        return NULL;
    }
    Module *m = strmap_get(&ws->files, path);
    if (m && m->mtime == mtime) {
        str_free(&file);
        return m;
    }
    Str text = {0};
    bool ok = fs_read_file(str_cstr(&file), &text);
    str_free(&file);
    if (!ok) return NULL;
    if (!m)
        m = strmap_put(&ws->files, path, NULL);
    else
        arena_free(&m->arena);
    *m = (Module){.mtime = mtime};
    if (text.len && text.ptr[text.len - 1] == '\n') str_truncate(&text, text.len - 1);
    IndexedDocument *d = indexed_analyze(ws, str_view(&text), path);
    str_free(&text);
    SchemeIndices bindings = d->scopes.items[0].bindings;
    StrView file_name = indexed_keep(&m->arena, path);
    for (size_t i = 0; i < bindings.len; i++) {
        const Binding *b = &d->bindings.items[bindings.items[i]];
        SchemeDefDoc def = {.found = true,
                            .name = indexed_keep(&m->arena, b->name),
                            .sig = indexed_keep(&m->arena, b->sig),
                            .doc = indexed_keep(&m->arena, b->doc),
                            .kind = indexed_keep(&m->arena, scheme_binding_title(&d->arena, b)),
                            .path = file_name,
                            .line = b->range.line,
                            .exported = b->exported};
        arena_push(&m->arena, &m->defs, def);
    }
    indexed_document_free(d);
    return m;
}
void indexed_index_file(IndexedWorkspace *ws, StrView path) {
    definitions(ws, path);
}
SchemeDefDoc scheme_find_definition(Arena *a, IndexedWorkspace *ws, StrView name, IndexedStrings files) {
    SchemeDefDoc result = {0};
    bool temporary = !ws;
    if (temporary) ws = indexed_workspace_new();
    for (size_t i = 0; i < files.len && !result.found; i++) {
        Module *m = definitions(ws, files.items[i]);
        if (!m) continue;
        for (size_t j = 0; j < m->defs.len; j++) {
            SchemeDefDoc def = m->defs.items[j];
            if (!sv_eq(def.name, name)) continue;
            result = def;
            result.name = indexed_keep(a, def.name);
            result.sig = indexed_keep(a, def.sig);
            result.doc = indexed_keep(a, def.doc);
            result.kind = indexed_keep(a, def.kind);
            result.path = indexed_keep(a, def.path);
            break;
        }
    }
    if (temporary) indexed_workspace_free(ws);
    return result;
}
StrView scheme_def_markdown(Arena *a, SchemeDefDoc def) {
    Str s = str_from_cstr("```scheme\n");
    str_append(&s, def.sig.len ? def.sig : def.name);
    str_append_cstr(&s, "\n```\n\n");
    if (def.doc.len) {
        str_append(&s, def.doc);
        str_append_cstr(&s, "\n\n");
    }
    str_push(&s, '*');
    str_append(&s, def.kind);
    str_append_cstr(&s, "* — ");
    str_append(&s, def.path);
    str_appendf(&s, ":%d", def.line + 1);
    return indexed_take(a, &s);
}
