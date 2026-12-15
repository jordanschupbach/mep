#ifndef MEP_FORTRAN_PARSE_STRUCTURE_H
#define MEP_FORTRAN_PARSE_STRUCTURE_H

#include "fortran_parse_assembly.h"
#include "fortran_stmt_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranStructureToken {
    StrView text, lower;
    bool name;
} FortranStructureToken;

typedef struct FortranStructureStmt {
    FortranStmtKind kind;
    FortranSourcePos pos, end, name_pos;
    StrView name, construct, label, do_label, end_of;
    const FortranStructureToken *tokens;
    size_t token_count, first;
    const StrView *arrays;
    size_t array_count;
} FortranStructureStmt;

typedef ARRAY(int) FortranConstructIds;

typedef struct FortranConstruct {
    FortranStmtKind kind;
    int open, close, contains, parent;
    FortranConstructIds children;
} FortranConstruct;

typedef struct FortranStructure FortranStructure;
typedef void (*FortranStructureDiag)(void *ctx, FortranSourcePos pos, FortranSourcePos end, StrView message);

FortranStructure *fortran_structure_create(bool unresolved_include, FortranStructureDiag diag, void *ctx);
/* Statement names and labels borrow the source text until destruction. */
FortranStmtKind fortran_structure_step(FortranStructure *state, const FortranStructureStmt *stmt, int index,
                                       int *construct);
void fortran_structure_finish(FortranStructure *state, int count, FortranSourcePos end);
const FortranConstruct *fortran_structure_constructs(const FortranStructure *state, size_t *count);
void fortran_structure_destroy(FortranStructure *state);

#ifdef __cplusplus
}
#endif

#endif
