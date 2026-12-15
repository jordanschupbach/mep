#ifndef MEP_CPP_PP_CONDITION_H
#define MEP_CPP_PP_CONDITION_H

#include "cpp_ast_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppPpToken {
    CppLexKind kind;
    StrView text;
} CppPpToken;

typedef enum CppPpDirectiveKind {
    CPP_PP_NONE, CPP_PP_INCLUDE, CPP_PP_DEFINE, CPP_PP_UNDEF, CPP_PP_IF, CPP_PP_IFDEF, CPP_PP_IFNDEF,
    CPP_PP_ELIF, CPP_PP_ELIFDEF, CPP_PP_ELIFNDEF, CPP_PP_ELSE, CPP_PP_ENDIF, CPP_PP_PRAGMA, CPP_PP_ERROR,
    CPP_PP_WARNING, CPP_PP_LINE, CPP_PP_UNKNOWN,
} CppPpDirectiveKind;

CppPpDirectiveKind cpp_pp_directive_kind(StrView word);
/** @brief Evaluates already-expanded condition tokens. Unresolved identifiers clear certain. */
int64_t cpp_pp_condition(const CppPpToken *tokens, size_t count, bool *certain);

#ifdef __cplusplus
}
#endif
#endif
