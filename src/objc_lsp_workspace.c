#include "objc_lsp_workspace.h"

#include <stdlib.h>

#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/thread.h"

#ifdef _WIN32
static bool windows_separator(char ch) {
    return ch == '/' || ch == '\\';
}

static size_t windows_root_name(StrView path) {
    if (path.len >= 2 && path.ptr[1] == ':' &&
        ((path.ptr[0] >= 'A' && path.ptr[0] <= 'Z') || (path.ptr[0] >= 'a' && path.ptr[0] <= 'z'))) return 2;
#ifndef MEP_OBJC_LIBCPP_WINDOWS_PATHS
    if (path.len >= 4 && windows_separator(path.ptr[0]) && windows_separator(path.ptr[3]) &&
        (path.len == 4 || !windows_separator(path.ptr[4])) &&
        ((windows_separator(path.ptr[1]) && (path.ptr[2] == '?' || path.ptr[2] == '.')) ||
         (path.ptr[1] == '?' && path.ptr[2] == '?'))) return 3;
#endif
    if (path.len < 3 || !windows_separator(path.ptr[0]) || !windows_separator(path.ptr[1]) ||
        windows_separator(path.ptr[2])) return 0;
    size_t i = 3;
    while (i < path.len && !windows_separator(path.ptr[i])) ++i;
    return i;
}

#ifdef MEP_OBJC_LIBCPP_WINDOWS_PATHS
// libc++ constructs absolute paths by joining with the working directory.
static void windows_path_append(Str *left, StrView right) {
    const size_t lroot = windows_root_name(str_view(left));
    const size_t rroot = windows_root_name(right);
    const bool rooted = rroot < right.len && windows_separator(right.ptr[rroot]);
    if (rroot && (rooted || rroot > 2 ||
                  !sv_eq(sv_sub(str_view(left), 0, lroot), sv_sub(right, 0, rroot)))) {
        str_set(left, right);
        return;
    }
    if (rooted) {
        str_truncate(left, lroot);
    } else if (left->len && (lroot > 2 || left->len > lroot) &&
               !windows_separator(left->ptr[left->len - 1])) {
        str_push(left, '\\');
    }
    str_append(left, sv_sub(right, rroot, right.len - rroot));
}

