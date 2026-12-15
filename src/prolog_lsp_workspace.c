#include "prolog_lsp_workspace.h"

#include <stdlib.h>

#include "base/fs.h"
#include "base/map.h"

static bool prolog_file(StrView name) {
    const StrView extension = path_extension(name);
    return sv_eq_cstr(extension, "pl") || sv_eq_cstr(extension, "pro") ||
           sv_eq_cstr(extension, "prolog") || sv_eq_cstr(extension, "plt");
}

static StrList workspace_candidates(const StrView *roots, size_t count) {
    static const char *const excluded[] = {
        "build", "target", "node_modules", "venv", "_deps", "__pycache__", "CMakeFiles",
        "result", "dist", "_build", "bin", "obj",
    };
    const LspWorkspaceScanOptions options = {
        prolog_file, excluded, sizeof(excluded) / sizeof(excluded[0]), INT64_C(2000000000),
    };
    StrList all = lsp_workspace_split_search_path(getenv("MEP_PROLOG_PATH"));
    for (size_t i = 0; i < count; ++i) strlist_push(&all, roots[i]);
    ARRAY(StrView) normalized = ARRAY_INIT;
    for (size_t i = 0; i < all.len; ++i) {
        Str *root = &all.items[i];
        if (!root->len) continue;
        Str path = lsp_workspace_normalize_path(str_view(root));
        str_free(root);
        *root = path;
        array_push(&normalized, str_view(root));
    }
    StrList files = lsp_workspace_scan_files(normalized.items, normalized.len, &options);
    array_free(&normalized);
    strlist_free(&all);
    return files;
}

PrologWorkspacePaths prolog_lsp_workspace_paths(const StrView *roots, size_t count) {
    StrList files = workspace_candidates(roots, count);
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    PrologWorkspacePaths paths = ARRAY_INIT;
    for (size_t i = 0; i < files.len; ++i) {
        Str path = lsp_workspace_normalize_path(str_view(&files.items[i]));
        Str real = lsp_workspace_real_path(str_view(&path));
        bool added;
        strmap_put(&seen, str_view(&real), &added);
        if (added) {
            array_push(&paths, ((PrologWorkspacePath){path, real}));
        } else {
            str_free(&path);
            str_free(&real);
        }
    }
    strmap_free(&seen);
    strlist_free(&files);
    return paths;
}

void prolog_lsp_workspace_paths_free(PrologWorkspacePaths *paths) {
    for (size_t i = 0; i < paths->len; ++i) {
        str_free(&paths->items[i].path);
        str_free(&paths->items[i].real);
    }
    array_free(paths);
}

StrList prolog_lsp_import_candidates(StrView document_path, StrView import_path) {
    static const char *const suffixes[] = {"", ".pl", ".pro", ".prolog"};
    StrList candidates = {0};
    Str base = path_join(path_dirname(document_path), import_path);
    const size_t length = base.len;
    for (size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); ++i) {
        str_append_cstr(&base, suffixes[i]);
        Str normalized = lsp_workspace_normalize_path(str_view(&base));
        strlist_push(&candidates, str_view(&normalized));
        str_free(&normalized);
        str_truncate(&base, length);
    }
    str_free(&base);
    return candidates;
}

bool prolog_lsp_library_matches(StrView path, StrView module, StrView library) {
    StrView suffix = library;
    const size_t slash = sv_rfind_char(library, '/');
    if (slash != SV_NPOS) suffix = sv_tail(library, slash + 1);
    StrView stem = path_basename(path);
    const size_t dot = sv_rfind_char(stem, '.');
    if (dot != SV_NPOS && dot && !sv_eq_cstr(stem, "..")) {
        path.len -= stem.len - dot;
        stem.len = dot;
    }
    if (sv_eq(module, suffix) && sv_eq(stem, suffix)) return true;
    if (path.len <= library.len) return false;
    const size_t start = path.len - library.len;
    return path.ptr[start - 1] == '/' && sv_eq(sv_tail(path, start), library);
}
