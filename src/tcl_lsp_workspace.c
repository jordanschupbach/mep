#include "tcl_lsp_workspace.h"
#include "tcl_lsp_walk.h"
#include "tcl_lsp_text.h"

#include "base/fs.h"
#include "base/array.h"
#include "base/map.h"

typedef struct {
    int64_t mtime;
    void *payload;
} CachedFile;

struct TclLspWorkspace {
    StrList paths;
    StrMap files;
    TclLspWorkspaceDrop drop;
};

TclLspWorkspace *tcl_lsp_workspace_new(TclLspWorkspaceDrop drop) {
    TclLspWorkspace *workspace = calloc(1, sizeof(*workspace));
    if (!workspace) abort();
    workspace->drop = drop;
    strmap_init(&workspace->files, sizeof(CachedFile));
    return workspace;
}

void tcl_lsp_workspace_free(TclLspWorkspace *workspace) {
    if (!workspace) return;
    for (size_t i = 0; i < strmap_len(&workspace->files); ++i) {
        const CachedFile *file = strmap_value_at(&workspace->files, i);
        workspace->drop(file->payload);
    }
    strmap_free(&workspace->files);
    strlist_free(&workspace->paths);
    free(workspace);
}

void tcl_lsp_workspace_set_paths(TclLspWorkspace *workspace, const StrView *paths, size_t count) {
    strlist_free(&workspace->paths);
    for (size_t i = 0; i < count; ++i) strlist_push(&workspace->paths, paths[i]);
}

static void file_lines(StrView text, StrList *lines) {
    for (size_t start = 0; start < text.len;) {
        size_t end = sv_find_char(text, '\n', start);
        if (end == SV_NPOS) end = text.len;
        size_t stop = end;
        if (stop > start && text.ptr[stop - 1] == '\r') --stop;
        strlist_push(lines, sv_sub(text, start, stop - start));
        start = end + 1;
    }
}

const void *tcl_lsp_workspace_file(TclLspWorkspace *workspace, StrView path, TclLspWorkspaceLoad load) {
    Str filename = str_from(path);
    int64_t mtime;
    if (!fs_mtime_ns(str_cstr(&filename), &mtime)) {
        str_free(&filename);
        return NULL;
    }
    const CachedFile *found = strmap_get(&workspace->files, path);
    if (found && found->mtime == mtime) {
        str_free(&filename);
        return found->payload;
    }
    Str text = STR_INIT;
    const bool ok = fs_read_file(str_cstr(&filename), &text);
    str_free(&filename);
    if (!ok) {
        str_free(&text);
        return NULL;
    }
    StrList lines = {0};
    file_lines(str_view(&text), &lines);
    str_free(&text);
    void *payload = load(path, &lines);
    strlist_free(&lines);
    if (!payload) return NULL;
    CachedFile *file = strmap_put(&workspace->files, path, NULL);
    if (file->payload) workspace->drop(file->payload);
    *file = (CachedFile){mtime, payload};
    return payload;
}

static Str native_child(StrView dir, StrView name) {
    Str path = str_from(dir);
#ifdef _WIN32
    if (dir.len && dir.ptr[dir.len - 1] != '/' && dir.ptr[dir.len - 1] != '\\') str_push(&path, '\\');
#else
    if (dir.len && dir.ptr[dir.len - 1] != '/') str_push(&path, '/');
#endif
    str_append(&path, name);
    return path;
}

static bool tcl_extension(StrView name) {
    const size_t dot = sv_rfind_char(name, '.');
    if (dot == SV_NPOS || dot == 0) return false;
    const StrView extension = sv_sub(name, dot, name.len - dot);
    return sv_eq_cstr(extension, ".tcl") || sv_eq_cstr(extension, ".tm");
}

static void list_one(StrView dir, StrList *subdirs, StrMap *seen, StrList *out) {
    Str directory = str_from(dir);
    StrList names = {0};
    fs_list_dir_native_order(str_cstr(&directory), &names, SIZE_MAX);
    str_free(&directory);
    for (size_t i = 0; i < names.len; ++i) {
        const StrView name = str_view(&names.items[i]);
        Str path = native_child(dir, name);
        if (fs_is_dir(str_cstr(&path))) {
            if (subdirs) strlist_push(subdirs, str_view(&path));
        } else if (tcl_extension(name)) {
            bool added;
            strmap_put(seen, str_view(&path), &added);
            if (added) strlist_push(out, str_view(&path));
        }
        str_free(&path);
    }
    strlist_free(&names);
}

