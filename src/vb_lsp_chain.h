#ifndef MEP_VB_LSP_CHAIN_H
#define MEP_VB_LSP_CHAIN_H

#include "vb_format_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

bool vb_lsp_token_is_name(const VbLexToken *token);
bool vb_lsp_token_is_dot(const VbLexToken *token);
StrView vb_lsp_token_name(const VbLexToken *token);
int vb_lsp_token_at(const VbLexTokens *tokens, int col);

typedef struct VbChainSegment {
    Str name;
    bool call, is_new;
} VbChainSegment;

typedef ARRAY(VbChainSegment) VbChain;

VbChain vb_chain_backward(const VbLexToken *tokens, size_t count, int end);
VbChain vb_chain_forward(const VbLexToken *tokens, size_t count, Str *cast_type);
void vb_chain_free(VbChain *chain);

typedef struct VbLocalDecl {
    StrView name;
    Str type;
    const VbLexToken *init;
    size_t init_count;
    int col;
} VbLocalDecl;

typedef ARRAY(VbLocalDecl) VbLocalDecls;

/* Names and initializer tokens borrow the input. */
VbLocalDecls vb_local_declarations(const VbLexToken *tokens, size_t count);
void vb_local_declarations_free(VbLocalDecls *decls);

#ifdef __cplusplus
}
#endif
#endif
