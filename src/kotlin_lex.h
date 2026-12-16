#ifndef MEP_KOTLIN_LEX_H
#define MEP_KOTLIN_LEX_H

#include "base/array.h"
#include "base/str.h"
#include "kotlin_types.h"

typedef struct KtLexToken {
    KtTypeId type;
    uint32_t start;
} KtLexToken;

typedef ARRAY(KtLexToken) KtLexTokens;

/** @brief Tokenizes LF-normalized text, including trivia; ends with {KT_TYPE_NONE, text.len}. */
KtLexTokens kt_lex(StrView text);
void kt_lex_free(KtLexTokens *tokens);

#endif