static Str objc_libcpp_windows_path(StrView path) {
    Str absolute = STR_INIT;
    const size_t root = windows_root_name(path);
    if (!(root > 2 || (root && path.len > root && windows_separator(path.ptr[root]))) &&
        !fs_cwd(&absolute)) {
        str_free(&absolute);
        return str_from(path);
    }
    windows_path_append(&absolute, path);

    StrList parts = STRLIST_INIT;
    StrView text = str_view(&absolute);
    size_t i = windows_root_name(text);
    if (i) strlist_push(&parts, sv_sub(text, 0, i));
    if (i < text.len && windows_separator(text.ptr[i])) {
        strlist_push(&parts, SV_LIT("\\"));
        while (i < text.len && windows_separator(text.ptr[i])) ++i;
    }
    bool trailing = false;
    while (i < text.len) {
        const size_t start = i;
        while (i < text.len && !windows_separator(text.ptr[i])) ++i;
        const StrView part = sv_sub(text, start, i - start);
        const bool separator = i < text.len;
        while (i < text.len && windows_separator(text.ptr[i])) ++i;
        const StrView previous = parts.len ? str_view(&parts.items[parts.len - 1]) : SV_LIT("");
        trailing = separator && i == text.len;
        if (sv_eq(part, SV_LIT("."))) {
            trailing = i == text.len;
        } else if (sv_eq(part, SV_LIT(".."))) {
            if (previous.len && !sv_eq(previous, SV_LIT("\\")) && !sv_eq(previous, SV_LIT(".."))) {
                str_free(&parts.items[--parts.len]);
                trailing = i == text.len;
            } else if (!sv_eq(previous, SV_LIT("\\"))) {
                strlist_push(&parts, part);
            }
        } else {
            strlist_push(&parts, part);
        }
    }
    Str out = STR_INIT;
    for (size_t j = 0; j < parts.len; ++j) windows_path_append(&out, str_view(&parts.items[j]));
    if (!parts.len) str_push(&out, '.');
    else if (trailing && !sv_eq(str_view(&parts.items[parts.len - 1]), SV_LIT(".."))) {
        windows_path_append(&out, SV_LIT(""));
    }
    for (size_t j = 0; j < out.len; ++j) if (out.ptr[j] == '/') out.ptr[j] = '\\';
    strlist_free(&parts);
    str_free(&absolute);
    return out;
}
#else
static void objc_windows_normalize(Str *path) {
    if (!path->len) return;
    const StrView text = str_view(path);
    const size_t root = windows_root_name(text);
    const bool rooted = root < text.len && windows_separator(text.ptr[root]);
    StrList parts = STRLIST_INIT;
    size_t i = root;
    while (i < text.len && windows_separator(text.ptr[i])) ++i;
    bool trailing = false;
    while (i < text.len) {
        const size_t start = i;
        while (i < text.len && !windows_separator(text.ptr[i])) ++i;
        const StrView part = sv_sub(text, start, i - start);
        const bool separator = i < text.len;
        while (i < text.len && windows_separator(text.ptr[i])) ++i;
        if (sv_eq(part, SV_LIT("."))) continue;
        if (sv_eq(part, SV_LIT(".."))) {
            if (parts.len && !sv_eq(str_view(&parts.items[parts.len - 1]), SV_LIT(".."))) {
                str_free(&parts.items[--parts.len]);
                trailing = parts.len != 0;
                continue;
            }
            if (rooted) continue;
        }
        strlist_push(&parts, part);
        trailing = separator;
    }
    str_truncate(path, root);
    for (size_t j = 0; j < root; ++j) if (path->ptr[j] == '/') path->ptr[j] = '\\';
    if (rooted) str_push(path, '\\');
    for (size_t j = 0; j < parts.len; ++j) {
        if (j) str_push(path, '\\');
        str_append(path, str_view(&parts.items[j]));
    }
    if (trailing && parts.len && !sv_eq(str_view(&parts.items[parts.len - 1]), SV_LIT(".."))) str_push(path, '\\');
    if (!path->len) str_push(path, '.');
    strlist_free(&parts);
}
#endif
#endif

Str objc_normalize_workspace_path(StrView path) {
#if defined(_WIN32) && defined(MEP_OBJC_LIBCPP_WINDOWS_PATHS)
    return objc_libcpp_windows_path(path);
#else
    // An empty path is an error for absolute() and retains its input spelling.
    if (!path.len) return (Str){0};
    Str absolute = STR_INIT;
#ifdef _WIN32
    Str input = str_from(path);
    const bool ok = fs_windows_full_path(str_cstr(&input), &absolute);
    str_free(&input);
    if (!ok) {
        str_free(&absolute);
        return str_from(path);
    }
    objc_windows_normalize(&absolute);
#else
    if (path_is_absolute(path)) {
        str_set(&absolute, path);
    } else {
        if (!fs_cwd(&absolute)) {
            str_free(&absolute);
            return str_from(path);
        }
        if (!sv_ends_with(str_view(&absolute), SV_LIT("/"))) str_push(&absolute, '/');
        str_append(&absolute, path);
    }
    path_lexically_normal(&absolute);
#endif
    return absolute;
#endif
}

StrList objc_split_path_list(const char *list) {
    StrList entries = STRLIST_INIT;
    StrView rest = sv_from_cstr(list), entry;
    while (sv_split_next(&rest, ':', &entry)) {
        if (entry.len) strlist_push(&entries, entry);
    }
    return entries;
}

static bool candidate(StrView path) {
    const StrView extension = path_extension(path);
    return sv_eq_ignore_ascii_case(extension, SV_LIT("h")) ||
           sv_eq_ignore_ascii_case(extension, SV_LIT("m")) ||
           sv_eq_ignore_ascii_case(extension, SV_LIT("mm"));
}

static bool ignored_directory(StrView name) {
    static const char *const ignored[] = {
        "build", "target", "node_modules", "venv", "_deps", "__pycache__",
        "CMakeFiles", "result", "_build", "obj", "Pods", "DerivedData",
    };
    for (size_t i = 0; i < sizeof(ignored) / sizeof(*ignored); ++i) {
        if (sv_eq_cstr(name, ignored[i])) return true;
    }
    return false;
}

