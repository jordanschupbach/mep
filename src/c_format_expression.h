#ifndef MEP_C_FORMAT_EXPRESSION_H
#define MEP_C_FORMAT_EXPRESSION_H

#include "c_format_token_traits.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtExpressionToken {
    void *previous, *next, *matching;
    uint16_t kind;
    uint8_t type;
    unsigned newlines;
} CFmtExpressionToken;

typedef struct CFmtExpressionSink {
    CFmtExpressionToken (*describe)(const void *token);
    void (*link_operator)(void *previous, void *token);
    void (*operator_index)(void *token, unsigned index);
    void (*open_group)(void *token, CFmtPrecedence precedence);
    void (*close_group)(void *token, CFmtPrecedence precedence);
} CFmtExpressionSink;

void cfmt_annotate_expression(void *first, const CFmtExpressionSink *sink);

#ifdef __cplusplus
}
#endif

#endif
