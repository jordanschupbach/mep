#ifndef MEP_TS_GENERATE_RUST_SORT_C_H
#define MEP_TS_GENERATE_RUST_SORT_C_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef bool (*TsSortLess)(void *context, size_t left, size_t right);

// Reorder the indices using Rust's unstable sort and its original element
// layout parameters. The comparator receives index values, not positions.
void ts_rust_sort(size_t *indices, size_t len, size_t rust_size, bool rust_copy,
                  TsSortLess less, void *context);

#ifdef __cplusplus
}
#endif
#endif