void tcl_lsp_workspace_list(const StrView *dirs, size_t count, StrList *out) {
    StrMap seen;
    strmap_init(&seen, sizeof(char));
    for (size_t i = 0; i < count; ++i) {
        if (!dirs[i].len) continue;
        StrList subdirs = {0};
        list_one(dirs[i], &subdirs, &seen, out);
        strlist_sort(&subdirs);
        for (size_t j = 0; j < subdirs.len; ++j) list_one(str_view(&subdirs.items[j]), NULL, &seen, out);
        strlist_free(&subdirs);
        if (out->len > 2000) break;
    }
    strmap_free(&seen);
}

static StrView parent(StrView path) {
    for (size_t i = path.len; i > 0; --i)
        if (path.ptr[i - 1] == '/' || path.ptr[i - 1] == '\\')
            return sv_sub(path, 0, i == 1 ? 1 : i - 1);
    return (StrView){0};
}

static void source_join(Str *path, StrView word) {
    if (!word.len || word.ptr[0] == '/' || !path->len) {
        str_set(path, word);
    } else {
        str_push(path, '/');
        str_append(path, word);
    }
}

typedef ARRAY(StrView) PathWords;

static void path_words(StrView line, size_t start, PathWords *words) {
    size_t p = start;
    for (size_t i = start; i < line.len; ++i) {
        const char c = line.ptr[i];
        if (c != ' ' && c != '\t' && c != '[' && c != ']' && c != '"' &&
            c != '{' && c != '}' && c != ';') continue;
        if (p < i) array_push(words, sv_sub(line, p, i - p));
        p = i + 1;
        if (c == ';') return;
    }
    if (p < line.len) array_push(words, sv_sub(line, p, line.len - p));
}

static void append_literal_path(StrView line, size_t prefix, StrView own, PathWords *words, StrList *out) {
    array_clear(words);
    path_words(line, prefix, words);
    static const char *const join[] = {"file", "join", "file", "dirname", "info", "script"};
    Str path = str_from(own);
    if (words->len == 1 && words->items[0].ptr[0] != '$') {
        source_join(&path, words->items[0]);
    } else if (words->len >= sizeof(join) / sizeof(join[0])) {
        size_t i = 0;
        for (; i < sizeof(join) / sizeof(join[0]); ++i)
            if (!sv_eq_cstr(words->items[i], join[i])) break;
        if (i != sizeof(join) / sizeof(join[0])) {
            str_free(&path);
            return;
        }
        for (; i < words->len; ++i) source_join(&path, words->items[i]);
    } else {
        str_free(&path);
        return;
    }
    strlist_push(out, str_view(&path));
    str_free(&path);
}

void tcl_lsp_workspace_search(const TclLspWorkspace *workspace, StrView path, const StrView *lines,
                              size_t count, StrList *out) {
    const StrView own = parent(path);
    StrList dirs = {0}, discovered = {0};
    PathWords words = ARRAY_INIT;
    for (size_t i = 0; i < count; ++i) {
        const StrView line = lines[i];
        size_t start = 0;
        while (start < line.len && (line.ptr[start] == ' ' || line.ptr[start] == '\t')) ++start;
        const StrView rest = sv_sub(line, start, line.len - start);
        if (sv_starts_with(rest, SV_LIT("source "))) append_literal_path(rest, 7, own, &words, out);
        else if (sv_starts_with(rest, SV_LIT("lappend auto_path"))) append_literal_path(rest, 17, own, &words, &dirs);
    }
    array_free(&words);
    if (own.len) strlist_push(&dirs, own);
    for (size_t i = 0; i < workspace->paths.len; ++i) strlist_push(&dirs, str_view(&workspace->paths.items[i]));

    typedef ARRAY(StrView) DirectoryViews;
    DirectoryViews views = ARRAY_INIT;
    for (size_t i = 0; i < dirs.len; ++i) array_push(&views, str_view(&dirs.items[i]));
    tcl_lsp_workspace_list(views.items, views.len, &discovered);

    StrMap seen;
    strmap_init(&seen, sizeof(char));
    strmap_put(&seen, path, NULL);
    for (size_t i = 0; i < out->len; ++i) strmap_put(&seen, str_view(&out->items[i]), NULL);
    for (size_t i = 0; i < discovered.len; ++i) {
        const StrView file = str_view(&discovered.items[i]);
        bool added;
        strmap_put(&seen, file, &added);
        if (added) strlist_push(out, file);
    }
    strmap_free(&seen);
    array_free(&views);
    strlist_free(&discovered);
    strlist_free(&dirs);
}

typedef ARRAY(TclWorkspaceProc) WorkspaceProcs;
typedef ARRAY(TclWorkspaceClass) WorkspaceClasses;

struct TclWorkspaceDefs {
    WorkspaceProcs procs;
    WorkspaceClasses classes;
};

TclWorkspaceDefs *tcl_workspace_defs_new(void) {
    TclWorkspaceDefs *defs = calloc(1, sizeof(*defs));
    if (!defs) abort();
    return defs;
}

