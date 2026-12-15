// Rust's slice::sort_unstable (ipnsort, library/core/src/slice/sort in
// rustc 1.91.1, the compiler tree-sitter 0.25.10 was built with), ported so
// that elements comparing equal end up in the same order. tree-sitter
// sorts parse states by size with it, and many states tie on size: their
// final numbering is whatever order this algorithm leaves them in.
//
// The algorithm depends on the element type's size and whether it is
// Copy (its small-sort and partition choices); the caller says which Rust
// type it is sorting.
#include "rust_sort_c.h"

#include <stdint.h>
#include <string.h>

typedef struct Sorter {
    size_t *indices;
    size_t rust_size;
    bool rust_copy;
    TsSortLess compare;
    void *context;
} Sorter;

typedef enum SmallSort { SMALL_FALLBACK, SMALL_GENERAL, SMALL_NETWORK } SmallSort;

static SmallSort small_kind(const Sorter *sorter) {
    if (sorter->rust_copy && sorter->rust_size <= 8) return SMALL_NETWORK;
    if (sorter->rust_size <= 4096 / 48) return SMALL_GENERAL;
    return SMALL_FALLBACK;
}

static bool less(const Sorter *sorter, size_t left, size_t right) {
    return sorter->compare(sorter->context, left, right);
}

static void swap_indices(size_t *left, size_t *right) {
    const size_t old = *left;
    *left = *right;
    *right = old;
}

// insert_tail(begin, tail) on s->indices[base..]
static void insert_tail(Sorter *s, size_t begin, size_t tail) {
    if (!less(s, s->indices[tail], s->indices[tail - 1])) return;
    size_t tmp = s->indices[tail];
    size_t j = tail;
    while (true) {
        s->indices[j] = s->indices[j - 1];
        j--;
        if (j == begin) break;
        if (!less(s, tmp, s->indices[j - 1])) break;
    }
    s->indices[j] = tmp;
}

static void insertion_sort_shift_left(Sorter *s, size_t base, size_t len, size_t offset) {
    for (size_t tail = base + offset; tail < base + len; tail++) insert_tail(s, base, tail);
}

static void swap_if_less(Sorter *s, size_t base, size_t a, size_t b) {
    if (less(s, s->indices[base + b], s->indices[base + a])) swap_indices(&s->indices[base + a], &s->indices[base + b]);
}

static void sort9(Sorter *s, size_t base) {
    static const int net[][2] = {{0, 3}, {1, 7}, {2, 5}, {4, 8}, {0, 7}, {2, 4}, {3, 8}, {5, 6}, {0, 2},
                                 {1, 3}, {4, 5}, {7, 8}, {1, 4}, {3, 6}, {5, 7}, {0, 1}, {2, 4}, {3, 5},
                                 {6, 8}, {2, 3}, {4, 5}, {6, 7}, {1, 2}, {3, 4}, {5, 6}};
    for (size_t i = 0; i < sizeof(net) / sizeof(net[0]); ++i)
        swap_if_less(s, base, (size_t)net[i][0], (size_t)net[i][1]);
}

static void sort13(Sorter *s, size_t base) {
    static const int net[][2] = {{0, 12}, {1, 10}, {2, 9},  {3, 7},  {5, 11}, {6, 8},  {1, 6},  {2, 3},  {4, 11},
                                 {7, 9},  {8, 10}, {0, 4},  {1, 2},  {3, 6},  {7, 8},  {9, 10}, {11, 12}, {4, 6},
                                 {5, 9},  {8, 11}, {10, 12}, {0, 5}, {3, 8},  {4, 7},  {6, 11}, {9, 10}, {0, 1},
                                 {2, 5},  {6, 9},  {7, 8},  {10, 11}, {1, 3}, {2, 4},  {5, 6},  {9, 10}, {1, 2},
                                 {3, 4},  {5, 7},  {6, 8},  {2, 3},  {4, 5},  {6, 7},  {8, 9},  {3, 4},  {5, 6}};
    for (size_t i = 0; i < sizeof(net) / sizeof(net[0]); ++i)
        swap_if_less(s, base, (size_t)net[i][0], (size_t)net[i][1]);
}

