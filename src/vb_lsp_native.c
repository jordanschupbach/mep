#include "vb_lsp_native.h"

#include <stdlib.h>

#include "base/mem.h"
#include "lsp_workspace_files.h"
#include "vb_lsp_workspace.h"

const TSLanguage *tree_sitter_vb(void);

static TSParser *new_parser(void) {
    TSParser *parser = ts_parser_new();
    if (!parser) abort();
    ts_parser_set_language(parser, tree_sitter_vb());
    return parser;
}

VbNativeDocument *vb_lsp_analyze(const StrView *lines, size_t count, StrView path) {
    VbNativeDocument *doc = xcalloc(1, sizeof(*doc));
    TSParser *parser = new_parser();
    doc->source = vb_lsp_source_create(parser, lines, count);
    ts_parser_delete(parser);
    doc->path = lsp_workspace_normalize_path(path);
    doc->file = vb_lookup_file_create(doc->source);
    if (vb_lsp_source_tree(doc->source)) doc->file.path = str_from(str_view(&doc->path));
    return doc;
}

void vb_lsp_document_free(VbNativeDocument *doc) {
    if (!doc) return;
    vb_lookup_file_free(&doc->file);
    vb_lsp_source_free(doc->source);
    str_free(&doc->path);
    free(doc);
}

static StrMap index_files;
static bool index_initialized;
static size_t *index_order;

static void clear_index(void) {
    free(index_order);
    index_order = NULL;
    for (size_t i = 0; i < strmap_len(&index_files); i++)
        vb_lookup_file_free(strmap_value_at(&index_files, i));
    strmap_free(&index_files);
}

static void ensure_index(void) {
    if (index_initialized) return;
    strmap_init(&index_files, sizeof(VbLookupFile));
    index_initialized = true;
    atexit(clear_index);
}

static void index_file(TSParser *parser, const Str *path) {
    VbLspSource *source = vb_lsp_source_read(parser, str_cstr(path));
    if (!source) return;
    if (vb_lsp_source_tree(source)) {
        VbLookupFile file = vb_lookup_file_create(source);
        file.path = str_from(str_view(path));
        bool added;
        VbLookupFile *slot = strmap_put(&index_files, str_view(path), &added);
        if (added) {
            free(index_order);
            index_order = NULL;
        } else {
            vb_lookup_file_free(slot);
        }
        *slot = file;
    }
    vb_lsp_source_free(source);
}

void vb_lsp_set_workspace(const StrView *roots, size_t count) {
    ensure_index();
    clear_index();
    strmap_init(&index_files, sizeof(VbLookupFile));
    StrList files = vb_lsp_workspace_files(roots, count, getenv("MEP_VB_PATH"));
    if (files.len) {
        TSParser *parser = new_parser();
        for (size_t i = 0; i < files.len; i++) {
            Str path = lsp_workspace_normalize_path(str_view(&files.items[i]));
            if (!strmap_has(&index_files, str_view(&path))) index_file(parser, &path);
            str_free(&path);
        }
        ts_parser_delete(parser);
    }
    strlist_free(&files);
    if (strmap_len(&index_files)) index_order = strmap_sorted_order(&index_files);
}

void vb_lsp_index_file(StrView spelling) {
    ensure_index();
    TSParser *parser = new_parser();
    Str path = lsp_workspace_normalize_path(spelling);
    index_file(parser, &path);
    str_free(&path);
    ts_parser_delete(parser);
    if (!index_order && strmap_len(&index_files)) index_order = strmap_sorted_order(&index_files);
}

size_t vb_lsp_index_size(void) {
    size_t count = 0;
    for (size_t i = 0; i < strmap_len(&index_files); i++) {
        const VbLookupFile *file = strmap_value_at(&index_files, i);
        count += file->declarations.len;
    }
    return count;
}

VbNativeFiles vb_lsp_files(const VbNativeDocument *doc) {
    VbNativeFiles out = ARRAY_INIT;
    if (doc) array_push(&out, &doc->file);
    size_t count = strmap_len(&index_files);
    for (size_t i = 0; i < count; i++) {
        const VbLookupFile *file = strmap_value_at(&index_files, index_order[i]);
        if (doc && doc->path.len && sv_eq(str_view(&doc->path), str_view(&file->path))) continue;
        array_push(&out, file);
    }
    return out;
}
