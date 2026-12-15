#ifndef MEP_CPP_FORMAT_EMIT_H
#define MEP_CPP_FORMAT_EMIT_H

#include "cpp_format.h"
#include "cpp_format_render.h"

typedef ARRAY(int) CppFmtCommentLines;

typedef struct CppFmtEmission {
    Str text;
    CppFmtCommentLines standalone;
} CppFmtEmission;

CppFmtEmission cpp_fmt_emit(const CppFmtAnnotatedTokens *tokens, const CppFmtLines *lines,
                            const CppFormatOptions *options);

#endif