void tcl_workspace_defs_free(void *payload) {
    TclWorkspaceDefs *defs = payload;
    if (!defs) return;
    for (size_t i = 0; i < defs->procs.len; ++i) {
        TclWorkspaceProc *proc = &defs->procs.items[i];
        str_free(&proc->klass);
        str_free(&proc->qname);
        str_free(&proc->written);
        str_free(&proc->params_label);
        str_free(&proc->doc);
        str_free(&proc->path);
        strlist_free(&proc->params);
    }
    for (size_t i = 0; i < defs->classes.len; ++i) {
        TclWorkspaceClass *klass = &defs->classes.items[i];
        str_free(&klass->qname);
        str_free(&klass->doc);
        str_free(&klass->path);
        strlist_free(&klass->supers);
    }
    array_free(&defs->procs);
    array_free(&defs->classes);
    free(defs);
}

void tcl_workspace_add_proc(TclWorkspaceDefs *defs, bool method, StrView klass, StrView qname,
                            StrView written, StrView label, const StrList *params,
                            StrView doc, StrView path, int line) {
    if (method && !klass.len) return;
    TclWorkspaceProc proc = {
        .klass = str_from(klass), .qname = str_from(method ? klass : qname), .written = str_from(written),
        .params_label = str_from(label), .doc = str_from(doc), .path = str_from(path), .method = method, .line = line,
    };
    if (method) {
        str_push(&proc.qname, ' ');
        str_append(&proc.qname, written);
    }
    for (size_t i = 0; i < params->len; ++i) strlist_push(&proc.params, str_view(&params->items[i]));
    array_push(&defs->procs, proc);
}

void tcl_workspace_add_class(TclWorkspaceDefs *defs, StrView qname, StrView ns,
                             const StrList *supers, StrView doc, StrView path, int line) {
    TclWorkspaceClass klass = {.qname = str_from(qname), .doc = str_from(doc), .path = str_from(path), .line = line};
    Str qualified = STR_INIT;
    for (size_t i = 0; i < supers->len; ++i) {
        str_clear(&qualified);
        tcl_lsp_walk_qualify(ns, str_view(&supers->items[i]), &qualified);
        strlist_push(&klass.supers, str_view(&qualified));
    }
    str_free(&qualified);
    array_push(&defs->classes, klass);
}

static bool matches(StrView candidate, StrView name, bool tail) {
    return tail ? tcl_lsp_ends_with_tail(candidate, name) : sv_eq(candidate, name);
}

static const TclWorkspaceProc *find_proc(TclLspWorkspace *workspace, TclLspWorkspaceLoad load,
                                         const StrView *files, size_t count, StrView name, bool tail) {
    for (size_t i = 0; i < count; ++i) {
        const TclWorkspaceDefs *defs = tcl_lsp_workspace_file(workspace, files[i], load);
        if (!defs) continue;
        for (size_t j = 0; j < defs->procs.len; ++j) {
            const TclWorkspaceProc *p = &defs->procs.items[j];
            if (!p->method && matches(str_view(&p->qname), name, tail)) return p;
        }
    }
    return NULL;
}

const TclWorkspaceProc *tcl_workspace_find_proc(TclLspWorkspace *workspace, TclLspWorkspaceLoad load,
                                                const StrView *files, size_t count, StrView name, StrView ns) {
    if (!name.len) return NULL;
    StrList names = {0};
    tcl_lsp_name_candidates(name, ns, false, &names);
    const TclWorkspaceProc *found = NULL;
    for (size_t i = 0; i < names.len && !found; ++i)
        found = find_proc(workspace, load, files, count, str_view(&names.items[i]), false);
    strlist_free(&names);
    return found ? found : find_proc(workspace, load, files, count, name, true);
}

static const TclWorkspaceClass *find_class(TclLspWorkspace *workspace, TclLspWorkspaceLoad load,
                                           const StrView *files, size_t count, StrView name, bool tail) {
    for (size_t i = 0; i < count; ++i) {
        const TclWorkspaceDefs *defs = tcl_lsp_workspace_file(workspace, files[i], load);
        if (!defs) continue;
        for (size_t j = 0; j < defs->classes.len; ++j) {
            const TclWorkspaceClass *c = &defs->classes.items[j];
            if (matches(str_view(&c->qname), name, tail)) return c;
        }
    }
    return NULL;
}

const TclWorkspaceClass *tcl_workspace_find_class(TclLspWorkspace *workspace, TclLspWorkspaceLoad load,
                                                  const StrView *files, size_t count, StrView name, StrView ns) {
    if (!name.len) return NULL;
    StrList names = {0};
    tcl_lsp_name_candidates(name, ns, false, &names);
    const TclWorkspaceClass *found = NULL;
    for (size_t i = 0; i < names.len && !found; ++i)
        found = find_class(workspace, load, files, count, str_view(&names.items[i]), false);
    strlist_free(&names);
    return found ? found : find_class(workspace, load, files, count, name, true);
}

