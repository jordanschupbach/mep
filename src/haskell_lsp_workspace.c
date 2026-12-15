#include "haskell_lsp_workspace.h"

#include <stdlib.h>

#include "base/fs.h"
#include "base/thread.h"

typedef struct IndexedFile {
    Str real;
    void *file;
    size_t declarations;
} IndexedFile;

#ifdef _WIN32
static bool is_separator(char ch) {
    return ch == '/' || ch == '\\';
}

static size_t windows_root(StrView path) {
    if (path.len >= 3 && path.ptr[1] == ':' && is_separator(path.ptr[2])) return 2;
    if (path.len < 2 || !is_separator(path.ptr[0]) || !is_separator(path.ptr[1])) return 0;
    size_t end = 2;
    while (end < path.len && !is_separator(path.ptr[end])) end++;
    while (end < path.len && is_separator(path.ptr[end])) end++;
    while (end < path.len && !is_separator(path.ptr[end])) end++;
    return end;
}
#endif

Str haskell_workspace_path(StrView path) {
    if (!path.len) return str_from(path);
    Str result = STR_INIT;
    if (path_is_absolute(path)) {
        result = str_from(path);
    } else {
        Str cwd = STR_INIT;
        if (!fs_cwd(&cwd)) return str_from(path);
        result = path_join(str_view(&cwd), path);
        str_free(&cwd);
    }
#ifdef _WIN32
    // A drive or UNC share is outside the lexical ".." walk.
    size_t root = windows_root(str_view(&result));
    if (root) {
        if (root < result.len) {
            Str tail = str_from(sv_tail(str_view(&result), root));
            path_lexically_normal(&tail);
            str_erase(&result, root, result.len - root);
            if (tail.len > 1 || root == 2) str_append(&result, str_view(&tail));
            str_free(&tail);
        }
        while (result.len > root + 1 && result.ptr[result.len - 1] == '/') str_erase(&result, result.len - 1, 1);
        return result;
    }
#endif
    path_lexically_normal(&result);
    while (result.len > 1 && result.ptr[result.len - 1] == '/') str_erase(&result, result.len - 1, 1);
    return result;
}

Str haskell_workspace_real_path(StrView path) {
    Str owned = str_from(path), real = STR_INIT;
    if (!fs_realpath(str_cstr(&owned), &real)) {
        str_free(&real);
        return owned;
    }
    str_free(&owned);
    return real;
}

typedef struct ScanBudget {
    size_t entries;
    int64_t deadline;
} ScanBudget;

static bool haskell_file(StrView name) {
    return (name.len > 3 && sv_ends_with(name, SV_LIT(".hs"))) ||
           (name.len > 8 && sv_ends_with(name, SV_LIT(".hs-boot")));
}

static bool ignored(StrView name) {
    static const char *const dirs[] = {
        "build", "target", "node_modules", "venv", "_deps", "__pycache__", "CMakeFiles",
        "result", "dist-newstyle", "dist", "_build", "bin", "obj",
    };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(*dirs); i++) if (sv_eq_cstr(name, dirs[i])) return true;
    return false;
}

static void scan_directory(StrView dir, StrList *files, int depth, ScanBudget *budget) {
    if (depth > 14 || files->len > 6000 || !budget->entries || time_monotonic_ns() > budget->deadline) return;
    if (depth) {
        Str stamp = path_join(dir, SV_LIT("CMakeCache.txt"));
        bool build = fs_exists(str_cstr(&stamp));
        str_free(&stamp);
        if (build) return;
    }
    Str directory = str_from(dir);
    StrList names = STRLIST_INIT;
    fs_list_dir_limit(str_cstr(&directory), &names, budget->entries);
    str_free(&directory);
    budget->entries -= names.len;
    for (size_t i = 0; i < names.len; i++) {
        StrView name = str_view(&names.items[i]);
        if (!name.len || name.ptr[0] == '.') continue;
        Str path = path_join(dir, name);
        FsKind kind = fs_kind(str_cstr(&path), false);
        if (kind == FS_DIR) {
            if (!ignored(name)) scan_directory(str_view(&path), files, depth + 1, budget);
        } else if (haskell_file(name) && (kind != FS_SYMLINK || fs_is_file(str_cstr(&path)))) {
            strlist_push(files, str_view(&path));
        }
        str_free(&path);
    }
    strlist_free(&names);
}

