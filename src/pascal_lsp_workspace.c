#include "pascal_lsp_workspace.h"

#include <stdlib.h>

#include "base/fs.h"

static bool pascal_file(StrView path) {
    const StrView ext = path_extension(path);
    return sv_eq_ignore_ascii_case(ext, SV_LIT("pas")) || sv_eq_ignore_ascii_case(ext, SV_LIT("pp")) ||
           sv_eq_ignore_ascii_case(ext, SV_LIT("lpr")) || sv_eq_ignore_ascii_case(ext, SV_LIT("dpr")) ||
           sv_eq_ignore_ascii_case(ext, SV_LIT("inc"));
}

static StrList pascal_workspace_files(const StrView *roots, size_t count) {
    static const char *const excluded[] = {
        "build", "target", "node_modules", "venv", "_deps", "__pycache__", "CMakeFiles", "result",
        "dist-newstyle", "_build", "zig-out", "zig-cache", "bin", "obj", "lib", "backup", "units",
    };
    const LspWorkspaceScanOptions options = {
        pascal_file, excluded, sizeof(excluded) / sizeof(excluded[0]), INT64_C(2000000000),
    };
    return lsp_workspace_scan_files(roots, count, &options);
}

static void append_shell_arg(Str *command, StrView arg) {
    str_push(command, '\'');
    for (size_t i = 0; i < arg.len; ++i) {
        if (arg.ptr[i] == '\'') str_append_cstr(command, "'\\''");
        else str_push(command, arg.ptr[i]);
    }
    str_push(command, '\'');
}

void pascal_lsp_run_append_argument(Str *command, StrView arg) {
    str_push(command, ' ');
    append_shell_arg(command, arg);
}

static void append_search_dir(Str *command, StrView path) {
    str_append_cstr(command, " -Fu");
    append_shell_arg(command, path);
    str_append_cstr(command, " -Fi");
    append_shell_arg(command, path);
}

Str pascal_lsp_run_command(StrView source, StrView stem, size_t key, StrView parent,
                           const StrView *search_dirs, size_t count) {
    const char *compiler = getenv("MEP_FPC");
    if (!compiler || !*compiler) compiler = "fpc";
    const char *cache = getenv("XDG_CACHE_HOME");
    Str directory = STR_INIT;
    if (cache && *cache) {
        str_append_cstr(&directory, cache);
    } else {
        const char *home = getenv("HOME");
        if (home && *home) {
            str_append_cstr(&directory, home);
            str_append_cstr(&directory, "/.cache");
        } else {
            str_append_cstr(&directory, "/tmp");
        }
    }
    // Programs build in distinct directories so their unit files do not collide.
    str_append_cstr(&directory, "/mep/pascal/");
    str_append(&directory, stem);
    str_appendf(&directory, "-%zu", key);
    Str executable = str_from(str_view(&directory));
    str_push(&executable, '/');
    str_append(&executable, stem);

    Str command = str_from_cstr("mkdir -p ");
    append_shell_arg(&command, str_view(&directory));
    str_append_cstr(&command, " && ");
    append_shell_arg(&command, sv_from_cstr(compiler));
    str_append_cstr(&command, " -v0ew -l- -FU");
    append_shell_arg(&command, str_view(&directory));
    str_append_cstr(&command, " -o");
    append_shell_arg(&command, str_view(&executable));
    append_search_dir(&command, parent);
    for (size_t i = 0; i < count; ++i) append_search_dir(&command, search_dirs[i]);
    str_push(&command, ' ');
    append_shell_arg(&command, source);
    str_append_cstr(&command, " && ");
    append_shell_arg(&command, str_view(&executable));
    str_free(&executable);
    str_free(&directory);
    return command;
}

void pascal_workspace_init(PascalWorkspace *workspace) {
    *workspace = (PascalWorkspace){0};
    strmap_init(&workspace->index, sizeof(PascalLspFile *));
}

static PascalLspFile **file_slot(const PascalWorkspace *workspace, size_t index) {
    return strmap_value_at(&workspace->index, index);
}

