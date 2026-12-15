#ifndef MEP_PHP_FORMAT_SPACING_H
#define MEP_PHP_FORMAT_SPACING_H

#include "php_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PHP_FMT_UNARY = 1u << 0,
    PHP_FMT_POSTFIX = 1u << 1,
    PHP_FMT_TERNARY_Q = 1u << 2,
    PHP_FMT_TERNARY_COLON = 1u << 3,
    PHP_FMT_CAST_OPEN = 1u << 4,
    PHP_FMT_CAST_CLOSE = 1u << 5,
    PHP_FMT_DECLARE_EQ = 1u << 6,
    PHP_FMT_TIGHT_BRACE = 1u << 7,
    PHP_FMT_NULLABLE = 1u << 8,
} PhpFormatFlag;

typedef enum { PHP_GAP_NONE, PHP_GAP_ONE, PHP_GAP_KEEP } PhpFormatGap;

/* flags has one entry per token. */
void php_format_classify(const PhpTokens *tokens, unsigned *flags);
PhpFormatGap php_format_gap(const PhpToken *a, const PhpToken *b, unsigned a_flags, unsigned b_flags);
bool php_format_aligns_column(const PhpToken *a, const PhpToken *b);
bool php_format_would_merge(const PhpToken *a, const PhpToken *b);
bool php_format_would_split(const PhpToken *a, const PhpToken *b);
bool php_format_same_tokens(const PhpTokens *before, const PhpTokens *after, Str *why, int *line);

#ifdef __cplusplus
}
#endif
#endif
