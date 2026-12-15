#include "go_pkg_doc.h"

#include <ctype.h>

#include "base/fs.h"
#include "base/map.h"
#include "go_pkg_resolve.h"

static StrView trim(StrView text) {
    while (text.len && isspace((unsigned char)text.ptr[0])) text = sv_tail(text, 1);
    while (text.len && isspace((unsigned char)text.ptr[text.len - 1])) text.len--;
    return text;
}

static Str one_line(StrView text) {
    Str out = STR_INIT;
    bool space = false;
    for (size_t i = 0; i < text.len && text.ptr[i] != '\n'; i++) {
        char ch = text.ptr[i];
        if (ch == ' ' || ch == '\t') {
            space = true;
        } else {
            if (space && out.len) str_push(&out, ' ');
            space = false;
            str_push(&out, ch);
        }
    }
    return out;
}

static void close_fence(Str *out) {
    while (sv_ends_with(str_view(out), SV_LIT("\n\n"))) str_erase(out, out->len - 1, 1);
    str_append_cstr(out, "```\n");
}

static void append_comment(Str *out, StrView doc) {
    Str markdown = STR_INIT;
    bool code = false;
    StrView line;
    while (sv_split_next(&doc, '\n', &line)) {
        bool indented = line.len && (line.ptr[0] == ' ' || line.ptr[0] == '\t');
        if (indented && !code) {
            str_append_cstr(&markdown, "```go\n");
            code = true;
        } else if (!indented && code && line.len) {
            close_fence(&markdown);
            code = false;
        }
        if (code && line.len) {
            size_t skip = 0;
            if (line.ptr[0] == '\t') {
                skip = 1;
            } else {
                while (skip < 4 && skip < line.len && line.ptr[skip] == ' ') skip++;
            }
            line = sv_tail(line, skip);
        }
        str_append(&markdown, line);
        str_push(&markdown, '\n');
    }
    if (code) close_fence(&markdown);
    str_append_cstr(out, "\n\n");
    str_append(out, trim(str_view(&markdown)));
    str_free(&markdown);
}

Str go_pkg_entry_markdown(GoPkgEntryView entry, StrView package_name) {
    Str out = str_from_cstr("```go\n");
    str_append(&out, entry.signature);
    str_append_cstr(&out, "\n```\n\n");
    str_append(&out, entry.kind);
    str_append_cstr(&out, " in package `");
    str_append(&out, package_name);
    str_push(&out, '`');
    if (entry.doc.len) append_comment(&out, entry.doc);
    str_append_cstr(&out, "\n\n");
    str_append(&out, entry.file);
    str_appendf(&out, ":%d", entry.line);
    return out;
}

static Str package_markdown(const GoPkgIndex *index, StrView path) {
    Str out = str_from_cstr("```go\npackage ");
    str_append(&out, str_view(&index->name));
    if (path.len) {
        str_append_cstr(&out, " // import \"");
        str_append(&out, path);
        str_push(&out, '"');
    }
    str_append_cstr(&out, "\n```");
    if (index->doc.len) append_comment(&out, str_view(&index->doc));
    bool opened = false;
    for (size_t i = 0; i < index->entries.len; i++) {
        const GoPkgEntry *entry = &index->entries.items[i];
        StrView kind = str_view(&entry->kind), sig = str_view(&entry->signature);
        if (sv_eq_cstr(kind, "field") || (sv_eq_cstr(kind, "method") && !sv_starts_with(sig, SV_LIT("func")))) continue;
        if (!opened) {
            str_append_cstr(&out, "\n\n```go");
            opened = true;
        }
        Str summary = go_pkg_signature_summary(kind, str_view(&entry->name), sig);
        str_push(&out, '\n');
        str_append(&out, str_view(&summary));
        str_free(&summary);
    }
    if (opened) str_append_cstr(&out, "\n```");
    str_append_cstr(&out, "\n\n");
    str_append(&out, str_view(&index->dir));
    return out;
}

