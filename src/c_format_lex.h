#ifndef MEP_C_FORMAT_LEX_H
#define MEP_C_FORMAT_LEX_H

#include "base/array.h"
#include "c_format_raw_lexer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtLexToken {
    StrView text;
    size_t whitespace_start, whitespace_end;
    unsigned newlines, last_newline_offset, column, width, last_line_width;
    uint16_t kind;
    uint8_t pp_kind, type;
    bool identifier, unescaped_newline, multiline, first, unterminated, finalized;
} CFmtLexToken;

typedef ARRAY(CFmtLexToken) CFmtLexTokens;

// Text views borrow the input. False reports a token beginning past the source.
bool cfmt_lex(StrView text, unsigned tab_width, CFmtLexTokens *out);
void cfmt_lex_free(CFmtLexTokens *tokens);

#ifdef __cplusplus
}
#endif
#endif
