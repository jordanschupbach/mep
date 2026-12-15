#ifndef MEP_FORTRAN_PARSE_EXPR_H
#define MEP_FORTRAN_PARSE_EXPR_H

#include "fortran_parse_assembly.h"
#include "fortran_parse_tokens.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranExprToken {
    FortranTokenKind kind;
    StrView text, lower;
    FortranSourcePos pos, end;
} FortranExprToken;

typedef struct FortranExprTokens {
    const void *context;
    size_t count;
    FortranExprToken (*get)(const void *context, size_t index);
} FortranExprTokens;

typedef enum FortranRefContext {
    FORTRAN_REF_READ, FORTRAN_REF_WRITE, FORTRAN_REF_CALL, FORTRAN_REF_KEYWORD,
    FORTRAN_REF_COMPONENT, FORTRAN_REF_TYPE, FORTRAN_REF_LABEL, FORTRAN_REF_MODULE,
    FORTRAN_REF_CONSTRUCT, FORTRAN_REF_GENERIC
} FortranRefContext;

typedef struct FortranExprRef {
    StrView name;
    FortranSourcePos pos, end;
    FortranRefContext context;
    int base;
    bool has_args;
} FortranExprRef;

typedef struct FortranExprSink {
    void *context;
    int (*add_ref)(void *context, const FortranExprRef *ref);
    void (*set_args)(void *context, int ref, int count);
    void (*depth_error)(void *context, size_t index);
} FortranExprSink;

Str fortran_expr_text(FortranExprTokens tokens, size_t start, size_t end);
size_t fortran_expr_close(FortranExprTokens tokens, size_t start);
size_t fortran_expr_find_top(FortranExprTokens tokens, size_t start, size_t end, const char *op);
size_t fortran_expr_keyword_pair(FortranExprTokens tokens, size_t start, const char *first, const char *second);
size_t fortran_expr_type_spec(FortranExprTokens tokens, size_t start);
bool fortran_expr_scan(FortranExprTokens tokens, size_t start, size_t end, FortranRefContext first,
                       size_t max_depth, const FortranExprSink *sink);

#ifdef __cplusplus
}
#endif

#endif
