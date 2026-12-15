#ifndef MEP_FORTRAN_LSP_REFS_H
#define MEP_FORTRAN_LSP_REFS_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranRefSpan { int line, start, end; } FortranRefSpan;

typedef struct FortranReferenceView {
    FortranRefSpan span;
    int symbol;
    StrView name;
    bool construct, module;
} FortranReferenceView;

typedef struct FortranSymbolView {
    FortranRefSpan span;
    int scope;
    StrView name;
    bool named_end, imported;
} FortranSymbolView;

typedef struct FortranRefSource {
    const void *ctx;
    size_t reference_count, symbol_count;
    FortranReferenceView (*reference)(const void *ctx, size_t index);
    FortranSymbolView (*symbol)(const void *ctx, size_t index);
    int (*lookup)(const void *ctx, int scope, StrView name);
} FortranRefSource;

typedef void (*FortranRefEmit)(void *ctx, FortranRefSpan span, bool definition);

int fortran_symbol_at(const FortranRefSource *source, int line, int col, FortranRefSpan *span);
bool fortran_prepare_rename(const FortranRefSource *source, int line, int col, FortranRefSpan *span);
void fortran_references(const FortranRefSource *source, int line, int col, FortranRefEmit emit, void *ctx);
bool fortran_rename(const FortranRefSource *source, int line, int col, StrView name,
                    FortranRefEmit emit, void *ctx, Str *error);

#ifdef __cplusplus
}
#endif
#endif
