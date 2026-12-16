#ifndef MEP_BASE_SORT_TYPED_H
#define MEP_BASE_SORT_TYPED_H

#include <stddef.h>

// SORT_LIKE_STD_DEFINE(name, T, less) defines
//
//     static void name(T *base, size_t n);
//
// the same algorithm as sort.h's sort_like_std (libstdc++'s std::sort:
// introsort, heap sort past the depth limit, final insertion sort), step
// for step, so equal elements end in the same order -- but on values of T
// with `less(a, b)` ("a < b", given two `const T *`) expanded inline. For
// hot paths: sort_like_std pays an indirect call per comparison and a
// size-generic memcpy per move.

#define SORT_LIKE_STD_DEFINE(name, T, less)                                                                     \
    static void name##_insertion(T *b, size_t first, size_t last) {                                             \
        if (first == last) return;                                                                              \
        for (size_t i = first + 1; i != last; ++i) {                                                            \
            T val = b[i];                                                                                       \
            if (less(&val, &b[first])) {                                                                        \
                for (size_t k = i; k > first; --k) b[k] = b[k - 1];                                             \
                b[first] = val;                                                                                 \
            } else {                                                                                            \
                size_t hole = i, next = i - 1;                                                                  \
                while (less(&val, &b[next])) {                                                                  \
                    b[hole] = b[next];                                                                          \
                    hole = next;                                                                                \
                    --next;                                                                                     \
                }                                                                                               \
                b[hole] = val;                                                                                  \
            }                                                                                                   \
        }                                                                                                       \
    }                                                                                                           \
    static void name##_swap(T *b, size_t x, size_t y) {                                                         \
        if (x == y) return;                                                                                     \
        T t = b[x];                                                                                             \
        b[x] = b[y];                                                                                            \
        b[y] = t;                                                                                               \
    }                                                                                                           \
    static void name##_median(T *b, size_t result, size_t x, size_t y, size_t z) {                              \
        if (less(&b[x], &b[y])) {                                                                               \
            if (less(&b[y], &b[z])) name##_swap(b, result, y);                                                  \
            else if (less(&b[x], &b[z])) name##_swap(b, result, z);                                             \
            else name##_swap(b, result, x);                                                                     \
        } else if (less(&b[x], &b[z])) {                                                                        \
            name##_swap(b, result, x);                                                                          \
        } else if (less(&b[y], &b[z])) {                                                                        \
            name##_swap(b, result, z);                                                                          \
        } else {                                                                                                \
            name##_swap(b, result, y);                                                                          \
        }                                                                                                       \
    }                                                                                                           \
    static size_t name##_partition(T *b, size_t first, size_t last, size_t pivot) {                             \
        for (;;) {                                                                                              \
            while (less(&b[first], &b[pivot])) ++first;                                                         \
            --last;                                                                                             \
            while (less(&b[pivot], &b[last])) --last;                                                           \
            if (!(first < last)) return first;                                                                  \
            name##_swap(b, first, last);                                                                        \
            ++first;                                                                                            \
        }                                                                                                       \
    }                                                                                                           \
    static void name##_adjust_heap(T *b, size_t first, size_t hole, size_t len, T value) {                      \
        const size_t top = hole;                                                                                \
        size_t second = hole;                                                                                   \
        while (len >= 1 && second < (len - 1) / 2) {                                                            \
            second = 2 * (second + 1);                                                                          \
            if (less(&b[first + second], &b[first + (second - 1)])) second--;                                   \
            b[first + hole] = b[first + second];                                                                \
            hole = second;                                                                                      \
        }                                                                                                       \
        if ((len & 1) == 0 && len >= 2 && second == (len - 2) / 2) {                                            \
            second = 2 * (second + 1);                                                                          \
            b[first + hole] = b[first + (second - 1)];                                                          \
            hole = second - 1;                                                                                  \
        }                                                                                                       \
        size_t parent = (hole - 1) / 2;                                                                         \
        while (hole > top && less(&b[first + parent], &value)) {                                                \
            b[first + hole] = b[first + parent];                                                                \
            hole = parent;                                                                                      \
            parent = (hole - 1) / 2;                                                                            \
        }                                                                                                       \
        b[first + hole] = value;                                                                                \
    }                                                                                                           \
    static void name##_heap_sort(T *b, size_t first, size_t last) {                                             \
        const size_t len = last - first;                                                                        \
        if (len >= 2) {                                                                                         \
            size_t parent = (len - 2) / 2;                                                                      \
            for (;;) {                                                                                          \
                name##_adjust_heap(b, first, parent, len, b[first + parent]);                                   \
                if (parent == 0) break;                                                                         \
                parent--;                                                                                       \
            }                                                                                                   \
        }                                                                                                       \
        while (last - first > 1) {                                                                              \
            --last;                                                                                             \
            T val = b[last];                                                                                    \
            b[last] = b[first];                                                                                 \
            name##_adjust_heap(b, first, 0, last - first, val);                                                 \
        }                                                                                                       \
    }                                                                                                           \
    static void name##_introsort(T *b, size_t first, size_t last, size_t depth_limit) {                         \
        while (last - first > 16) {                                                                             \
            if (depth_limit == 0) {                                                                             \
                name##_heap_sort(b, first, last);                                                               \
                return;                                                                                         \
            }                                                                                                   \
            --depth_limit;                                                                                      \
            const size_t mid = first + (last - first) / 2;                                                      \
            name##_median(b, first, first + 1, mid, last - 1);                                                  \
            const size_t cut = name##_partition(b, first + 1, last, first);                                     \
            name##_introsort(b, cut, last, depth_limit);                                                        \
            last = cut;                                                                                         \
        }                                                                                                       \
    }                                                                                                           \
    static void name(T *b, size_t n) {                                                                          \
        if (n < 2) return;                                                                                      \
        size_t lg = 0;                                                                                          \
        for (size_t k = n; k > 1; k >>= 1) lg++;                                                                \
        name##_introsort(b, 0, n, lg * 2);                                                                      \
        if (n > 16) {                                                                                           \
            name##_insertion(b, 0, 16);                                                                         \
            for (size_t i = 16; i != n; ++i) {                                                                  \
                T val = b[i];                                                                                   \
                size_t hole = i, next = i - 1;                                                                  \
                while (less(&val, &b[next])) {                                                                  \
                    b[hole] = b[next];                                                                          \
                    hole = next;                                                                                \
                    --next;                                                                                     \
                }                                                                                               \
                b[hole] = val;                                                                                  \
            }                                                                                                   \
        } else {                                                                                                \
            name##_insertion(b, 0, n);                                                                          \
        }                                                                                                       \
    }

#endif
