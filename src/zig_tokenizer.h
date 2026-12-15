#ifndef MEP_ZIG_TOKENIZER_H
#define MEP_ZIG_TOKENIZER_H

#include "zig_ast_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ZigToken {
    ZigTokenTag tag;
    size_t start, end;
} ZigToken;

typedef struct ZigTokenizer {
    const char *buffer;
    size_t len, index;
} ZigTokenizer;

/* The buffer must have a zero byte at buffer[len]. */
ZigTokenizer zig_tokenizer_init(const char *buffer, size_t len);
ZigToken zig_tokenizer_next(ZigTokenizer *tokenizer);
StrView zig_token_tag_name(ZigTokenTag tag);
StrView zig_token_lexeme(ZigTokenTag tag);
StrView zig_token_symbol(ZigTokenTag tag);
bool zig_token_keyword(StrView bytes, ZigTokenTag *tag);

#ifdef __cplusplus
}
#endif
#endif
