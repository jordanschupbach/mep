#include "pascal_lsp_workspace.h"

#include <stdlib.h>

#include "base/fs.h"
#include "base/umap.h"

static bool separator(char c) {
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

static StrView parent_path(StrView path) {
    size_t root = 0;
#ifdef _WIN32
    if (path.len >= 2 && path.ptr[1] == ':') root = 2;
    else if (path.len > 2 && separator(path.ptr[0]) && separator(path.ptr[1]) && !separator(path.ptr[2])) {
        root = 2;
        while (root < path.len && !separator(path.ptr[root])) ++root;
    }
#endif
    size_t first = root;
    while (first < path.len && separator(path.ptr[first])) ++first;
    if (first == path.len) return path;
    const size_t root_end = first > root ? root + 1 : root;
    size_t end = path.len;
    while (end > first && !separator(path.ptr[end - 1])) --end;
    while (end > root_end && separator(path.ptr[end - 1])) --end;
    return sv_sub(path, 0, end > first ? end : root_end);
}

static StrView stem_path(StrView path) {
    const StrView name = path_basename(path);
    if (sv_eq_cstr(name, ".") || sv_eq_cstr(name, "..")) return name;
    const size_t dot = sv_rfind_char(name, '.');
    return dot != SV_NPOS && dot != 0 ? sv_sub(name, 0, dot) : name;
}

static Str absolute_source(StrView path) {
    if (path_is_absolute(path)) return str_from(path);
    Str cwd = STR_INIT;
    if (!fs_cwd(&cwd)) return str_from(path);
    Str absolute = path_join(str_view(&cwd), path);
    str_free(&cwd);
    return absolute;
}

Str pascal_lsp_run_file_command(StrView path) {
    Str absolute = absolute_source(path);
    const StrView source = str_view(&absolute);
    StrList entries = lsp_workspace_split_search_path(getenv("MEP_PASCAL_PATH"));
    typedef ARRAY(StrView) SearchDirs;
    SearchDirs search = {0};
    array_reserve(&search, entries.len);
    for (size_t i = 0; i < entries.len; ++i) {
        const StrView entry = str_view(&entries.items[i]);
        array_push(&search, fs_is_dir(str_cstr(&entries.items[i])) ? entry : parent_path(entry));
    }
    const size_t key = umap_hash_bytes(source.ptr, source.len);
    Str command = pascal_lsp_run_command(source, stem_path(source), key, parent_path(source), search.items, search.len);
    array_free(&search);
    strlist_free(&entries);
    str_free(&absolute);
    return command;
}
