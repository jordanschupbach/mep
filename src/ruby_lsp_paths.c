#include "ruby_lsp_paths.h"

#include "base/fs.h"

#include <stdlib.h>
#include <string.h>

static bool node_is(TSNode node, const char *type) {
    return !ts_node_is_null(node) && strcmp(ts_node_type(node), type) == 0;
}

static TSNode field(TSNode node, const char *name) {
    return ts_node_child_by_field_name(node, name, (uint32_t)strlen(name));
}

static StrView node_text(StrView source, TSNode node) {
    if (ts_node_is_null(node)) return (StrView){0};
    uint32_t start = ts_node_start_byte(node), end = ts_node_end_byte(node);
    return sv_sub(source, start, end - start);
}

static StrView parent_directory(StrView path) {
    StrView parent, filename;
    path_split_parent(path, &parent, &filename);
    return parent;
}

static Str joined_normal(StrView base, StrView path) {
    Str result = path_join(base, path);
    path_lexically_normal(&result);
    return result;
}

static Str eval_call(StrView source, StrView file, TSNode node) {
    StrView receiver = node_text(source, field(node, "receiver"));
    StrView method = node_text(source, field(node, "method"));
    StrView directory = parent_directory(file);
    if (!receiver.len && sv_eq_cstr(method, "__dir__")) return str_from(directory);
    if (!sv_eq_cstr(receiver, "File")) return (Str){0};

    TSNode args = field(node, "arguments");
    uint32_t count = ts_node_is_null(args) ? 0 : ts_node_named_child_count(args);
    bool join = sv_eq_cstr(method, "join");
    bool dirname = sv_eq_cstr(method, "dirname");
    bool expand = sv_eq_cstr(method, "expand_path") || sv_eq_cstr(method, "absolute_path");
    if (!count || (dirname && count != 1) || (expand && count > 2) || !(join || dirname || expand)) {
        return (Str){0};
    }

    Str first = ruby_path_expression(source, file, ts_node_named_child(args, 0));
    if (!first.len) return first;
    if (dirname) {
        Str result = str_from(parent_directory(str_view(&first)));
        str_free(&first);
        return result;
    }
    if (expand) {
        Str base = count == 2 ? ruby_path_expression(source, file, ts_node_named_child(args, 1)) : str_from(directory);
        Str result = {0};
        if (count == 1 || base.len) result = joined_normal(str_view(&base), str_view(&first));
        str_free(&first);
        str_free(&base);
        return result;
    }
    for (uint32_t i = 1; i < count; ++i) {
        Str next = ruby_path_expression(source, file, ts_node_named_child(args, i));
        if (!next.len) {
            str_free(&first);
            return next;
        }
        Str combined = path_join(str_view(&first), str_view(&next));
        str_free(&first);
        str_free(&next);
        first = combined;
    }
    path_lexically_normal(&first);
    return first;
}

Str ruby_path_expression(StrView source, StrView file, TSNode node) {
    if (node_is(node, "parenthesized_statements") && ts_node_named_child_count(node) == 1) {
        return ruby_path_expression(source, file, ts_node_named_child(node, 0));
    }
    if (node_is(node, "string") && ts_node_named_child_count(node) == 1) {
        TSNode content = ts_node_named_child(node, 0);
        if (node_is(content, "string_content")) return str_from(node_text(source, content));
    }
    if (node_is(node, "file")) return str_from(file);
    if (node_is(node, "identifier") && sv_eq_cstr(node_text(source, node), "__dir__")) {
        return str_from(parent_directory(file));
    }
    if (node_is(node, "call")) return eval_call(source, file, node);
    return (Str){0};
}

void ruby_path_normalize_directives(StrList *paths, StrView file) {
    for (size_t i = 0; i < paths->len; ++i) {
        Str *path = &paths->items[i];
        if (path->len && path->ptr[0] == '~') {
            const char *home = getenv("HOME");
            if (home) {
                Str expanded = str_from(sv_from_cstr(home));
                str_append_n(&expanded, path->ptr + 1, path->len - 1);
                str_free(path);
                *path = expanded;
            }
        }
        if (file.len && !path_is_absolute(str_view(path))) {
            Str absolute = joined_normal(parent_directory(file), str_view(path));
            str_free(path);
            *path = absolute;
        }
    }
}

static void add_load_path(StrList *paths, StrView path) {
    if (!path.len) return;
    Str normalized = str_from(path);
    path_lexically_normal(&normalized);
    while (normalized.len > 1 && normalized.ptr[normalized.len - 1] == '/' &&
           !sv_eq(parent_directory(str_view(&normalized)), str_view(&normalized))) {
        str_truncate(&normalized, normalized.len - 1);
    }
    bool unique = true;
    for (size_t i = 0; i < paths->len; ++i) {
        if (sv_eq(str_view(&paths->items[i]), str_view(&normalized))) {
            unique = false;
            break;
        }
    }
    if (unique && fs_is_dir(str_cstr(&normalized))) {
        array_push(paths, normalized);
    } else {
        str_free(&normalized);
    }
}

static void add_lib_dir(StrList *paths, StrView parent) {
    Str lib = path_join(parent, sv_from_cstr("lib"));
    add_load_path(paths, str_view(&lib));
    str_free(&lib);
}

