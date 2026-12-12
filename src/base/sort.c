#include "base/sort.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"

// Bottom-up merge sort with insertion-sorted runs: stable, O(n log n),
// one scratch buffer of n elements.

enum { kRun = 16 };

static void insertion_sort(unsigned char *base, size_t n, size_t size, SortCmp cmp, void *ctx, unsigned char *tmp) {
    for (size_t i = 1; i < n; i++) {
        size_t j = i;
        if (cmp(base + (j - 1) * size, base + i * size, ctx) <= 0) continue;
        memcpy(tmp, base + i * size, size);
        while (j > 0 && cmp(base + (j - 1) * size, tmp, ctx) > 0) {
            memcpy(base + j * size, base + (j - 1) * size, size);
            j--;
        }
        memcpy(base + j * size, tmp, size);
    }
}

void sort_stable(void *base_v, size_t n, size_t size, SortCmp cmp, void *ctx) {
    if (n < 2 || size == 0) return;
    unsigned char *base = (unsigned char *)base_v;
    unsigned char *scratch = (unsigned char *)xmalloc(xmul(n, size));
    for (size_t i = 0; i < n; i += kRun) insertion_sort(base + i * size, n - i < kRun ? n - i : kRun, size, cmp, ctx, scratch);
    unsigned char *src = base, *dst = scratch;
    for (size_t width = kRun; width < n; width *= 2) {
        for (size_t lo = 0; lo < n; lo += 2 * width) {
            size_t mid = lo + width < n ? lo + width : n;
            size_t hi = lo + 2 * width < n ? lo + 2 * width : n;
            size_t a = lo, b = mid, out = lo;
            // <= keeps the left run's element first on ties: stability.
            while (a < mid && b < hi) {
                if (cmp(src + a * size, src + b * size, ctx) <= 0) memcpy(dst + (out++) * size, src + (a++) * size, size);
                else memcpy(dst + (out++) * size, src + (b++) * size, size);
            }
            if (a < mid) memcpy(dst + out * size, src + a * size, (mid - a) * size), out += mid - a;
            if (b < hi) memcpy(dst + out * size, src + b * size, (hi - b) * size);
        }
        unsigned char *t = src;
        src = dst;
        dst = t;
    }
    if (src != base) memcpy(base, src, n * size);
    free(scratch);
}

