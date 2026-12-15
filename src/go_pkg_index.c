#include "go_pkg_index.h"
#include "go_pkg_resolve.h"

#include <ctype.h>
#include <inttypes.h>

#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/thread.h"
#include "go_parse.h"

typedef struct ParsedSource {
    GoLspDocSource file;
    GoParseResult parse;
} ParsedSource;

static StrView name_of(const GoAstIdent *id) {
    return id ? str_view(&id->Name.value_) : (StrView){0};
}

static StrView source_range(const ParsedSource *source, GoAstPos start, GoAstPos end) {
    if (start <= 0 || end <= start) return (StrView){0};
    return sv_sub(source->file.text, (size_t)(start - 1), (size_t)(end - start));
}

static StrView node_text(const ParsedSource *source, const GoAstNode *node) {
    return source_range(source, go_ast_node_start(node), go_ast_node_end(node));
}

static Str clip(StrView text) {
    int lines = 0;
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == '\n' && ++lines == 40) {
            Str out = str_from(sv_trim(sv_sub(text, 0, i)));
            str_append_cstr(&out, "\n\t// ...");
            return out;
        }
    }
    return str_from(sv_trim(text));
}

static Str qualified(StrView owner, StrView name) {
    Str out = str_from(owner);
    if (owner.len) str_push(&out, '.');
    str_append(&out, name);
    return out;
}

static void add_entry(GoPkgIndex *out, const ParsedSource *source, const char *kind, Str name, Str signature,
                      const GoAstCommentGroup *doc, GoAstPos pos) {
    const GoSourcePosition line = go_line_position(source->parse.lines.items, source->parse.lines.len, pos);
    GoPkgEntry entry = {str_from_cstr(kind), name, signature, go_ast_comment_group_text(doc),
                        str_from(source->file.path), line.line};
    array_push(&out->entries, entry);
}

static StrView receiver(const GoAstFuncDecl *function) {
    if (!function->Recv || !function->Recv->List.list_.len) return (StrView){0};
    GoAstField *const *fields = function->Recv->List.list_.items;
    const GoAstNode *node = fields[0]->Type;
    for (;;) {
        switch (go_ast_node_kind(node)) {
        case GO_AST_StarExpr: node = ((const GoAstStarExpr *)node)->X; break;
        case GO_AST_ParenExpr: node = ((const GoAstParenExpr *)node)->X; break;
        case GO_AST_IndexExpr: node = ((const GoAstIndexExpr *)node)->X; break;
        case GO_AST_IndexListExpr: node = ((const GoAstIndexListExpr *)node)->X; break;
        case GO_AST_Ident: return name_of(node);
        default: return (StrView){0};
        }
    }
}

static void add_function(GoPkgIndex *out, const ParsedSource *source, const GoAstFuncDecl *function, bool all) {
    StrView name = name_of(function->Name), owner = receiver(function);
    if (!function->Name || (!all && (!go_token_is_exported(name) || (owner.len && !go_token_is_exported(owner))))) return;
    GoAstPos end = function->Body ? go_ast_node_start(function->Body) : go_ast_node_end(function);
    Str signature = str_from(sv_trim(source_range(source, go_ast_node_start(function), end)));
    add_entry(out, source, owner.len ? "method" : "func", qualified(owner, name), signature,
              function->Doc, function->Name->NamePos);
}

static void add_type(GoPkgIndex *out, const ParsedSource *source, const GoAstGenDecl *group,
                     const GoAstTypeSpec *spec, bool all) {
    StrView owner = name_of(spec->Name);
    if (!spec->Name || (!all && !go_token_is_exported(owner))) return;
    Str signature = clip(node_text(source, spec));
    str_insert(&signature, 0, SV_LIT("type "));
    add_entry(out, source, "type", str_from(owner), signature, spec->Doc ? spec->Doc : group->Doc, spec->Name->NamePos);
    const GoAstFieldList *fields = NULL;
    bool iface = go_ast_node_kind(spec->Type) == GO_AST_InterfaceType;
    if (iface) fields = ((const GoAstInterfaceType *)spec->Type)->Methods;
    else if (go_ast_node_kind(spec->Type) == GO_AST_StructType) fields = ((const GoAstStructType *)spec->Type)->Fields;
    if (!fields) return;
    GoAstField *const *items = fields->List.list_.items;
    for (size_t i = 0; i < fields->List.list_.len; i++) {
        const GoAstField *field = items[i];
        GoAstIdent *const *names = field->Names.list_.items;
        for (size_t j = 0; j < field->Names.list_.len; j++) {
            StrView name = name_of(names[j]);
            if (!all && !go_token_is_exported(name)) continue;
            add_entry(out, source, iface ? "method" : "field", qualified(owner, name),
                      str_from(sv_trim(node_text(source, field))), field->Doc ? field->Doc : field->Comment, names[j]->NamePos);
        }
    }
}

