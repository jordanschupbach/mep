#ifndef MEP_OBJC_LSP_WORKSPACE_H
#define MEP_OBJC_LSP_WORKSPACE_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// Returns an owned path in the spelling used by the workspace index.
typedef Str (*ObjcNormalizePath)(StrView path);

typedef struct ObjcWorkspaceFile {
    Str path, real_path;
    bool explicit_file;
} ObjcWorkspaceFile;

typedef ARRAY(ObjcWorkspaceFile) ObjcWorkspaceFiles;

// Make an absolute lexical path without resolving symlinks.
Str objc_normalize_workspace_path(StrView path);
StrView objc_path_parent(StrView path);
StrView objc_path_stem(StrView path);
StrList objc_split_path_list(const char *list);
Str objc_workspace_real_path(const char *path);
StrList objc_search_dirs(const char *path_list, ObjcNormalizePath normalize);
ObjcWorkspaceFiles objc_workspace_files(const char *path_list, const StrView *roots, size_t count,
                                       ObjcNormalizePath normalize);
void objc_workspace_files_free(ObjcWorkspaceFiles *files);

// For indexed includes, the callback returns an owned matching path or an empty string.
typedef Str (*ObjcIndexedImport)(StrView name, void *context);
Str objc_resolve_import(StrView spec, StrView importer_dir, const char *path_list,
                        ObjcNormalizePath normalize, ObjcIndexedImport indexed, void *context);

typedef struct ObjcHeaderCache ObjcHeaderCache;
ObjcHeaderCache *objc_header_cache_create(void (*destroy)(void *header));
void objc_header_cache_free(ObjcHeaderCache *cache);
void objc_header_cache_remove(ObjcHeaderCache *cache, StrView path);

typedef struct ObjcImportVisitor {
    ObjcIndexedImport indexed;
    // Load returns an owned header. Visit returns its borrowed import list.
    void *(*load)(StrView path, StrView real_path);
    const StrList *(*visit)(void *header, void *context);
    void *context;
} ObjcImportVisitor;

void objc_visit_imports(ObjcHeaderCache *cache, const StrList *imports, StrView directory,
                        StrView document_real_path, StrView companion, const char *path_list,
                        const ObjcImportVisitor *visitor);

typedef struct ObjcWorkspaceIndex ObjcWorkspaceIndex;
typedef struct ObjcWorkspaceDeclView {
    const void *declarations;
    StrView path, real_path;
} ObjcWorkspaceDeclView;

// The reader returns owned declarations from source.
typedef void *(*ObjcWorkspaceReadDecls)(StrView source, bool explicit_file, size_t *declaration_count);
ObjcWorkspaceIndex *objc_workspace_index_create(ObjcWorkspaceReadDecls read,
                                                 void (*destroy)(void *declarations));
void objc_workspace_index_free(ObjcWorkspaceIndex *index);
void objc_workspace_index_reset(ObjcWorkspaceIndex *index, const char *path_list,
                                const StrView *roots, size_t count);
void objc_workspace_index_save(ObjcWorkspaceIndex *index, ObjcHeaderCache *headers, StrView path);
size_t objc_workspace_index_size(const ObjcWorkspaceIndex *index);
Str objc_workspace_index_find_import(const ObjcWorkspaceIndex *index, StrView name);

typedef bool (*ObjcWorkspaceVisitDecls)(const void *declarations, StrView path, const void *context);
void objc_workspace_visit_declarations(const ObjcWorkspaceIndex *index, ObjcWorkspaceDeclView document,
                                       const ObjcWorkspaceDeclView *imports, size_t count,
                                       const void *builtin, ObjcWorkspaceVisitDecls visit, const void *context);

#ifdef __cplusplus
}
#endif
#endif
