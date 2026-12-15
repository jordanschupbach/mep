#ifndef MEP_PASCAL_LSP_DOCUMENT_H
#define MEP_PASCAL_LSP_DOCUMENT_H

#include "pascal_lsp_resolve.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PascalLspFile {
    PascalResolveFile view;
    Str path, real;
    PascalExtractResult extracted;
    PascalDeclIndex index;
} PascalLspFile;

typedef struct PascalLspDocument {
    Str text;
    StrView *lines;
    size_t line_count;
    PascalLexResult lex;
    PascalTokenIndices code;
    int *reverse;
    size_t *first_tokens;
    TSTree *tree;
    PascalLspFile *file;
} PascalLspDocument;

PascalLspFile *pascal_lsp_read_file(StrView path, StrView real);
void pascal_lsp_file_free(PascalLspFile *file);
const PascalLspFile *pascal_lsp_system_file(void);
PascalLspDocument *pascal_lsp_analyze(const StrView *lines, size_t count, StrView path, StrView real);
void pascal_lsp_document_free(PascalLspDocument *document);
int pascal_lsp_name_at(const PascalLspDocument *document, int line, int col);
void pascal_lsp_document_completion_cursor(const PascalLspDocument *document, int line, int col,
                                           PascalCompletionCursor *cursor, int *receiver);

#ifdef __cplusplus
}
#endif
#endif
