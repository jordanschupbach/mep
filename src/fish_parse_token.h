#ifndef MEP_FISH_PARSE_TOKEN_H
#define MEP_FISH_PARSE_TOKEN_H

#include "fish_parse_check.h"
#include "fish_tokenizer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FishParseToken {
    FishCheckPTok type;
    FishCheckKw kw;
    size_t start, len;
    bool dash, help, newline, may_assign;
    FishTokenError error;
} FishParseToken;

bool fish_command_prefix(const char32_t *text, size_t len);
const char *fish_keyword_name(FishCheckKw keyword);
FishParseToken fish_parse_token_next(FishTokenizer *tokenizer);

#ifdef __cplusplus
}
#endif
#endif
