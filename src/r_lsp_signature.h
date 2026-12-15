#ifndef MEP_R_LSP_SIGNATURE_H
#define MEP_R_LSP_SIGNATURE_H

#include "r_lsp_parse_native.h"
#include "r_lsp_vocab.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str label, documentation;
    StrList params;
    int active_param;
} RSignature;

StrView r_lsp_first_line(const StrView *lines, size_t count, RLexRange range);
Str r_lsp_ellipsize(StrView text, size_t width);
Str r_lsp_builtin_signature(const RLspFunctionEntry *entry);
Str r_lsp_local_signature_label(const RAst *ast, const StrView *lines, size_t count,
                                StrView name, const RAstNode *function);
Str r_lsp_roxygen_title(const RAst *ast, int line);
RSignature r_lsp_signature(const StrView *lines, size_t count, int line, int col);
void r_lsp_signature_free(RSignature *signature);

#ifdef __cplusplus
}
#endif
#endif