size_t sort_lower_bound(const void *base, size_t n, size_t size, const void *key, SortCmp cmp, void *ctx) {
    const unsigned char *b = (const unsigned char *)base;
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (cmp(b + mid * size, key, ctx) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

size_t sort_upper_bound(const void *base, size_t n, size_t size, const void *key, SortCmp cmp, void *ctx) {
    const unsigned char *b = (const unsigned char *)base;
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (cmp(b + mid * size, key, ctx) <= 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

// --- libstdc++'s std::sort ---------------------------------------------------------------
//
// A line-for-line port of bits/stl_algo.h's std::sort (__introsort_loop,
// __final_insertion_sort and the heap helpers in bits/stl_heap.h), on raw
// elements. comp(a, b) is "a < b".

typedef struct StdSort {
    char *base;
    size_t size;
    SortCmp cmp;
    void *ctx;
    char *tmp;  // one element of scratch
} StdSort;

#define AT(s, i) ((s)->base + (size_t)(i) * (s)->size)

static bool std_less_at(const StdSort *s, size_t a, size_t b) { return s->cmp(AT(s, a), AT(s, b), s->ctx) < 0; }

static void swap_at(StdSort *s, size_t a, size_t b) {
    if (a == b) return;
    memcpy(s->tmp, AT(s, a), s->size);
    memcpy(AT(s, a), AT(s, b), s->size);
    memcpy(AT(s, b), s->tmp, s->size);
}

static void move_median_to_first(StdSort *s, size_t result, size_t a, size_t b, size_t c) {
    if (std_less_at(s, a, b)) {
        if (std_less_at(s, b, c)) swap_at(s, result, b);
        else if (std_less_at(s, a, c)) swap_at(s, result, c);
        else swap_at(s, result, a);
    } else if (std_less_at(s, a, c)) {
        swap_at(s, result, a);
    } else if (std_less_at(s, b, c)) {
        swap_at(s, result, c);
    } else {
        swap_at(s, result, b);
    }
}

static size_t unguarded_partition(StdSort *s, size_t first, size_t last, size_t pivot) {
    for (;;) {
        while (std_less_at(s, first, pivot)) ++first;
        --last;
        while (std_less_at(s, pivot, last)) --last;
        if (!(first < last)) return first;
        swap_at(s, first, last);
        ++first;
    }
}

// The value at `hole` (already copied into `val`) moved down to its place.
static void unguarded_linear_insert(StdSort *s, size_t last, char *val) {
    size_t next = last - 1;
    while (s->cmp(val, AT(s, next), s->ctx) < 0) {
        memcpy(AT(s, last), AT(s, next), s->size);
        last = next;
        --next;
    }
    memcpy(AT(s, last), val, s->size);
}

static void std_insertion_sort(StdSort *s, size_t first, size_t last, char *val) {
    if (first == last) return;
    for (size_t i = first + 1; i != last; ++i) {
        if (std_less_at(s, i, first)) {
            memcpy(val, AT(s, i), s->size);
            memmove(AT(s, first + 1), AT(s, first), (i - first) * s->size);
            memcpy(AT(s, first), val, s->size);
        } else {
            memcpy(val, AT(s, i), s->size);
            unguarded_linear_insert(s, i, val);
        }
    }
}

static void push_heap(StdSort *s, size_t first, size_t hole, size_t top, const char *value) {
    size_t parent = (hole - 1) / 2;
    while (hole > top && s->cmp(AT(s, first + parent), value, s->ctx) < 0) {
        memcpy(AT(s, first + hole), AT(s, first + parent), s->size);
        hole = parent;
        parent = (hole - 1) / 2;
    }
    memcpy(AT(s, first + hole), value, s->size);
}

static void adjust_heap(StdSort *s, size_t first, size_t hole, size_t len, const char *value) {
    const size_t top = hole;
    size_t second = hole;
    while (len >= 1 && second < (len - 1) / 2) {
        second = 2 * (second + 1);
        if (std_less_at(s, first + second, first + (second - 1))) second--;
        memcpy(AT(s, first + hole), AT(s, first + second), s->size);
        hole = second;
    }
    if ((len & 1) == 0 && len >= 2 && second == (len - 2) / 2) {
        second = 2 * (second + 1);
        memcpy(AT(s, first + hole), AT(s, first + (second - 1)), s->size);
        hole = second - 1;
    }
    push_heap(s, first, hole, top, value);
}

static void heap_sort(StdSort *s, size_t first, size_t last, char *val) {
    const size_t len = last - first;
    if (len >= 2) {  // make_heap
        size_t parent = (len - 2) / 2;
        for (;;) {
            memcpy(val, AT(s, first + parent), s->size);
            adjust_heap(s, first, parent, len, val);
            if (parent == 0) break;
            parent--;
        }
    }
    while (last - first > 1) {  // sort_heap
        --last;
        memcpy(val, AT(s, last), s->size);
        memcpy(AT(s, last), AT(s, first), s->size);
        adjust_heap(s, first, 0, last - first, val);
    }
}

static void introsort_loop(StdSort *s, size_t first, size_t last, size_t depth_limit, char *val) {
    while (last - first > 16) {
        if (depth_limit == 0) {
            heap_sort(s, first, last, val);
            return;
        }
        --depth_limit;
        const size_t mid = first + (last - first) / 2;
        move_median_to_first(s, first, first + 1, mid, last - 1);
        const size_t cut = unguarded_partition(s, first + 1, last, first);
        introsort_loop(s, cut, last, depth_limit, val);
        last = cut;
    }
}

void sort_like_std(void *base, size_t n, size_t size, SortCmp cmp, void *ctx) {
    if (n < 2 || size == 0) return;
    char small[64];
    char *tmp = size * 2 <= sizeof small ? small : (char *)xmalloc(size * 2);
    StdSort s = {(char *)base, size, cmp, ctx, tmp};
    char *val = tmp + size;
    size_t lg = 0;
    for (size_t k = n; k > 1; k >>= 1) lg++;
    introsort_loop(&s, 0, n, lg * 2, val);
    if (n > 16) {
        std_insertion_sort(&s, 0, 16, val);
        for (size_t i = 16; i != n; ++i) {
            memcpy(val, AT(&s, i), size);
            unguarded_linear_insert(&s, i, val);
        }
    } else {
        std_insertion_sort(&s, 0, n, val);
    }
    if (tmp != small) free(tmp);
}

// std::nth_element: bits/stl_algo.h's __introselect, with __heap_select
// (make_heap, then __pop_heap for each smaller element past `middle`).
static void heap_select(StdSort *s, size_t first, size_t middle, size_t last, char *val) {
    const size_t len = middle - first;
    if (len >= 2) {  // make_heap
        size_t parent = (len - 2) / 2;
        for (;;) {
            memcpy(val, AT(s, first + parent), s->size);
            adjust_heap(s, first, parent, len, val);
            if (parent == 0) break;
            parent--;
        }
    }
    for (size_t i = middle; i < last; ++i) {
        if (std_less_at(s, i, first)) {  // pop_heap(first, middle, i)
            memcpy(val, AT(s, i), s->size);
            memcpy(AT(s, i), AT(s, first), s->size);
            adjust_heap(s, first, 0, len, val);
        }
    }
}

void nth_element_like_std(void *base, size_t n, size_t nth, size_t size, SortCmp cmp, void *ctx) {
    if (n == 0 || nth >= n || size == 0) return;
    char small[64];
    char *tmp = size * 2 <= sizeof small ? small : (char *)xmalloc(size * 2);
    StdSort s = {(char *)base, size, cmp, ctx, tmp};
    char *val = tmp + size;
    size_t depth_limit = 0;
    for (size_t k = n; k > 1; k >>= 1) depth_limit++;
    depth_limit *= 2;
    size_t first = 0, last = n;
    bool done = false;
    while (last - first > 3) {
        if (depth_limit == 0) {
            heap_select(&s, first, nth + 1, last, val);
            swap_at(&s, first, nth);  // the nth largest into its final place
            done = true;
            break;
        }
        --depth_limit;
        const size_t mid = first + (last - first) / 2;
        move_median_to_first(&s, first, first + 1, mid, last - 1);
        const size_t cut = unguarded_partition(&s, first + 1, last, first);
        if (cut <= nth) first = cut;
        else last = cut;
    }
    if (!done) std_insertion_sort(&s, first, last, val);
    if (tmp != small) free(tmp);
}

#undef AT
