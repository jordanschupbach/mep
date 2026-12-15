#ifndef MEP_PERL_LSP_WORKSPACE_H
#define MEP_PERL_LSP_WORKSPACE_H

#include "perl_lsp_declaration.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str path, real;
    PerlDecls symbols;
} PerlLspFile;

typedef struct {
    const PerlLspFile *file;
    int index;
} PerlLspDeclRef;

typedef ARRAY(PerlLspDeclRef) PerlLspDeclRefs;

PerlLspDeclRefs perl_lsp_lookup(const PerlLspFile *const *files, size_t count, PerlDeclMap map, StrView name);
StrList perl_lsp_bases(const PerlLspFile *const *files, size_t count, StrView package);
/* Pass NULL for name to enumerate the first member of each name. */
PerlLspDeclRefs perl_lsp_members(const PerlLspFile *const *files, size_t count, StrView package, const StrView *name);
PerlLspDeclRefs perl_lsp_functions(const PerlLspFile *const *files, size_t count, const PerlLspFile *document,
                                   StrView package, StrView name);

TSTree *perl_lsp_parse(StrView source);
PerlLspFile perl_lsp_file_declarations(StrView path, StrView source, const TSTree *tree);
void perl_lsp_file_free(PerlLspFile *file);

void perl_lsp_workspace_set(const StrView *roots, size_t count);
void perl_lsp_workspace_index_file(StrView path);
size_t perl_lsp_workspace_declaration_count(void);
size_t perl_lsp_workspace_file_count(void);
const PerlLspFile *perl_lsp_workspace_file_at(size_t index);

#ifdef __cplusplus
}
#endif
#endif