static void add_values(GoPkgIndex *out, const ParsedSource *source, const GoAstGenDecl *group,
                       const GoAstValueSpec *spec, bool all, StrView grouped) {
    const char *kind = group->Tok_ == GO_TOK_CONST ? "const" : group->Tok_ == GO_TOK_TYPE ? "type" : "var";
    const GoAstCommentGroup *doc = spec->Doc ? spec->Doc : spec->Comment ? spec->Comment : group->Doc;
    GoAstIdent *const *names = spec->Names.list_.items;
    for (size_t i = 0; i < spec->Names.list_.len; i++) {
        StrView name = name_of(names[i]);
        if (!all && !go_token_is_exported(name)) continue;
        Str signature = str_from(grouped);
        if (!group->Lparen || group->Specs.list_.len <= 1) {
            str_append_cstr(&signature, kind);
            str_push(&signature, ' ');
            str_append(&signature, sv_trim(node_text(source, spec)));
        }
        add_entry(out, source, kind, str_from(name), signature, doc, names[i]->NamePos);
    }
}

static void add_file(GoPkgIndex *out, const ParsedSource *source, bool all) {
    const GoAstFile *file = source->parse.file;
    if (!file || !file->Name) return;
    StrView name = name_of(file->Name);
    if (!out->name.len) str_set(&out->name, name);
    if (!sv_eq(str_view(&out->name), name)) return;
    Str doc = go_ast_comment_group_text(file->Doc);
    if (doc.len && sv_find(str_view(&out->doc), str_view(&doc), 0) == SV_NPOS) {
        if (out->doc.len) str_push(&out->doc, '\n');
        str_append(&out->doc, str_view(&doc));
    }
    str_free(&doc);
    GoAstImportSpec *const *imports = file->Imports.list_.items;
    for (size_t i = 0; i < file->Imports.list_.len; i++) {
        const GoAstImportSpec *spec = imports[i];
        GoPkgImport import = {.name = str_from(name_of(spec->Name))};
        if (spec->Path) go_unquote(node_text(source, spec->Path), &import.path);
        array_push(&out->imports, import);
    }
    GoAstNode *const *decls = file->Decls.list_.items;
    for (size_t i = 0; i < file->Decls.list_.len; i++) {
        GoAstNodeKind kind = go_ast_node_kind(decls[i]);
        if (kind == GO_AST_FuncDecl) {
            add_function(out, source, decls[i], all);
        } else if (kind == GO_AST_GenDecl) {
            const GoAstGenDecl *group = decls[i];
            if (group->Tok_ == GO_TOK_IMPORT) continue;
            Str signature = STR_INIT;
            if (group->Lparen && group->Specs.list_.len > 1) signature = clip(node_text(source, group));
            GoAstNode *const *items = group->Specs.list_.items;
            for (size_t j = 0; j < group->Specs.list_.len; j++) {
                switch (go_ast_node_kind(items[j])) {
                case GO_AST_TypeSpec: add_type(out, source, group, items[j], all); break;
                case GO_AST_ValueSpec: add_values(out, source, group, items[j], all, str_view(&signature)); break;
                default: break;
                }
            }
            str_free(&signature);
        }
    }
}

void go_pkg_index_sources(GoPkgIndex *out, const GoLspDocSource *files, size_t count, bool all) {
    *out = (GoPkgIndex){0};
    ParsedSource *parsed = xcalloc(count, sizeof(*parsed));
    StrMap names;
    strmap_init(&names, sizeof(size_t));
    for (size_t i = 0; i < count; i++) {
        parsed[i].file = files[i];
        const GoParseOptions options = {.parse_comments = true, .max_nest = GO_PARSE_DEFAULT_MAX_NEST};
        go_parse_file(files[i].text, options, &parsed[i].parse);
        const GoAstFile *file = parsed[i].parse.file;
        if (file && file->Name && !sv_eq_cstr(name_of(file->Name), "main")) {
            size_t *votes = strmap_put(&names, name_of(file->Name), NULL);
            (*votes)++;
        }
    }
    size_t best = 0;
    size_t *order = strmap_sorted_order(&names);
    for (size_t i = 0; i < strmap_len(&names); i++) {
        size_t votes = *(const size_t *)strmap_value_at(&names, order[i]);
        if (!out->name.len || votes > best) {
            str_set(&out->name, strmap_key_at(&names, order[i]));
            best = votes;
        }
    }
    free(order);
    strmap_free(&names);
    for (size_t i = 0; i < count; i++) {
        add_file(out, &parsed[i], all);
        go_parse_result_free(&parsed[i].parse);
    }
    free(parsed);
    out->ok = out->name.len != 0;
}

