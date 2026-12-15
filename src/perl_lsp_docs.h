#ifndef MEP_PERL_LSP_DOCS_H
#define MEP_PERL_LSP_DOCS_H

#include "perl_lsp_type.h"

#ifdef __cplusplus
extern "C" {
#endif

Str perl_lsp_doc_body(const PerlDecl *decl);
Str perl_lsp_doc_summary(const PerlDecl *decl);
Str perl_lsp_decl_markdown(const PerlLspFile *const *files, size_t count, const PerlDecl *decl);
Str perl_lsp_doc_for(const PerlLspTypeContext *ctx, StrView name, int last_line);

#ifdef __cplusplus
}
#endif
#endif
