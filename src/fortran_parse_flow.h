#ifndef MEP_FORTRAN_PARSE_FLOW_H
#define MEP_FORTRAN_PARSE_FLOW_H

#include "fortran_parse_decl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranFlowSink {
    FortranDeclSink stmt;
    void (*label)(void *context, size_t index);
    void (*do_label)(void *context, StrView label);
    bool (*classify_action)(void *context, size_t index, FortranStmtKind *kind);
    size_t (*reference_count)(void *context);
    FortranExprRef (*reference_at)(void *context, size_t index);
    void (*set_reference_context)(void *context, size_t index, FortranRefContext ref);
} FortranFlowSink;

bool fortran_parse_label_list(FortranExprTokens tokens, size_t start, size_t end, const FortranFlowSink *sink);
bool fortran_parse_if(FortranExprTokens tokens, size_t start, const FortranFlowSink *sink);
bool fortran_parse_do(FortranExprTokens tokens, size_t start, const FortranFlowSink *sink);
bool fortran_parse_io(FortranExprTokens tokens, size_t start, StrView keyword, const FortranFlowSink *sink);
bool fortran_parse_simple_block(FortranExprTokens tokens, size_t start, FortranStmtKind kind,
                                bool need_parens, const FortranDeclSink *sink);

#ifdef __cplusplus
}
#endif
#endif
