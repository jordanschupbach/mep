#include "java_lsp_javadoc.h"

#include <ctype.h>
#include <string.h>

#include "base/fs.h"
#include "base/map.h"
#include "base/sort.h"

static StrList name_parts(StrView name) {
    StrList parts = {0};
    Str part = {0};
    for (size_t i = 0; i < name.len && name.ptr[i] != '('; i++) {
        unsigned char c = (unsigned char)name.ptr[i];
        if (c == '.' || c == '#') {
            if (part.len) strlist_push(&parts, str_view(&part));
            str_clear(&part);
        } else if (!isspace(c)) {
            str_push(&part, (char)c);
        }
    }
    if (part.len) strlist_push(&parts, str_view(&part));
    str_free(&part);
    return parts;
}

Str java_javadoc_qualified(StrView package, StrView owner, StrView name) {
    Str out = str_from(package);
    if (owner.len) {
        if (out.len) str_push(&out, '.');
        str_append(&out, owner);
    }
    if (name.len) {
        if (out.len) str_push(&out, '.');
        str_append(&out, name);
    }
    return out;
}

static bool suffix_matches(const StrList *query, StrView package, StrView owner, StrView declaration) {
    if (!query->len || !sv_eq(str_view(&query->items[query->len - 1]), declaration)) return false;
    if (query->len == 1) return true;
    StrList owners = name_parts(owner), packages = name_parts(package);
    size_t count = packages.len + owners.len;
    bool match = query->len - 1 <= count;
    for (size_t i = 1; match && i < query->len; i++) {
        size_t index = count - i;
        const Str *part = index < packages.len ? &packages.items[index] : &owners.items[index - packages.len];
        match = sv_eq(str_view(part), str_view(&query->items[query->len - 1 - i]));
    }
    strlist_free(&owners);
    strlist_free(&packages);
    return match;
}

bool java_javadoc_matches(StrView package, StrView owner, StrView declaration, StrView name) {
    StrList query = name_parts(name);
    bool result = suffix_matches(&query, package, owner, declaration);
    strlist_free(&query);
    return result;
}

Str java_javadoc_package_root(StrView file, StrView text) {
    Str package = java_javadoc_package(text);
    StrList parts = name_parts(str_view(&package));
    StrView dir, base;
    path_split_parent(file, &dir, &base);
    bool match = true;
    for (size_t i = parts.len; i-- > 0;) {
        StrView parent;
        path_split_parent(dir, &parent, &base);
        if (!sv_eq(base, str_view(&parts.items[i]))) {
            match = false;
            break;
        }
        dir = parent;
    }
    strlist_free(&parts);
    str_free(&package);
    return match ? str_from(dir.len ? dir : SV_LIT(".")) : (Str){0};
}

StrList java_javadoc_split_path(StrView list) {
#ifdef _WIN32
    const char separator = ';';
#else
    const char separator = ':';
#endif
    StrList out = {0};
    StrView part;
    while (sv_split_next(&list, separator, &part)) if (part.len) strlist_push(&out, part);
    return out;
}

static bool ident_char(unsigned char c) { return isalnum(c) || c == '_' || c == '$' || c >= 0x80; }

static bool contains_word(StrView text, StrView word) {
    for (size_t pos = sv_find(text, word, 0); pos != SV_NPOS; pos = sv_find(text, word, pos + 1)) {
        bool left = pos == 0 || !ident_char((unsigned char)text.ptr[pos - 1]);
        size_t end = pos + word.len;
        bool right = end >= text.len || !ident_char((unsigned char)text.ptr[end]);
        if (left && right) return true;
    }
    return false;
}

typedef struct Search {
    StrList query;
    JavaDocDecls found;
    StrMap seen_files, seen_decls;
} Search;

static void take_file(Search *search, const Str *path, bool require_word) {
    Str canonical = {0};
    bool canonicalized = fs_weakly_canonical(str_cstr(path), &canonical);
    bool added;
    strmap_put(&search->seen_files, canonicalized && canonical.len ? str_view(&canonical) : str_view(path), &added);
    str_free(&canonical);
    if (!added) return;
    Str text = {0};
    bool read = fs_read_file(str_cstr(path), &text);
    if (!read || (require_word && !contains_word(str_view(&text), str_view(&search->query.items[search->query.len - 1])))) {
        str_free(&text);
        return;
    }
    JavaDocDecls decls = java_javadoc_index(str_view(&text), str_view(path));
    str_free(&text);
    for (size_t i = 0; i < decls.len; i++) {
        JavaDocDecl *d = &decls.items[i];
        StrView package = str_view(&d->package), owner = str_view(&d->owner), name = str_view(&d->name);
        if (!suffix_matches(&search->query, package, owner, name)) continue;
        Str key = java_javadoc_qualified(package, owner, name);
        str_push(&key, '\n');
        str_append(&key, str_view(&d->signature));
        strmap_put(&search->seen_decls, str_view(&key), &added);
        str_free(&key);
        if (!added) continue;
        array_push(&search->found, *d);
        *d = (JavaDocDecl){0};
    }
    java_javadoc_decls_free(&decls);
}

