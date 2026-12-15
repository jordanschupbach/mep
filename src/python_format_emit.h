#ifndef MEP_PYTHON_FORMAT_EMIT_H
#define MEP_PYTHON_FORMAT_EMIT_H

#include "python_format_layout.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    StrList lines;
    bool opens_block;
} PythonFormatEmission;

PythonFormatEmission python_format_emit(const PythonFormatToken *tokens, const PythonFormatLayout *layout,
                                       size_t count, int indent, int width, int indent_width);

#ifdef __cplusplus
}
#endif
#endif
