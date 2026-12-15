#ifndef MEP_NIX_PARSE_LEXER_H
#define MEP_NIX_PARSE_LEXER_H

#include "base/mem.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NixLexToken {
    int tok;
    int begin, end;          // Nix's lexer location
    int src_start, src_end;  // byte range covered by the token
    StrView text;
    bool has_indent;
    StrView error, error_code;
    int error_offset;
    bool synthetic;
} NixLexToken;

typedef struct NixParseComment {
    int start, end;
    bool block, doc;
} NixParseComment;

typedef struct NixParseLexed {
    const NixLexToken *tokens;
    size_t token_count;
    const NixParseComment *comments;
    size_t comment_count;
} NixParseLexed;

// Token arrays and decoded text belong to arena. Unchanged text borrows
// from source. The token stream always ends in one T_END.
NixParseLexed nix_parse_lex(Arena *arena, StrView source, bool pipe_operators);
bool nix_parse_is_identifier(StrView text);

#ifdef __cplusplus
}
#endif
#endif
