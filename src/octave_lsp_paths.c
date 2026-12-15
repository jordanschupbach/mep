#include "octave_lsp_paths.h"

#include "base/fs.h"
#include "base/map.h"
#include "octave_lsp_navigation.h"

typedef ARRAY(StrView) PathParts;
static StrList server_dirs;

void octave_lsp_set_search_path(const StrView *dirs, size_t count) {
    StrList updated = {0};
    for (size_t i = 0; i < count; ++i) strlist_push(&updated, dirs[i]);
    strlist_free(&server_dirs);
    server_dirs = updated;
}

// Both separators were accepted even on Unix by the Octave LSP.
static StrView dirname(StrView path) {
    size_t i = path.len;
    while (i && path.ptr[i - 1] != '/' && path.ptr[i - 1] != '\\') --i;
    if (!i) return SV_LIT("");
    return i == 1 ? SV_LIT("/") : sv_sub(path, 0, i - 1);
}

static void add_unique(StrList *out, StrView path) {
    if (!path.len) return;
    for (size_t i = 0; i < out->len; ++i)
        if (sv_eq(str_view(&out->items[i]), path)) return;
    strlist_push(out, path);
}

static bool is_string(const OctaveLexToken *token) {
    return token->kind == OCTAVE_TOKEN_SqString || token->kind == OCTAVE_TOKEN_DqString;
}

void octave_lsp_search_path(const OctaveTokenBuffer *tokens, StrView path, StrList *dirs) {
    const StrView own = dirname(path);
#if defined(_WIN32)
    const char separator = ';';
#else
    const char separator = ':';
#endif
    Str relative = {0};
    for (size_t i = 0; i < tokens->len; ++i) {
        const OctaveLexToken *token = &tokens->items[i];
        if (token->kind != OCTAVE_TOKEN_Name) continue;
        const StrView name = str_view(&token->text);
        if (!sv_eq_cstr(name, "addpath") && !sv_eq_cstr(name, "path")) continue;
        // addpath('dir'), addpath("dir"), or addpath dir with a literal argument.
        for (size_t j = i + 1; j < tokens->len && j - i < 12; ++j) {
            const OctaveLexToken *arg = &tokens->items[j];
            StrView text = str_view(&arg->text);
            if (arg->kind == OCTAVE_TOKEN_Newline || arg->kind == OCTAVE_TOKEN_Semi ||
                (arg->kind == OCTAVE_TOKEN_Op && sv_eq_cstr(text, ")"))) break;
            if (!is_string(arg)) continue;
            StrView dir;
            while (sv_split_next(&text, separator, &dir)) {
                if (dir.len && dir.ptr[0] != '/' && own.len) {
                    str_set(&relative, own);
                    str_push(&relative, '/');
                    str_append(&relative, dir);
                    dir = str_view(&relative);
                }
                add_unique(dirs, dir);
            }
        }
    }
    str_free(&relative);
    add_unique(dirs, own);
    for (size_t i = 0; i < server_dirs.len; ++i) add_unique(dirs, str_view(&server_dirs.items[i]));
}

void octave_lsp_imports(const OctaveTokenBuffer *tokens, StrList *imports) {
    for (size_t i = 0; i < tokens->len; ++i) {
        const OctaveLexToken *name = &tokens->items[i];
        if (name->kind != OCTAVE_TOKEN_Name || !sv_eq_cstr(str_view(&name->text), "import")) continue;
        for (size_t j = i + 1; j < tokens->len; ++j) {
            const OctaveLexToken *arg = &tokens->items[j];
            if (arg->kind == OCTAVE_TOKEN_Newline || arg->kind == OCTAVE_TOKEN_Semi) break;
            if (is_string(arg) && arg->text.len) strlist_push(imports, str_view(&arg->text));
        }
    }
}