void go_pkg_index_free(GoPkgIndex *index) {
    str_free(&index->dir);
    str_free(&index->name);
    str_free(&index->doc);
    for (size_t i = 0; i < index->entries.len; i++) {
        GoPkgEntry *entry = &index->entries.items[i];
        str_free(&entry->kind);
        str_free(&entry->name);
        str_free(&entry->signature);
        str_free(&entry->doc);
        str_free(&entry->file);
    }
    array_free(&index->entries);
    for (size_t i = 0; i < index->imports.len; i++) {
        str_free(&index->imports.items[i].name);
        str_free(&index->imports.items[i].path);
    }
    array_free(&index->imports);
    *index = (GoPkgIndex){0};
}

bool go_pkg_is_source(StrView name) {
    return name.len >= 4 && name.ptr[0] != '.' && name.ptr[0] != '_' &&
           sv_ends_with(name, SV_LIT(".go")) && !(name.len > 8 && sv_ends_with(name, SV_LIT("_test.go")));
}

typedef struct CachedIndex {
    Str stamp;
    GoPkgIndex index;
} CachedIndex;

static StrMap cache;
static Mutex cache_mutex;
static Once cache_once = ONCE_INIT;

static void clear_cache(void) {
    for (size_t i = 0; i < strmap_len(&cache); i++) {
        CachedIndex *entry = strmap_value_at(&cache, i);
        str_free(&entry->stamp);
        go_pkg_index_free(&entry->index);
    }
    strmap_clear(&cache);
}

static void free_cache(void) {
    clear_cache();
    strmap_free(&cache);
    mutex_destroy(&cache_mutex);
}

static void init_cache(void) {
    strmap_init(&cache, sizeof(CachedIndex));
    mutex_init(&cache_mutex);
    atexit(free_cache);
}

static Str clone(const Str *text) {
    return str_from(str_view(text));
}

static GoPkgIndex copy_index(const GoPkgIndex *index) {
    GoPkgIndex out = {.ok = index->ok, .dir = clone(&index->dir), .name = clone(&index->name), .doc = clone(&index->doc)};
    array_reserve(&out.entries, index->entries.len);
    for (size_t i = 0; i < index->entries.len; i++) {
        const GoPkgEntry *item = &index->entries.items[i];
        GoPkgEntry entry = {clone(&item->kind), clone(&item->name), clone(&item->signature),
                            clone(&item->doc), clone(&item->file), item->line};
        array_push(&out.entries, entry);
    }
    array_reserve(&out.imports, index->imports.len);
    for (size_t i = 0; i < index->imports.len; i++) {
        const GoPkgImport *item = &index->imports.items[i];
        GoPkgImport import = {clone(&item->name), clone(&item->path)};
        array_push(&out.imports, import);
    }
    return out;
}

static Str directory_files(StrView dir, StrList *files) {
    Str owned_dir = str_from(dir), stamp = STR_INIT;
    StrList names = STRLIST_INIT;
    fs_list_dir(str_cstr(&owned_dir), &names);
    for (size_t i = 0; i < names.len; i++) {
        StrView name = str_view(&names.items[i]);
        if (!go_pkg_is_source(name)) continue;
        Str path = path_join(dir, name);
        if (fs_is_file(str_cstr(&path))) {
            uint64_t size = 0;
            int64_t time = 0;
            if (!fs_file_size(str_cstr(&path), &size)) size = 0;
            if (!fs_mtime_ns(str_cstr(&path), &time)) time = 0;
            strlist_push(files, str_view(&path));
            str_append(&stamp, name);
            str_appendf(&stamp, ":%" PRIu64 ":%" PRId64 ";", size, time);
        }
        str_free(&path);
    }
    strlist_free(&names);
    str_free(&owned_dir);
    return stamp;
}

