#ifndef MEP_FORTRAN_LSP_DOC_H
#define MEP_FORTRAN_LSP_DOC_H

#include "base/array.h"
#include "base/str.h"
#include "fortran_lsp_members.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranDocParam {
    Str name, text;
} FortranDocParam;

typedef struct FortranDoc {
    Str body, returns;
    ARRAY(FortranDocParam) params;
} FortranDoc;

typedef struct FortranDocSource {
    const void *context;
    int line_count;
    StrView (*line)(const void *ctx, int index);
    bool (*trailing)(const void *ctx, int index, StrView *text);
} FortranDocSource;

FortranDoc fortran_doc_read(const FortranDocSource *source, int first, int last, int own);
void fortran_doc_free(FortranDoc *doc);

typedef struct FortranDocSymbol {
    FortranSymbolKind kind;
    StrView name, spelling, target;
    int owner;
    const StrList *specifics, *dummies;
    bool generic_binding;
} FortranDocSymbol;

typedef struct FortranTargetDocOps {
    const FortranMembersOps *members;
    FortranDocSymbol (*symbol)(FortranLookupTarget target);
    Str (*body)(FortranLookupTarget target, bool *has_params);
    Str (*arguments)(FortranLookupTarget proc, FortranLookupTarget binding, bool use_binding_docs);
    Str (*dummy_fallback)(FortranLookupTarget target);
} FortranTargetDocOps;

Str fortran_target_docs(const FortranTargetDocOps *ops, FortranLookupTarget target, bool list_specifics);

#ifdef __cplusplus
}
#endif
#endif