typedef struct ScanBudget {
    size_t remaining;
    int64_t deadline;
} ScanBudget;

static void scan_directory(const Str *dir, StrList *out, int depth, ScanBudget *budget) {
    if (depth > 14 || out->len > 6000 || !budget->remaining || time_monotonic_ns() > budget->deadline) return;
    if (depth > 0) {
        Str cache = path_join(str_view(dir), SV_LIT("CMakeCache.txt"));
        const bool cmake = fs_exists(str_cstr(&cache));
        str_free(&cache);
        if (cmake) return;
    }
    StrList names = STRLIST_INIT;
    if (!fs_list_dir_limit(str_cstr(dir), &names, budget->remaining)) {
        strlist_free(&names);
        return;
    }
    budget->remaining -= names.len;
    for (size_t i = 0; i < names.len; ++i) {
        const StrView name = str_view(&names.items[i]);
        if (!name.len || name.ptr[0] == '.') continue;
        Str path = path_join(str_view(dir), name);
        const FsKind kind = fs_kind(str_cstr(&path), false);
        if (kind == FS_DIR) {
            if (!ignored_directory(name)) scan_directory(&path, out, depth + 1, budget);
        } else if (candidate(name) && (kind != FS_SYMLINK || fs_is_file(str_cstr(&path)))) {
            strlist_push(out, str_view(&path));
        }
        str_free(&path);
    }
    strlist_free(&names);
}

Str objc_workspace_real_path(const char *path) {
    Str real = STR_INIT;
    if (!fs_realpath(path, &real)) str_set(&real, sv_from_cstr(path));
    return real;
}

ObjcWorkspaceFiles objc_workspace_files(const char *path_list, const StrView *roots, size_t count,
                                       ObjcNormalizePath normalize) {
    StrList inputs = objc_split_path_list(path_list);
    for (size_t i = 0; i < count; ++i) {
        if (roots[i].len) strlist_push(&inputs, roots[i]);
    }

    StrMap seen_roots;
    strmap_init(&seen_roots, sizeof(bool));
    const int64_t seconds = INT64_C(1000000000);
    ScanBudget budget = {200000, time_monotonic_ns() + 2 * seconds};
    ObjcWorkspaceFiles files = ARRAY_INIT;
    for (size_t i = 0; i < inputs.len; ++i) {
        Str root = normalize(str_view(&inputs.items[i]));
        Str real = objc_workspace_real_path(str_cstr(&root));
        bool added;
        strmap_put(&seen_roots, str_view(&real), &added);
        str_free(&real);
        if (added && fs_is_dir(str_cstr(&root))) {
            StrList found = STRLIST_INIT;
            scan_directory(&root, &found, 0, &budget);
            for (size_t j = 0; j < found.len; ++j) {
                const ObjcWorkspaceFile file = {.path = found.items[j]};
                array_push(&files, file);
            }
            array_free(&found);
        } else if (added && fs_is_file(str_cstr(&root))) {
            const ObjcWorkspaceFile file = {.path = root, .explicit_file = true};
            array_push(&files, file);
            str_init(&root);
        }
        str_free(&root);
    }
    strmap_free(&seen_roots);
    strlist_free(&inputs);

    // Canonicalize and deduplicate after discovery so this work does not consume the scan budget.
    StrMap seen_files;
    strmap_init(&seen_files, sizeof(bool));
    size_t kept = 0;
    for (size_t i = 0; i < files.len; ++i) {
        ObjcWorkspaceFile file = files.items[i];
        Str path = normalize(str_view(&file.path));
        str_free(&file.path);
        file.path = path;
        file.real_path = objc_workspace_real_path(str_cstr(&path));
        bool added;
        strmap_put(&seen_files, str_view(&file.real_path), &added);
        if (added) {
            files.items[kept++] = file;
        } else {
            str_free(&file.path);
            str_free(&file.real_path);
        }
    }
    files.len = kept;
    strmap_free(&seen_files);
    return files;
}

void objc_workspace_files_free(ObjcWorkspaceFiles *files) {
    for (size_t i = 0; i < files->len; ++i) {
        str_free(&files->items[i].path);
        str_free(&files->items[i].real_path);
    }
    array_free(files);
}