void go_pkg_index_directory(GoPkgIndex *out, StrView dir, bool all) {
    StrList files = STRLIST_INIT;
    Str stamp = directory_files(dir, &files);
    Str key = str_from_cstr(all ? "1" : "0");
    str_append(&key, dir);
    once_run(&cache_once, init_cache);
    mutex_lock(&cache_mutex);
    CachedIndex *cached = strmap_get(&cache, str_view(&key));
    if (cached && sv_eq(str_view(&cached->stamp), str_view(&stamp))) {
        *out = copy_index(&cached->index);
    } else {
        GoLspDocSource *sources = xmalloc(xmul(files.len, sizeof(*sources)));
        Str *texts = xcalloc(files.len, sizeof(*texts));
        size_t count = 0;
        for (size_t i = 0; i < files.len; i++) {
            if (fs_read_file(str_cstr(&files.items[i]), &texts[i])) {
                sources[count++] = (GoLspDocSource){str_view(&files.items[i]), str_view(&texts[i])};
            }
        }
        go_pkg_index_sources(out, sources, count, all);
        out->dir = str_from(dir);
        for (size_t i = 0; i < files.len; i++) str_free(&texts[i]);
        free(texts);
        free(sources);
        if (strmap_len(&cache) > 64) clear_cache();
        cached = strmap_put(&cache, str_view(&key), NULL);
        str_free(&cached->stamp);
        go_pkg_index_free(&cached->index);
        cached->stamp = str_from(str_view(&stamp));
        cached->index = copy_index(out);
    }
    mutex_unlock(&cache_mutex);
    str_free(&stamp);
    str_free(&key);
    strlist_free(&files);
}

static Str one_line(StrView signature) {
    Str out = STR_INIT;
    bool space = false;
    for (size_t i = 0; i < signature.len; i++) {
        char ch = signature.ptr[i];
        if (ch == '\n') break;
        if (ch == '\t' || ch == ' ') {
            space = true;
            continue;
        }
        if (space && out.len) str_push(&out, ' ');
        space = false;
        str_push(&out, ch);
    }
    return out;
}

Str go_pkg_signature_summary(StrView kind, StrView name, StrView signature) {
    Str out = one_line(signature);
    if ((sv_eq_cstr(kind, "const") || sv_eq_cstr(kind, "var")) && sv_find_char(signature, '\n', 0) != SV_NPOS) {
        StrView line;
        while (sv_split_next(&signature, '\n', &line)) {
            StrView text = sv_trim(line);
            if (!sv_starts_with(text, name)) continue;
            if (text.len > name.len && (isalnum((unsigned char)text.ptr[name.len]) || text.ptr[name.len] == '_')) continue;
            Str value = one_line(text);
            str_clear(&out);
            str_append(&out, kind);
            str_push(&out, ' ');
            str_append(&out, str_view(&value));
            str_free(&value);
            break;
        }
    }
    size_t comment = sv_find(str_view(&out), SV_LIT(" //"), 0);
    if (comment != SV_NPOS) str_erase(&out, comment, out.len - comment);
    if (out.len && out.ptr[out.len - 1] == '{') str_append_cstr(&out, " ... }");
    for (size_t i = 0; i < out.len; i++) if (out.ptr[i] == '\t') out.ptr[i] = ' ';
    return out;
}

void go_pkg_export_row(Str *out, StrView kind, StrView name, StrView signature, StrView file, int line) {
    Str sig = go_pkg_signature_summary(kind, name, signature);
    str_append(out, kind);
    str_push(out, '\t');
    str_append(out, name);
    str_push(out, '\t');
    str_append(out, str_view(&sig));
    str_push(out, '\t');
    str_append(out, file);
    str_appendf(out, ":%d\n", line);
    str_free(&sig);
}

void go_pkg_exports_table(const GoPkgIndex *index, Str *out) {
    str_clear(out);
    for (size_t i = 0; i < index->entries.len; i++) {
        const GoPkgEntry *entry = &index->entries.items[i];
        go_pkg_export_row(out, str_view(&entry->kind), str_view(&entry->name), str_view(&entry->signature),
                          str_view(&entry->file), entry->line);
    }
}

bool go_lsp_package_exports(Str *out, StrView pkg, StrView dir, bool all) {
    GoPkgIndex index;
    go_pkg_index_directory(&index, pkg.len ? pkg : dir, all);
    if (!index.ok && pkg.len) {
        Str resolved = go_pkg_resolve_import(pkg, dir, NULL);
        if (resolved.len) {
            go_pkg_index_free(&index);
            go_pkg_index_directory(&index, str_view(&resolved), all);
        }
        str_free(&resolved);
    }
    bool ok = index.ok;
    if (ok) go_pkg_exports_table(&index, out);
    go_pkg_index_free(&index);
    return ok;
}
