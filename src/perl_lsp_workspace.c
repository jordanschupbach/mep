#include "perl_lsp_workspace.h"

#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "lsp_workspace_files.h"
#include "pl_dialect.h"
#include "tree_sitter/api.h"

const TSLanguage *tree_sitter_perl(void);

static bool perl_file(StrView name) {
    const StrView extension = path_extension(name);
    return sv_eq_cstr(extension, "pm") || sv_eq_cstr(extension, "pl") ||
           sv_eq_cstr(extension, "t") || sv_eq_cstr(extension, "psgi");
}

static StrList workspace_files(const StrView *roots, size_t count) {
    static const char *const excluded[] = {
        "build", "target", "node_modules", "venv", "_deps", "__pycache__", "CMakeFiles", "result",
        "dist-newstyle", "_build", "zig-out", "zig-cache", "obj", "blib", "nytprof",
    };
    const LspWorkspaceScanOptions options = {
        perl_file, excluded, sizeof(excluded) / sizeof(excluded[0]), INT64_C(1000000000),
    };
    StrList all_roots = lsp_workspace_split_search_path(getenv("MEP_PERL_PATH"));
    for (size_t i = 0; i < count; ++i) strlist_push(&all_roots, roots[i]);
    typedef ARRAY(StrView) RootViews;
    RootViews views = {0};
    for (size_t i = 0; i < all_roots.len; ++i) {
        Str *root = &all_roots.items[i];
        if (root->len) {
            Str normalized = lsp_workspace_normalize_path(str_view(root));
            str_free(root);
            *root = normalized;
        }
        array_push(&views, str_view(root));
    }
    StrList files = lsp_workspace_scan_files(views.items, views.len, &options);
    array_free(&views);
    strlist_free(&all_roots);
    return files;
}

static bool read_source(const char *path, Str *source) {
    return fs_read_file(path, source) &&
           (sv_ends_with(sv_from_cstr(path), SV_LIT(".pm")) || !strcmp(pl_dialect(str_view(source)), "perl"));
}

static StrMap index_files;
static size_t *index_order;

static TSParser *parser_new(void) {
    TSParser *parser = ts_parser_new();
    ts_parser_set_language(parser, tree_sitter_perl());
    return parser;
}

TSTree *perl_lsp_parse(StrView source) {
    TSParser *parser = parser_new();
    TSTree *tree = ts_parser_parse_string(parser, NULL, source.ptr, (uint32_t)source.len);
    ts_parser_delete(parser);
    return tree;
}

static PerlDecls extract(StrView source, const TSTree *tree) {
    return tree ? perl_lsp_extract_declarations(ts_tree_root_node(tree), source) : (PerlDecls){0};
}

PerlLspFile perl_lsp_file_declarations(StrView path, StrView source, const TSTree *tree) {
    PerlLspFile file = {.symbols = extract(source, tree)};
    if (path.len) {
        file.path = lsp_workspace_normalize_path(path);
        file.real = lsp_workspace_real_path(str_view(&file.path));
    }
    return file;
}

void perl_lsp_file_free(PerlLspFile *file) {
    str_free(&file->path);
    str_free(&file->real);
    perl_lsp_declarations_free(&file->symbols);
}

static bool load_file(TSParser *parser, const Str *path, PerlDecls *decls) {
    Str source = STR_INIT;
    const bool read = read_source(str_cstr(path), &source);
    if (read) {
        TSTree *tree = ts_parser_parse_string(parser, NULL, str_cstr(&source), (uint32_t)source.len);
        *decls = extract(str_view(&source), tree);
        if (tree) ts_tree_delete(tree);
    }
    str_free(&source);
    return read;
}

static void update_order(void) {
    free(index_order);
    index_order = strmap_sorted_order(&index_files);
}

static void put_file(PerlLspFile file) {
    bool added = false;
    PerlLspFile *entry = strmap_put(&index_files, str_view(&file.path), &added);
    if (!added) perl_lsp_file_free(entry);
    *entry = file;
}

