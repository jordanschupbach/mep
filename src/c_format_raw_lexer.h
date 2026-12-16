#ifndef MEP_C_FORMAT_RAW_LEXER_H
#define MEP_C_FORMAT_RAW_LEXER_H

#include "base/str.h"
#include "c_format_token_kind.h"

typedef struct CFmtRawToken {
    uint16_t kind;
    size_t start, length;
    bool whitespace;
} CFmtRawToken;

typedef struct CFmtRawLexer {
    StrView text;
    size_t position;
} CFmtRawLexer;

CFmtRawToken cfmt_raw_next(CFmtRawLexer *lexer);

#endif
