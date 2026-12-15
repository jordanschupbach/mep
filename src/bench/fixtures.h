#ifndef MEP_BENCH_FIXTURES_H
#define MEP_BENCH_FIXTURES_H

#include "base/str.h"

#ifndef MEP_SOURCE_DIR
#define MEP_SOURCE_DIR "."
#endif

#ifdef __cplusplus
extern "C" {
#endif

Str bench_repo_path(StrView relative);
Str bench_read_file_or_empty(const char *path);
StrList bench_split_lines(StrView text);
Str bench_join_lines(const StrView *lines, size_t count);
StrList bench_grow_lines(const StrView *lines, size_t count, size_t target);
StrList bench_prose_lines(size_t count);

typedef struct BenchRng {
    uint64_t state;
} BenchRng;

#define BENCH_RNG_INIT {UINT64_C(0x9e3779b97f4a7c15)}

static inline uint64_t bench_rng_next(BenchRng *rng) {
    uint64_t state = rng->state;
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return rng->state = state;
}

static inline size_t bench_rng_below(BenchRng *rng, size_t n) {
    return n ? bench_rng_next(rng) % n : 0;
}

#ifdef __cplusplus
}
#endif

#endif
