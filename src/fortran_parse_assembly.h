#ifndef MEP_FORTRAN_PARSE_ASSEMBLY_H
#define MEP_FORTRAN_PARSE_ASSEMBLY_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranSourcePos { int line, col; } FortranSourcePos;
typedef ARRAY(FortranSourcePos) FortranSourcePositions;

typedef struct FortranRawStatement {
    Str text, label;
    FortranSourcePositions positions;
    FortranSourcePos label_pos, string_pos;
    bool unterminated_string;
} FortranRawStatement;

typedef ARRAY(FortranRawStatement) FortranRawStatements;

typedef struct FortranAssemblyState {
    FortranRawStatements statements;
    FortranRawStatement current;
    char quote;
    bool continuing;
} FortranAssemblyState;

typedef enum FortranAssemblyError {
    FORTRAN_LONG_LABEL, FORTRAN_INVALID_LABEL, FORTRAN_TRUNCATED_LINE
} FortranAssemblyError;

typedef struct FortranAssemblyOps {
    void (*comment)(void *context, int line, size_t column, StrView text);
    void (*diagnostic)(void *context, FortranAssemblyError error, int line, size_t start, size_t end);
} FortranAssemblyOps;

StrView fortran_label_significant(StrView label);

void fortran_assemble_free_line(FortranAssemblyState *state, StrView text, int line, int limit,
                                const FortranAssemblyOps *ops, void *context);
void fortran_assemble_fixed_line(FortranAssemblyState *state, StrView text, int line, int limit,
                                  const FortranAssemblyOps *ops, void *context);
void fortran_assembly_end(FortranAssemblyState *state);
void fortran_assembly_free(FortranAssemblyState *state);

typedef struct FortranSourceReadOps {
    StrView (*line)(const void *context, size_t index);
    void (*directive)(void *context, StrView text, int first, int last);
    bool (*active)(const void *context);
    void (*inactive_line)(void *context, int line);
    void (*include)(void *context, int line, size_t comment_column, StrView comment);
    void (*statement_line)(void *context, StrView text, int line);
} FortranSourceReadOps;

void fortran_read_source_lines(size_t count, bool fixed, const FortranSourceReadOps *ops, void *context);

#ifdef __cplusplus
}
#endif

#endif
