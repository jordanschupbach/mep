#ifndef MEP_PERL_LSP_HELP_H
#define MEP_PERL_LSP_HELP_H

#include "perl_lsp_target.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str label, documentation;
    const StrList *params;  /* Borrowed from the resolved declaration. */
    int active_param;
} PerlSignatureHelp;

PerlSignatureHelp perl_lsp_signature_at(const PerlLspTypeContext *ctx, StrView text, int line);
Str perl_lsp_hover_text(const PerlLspTypeContext *ctx, PerlLspTargetKind kind, StrView name,
                         StrView receiver, bool receiver_is_class, struct TSNode node, int line);

#ifdef __cplusplus
}
#endif
#endif