void perl_lsp_workspace_set(const StrView *roots, size_t count) {
    for (size_t i = 0; i < strmap_len(&index_files); ++i) perl_lsp_file_free(strmap_value_at(&index_files, i));
    strmap_free(&index_files);
    strmap_init(&index_files, sizeof(PerlLspFile));
    StrList files = workspace_files(roots, count);
    StrMap seen_real;
    strmap_init(&seen_real, sizeof(bool));
    TSParser *parser = parser_new();
    for (size_t i = 0; i < files.len; ++i) {
        PerlLspFile file = {0};
        file.path = lsp_workspace_normalize_path(str_view(&files.items[i]));
        file.real = lsp_workspace_real_path(str_view(&file.path));
        bool unseen = false;
        if (!strmap_has(&index_files, str_view(&file.path))) {
            strmap_put(&seen_real, str_view(&file.real), &unseen);
        }
        if (unseen && load_file(parser, &file.path, &file.symbols)) {
            put_file(file);
        } else {
            perl_lsp_file_free(&file);
        }
    }
    ts_parser_delete(parser);
    strmap_free(&seen_real);
    strlist_free(&files);
    update_order();
}

void perl_lsp_workspace_index_file(StrView path) {
    PerlLspFile file = {.path = lsp_workspace_normalize_path(path)};
    TSParser *parser = parser_new();
    const bool loaded = load_file(parser, &file.path, &file.symbols);
    ts_parser_delete(parser);
    if (!loaded) {
        perl_lsp_file_free(&file);
        return;
    }
    file.real = lsp_workspace_real_path(str_view(&file.path));
    if (!index_files.core.value_size) strmap_init(&index_files, sizeof(PerlLspFile));
    for (size_t i = strmap_len(&index_files); i-- > 0;) {
        const PerlLspFile *entry = perl_lsp_workspace_file_at(i);
        if (sv_eq(str_view(&entry->real), str_view(&file.real))) {
            str_free(&file.path);
            file.path = str_from(str_view(&entry->path));
            break;
        }
    }
    put_file(file);
    update_order();
}

size_t perl_lsp_workspace_declaration_count(void) {
    size_t count = 0;
    for (size_t i = 0; i < strmap_len(&index_files); ++i) {
        const PerlLspFile *file = strmap_value_at(&index_files, i);
        count += file->symbols.declarations.len;
    }
    return count;
}

size_t perl_lsp_workspace_file_count(void) {
    return strmap_len(&index_files);
}

const PerlLspFile *perl_lsp_workspace_file_at(size_t index) {
    return strmap_value_at(&index_files, index_order[index]);
}

static const PerlDecl *ref_decl(PerlLspDeclRef ref) {
    return &ref.file->symbols.declarations.items[ref.index];
}

PerlLspDeclRefs perl_lsp_lookup(const PerlLspFile *const *files, size_t count, PerlDeclMap map, StrView name) {
    PerlLspDeclRefs refs = ARRAY_INIT;
    for (size_t i = 0; i < count; ++i) {
        const PerlDeclIndices *indices = perl_lsp_declaration_lookup(&files[i]->symbols, map, name);
        if (!indices) continue;
        for (size_t j = 0; j < indices->len; ++j) {
            array_push(&refs, ((PerlLspDeclRef){files[i], indices->items[j]}));
        }
    }
    return refs;
}

static bool contains(const StrList *list, StrView word) {
    for (size_t i = 0; i < list->len; ++i) {
        if (sv_eq(str_view(&list->items[i]), word)) return true;
    }
    return false;
}

StrList perl_lsp_bases(const PerlLspFile *const *files, size_t count, StrView package) {
    StrList out = {0};
    PerlLspDeclRefs packages = perl_lsp_lookup(files, count, PERL_DECL_BY_PACKAGE, package);
    for (size_t i = 0; i < packages.len; ++i) {
        const StrList *bases = &ref_decl(packages.items[i])->bases;
        for (size_t j = 0; j < bases->len; ++j) {
            const StrView base = str_view(&bases->items[j]);
            if (!contains(&out, base)) strlist_push(&out, base);
        }
    }
    array_free(&packages);
    return out;
}

