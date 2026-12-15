#ifndef MEP_FORTRAN_LSP_MEMBERS_H
#define MEP_FORTRAN_LSP_MEMBERS_H

#include "fortran_lsp_decl.h"
#include "fortran_lsp_lookup.h"
#include "fortran_lsp_resolve.h"
#include "fortran_lsp_refs.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranMemberSymbol {
    FortranSymbolKind kind;
    StrView name, type, extends, result;
    int scope, owner, unit;
} FortranMemberSymbol;

typedef struct FortranMembersOps {
    const FortranLookupOps *lookup;
    FortranMemberSymbol (*symbol)(const void *doc, int index);
    int (*local_type)(const void *doc, StrView name);
    FortranLookupTarget (*imported_type)(const void *doc, StrView name);
    FortranResolveComponents (*components)(const void *doc, int index);
} FortranMembersOps;

typedef void (*FortranMemberEmit)(void *ctx, FortranLookupTarget target);

int fortran_member_scope(const FortranMembersOps *ops, FortranLookupTarget target);
FortranLookupTarget fortran_type_of(const FortranMembersOps *ops, FortranLookupTarget target);
FortranLookupTarget fortran_member_of(const FortranMembersOps *ops, FortranLookupTarget type, StrView name);
void fortran_type_members(const FortranMembersOps *ops, FortranLookupTarget type, FortranMemberEmit emit, void *ctx);
void fortran_constructor_members(const FortranMembersOps *ops, FortranLookupTarget type, FortranMemberEmit emit, void *ctx);
FortranLookupTarget fortran_resolve_member_chain(const FortranMembersOps *ops, const void *doc, int scope,
                                                 const StrList *chain);

FortranLookupTarget fortran_target_at(const FortranMembersOps *ops, const FortranRefSource *refs, int scope,
                                      StrView line, int row, int col, FortranRefSpan *span);
typedef struct FortranCallableSymbol {
    StrView spelling, target;
    const StrList *specifics;
    bool generic_binding;
} FortranCallableSymbol;

typedef enum FortranOverloadNote {
    FORTRAN_OVERLOAD_NONE, FORTRAN_OVERLOAD_SPECIFIC, FORTRAN_OVERLOAD_BINDING
} FortranOverloadNote;

typedef struct FortranOverloadOps {
    FortranCallableSymbol (*callable)(FortranLookupTarget target);
    void (*procedure)(void *ctx, FortranLookupTarget proc, FortranLookupTarget binding, StrView name,
                      FortranOverloadNote note, bool summarize);
    void (*constructor)(void *ctx, FortranLookupTarget type, StrView name);
} FortranOverloadOps;

void fortran_overloads(const FortranMembersOps *members, const FortranOverloadOps *ops,
                       FortranLookupTarget target, FortranLookupTarget via, StrView called, void *ctx);

#ifdef __cplusplus
}
#endif
#endif