// bidirectional_merge: src[0..len] (two sorted halves) -> dst[0..len]
static void bidirectional_merge(Sorter *s, const size_t *src, size_t *dst, size_t len) {
    size_t half = len / 2;
    ptrdiff_t left = 0, right = (ptrdiff_t)(half), d = 0;
    ptrdiff_t left_rev = (ptrdiff_t)(half) - 1, right_rev = (ptrdiff_t)(len) - 1, d_rev = (ptrdiff_t)(len) - 1;
    for (size_t k = 0; k < half; k++) {
        bool is_l = !less(s, src[(size_t)(right)], src[(size_t)(left)]);
        dst[(size_t)(d++)] = is_l ? src[(size_t)(left)] : src[(size_t)(right)];
        right += !is_l;
        left += is_l;
        bool is_l2 = !less(s, src[(size_t)(right_rev)], src[(size_t)(left_rev)]);
        dst[(size_t)(d_rev--)] = is_l2 ? src[(size_t)(right_rev)] : src[(size_t)(left_rev)];
        right_rev -= is_l2;
        left_rev -= !is_l2;
    }
    ptrdiff_t left_end = left_rev + 1;
    if (len % 2 != 0) {
        bool left_nonempty = left < left_end;
        dst[(size_t)(d)] = left_nonempty ? src[(size_t)(left)] : src[(size_t)(right)];
    }
}

static void small_sort_network(Sorter *s, size_t base, size_t len) {
    if (len < 2) return;
    size_t half = len / 2;
    bool no_merge = len < 18;
    size_t region_base = base, region_len = no_merge ? len : half;
    while (true) {
        size_t presorted = 1;
        if (region_len >= 13) {
            sort13(s, region_base);
            presorted = 13;
        } else if (region_len >= 9) {
            sort9(s, region_base);
            presorted = 9;
        }
        insertion_sort_shift_left(s, region_base, region_len, presorted);
        if (no_merge) return;
        if (region_base != base) break;
        region_base = base + half;
        region_len = len - half;
    }
    size_t dst[32];
    bidirectional_merge(s, s->indices + base, dst, len);
    memcpy(s->indices + base, dst, len * sizeof(*dst));
}

// sort4_stable: v-like `src` at `s` -> dst at `d`
static void sort4_stable(Sorter *s, const size_t *src, size_t start, size_t *dst, size_t d) {
    const bool c1 = less(s, src[start + 1], src[start]);
    const bool c2 = less(s, src[start + 3], src[start + 2]);
    const size_t a = start + c1, b = start + !c1, c = start + 2 + c2, dd = start + 2 + !c2;
    bool c3 = less(s, src[c], src[a]);
    bool c4 = less(s, src[dd], src[b]);
    size_t min = c3 ? c : a;
    size_t max = c4 ? b : dd;
    size_t unknown_left = c3 ? a : (c4 ? c : b);
    size_t unknown_right = c4 ? dd : (c3 ? b : c);
    bool c5 = less(s, src[unknown_right], src[unknown_left]);
    size_t lo = c5 ? unknown_right : unknown_left;
    size_t hi = c5 ? unknown_left : unknown_right;
    dst[d] = src[min];
    dst[d + 1] = src[lo];
    dst[d + 2] = src[hi];
    dst[d + 3] = src[max];
}

