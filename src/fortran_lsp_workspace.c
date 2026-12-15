#include "fortran_lsp_workspace.h"

#include "base/mem.h"
#include "fortran_parse_tokens.h"

struct FortranWorkspaceDocument {
    FortranLspDocument *document;
    size_t refs;
};

const FortranLspDocument *fortran_workspace_document(const FortranWorkspaceDocument *handle) {
    return handle->document;
}

static FortranWorkspaceDocument *retain(FortranWorkspaceDocument *handle) {
    handle->refs++;
    return handle;
}

void fortran_workspace_release(FortranWorkspaceDocument *handle) {
    if (!handle || --handle->refs) return;
    fortran_lsp_document_free(handle->document);
    free(handle);
}

static void release_handle(void *handle) { fortran_workspace_release(handle); }

typedef struct WorkspaceSource {
    FortranIndex *index;
    StrView path;
} WorkspaceSource;

static FortranDocumentImport import_module(void *data, StrView name) {
    WorkspaceSource *source = data;
    FortranWorkspaceDocument *handle = fortran_workspace_find(source->index, name, source->path);
    if (!handle) return (FortranDocumentImport){0};
    return (FortranDocumentImport){handle->document, handle, release_handle};
}

static StrList module_names(void *data) {
    WorkspaceSource *source = data;
    return fortran_index_names(source->index, source->path);
}

FortranWorkspaceDocument *fortran_workspace_analyze(FortranIndex *index, const StrList *lines, StrView path) {
    WorkspaceSource source = {index, path};
    FortranDocumentProvider provider = {&source, import_module, module_names};
    FortranWorkspaceDocument *handle = xmalloc(sizeof(*handle));
    *handle = (FortranWorkspaceDocument){fortran_lsp_analyze(lines, path, &provider), 1};
    return handle;
}

FortranWorkspaceDocument *fortran_workspace_find(FortranIndex *index, StrView module, StrView from_path) {
    FortranWorkspaceDocument *handle = fortran_index_find(index, module, from_path);
    return handle ? retain(handle) : NULL;
}

void fortran_workspace_open(FortranIndex *index, StrView path, FortranWorkspaceDocument *document) {
    fortran_index_set_open(index, path, retain(document));
}

static StrList document_modules(const void *handle) {
    const FortranLspDocument *doc = fortran_workspace_document(handle);
    const FortranNameIndex *modules = &doc->scopes.modules;
    StrList names = {0};
    for (size_t i = 0; i < strmap_len(&modules->entries); i++) {
        int id;
        strlist_push(&names, fortran_name_index_at(modules, i, &id));
    }
    return names;
}

static void *analyze_bytes(FortranIndex *index, void *context, StrView path, StrView bytes) {
    (void)context;
    Str decoded = fortran_decode_source(bytes);
    StrList lines = fortran_source_lines(str_view(&decoded));
    str_free(&decoded);
    FortranWorkspaceDocument *doc = fortran_workspace_analyze(index, &lines, path);
    strlist_free(&lines);
    return doc;
}

static const void *document_identity(const void *handle) { return fortran_workspace_document(handle); }
static StrView document_path(const void *doc) { return fortran_lsp_document_path(doc); }

static bool visit_imports(const void *data, FortranVisitImport visit, void *context) {
    const FortranLspDocument *doc = data;
    for (size_t i = 0; i < strmap_len(&doc->imports); i++) {
        StrView name;
        const FortranDocumentImport *imported = fortran_lsp_import_at(doc, i, &name);
        if (visit(context, name, imported->document)) return true;
    }
    return false;
}

FortranIndex *fortran_workspace_new(void) {
    static const FortranIndexOps ops = {
        document_modules, analyze_bytes, release_handle, document_identity, document_path, visit_imports,
    };
    return fortran_index_new(&ops, NULL);
}
