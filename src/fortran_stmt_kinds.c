#include "fortran_stmt_kinds.h"

typedef struct StmtInfo {
    const char *name;
    const char *end_word;
    const char *end_name;
    bool unit;
} StmtInfo;

static const StmtInfo stmt_info[] = {
#define FORTRAN_STMT(kind, name, end_word, unit) [FORTRAN_STMT_##kind] = {name, end_word, "END " name, unit},
#include "fortran_stmt_kinds.def"
#undef FORTRAN_STMT
};

static const StmtInfo *info(FortranStmtKind kind) {
    return &stmt_info[(unsigned)kind < FORTRAN_STMT_KIND_COUNT ? kind : FORTRAN_STMT_Unknown];
}

bool fortran_stmt_is_unit(FortranStmtKind kind) {
    return info(kind)->unit;
}

const char *fortran_stmt_name(FortranStmtKind kind) {
    return info(kind)->name;
}

const char *fortran_stmt_end_word(FortranStmtKind kind) {
    return info(kind)->end_word;
}

const char *fortran_stmt_end_name(FortranStmtKind kind) {
    return info(kind)->end_name;
}
