#ifndef MEP_TS_GENERATE_TOKEN_SET_H
#define MEP_TS_GENERATE_TOKEN_SET_H

#include "base/array.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TsTokenKind {
    TS_TOKEN_TERMINAL,
    TS_TOKEN_EXTERNAL,
    TS_TOKEN_END,
    TS_TOKEN_END_OF_EXTRA,
} TsTokenKind;

// Length is part of the generator's ordering, even for trailing zero bits.
typedef struct TsTokenBits {
    ARRAY(uint64_t) words;
    size_t len;
} TsTokenBits;

typedef struct TsTokenSet {
    TsTokenBits terminals, externals;
    bool eof, end_of_extra;
} TsTokenSet;

void ts_tokens_free(TsTokenSet *set);
void ts_tokens_copy(TsTokenSet *out, const TsTokenSet *set);
bool ts_tokens_contains(const TsTokenSet *set, TsTokenKind kind, size_t index);
void ts_tokens_insert(TsTokenSet *set, TsTokenKind kind, size_t index);
bool ts_tokens_remove(TsTokenSet *set, TsTokenKind kind, size_t index);
size_t ts_tokens_count(const TsTokenSet *set);
bool ts_tokens_empty(const TsTokenSet *set);
bool ts_tokens_union_terminals(TsTokenSet *set, const TsTokenSet *other);
bool ts_tokens_union_externals(TsTokenSet *set, const TsTokenSet *other);
bool ts_tokens_union(TsTokenSet *set, const TsTokenSet *other);
int ts_tokens_compare(const TsTokenSet *left, const TsTokenSet *right);
size_t ts_tokens_hash(const TsTokenSet *set);
// Returns the first set bit at or after start, or SIZE_MAX.
size_t ts_token_next_bit(const TsTokenBits *bits, size_t start);

#ifdef __cplusplus
}
#endif
#endif
