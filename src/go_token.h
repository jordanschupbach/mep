#ifndef MEP_GO_TOKEN_H
#define MEP_GO_TOKEN_H

// Go token spellings and Unicode rules. Copyright 2009 The Go Authors.
// BSD-style license; the full notice is in go_parse.c.

#include "base/str.h"

typedef uint8_t GoToken;
enum {
#define GO_TOKEN_KIND(name, spelling) GO_TOK_##name,
#include "go_token_kinds.inc"
#undef GO_TOKEN_KIND
};

enum { GO_LOWEST_PREC = 0, GO_UNARY_PREC = 6, GO_HIGHEST_PREC = 7 };

const char *go_token_string(GoToken token);
int go_token_precedence(GoToken token);
GoToken go_token_lookup(StrView text);
bool go_token_is_identifier(StrView text);
bool go_token_is_exported(StrView text);

bool go_unicode_is_letter(uint32_t rune);
bool go_unicode_is_digit(uint32_t rune);
bool go_unicode_is_space(uint32_t rune);
bool go_unicode_is_upper(uint32_t rune);
bool go_unicode_is_lower(uint32_t rune);
bool go_unicode_is_punct(uint32_t rune);
bool go_unicode_is_print(uint32_t rune);
/** @brief Removes Go Unicode whitespace from both ends of borrowed text. */
StrView go_unicode_trim_space(StrView text);

/** @brief Decodes the final rune. Malformed input consumes one byte. */
uint32_t go_unicode_decode_last(StrView text, int *width);

#endif  // MEP_GO_TOKEN_H
