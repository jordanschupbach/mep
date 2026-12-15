#ifndef MEP_FORTRAN_LSP_RESOLVE_H
#define MEP_FORTRAN_LSP_RESOLVE_H

#include "fortran_parse_expr.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranResolveScope {
    int parent;
    size_t use_count;
    StrView parent_module;
} FortranResolveScope;

typedef struct FortranResolveSymbol {
    StrView name, type, from;
    int scope;
    bool use;
} FortranResolveSymbol;

typedef struct FortranResolveStmt {
    int scope;
    size_t ref_count;
} FortranResolveStmt;

typedef struct FortranResolveRef {
    StrView name;
    FortranSourcePos pos, end;
    FortranRefContext kind;
    int base;
} FortranResolveRef;

typedef struct FortranResolveComponents {
    const int *items;
    size_t count;
} FortranResolveComponents;

typedef struct FortranResolveSource {
    void *ctx;
    size_t stmt_count;
    FortranResolveScope (*scope)(void *ctx, int index);
    StrView (*use)(void *ctx, int scope, size_t index);
    int (*name)(void *ctx, int scope, StrView name);
    int (*module)(void *ctx, StrView name);
    int (*type)(void *ctx, StrView name);
    FortranResolveSymbol (*symbol)(void *ctx, int index);
    FortranResolveComponents (*components)(void *ctx, int type);
    FortranResolveStmt (*stmt)(void *ctx, size_t index);
    FortranResolveRef (*ref)(void *ctx, size_t stmt, size_t index);
    void (*emit)(void *ctx, int stmt, const FortranResolveRef *ref, int symbol);
} FortranResolveSource;

void fortran_resolve_refs(const FortranResolveSource *source);

#ifdef __cplusplus
}
#endif
#endif
