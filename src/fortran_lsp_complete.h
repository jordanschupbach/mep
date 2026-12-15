#ifndef MEP_FORTRAN_LSP_COMPLETE_H
#define MEP_FORTRAN_LSP_COMPLETE_H

#include "base/str.h"
#include "fortran_lsp_members.h"
#include "fortran_lsp_name_index.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum FortranCompletionGroup {
    FORTRAN_COMPLETE_MEMBER, FORTRAN_COMPLETE_EXPORT, FORTRAN_COMPLETE_MODULE,
    FORTRAN_COMPLETE_SCOPE, FORTRAN_COMPLETE_GLOBAL, FORTRAN_COMPLETE_LOCAL_USE
} FortranCompletionGroup;

typedef enum FortranCompletionKind {
    FORTRAN_COMPLETE_FUNCTION = 3, FORTRAN_COMPLETE_VARIABLE = 6, FORTRAN_COMPLETE_MODULE_KIND = 9,
    FORTRAN_COMPLETE_KEYWORD = 14, FORTRAN_COMPLETE_CONSTANT = 21, FORTRAN_COMPLETE_STRUCT = 22
} FortranCompletionKind;

typedef struct FortranCompletionFilter FortranCompletionFilter;

typedef struct FortranCompletionSource {
    void *ctx;
    int scope;
    int (*parent)(void *ctx, int scope);
    bool (*group)(void *ctx, FortranCompletionGroup group, int index, StrView name,
                  FortranCompletionFilter *filter, int start, int end);
    void (*item)(void *ctx, StrView name, FortranCompletionKind kind, StrView detail, StrView documentation,
                 int start, int end);
} FortranCompletionSource;

typedef enum FortranCompletionPresentation {
    FORTRAN_COMPLETION_TARGET, FORTRAN_COMPLETION_SCOPE_SYMBOL, FORTRAN_COMPLETION_DETAIL_ONLY
} FortranCompletionPresentation;

typedef struct FortranCompletionLookup {
    const FortranMembersOps *members;
    const void *document;
    const FortranNameIndex *modules;
    size_t known_module_count;
    StrView (*known_module)(const void *document, size_t index);
    StrView (*spelling)(FortranLookupTarget target);
    void *ctx;
    void (*target)(void *ctx, StrView label, FortranLookupTarget target, FortranCompletionPresentation presentation,
                   FortranCompletionKind fallback, int start, int end);
    void (*item)(void *ctx, StrView label, FortranCompletionKind kind, StrView detail, StrView documentation,
                 int start, int end);
} FortranCompletionLookup;

void fortran_completion_lookup_run(StrView line, int col, int scope, const FortranCompletionLookup *lookup);

bool fortran_completion_accept(FortranCompletionFilter *filter, StrView name);
void fortran_completion_run(StrView line, int col, const FortranCompletionSource *source);

#ifdef __cplusplus
}
#endif
#endif
