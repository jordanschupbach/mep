#include "php_lsp_workspace.h"

#include <stdlib.h>
#include <ctype.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/map.h"
#include "lsp_workspace_files.h"

static bool php_file(StrView name) {
    const StrView ext = path_extension(name);
    return sv_eq_cstr(ext, "php") || sv_eq_cstr(ext, "phpt") || sv_eq_cstr(ext, "inc") ||
           sv_eq_cstr(ext, "php8") || sv_eq_cstr(ext, "phtml");
}

PhpWorkspacePath php_lsp_workspace_path(StrView path) {
    PhpWorkspacePath out = {.path = lsp_workspace_normalize_path(path)};
    if (out.path.len) out.real = lsp_workspace_real_path(str_view(&out.path));
    return out;
}

PhpWorkspaceFiles php_lsp_workspace_files(const StrView *roots, size_t count) {
    static const char *const excluded[] = {
        "build", "target", "node_modules", "venv", "_deps", "__pycache__", "CMakeFiles", "result",
        "dist-newstyle", "_build", "zig-out", "zig-cache", "bin", "obj",
    };
    const LspWorkspaceScanOptions options = {
        php_file, excluded, sizeof(excluded) / sizeof(excluded[0]), INT64_C(2000000000),
    };
    StrList all_roots = lsp_workspace_split_search_path(getenv("MEP_PHP_PATH"));
    for (size_t i = 0; i < count; ++i) strlist_push(&all_roots, roots[i]);
    typedef ARRAY(StrView) Views;
    Views normalized = ARRAY_INIT;
    for (size_t i = 0; i < all_roots.len; ++i) {
        Str *root = &all_roots.items[i];
        if (!root->len) continue;
        Str path = lsp_workspace_normalize_path(str_view(root));
        str_free(root);
        *root = path;
        array_push(&normalized, str_view(root));
    }
    StrList candidates = lsp_workspace_scan_files(normalized.items, normalized.len, &options);
    array_free(&normalized);
    strlist_free(&all_roots);

    StrMap seen_real, seen_path;
    strmap_init(&seen_real, sizeof(bool));
    strmap_init(&seen_path, sizeof(bool));
    PhpWorkspaceFiles files = ARRAY_INIT;
    for (size_t i = 0; i < candidates.len; ++i) {
        PhpWorkspacePath path = php_lsp_workspace_path(str_view(&candidates.items[i]));
        bool added = false;
        if (!strmap_has(&seen_path, str_view(&path.path))) {
            strmap_put(&seen_real, str_view(&path.real), &added);
        }
        if (added) {
            strmap_put(&seen_path, str_view(&path.path), NULL);
            array_push(&files, path);
        } else {
            str_free(&path.path);
            str_free(&path.real);
        }
    }
    strmap_free(&seen_path);
    strmap_free(&seen_real);
    strlist_free(&candidates);
    return files;
}

void php_lsp_workspace_files_free(PhpWorkspaceFiles *files) {
    for (size_t i = 0; i < files->len; ++i) {
        str_free(&files->items[i].path);
        str_free(&files->items[i].real);
    }
    array_free(files);
}

bool php_lsp_read_source(const char *path, Str *text) { return fs_read_file(path, text); }

static StrMap workspace_index;
static size_t *workspace_order;

void php_lsp_indexed_file_free(PhpIndexedFile *file) {
    str_free(&file->path);
    str_free(&file->real);
    php_lsp_decls_free(&file->symbols);
}

static bool load_symbols(PhpIndexedFile *file) {
    Str text = STR_INIT;
    const bool loaded = php_lsp_read_source(str_cstr(&file->path), &text);
    if (loaded) {
        const StrView source = str_view(&text);
        PhpTokens tokens = php_lex(source, false);
        php_lsp_extract(source, &tokens, &file->symbols);
        php_tokens_free(&tokens);
    }
    str_free(&text);
    return loaded;
}

static void index_put(PhpIndexedFile file) {
    bool added = false;
    PhpIndexedFile *entry = strmap_put(&workspace_index, str_view(&file.path), &added);
    if (!added) php_lsp_indexed_file_free(entry);
    *entry = file;
}

static void update_order(void) {
    free(workspace_order);
    workspace_order = strmap_sorted_order(&workspace_index);
}

void php_lsp_index_set(const StrView *roots, size_t count) {
    for (size_t i = 0; i < strmap_len(&workspace_index); ++i) {
        php_lsp_indexed_file_free(strmap_value_at(&workspace_index, i));
    }
    strmap_free(&workspace_index);
    strmap_init(&workspace_index, sizeof(PhpIndexedFile));
    PhpWorkspaceFiles files = php_lsp_workspace_files(roots, count);
    for (size_t i = 0; i < files.len; ++i) {
        PhpIndexedFile file = {.path = files.items[i].path, .real = files.items[i].real};
        files.items[i] = (PhpWorkspacePath){0};
        if (load_symbols(&file)) index_put(file);
        else php_lsp_indexed_file_free(&file);
    }
    php_lsp_workspace_files_free(&files);
    update_order();
}

