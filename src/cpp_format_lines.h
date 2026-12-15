#ifndef MEP_CPP_FORMAT_LINES_H
#define MEP_CPP_FORMAT_LINES_H

#include "cpp_format_annotate.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppFmtLine {
    size_t lo, hi;
    int level, blanks;
    bool pp, verbatim;
    StrView raw;   // borrowed directive spelling when verbatim
    bool opens_block, starts_block_close;
} CppFmtLine;

typedef ARRAY(CppFmtLine) CppFmtLines;

typedef struct CppFmtLineOptions {
    bool indent_namespaces, indent_case_labels;
    int max_empty_lines;
} CppFmtLineOptions;

/** @brief Groups annotated tokens into unwrapped lines. Free the result with array_free. */
CppFmtLines cpp_fmt_build_lines(const CppFmtAnnotatedTokens *tokens, StrView source, CppFmtLineOptions options);

#ifdef __cplusplus
}
#endif
#endif
