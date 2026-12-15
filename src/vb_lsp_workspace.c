#include "vb_lsp_workspace.h"

#include "base/fs.h"
#include "base/map.h"
#include "lsp_workspace_files.h"

static bool accepts_vb(StrView basename) {
    return sv_eq_cstr(path_extension(basename), "vb");
}

static void scan_root(StrView root, StrMap *seen, StrList *files) {
    static const char *const excluded[] = {
        "bin", "obj", "build", "node_modules", "venv", "target", "_deps", "__pycache__", "CMakeFiles"
    };
    static const LspWorkspaceScanOptions options = {
        accepts_vb, excluded, sizeof(excluded) / sizeof(excluded[0]), INT64_C(2000000000)
    };
    if (!root.len) return;
    Str path = lsp_workspace_normalize_path(root);
    bool added;
    strmap_put(seen, str_view(&path), &added);
    if (added) {
        FsKind kind = fs_kind(str_cstr(&path), true);
        if (kind == FS_DIR) lsp_workspace_scan_directory(&path, files, &options, 100000, 12, 4000);
        else if (kind == FS_FILE) strlist_push(files, str_view(&path));
    }
    str_free(&path);
}

StrList vb_lsp_workspace_files(const StrView *roots, size_t count, const char *search_path) {
    StrList files = {0};
    StrMap seen;
    strmap_init(&seen, 1);
    for (size_t i = 0; i < count; i++) scan_root(roots[i], &seen, &files);
    StrList extra = lsp_workspace_split_search_path(search_path);
    for (size_t i = 0; i < extra.len; i++) scan_root(str_view(&extra.items[i]), &seen, &files);
    strlist_free(&extra);
    strmap_free(&seen);
    return files;
}
