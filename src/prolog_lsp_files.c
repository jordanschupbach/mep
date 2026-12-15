#include "prolog_lsp_files.h"

#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/mem.h"
#include "pl_dialect.h"
#include "prolog_lsp_source.h"
#include "prolog_lsp_workspace.h"

static StrMap index_files, library_files;
static size_t *index_order;

PrologFile *prolog_lsp_file_new(StrView path, StrView real, StrView text, const TSTree *tree) {
    PrologFile *file = xcalloc(1, sizeof(*file));
    file->path = str_from(path);
    file->real = str_from(real);
    TSTree *parsed = tree ? NULL : prolog_lsp_parse(text);
    prolog_lsp_extract_declarations(text, tree ? tree : parsed, &file->native);
    if (parsed) ts_tree_delete(parsed);
    return file;
}

void prolog_lsp_file_free(PrologFile *file) {
    if (!file) return;
    prolog_lsp_declarations_free(&file->native);
    str_free(&file->path);
    str_free(&file->real);
    free(file);
}

static PrologFile *read_file(StrView path, StrView real) {
    Str text = {0}, input = str_from(path);
    PrologFile *file = NULL;
    if (fs_read_file(str_cstr(&input), &text) &&
        (!sv_ends_with(path, SV_LIT(".pl")) || !strcmp(pl_dialect(str_view(&text)), "prolog"))) {
        file = prolog_lsp_file_new(path, real, str_view(&text), NULL);
    }
    str_free(&input);
    str_free(&text);
    return file;
}

const PrologFile *prolog_lsp_library_file(StrView path) {
    if (!library_files.core.value_size) strmap_init(&library_files, sizeof(PrologFile *));
    bool added;
    PrologFile **slot = strmap_put(&library_files, path, &added);
    if (added) {
        Str real = lsp_workspace_real_path(path);
        *slot = read_file(path, str_view(&real));
        str_free(&real);
    }
    return *slot;
}

const PrologFile *prolog_lsp_index_find(StrView path) {
    PrologFile *const *entry = strmap_get(&index_files, path);
    return entry ? *entry : NULL;
}

static const PrologFile *file_at(size_t index) {
    PrologFile *const *entry = strmap_value_at(&index_files, index_order[index]);
    return *entry;
}

PrologFiles prolog_lsp_index_files(const PrologFile *document) {
    PrologFiles files = ARRAY_INIT;
    array_reserve(&files, strmap_len(&index_files) + (document != NULL));
    if (document) array_push(&files, document);
    for (size_t i = 0; i < strmap_len(&index_files); ++i) {
        const PrologFile *file = file_at(i);
        if (document && document->real.len && sv_eq(str_view(&document->real), str_view(&file->real))) continue;
        array_push(&files, file);
    }
    return files;
}

void prolog_lsp_index_files_free(PrologFiles *files) { array_free(files); }

static void order_files(void) {
    free(index_order);
    index_order = strmap_sorted_order(&index_files);
}

void prolog_lsp_set_workspace(const StrView *roots, size_t count) {
    for (size_t i = 0; i < strmap_len(&index_files); ++i) {
        PrologFile **entry = strmap_value_at(&index_files, i);
        prolog_lsp_file_free(*entry);
    }
    strmap_free(&index_files);
    strmap_init(&index_files, sizeof(PrologFile *));
    PrologWorkspacePaths paths = prolog_lsp_workspace_paths(roots, count);
    for (size_t i = 0; i < paths.len; ++i) {
        const StrView path = str_view(&paths.items[i].path);
        if (strmap_has(&index_files, path)) continue;
        PrologFile *file = read_file(path, str_view(&paths.items[i].real));
        if (!file) continue;
        PrologFile **slot = strmap_put(&index_files, path, NULL);
        *slot = file;
    }
    prolog_lsp_workspace_paths_free(&paths);
    order_files();
}

void prolog_lsp_index_file(StrView input) {
    Str path = lsp_workspace_normalize_path(input);
    Str real = lsp_workspace_real_path(str_view(&path));
    PrologFile *file = read_file(str_view(&path), str_view(&real));
    str_free(&path);
    str_free(&real);
    if (!file) return;
    if (!index_files.core.value_size) strmap_init(&index_files, sizeof(PrologFile *));
    for (size_t i = 0; i < strmap_len(&index_files); ++i) {
        const PrologFile *old = file_at(i);
        if (sv_eq(str_view(&old->real), str_view(&file->real))) str_set(&file->path, str_view(&old->path));
    }
    bool added;
    PrologFile **slot = strmap_put(&index_files, str_view(&file->path), &added);
    if (!added) prolog_lsp_file_free(*slot);
    *slot = file;
    if (added) order_files();
}

size_t prolog_lsp_index_size(void) {
    size_t count = 0;
    for (size_t i = 0; i < strmap_len(&index_files); ++i) count += file_at(i)->native.predicates.len;
    return count;
}