static const TclWorkspaceProc *find_method(TclLspWorkspace *workspace, TclLspWorkspaceLoad load,
                                           const StrView *files, size_t count, StrView klass, StrView method,
                                           StrMap *seen) {
    bool added;
    strmap_put(seen, klass, &added);
    if (!added) return NULL;
    for (size_t i = 0; i < count; ++i) {
        const TclWorkspaceDefs *defs = tcl_lsp_workspace_file(workspace, files[i], load);
        if (!defs) continue;
        for (size_t j = 0; j < defs->procs.len; ++j) {
            const TclWorkspaceProc *p = &defs->procs.items[j];
            if (p->method && sv_eq(str_view(&p->klass), klass) && sv_eq(str_view(&p->written), method))
                return p;
        }
    }
    StrList supers = {0};
    for (size_t i = 0; i < count; ++i) {
        const TclWorkspaceDefs *defs = tcl_lsp_workspace_file(workspace, files[i], load);
        if (!defs) continue;
        for (size_t j = 0; j < defs->classes.len; ++j) {
            const TclWorkspaceClass *c = &defs->classes.items[j];
            if (!sv_eq(str_view(&c->qname), klass)) continue;
            for (size_t k = 0; k < c->supers.len; ++k)
                strlist_push(&supers, str_view(&c->supers.items[k]));
        }
    }
    const TclWorkspaceProc *found = NULL;
    for (size_t i = 0; i < supers.len && !found; ++i)
        found = find_method(workspace, load, files, count, str_view(&supers.items[i]), method, seen);
    strlist_free(&supers);
    return found;
}

const TclWorkspaceProc *tcl_workspace_find_method(TclLspWorkspace *workspace, TclLspWorkspaceLoad load,
                                                  const StrView *files, size_t count, StrView klass,
                                                  StrView method, StrView ns) {
    if (!method.len) return NULL;
    const TclWorkspaceClass *c = tcl_workspace_find_class(workspace, load, files, count, klass, ns);
    if (!c) return NULL;
    Str qname = str_from(str_view(&c->qname));
    StrMap seen;
    strmap_init(&seen, sizeof(char));
    const TclWorkspaceProc *found = find_method(workspace, load, files, count, str_view(&qname), method, &seen);
    if (!found && (sv_eq_cstr(method, "new") || sv_eq_cstr(method, "create"))) {
        strmap_clear(&seen);
        found = find_method(workspace, load, files, count, str_view(&qname), SV_LIT("constructor"), &seen);
    }
    strmap_free(&seen);
    str_free(&qname);
    return found;
}

void tcl_workspace_find_methods(TclLspWorkspace *workspace, TclLspWorkspaceLoad load,
                                const StrView *files, size_t count, StrView method, TclWorkspaceMethods *out) {
    StrMap seen, visited_files;
    strmap_init(&seen, sizeof(char));
    strmap_init(&visited_files, sizeof(char));
    for (size_t i = 0; i < count; ++i) {
        bool new_file;
        strmap_put(&visited_files, files[i], &new_file);
        if (!new_file) continue;
        const TclWorkspaceDefs *defs = tcl_lsp_workspace_file(workspace, files[i], load);
        if (!defs) continue;
        for (size_t j = 0; j < defs->procs.len; ++j) {
            const TclWorkspaceProc *p = &defs->procs.items[j];
            if (!p->method || !sv_eq(str_view(&p->written), method)) continue;
            bool added;
            strmap_put(&seen, str_view(&p->qname), &added);
            if (added) array_push(out, p);
        }
    }
    strmap_free(&visited_files);
    strmap_free(&seen);
}

void tcl_workspace_class_methods(TclLspWorkspace *workspace, TclLspWorkspaceLoad load,
                                 const StrView *files, size_t count, StrView klass, StrList *out) {
    StrMap seen;
    strmap_init(&seen, sizeof(char));
    for (size_t i = 0; i < count; ++i) {
        const TclWorkspaceDefs *defs = tcl_lsp_workspace_file(workspace, files[i], load);
        if (!defs) continue;
        for (size_t j = 0; j < defs->procs.len; ++j) {
            const TclWorkspaceProc *p = &defs->procs.items[j];
            if (!p->method || !sv_eq(str_view(&p->klass), klass)) continue;
            bool added;
            const StrView method = str_view(&p->written);
            strmap_put(&seen, method, &added);
            if (added) strlist_push(out, method);
        }
    }
    strmap_free(&seen);
}
