// Bounded filesystem discovery for Common Lisp library projects.
#include "lisp_lsp_library_scan.h"

#include <stdlib.h>

#include "base/array.h"
#include "base/fs.h"

enum { MAX_ASD_FILES = 256 };

typedef struct ScanDir {
    Str path;
    int depth;
} ScanDir;

typedef ARRAY(ScanDir) ScanDirs;

static bool skip_dir(StrView name) {
    return !name.len || name.ptr[0] == '.' || sv_starts_with(name, SV_LIT("build")) ||
           sv_starts_with(name, SV_LIT("result")) || sv_eq_cstr(name, "node_modules") ||
           sv_eq_cstr(name, "target") || sv_eq_cstr(name, "_build") || sv_eq_cstr(name, "__pycache__");
}

StrList lisp_lib_scan_asds(StrView root, int max_depth, size_t *budget, bool skip_dirs) {
    StrList result = {0};
    ScanDirs stack = {0};
    array_push(&stack, ((ScanDir){str_from(root), 0}));
    while (stack.len && result.len < MAX_ASD_FILES && *budget) {
        ScanDir folder = array_pop(&stack);
        StrList names = {0};
        StrList subdirs = {0};
        if (fs_list_dir_native_order(str_cstr(&folder.path), &names, *budget)) {
            for (size_t i = 0; i < names.len; ++i) {
                --*budget;
                StrView name = str_view(&names.items[i]);
                Str path = path_join(str_view(&folder.path), name);
                if (fs_is_dir(str_cstr(&path))) {
                    if (folder.depth < max_depth && !(skip_dirs && skip_dir(name)) &&
                        fs_kind(str_cstr(&path), false) != FS_SYMLINK) {
                        array_push(&subdirs, path);
                        continue;
                    }
                } else if (sv_eq_cstr(path_extension(name), "asd")) {
                    array_push(&result, path);
                    continue;
                }
                str_free(&path);
            }
        }
        strlist_free(&names);
        str_free(&folder.path);
        strlist_sort(&subdirs);
        while (subdirs.len) array_push(&stack, ((ScanDir){array_pop(&subdirs), folder.depth + 1}));
        strlist_free(&subdirs);
    }
    while (stack.len) str_free(&stack.items[--stack.len].path);
    array_free(&stack);
    return result;
}

StrList lisp_lib_scan_build_dirs(StrView root) {
    StrList result = {0};
    StrList names = {0};
    Str directory = str_from(root);
    if (fs_list_dir_native_order(str_cstr(&directory), &names, SIZE_MAX)) {
        for (size_t i = 0; i < names.len; ++i) {
            StrView name = str_view(&names.items[i]);
            if (!sv_starts_with(name, SV_LIT("build"))) continue;
            Str path = path_join(root, name);
            if (fs_kind(str_cstr(&path), false) == FS_DIR) array_push(&result, path);
            else str_free(&path);
        }
    }
    str_free(&directory);
    strlist_free(&names);
    return result;
}

StrList lisp_lib_env_paths(const char *var) {
    StrList result = {0};
    StrView rest = sv_from_cstr(getenv(var));
#ifdef _WIN32
    const char separator = ';';
#else
    const char separator = ':';
#endif
    StrView name;
    while (sv_split_next(&rest, separator, &name)) {
        if (!name.len) continue;
        const char *home = name.ptr[0] == '~' ? getenv("HOME") : NULL;
        if (home) {
            Str path = str_from_cstr(home);
            str_append(&path, sv_tail(name, 1));
            array_push(&result, path);
        } else {
            strlist_push(&result, name);
        }
    }
    return result;
}
