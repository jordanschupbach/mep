#ifndef MEP_TS_GENERATE_CHARACTER_SET_H
#define MEP_TS_GENERATE_CHARACTER_SET_H

#include "base/array.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsCharRange {
    uint32_t start, end;
} TsCharRange;

// Sorted, disjoint, non-adjacent half-open ranges. An empty set is zeroed.
typedef ARRAY(TsCharRange) TsCharSet;

void ts_chars_free(TsCharSet *set);
void ts_chars_copy(TsCharSet *out, const TsCharSet *set);
void ts_chars_negate(TsCharSet *set);
size_t ts_chars_add_range(TsCharSet *set, size_t from, uint32_t start, uint32_t end);
void ts_chars_add(TsCharSet *set, const TsCharSet *other);
bool ts_chars_intersects(const TsCharSet *set, const TsCharSet *other);
// Pass a distinct initialized output set to the next three functions.
// Removes the common ranges from both operands and places them in out.
void ts_chars_remove_intersection(TsCharSet *set, TsCharSet *other, TsCharSet *out);
// Emits inclusive ranges, trimming invalid Unicode scalar values at the ends.
void ts_chars_scalar_ranges(const TsCharSet *set, TsCharSet *out);
void ts_chars_simplify(const TsCharSet *set, const TsCharSet *excluded, TsCharSet *out);
bool ts_chars_contains(const TsCharSet *set, uint32_t start, uint32_t end);
bool ts_chars_equal(const TsCharSet *left, const TsCharSet *right);
int ts_chars_compare(const TsCharSet *left, const TsCharSet *right);
size_t ts_chars_hash(const TsCharSet *set);

#ifdef __cplusplus
}
#endif
#endif
