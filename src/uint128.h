#ifndef MEP_UINT128_H
#define MEP_UINT128_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Four 32-bit words, least significant first.
typedef struct MepU128 {
    uint32_t words[4];
} MepU128;

// Returns 2^bits - 1 for bits in [0, 128], or 2^bits if inclusive_power
// is true and bits is below 128.
MepU128 mep_u128_limit(unsigned bits, bool inclusive_power);

// Appends a digit in the given radix, leaving value unchanged on overflow
// or if the result exceeds limit.
bool mep_u128_append(MepU128 *value, uint32_t radix, uint32_t digit, MepU128 limit);
bool mep_u128_is_zero(MepU128 value);

// Divides value by a nonzero divisor and returns the remainder.
uint32_t mep_u128_divide(MepU128 *value, uint32_t divisor);

#ifdef __cplusplus
}
#endif

#endif