PerlLspDeclRefs perl_lsp_members(const PerlLspFile *const *files, size_t count, StrView package, const StrView *name) {
    PerlLspDeclRefs found = ARRAY_INIT;
    StrList queue = {0};
    StrMap visited, seen_names;
    strmap_init(&visited, sizeof(bool));
    strmap_init(&seen_names, sizeof(bool));
    strlist_push(&queue, package);
    for (size_t i = 0; i < queue.len && strmap_len(&visited) < 24; ++i) {
        const StrView current = str_view(&queue.items[i]);
        bool added = false;
        strmap_put(&visited, current, &added);
        if (!added) continue;
        PerlLspDeclRefs members = perl_lsp_lookup(files, count, PERL_DECL_BY_CONTAINER, current);
        for (size_t j = 0; j < members.len; ++j) {
            const StrView member = str_view(&ref_decl(members.items[j])->name);
            if (name) added = sv_eq(member, *name);
            else strmap_put(&seen_names, member, &added);
            if (added) array_push(&found, members.items[j]);
        }
        array_free(&members);
        if (name && found.len) break;
        StrList bases = perl_lsp_bases(files, count, current);
        for (size_t j = 0; j < bases.len; ++j) strlist_push(&queue, str_view(&bases.items[j]));
        strlist_free(&bases);
    }
    strlist_free(&queue);
    strmap_free(&visited);
    strmap_free(&seen_names);
    return found;
}

static size_t last_separator(StrView name) {
    size_t separator = SV_NPOS;
    for (size_t pos = sv_find(name, SV_LIT("::"), 0); pos != SV_NPOS;
         pos = sv_find(name, SV_LIT("::"), pos + 1)) {
        separator = pos;
    }
    return separator;
}

typedef enum {
    FUNCTION_CURRENT_PACKAGE,
    FUNCTION_CURRENT_DOCUMENT,
    FUNCTION_IMPORTED,
    FUNCTION_FALLBACK,
    FUNCTION_RANK_COUNT,
} FunctionRank;

static FunctionRank function_rank(PerlLspDeclRef ref, const PerlLspFile *document, StrView package) {
    const StrView container = str_view(&ref_decl(ref)->container);
    if (sv_eq(container, package)) return FUNCTION_CURRENT_PACKAGE;
    if (ref.file == document) return FUNCTION_CURRENT_DOCUMENT;
    if (document && contains(&document->symbols.uses, container)) return FUNCTION_IMPORTED;
    return FUNCTION_FALLBACK;
}

PerlLspDeclRefs perl_lsp_functions(const PerlLspFile *const *files, size_t count, const PerlLspFile *document,
                                   StrView package, StrView name) {
    if (sv_starts_with(name, SV_LIT("&"))) name = sv_tail(name, 1);
    const size_t separator = last_separator(name);
    if (separator != SV_NPOS) {
        PerlLspDeclRefs refs = perl_lsp_lookup(files, count, PERL_DECL_BY_CONTAINER, sv_sub(name, 0, separator));
        const StrView member = sv_tail(name, separator + 2);
        size_t kept = 0;
        for (size_t i = 0; i < refs.len; ++i) {
            if (sv_eq(str_view(&ref_decl(refs.items[i])->name), member)) refs.items[kept++] = refs.items[i];
        }
        refs.len = kept;
        return refs;
    }
    PerlLspDeclRefs all = perl_lsp_lookup(files, count, PERL_DECL_BY_NAME, name);
    PerlLspDeclRefs ranked[FUNCTION_RANK_COUNT] = {0};
    for (size_t i = 0; i < all.len; ++i) {
        const PerlLspDeclRef ref = all.items[i];
        if (ref_decl(ref)->kind != PERL_DECL_PACKAGE) {
            const FunctionRank rank = function_rank(ref, document, package);
            array_push(&ranked[rank], ref);
        }
    }
    all.len = 0;
    for (size_t rank = 0; rank < FUNCTION_FALLBACK; ++rank) {
        for (size_t i = 0; i < ranked[rank].len; ++i) array_push(&all, ranked[rank].items[i]);
        array_free(&ranked[rank]);
    }
    if (!all.len) {
        array_free(&all);
        return ranked[FUNCTION_FALLBACK];
    }
    array_free(&ranked[FUNCTION_FALLBACK]);
    return all;
}
