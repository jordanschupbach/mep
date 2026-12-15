#ifndef MEP_R_FORMAT_LEX_H
#define MEP_R_FORMAT_LEX_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RF_EOF, RF_COMMENT, RF_IDENT, RF_NUM, RF_STR, RF_OP, RF_LPAREN, RF_RPAREN, RF_LBRACE, RF_RBRACE,
    RF_LBRACK, RF_LBRACK2, RF_RBRACK, RF_COMMA, RF_SEMI,
} RFTokenKind;

typedef struct {
    RFTokenKind kind;
    StrView text;
    int line, newlines, blanks;
} RFToken;

typedef struct {
    ARRAY(RFToken) tokens;
    Str error;
    int error_line;
} RFLexResult;

// Tokens borrow their text from source.
RFLexResult r_format_lex(StrView source);
const RFToken *r_format_peek_significant(const RFLexResult *lex, size_t cursor, int ahead);
void r_format_lex_free(RFLexResult *lex);
bool r_format_tokens_equivalent(StrView original, StrView formatted);

#ifdef __cplusplus
}
#endif
#endif
