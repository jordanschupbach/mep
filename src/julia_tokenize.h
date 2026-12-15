#ifndef MEP_JULIA_TOKENIZE_H
#define MEP_JULIA_TOKENIZE_H

#include "julia_parse_buffer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JuliaStringState {
    bool triplestr, raw;
    uint32_t delim;
    int paren_depth;
} JuliaStringState;

typedef struct JuliaLexer {
    StrView text;
    size_t io_pos;
    int64_t token_startpos;
    JuliaKind last_token;
    ARRAY(JuliaStringState) string_states;
    uint32_t chars[4];
    int64_t charspos[4];
    bool dotop;
} JuliaLexer;

void julia_lexer_init(JuliaLexer *lexer, StrView text, size_t start);
void julia_lexer_free(JuliaLexer *lexer);
JuliaRawToken julia_lexer_next(JuliaLexer *lexer, bool start);

#ifdef __cplusplus
}
#endif
#endif
