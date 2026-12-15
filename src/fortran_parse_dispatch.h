#ifndef MEP_FORTRAN_PARSE_DISPATCH_H
#define MEP_FORTRAN_PARSE_DISPATCH_H

#include "fortran_parse_flow.h"
#include "fortran_parse_unit.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranDispatchSink {
    FortranFlowSink flow;
    FortranUnitSink unit;
    bool (*failed)(void *ctx);
    void (*import_entities)(void *ctx);
    void (*dedup_entities)(void *ctx);
    void (*implicit_none)(void *ctx, bool external);
    bool (*group_empty)(void *ctx);
    FortranExprTokens (*replace_tokens)(void *ctx, size_t start, size_t end,
                                        const FortranExprToken *tokens, size_t count, bool reversible);
    FortranExprTokens (*restore_tokens)(void *ctx, size_t index);
    void (*construct_prefix)(void *ctx, size_t index);
} FortranDispatchSink;

bool fortran_classify_statement(FortranExprTokens tokens, size_t start, bool fixed, bool action,
                                bool lenient, const FortranDispatchSink *sink);
bool fortran_parse_statement(FortranExprTokens tokens, size_t start, bool fixed, bool lenient,
                             const FortranDispatchSink *sink);

#ifdef __cplusplus
}
#endif
#endif
