#include "cobol_lsp_copy.h"

#include <ctype.h>
#include <stdlib.h>

#include "base/fs.h"
#include "base/map.h"

static Str absolute_path(StrView path) {
    Str cwd = STR_INIT;
    if (path_is_absolute(path) || !fs_cwd(&cwd)) {
        str_free(&cwd);
        return str_from(path);
    }
    Str absolute = path_join(str_view(&cwd), path);
    str_free(&cwd);
    return absolute;
}

Str cobol_lsp_copy_parent(StrView path) {
    if (!path.len) return (Str){0};
    Str absolute = absolute_path(path);
    StrView view = str_view(&absolute);
    StrView parent = path_dirname(view);
#ifndef _WIN32
    // POSIX root spellings such as "//" are their own parent.
    size_t root = 0;
    while (root < view.len && view.ptr[root] == '/') root++;
#endif
    // Treat a directory's trailing separators as one empty final component.
    while (parent.len > 1 && !path_basename(parent).len) {
        const StrView shorter = path_dirname(parent);
        if (shorter.len >= parent.len) break;
        parent = shorter;
    }
#ifdef _WIN32
    if (parent.len == 2 && view.len > 2 && view.ptr[1] == ':' && path_is_absolute(view)) parent.len++;
#endif
#ifndef _WIN32
    if (root == view.len) parent = view;
#endif
    // The parent of a root path is the root itself.
    if (path_is_absolute(view) && !parent.len) parent = view;
    Str result = str_from(parent);
    str_free(&absolute);
    return result;
}

Str cobol_lsp_copy_identity(StrView path) {
    Str absolute = absolute_path(path);
    Str result = STR_INIT;
    fs_weakly_canonical(str_cstr(&absolute), &result);
    str_free(&absolute);
    return result;
}

static void add_dir(StrList *dirs, StrView dir) {
    if (!dir.len) return;
    for (size_t i = 0; i < dirs->len; i++) {
        if (sv_eq(str_view(&dirs->items[i]), dir)) return;
    }
    strlist_push(dirs, dir);
}

StrList cobol_lsp_copy_dirs(StrView path, const StrView *includes, size_t count) {
    StrList dirs = STRLIST_INIT;
    Str parent = cobol_lsp_copy_parent(path);
    const StrView own = str_view(&parent);
    add_dir(&dirs, own);
    StrView env = sv_from_cstr(getenv("COBCPY"));
    StrView part;
#ifdef _WIN32
    const char sep = ';';
#else
    const char sep = ':';
#endif
    while (sv_split_next(&env, sep, &part)) add_dir(&dirs, part);

    for (size_t i = 0; i < count; i++) {
        const StrView dir = includes[i];
        if (!dir.len) continue;
        if (path_is_absolute(dir) || !own.len) {
            add_dir(&dirs, dir);
        } else {
            Str joined = path_join(own, dir);
#ifndef _WIN32
            size_t root = 0;
            while (root < joined.len && joined.ptr[root] == '/') root++;
            path_lexically_normal(&joined);
            if (root > 1) str_insert(&joined, 0, sv_sub(own, 0, root - 1));
#else
            path_lexically_normal(&joined);
#endif
            add_dir(&dirs, str_view(&joined));
            str_free(&joined);
        }
    }
    add_dir(&dirs, sv_from_cstr(getenv("COB_COPY_DIR")));
    str_free(&parent);
    return dirs;
}

Str cobol_lsp_resolve_copy(StrView name, const StrView *dirs, size_t count) {
    if (!name.len) return (Str){0};
    if (path_is_absolute(name)) {
        Str path = str_from(name);
        if (fs_is_file(str_cstr(&path))) return path;
        str_free(&path);
        return (Str){0};
    }
    Str upper = str_from(name);
    Str lower = str_from(name);
    for (size_t i = 0; i < name.len; i++) {
        upper.ptr[i] = (char)toupper((unsigned char)name.ptr[i]);
        lower.ptr[i] = (char)tolower((unsigned char)name.ptr[i]);
    }
    const StrView names[] = {name, str_view(&upper), str_view(&lower)};
    static const char *const extensions[] = {"", ".cpy", ".CPY", ".cbl", ".CBL", ".cob", ".COB", ".cobol"};
    Str result = STR_INIT;
    for (size_t i = 0; i < count && !result.len; i++) {
        for (size_t j = 0; j < sizeof(names) / sizeof(*names) && !result.len; j++) {
            if (j && (sv_eq(name, names[j]) || (j == 2 && sv_eq(names[1], names[2])))) continue;
            Str candidate = path_join(dirs[i], names[j]);
            const size_t base = candidate.len;
            for (size_t k = 0; k < sizeof(extensions) / sizeof(*extensions); k++) {
                str_truncate(&candidate, base);
                str_append_cstr(&candidate, extensions[k]);
                if (fs_is_file(str_cstr(&candidate))) {
                    if (!fs_weakly_canonical(str_cstr(&candidate), &result)) str_set(&result, str_view(&candidate));
                    break;
                }
            }
            str_free(&candidate);
        }
    }
    str_free(&upper);
    str_free(&lower);
    return result;
}

static bool starts_with_ci(StrView name, StrView prefix) {
    if (name.len < prefix.len) return false;
    for (size_t i = 0; i < prefix.len; i++) {
        if (toupper((unsigned char)name.ptr[i]) != toupper((unsigned char)prefix.ptr[i])) return false;
    }
    return true;
}

StrList cobol_lsp_copy_names(const StrView *dirs, size_t count, StrView prefix) {
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    StrList out = STRLIST_INIT;
    for (size_t i = 0; i < count; i++) {
        Str dir = str_from(dirs[i]);
        StrList entries = STRLIST_INIT;
        fs_list_dir(str_cstr(&dir), &entries);
        str_free(&dir);
        for (size_t j = 0; j < entries.len; j++) {
            const StrView entry = str_view(&entries.items[j]);
            const StrView ext = path_extension(entry);
            if (!sv_eq_ignore_ascii_case(ext, SV_LIT("cpy"))) continue;
            const StrView stem = sv_sub(entry, 0, entry.len - ext.len - 1);
            if (!starts_with_ci(stem, prefix)) continue;
            bool added;
            strmap_put(&seen, stem, &added);
            if (added) strlist_push(&out, stem);
        }
        strlist_free(&entries);
    }
    strmap_free(&seen);
    strlist_sort(&out);
    return out;
}

bool cobol_lsp_read_copy(const char *path, StrList *out) {
    Str file = STR_INIT;
    const bool ok = fs_read_file(path, &file);
    if (ok && file.len) {
        StrView rest = str_view(&file), line;
        while (rest.len && sv_split_next(&rest, '\n', &line)) {
            if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
            strlist_push(out, line);
        }
    }
    str_free(&file);
    return ok;
}
