#include "julia_package_paths.h"

#include <stdlib.h>

#include "base/fs.h"

static const StrView project_files[] = {{"JuliaProject.toml", 17}, {"Project.toml", 12}};

static StrView parent_path(StrView path) {
    StrView parent, filename;
    path_split_parent(path, &parent, &filename);
    return parent;
}

static StrView toml_string(StrView text, StrView key, StrView table) {
    StrView current = {0}, line;
    while (sv_split_next(&text, '\n', &line)) {
        size_t first = 0;
        while (first < line.len && (line.ptr[first] == ' ' || line.ptr[first] == '\t')) ++first;
        if (first == line.len || line.ptr[first] == '#') continue;
        if (line.ptr[first] == '[') {
            size_t close = sv_find_char(line, ']', first);
            current = close == SV_NPOS ? sv_tail(line, first) : sv_sub(line, first, close + 1 - first);
            if (current.len > 2 && current.ptr[1] == '[') current = sv_sub(current, 1, current.len - 2);
            continue;
        }
        if (!sv_eq(current, table)) continue;
        size_t eq = sv_find_char(line, '=', first);
        if (eq == SV_NPOS) continue;
        StrView name = sv_sub(line, first, eq - first);
        while (name.len && (name.ptr[name.len - 1] == ' ' || name.ptr[name.len - 1] == '\t')) --name.len;
        if (!sv_eq(name, key)) continue;
        size_t open = sv_find_char(line, '"', eq);
        if (open == SV_NPOS) break;
        size_t close = sv_find_char(line, '"', open + 1);
        if (close != SV_NPOS) return sv_sub(line, open + 1, close - open - 1);
        break;
    }
    return (StrView){0};
}

static Str package_source(StrView root, StrView name, bool normalize) {
    Str source = path_join(root, SV_LIT("src"));
    Str filename = str_from(name);
    str_append_cstr(&filename, ".jl");
    Str path = path_join(str_view(&source), str_view(&filename));
    str_free(&source);
    str_free(&filename);
    if (!fs_is_file(str_cstr(&path))) str_free(&path);
    else if (normalize) path_lexically_normal(&path);
    return path;
}

static Str from_environment(const Str *project, StrView name) {
    Str contents = {0}, result = {0};
    if (!fs_read_file(str_cstr(project), &contents)) {
        str_free(&contents);
        return result;
    }
    StrView directory = parent_path(str_view(project));
    if (sv_eq(toml_string(str_view(&contents), SV_LIT("name"), (StrView){0}), name))
        result = package_source(directory, name, false);
    str_free(&contents);
    if (result.len) return result;

    Str table = str_from_cstr("[deps.");
    str_append(&table, name);
    str_push(&table, ']');
    const StrView manifests[] = {SV_LIT("Manifest.toml"), SV_LIT("JuliaManifest.toml")};
    for (size_t i = 0; i < sizeof(manifests) / sizeof(manifests[0]) && !result.len; ++i) {
        Str manifest = path_join(directory, manifests[i]);
        if (fs_read_file(str_cstr(&manifest), &contents)) {
            StrView dir = toml_string(str_view(&contents), SV_LIT("path"), str_view(&table));
            if (dir.len) {
                Str root = path_join(directory, dir);
                result = package_source(str_view(&root), name, true);
                str_free(&root);
            }
        }
        str_free(&manifest);
        str_free(&contents);
    }
    str_free(&table);
    return result;
}

static Str project_in(StrView directory) {
    for (size_t i = 0; i < sizeof(project_files) / sizeof(project_files[0]); ++i) {
        Str path = path_join(directory, project_files[i]);
        if (fs_is_file(str_cstr(&path))) return path;
        str_free(&path);
    }
    return (Str){0};
}

static Str from_entry(const Str *entry, StrView name) {
    StrView path = str_view(entry), basename = path_basename(path);
    if (sv_eq(basename, project_files[0]) || sv_eq(basename, project_files[1]))
        return fs_is_file(str_cstr(entry)) ? from_environment(entry, name) : (Str){0};
    if (!fs_is_dir(str_cstr(entry))) return (Str){0};

    Str project = project_in(path);
    if (project.len) {
        Str result = from_environment(&project, name);
        str_free(&project);
        return result;
    }
    Str package = path_join(path, name);
    Str result = package_source(str_view(&package), name, false);
    str_free(&package);
    return result;
}

static Str from_enclosing_project(StrView from, StrView name) {
    for (StrView directory = parent_path(from); directory.len;) {
        Str project = project_in(directory);
        if (project.len) {
            Str result = from_environment(&project, name);
            str_free(&project);
            return result;
        }
        StrView parent = parent_path(directory);
        if (sv_eq(parent, directory)) break;
        directory = parent;
    }
    return (Str){0};
}