static bool constructor(StrView signature, StrView name) {
    size_t close = sv_find_char(signature, ')', 0);
    if (close == SV_NPOS) return false;
    StrView results = sv_tail(signature, close);
    for (size_t i = 0; i < results.len; i++) {
        char ch = results.ptr[i];
        if ((ch == ' ' || ch == '*' || ch == '(') && sv_starts_with(sv_tail(results, i + 1), name)) return true;
    }
    return false;
}

static void append_methods(Str *out, const GoPkgIndex *index, StrView name) {
    bool opened = false;
    for (size_t i = 0; i < index->entries.len; i++) {
        const GoPkgEntry *entry = &index->entries.items[i];
        StrView kind = str_view(&entry->kind), sig = str_view(&entry->signature), key = str_view(&entry->name);
        bool method = sv_eq_cstr(kind, "method") && key.len > name.len && key.ptr[name.len] == '.' &&
                      sv_starts_with(key, name) && sv_starts_with(sig, SV_LIT("func"));
        if (!method && !(sv_eq_cstr(kind, "func") && constructor(sig, name))) continue;
        if (!opened) {
            str_append_cstr(out, "\n\n```go");
            opened = true;
        }
        Str line = one_line(sig);
        str_push(out, '\n');
        str_append(out, str_view(&line));
        str_free(&line);
    }
    if (opened) str_append_cstr(out, "\n```");
}

static bool lowercase(StrView text) {
    for (size_t i = 0; i < text.len; i++) if (tolower((unsigned char)text.ptr[i]) != (unsigned char)text.ptr[i]) return false;
    return true;
}

static bool lower_matches(StrView key, StrView name) {
    if (key.len != name.len) return false;
    for (size_t i = 0; i < key.len; i++) if (tolower((unsigned char)key.ptr[i]) != (unsigned char)name.ptr[i]) return false;
    return true;
}

static void append_symbol(Str *out, const GoPkgIndex *index, StrView path, const GoPkgEntry *entry) {
    if (out->len) str_append_cstr(out, "\n\n---\n\n");
    GoPkgEntryView fields = {
        str_view(&entry->kind), str_view(&entry->signature), str_view(&entry->doc), str_view(&entry->file), entry->line,
    };
    Str markdown = go_pkg_entry_markdown(fields, path.len ? path : str_view(&index->name));
    str_append(out, str_view(&markdown));
    str_free(&markdown);
    if (sv_eq_cstr(fields.kind, "type")) append_methods(out, index, str_view(&entry->name));
}

static Str symbol_markdown(const GoPkgIndex *index, StrView path, StrView name) {
    Str out = STR_INIT;
    for (size_t i = 0; i < index->entries.len; i++) {
        const GoPkgEntry *entry = &index->entries.items[i];
        if (sv_eq(str_view(&entry->name), name)) append_symbol(&out, index, path, entry);
    }
    if (!out.len && lowercase(name)) {
        for (size_t i = 0; i < index->entries.len; i++) {
            const GoPkgEntry *entry = &index->entries.items[i];
            if (lower_matches(str_view(&entry->name), name)) append_symbol(&out, index, path, entry);
        }
    }
    return out;
}

typedef ARRAY(StrView) Parts;

static Parts split_dots(StrView name) {
    Parts parts = {0};
    StrView word;
    while (sv_split_next(&name, '.', &word)) if (word.len) array_push(&parts, word);
    return parts;
}

static Str symbol_key(const Parts *parts, size_t start) {
    Str key = STR_INIT;
    for (size_t i = start; i < parts->len; i++) {
        if (i > start) str_push(&key, '.');
        str_append(&key, parts->items[i]);
    }
    return key;
}

StrView go_pkg_import_basename(StrView path) {
    size_t slash = sv_rfind_char(path, '/');
    StrView name = slash == SV_NPOS ? path : sv_tail(path, slash + 1);
    if (slash == SV_NPOS || name.len < 2 || name.ptr[0] != 'v') return name;
    for (size_t i = 1; i < name.len; i++) if (!isdigit((unsigned char)name.ptr[i])) return name;
    path.len = slash;
    slash = sv_rfind_char(path, '/');
    return slash == SV_NPOS ? path : sv_tail(path, slash + 1);
}

