#include "ocaml_lsp_loadpath.h"

#include <ctype.h>
#include <stdlib.h>
#include <sys/stat.h>

#include "base/fs.h"
#include "base/map.h"
#include "platform_compat.h"

static Str workspace_root;
static StrMap indexes;
static bool stdlib_known, findlib_known;
static Str stdlib_dir;
static StrList findlib_path;

void ocaml_loadpath_set_workspace(StrView root) {
    str_set(&workspace_root, root);
}

void ocaml_loadpath_reset(void) {
    for (size_t i = 0; i < strmap_len(&indexes); ++i) {
        StrMap *by_base = strmap_value_at(&indexes, i);
        for (size_t j = 0; j < strmap_len(by_base); ++j) strlist_free(strmap_value_at(by_base, j));
        strmap_free(by_base);
    }
    strmap_free(&indexes);
    str_free(&stdlib_dir);
    strlist_free(&findlib_path);
    stdlib_known = findlib_known = false;
}

static StrList env_paths(const char *variable) {
    StrView rest = sv_from_cstr(getenv(variable));
#ifdef _WIN32
    const char separator = ';';
#else
    const char separator = ':';
#endif
    StrList paths = STRLIST_INIT;
    StrView field;
    while (sv_split_next(&rest, separator, &field))
        if (field.len) strlist_push(&paths, field);
    return paths;
}

static bool on_path(const char *executable) {
    StrList dirs = env_paths("PATH");
    bool found = false;
    for (size_t i = 0; i < dirs.len && !found; ++i) {
        Str path = path_join(str_view(&dirs.items[i]), sv_from_cstr(executable));
        found = fs_is_file(str_cstr(&path));
        str_free(&path);
    }
    strlist_free(&dirs);
    return found;
}

static StrList run_lines(const char *command) {
    StrList out = STRLIST_INIT;
    Str cmd = str_from_cstr(command);
#ifdef _WIN32
    str_append_cstr(&cmd, " 2>NUL");
#else
    str_append_cstr(&cmd, " 2>/dev/null");
#endif
    FILE *file = popen(str_cstr(&cmd), "r");
    str_free(&cmd);
    if (!file) return out;
    Str text = STR_INIT;
    char buffer[512];
    size_t got;
    while ((got = fread(buffer, 1, sizeof buffer, file)) != 0) str_append_n(&text, buffer, got);
    pclose(file);
    StrView rest = str_view(&text), line;
    while (sv_split_next(&rest, '\n', &line)) {
        while (line.len && (line.ptr[line.len - 1] == '\r' || line.ptr[line.len - 1] == ' ')) --line.len;
        if (line.len) strlist_push(&out, line);
    }
    str_free(&text);
    return out;
}

Str ocaml_loadpath_stdlib(void) {
    // Overrides are read each time, even after a cached toolchain discovery.
    const char *override = getenv("MEP_OCAML_STDLIB");
    if (override) return fs_is_dir(override) ? str_from_cstr(override) : (Str){0};
    const char *ocamllib = getenv("OCAMLLIB");
    if (ocamllib && fs_is_dir(ocamllib)) return str_from_cstr(ocamllib);
    if (!stdlib_known) {
        stdlib_known = true;
        StrList lines = STRLIST_INIT;
        if (on_path("ocamlfind")) lines = run_lines("ocamlfind ocamlc -where");
        if (!lines.len && on_path("ocamlc")) {
            strlist_free(&lines);
            lines = run_lines("ocamlc -where");
        }
        if (lines.len && fs_is_dir(str_cstr(&lines.items[0]))) str_set(&stdlib_dir, str_view(&lines.items[0]));
        strlist_free(&lines);
    }
    return str_from(str_view(&stdlib_dir));
}

