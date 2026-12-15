#ifndef MEP_BASE_MT19937_H
#define MEP_BASE_MT19937_H

#include <stddef.h>
#include <stdint.h>

// Matches std::mt19937 so migrated workloads keep their seeded input stream.
typedef struct Mt19937 {
    uint32_t state[624];
    size_t next;
} Mt19937;

static inline void mt19937_seed(Mt19937 *rng, uint32_t seed) {
    rng->state[0] = seed;
    for (uint32_t i = 1; i < 624; i++) {
        uint32_t prev = rng->state[i - 1];
        rng->state[i] = UINT32_C(1812433253) * (prev ^ (prev >> 30)) + i;
    }
    rng->next = 624;
}

static inline uint32_t mt19937_next(Mt19937 *rng) {
    if (rng->next == 624) {
        for (size_t i = 0; i < 624; i++) {
            uint32_t word = (rng->state[i] & UINT32_C(0x80000000)) |
                            (rng->state[(i + 1) % 624] & UINT32_C(0x7fffffff));
            rng->state[i] = rng->state[(i + 397) % 624] ^ (word >> 1) ^
                            ((word & 1) ? UINT32_C(0x9908b0df) : 0);
        }
        rng->next = 0;
    }
    uint32_t y = rng->state[rng->next++];
    y ^= y >> 11;
    y ^= (y << 7) & UINT32_C(0x9d2c5680);
    y ^= (y << 15) & UINT32_C(0xefc60000);
    return y ^ (y >> 18);
}

// libstdc++'s std::uniform_int_distribution over std::mt19937 (Lemire's
// nearly divisionless downscaling, the path it takes for a 32-bit
// generator): the same draws and results for any range below 2^32.
static inline uint64_t mt19937_below(Mt19937 *rng, uint32_t range) {
    uint64_t product = (uint64_t)mt19937_next(rng) * range;
    uint32_t low = (uint32_t)product;
    if (low < range) {
        uint32_t threshold = (uint32_t)(0u - range) % range;
        while (low < threshold) {
            product = (uint64_t)mt19937_next(rng) * range;
            low = (uint32_t)product;
        }
    }
    return product >> 32;
}

// std::uniform_int_distribution<int / long>(lo, hi)(rng); hi - lo < 2^32 - 1.
static inline long mt19937_uniform_int(Mt19937 *rng, long lo, long hi) {
    uint64_t span = (uint64_t)hi - (uint64_t)lo;
    if (span == UINT64_C(0xffffffff)) return (long)((uint64_t)lo + mt19937_next(rng));
    return (long)((uint64_t)lo + mt19937_below(rng, (uint32_t)(span + 1)));
}

// std::generate_canonical<double, 53>(rng): two 32-bit draws.
static inline double mt19937_canonical(Mt19937 *rng) {
    double sum = (double)mt19937_next(rng);
    sum += (double)mt19937_next(rng) * 4294967296.0;
    double ret = sum / 18446744073709551616.0;
    if (ret >= 1.0) ret = 0x1.fffffffffffffp-1;
    return ret;
}

// std::uniform_real_distribution<double>(lo, hi)(rng).
static inline double mt19937_uniform_real(Mt19937 *rng, double lo, double hi) {
    return mt19937_canonical(rng) * (hi - lo) + lo;
}

// std::shuffle(first, first + n, rng) as libstdc++ does it (pairs of swap
// positions from one draw while n * n fits the generator's range).
// `swap` exchanges elements i and j of the caller's array.
static inline void mt19937_shuffle(Mt19937 *rng, size_t n, void (*swap)(void *ctx, size_t i, size_t j),
                                   void *ctx) {
    if (n == 0) return;
    const uint64_t urng_range = UINT64_C(0xffffffff);
    if (urng_range / n >= n) {
        size_t i = 1;
        if (n % 2 == 0) {
            swap(ctx, i, (size_t)mt19937_uniform_int(rng, 0, 1));
            i++;
        }
        while (i != n) {
            const uint64_t b0 = (uint64_t)i + 1, b1 = b0 + 1;
            const uint64_t x = (uint64_t)mt19937_uniform_int(rng, 0, (long)(b0 * b1 - 1));
            swap(ctx, i, (size_t)(x / b1));
            i++;
            swap(ctx, i, (size_t)(x % b1));
            i++;
        }
        return;
    }
    for (size_t i = 1; i != n; ++i) swap(ctx, i, (size_t)mt19937_uniform_int(rng, 0, (long)i));
}

#endif
