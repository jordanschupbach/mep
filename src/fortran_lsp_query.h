#ifndef MEP_FORTRAN_LSP_QUERY_H
#define MEP_FORTRAN_LSP_QUERY_H

#include "fortran_lsp_document.h"
#include "fortran_lsp_doc.h"
#include "fortran_lsp_render.h"
#include "fortran_lsp_members.h"
#include "fortran_lsp_outline.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranNativeHover {
    FortranRefSpan span;
    Str text;
} FortranNativeHover;

FortranNativeHover fortran_document_hover(const FortranLspDocument *doc, int line, int col);
FortranDoc fortran_document_symbol_doc(FortranLookupTarget target);
Str fortran_document_target_docs(FortranLookupTarget target, bool list_specifics);
extern const FortranRenderOps fortran_document_render_ops;

typedef struct FortranNativeCompletion {
    StrView label, detail, documentation;
    int kind, start, end;
} FortranNativeCompletion;

/* Item views are valid for the duration of the callback. */
void fortran_document_complete(const FortranLspDocument *doc, int line, int column,
                               void (*emit)(void *ctx, FortranNativeCompletion item), void *ctx);

typedef struct FortranNativeSignature {
    Str label, documentation;
    StrList params, param_docs;
} FortranNativeSignature;

typedef struct FortranNativeSignatureHelp {
    ARRAY(FortranNativeSignature) signatures;
    int active_signature, active_param;
} FortranNativeSignatureHelp;

FortranNativeSignatureHelp fortran_document_signature(const FortranLspDocument *doc, int line, int col);
void fortran_document_signature_free(FortranNativeSignatureHelp *help);

typedef struct FortranNativeLocation {
    bool found;
    FortranRefSpan span;
    StrView path;
} FortranNativeLocation;

typedef struct FortranNativeRenameTarget {
    bool found;
    FortranRefSpan span;
    StrView placeholder;
} FortranNativeRenameTarget;

extern const FortranLookupOps fortran_document_lookup_ops;
extern const FortranMembersOps fortran_document_members_ops;

int fortran_document_scope_at(const FortranLspDocument *doc, int line);
FortranLookupTarget fortran_document_target_at(const FortranLspDocument *doc, int line, int col, FortranRefSpan *span);
FortranNativeLocation fortran_document_definition(const FortranLspDocument *doc, int line, int col);
void fortran_document_references(const FortranLspDocument *doc, int line, int col, FortranRefEmit emit, void *ctx);
FortranNativeRenameTarget fortran_document_prepare_rename(const FortranLspDocument *doc, int line, int col);
bool fortran_document_rename(const FortranLspDocument *doc, int line, int col, StrView name,
                             FortranRefEmit emit, void *ctx, Str *error);

void fortran_document_outline(const FortranLspDocument *doc,
                              void (*emit)(void *ctx, const FortranOutlineSymbol *symbol), void *ctx);
void fortran_document_folds(const FortranLspDocument *doc,
                            void (*emit)(void *ctx, int start, int end, bool comment), void *ctx);

#ifdef __cplusplus
}
#endif
#endif
