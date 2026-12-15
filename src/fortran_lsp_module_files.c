#include "fortran_lsp_module_files.h"

#include "base/fs.h"

#include <ctype.h>

bool fortran_module_source_name(StrView name) {
    const size_t dot = sv_rfind_char(name, '.');
    if (dot == SV_NPOS || name.len - dot <= 1 || name.len - dot > 4) return false;
    char extension[3];
    const size_t length = name.len - dot - 1;
    for (size_t i = 0; i < length; ++i) {
        const char c = name.ptr[dot + 1 + i];
        extension[i] = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
    }
    const StrView suffix = sv_make(extension, length);
    static const char *const extensions[] = {"f90", "f95", "f03", "f08", "f18", "f", "for", "ftn", "fpp", "f77"};
    for (size_t i = 0; i < sizeof(extensions) / sizeof(extensions[0]); ++i) {
        if (sv_eq_cstr(suffix, extensions[i])) return true;
    }
    return false;
}

static Str join(StrView dir, StrView name) {
    Str path = str_from(dir);
    if (dir.len && dir.ptr[dir.len - 1] != '/') str_push(&path, '/');
    str_append(&path, name);
    return path;
}

static bool skip_dir(StrView name) {
    if (!name.len || name.ptr[0] == '.' ||
        sv_starts_with(name, SV_LIT("build")) || sv_starts_with(name, SV_LIT("cmake-build"))) return true;
    static const char *const excluded[] = {"node_modules", "CMakeFiles", "_build", "_deps",
                                          "__pycache__", "target", "bin", "obj", "venv"};
    for (size_t i = 0; i < sizeof(excluded) / sizeof(excluded[0]); ++i) {
        if (sv_eq_cstr(name, excluded[i])) return true;
    }
    return false;
}

StrList fortran_module_workspace_files(StrView root) {
    StrList files = STRLIST_INIT, stack = STRLIST_INIT;
    if (root.len) strlist_push(&stack, root);
    while (stack.len && files.len < 20000) {
        Str directory = stack.items[--stack.len];
        StrList names = STRLIST_INIT, subdirs = STRLIST_INIT;
        fs_list_dir_native_order(str_cstr(&directory), &names, SIZE_MAX);
        for (size_t i = 0; i < names.len; ++i) {
            const StrView name = str_view(&names.items[i]);
            Str path = join(str_view(&directory), name);
            if (fs_is_dir(str_cstr(&path))) {
                if (!skip_dir(name)) strlist_push(&subdirs, str_view(&path));
            } else if (files.len < 20000 && fortran_module_source_name(name)) {
                uint64_t size = 0;
                if (fs_file_size(str_cstr(&path), &size) && size <= UINT64_C(64) * 1024 * 1024) {
                    strlist_push(&files, str_view(&path));
                }
            }
            str_free(&path);
        }
        strlist_sort(&subdirs);
        for (size_t i = subdirs.len; i; --i) strlist_push(&stack, str_view(&subdirs.items[i - 1]));
        strlist_free(&subdirs);
        strlist_free(&names);
        str_free(&directory);
    }
    strlist_free(&stack);
    strlist_sort(&files);
    return files;
}

StrList fortran_module_directory_files(StrView directory) {
    StrList names = STRLIST_INIT, paths = STRLIST_INIT;
    Str dir = str_from(directory);
    fs_list_dir(str_cstr(&dir), &names);
    for (size_t i = 0; i < names.len; ++i) {
        const StrView name = str_view(&names.items[i]);
        if (!fortran_module_source_name(name)) continue;
        Str path = join(directory, name);
        strlist_push(&paths, str_view(&path));
        str_free(&path);
    }
    strlist_free(&names);
    str_free(&dir);
    return paths;
}

static void append_unique(StrList *dirs, StrView dir) {
    for (size_t i = 0; i < dirs->len; ++i) {
        if (sv_eq(str_view(&dirs->items[i]), dir)) return;
    }
    strlist_push(dirs, dir);
}

static void include_dirs(StrList *dirs, StrView root, const char *flags) {
    if (!flags) return;
    bool next = false;
    for (const char *p = flags; *p;) {
        while (*p && isspace((unsigned char)*p)) ++p;
        const char *start = p;
        while (*p && !isspace((unsigned char)*p)) ++p;
        const StrView token = sv_make(start, (size_t)(p - start));
        if (!token.len) break;
        if (!next && sv_eq(token, SV_LIT("-I"))) {
            next = true;
            continue;
        }
        if (!next && !sv_starts_with(token, SV_LIT("-I"))) continue;
        const StrView dir = next ? token : sv_sub(token, 2, token.len - 2);
        next = false;
        if (dir.len && dir.ptr[0] != '/' && root.len) {
            Str absolute = join(root, dir);
            append_unique(dirs, str_view(&absolute));
            str_free(&absolute);
        } else {
            append_unique(dirs, dir);
        }
    }
}

StrList fortran_module_search_dirs(StrView root, StrView from_path, const char *module_path,
                                  const char *fflags, const char *fcflags) {
    StrList dirs = STRLIST_INIT;
    StrView path = sv_from_cstr(module_path ? module_path : ""), dir;
    while (sv_split_next(&path, ':', &dir)) {
        if (dir.len) append_unique(&dirs, dir);
    }
    include_dirs(&dirs, root, fflags);
    include_dirs(&dirs, root, fcflags);
    if (from_path.len) {
        const size_t slash = sv_rfind_char(from_path, '/');
        const StrView parent = slash == SV_NPOS ? SV_LIT(".") : sv_sub(from_path, 0, slash ? slash : 1);
        append_unique(&dirs, parent);
    }
    return dirs;
}