StrList objc_search_dirs(const char *path_list, ObjcNormalizePath normalize) {
    StrList dirs = STRLIST_INIT;
    StrList entries = objc_split_path_list(path_list);
    for (size_t i = 0; i < entries.len; ++i) {
        const Str *entry = &entries.items[i];
        const FsKind kind = fs_kind(str_cstr(entry), true);
        if (kind != FS_DIR && kind != FS_FILE) continue;
        Str normalized = normalize(str_view(entry));
        const StrView path = str_view(&normalized);
        strlist_push(&dirs, kind == FS_DIR ? path : path_dirname(path));
        str_free(&normalized);
    }
    strlist_free(&entries);
    return dirs;
}

static Str resolve_in_directory(StrView dir, StrView name, ObjcNormalizePath normalize) {
    Str candidate_path = path_join(dir, name);
    Str found = STR_INIT;
    if (fs_is_file(str_cstr(&candidate_path))) found = normalize(str_view(&candidate_path));
    str_free(&candidate_path);
    return found;
}

Str objc_resolve_import(StrView spec, StrView importer_dir, const char *path_list,
                        ObjcNormalizePath normalize, ObjcIndexedImport indexed, void *context) {
    Str found = STR_INIT;
    if (spec.len < 3) return found;
    const StrView name = sv_sub(spec, 1, spec.len - 2);
    if (spec.ptr[0] == '<') {
        static const char *const system[] = {"Foundation/", "Cocoa/", "AppKit/", "UIKit/", "objc/", "CoreFoundation/"};
        for (size_t i = 0; i < sizeof(system) / sizeof(*system); ++i) {
            if (sv_starts_with(name, sv_from_cstr(system[i]))) return found;
        }
    }
    if (spec.ptr[0] == '"' && importer_dir.len) {
        found = resolve_in_directory(importer_dir, name, normalize);
        if (found.len) return found;
        str_free(&found);
    }
    StrList dirs = objc_search_dirs(path_list, normalize);
    for (size_t i = 0; i < dirs.len; ++i) {
        found = resolve_in_directory(str_view(&dirs.items[i]), name, normalize);
        if (found.len) break;
        str_free(&found);
    }
    strlist_free(&dirs);
    if (!found.len && indexed) {
        str_free(&found);
        found = indexed(name, context);
    }
    return found;
}

typedef struct CachedHeader {
    void *header;
    int64_t mtime;
    bool has_mtime;
} CachedHeader;

struct ObjcHeaderCache {
    StrMap entries;
    void (*destroy)(void *header);
};

ObjcHeaderCache *objc_header_cache_create(void (*destroy)(void *header)) {
    ObjcHeaderCache *cache = xmalloc(sizeof *cache);
    strmap_init(&cache->entries, sizeof(CachedHeader));
    cache->destroy = destroy;
    return cache;
}

void objc_header_cache_free(ObjcHeaderCache *cache) {
    for (size_t i = 0; i < strmap_len(&cache->entries); ++i) {
        CachedHeader *entry = strmap_value_at(&cache->entries, i);
        cache->destroy(entry->header);
    }
    strmap_free(&cache->entries);
    free(cache);
}

void objc_header_cache_remove(ObjcHeaderCache *cache, StrView path) {
    CachedHeader entry;
    if (strmap_remove(&cache->entries, path, &entry)) cache->destroy(entry.header);
}

typedef struct ImportWalk {
    ObjcHeaderCache *cache;
    StrMap seen;
    const char *path_list;
    const ObjcImportVisitor *visitor;
} ImportWalk;

static void *load_header(ImportWalk *walk, const Str *path, StrView real_path) {
    const StrView key = str_view(path);
    CachedHeader *entry = strmap_get(&walk->cache->entries, key);
    int64_t mtime = 0;
    const bool has_mtime = fs_mtime_ns(str_cstr(path), &mtime);
    if (entry && entry->has_mtime && has_mtime && entry->mtime == mtime) return entry->header;

    void *header = walk->visitor->load(key, real_path);
    if (!header) return NULL;
    bool added;
    entry = strmap_put(&walk->cache->entries, key, &added);
    if (!added) walk->cache->destroy(entry->header);
    *entry = (CachedHeader){header, mtime, has_mtime};
    return header;
}