static void clear_index(PascalWorkspace *workspace) {
    for (size_t i = 0; i < strmap_len(&workspace->index); ++i) {
        pascal_lsp_file_free(*file_slot(workspace, i));
    }
    free(workspace->order);
    workspace->order = NULL;
    strmap_clear(&workspace->index);
}

void pascal_workspace_free(PascalWorkspace *workspace) {
    clear_index(workspace);
    strmap_free(&workspace->index);
}

void pascal_workspace_set_roots(PascalWorkspace *workspace, const StrView *roots, size_t count) {
    clear_index(workspace);
    StrList all_roots = lsp_workspace_split_search_path(getenv("MEP_PASCAL_PATH"));
    for (size_t i = 0; i < count; ++i) strlist_push(&all_roots, roots[i]);
    typedef ARRAY(StrView) RootViews;
    RootViews views = {0};
    for (size_t i = 0; i < all_roots.len; ++i) {
        Str *root = &all_roots.items[i];
        if (root->len) {
            Str normalized = lsp_workspace_normalize_path(str_view(root));
            str_free(root);
            *root = normalized;
        }
        array_push(&views, str_view(root));
    }
    StrList files = pascal_workspace_files(views.items, views.len);
    array_free(&views);
    strlist_free(&all_roots);
    StrMap seen;
    strmap_init(&seen, 1);
    for (size_t i = 0; i < files.len; ++i) {
        Str path = lsp_workspace_normalize_path(str_view(&files.items[i]));
        Str real = lsp_workspace_real_path(str_view(&path));
        bool added = false;
        if (!strmap_has(&workspace->index, str_view(&path))) strmap_put(&seen, str_view(&real), &added);
        if (added) {
            PascalLspFile *file = pascal_lsp_read_file(str_view(&path), str_view(&real));
            if (file) {
                PascalLspFile **slot = strmap_put(&workspace->index, str_view(&path), NULL);
                *slot = file;
            }
        }
        str_free(&path);
        str_free(&real);
    }
    strmap_free(&seen);
    strlist_free(&files);
    workspace->order = strmap_sorted_order(&workspace->index);
}

void pascal_workspace_index_file(PascalWorkspace *workspace, StrView path) {
    Str normalized = lsp_workspace_normalize_path(path);
    Str real = lsp_workspace_real_path(str_view(&normalized));
    PascalLspFile *file = pascal_lsp_read_file(str_view(&normalized), str_view(&real));
    str_free(&normalized);
    str_free(&real);
    if (!file) return;
    const size_t count = strmap_len(&workspace->index);
    for (size_t i = 0; i < count; ++i) {
        PascalLspFile *existing = *file_slot(workspace, workspace->order[i]);
        if (sv_eq(str_view(&existing->real), str_view(&file->real))) {
            str_set(&file->path, str_view(&existing->path));
        }
    }
    bool added;
    PascalLspFile **slot = strmap_put(&workspace->index, str_view(&file->path), &added);
    pascal_lsp_file_free(*slot);
    *slot = file;
    if (added) {
        free(workspace->order);
        workspace->order = strmap_sorted_order(&workspace->index);
    }
}

size_t pascal_workspace_index_size(const PascalWorkspace *workspace) {
    size_t size = 0;
    for (size_t i = 0; i < strmap_len(&workspace->index); ++i) {
        size += (*file_slot(workspace, i))->extracted.declarations.len;
    }
    return size;
}

PascalWorkspaceFiles pascal_workspace_query_files(const PascalWorkspace *workspace, const PascalLspDocument *doc) {
    PascalWorkspaceFiles out = {0};
    const size_t count = strmap_len(&workspace->index);
    array_reserve(&out, count + 2);
    if (doc) array_push(&out, &doc->file->view);
    for (size_t i = 0; i < count; ++i) {
        const PascalLspFile *file = *file_slot(workspace, workspace->order[i]);
        if (doc && doc->file->real.len && sv_eq(str_view(&doc->file->real), str_view(&file->real))) continue;
        array_push(&out, &file->view);
    }
    array_push(&out, &pascal_lsp_system_file()->view);
    return out;
}

