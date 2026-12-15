#ifndef MEP_FORTRAN_LSP_LOOKUP_H
#define MEP_FORTRAN_LSP_LOOKUP_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranLookupTarget { const void *doc; int symbol; } FortranLookupTarget;
typedef struct FortranLookupModule { const void *doc; int scope; } FortranLookupModule;
typedef struct FortranLookupScope {
    int parent;
    StrView parent_module;
    size_t use_count;
    bool default_private;
} FortranLookupScope;
typedef struct FortranLookupSymbol {
    int scope;
    uint32_t attrs;
    StrView name, from;
    bool use, placeholder;
} FortranLookupSymbol;
typedef struct FortranLookupUse {
    StrView module;
    const void *renamed;
    bool only;
} FortranLookupUse;

typedef void (*FortranLookupName)(void *ctx, StrView name, int symbol);
typedef void (*FortranLookupExport)(void *ctx, StrView name, FortranLookupTarget target);

typedef struct FortranLookupOps {
    size_t (*scope_count)(const void *doc);
    FortranLookupScope (*scope)(const void *doc, int index);
    FortranLookupSymbol (*symbol)(const void *doc, int index);
    int (*name)(const void *doc, int scope, StrView name);
    void (*names)(const void *doc, int scope, FortranLookupName visit, void *ctx);
    int (*module)(const void *doc, StrView name);
    const void *(*import)(const void *doc, StrView name);
    FortranLookupUse (*use)(const void *doc, int scope, size_t index);
    bool (*hidden)(const void *renamed, StrView name);
} FortranLookupOps;

FortranLookupTarget fortran_follow_use(const FortranLookupOps *ops, const void *doc, int symbol, int depth);
FortranLookupTarget fortran_lookup_in(const FortranLookupOps *ops, const void *doc, int scope, StrView name, int depth);
void fortran_module_exports(const FortranLookupOps *ops, const void *doc, StrView module, const void *hidden,
                            FortranLookupExport emit, void *ctx);

#ifdef __cplusplus
}
#endif
#endif