static Str imported_doc(StrView path, StrView dir, StrView symbol) {
    Str result = STR_INIT, directory = go_pkg_resolve_import(path, dir, NULL);
    if (directory.len) {
        GoPkgIndex index;
        go_pkg_index_directory(&index, str_view(&directory), false);
        result = symbol.len ? symbol_markdown(&index, path, symbol) : package_markdown(&index, path);
        go_pkg_index_free(&index);
    }
    str_free(&directory);
    return result;
}

static bool imported_as(const GoPkgImport *import, StrView dir, StrView name) {
    StrView path = str_view(&import->path);
    Str resolved = go_pkg_resolve_import(path, dir, NULL);
    bool match = false;
    if (resolved.len) {
        GoPkgIndex index;
        go_pkg_index_directory(&index, str_view(&resolved), false);
        match = sv_eq(str_view(&index.name), name);
        go_pkg_index_free(&index);
    }
    str_free(&resolved);
    return match;
}

static Str imported_symbol(const GoPkgIndex *index, StrView dir, StrView name, StrView symbol) {
    for (size_t i = 0; i < index->imports.len; i++) {
        const GoPkgImport *import = &index->imports.items[i];
        StrView alias = str_view(&import->name), path = str_view(&import->path);
        if (!sv_eq(alias, name) && (alias.len || !sv_eq(go_pkg_import_basename(path), name))) continue;
        Str result = imported_doc(path, dir, symbol);
        if (result.len) return result;
        str_free(&result);
    }
    for (size_t i = 0; i < index->imports.len; i++) {
        const GoPkgImport *import = &index->imports.items[i];
        StrView path = str_view(&import->path);
        if (import->name.len || sv_eq(go_pkg_import_basename(path), name) || !imported_as(import, dir, name)) continue;
        Str result = imported_doc(path, dir, symbol);
        if (result.len) return result;
        str_free(&result);
    }
    return (Str){0};
}

typedef ARRAY(GoLspDocSource) DocSources;

static void context_index(GoPkgIndex *index, StrView dir, const GoLspDocSource *files, size_t count) {
    if (!count) {
        go_pkg_index_directory(index, dir, true);
        return;
    }
    DocSources all = {0};
    StrMap replaced;
    strmap_init(&replaced, 1);
    for (size_t i = 0; i < count; i++) {
        array_push(&all, files[i]);
        Str path = str_from(files[i].path), canonical = STR_INIT;
        fs_weakly_canonical(str_cstr(&path), &canonical);
        strmap_put(&replaced, str_view(&canonical), NULL);
        str_free(&canonical);
        str_free(&path);
    }
    Str path = str_from(dir);
    StrList names = STRLIST_INIT;
    fs_list_dir(str_cstr(&path), &names);
    str_free(&path);
    StrList paths = STRLIST_INIT, texts = STRLIST_INIT;
    for (size_t i = 0; i < names.len; i++) {
        StrView name = str_view(&names.items[i]);
        if (!go_pkg_is_source(name)) continue;
        Str source = path_join(dir, name), canonical = STR_INIT, text = STR_INIT;
        bool ok = fs_weakly_canonical(str_cstr(&source), &canonical);
        if (ok && !strmap_has(&replaced, str_view(&canonical)) && fs_read_file(str_cstr(&source), &text)) {
            strlist_push(&paths, str_view(&source));
            strlist_push(&texts, str_view(&text));
            GoLspDocSource file = {str_view(&paths.items[paths.len - 1]), str_view(&texts.items[texts.len - 1])};
            array_push(&all, file);
        }
        str_free(&text);
        str_free(&canonical);
        str_free(&source);
        if (!ok) break;
    }
    go_pkg_index_sources(index, all.items, all.len, true);
    index->dir = str_from(dir);
    array_free(&all);
    strlist_free(&paths);
    strlist_free(&texts);
    strlist_free(&names);
    strmap_free(&replaced);
}

static bool next_component(StrView *path, StrView *part) {
    while (sv_split_next(path, '/', part)) if (part->len) return true;
    return false;
}