static void small_sort_general(Sorter *s, size_t base, size_t len) {
    if (len < 2) return;
    const size_t *vv = s->indices + base;
    size_t scratch[32];
    size_t half = len / 2;
    size_t presorted;
    if (s->rust_size <= 16 && len >= 16) {
        for (size_t side = 0; side < 2; ++side) {
            const size_t off = side * half;
            size_t tmp[8];
            sort4_stable(s, vv, off, tmp, 0);
            sort4_stable(s, vv, off + 4, tmp, 4);
            size_t merged[8];
            bidirectional_merge(s, tmp, merged, 8);
            for (size_t i = 0; i < 8; i++) scratch[off + i] = merged[i];
        }
        presorted = 8;
    } else if (len >= 8) {
        sort4_stable(s, vv, 0, scratch, 0);
        sort4_stable(s, vv, half, scratch, half);
        presorted = 4;
    } else {
        scratch[0] = vv[0];
        scratch[half] = vv[half];
        presorted = 1;
    }
    for (size_t side = 0; side < 2; ++side) {
        const size_t off = side * half;
        size_t desired = off == 0 ? half : len - half;
        for (size_t i = presorted; i < desired; i++) {
            scratch[off + i] = vv[off + i];
            // insert_tail(dst, dst + i) within scratch[off..]
            size_t tail = off + i;
            if (!less(s, scratch[tail], scratch[tail - 1])) continue;
            size_t tmp = scratch[tail];
            size_t j = tail;
            while (true) {
                scratch[j] = scratch[j - 1];
                j--;
                if (j == off) break;
                if (!less(s, tmp, scratch[j - 1])) break;
            }
            scratch[j] = tmp;
        }
    }
    bidirectional_merge(s, scratch, s->indices + base, len);
}

static void small_sort(Sorter *s, size_t base, size_t len) {
    switch (small_kind(s)) {
        case SMALL_NETWORK:
            small_sort_network(s, base, len);
            break;
        case SMALL_GENERAL:
            small_sort_general(s, base, len);
            break;
        case SMALL_FALLBACK:
            if (len >= 2) insertion_sort_shift_left(s, base, len, 1);
            break;
    }
}

static void sift_down(Sorter *s, size_t base, size_t len, size_t node) {
    while (true) {
        size_t child = 2 * node + 1;
        if (child >= len) break;
        if (child + 1 < len) child += less(s, s->indices[base + child], s->indices[base + child + 1]);
        if (!less(s, s->indices[base + node], s->indices[base + child])) break;
        swap_indices(&s->indices[base + node], &s->indices[base + child]);
        node = child;
    }
}

static void heapsort(Sorter *s, size_t base, size_t len) {
    for (size_t i = len + len / 2; i-- > 0;) {
        size_t sift_idx;
        if (i >= len) {
            sift_idx = i - len;
        } else {
            swap_indices(&s->indices[base], &s->indices[base + i]);
            sift_idx = 0;
        }
        sift_down(s, base, i < len ? i : len, sift_idx);
    }
}

static size_t median3(Sorter *s, size_t a, size_t b, size_t c) {
    bool x = less(s, s->indices[a], s->indices[b]);
    bool y = less(s, s->indices[a], s->indices[c]);
    if (x == y) {
        bool z = less(s, s->indices[b], s->indices[c]);
        return (z ^ x) ? c : b;
    }
    return a;
}

static size_t median3_rec(Sorter *s, size_t a, size_t b, size_t c, size_t n) {
    if (n * 8 >= 64) {
        size_t n8 = n / 8;
        a = median3_rec(s, a, a + n8 * 4, a + n8 * 7, n8);
        b = median3_rec(s, b, b + n8 * 4, b + n8 * 7, n8);
        c = median3_rec(s, c, c + n8 * 4, c + n8 * 7, n8);
    }
    return median3(s, a, b, c);
}

static size_t choose_pivot(Sorter *s, size_t base, size_t len) {
    size_t len_div_8 = len / 8;
    size_t a = base, b = base + len_div_8 * 4, c = base + len_div_8 * 7;
    if (len < 64) return median3(s, a, b, c) - base;
    return median3_rec(s, a, b, c, len_div_8) - base;
}