static void qualified_candidates(Search *search, const Str *root) {
    Str relative = {0};
    for (size_t i = 0; i < search->query.len; i++) {
        if (i) str_push(&relative, '/');
        str_append(&relative, str_view(&search->query.items[i]));
        Str candidate = str_from(str_view(root));
        str_push(&candidate, '/');
        str_append(&candidate, str_view(&relative));
        str_append_cstr(&candidate, ".java");
        if (fs_is_file(str_cstr(&candidate))) take_file(search, &candidate, false);
        str_free(&candidate);
    }
    str_free(&relative);
}

static void scan_directory(const Str *root, StrList *files, size_t limit) {
    StrList names = {0};
    fs_list_dir_native_order(str_cstr(root), &names, SIZE_MAX);
    for (size_t i = 0; i < names.len && files->len < limit; i++) {
        StrView name = str_view(&names.items[i]);
        Str path = path_join(str_view(root), name);
        FsKind kind = fs_kind(str_cstr(&path), false);
        if (kind == FS_DIR) {
            if (name.ptr[0] != '.' && !sv_eq_cstr(name, "node_modules")) scan_directory(&path, files, limit);
        } else if (!(kind == FS_SYMLINK && fs_is_dir(str_cstr(&path))) && sv_eq_cstr(path_extension(name), "java")) {
            strlist_push(files, str_view(&path));
        }
        str_free(&path);
    }
    strlist_free(&names);
}

static bool preferred(const StrList *query, StrView file) {
    StrView base = path_basename(file);
    StrView ext = path_extension(base);
    StrView stem = ext.len || (base.len > 1 && base.ptr[base.len - 1] == '.') ?
                   sv_sub(base, 0, base.len - ext.len - 1) : base;
    for (size_t i = 0; i < query->len; i++) if (sv_eq(stem, str_view(&query->items[i]))) return true;
    return false;
}

static void scan(Search *search, const Str *root) {
    StrList files = {0};
    if (fs_is_file(str_cstr(root))) strlist_push(&files, str_view(root));
    else if (fs_is_dir(str_cstr(root))) scan_directory(root, &files, 50000);
    for (int pass = 0; pass < 2; pass++) {
        for (size_t i = 0; i < files.len; i++) {
            const Str *file = &files.items[i];
            if (preferred(&search->query, str_view(file)) == (pass == 0)) take_file(search, file, true);
        }
    }
    strlist_free(&files);
}

static int rank(const JavaDocDecl *decl) {
    const char *kind = decl->kind;
    if (!strcmp(kind, "class") || !strcmp(kind, "interface") || !strcmp(kind, "enum") ||
        !strcmp(kind, "record") || !strcmp(kind, "annotation")) return 0;
    return decl->doc.len ? 1 : 2;
}

static int compare_rank(const void *lhs, const void *rhs, void *context) {
    (void)context;
    return rank(lhs) - rank(rhs);
}

JavaDocDecls java_javadoc_find(StrView name, JavaDocSearchPath where, size_t max_results) {
    Search search = {.query = name_parts(name)};
    if (!search.query.len) {
        strlist_free(&search.query);
        return search.found;
    }
    strmap_init(&search.seen_files, 1);
    strmap_init(&search.seen_decls, 1);
    for (size_t i = 0; i < where.file_count; i++) {
        Str path = str_from(where.files[i]);
        take_file(&search, &path, false);
        str_free(&path);
    }
    for (size_t i = 0; i < where.sourcepath_count; i++) {
        Str root = str_from(where.sourcepath[i]);
        if (fs_is_dir(str_cstr(&root))) qualified_candidates(&search, &root);
        str_free(&root);
    }
    if (!search.found.len) {
        for (size_t i = 0; i < where.sourcepath_count; i++) {
            Str root = str_from(where.sourcepath[i]);
            scan(&search, &root);
            str_free(&root);
        }
    }
    sort_stable(search.found.items, search.found.len, sizeof(JavaDocDecl), compare_rank, NULL);
    while (search.found.len > max_results) java_javadoc_decl_free(&search.found.items[--search.found.len]);
    strmap_free(&search.seen_files);
    strmap_free(&search.seen_decls);
    strlist_free(&search.query);
    return search.found;
}