static void add_root(StrList *out, StrMap *seen, StrView root, ScanBudget *budget) {
    if (!root.len) return;
    Str canonical = haskell_workspace_path(root);
    Str real = haskell_workspace_real_path(str_view(&canonical));
    bool added;
    strmap_put(seen, str_view(&real), &added);
    if (added) {
        FsKind kind = fs_kind(str_cstr(&canonical), true);
        if (kind == FS_DIR) scan_directory(str_view(&canonical), out, 0, budget);
        else if (kind == FS_FILE) strlist_push(out, str_view(&canonical));
    }
    str_free(&canonical);
    str_free(&real);
}

static void release_file(HaskellWorkspace *workspace, IndexedFile *file) {
    if (file->file) workspace->release(file->file);
    workspace->declarations -= file->declarations;
    str_free(&file->real);
}

static void clear_files(HaskellWorkspace *workspace) {
    for (size_t i = 0; i < strmap_len(&workspace->files); i++) release_file(workspace, strmap_value_at(&workspace->files, i));
    strmap_clear(&workspace->files);
    free(workspace->order);
    workspace->order = NULL;
}

void haskell_workspace_init(HaskellWorkspace *workspace, HaskellWorkspaceExtract extract, HaskellWorkspaceRelease release) {
    *workspace = (HaskellWorkspace){.extract = extract, .release = release};
    strmap_init(&workspace->files, sizeof(IndexedFile));
}

void haskell_workspace_free(HaskellWorkspace *workspace) {
    clear_files(workspace);
    strmap_free(&workspace->files);
}

static bool load_file(HaskellWorkspace *workspace, StrView canonical, StrView real, const char *disk_path) {
    Str text = STR_INIT;
    void *data = NULL;
    size_t declarations = 0;
    // As before, the open operation decides whether a file can participate.
    FILE *stream = fopen(disk_path, "rb");
    if (stream) {
        char buffer[4096];
        size_t got;
        while ((got = fread(buffer, 1, sizeof(buffer), stream))) str_append_n(&text, buffer, got);
        fclose(stream);
        data = workspace->extract(canonical, real, str_view(&text), &declarations);
    }
    str_free(&text);
    if (!data) return false;

    IndexedFile *entry = strmap_put(&workspace->files, canonical, NULL);
    release_file(workspace, entry);
    *entry = (IndexedFile){str_from(real), data, declarations};
    workspace->declarations += declarations;
    return true;
}

void haskell_workspace_reset(HaskellWorkspace *workspace, StrView extra_paths, const StrView *roots, size_t count) {
    clear_files(workspace);
    StrList files = STRLIST_INIT;
    StrMap seen;
    strmap_init(&seen, 1);
    ScanBudget budget = {.entries = 200000, .deadline = time_monotonic_ns() + INT64_C(2000000000)};
    StrView root;
    while (sv_split_next(&extra_paths, ':', &root)) add_root(&files, &seen, root, &budget);
    for (size_t i = 0; i < count; i++) add_root(&files, &seen, roots[i], &budget);

    strmap_clear(&seen);
    for (size_t i = 0; i < files.len; i++) {
        Str canonical = haskell_workspace_path(str_view(&files.items[i]));
        if (!strmap_has(&workspace->files, str_view(&canonical))) {
            Str real = haskell_workspace_real_path(str_view(&canonical));
            bool added;
            strmap_put(&seen, str_view(&real), &added);
            if (added) load_file(workspace, str_view(&canonical), str_view(&real), str_cstr(&canonical));
            str_free(&real);
        }
        str_free(&canonical);
    }
    workspace->order = strmap_sorted_order(&workspace->files);
    strmap_free(&seen);
    strlist_free(&files);
}

void haskell_workspace_update(HaskellWorkspace *workspace, StrView path) {
    Str canonical = haskell_workspace_path(path);
    Str real = haskell_workspace_real_path(str_view(&canonical));
    StrView key = str_view(&canonical);
    for (size_t i = 0; i < strmap_len(&workspace->files); i++) {
        size_t slot = workspace->order[i];
        const IndexedFile *file = strmap_value_at(&workspace->files, slot);
        if (sv_eq(str_view(&file->real), str_view(&real))) key = strmap_key_at(&workspace->files, slot);
    }
    if (load_file(workspace, key, str_view(&real), str_cstr(&canonical))) {
        free(workspace->order);
        workspace->order = strmap_sorted_order(&workspace->files);
    }
    str_free(&real);
    str_free(&canonical);
}

void haskell_workspace_visit(const HaskellWorkspace *workspace, StrView exclude_real, HaskellWorkspaceVisit visit, void *context) {
    for (size_t i = 0; i < strmap_len(&workspace->files); i++) {
        const IndexedFile *file = strmap_value_at(&workspace->files, workspace->order[i]);
        if (!exclude_real.len || !sv_eq(str_view(&file->real), exclude_real)) visit(file->file, context);
    }
}
