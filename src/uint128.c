#include "uint128.h"

#include <assert.h>

MepU128 mep_u128_limit(unsigned bits, bool inclusive_power) {
    assert(bits <= 128 && (!inclusive_power || bits < 128));
    MepU128 value = {0};
    const unsigned full_words = bits / 32;
    const uint32_t high_bit = UINT32_C(1) << (bits % 32);
    if (inclusive_power) {
        value.words[full_words] = high_bit;
    } else {
        for (unsigned i = 0; i < full_words; ++i) value.words[i] = UINT32_MAX;
        if (full_words < 4) value.words[full_words] = high_bit - 1;
    }
    return value;
}

bool mep_u128_append(MepU128 *value, uint32_t radix, uint32_t digit, MepU128 limit) {
    MepU128 next;
    uint64_t carry = digit;
    for (unsigned i = 0; i < 4; ++i) {
        const uint64_t word = (uint64_t)value->words[i] * radix + carry;
        next.words[i] = (uint32_t)word;
        carry = word >> 32;
    }
    if (carry) return false;
    for (int i = 3; i >= 0; --i) {
        if (next.words[i] > limit.words[i]) return false;
        if (next.words[i] < limit.words[i]) break;
    }
    *value = next;
    return true;
}

bool mep_u128_is_zero(MepU128 value) {
    return (value.words[0] | value.words[1] | value.words[2] | value.words[3]) == 0;
}

uint32_t mep_u128_divide(MepU128 *value, uint32_t divisor) {
    assert(divisor != 0);
    uint64_t remainder = 0;
    for (int i = 3; i >= 0; --i) {
        const uint64_t word = (remainder << 32) | value->words[i];
        value->words[i] = (uint32_t)(word / divisor);
        remainder = word % divisor;
    }
    return (uint32_t)remainder;
}