static void package_names(const char *path, StrView prefix, int depth, StrMap *seen, StrList *names) {
    StrList entries = {0};
    fs_list_dir_native_order(path, &entries, SIZE_MAX);
    Str qualified = {0};
    for (size_t i = 0; i < entries.len; ++i) {
        const StrView filename = str_view(&entries.items[i]);
        Str child = path_join(sv_from_cstr(path), filename);
        const FsKind kind = fs_kind(str_cstr(&child), true);
        if (kind == FS_DIR) {
            if (filename.len > 1 && filename.ptr[0] == '+' && depth < 6) {
                str_set(&qualified, prefix);
                str_append(&qualified, sv_tail(filename, 1));
                str_push(&qualified, '.');
                package_names(str_cstr(&child), str_view(&qualified), depth + 1, seen, names);
            }
        } else if (prefix.len && filename.len > 2 && sv_ends_with(filename, SV_LIT(".m"))) {
            str_set(&qualified, prefix);
            str_append(&qualified, sv_sub(filename, 0, filename.len - 2));
            bool added;
            strmap_put(seen, str_view(&qualified), &added);
            if (added) strlist_push(names, str_view(&qualified));
        }
        str_free(&child);
    }
    str_free(&qualified);
    strlist_free(&entries);
}

void octave_lsp_package_names(const StrView *dirs, size_t count, StrList *names) {
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    for (size_t i = 0; i < count; ++i) {
        if (!dirs[i].len) continue;
        Str path = {0};
        str_set(&path, dirs[i]);
        if (fs_is_dir(str_cstr(&path))) package_names(str_cstr(&path), SV_LIT(""), 0, &seen, names);
        str_free(&path);
    }
    strmap_free(&seen);
    strlist_sort(names);
}

bool octave_lsp_package_directory(StrView name, const StrView *dirs, size_t count, Str *path) {
    Str suffix = {0};
    StrView component;
    while (sv_split_next(&name, '.', &component)) {
        str_append(&suffix, SV_LIT("/+"));
        str_append(&suffix, component);
    }
    bool found = false;
    for (size_t i = 0; i < count; ++i) {
        str_set(path, dirs[i]);
        str_append(path, str_view(&suffix));
        found = fs_is_dir(str_cstr(path));
        if (found) break;
    }
    if (!found) str_clear(path);
    str_free(&suffix);
    return found;
}

static bool find_file(const PathParts *parts, size_t length, const StrView *dirs, size_t count, Str *path) {
    Str suffix = {0};
    str_push(&suffix, '/');
    for (size_t i = 0; i + 1 < length; ++i) {
        str_push(&suffix, '+');
        str_append(&suffix, parts->items[i]);
        str_push(&suffix, '/');
    }
    str_append(&suffix, parts->items[length - 1]);
    str_append(&suffix, SV_LIT(".m"));
    bool found = false;
    for (size_t i = 0; i < count; ++i) {
        str_set(path, dirs[i]);
        str_append(path, str_view(&suffix));
        FILE *file = fopen(str_cstr(path), "rb");
        if (!file) continue;
        fclose(file);
        found = true;
        break;
    }
    str_free(&suffix);
    return found;
}

OctaveLspPathKind octave_lsp_path_lookup(StrView name, const StrView *dirs, size_t count,
                                        Str *path, StrView *owner, StrView *member) {
    PathParts parts = {0};
    StrView rest = name, component;
    OctaveLspPathKind kind = OCTAVE_PATH_MISSING;
    while (sv_split_next(&rest, '.', &component)) {
        if (!octave_lsp_is_identifier(component)) goto done;
        array_push(&parts, component);
    }
    if (!parts.len) goto done;
    *member = parts.items[parts.len - 1];
    if (find_file(&parts, parts.len, dirs, count, path)) {
        kind = OCTAVE_PATH_FILE;
    } else if (parts.len >= 2 && find_file(&parts, parts.len - 1, dirs, count, path)) {
        *owner = sv_sub(name, 0, name.len - member->len - 1);
        kind = OCTAVE_PATH_METHOD;
    }
done:
    if (kind == OCTAVE_PATH_MISSING) str_clear(path);
    array_free(&parts);
    return kind;
}