static void add_workspace_dirs(StrList *paths, StrView workspace) {
    Str root = str_from(workspace);
    if (!root.len || !fs_is_dir(str_cstr(&root))) {
        str_free(&root);
        return;
    }
    add_lib_dir(paths, workspace);
    StrList names = {0};
    (void)fs_list_dir(str_cstr(&root), &names);
    strlist_sort(&names);
    for (size_t i = 0; i < names.len; ++i) {
        StrView name = str_view(&names.items[i]);
        if (!name.len || name.ptr[0] == '.' || sv_eq_cstr(name, "node_modules") ||
            sv_eq_cstr(name, "build") || sv_eq_cstr(name, "vendor")) continue;
        Str child = path_join(workspace, name);
        if (fs_is_dir(str_cstr(&child))) {
            add_lib_dir(paths, str_view(&child));
            StrList grandchildren = {0};
            (void)fs_list_dir(str_cstr(&child), &grandchildren);
            strlist_sort(&grandchildren);
            for (size_t j = 0; j < grandchildren.len; ++j) {
                StrView sub = str_view(&grandchildren.items[j]);
                if (!sub.len || sub.ptr[0] == '.') continue;
                Str directory = path_join(str_view(&child), sub);
                add_lib_dir(paths, str_view(&directory));
                str_free(&directory);
            }
            strlist_free(&grandchildren);
        }
        str_free(&child);
    }
    strlist_free(&names);
    str_free(&root);
}

StrList ruby_lsp_load_paths(StrView file, const StrView *extra, size_t extra_count,
                            StrView workspace, const StrView *override, size_t override_count,
                            bool has_override) {
    StrList paths = {0};
    for (size_t i = 0; i < extra_count; ++i) add_load_path(&paths, extra[i]);
    if (has_override) {
        for (size_t i = 0; i < override_count; ++i) add_load_path(&paths, override[i]);
    } else {
        const char *rubylib = getenv("RUBYLIB");
        if (rubylib) {
            StrView rest = sv_from_cstr(rubylib), field;
            while (sv_split_next(&rest, ':', &field)) add_load_path(&paths, field);
        }
    }
    StrView parent = parent_directory(file);
    for (int depth = 0; depth < 8 && parent.len; ++depth) {
        if (sv_eq_cstr(path_basename(parent), "lib")) add_load_path(&paths, parent);
        add_lib_dir(&paths, parent);
        StrView next = parent_directory(parent);
        if (sv_eq(parent, next)) break;
        parent = next;
    }
    add_workspace_dirs(&paths, workspace);
    add_load_path(&paths, parent_directory(file));
    return paths;
}

static Str find_gem(StrView name) {
    size_t slash = sv_find_char(name, '/', 0);
    Str prefix = str_from(slash == SV_NPOS ? name : sv_sub(name, 0, slash));
    str_push(&prefix, '-');
    Str filename = str_from(name);
    str_append_cstr(&filename, ".rb");
    const char *const keys[] = {"GEM_HOME", "GEM_PATH"};
    Str result = {0};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]) && !result.len; ++i) {
        const char *value = getenv(keys[i]);
        if (!value) continue;
        StrView rest = sv_from_cstr(value), root;
        while (!result.len && sv_split_next(&rest, ':', &root)) {
            Str gems = path_join(root, sv_from_cstr("gems"));
            StrList names = {0};
            (void)fs_list_dir(str_cstr(&gems), &names);
            strlist_sort(&names);
            for (size_t j = names.len; j > 0; --j) {
                StrView candidate = str_view(&names.items[j - 1]);
                if (candidate.len <= prefix.len || !sv_starts_with(candidate, str_view(&prefix))) continue;
                char digit = candidate.ptr[prefix.len];
                if (digit < '0' || digit > '9') continue;
                Str dir = path_join(str_view(&gems), candidate);
                Str lib = path_join(str_view(&dir), sv_from_cstr("lib"));
                Str path = path_join(str_view(&lib), str_view(&filename));
                str_free(&dir);
                str_free(&lib);
                if (fs_is_file(str_cstr(&path))) {
                    result = path;
                    break;
                }
                str_free(&path);
            }
            strlist_free(&names);
            str_free(&gems);
        }
    }
    str_free(&prefix);
    str_free(&filename);
    return result;
}

static Str existing_file(Str path) {
    if (!fs_is_file(str_cstr(&path))) str_free(&path);
    return path;
}

Str ruby_lsp_resolve_require(StrView name, bool relative, StrView file, const StrList *load_paths) {
    if (!name.len) return (Str){0};
    Str filename = str_from(name);
    if (name.len <= 3 || !sv_ends_with(name, sv_from_cstr(".rb"))) str_append_cstr(&filename, ".rb");
    if (relative || sv_starts_with(name, sv_from_cstr("./")) || sv_starts_with(name, sv_from_cstr("../"))) {
        Str result = file.len ? existing_file(joined_normal(parent_directory(file), str_view(&filename))) : (Str){0};
        str_free(&filename);
        return result;
    }
    if (path_is_absolute(name)) return existing_file(filename);
    for (size_t i = 0; load_paths && i < load_paths->len; ++i) {
        Str found = existing_file(joined_normal(str_view(&load_paths->items[i]), str_view(&filename)));
        if (found.len) {
            str_free(&filename);
            return found;
        }
    }
    str_free(&filename);
    return find_gem(name);
}
