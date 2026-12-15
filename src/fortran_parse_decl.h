#ifndef MEP_FORTRAN_PARSE_DECL_H
#define MEP_FORTRAN_PARSE_DECL_H

#include "fortran_parse_expr.h"
#include "fortran_stmt_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranDeclSink {
    void *context;
    void (*set_kind)(void *context, FortranStmtKind kind);
    void (*set_type)(void *context, StrView text);
    void (*add_attrs)(void *context, uint32_t attrs);
    void (*entity)(void *context, size_t index, bool array, bool init);
    void (*reference)(void *context, size_t index, FortranRefContext ref);
    bool (*scan)(void *context, size_t start, size_t end, FortranRefContext first);
    bool (*fail)(void *context, size_t index, const char *message);
} FortranDeclSink;

bool fortran_decl_entities(FortranExprTokens tokens, size_t start, size_t end, bool declaration,
                           const FortranDeclSink *sink);
bool fortran_decl_parse(FortranExprTokens tokens, size_t start, size_t type_len, const FortranDeclSink *sink);
bool fortran_assignment_parse(FortranExprTokens tokens, size_t start, const FortranDeclSink *sink);

#ifdef __cplusplus
}
#endif

#endif
