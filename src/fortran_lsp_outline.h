#ifndef MEP_FORTRAN_LSP_OUTLINE_H
#define MEP_FORTRAN_LSP_OUTLINE_H

#include "fortran_parse_assembly.h"
#include "fortran_stmt_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum FortranOutlineKind {
    FORTRAN_OUTLINE_MODULE = 2, FORTRAN_OUTLINE_NAMESPACE = 3, FORTRAN_OUTLINE_CLASS = 5,
    FORTRAN_OUTLINE_METHOD = 6, FORTRAN_OUTLINE_FIELD = 8, FORTRAN_OUTLINE_FUNCTION = 12,
    FORTRAN_OUTLINE_VARIABLE = 13, FORTRAN_OUTLINE_CONSTANT = 14,
} FortranOutlineKind;

typedef struct FortranOutlineConstruct {
    FortranStmtKind kind;
    int open, close, parent;
} FortranOutlineConstruct;

typedef struct FortranOutlineStmt {
    StrView name, spelling;
    FortranSourcePos pos, end, name_pos, name_end;
} FortranOutlineStmt;

typedef struct FortranOutlineSymbol {
    StrView name, detail;
    FortranOutlineKind kind;
    FortranSourcePos pos, end, sel_pos, sel_end;
    int parent;
} FortranOutlineSymbol;

typedef enum FortranOutlineEntityKind {
    FORTRAN_OUTLINE_OTHER_ENTITY, FORTRAN_OUTLINE_VARIABLE_ENTITY,
    FORTRAN_OUTLINE_PARAMETER_ENTITY, FORTRAN_OUTLINE_BINDING_ENTITY
} FortranOutlineEntityKind;

typedef struct FortranOutlineEntity {
    FortranOutlineEntityKind kind;
    StrView spelling, type;
    FortranSourcePos pos, end;
    int scope;
} FortranOutlineEntity;

typedef struct FortranOutlineScope {
    FortranStmtKind kind;
    int construct;
} FortranOutlineScope;

typedef struct FortranOutlineSource {
    const void *ctx;
    size_t construct_count, entity_count, comment_count;
    int line_count;
    FortranOutlineConstruct (*construct)(const void *ctx, size_t index);
    FortranOutlineStmt (*statement)(const void *ctx, int index);
    FortranOutlineEntity (*entity)(const void *ctx, int index);
    FortranOutlineScope (*scope)(const void *ctx, int index);
    int (*comment_line)(const void *ctx, size_t index);
} FortranOutlineSource;

typedef struct FortranOutlineMemberGroup {
    int owner;
    const int *members;
    size_t count;
} FortranOutlineMemberGroup;

void fortran_lsp_outline(const FortranOutlineSource *source, const FortranOutlineMemberGroup *groups, size_t count,
                         void (*emit)(void *ctx, const FortranOutlineSymbol *symbol), void *ctx);
void fortran_lsp_folds(const FortranOutlineSource *source,
                       void (*emit)(void *ctx, int start, int end, bool comment), void *ctx);

#ifdef __cplusplus
}
#endif
#endif
