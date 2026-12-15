#ifndef MEP_MAXIMA_LEX_H
#define MEP_MAXIMA_LEX_H

#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum MxLexKind {
    MX_LEX_END,
    MX_LEX_IDENT,
    MX_LEX_LISP,
    MX_LEX_NUM,
    MX_LEX_STR,
    MX_LEX_OP,
    MX_LEX_LPAREN,
    MX_LEX_RPAREN,
    MX_LEX_LBRACKET,
    MX_LEX_RBRACKET,
    MX_LEX_LBRACE,
    MX_LEX_RBRACE,
    MX_LEX_COMMA,
    MX_LEX_SEMI,
    MX_LEX_DOLLAR,
    MX_LEX_QUOTE,
    MX_LEX_QUOTE_EVAL,
    MX_LEX_IF,
    MX_LEX_THEN,
    MX_LEX_ELSE,
    MX_LEX_ELSEIF,
    MX_LEX_FOR,
    MX_LEX_FROM,
    MX_LEX_STEP,
    MX_LEX_NEXT,
    MX_LEX_THRU,
    MX_LEX_WHILE,
    MX_LEX_UNLESS,
    MX_LEX_DO,
    MX_LEX_LABEL,
} MxLexKind;

typedef struct MxLexRange {
    int line, col, end_line, end_col;
} MxLexRange;

// Ranges have an inclusive start and exclusive end.
static inline bool mx_lex_range_contains(MxLexRange range, int line, int col) {
    if (line < range.line || line > range.end_line) return false;
    if (line == range.line && col < range.col) return false;
    if (line == range.end_line && col >= range.end_col) return false;
    return true;
}

typedef struct MxLexToken {
    MxLexKind kind;
    StrView text;
    MxLexRange range;
    bool unterminated;
} MxLexToken;

typedef struct MxLexComment {
    StrView text;
    MxLexRange range;
} MxLexComment;

typedef struct MxLexError {
    MxLexRange range;
    StrView code, message;
} MxLexError;

typedef struct MxLexResult {
    Arena text;
    ARRAY(MxLexToken) tokens;
    ARRAY(MxLexComment) comments;
    ARRAY(MxLexError) errors;
} MxLexResult;

typedef struct MxLexOperator {
    const char *text;
    int lbp, rbp, prefix_bp;
    bool postfix;
} MxLexOperator;

const MxLexOperator *mx_lex_operators(size_t *count);
const MxLexOperator *mx_lex_find_operator(StrView text);
bool mx_lex_is_name_char(char c);
bool mx_lex_is_name_start(char c);

// Replaces a zero-initialized or previously populated result.
void mx_lex(const StrView *lines, size_t line_count, const StrView *operators, size_t operator_count,
            bool collect_comments, bool collect_errors, MxLexResult *out);
void mx_lex_free(MxLexResult *result);

#ifdef __cplusplus
}
#endif
#endif
