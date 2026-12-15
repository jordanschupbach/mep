// Discovery order for Common Lisp project and registry systems.
#include "lisp_lsp_library_discover.h"

#include "base/array.h"
#include "base/fs.h"
#include "base/map.h"
#include "lisp_lsp_library_scan.h"
#include "lisp_lsp_library_cache.h"

enum { MAX_PROJECT_ASDS = 256 };

static StrView parent_dir(StrView path) {
    StrView parent, filename;
    path_split_parent(path, &parent, &filename);
    return parent;
}

static Str document_parent(StrView document) {
    if (!document.len) return (Str){0};
    Str path = {0};
    if (path_is_absolute(document)) {
        path = str_from(document);
    } else {
        Str cwd = {0};
        if (!fs_cwd(&cwd)) return path;
        path = path_join(str_view(&cwd), document);
        str_free(&cwd);
    }
    str_truncate(&path, parent_dir(str_view(&path)).len);
    return path;
}

static Str find_root(StrView directory) {
    while (directory.len) {
        Str git = path_join(directory, SV_LIT(".git"));
        bool exists = fs_exists(str_cstr(&git));
        str_free(&git);
        if (exists) return str_from(directory);
        StrView parent = parent_dir(directory);
        if (parent.len >= directory.len) break;
        directory = parent;
    }
    return (Str){0};
}

Str lisp_lib_project_root(StrView doc_path) {
    Str start = document_parent(doc_path);
    Str root = find_root(str_view(&start));
    str_free(&start);
    return root;
}

static void add_candidate(StrList *out, StrMap *seen, Str path) {
    bool added = false;
    if (out->len < MAX_PROJECT_ASDS) strmap_put(seen, str_view(&path), &added);
    if (added) array_push(out, path);
    else str_free(&path);
}

static void add_scan(StrList *out, StrMap *seen, StrList scan) {
    for (size_t i = 0; i < scan.len; ++i) add_candidate(out, seen, scan.items[i]);
    array_free(&scan);
}

StrList lisp_lib_discover_asds(StrView doc_path, LispLibCachedWalk walk, LispLibNormalizePath normalize) {
    StrList out = {0};
    StrMap seen;
    strmap_init(&seen, 1);
    StrList env = lisp_lib_env_paths("MEP_LISP_LIBRARY");
    for (size_t i = 0; i < env.len; ++i) {
        const Str *entry = &env.items[i];
        StrView path = str_view(entry);
        if (fs_is_dir(str_cstr(entry))) {
            add_scan(&out, &seen, walk(path, 6, true, 5));
        } else if (sv_eq_cstr(path_extension(path), "asd")) {
            add_candidate(&out, &seen, normalize(path));
        }
    }
    strlist_free(&env);

    if (doc_path.len) {
        Str start = document_parent(doc_path);
        Str root = find_root(str_view(&start));
        if (root.len) {
            add_scan(&out, &seen, walk(str_view(&root), 6, true, 5));
        } else {
            add_scan(&out, &seen, walk(str_view(&start), 3, true, 5));
            StrView directory = parent_dir(str_view(&start));
            for (int up = 0; directory.len && up < 8; ++up) {
                add_scan(&out, &seen, walk(directory, 0, true, 5));
                StrView parent = parent_dir(directory);
                if (parent.len >= directory.len) break;
                directory = parent;
            }
        }
        str_free(&root);
        str_free(&start);
    }
    strmap_free(&seen);
    return out;
}

static StrView stem(StrView path) {
    StrView name = path_basename(path);
    if (sv_eq_cstr(name, "..")) return name;
    size_t dot = sv_rfind_char(name, '.');
    return dot != SV_NPOS && dot != 0 ? sv_sub(name, 0, dot) : name;
}

StrList lisp_lib_discover_registry(const StrView *names, size_t count, LispLibCachedWalk walk) {
    StrList result = {0};
    if (!count) return result;
    StrMap wanted;
    strmap_init(&wanted, 1);
    for (size_t i = 0; i < count; ++i) strmap_put(&wanted, names[i], NULL);

    StrList entries = lisp_lib_env_paths("CL_SOURCE_REGISTRY");
    for (size_t i = 0; i < entries.len; ++i) {
        StrView entry = str_view(&entries.items[i]);
        if (!entry.len || entry.ptr[0] == '(') continue;
        bool recursive = entry.len > 2 && sv_ends_with(entry, SV_LIT("//"));
        while (entry.len > 1 && entry.ptr[entry.len - 1] == '/') --entry.len;
        StrList asds = {0};
        if (recursive) {
            asds = walk(entry, 5, false, 60);
        } else {
            for (size_t j = 0; j < count; ++j) {
                Str path = str_from(entry);
                str_push(&path, '/');
                str_append(&path, names[j]);
                str_append_cstr(&path, ".asd");
                array_push(&asds, path);
            }
        }
        for (size_t j = 0; j < asds.len; ++j) {
            Str *asd = &asds.items[j];
            Str name = str_from(stem(str_view(asd)));
            str_ascii_lower(&name);
            bool match = strmap_has(&wanted, str_view(&name));
            str_free(&name);
            LispLibFileStamp stamp;
            if (match && lisp_lib_file_stamp(str_cstr(asd), &stamp)) {
                array_push(&result, *asd);
                *asd = (Str){0};
            }
        }
        strlist_free(&asds);
    }
    strlist_free(&entries);
    strmap_free(&wanted);
    return result;
}

StrList lisp_lib_discover_build_asds(StrView doc_path, LispLibCachedWalk walk) {
    StrList result = {0};
    Str root = lisp_lib_project_root(doc_path);
    if (root.len) {
        StrList directories = lisp_lib_scan_build_dirs(str_view(&root));
        for (size_t i = 0; i < directories.len; ++i) {
            StrList asds = walk(str_view(&directories.items[i]), 8, true, 5);
            for (size_t j = 0; j < asds.len; ++j) array_push(&result, asds.items[j]);
            array_free(&asds);
        }
        strlist_free(&directories);
    }
    str_free(&root);
    return result;
}
