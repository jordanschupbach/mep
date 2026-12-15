// The tree-sitter tree supplies syntax errors. The token walk also reads
// imported headers, workspace files, and the embedded Foundation vocabulary.
#include "objc_lsp_document.h"

#include <stdatomic.h>
#include <stdlib.h>

#include "base/fs.h"
#include "base/mem.h"
#include "base/thread.h"
#include "embed/lsp/objc_foundation.h.h"
#include "m_dialect.h"

typedef struct Header {
    Str path, real;
    ObjcExtraction extraction;
    atomic_size_t references;
} Header;

typedef struct Workspace {
    ObjcWorkspaceIndex *index;
    ObjcHeaderCache *headers;
    ObjcExtraction builtin;
} Workspace;

struct ObjcLspDocument {
    Str real;
    ObjcParsedSource source;
    ObjcExtraction extraction;
    ARRAY(Header *) headers;
    ARRAY(ObjcWorkspaceDeclView) imports;
};

static Workspace workspace;

static void free_indexed_file(void *value) {
    ObjcExtraction *file = value;
    objc_extraction_free(file);
    free(file);
}

static void *read_indexed_file(StrView source, bool explicit_file, size_t *count) {
    Str filename = str_from(source);
    Str text = STR_INIT;
    bool read = fs_read_file(str_cstr(&filename), &text);
    str_free(&filename);
    StrView extension = path_extension(source);
    bool eligible = (explicit_file && sv_eq_ignore_ascii_case(extension, SV_LIT("h"))) ||
                    m_dialect_is_objc_source(extension, str_view(&text));
    ObjcExtraction *file = NULL;
    if (read && eligible) {
        file = xmalloc(sizeof *file);
        *file = objc_extract_file_text(str_view(&text));
        *count = file->declarations.len;
    }
    str_free(&text);
    return file;
}

static void release_header(void *value) {
    Header *header = value;
    if (atomic_fetch_sub_explicit(&header->references, 1, memory_order_acq_rel) != 1) return;
    objc_extraction_free(&header->extraction);
    str_free(&header->path);
    str_free(&header->real);
    free(header);
}

static void free_workspace(void) {
    objc_header_cache_free(workspace.headers);
    objc_workspace_index_free(workspace.index);
    objc_extraction_free(&workspace.builtin);
    workspace = (Workspace){0};
}

static void init_workspace(void) {
    workspace.index = objc_workspace_index_create(read_indexed_file, free_indexed_file);
    workspace.headers = objc_header_cache_create(release_header);
    workspace.builtin = objc_extract_file_text(sv_from_cstr(kEmbed_lsp_objc_foundation_h));
    atexit(free_workspace);
}

static Workspace *get_workspace(void) {
    static Once once = ONCE_INIT;
    once_run(&once, init_workspace);
    return &workspace;
}

static Str indexed_import(StrView name, void *context) {
    (void)context;
    return objc_workspace_index_find_import(get_workspace()->index, name);
}

static void *load_header(StrView path, StrView real) {
    Str filename = str_from(path);
    Str text = STR_INIT;
    if (!fs_read_file(str_cstr(&filename), &text)) {
        str_free(&text);
        str_free(&filename);
        return NULL;
    }
    Header *header = xmalloc(sizeof *header);
    header->path = filename;
    header->real = str_from(real);
    header->extraction = objc_extract_file_text(str_view(&text));
    atomic_init(&header->references, 1);
    str_free(&text);
    return header;
}

static const StrList *visit_header(void *value, void *context) {
    ObjcLspDocument *document = context;
    // The cache owns one reference and each importing document owns another.
    Header *header = value;
    atomic_fetch_add_explicit(&header->references, 1, memory_order_relaxed);
    array_push(&document->headers, header);
    ObjcWorkspaceDeclView view = {&header->extraction, str_view(&header->path), str_view(&header->real)};
    array_push(&document->imports, view);
    return &header->extraction.imports;
}

static Str companion_path(StrView path, StrView directory) {
    if (!path.len || sv_eq_ignore_ascii_case(path_extension(path), SV_LIT("h"))) return (Str){0};
    Str companion = str_from(directory);
#ifdef _WIN32
    if (directory.len && !sv_ends_with(directory, SV_LIT("\\")) && !sv_ends_with(directory, SV_LIT("/"))) {
        str_push(&companion, '\\');
    }
#else
    if (directory.len && !sv_ends_with(directory, SV_LIT("/"))) str_push(&companion, '/');
#endif
    str_append(&companion, objc_path_stem(path));
    str_append_cstr(&companion, ".h");
    return companion;
}

ObjcLspDocument *objc_document_analyze(const StrView *lines, size_t count, StrView path) {
    ObjcLspDocument *document = xcalloc(1, sizeof *document);
    document->source = objc_parse_source(lines, count);
    document->extraction = objc_extract(str_view(&document->source.text), &document->source.lex, true);

    Str filename = objc_normalize_workspace_path(path);
    if (path.len) document->real = objc_workspace_real_path(str_cstr(&filename));
    StrView directory = objc_path_parent(str_view(&filename));
    Str companion = companion_path(str_view(&filename), directory);
    const ObjcImportVisitor visitor = {indexed_import, load_header, visit_header, document};
    objc_visit_imports(get_workspace()->headers, &document->extraction.imports, directory, str_view(&document->real),
                       str_view(&companion), getenv("MEP_OBJC_PATH"), &visitor);
    str_free(&companion);
    str_free(&filename);
    return document;
}

void objc_document_free(const ObjcLspDocument *value) {
    if (!value) return;
    ObjcLspDocument *document = (ObjcLspDocument *)value;
    for (size_t i = 0; i < document->headers.len; ++i) release_header(document->headers.items[i]);
    array_free(&document->headers);
    array_free(&document->imports);
    objc_extraction_free(&document->extraction);
    objc_parsed_source_free(&document->source);
    str_free(&document->real);
    free(document);
}

ObjcQuery objc_document_query(const ObjcLspDocument *document) {
    const Workspace *ws = get_workspace();
    ObjcQuery query = {.workspace = ws->index, .builtin = &ws->builtin};
    if (document) {
        query.document = (ObjcWorkspaceDeclView){&document->extraction, {0}, str_view(&document->real)};
        query.source = &document->source;
        query.imports = document->imports.items;
        query.import_count = document->imports.len;
    }
    return query;
}

void objc_document_set_workspace(const StrView *roots, size_t count) {
    objc_workspace_index_reset(get_workspace()->index, getenv("MEP_OBJC_PATH"), roots, count);
}

void objc_document_index_file(StrView path) {
    Workspace *ws = get_workspace();
    objc_workspace_index_save(ws->index, ws->headers, path);
}

size_t objc_document_index_size(void) {
    return objc_workspace_index_size(get_workspace()->index);
}

static StrView *list_views(const StrList *list) {
    StrView *views = xcalloc(list->len, sizeof *views);
    for (size_t i = 0; i < list->len; ++i) views[i] = str_view(&list->items[i]);
    return views;
}

ObjcLspDocument *objc_document_analyze_lines(const StrList *lines, StrView path) {
    StrView *views = list_views(lines);
    ObjcLspDocument *document = objc_document_analyze(views, lines->len, path);
    free(views);
    return document;
}

void objc_document_set_workspace_paths(const StrList *roots) {
    StrView *views = list_views(roots);
    objc_document_set_workspace(views, roots->len);
    free(views);
}