static void visit_import_list(ImportWalk *walk, const StrList *imports, StrView directory, int depth);

static void visit_header(ImportWalk *walk, const Str *path, StrView directory, int depth) {
    Str real = objc_workspace_real_path(str_cstr(path));
    bool added;
    strmap_put(&walk->seen, str_view(&real), &added);
    void *header = added ? load_header(walk, path, str_view(&real)) : NULL;
    str_free(&real);
    if (header) {
        const StrList *imports = walk->visitor->visit(header, walk->visitor->context);
        visit_import_list(walk, imports, directory, depth);
    }
}

StrView objc_path_parent(StrView path) {
    StrView parent = path_dirname(path);
#ifdef _WIN32
    if (parent.len == 2 && parent.ptr[1] == ':') ++parent.len;
#endif
    return parent;
}

StrView objc_path_stem(StrView path) {
    StrView stem = path_basename(path);
#ifdef _WIN32
    if (stem.ptr == path.ptr && stem.len >= 2 && stem.ptr[1] == ':') stem = sv_tail(stem, 2);
#endif
    size_t dot = sv_rfind_char(stem, '.');
    if (dot != SV_NPOS && dot != 0 && !sv_eq_cstr(stem, "..")) stem.len = dot;
    return stem;
}

static void visit_import_list(ImportWalk *walk, const StrList *imports, StrView directory, int depth) {
    if (depth > 4) return;
    for (size_t i = 0; i < imports->len; ++i) {
        StrView spec = str_view(&imports->items[i]);
        if (!spec.len || spec.ptr[0] == '@') continue;
        Str path = objc_resolve_import(spec, directory, walk->path_list, objc_normalize_workspace_path,
                                       walk->visitor->indexed, walk->visitor->context);
        if (path.len) visit_header(walk, &path, objc_path_parent(str_view(&path)), depth + 1);
        str_free(&path);
    }
}

void objc_visit_imports(ObjcHeaderCache *cache, const StrList *imports, StrView directory,
                        StrView document_real_path, StrView companion, const char *path_list,
                        const ObjcImportVisitor *visitor) {
    ImportWalk walk = {.cache = cache, .path_list = path_list, .visitor = visitor};
    strmap_init(&walk.seen, sizeof(bool));
    if (document_real_path.len) strmap_put(&walk.seen, document_real_path, NULL);
    visit_import_list(&walk, imports, directory, 0);
    if (companion.len) {
        Str path = str_from(companion);
        if (fs_is_file(str_cstr(&path))) visit_header(&walk, &path, directory, 1);
        str_free(&path);
    }
    strmap_free(&walk.seen);
}

typedef struct IndexedFile {
    Str path, real_path;
    void *declarations;
    size_t count;
} IndexedFile;

struct ObjcWorkspaceIndex {
    ARRAY(IndexedFile) files;
    ObjcWorkspaceReadDecls read;
    void (*destroy)(void *declarations);
    size_t count;
};

ObjcWorkspaceIndex *objc_workspace_index_create(ObjcWorkspaceReadDecls read,
                                                 void (*destroy)(void *declarations)) {
    ObjcWorkspaceIndex *index = xcalloc(1, sizeof *index);
    index->read = read;
    index->destroy = destroy;
    return index;
}

static void free_indexed_file(ObjcWorkspaceIndex *index, IndexedFile *file) {
    index->count -= file->count;
    index->destroy(file->declarations);
    str_free(&file->path);
    str_free(&file->real_path);
}

static void clear_index(ObjcWorkspaceIndex *index) {
    for (size_t i = 0; i < index->files.len; ++i) free_indexed_file(index, &index->files.items[i]);
    array_clear(&index->files);
}

void objc_workspace_index_free(ObjcWorkspaceIndex *index) {
    clear_index(index);
    array_free(&index->files);
    free(index);
}

static int compare_indexed_files(const void *a, const void *b) {
    return sv_cmp(str_view(&((const IndexedFile *)a)->path), str_view(&((const IndexedFile *)b)->path));
}

