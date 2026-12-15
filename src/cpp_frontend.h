#ifndef MEP_CPP_FRONTEND_H
#define MEP_CPP_FRONTEND_H

#include "cpp_parse_tree.h"
#include "cpp_pp_driver.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppFrontendOptions {
    StrView doc_dir;
    const StrView *include_dirs;
    size_t include_count;
    const StrView *defines;
    size_t define_count;
    bool resolve_includes;
} CppFrontendOptions;

typedef struct CppFrontendInclude {
    int line, col, path_col, path_end;
    StrView header;  // points into the corresponding preprocessor directive
    bool angled;
    Str resolved;
} CppFrontendInclude;

typedef struct CppFrontendResult {
    CppLexResult lex;
    CppPpDriver preprocessed;
    CppParsedTree parsed;
    ARRAY(CppFrontendInclude) includes;
    int *brace_depth;
    size_t line_count;
    bool truncated;
} CppFrontendResult;

// The result owns the source, AST and diagnostic text. NULL options use the defaults.
void cpp_frontend_parse(CppFrontendResult *out, const StrView *lines, size_t count, const CppFrontendOptions *options);
void cpp_frontend_free(CppFrontendResult *result);

#ifdef __cplusplus
}
#endif
#endif
