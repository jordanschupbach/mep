#ifndef MEP_BASE_MAP_H
#define MEP_BASE_MAP_H

// Hash maps (C_MIGRATION_PLAN.md Stage 1): what std::unordered_map and,
// for iteration in key order, std::map were.
//
// StrMap is keyed by strings (copied in), IntMap by 64-bit integers. The
// value type is fixed per map by its size, given to init; get/put hand
// back a pointer to the value's slot:
//
//     StrMap m;
//     strmap_init(&m, sizeof(int));
//     *(int *)strmap_put(&m, SV_LIT("x"), NULL) = 1;
//     int *x = (int *)strmap_get(&m, SV_LIT("x"));
//     strmap_free(&m);
//
// Entries are kept densely, in insertion order: index 0 .. len-1 is a
// stable, deterministic iteration (unlike std::unordered_map's). Removing
// an entry moves the last one into its place. A slot pointer is valid
// until the next put or remove. For key order, *_sorted_order returns the
// entry indices sorted by key (bytewise, as std::map<std::string> was).
//
// The map does not own what values point to: free those first.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// One implementation for both key kinds.
typedef struct HashCore {
    size_t value_size;
    bool int_keys;          // IntMap: keys live in int_keys_v, not keys/key_lens
    size_t len, cap;        // entries in use / allocated
    char **keys;            // StrMap: each malloc'd, NUL-terminated
    size_t *key_lens;
    uint64_t *int_keys_v;   // IntMap
    uint64_t *hashes;
    unsigned char *values;  // cap * value_size bytes
    size_t *index;          // open-addressed: 0 empty, SIZE_MAX deleted, else entry + 1
    size_t index_cap;       // a power of two, or 0
    size_t index_used;      // live + deleted marks
} HashCore;

typedef struct StrMap {
    HashCore core;
} StrMap;

typedef struct IntMap {
    HashCore core;
} IntMap;

void strmap_init(StrMap *m, size_t value_size);
void strmap_free(StrMap *m);
void strmap_clear(StrMap *m);
static inline size_t strmap_len(const StrMap *m) { return m->core.len; }
/** @brief The value slot for `key`, or NULL. */
void *strmap_get(const StrMap *m, StrView key);
static inline bool strmap_has(const StrMap *m, StrView key) { return strmap_get(m, key) != NULL; }
/** @brief The slot for `key`, created zeroed if new (`*added` says which, if non-NULL). */
void *strmap_put(StrMap *m, StrView key, bool *added);
/** @brief Removes `key`, first copying its value to `out` if non-NULL; false if absent. */
bool strmap_remove(StrMap *m, StrView key, void *out);
/** @brief Entry `i`'s key / value slot, for 0 <= i < len. */
StrView strmap_key_at(const StrMap *m, size_t i);
void *strmap_value_at(const StrMap *m, size_t i);
/** @brief A malloc'd array of the len entry indices in key order (caller frees). */
size_t *strmap_sorted_order(const StrMap *m);

void intmap_init(IntMap *m, size_t value_size);
void intmap_free(IntMap *m);
void intmap_clear(IntMap *m);
static inline size_t intmap_len(const IntMap *m) { return m->core.len; }
void *intmap_get(const IntMap *m, uint64_t key);
static inline bool intmap_has(const IntMap *m, uint64_t key) { return intmap_get(m, key) != NULL; }
void *intmap_put(IntMap *m, uint64_t key, bool *added);
bool intmap_remove(IntMap *m, uint64_t key, void *out);
uint64_t intmap_key_at(const IntMap *m, size_t i);
void *intmap_value_at(const IntMap *m, size_t i);
/** @brief Entry indices in ascending key order, as unsigned 64-bit numbers (caller frees). */
size_t *intmap_sorted_order(const IntMap *m);

#ifdef __cplusplus
}
#endif

#endif  // MEP_BASE_MAP_H