void objc_workspace_index_reset(ObjcWorkspaceIndex *index, const char *path_list,
                                const StrView *roots, size_t count) {
    clear_index(index);
    ObjcWorkspaceFiles files = objc_workspace_files(path_list, roots, count, objc_normalize_workspace_path);
    for (size_t i = 0; i < files.len; ++i) {
        ObjcWorkspaceFile *source = &files.items[i];
        StrView path = str_view(&source->path);
        IndexedFile file = {0};
        file.declarations = index->read(path, source->explicit_file, &file.count);
        if (!file.declarations) continue;
        file.path = source->path;
        file.real_path = source->real_path;
        str_init(&source->path);
        str_init(&source->real_path);
        array_push(&index->files, file);
        index->count += file.count;
    }
    objc_workspace_files_free(&files);
    if (index->files.len > 1) qsort(index->files.items, index->files.len, sizeof *index->files.items, compare_indexed_files);
}

static size_t path_lower_bound(const ObjcWorkspaceIndex *index, StrView path) {
    size_t first = 0, last = index->files.len;
    while (first < last) {
        size_t mid = first + (last - first) / 2;
        if (sv_cmp(str_view(&index->files.items[mid].path), path) < 0) first = mid + 1;
        else last = mid;
    }
    return first;
}

void objc_workspace_index_save(ObjcWorkspaceIndex *index, ObjcHeaderCache *headers, StrView path) {
    Str source = objc_normalize_workspace_path(path);
    Str real = objc_workspace_real_path(str_cstr(&source));
    StrView key = str_view(&source);
    for (size_t i = 0; i < index->files.len; ++i) {
        const IndexedFile *file = &index->files.items[i];
        if (sv_eq(str_view(&file->real_path), str_view(&real))) key = str_view(&file->path);
    }
    size_t entry = path_lower_bound(index, key);
    bool present = entry < index->files.len && sv_eq(str_view(&index->files.items[entry].path), key);
    IndexedFile updated = {0};
    updated.declarations = index->read(str_view(&source), false, &updated.count);
    if (updated.declarations) {
        objc_header_cache_remove(headers, key);
        updated.path = str_from(key);
        updated.real_path = real;
        str_init(&real);
    }
    if (present) {
        free_indexed_file(index, &index->files.items[entry]);
        if (updated.declarations) index->files.items[entry] = updated;
        else array_remove(&index->files, entry);
    } else if (updated.declarations) {
        array_insert(&index->files, entry, updated);
    }
    if (updated.declarations) index->count += updated.count;
    str_free(&real);
    str_free(&source);
}

size_t objc_workspace_index_size(const ObjcWorkspaceIndex *index) {
    return index->count;
}

Str objc_workspace_index_find_import(const ObjcWorkspaceIndex *index, StrView name) {
    Str suffix = str_from_cstr("/");
    str_append(&suffix, name);
    Str found = STR_INIT;
    for (size_t i = 0; i < index->files.len; ++i) {
        StrView path = str_view(&index->files.items[i].path);
        if (sv_ends_with(path, str_view(&suffix))) {
            found = str_from(path);
            break;
        }
    }
    str_free(&suffix);
    return found;
}

static bool visit_unique(StrMap *seen, ObjcWorkspaceDeclView file, ObjcWorkspaceVisitDecls visit, const void *context) {
    bool added;
    strmap_put(seen, file.real_path.len ? file.real_path : file.path, &added);
    return !added || visit(file.declarations, file.path, context);
}

void objc_workspace_visit_declarations(const ObjcWorkspaceIndex *index, ObjcWorkspaceDeclView document,
                                       const ObjcWorkspaceDeclView *imports, size_t count,
                                       const void *builtin, ObjcWorkspaceVisitDecls visit, const void *context) {
    if (document.declarations && !visit(document.declarations, SV_LIT(""), context)) return;
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    if (document.real_path.len) strmap_put(&seen, document.real_path, NULL);
    bool more = true;
    for (size_t i = 0; more && i < count; ++i) {
        more = visit_unique(&seen, imports[i], visit, context);
    }
    for (size_t i = 0; more && i < index->files.len; ++i) {
        const IndexedFile *file = &index->files.items[i];
        ObjcWorkspaceDeclView view = {file->declarations, str_view(&file->path), str_view(&file->real_path)};
        more = visit_unique(&seen, view, visit, context);
    }
    strmap_free(&seen);
    if (more) visit(builtin, SV_LIT(""), context);
}
