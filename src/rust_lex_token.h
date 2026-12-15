#ifndef RUST_LEX_TOKEN_H
#define RUST_LEX_TOKEN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t RustLexTokenKind;
enum {
    // Expression-operator symbols.
    RUST_TOK_Eq, RUST_TOK_Lt, RUST_TOK_Le, RUST_TOK_EqEq, RUST_TOK_Ne, RUST_TOK_Ge, RUST_TOK_Gt,
    RUST_TOK_AndAnd, RUST_TOK_OrOr, RUST_TOK_Bang, RUST_TOK_Tilde, RUST_TOK_Plus, RUST_TOK_Minus,
    RUST_TOK_Star, RUST_TOK_Slash, RUST_TOK_Percent, RUST_TOK_Caret,
    RUST_TOK_And, RUST_TOK_Or, RUST_TOK_Shl, RUST_TOK_Shr, RUST_TOK_PlusEq, RUST_TOK_MinusEq, RUST_TOK_StarEq,
    RUST_TOK_SlashEq, RUST_TOK_PercentEq, RUST_TOK_CaretEq, RUST_TOK_AndEq, RUST_TOK_OrEq, RUST_TOK_ShlEq,
    RUST_TOK_ShrEq,
    // Structural symbols.
    RUST_TOK_At, RUST_TOK_Dot, RUST_TOK_DotDot, RUST_TOK_DotDotDot, RUST_TOK_DotDotEq, RUST_TOK_Comma,
    RUST_TOK_Semi, RUST_TOK_Colon, RUST_TOK_PathSep, RUST_TOK_RArrow, RUST_TOK_LArrow, RUST_TOK_FatArrow,
    RUST_TOK_Pound,
    RUST_TOK_Dollar, RUST_TOK_Question, RUST_TOK_SingleQuote,
    RUST_TOK_OpenParen, RUST_TOK_CloseParen, RUST_TOK_OpenBrace, RUST_TOK_CloseBrace, RUST_TOK_OpenBracket,
    RUST_TOK_CloseBracket,
    // Literals and names.
    RUST_TOK_Literal, RUST_TOK_Ident, RUST_TOK_Lifetime, RUST_TOK_DocComment,
    RUST_TOK_Eof,
};

typedef uint8_t RustLexLiteralKind;
enum {
    RUST_LIT_Bool, RUST_LIT_Byte, RUST_LIT_Char, RUST_LIT_Integer, RUST_LIT_Float, RUST_LIT_Str,
    RUST_LIT_StrRaw, RUST_LIT_ByteStr, RUST_LIT_ByteStrRaw, RUST_LIT_CStr, RUST_LIT_CStrRaw, RUST_LIT_Err,
};

const char* rust_lex_token_spelling(RustLexTokenKind kind);
bool rust_lex_token_is_punct(RustLexTokenKind kind);
bool rust_lex_token_glue(RustLexTokenKind first, RustLexTokenKind second, RustLexTokenKind* out);

typedef struct {
    size_t source_index;
    uint32_t partner;
    RustLexTokenKind synthetic_close;
} RustLexBalancedToken;

/* Supply count stack slots and 2 * count output slots. The input normally
 * ends with EOF. A synthetic close is inserted before its source_index. */
size_t rust_lex_balance_delimiters(const RustLexTokenKind* kinds, size_t count,
                                  size_t* stack, RustLexBalancedToken* output);

typedef struct {
    RustLexTokenKind kind;
    uint32_t lo;
    uint32_t hi;
} RustLexDelimiterToken;

typedef struct {
    const char* message;
    uint32_t lo;
    uint32_t hi;
    RustLexTokenKind close;
} RustLexDelimiterError;

/* Supply count stack slots and count error slots. Messages have static lifetime. */
size_t rust_lex_check_delimiters(const RustLexDelimiterToken* tokens, size_t count,
                                size_t* stack, RustLexDelimiterError* errors);

#ifdef __cplusplus
}
#endif

#endif