static Str relative_to(StrView path, StrView base) {
    Str result = STR_INIT;
    Str path_arg = str_from(path), base_arg = str_from(base);
    Str full = STR_INIT, root = STR_INIT;
    if (fs_weakly_canonical(str_cstr(&path_arg), &full) && fs_weakly_canonical(str_cstr(&base_arg), &root)) {
#ifdef _WIN32
        for (size_t i = 0; i < full.len; i++) if (full.ptr[i] == '\\') full.ptr[i] = '/';
        for (size_t i = 0; i < root.len; i++) if (root.ptr[i] == '\\') root.ptr[i] = '/';
        if (full.len > 1 && root.len > 1 && full.ptr[1] == ':' && root.ptr[1] == ':' && full.ptr[0] != root.ptr[0]) goto done;
#endif
        StrView rest = str_view(&full), parent = str_view(&root);
        for (;;) {
            StrView a = rest, b = parent, left, right;
            if (!next_component(&a, &left) || !next_component(&b, &right) || !sv_eq(left, right)) break;
            rest = a;
            parent = b;
        }
        StrView component;
        while (next_component(&parent, &component)) {
            if (result.len) str_push(&result, '/');
            str_append_cstr(&result, "..");
        }
        while (next_component(&rest, &component)) {
            if (result.len) str_push(&result, '/');
            str_append(&result, component);
        }
    }
#ifdef _WIN32
done:
#endif
    str_free(&root);
    str_free(&full);
    str_free(&base_arg);
    str_free(&path_arg);
    return result;
}

static Str local_module_path(StrView dir) {
    GoPkgModule module = go_pkg_find_module(dir);
    Str path = STR_INIT;
    if (module.module.ok) {
        path = str_from(module.module.path);
        Str relative = relative_to(dir, str_view(&module.root));
        if (relative.len) {
            str_push(&path, '/');
            str_append(&path, str_view(&relative));
        }
        str_free(&relative);
    }
    go_pkg_module_free(&module);
    return path;
}

Str go_pkg_doc_query(StrView name, StrView dir, const GoLspDocSource *files, size_t count) {
    name = trim(name);
    if (!name.len) return (Str){0};
    size_t slash = sv_rfind_char(name, '/');
    if (slash != SV_NPOS) {
        size_t dot = sv_find_char(name, '.', slash);
        Parts parts = split_dots(dot == SV_NPOS ? (StrView){0} : sv_tail(name, dot + 1));
        Str key = symbol_key(&parts, 0);
        Str result = imported_doc(sv_sub(name, 0, dot), dir, str_view(&key));
        str_free(&key);
        array_free(&parts);
        return result;
    }

    Parts parts = split_dots(name);
    Str result = STR_INIT;
    if (parts.len) {
        GoPkgIndex here;
        context_index(&here, dir, files, count);
        Str rest = symbol_key(&parts, 1);
        result = imported_symbol(&here, dir, parts.items[0], str_view(&rest));
        if (!result.len && here.ok) {
            Str qualified = local_module_path(dir), key = symbol_key(&parts, 0);
            result = symbol_markdown(&here, str_view(&qualified), str_view(&key));
            str_free(&key);
            str_free(&qualified);
        }
        if (!result.len) {
            Str path = go_pkg_resolve_import(parts.len == 1 ? name : parts.items[0], dir, NULL);
            if (path.len) {
                GoPkgIndex index;
                go_pkg_index_directory(&index, str_view(&path), false);
                result = rest.len ? symbol_markdown(&index, parts.items[0], str_view(&rest))
                                  : package_markdown(&index, parts.items[0]);
                go_pkg_index_free(&index);
            }
            str_free(&path);
        }
        str_free(&rest);
        go_pkg_index_free(&here);
    }
    array_free(&parts);
    return result;
}

void go_lsp_package_doc(Str *out, StrView name, StrView dir, const GoLspDocSource *files, size_t count) {
    Str result = go_pkg_doc_query(name, dir, files, count);
    str_free(out);
    *out = result;
}
