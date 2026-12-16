#include "indexed_lsp_scan.h"
#include "base/fs.h"
#include "base/map.h"
#include "base/thread.h"

Str indexed_absolute(StrView path) {
    Str base = {0};
    if (!path_is_absolute(path)) fs_cwd(&base);
    Str out = path_join(str_view(&base), path);
    str_free(&base);
    path_lexically_normal(&out);
    while (out.len > 1 && out.ptr[out.len - 1] == '/')
        str_truncate(&out, out.len - 1);
    return out;
}
Str indexed_real(const char *path) {
    Str out = {0};
    if (!fs_realpath(path, &out)) str_set(&out, sv_from_cstr(path));
    return out;
}
static bool skip_dir(StrView name) {
    static const char *const skips[] = {"build",      "target", "node_modules", "venv", "_deps", "__pycache__",
                                        "CMakeFiles", "result", "_build",       "obj",  NULL};
    static const char *const ada[] = {"dist-newstyle", "zig-out", "zig-cache", "bin", "lib", "alire", "prefix", NULL};
    static const char *const swift[] = {"dist-newstyle", "zig-out", "zig-cache", "bin",
                                        "DerivedData",   "Pods",    "Carthage",  NULL};
    static const char *const dart[] = {"Pods", NULL};
    const char *const *extra = indexed_language == INDEXED_ADA ? ada : indexed_language == INDEXED_SWIFT ? swift : dart;
    for (size_t i = 0; skips[i]; i++)
        if (sv_eq_cstr(name, skips[i])) return true;
    for (size_t i = 0; extra[i]; i++)
        if (sv_eq_cstr(name, extra[i])) return true;
    return false;
}
static bool is_source(StrView name) {
    StrView ext = path_extension(name);
    if (indexed_language == INDEXED_ADA)
        return sv_eq_ignore_ascii_case(ext, SV_LIT("ads")) || sv_eq_ignore_ascii_case(ext, SV_LIT("adb")) ||
               sv_eq_ignore_ascii_case(ext, SV_LIT("ada"));
    return sv_eq(ext, indexed_language == INDEXED_SWIFT ? SV_LIT("swift") : SV_LIT("dart"));
}
static void scan_dir(IndexedScan *scan, const char *dir, StrList *files, int depth) {
    if (depth > 14 || files->len > 6000 || !scan->remaining || time_monotonic_ns() > scan->deadline) return;
    StrView root = sv_from_cstr(dir);
    if (depth) {
        Str cache = path_join(root, SV_LIT("CMakeCache.txt"));
        bool skip = fs_exists(str_cstr(&cache));
        str_free(&cache);
        if (skip) return;
    }
    StrList entries = {0};
    fs_list_dir_limit(dir, &entries, scan->remaining);
    scan->remaining -= entries.len;
    for (size_t i = 0; i < entries.len; i++) {
        StrView name = str_view(&entries.items[i]);
        if (!name.len || name.ptr[0] == '.') continue;
        Str path = path_join(root, name);
        const char *p = str_cstr(&path);
        FsKind kind = fs_kind(p, false);
        if (kind == FS_DIR) {
            if (!skip_dir(name)) scan_dir(scan, p, files, depth + 1);
        } else if (is_source(name) && (kind == FS_FILE || (kind == FS_SYMLINK && fs_is_file(p))))
            strlist_push(files, str_view(&path));
        str_free(&path);
    }
    strlist_free(&entries);
}
IndexedScan indexed_scan_start(void) {
    return (IndexedScan){200000, time_monotonic_ns() + 2000000000};
}
void indexed_scan_dir(IndexedScan *scan, StrView dir, StrList *files) {
    Str root = str_from(dir);
    scan_dir(scan, str_cstr(&root), files, 0);
    str_free(&root);
}
StrList indexed_sources(const StrList *roots, const char *env) {
    StrList all = {0}, files = {0}, unique = {0};
    if (env) strlist_split(&all, sv_from_cstr(env), ':');
    for (size_t i = 0; i < roots->len; i++)
        strlist_push(&all, str_view(&roots->items[i]));
    IndexedScan scan = indexed_scan_start();
    StrMap seen;
    strmap_init(&seen, 1);
    for (size_t i = 0; i < all.len; i++) {
        StrView root = str_view(&all.items[i]);
        if (!root.len) continue;
        Str path = indexed_absolute(root), real = indexed_real(str_cstr(&path));
        bool added;
        strmap_put(&seen, str_view(&real), &added);
        if (added) {
            if (fs_is_dir(str_cstr(&path)))
                scan_dir(&scan, str_cstr(&path), &files, 0);
            else if (fs_is_file(str_cstr(&path)))
                strlist_push(&files, str_view(&path));
        }
        str_free(&path);
        str_free(&real);
    }
    strlist_free(&all);
    strmap_clear(&seen);
    for (size_t i = 0; i < files.len; i++) {
        Str real = indexed_real(str_cstr(&files.items[i]));
        bool added;
        strmap_put(&seen, str_view(&real), &added);
        if (added) strlist_push(&unique, str_view(&files.items[i]));
        str_free(&real);
    }
    strmap_free(&seen);
    strlist_free(&files);
    return unique;
}
