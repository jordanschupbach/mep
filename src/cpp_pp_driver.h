#ifndef MEP_CPP_PP_DRIVER_H
#define MEP_CPP_PP_DRIVER_H

#include "cpp_pp_directive.h"
#include "cpp_pp_macros.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppPpDriver {
    CppPpExpandTokens tokens;
    ARRAY(CppPpDirective) directives;
    ARRAY(CppLexError) errors;
    CppPpMacros macros;
    bool *line_active;
    bool truncated;
    Arena spellings;
} CppPpDriver;

// The result borrows raw token spellings until freed.
void cpp_pp_run_lexed(CppPpDriver *out, const CppLexResult *lex, size_t line_count,
                      const StrView *defines, size_t define_count, bool collect_errors);
void cpp_pp_driver_free(CppPpDriver *out);

#ifdef __cplusplus
}
#endif
#endif
