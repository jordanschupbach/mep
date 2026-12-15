#include "lsp_workspace_files.h"

#include "base/fs.h"
#include "base/map.h"
#include "base/thread.h"

typedef struct ScanBudget {
    size_t entries;
    int64_t deadline;
    int max_depth;
    size_t max_files;
} ScanBudget;

static bool excluded_dir(StrView name, const LspWorkspaceScanOptions *options) {
    for (size_t i = 0; i < options->excluded_count; ++i) {
        if (sv_eq_cstr(name, options->excluded[i])) return true;
    }
    return false;
}

static void scan_dir(const Str *dir, StrList *out, int depth, ScanBudget *budget,
                     const LspWorkspaceScanOptions *options) {
    if (depth > budget->max_depth || out->len > budget->max_files || !budget->entries || time_monotonic_ns() > budget->deadline) return;
    if (depth > 0) {
        Str cache = path_join(str_view(dir), SV_LIT("CMakeCache.txt"));
        const bool generated = fs_exists(str_cstr(&cache));
        str_free(&cache);
        if (generated) return;
    }
    StrList entries = {0};
    fs_list_dir_native_order(str_cstr(dir), &entries, budget->entries);
    budget->entries -= entries.len;
    strlist_sort(&entries);
    for (size_t i = 0; i < entries.len; ++i) {
        const StrView name = str_view(&entries.items[i]);
        if (!name.len || name.ptr[0] == '.') continue;
        Str path = path_join(str_view(dir), name);
        switch (fs_kind(str_cstr(&path), false)) {
        case FS_DIR:
            if (!excluded_dir(name, options)) scan_dir(&path, out, depth + 1, budget, options);
            break;
        case FS_SYMLINK:
            if (options->accept_file(name) && fs_is_file(str_cstr(&path))) strlist_push(out, str_view(&path));
            break;
        default:
            if (options->accept_file(name)) strlist_push(out, str_view(&path));
            break;
        }
        str_free(&path);
    }
    strlist_free(&entries);
}

StrList lsp_workspace_scan_files(const StrView *roots, size_t count, const LspWorkspaceScanOptions *options) {
    ScanBudget budget = {200000, time_monotonic_ns() + options->time_limit_ns, 14, 6000};
    StrMap seen;
    strmap_init(&seen, 1);
    StrList files = {0};
    for (size_t i = 0; i < count; ++i) {
        if (!roots[i].len) continue;
        Str path = str_from(roots[i]), real = STR_INIT;
        const bool resolved = fs_realpath(str_cstr(&path), &real);
        bool added;
        strmap_put(&seen, resolved ? str_view(&real) : str_view(&path), &added);
        if (added) {
            const FsKind kind = fs_kind(str_cstr(&path), true);
            if (kind == FS_DIR) scan_dir(&path, &files, 0, &budget, options);
            else if (kind == FS_FILE) strlist_push(&files, str_view(&path));
        }
        str_free(&real);
        str_free(&path);
    }
    strmap_free(&seen);
    return files;
}

void lsp_workspace_scan_directory(const Str *directory, StrList *out, const LspWorkspaceScanOptions *options,
                                  size_t max_entries, int max_depth, size_t max_files) {
    ScanBudget budget = {max_entries, time_monotonic_ns() + options->time_limit_ns, max_depth, max_files};
    scan_dir(directory, out, 0, &budget, options);
}

StrList lsp_workspace_split_search_path(const char *path) {
    StrList entries = {0};
    if (!path) return entries;
    StrView rest = sv_from_cstr(path), entry;
    while (sv_split_next(&rest, ':', &entry)) {
        if (entry.len) strlist_push(&entries, entry);
    }
    return entries;
}

Str lsp_workspace_normalize_path(StrView path) {
    if (!path.len) return str_from(path);
    Str absolute = STR_INIT;
#ifdef _WIN32
    Str input = str_from(path);
    if (!fs_windows_full_path(str_cstr(&input), &absolute)) {
        str_free(&absolute);
        return input;
    }
    str_free(&input);
#else
    if (path_is_absolute(path)) {
        str_set(&absolute, path);
    } else {
        if (!fs_cwd(&absolute)) {
            str_free(&absolute);
            return str_from(path);
        }
        if (absolute.len && absolute.ptr[absolute.len - 1] != '/') str_push(&absolute, '/');
        str_append(&absolute, path);
    }
    path_lexically_normal(&absolute);
    if (absolute.len > 1 && absolute.ptr[absolute.len - 1] == '/') {
        str_truncate(&absolute, absolute.len - 1);
    }
#endif
    return absolute;
}

Str lsp_workspace_real_path(StrView path) {
    Str input = str_from(path), real = STR_INIT;
    if (!fs_realpath(str_cstr(&input), &real)) {
        str_free(&real);
        return input;
    }
    str_free(&input);
    return real;
}