// Partitions use the range [base, base + len), with its pivot at base - 1.
static bool partition_less(const Sorter *s, size_t left, size_t right, bool include_equal) {
    return include_equal ? !less(s, right, left) : less(s, left, right);
}

static size_t partition_lomuto(Sorter *s, size_t base, size_t len, bool include_equal) {
    if (!len) return 0;
    const size_t pivot = s->indices[base - 1];
    const size_t gap_value = s->indices[base];
    size_t count = 0, gap = base;
    for (size_t right = base + 1; right <= base + len; ++right) {
        const size_t value = right == base + len ? gap_value : s->indices[right];
        const bool below = partition_less(s, value, pivot, include_equal);
        const size_t left = base + count;
        s->indices[gap] = s->indices[left];
        s->indices[left] = value;
        gap = right;
        count += below;
    }
    return count;
}

static size_t partition_hoare(Sorter *s, size_t base, size_t len, bool include_equal) {
    if (!len) return 0;
    const size_t pivot = s->indices[base - 1];
    size_t gap_value = 0, gap = 0;
    bool has_gap = false;
    size_t left = base, right = base + len;
    for (;;) {
        while (left < right && partition_less(s, s->indices[left], pivot, include_equal)) ++left;
        do {
            --right;
        } while (left < right && !partition_less(s, s->indices[right], pivot, include_equal));
        if (left >= right) break;
        if (has_gap) s->indices[gap] = s->indices[left];
        else {
            gap_value = s->indices[left];
            has_gap = true;
        }
        gap = right;
        s->indices[left++] = s->indices[right];
    }
    if (has_gap) s->indices[gap] = gap_value;
    return left - base;
}

static size_t partition(Sorter *s, size_t base, size_t len, size_t pivot, bool include_equal) {
    swap_indices(&s->indices[base], &s->indices[base + pivot]);
    const size_t count = s->rust_size <= 96
        ? partition_lomuto(s, base + 1, len - 1, include_equal)
        : partition_hoare(s, base + 1, len - 1, include_equal);
    swap_indices(&s->indices[base], &s->indices[base + count]);
    return count;
}

static void quicksort(Sorter *s, size_t base, size_t len, size_t ancestor_pivot, unsigned limit) {
    const size_t threshold = small_kind(s) == SMALL_FALLBACK ? 16 : 32;
    for (;;) {
        if (len <= threshold) {
            small_sort(s, base, len);
            return;
        }
        if (!limit) {
            heapsort(s, base, len);
            return;
        }
        --limit;
        const size_t pivot = choose_pivot(s, base, len);
        if (ancestor_pivot != SIZE_MAX && !less(s, s->indices[ancestor_pivot], s->indices[base + pivot])) {
            const size_t count = partition(s, base, len, pivot, true);
            base += count + 1;
            len -= count + 1;
            ancestor_pivot = SIZE_MAX;
            continue;
        }
        const size_t count = partition(s, base, len, pivot, false);
        quicksort(s, base, count, ancestor_pivot, limit);
        ancestor_pivot = base + count;
        base += count + 1;
        len -= count + 1;
    }
}

void ts_rust_sort(size_t *indices, size_t len, size_t rust_size, bool rust_copy,
                  TsSortLess compare, void *context) {
    if (len < 2) return;
    Sorter sorter = {indices, rust_size, rust_copy, compare, context};
    if (len <= 20) {
        insertion_sort_shift_left(&sorter, 0, len, 1);
        return;
    }
    size_t run = 2;
    const bool descending = less(&sorter, indices[1], indices[0]);
    while (run < len && less(&sorter, indices[run], indices[run - 1]) == descending) ++run;
    if (run == len) {
        if (descending) {
            for (size_t i = 0; i < len / 2; ++i) swap_indices(&indices[i], &indices[len - i - 1]);
        }
        return;
    }
    unsigned log = 0;
    for (size_t n = len | 1; n > 1; n >>= 1) ++log;
    quicksort(&sorter, 0, len, SIZE_MAX, 2 * log);
}
