#ifndef MEP_VB_LSP_RESOLVE_H
#define MEP_VB_LSP_RESOLVE_H

#include "vb_lsp_chain.h"
#include "vb_lsp_lookup.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VbResolveContext {
    VbLspSource *source;
    const VbLookupFile *const *files;
    size_t count;
} VbResolveContext;

typedef struct VbResolvedLocal {
    Str name, type, param_text;
    const VbLexToken *init;
    size_t init_count;
    int line, col;
    bool found, parameter;
} VbResolvedLocal;

typedef struct VbResolution {
    VbLookupRef decl, type;
    VbResolvedLocal local;
    Str type_text, namespace_name;
    bool is_static, is_ns, ok;
} VbResolution;

VbLookupRef vb_resolve_enclosing(const VbResolveContext *ctx, int line, bool method);
VbResolvedLocal vb_resolve_local(const VbResolveContext *ctx, int line, StrView name);
void vb_resolved_local_free(VbResolvedLocal *local);
VbResolution vb_resolve_chain(const VbResolveContext *ctx, int line, const VbChain *chain);
void vb_resolution_free(VbResolution *result);

typedef struct VbNativeHover {
    Str text;
    VbDeclRange range;
    bool found;
} VbNativeHover;

typedef struct VbNativeDefinition {
    VbDeclRange range;
    size_t file;
    bool found;
} VbNativeDefinition;

typedef struct VbNativeSignature {
    Str label, documentation;
    StrList params;
    int active_param;
    bool found;
} VbNativeSignature;

VbNativeSignature vb_lsp_signature(const VbResolveContext *ctx, int line, int col);
void vb_lsp_signature_free(VbNativeSignature *signature);
VbNativeHover vb_lsp_hover(const VbResolveContext *ctx, int line, int col);
VbNativeDefinition vb_lsp_definition(const VbResolveContext *ctx, int line, int col);
const char *vb_lsp_kind_word(VbDeclKind kind);

#ifdef __cplusplus
}
#endif
#endif
