#ifndef MEP_PERL_LSP_TYPE_H
#define MEP_PERL_LSP_TYPE_H

#include "perl_lsp_workspace.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const PerlLspFile *document;
    const PerlLspAssignments *assignments;
    const PerlLspFile *const *files;
    size_t file_count;
    StrView package;
} PerlLspTypeContext;

bool perl_lsp_known_package(const PerlLspFile *const *files, size_t count, StrView package);
Str perl_lsp_expression_type(const PerlLspTypeContext *context, StrView text, int line);
Str perl_lsp_variable_type(const PerlLspTypeContext *context, StrView variable, int line, int column);
Str perl_lsp_receiver_type(const PerlLspTypeContext *context, StrView text, size_t arrow, int line, bool *class_name);

#ifdef __cplusplus
}
#endif
#endif