static Str from_versioned_environment(StrView name) {
    StrView depot = sv_from_cstr(getenv("JULIA_DEPOT_PATH"));
    StrView first;
    sv_split_next(&depot, ':', &first);
    Str default_depot = {0};
    if (!first.len) {
        const char *home = getenv("HOME");
        if (!home) return (Str){0};
        default_depot = path_join(sv_from_cstr(home), SV_LIT(".julia"));
        first = str_view(&default_depot);
    }
    Str environments = path_join(first, SV_LIT("environments"));
    str_free(&default_depot);
    StrList versions = {0};
    fs_list_dir(str_cstr(&environments), &versions);
    Str result = {0};
    for (size_t i = versions.len; i > 0 && !result.len; --i) {
        StrView version = str_view(&versions.items[i - 1]);
        if (!sv_starts_with(version, SV_LIT("v"))) continue;
        Str path = path_join(str_view(&environments), version);
        result = from_entry(&path, name);
        str_free(&path);
    }
    strlist_free(&versions);
    str_free(&environments);
    return result;
}

static Str find_entry(StrView entry, StrView from, StrView name) {
    if (sv_eq(entry, SV_LIT("@"))) {
        const char *project = getenv("JULIA_PROJECT");
        if (!project || !*project || sv_eq_cstr(SV_LIT("@."), project))
            return from_enclosing_project(from, name);
        entry = sv_from_cstr(project);
    } else if (sv_eq(entry, SV_LIT("@v#.#"))) {
        return from_versioned_environment(name);
    } else if (entry.len > 1 && entry.ptr[0] == '@') {
        return (Str){0};
    }
    Str path = str_from(entry);
    Str result = from_entry(&path, name);
    str_free(&path);
    return result;
}

Str julia_package_locate(StrView name, StrView from, const StrView *load_path, size_t count,
                         bool override_load_path) {
    if (override_load_path) {
        for (size_t i = 0; i < count; ++i) {
            Str found = find_entry(load_path[i], from, name);
            if (found.len) return found;
        }
    } else {
        const char *env = getenv("JULIA_LOAD_PATH");
        StrView path = env ? sv_from_cstr(env) : SV_LIT("@:@v#.#:@stdlib");
        StrView entry;
        while (sv_split_next(&path, ':', &entry)) {
            Str found;
            if (!entry.len) {
                found = find_entry(SV_LIT("@"), from, name);
                if (!found.len) found = from_versioned_environment(name);
            } else {
                found = find_entry(entry, from, name);
            }
            if (found.len) return found;
        }
    }
    return from_enclosing_project(from, name);
}


static StrView strip_parens(StrView text) {
    return text.len > 2 && text.ptr[0] == '(' && text.ptr[text.len - 1] == ')' ?
           sv_sub(text, 1, text.len - 2) : text;
}

StrView julia_package_defined_name(StrView signature, bool *qualified) {
    const StrView prefixes[] = {
        SV_LIT("abstract type "), SV_LIT("mutable struct "), SV_LIT("struct "), SV_LIT("primitive type "), SV_LIT("@"),
    };
    *qualified = false;
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); ++i)
        if (sv_starts_with(signature, prefixes[i])) signature = sv_tail(signature, prefixes[i].len);

    size_t end = 0;
    while (end < signature.len) {
        char c = signature.ptr[end];
        char next = end + 1 < signature.len ? signature.ptr[end + 1] : '\0';
        if (c == ':' && next == '(') {
            size_t close = sv_find_char(signature, ')', end);
            if (close == SV_NPOS) break;
            end = close + 1;
            continue;
        }
        if (end && (c == '(' || c == ' ' || c == '{' || c == '=' || c == '<' || (c == ':' && next == ':')))
            break;
        ++end;
    }

    StrView name = sv_sub(signature, 0, end);
    for (;;) {
        size_t dot = sv_find_char(name, '.', 0);
        if (dot == SV_NPOS || dot + 1 == name.len) break;
        *qualified = true;
        name = sv_tail(name, dot + 1);
    }
    if (name.len > 1 && name.ptr[0] == ':') name = strip_parens(sv_tail(name, 1));
    return strip_parens(name);
}

StrList julia_package_doc_signatures(StrView doc) {
    StrList result = {0};
    StrView line;
    while (sv_split_next(&doc, '\n', &line) && sv_starts_with(line, SV_LIT("    "))) {
        size_t first = 4;
        while (first < line.len && line.ptr[first] == ' ') ++first;
        if (first < line.len) strlist_push(&result, sv_tail(line, first));
    }
    return result;
}
