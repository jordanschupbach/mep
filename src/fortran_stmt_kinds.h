#ifndef MEP_FORTRAN_STMT_KINDS_H
#define MEP_FORTRAN_STMT_KINDS_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum FortranStmtKind {
#define FORTRAN_STMT(kind, name, end_word, unit) FORTRAN_STMT_##kind,
#include "fortran_stmt_kinds.def"
#undef FORTRAN_STMT
    FORTRAN_STMT_KIND_COUNT
} FortranStmtKind;

enum FortranDeclAttr {
    FORTRAN_ATTR_PARAMETER = 1u << 0,
    FORTRAN_ATTR_ALLOCATABLE = 1u << 1,
    FORTRAN_ATTR_POINTER = 1u << 2,
    FORTRAN_ATTR_TARGET = 1u << 3,
    FORTRAN_ATTR_DIMENSION = 1u << 4,
    FORTRAN_ATTR_INTENT_IN = 1u << 5,
    FORTRAN_ATTR_INTENT_OUT = 1u << 6,
    FORTRAN_ATTR_OPTIONAL = 1u << 7,
    FORTRAN_ATTR_SAVE = 1u << 8,
    FORTRAN_ATTR_EXTERNAL = 1u << 9,
    FORTRAN_ATTR_INTRINSIC = 1u << 10,
    FORTRAN_ATTR_PUBLIC = 1u << 11,
    FORTRAN_ATTR_PRIVATE = 1u << 12,
    FORTRAN_ATTR_VALUE = 1u << 13,
    FORTRAN_ATTR_VOLATILE = 1u << 14,
    FORTRAN_ATTR_PROTECTED = 1u << 15,
    FORTRAN_ATTR_BIND = 1u << 16,
    FORTRAN_ATTR_CONTIGUOUS = 1u << 17,
    FORTRAN_ATTR_ASYNCHRONOUS = 1u << 18,
    FORTRAN_ATTR_CODIMENSION = 1u << 19,
};

bool fortran_stmt_is_unit(FortranStmtKind kind);
const char *fortran_stmt_name(FortranStmtKind kind);
const char *fortran_stmt_end_word(FortranStmtKind kind);
const char *fortran_stmt_end_name(FortranStmtKind kind);

#ifdef __cplusplus
}
#endif

#endif
