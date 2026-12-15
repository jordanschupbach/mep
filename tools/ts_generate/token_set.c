#include "token_set.h"

enum { WORD_BITS = 64 };

static bool bit(const TsTokenBits *bits, size_t index) {
    return ((bits->words.items[index / WORD_BITS] >> (index % WORD_BITS)) & UINT64_C(1)) != 0;
}

static size_t word_count(size_t length) {
    return length / WORD_BITS + (length % WORD_BITS != 0);
}

static void grow_bits(TsTokenBits *bits, size_t length) {
    if (length > bits->len) {
        array_resize(&bits->words, word_count(length));
        bits->len = length;
    }
}

static void copy_bits(TsTokenBits *out, const TsTokenBits *bits) {
    array_resize(&out->words, bits->words.len);
    if (bits->words.len)
        memcpy(out->words.items, bits->words.items, bits->words.len * sizeof(*bits->words.items));
    out->len = bits->len;
}

void ts_tokens_free(TsTokenSet *set) {
    array_free(&set->terminals.words);
    array_free(&set->externals.words);
    *set = (TsTokenSet){0};
}

void ts_tokens_copy(TsTokenSet *out, const TsTokenSet *set) {
    if (out == set) return;
    copy_bits(&out->terminals, &set->terminals);
    copy_bits(&out->externals, &set->externals);
    out->eof = set->eof;
    out->end_of_extra = set->end_of_extra;
}

bool ts_tokens_contains(const TsTokenSet *set, TsTokenKind kind, size_t index) {
    if (kind == TS_TOKEN_END) return set->eof;
    if (kind == TS_TOKEN_END_OF_EXTRA) return set->end_of_extra;
    const TsTokenBits *bits = kind == TS_TOKEN_TERMINAL ? &set->terminals : &set->externals;
    return index < bits->len && bit(bits, index);
}

void ts_tokens_insert(TsTokenSet *set, TsTokenKind kind, size_t index) {
    if (kind == TS_TOKEN_END) {
        set->eof = true;
    } else if (kind == TS_TOKEN_END_OF_EXTRA) {
        set->end_of_extra = true;
    } else {
        TsTokenBits *bits = kind == TS_TOKEN_TERMINAL ? &set->terminals : &set->externals;
        grow_bits(bits, index + 1);
        bits->words.items[index / WORD_BITS] |= UINT64_C(1) << (index % WORD_BITS);
    }
}

bool ts_tokens_remove(TsTokenSet *set, TsTokenKind kind, size_t index) {
    if (!ts_tokens_contains(set, kind, index)) return false;
    if (kind == TS_TOKEN_END) {
        set->eof = false;
    } else if (kind == TS_TOKEN_END_OF_EXTRA) {
        set->end_of_extra = false;
    } else {
        TsTokenBits *bits = kind == TS_TOKEN_TERMINAL ? &set->terminals : &set->externals;
        bits->words.items[index / WORD_BITS] &= ~(UINT64_C(1) << (index % WORD_BITS));
        while (bits->len && !bit(bits, bits->len - 1)) --bits->len;
        bits->words.len = word_count(bits->len);
    }
    return true;
}

static size_t count_bits(const TsTokenBits *bits) {
    size_t count = 0;
    for (size_t i = 0; i < bits->words.len; ++i) {
        uint64_t word = bits->words.items[i];
        while (word) {
            word &= word - 1;
            ++count;
        }
    }
    return count;
}

size_t ts_tokens_count(const TsTokenSet *set) {
    return count_bits(&set->terminals) + count_bits(&set->externals) + set->eof + set->end_of_extra;
}

size_t ts_token_next_bit(const TsTokenBits *bits, size_t start) {
    if (start >= bits->len) return SIZE_MAX;
    size_t index = start / WORD_BITS;
    uint64_t word = bits->words.items[index] & (UINT64_MAX << (start % WORD_BITS));
    while (!word) {
        if (++index == bits->words.len) return SIZE_MAX;
        word = bits->words.items[index];
    }
    size_t bit_index = index * WORD_BITS;
    while (!(word & UINT64_C(1))) {
        word >>= 1;
        ++bit_index;
    }
    return bit_index;
}

bool ts_tokens_empty(const TsTokenSet *set) {
    return !set->eof && !set->end_of_extra &&
           ts_token_next_bit(&set->terminals, 0) == SIZE_MAX &&
           ts_token_next_bit(&set->externals, 0) == SIZE_MAX;
}

static bool union_bits(TsTokenBits *bits, const TsTokenBits *other) {
    if (bits == other) return false;
    grow_bits(bits, other->len);
    bool added = false;
    for (size_t i = 0; i < other->words.len; ++i) {
        const uint64_t combined = bits->words.items[i] | other->words.items[i];
        added |= combined != bits->words.items[i];
        bits->words.items[i] = combined;
    }
    return added;
}

bool ts_tokens_union_terminals(TsTokenSet *set, const TsTokenSet *other) {
    return union_bits(&set->terminals, &other->terminals);
}

bool ts_tokens_union_externals(TsTokenSet *set, const TsTokenSet *other) {
    return union_bits(&set->externals, &other->externals);
}

bool ts_tokens_union(TsTokenSet *set, const TsTokenSet *other) {
    bool changed = (other->eof && !set->eof) || (other->end_of_extra && !set->end_of_extra);
    set->eof |= other->eof;
    set->end_of_extra |= other->end_of_extra;
    changed |= ts_tokens_union_terminals(set, other);
    changed |= ts_tokens_union_externals(set, other);
    return changed;
}

static int compare_bits(const TsTokenBits *left, const TsTokenBits *right) {
    const size_t length = left->len < right->len ? left->len : right->len;
    const size_t words = word_count(length);
    for (size_t i = 0; i < words; ++i) {
        const uint64_t a = left->words.items[i], b = right->words.items[i];
        uint64_t differing = a ^ b;
        if (i + 1 == words && length % WORD_BITS != 0)
            differing &= (UINT64_C(1) << (length % WORD_BITS)) - 1;
        if (differing) {
            const uint64_t first = differing & (UINT64_C(0) - differing);
            return (a & first) ? 1 : -1;
        }
    }
    return (left->len > right->len) - (left->len < right->len);
}

int ts_tokens_compare(const TsTokenSet *left, const TsTokenSet *right) {
    int result = compare_bits(&left->terminals, &right->terminals);
    if (result) return result;
    result = compare_bits(&left->externals, &right->externals);
    if (result) return result;
    if (left->eof != right->eof) return left->eof ? 1 : -1;
    return (int)left->end_of_extra - (int)right->end_of_extra;
}

static size_t mix(size_t hash, size_t value) {
    return hash ^ (size_t)(value + UINT64_C(0x9e3779b97f4a7c15) + (hash << 6) + (hash >> 2));
}

size_t ts_tokens_hash(const TsTokenSet *set) {
    size_t hash = set->terminals.len * 1315423911u + set->externals.len;
    size_t word = 0;
    for (size_t i = 0; i < set->terminals.len; ++i) {
        word = word * 2 + bit(&set->terminals, i);
        if (i % 60 == 59) {
            hash = mix(hash, word);
            word = 0;
        }
    }
    hash = mix(hash, word);
    word = 0;
    for (size_t i = 0; i < set->externals.len; ++i) word = word * 2 + bit(&set->externals, i);
    hash = mix(hash, word);
    return mix(hash, (size_t)set->eof * 2 + set->end_of_extra);
}
