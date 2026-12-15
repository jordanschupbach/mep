#ifndef MEP_PROLOG_LSP_FILES_H
#define MEP_PROLOG_LSP_FILES_H

#include "prolog_lsp_decl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PrologFile {
    Str path, real;
    PrologDeclarations native;
} PrologFile;

typedef ARRAY(const PrologFile *) PrologFiles;

PrologFile *prolog_lsp_file_new(StrView path, StrView real, StrView text, const TSTree *tree);
void prolog_lsp_file_free(PrologFile *file);
const PrologFile *prolog_lsp_library_file(StrView path);
const PrologFile *prolog_lsp_index_find(StrView path);
PrologFiles prolog_lsp_index_files(const PrologFile *document);
void prolog_lsp_index_files_free(PrologFiles *files);
void prolog_lsp_set_workspace(const StrView *roots, size_t count);
void prolog_lsp_index_file(StrView path);
size_t prolog_lsp_index_size(void);

#ifdef __cplusplus
}
#endif
#endif
