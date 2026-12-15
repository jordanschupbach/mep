#include "character_set.h"

#define TS_CHAR_END UINT32_C(0x110000)

void ts_chars_free(TsCharSet *set) { array_free(set); }

void ts_chars_copy(TsCharSet *out, const TsCharSet *set) {
    if (out == set) return;
    array_resize(out, set->len);
    if (set->len) memcpy(out->items, set->items, set->len * sizeof(*set->items));
}

void ts_chars_negate(TsCharSet *set) {
    uint32_t previous_end = 0;
    size_t count = 0;
    for (size_t i = 0; i < set->len; ++i) {
        const TsCharRange range = set->items[i];
        if (previous_end < range.start)
            set->items[count++] = (TsCharRange){previous_end, range.start};
        previous_end = range.end;
    }
    set->len = count;
    if (previous_end < TS_CHAR_END) array_push(set, ((TsCharRange){previous_end, TS_CHAR_END}));
}

size_t ts_chars_add_range(TsCharSet *set, size_t from, uint32_t start, uint32_t end) {
    size_t i = from;
    for (; i < set->len; ++i) {
        TsCharRange *range = &set->items[i];
        if (range->start > end) {
            array_insert(set, i, ((TsCharRange){start, end}));
            return i;
        }
        if (range->end < start) continue;
        if (end > range->end) range->end = end;
        if (start < range->start) range->start = start;
        while (i + 1 < set->len && set->items[i + 1].start <= range->end) {
            const uint32_t next_end = set->items[i + 1].end;
            if (next_end > range->end) range->end = next_end;
            array_remove(set, i + 1);
        }
        return i;
    }
    array_push(set, ((TsCharRange){start, end}));
    return i;
}

void ts_chars_add(TsCharSet *set, const TsCharSet *other) {
    if (set == other) return;
    size_t index = 0;
    for (size_t i = 0; i < other->len; ++i) {
        const TsCharRange range = other->items[i];
        index = ts_chars_add_range(set, index, range.start, range.end);
    }
}

bool ts_chars_intersects(const TsCharSet *set, const TsCharSet *other) {
    size_t i = 0, j = 0;
    while (i < set->len && j < other->len) {
        const TsCharRange left = set->items[i], right = other->items[j];
        if (left.end <= right.start) ++i;
        else if (left.start >= right.end) ++j;
        else return true;
    }
    return false;
}

void ts_chars_remove_intersection(TsCharSet *set, TsCharSet *other, TsCharSet *out) {
    array_clear(out);
    if (set == other) {
        ts_chars_copy(out, set);
        array_clear(set);
        return;
    }
    size_t i = 0, j = 0;
    while (i < set->len && j < other->len) {
        TsCharRange *left = &set->items[i], *right = &other->items[j];
        if (left->start < right->start) {
            if (left->end <= right->start) {
                ++i;
                continue;
            }
            if (left->end < right->end) {
                array_push(out, ((TsCharRange){right->start, left->end}));
                const uint32_t end = left->end;
                left->end = right->start;
                right->start = end;
                ++i;
            } else if (left->end == right->end) {
                array_push(out, *right);
                left->end = right->start;
                array_remove(other, j);
            } else {
                array_push(out, *right);
                const TsCharRange first = {left->start, right->start};
                left->start = right->end;
                array_insert(set, i, first);
                array_remove(other, j);
                ++i;
            }
        } else if (left->start == right->start) {
            if (left->end < right->end) {
                array_push(out, *left);
                right->start = left->end;
                array_remove(set, i);
            } else if (left->end == right->end) {
                array_push(out, *left);
                array_remove(set, i);
                array_remove(other, j);
            } else {
                array_push(out, *right);
                left->start = right->end;
                array_remove(other, j);
            }
        } else {
            if (left->start >= right->end) {
                ++j;
                continue;
            }
            if (left->end < right->end) {
                array_push(out, *left);
                const TsCharRange first = {right->start, left->start};
                right->start = left->end;
                array_insert(other, j, first);
                array_remove(set, i);
                ++j;
            } else if (left->end == right->end) {
                array_push(out, *left);
                right->end = left->start;
                array_remove(set, i);
            } else {
                array_push(out, ((TsCharRange){left->start, right->end}));
                const uint32_t end = right->end;
                right->end = left->start;
                left->start = end;
                ++j;
            }
        }
    }
}

static bool is_scalar(uint32_t c) {
    return c < 0xd800u || (c > 0xdfffu && c < TS_CHAR_END);
}

void ts_chars_scalar_ranges(const TsCharSet *set, TsCharSet *out) {
    array_clear(out);
    for (size_t i = 0; i < set->len; ++i) {
        const TsCharRange range = set->items[i];
        uint32_t start = range.start;
        while (start < range.end && !is_scalar(start)) ++start;
        if (start >= range.end) continue;
        uint32_t end = range.end - 1;
        while (end > start && !is_scalar(end)) --end;
        array_push(out, ((TsCharRange){start, end}));
    }
}

void ts_chars_simplify(const TsCharSet *set, const TsCharSet *excluded, TsCharSet *out) {
    array_clear(out);
    for (size_t i = 0; i < set->len; ++i) {
        const TsCharRange range = set->items[i];
        if (ts_chars_contains(excluded, range.start, range.end)) continue;
        if (out->len && ts_chars_contains(excluded, array_last(out).end, range.start)) {
            array_last(out).end = range.end;
        } else {
            array_push(out, range);
        }
    }
}

bool ts_chars_contains(const TsCharSet *set, uint32_t start, uint32_t end) {
    size_t lo = 0, hi = set->len;
    while (lo < hi) {
        const size_t middle = lo + (hi - lo) / 2;
        if (set->items[middle].end <= start) lo = middle + 1;
        else hi = middle;
    }
    return lo < set->len && set->items[lo].start <= start && set->items[lo].end >= end;
}

bool ts_chars_equal(const TsCharSet *left, const TsCharSet *right) {
    if (left->len != right->len) return false;
    for (size_t i = 0; i < left->len; ++i) {
        if (left->items[i].start != right->items[i].start || left->items[i].end != right->items[i].end) return false;
    }
    return true;
}

static uint64_t cardinality(const TsCharSet *set) {
    uint64_t count = 0;
    for (size_t i = 0; i < set->len; ++i) count += set->items[i].end - set->items[i].start;
    return count;
}

int ts_chars_compare(const TsCharSet *left, const TsCharSet *right) {
    const uint64_t left_count = cardinality(left), right_count = cardinality(right);
    if (left_count != right_count) return left_count < right_count ? -1 : 1;
    const size_t length = left->len < right->len ? left->len : right->len;
    for (size_t i = 0; i < length; ++i) {
        const TsCharRange a = left->items[i], b = right->items[i];
        const uint32_t a_length = a.end - a.start, b_length = b.end - b.start;
        if (a_length != b_length) return a_length < b_length ? -1 : 1;
        if (a_length && a.start != b.start) return a.start < b.start ? -1 : 1;
    }
    return 0;
}

size_t ts_chars_hash(const TsCharSet *set) {
    size_t hash = set->len;
    for (size_t i = 0; i < set->len; ++i) {
        const TsCharRange range = set->items[i];
        const size_t value = ((size_t)range.start << 21) ^ range.end;
        hash ^= (size_t)(value + UINT64_C(0x9e3779b97f4a7c15) + (hash << 6) + (hash >> 2));
    }
    return hash;
}
