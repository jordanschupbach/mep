#ifndef MEP_CPP_FORMAT_ANNOTATE_H
#define MEP_CPP_FORMAT_ANNOTATE_H

#include "cpp_format_space.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppFmtAnnotatedToken {
    CppFmtLexToken lex;
    CppFmtAnnotations style;
} CppFmtAnnotatedToken;
typedef ARRAY(CppFmtAnnotatedToken) CppFmtAnnotatedTokens;

/** @brief Computes layout annotations for a token stream. Token text still borrows from the source. */
CppFmtAnnotatedTokens cpp_fmt_annotate(const CppFmtLexTokens *tokens);

#ifdef __cplusplus
}
#endif
#endif
