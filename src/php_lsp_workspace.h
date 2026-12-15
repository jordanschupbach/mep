#ifndef MEP_PHP_LSP_WORKSPACE_H
#define MEP_PHP_LSP_WORKSPACE_H

#include "php_lsp_decl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str path, real;
} PhpWorkspacePath;
typedef struct {
    PhpWorkspacePath *items;
    size_t len, cap;
} PhpWorkspaceFiles;

PhpWorkspacePath php_lsp_workspace_path(StrView path);
PhpWorkspaceFiles php_lsp_workspace_files(const StrView *roots, size_t count);
void php_lsp_workspace_files_free(PhpWorkspaceFiles *files);
bool php_lsp_read_source(const char *path, Str *text);

typedef struct {
#ifdef __cplusplus
    mep_cxx::StrField path, real;
#else
    Str path, real;
#endif
    PhpDecls symbols;
} PhpIndexedFile;

typedef struct {
    const PhpIndexedFile *file;
    int index;
} PhpDeclRef;
typedef ARRAY(PhpDeclRef) PhpDeclRefs;

void php_lsp_index_set(const StrView *roots, size_t count);
void php_lsp_index_file(StrView path);
size_t php_lsp_index_file_count(void);
const PhpIndexedFile *php_lsp_index_file_at(size_t index);
size_t php_lsp_index_declaration_count(void);
void php_lsp_indexed_file_free(PhpIndexedFile *file);

PhpDeclRefs php_lsp_lookup_files(const PhpIndexedFile *const *files, size_t count, bool by_container, StrView name);
void php_lsp_refs_free(PhpDeclRefs *refs);
void php_lsp_class_named(const PhpIndexedFile *const *files, size_t count, StrView name, PhpDeclRef *result);
PhpDeclRefs php_lsp_members(const PhpIndexedFile *const *files, size_t count, PhpDeclRef base,
                             const StrView *name, bool property);

#ifdef __cplusplus
}
#endif
#endif