static bool separator(char c) {
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

StrView ocaml_loadpath_parent(StrView path) {
    size_t end = path.len;
    while (end && !separator(path.ptr[end - 1])) --end;
    while (end > 1 && separator(path.ptr[end - 1]) && separator(path.ptr[end - 2])) --end;
    if (end > 1) {
#ifdef _WIN32
        if (end == 3 && path.ptr[1] == ':') return sv_sub(path, 0, end);
#endif
        --end;
    }
    return sv_sub(path, 0, end);
}

static Str project_root(StrView directory) {
    if (workspace_root.len) {
        Str root = STR_INIT;
        fs_weakly_canonical(str_cstr(&workspace_root), &root);
        if (!directory.len || sv_starts_with(directory, str_view(&root))) return root;
        str_free(&root);
    }
    for (int i = 0; i < 8 && directory.len; ++i) {
        Str dune = path_join(directory, SV_LIT("dune-project"));
        Str git = path_join(directory, SV_LIT(".git"));
        const bool found = fs_exists(str_cstr(&dune)) || fs_exists(str_cstr(&git));
        str_free(&git);
        str_free(&dune);
        if (found) return str_from(directory);
        const StrView parent = ocaml_loadpath_parent(directory);
        if (parent.len == directory.len) break;
        directory = parent;
    }
    return (Str){0};
}

static bool is_directory(StrView path) {
    Str input = str_from(path);
    const bool exists = input.len && fs_is_dir(str_cstr(&input));
    str_free(&input);
    return exists;
}

static void add_library(StrList *dirs, StrView path) {
    if (!path.len) return;
    Str input = str_from(path);
    Str canonical = STR_INIT;
    if (fs_is_dir(str_cstr(&input))) {
        fs_weakly_canonical(str_cstr(&input), &canonical);
        const StrView value = str_view(&canonical);
        bool seen = false;
        for (size_t i = 0; i < dirs->len && !seen; ++i) seen = sv_eq(value, str_view(&dirs->items[i]));
        if (!seen) strlist_push(dirs, value);
    }
    str_free(&canonical);
    str_free(&input);
}

static void add_library_env(StrList *dirs, const char *variable) {
    StrList paths = env_paths(variable);
    for (size_t i = 0; i < paths.len; ++i) add_library(dirs, str_view(&paths.items[i]));
    strlist_free(&paths);
}

static void add_library_subdir(StrList *dirs, StrView directory, StrView subdir) {
    Str path = path_join(directory, subdir);
    add_library(dirs, str_view(&path));
    str_free(&path);
}

StrList ocaml_loadpath_libraries(const OcamlSearchEnv *env) {
    StrList dirs = STRLIST_INIT;
    for (size_t i = 0; i < env->include_count; ++i) add_library(&dirs, env->includes[i]);
    add_library_env(&dirs, "MEP_OCAML_PATH");
    Str root = project_root(env->dir);
    if (root.len) add_library_subdir(&dirs, str_view(&root), SV_LIT("_opam/lib"));
    str_free(&root);
    StrView directory = env->dir;
    for (int i = 0; i < 8 && directory.len; ++i) {
        add_library_subdir(&dirs, directory, SV_LIT("_opam/lib"));
        const StrView parent = ocaml_loadpath_parent(directory);
        if (parent.len == directory.len) break;
        directory = parent;
    }
    const StrView prefix = sv_from_cstr(getenv("OPAM_SWITCH_PREFIX"));
    if (prefix.len) add_library_subdir(&dirs, prefix, SV_LIT("lib"));
    add_library_env(&dirs, "OCAMLPATH");
    if (!getenv("MEP_OCAML_NO_FINDLIB")) {
        if (!findlib_known) {
            findlib_known = true;
            if (on_path("ocamlfind")) findlib_path = run_lines("ocamlfind printconf path");
        }
        for (size_t i = 0; i < findlib_path.len; ++i) add_library(&dirs, str_view(&findlib_path.items[i]));
    }
    return dirs;
}

static bool build_directory(StrView name) {
    return name.ptr[0] == '.' || sv_eq_cstr(name, "_build") || sv_eq_cstr(name, "_opam") ||
           sv_eq_cstr(name, "_esy") || sv_eq_cstr(name, "node_modules");
}

static Str lower_initial(StrView name) {
    Str result = str_from(name);
    if (result.len) result.ptr[0] = (char)tolower((unsigned char)result.ptr[0]);
    return result;
}

static void scan_directory(StrMap *by_base, StrView dir, int depth, bool skip_build, size_t *budget) {
    if (!*budget) return;
    StrList names = STRLIST_INIT;
    Str directory = str_from(dir);
    fs_list_dir_limit(str_cstr(&directory), &names, *budget);
    str_free(&directory);
    *budget -= names.len;
    StrList subdirs = STRLIST_INIT;
    for (size_t i = 0; i < names.len; ++i) {
        const StrView name = str_view(&names.items[i]);
        Str path = path_join(dir, name);
        if (fs_is_dir(str_cstr(&path))) {
            if (depth > 0 && !(skip_build && build_directory(name))) strlist_push(&subdirs, str_view(&path));
        } else {
            const StrView ext = path_extension(name);
            if (sv_eq_cstr(ext, "ml") || sv_eq_cstr(ext, "mli")) {
                Str base = lower_initial(sv_sub(name, 0, name.len - ext.len - 1));
                StrList *files = strmap_put(by_base, str_view(&base), NULL);
                strlist_push(files, str_view(&path));
                str_free(&base);
            }
        }
        str_free(&path);
    }
    strlist_free(&names);
    for (size_t i = 0; i < subdirs.len && *budget; ++i)
        scan_directory(by_base, str_view(&subdirs.items[i]), depth - 1, skip_build, budget);
    strlist_free(&subdirs);
}

static const StrMap *index_directory(StrView dir, int depth, bool skip_build) {
    Str key = STR_INIT;
    str_appendf(&key, "%d%c:", depth, skip_build ? 'w' : 'l');
    str_append(&key, dir);
    if (!indexes.core.value_size) strmap_init(&indexes, sizeof(StrMap));
    bool added;
    StrMap *index = strmap_put(&indexes, str_view(&key), &added);
    str_free(&key);
    if (added) {
        strmap_init(index, sizeof(StrList));
        size_t budget = 20000;
        scan_directory(index, dir, depth, skip_build, &budget);
        for (size_t i = 0; i < strmap_len(index); ++i) strlist_sort(strmap_value_at(index, i));
    }
    return index;
}

bool ocaml_loadpath_file_stamp(const char *path, OcamlFileStamp *stamp) {
    struct stat info;
    if (stat(path, &info) != 0) return false;
    *stamp = (OcamlFileStamp){(int64_t)info.st_mtime, (int64_t)info.st_size};
    return true;
}

Str ocaml_loadpath_module_name(StrView path) {
    StrView name = path_basename(path);
    const size_t dot = sv_rfind_char(name, '.');
    if (dot != SV_NPOS && dot != 0 && !sv_eq_cstr(name, "..")) name.len = dot;
    Str result = str_from(name);
    if (result.len) result.ptr[0] = (char)toupper((unsigned char)result.ptr[0]);
    return result;
}

bool ocaml_loadpath_is_interface(StrView path) {
    return sv_eq_cstr(path_extension(path), "mli");
}

static bool find_in_directory(StrView dir, int depth, bool skip_build, StrView base, StrView unmangled,
                              OcamlModuleFiles *out) {
    if (!dir.len) return false;
    const StrMap *index = index_directory(dir, depth, skip_build);
    const StrList *files = strmap_get(index, base);
    if (!files && unmangled.len) files = strmap_get(index, unmangled);
    if (!files) return false;

    // Group by first appearance, then prefer the first group with an interface.
    typedef struct FilePair { StrView mli, ml; } FilePair;
    StrMap by_directory;
    strmap_init(&by_directory, sizeof(FilePair));
    for (size_t i = 0; i < files->len; ++i) {
        const StrView file = str_view(&files->items[i]);
        FilePair *pair = strmap_put(&by_directory, ocaml_loadpath_parent(file), NULL);
        if (ocaml_loadpath_is_interface(file)) pair->mli = file;
        else pair->ml = file;
    }
    const FilePair *chosen = strmap_value_at(&by_directory, 0);
    for (size_t i = 0; i < strmap_len(&by_directory); ++i) {
        const FilePair *pair = strmap_value_at(&by_directory, i);
        if (pair->mli.len) {
            chosen = pair;
            break;
        }
    }
    str_set(&out->mli, chosen->mli);
    str_set(&out->ml, chosen->ml);
    strmap_free(&by_directory);
    return true;
}

OcamlModuleFiles ocaml_loadpath_find(StrView name, const OcamlSearchEnv *env) {
    OcamlModuleFiles out = {0};
    if (!name.len || !isupper((unsigned char)name.ptr[0])) return out;
    Str base = lower_initial(name), unmangled = STR_INIT;
    for (size_t i = name.len; i > 1; --i) {
        if (name.ptr[i - 2] == '_' && name.ptr[i - 1] == '_') {
            if (i < name.len) unmangled = lower_initial(sv_tail(name, i));
            break;
        }
    }
    const StrView full = str_view(&base), short_name = str_view(&unmangled);
    if (find_in_directory(env->dir, 0, true, full, short_name, &out)) goto done;
    for (size_t i = 0; i < env->include_count; ++i)
        if (is_directory(env->includes[i]) && find_in_directory(env->includes[i], 0, true, full, short_name, &out))
            goto done;

    Str root = project_root(env->dir);
    bool found = find_in_directory(str_view(&root), 6, true, full, short_name, &out);
    str_free(&root);
    if (found) goto done;
    Str stdlib = ocaml_loadpath_stdlib();
    found = find_in_directory(str_view(&stdlib), 0, false, full, short_name, &out);
    str_free(&stdlib);
    if (found) goto done;
    StrList libraries = ocaml_loadpath_libraries(env);
    for (size_t i = 0; i < libraries.len; ++i)
        if (find_in_directory(str_view(&libraries.items[i]), 2, false, full, short_name, &out)) break;
    strlist_free(&libraries);

done:
    str_free(&unmangled);
    str_free(&base);
    return out;
}

static void add_module_names(StrMap *names, StrView dir, int depth, bool skip_build) {
    if (!dir.len) return;
    const StrMap *index = index_directory(dir, depth, skip_build);
    for (size_t i = 0; i < strmap_len(index); ++i) {
        const StrView base = strmap_key_at(index, i);
        if (!base.len || !isalpha((unsigned char)base.ptr[0]) || sv_eq_cstr(base, "stdlib") ||
            sv_find(base, SV_LIT("__"), 0) != SV_NPOS) continue;
        Str name = str_from(base);
        name.ptr[0] = (char)toupper((unsigned char)name.ptr[0]);
        strmap_put(names, str_view(&name), NULL);
        str_free(&name);
    }
}

StrList ocaml_loadpath_modules(const OcamlSearchEnv *env) {
    StrMap names;
    strmap_init(&names, sizeof(bool));
    add_module_names(&names, env->dir, 0, true);
    for (size_t i = 0; i < env->include_count; ++i)
        if (is_directory(env->includes[i])) add_module_names(&names, env->includes[i], 0, true);
    Str root = project_root(env->dir);
    add_module_names(&names, str_view(&root), 6, true);
    str_free(&root);
    StrList libraries = ocaml_loadpath_libraries(env);
    for (size_t i = 0; i < libraries.len; ++i) add_module_names(&names, str_view(&libraries.items[i]), 2, false);
    strlist_free(&libraries);
    StrList out = STRLIST_INIT;
    for (size_t i = 0; i < strmap_len(&names); ++i) strlist_push(&out, strmap_key_at(&names, i));
    strmap_free(&names);
    strlist_sort(&out);
    return out;
}
