#ifndef RUST_LEX_SCAN_H
#define RUST_LEX_SCAN_H

#include "rust_lex_token.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char* data;
    size_t size;
    size_t pos;
} RustLexScan;

typedef struct {
    uint8_t base;
    bool floating;
    bool empty_int;
    bool empty_exponent;
} RustLexNumber;

uint32_t rust_lex_scan_peek(const RustLexScan* scan, size_t nth);
uint32_t rust_lex_scan_first(const RustLexScan* scan);
bool rust_lex_scan_bump(RustLexScan* scan, uint32_t* out);
RustLexNumber rust_lex_scan_number(RustLexScan* scan, uint32_t first_digit);
bool rust_lex_scan_single_quoted_string(RustLexScan* scan);
bool rust_lex_scan_double_quoted_string(RustLexScan* scan);

typedef enum {
    RUST_LEX_RAW_NONE,
    RUST_LEX_RAW_INVALID_STARTER,
    RUST_LEX_RAW_NO_TERMINATOR,
    RUST_LEX_RAW_TOO_MANY_DELIMITERS,
} RustLexRawError;

typedef struct {
    RustLexRawError err;
    uint32_t n_hashes;
    uint32_t bad_char;
    uint32_t expected;
    uint32_t found;
} RustLexRawString;

typedef struct {
    uint32_t n_hashes;
    uint32_t token_len;
    bool has_quote;
    bool terminated;
} RustLexGuardedString;

RustLexRawString rust_lex_scan_raw_string(RustLexScan* scan);
RustLexGuardedString rust_lex_scan_guarded_string(RustLexScan* scan);

typedef uint8_t RustLexRawKind;
enum {
    RAWKIND_LineComment, RAWKIND_BlockComment, RAWKIND_Whitespace, RAWKIND_Frontmatter,
    RAWKIND_Ident, RAWKIND_InvalidIdent, RAWKIND_RawIdent, RAWKIND_UnknownPrefix,
    RAWKIND_UnknownPrefixLifetime, RAWKIND_RawLifetime, RAWKIND_GuardedStrPrefix, RAWKIND_Literal,
    RAWKIND_Lifetime,
    RAWKIND_Semi, RAWKIND_Comma, RAWKIND_Dot, RAWKIND_OpenParen,
    RAWKIND_CloseParen, RAWKIND_OpenBrace, RAWKIND_CloseBrace, RAWKIND_OpenBracket,
    RAWKIND_CloseBracket, RAWKIND_At, RAWKIND_Pound, RAWKIND_Tilde,
    RAWKIND_Question, RAWKIND_Colon, RAWKIND_Dollar, RAWKIND_Eq,
    RAWKIND_Bang, RAWKIND_Lt, RAWKIND_Gt, RAWKIND_Minus,
    RAWKIND_And, RAWKIND_Or, RAWKIND_Plus, RAWKIND_Star,
    RAWKIND_Slash, RAWKIND_Caret, RAWKIND_Percent, RAWKIND_Unknown,
    RAWKIND_Eof,
};

typedef uint8_t RustLexRawLiteral;
enum {
    RAWLIT_Int, RAWLIT_Float, RAWLIT_Char, RAWLIT_Byte,
    RAWLIT_Str, RAWLIT_ByteStr, RAWLIT_CStr, RAWLIT_RawStr,
    RAWLIT_RawByteStr, RAWLIT_RawCStr
};
typedef uint8_t RustLexBase;
enum { BASE_Binary = 2, BASE_Octal = 8, BASE_Decimal = 10, BASE_Hexadecimal = 16 };

enum { RAW_DOC_NONE, RAW_DOC_OUTER, RAW_DOC_INNER };

typedef struct {
    RustLexRawKind kind;
    uint32_t len;
    // LineComment / BlockComment
    uint8_t doc;
    bool terminated;
    // Frontmatter
    bool fm_invalid_ws;
    bool fm_invalid_infostring;
    // Literal
    RustLexRawLiteral lit;
    RustLexBase base;
    bool empty_int;
    bool empty_exponent;
    int n_hashes;  // raw strings: -1 = error
    uint32_t suffix_start;
    // Lifetime
    bool starts_with_number;
} RustLexRawToken;

RustLexRawToken rust_lex_scan_advance(RustLexScan* scan, bool* frontmatter_allowed);
RustLexTokenKind rust_lex_scan_token_kind(RustLexRawKind kind);
size_t rust_lex_scan_strip_shebang(const char* data, size_t size);

#ifdef __cplusplus
}
#endif

#endif
