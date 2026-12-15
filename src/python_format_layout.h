#ifndef MEP_PYTHON_FORMAT_LAYOUT_H
#define MEP_PYTHON_FORMAT_LAYOUT_H

#include "python_format_lexer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    size_t match;
    int spaces;
    bool slice_colon, slice_spaced, kwarg_eq, tight_power;
    bool def_paren, call_paren, unary;
} PythonFormatLayout;

void python_format_analyze(const PythonFormatToken *tokens, size_t count, PythonFormatLayout *layout);

#ifdef __cplusplus
}
#endif
#endif