void php_lsp_index_file(StrView path) {
    const PhpWorkspacePath normalized = php_lsp_workspace_path(path);
    PhpIndexedFile file = {.path = normalized.path, .real = normalized.real};
    if (!load_symbols(&file)) {
        php_lsp_indexed_file_free(&file);
        return;
    }
    if (!workspace_index.core.value_size) strmap_init(&workspace_index, sizeof(PhpIndexedFile));
    for (size_t i = php_lsp_index_file_count(); i-- > 0;) {
        const PhpIndexedFile *entry = php_lsp_index_file_at(i);
        if (sv_eq(str_view(&entry->real), str_view(&file.real))) {
            str_set(&file.path, str_view(&entry->path));
            break;
        }
    }
    index_put(file);
    update_order();
}

size_t php_lsp_index_file_count(void) { return strmap_len(&workspace_index); }

const PhpIndexedFile *php_lsp_index_file_at(size_t index) {
    return strmap_value_at(&workspace_index, workspace_order[index]);
}

size_t php_lsp_index_declaration_count(void) {
    size_t total = 0;
    for (size_t i = 0; i < strmap_len(&workspace_index); ++i) {
        const PhpIndexedFile *entry = strmap_value_at(&workspace_index, i);
        total += entry->symbols.declarations.len;
    }
    return total;
}

static void lookup_into(PhpDeclRefs *refs, const PhpIndexedFile *const *files, size_t count,
                        bool by_container, StrView name) {
    for (size_t i = 0; i < count; ++i) {
        const PhpDeclIndices *indices = php_lsp_lookup(&files[i]->symbols, by_container, name);
        if (!indices) continue;
        for (size_t j = 0; j < indices->len; ++j) array_push(refs, ((PhpDeclRef){files[i], indices->items[j]}));
    }
}

PhpDeclRefs php_lsp_lookup_files(const PhpIndexedFile *const *files, size_t count, bool by_container, StrView name) {
    PhpDeclRefs refs = ARRAY_INIT;
    lookup_into(&refs, files, count, by_container, name);
    return refs;
}

void php_lsp_refs_free(PhpDeclRefs *refs) { array_free(refs); }

static const PhpDecl *decl_of(PhpDeclRef ref) {
    return &ref.file->symbols.declarations.items[ref.index];
}

static bool class_like(PhpDeclKind kind) {
    return kind == PHP_DECL_CLASS || kind == PHP_DECL_INTERFACE || kind == PHP_DECL_TRAIT || kind == PHP_DECL_ENUM;
}

void php_lsp_class_named(const PhpIndexedFile *const *files, size_t count, StrView name, PhpDeclRef *result) {
    *result = (PhpDeclRef){NULL, -1};
    while (name.len && name.ptr[0] == '\\') name = sv_tail(name, 1);
    if (!name.len) return;
    const size_t slash = sv_rfind_char(name, '\\');
    const StrView simple = slash == SV_NPOS ? name : sv_tail(name, slash + 1);
    for (size_t i = 0; i < count; ++i) {
        const PhpDeclIndices *indices = php_lsp_lookup(&files[i]->symbols, false, simple);
        if (!indices) continue;
        for (size_t j = 0; j < indices->len; ++j) {
            const PhpDeclRef ref = {files[i], indices->items[j]};
            const PhpDecl *decl = decl_of(ref);
            if (!class_like(decl->kind)) continue;
            if (sv_eq_ignore_ascii_case(str_view(&decl->qualified), name)) {
                *result = ref;
                return;
            }
            if (!result->file) *result = ref;
        }
    }
}

typedef struct {
    const PhpIndexedFile *const *files;
    size_t count;
    StrMap visited;
    PhpDeclRefs out;
} MemberSearch;

static void collect_members(MemberSearch *search, PhpDeclRef base, int depth) {
    if (!base.file || base.index < 0 || depth > 8) return;
    const PhpDecl *decl = decl_of(base);
    const StrView qualified = str_view(&decl->qualified);
    Str folded = str_from(qualified);
    for (size_t i = 0; i < folded.len; ++i) folded.ptr[i] = (char)tolower((unsigned char)folded.ptr[i]);
    bool added = false;
    strmap_put(&search->visited, str_view(&folded), &added);
    str_free(&folded);
    if (!added) return;
    lookup_into(&search->out, search->files, search->count, true, qualified);
    for (size_t i = 0; i < decl->bases.len; ++i) {
        PhpDeclRef parent;
        php_lsp_class_named(search->files, search->count, str_view(&decl->bases.items[i]), &parent);
        collect_members(search, parent, depth + 1);
    }
}

PhpDeclRefs php_lsp_members(const PhpIndexedFile *const *files, size_t count, PhpDeclRef base,
                             const StrView *name, bool property) {
    MemberSearch search = {.files = files, .count = count};
    strmap_init(&search.visited, sizeof(bool));
    collect_members(&search, base, 0);
    strmap_free(&search.visited);
    if (!name) return search.out;
    size_t kept = 0;
    for (size_t i = 0; i < search.out.len; ++i) {
        const PhpDeclRef ref = search.out.items[i];
        const PhpDecl *decl = decl_of(ref);
        const StrView spelling = str_view(&decl->name);
        if (property && decl->kind != PHP_DECL_PROPERTY) continue;
        const bool matches = decl->kind == PHP_DECL_METHOD ?
                             sv_eq_ignore_ascii_case(spelling, *name) : sv_eq(spelling, *name);
        if (matches) search.out.items[kept++] = ref;
    }
    search.out.len = kept;
    return search.out;
}
