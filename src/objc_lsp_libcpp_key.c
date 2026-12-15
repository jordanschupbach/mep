// Adapted from LLVM libc++ __functional/hash.h.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// See third_party_licenses/LLVM-libcxx-LICENSE.txt.
// CityHash variant used by 64-bit libc++ string hashing. Preserve existing
// Objective-C executable cache paths, including libc++'s short-input ABI.
#include "objc_lsp_cli.h"

#include <string.h>

static const uint64_t k0 = UINT64_C(0xc3a5c85c97cb3127);
static const uint64_t k1 = UINT64_C(0xb492b66fbe98f273);
static const uint64_t k2 = UINT64_C(0x9ae16a3b2f90404f);
static const uint64_t k3 = UINT64_C(0xc949d7c7509e6557);

static uint64_t word64(const char *bytes) {
    uint64_t word;
    memcpy(&word, bytes, sizeof word);
    return word;
}

static uint32_t word32(const char *bytes) {
    uint32_t word;
    memcpy(&word, bytes, sizeof word);
    return word;
}

static uint64_t rotate(uint64_t value, unsigned bits) {
    return (value >> bits) | (value << (64 - bits));
}

static uint64_t mix(uint64_t word) {
    return word ^ (word >> 47);
}

static uint64_t hash_pair(uint64_t first, uint64_t second) {
    const uint64_t multiplier = UINT64_C(0x9ddfea08eb382d69);
    return mix((second ^ mix((first ^ second) * multiplier)) * multiplier) * multiplier;
}

static uint64_t hash_short(const char *bytes, size_t count) {
    if (count > 8) {
        uint64_t last = word64(bytes + count - 8);
        return hash_pair(word64(bytes), rotate(last + count, (unsigned)count)) ^ last;
    }
    if (count >= 4) {
        uint32_t first = word32(bytes);
#ifdef MEP_OBJC_LIBCPP_FIXED_CITYHASH
        uint64_t prefix = (uint64_t)first << 3;
#else
        uint64_t prefix = (uint32_t)(first << 3);
#endif
        return hash_pair(count + prefix, word32(bytes + count - 4));
    }
    if (!count) return k2;
    const unsigned char *data = (const unsigned char *)bytes;
    uint64_t first_middle = data[0] + ((uint64_t)data[count / 2] << 8);
    uint64_t last = count + ((uint64_t)data[count - 1] << 2);
    return mix(first_middle * k2 ^ last * k3) * k2;
}

static uint64_t hash_medium(const char *bytes, size_t count) {
    uint64_t a = word64(bytes) * k1;
    uint64_t b = word64(bytes + 8);
    uint64_t c = word64(bytes + count - 8) * k2;
    uint64_t d = word64(bytes + count - 16) * k0;
    return hash_pair(rotate(a - b, 43) + rotate(c, 30) + d,
                     a + rotate(b ^ k3, 20) - c + count);
}

typedef struct HashPair {
    uint64_t first, second;
} HashPair;

static HashPair hash_half(uint64_t prefix, uint64_t middle, uint64_t end, uint64_t suffix) {
    uint64_t initial = prefix + middle;
    uint64_t total = initial + end;
    return (HashPair){total + suffix, rotate(prefix + suffix, 52) + rotate(prefix, 37) +
                                    rotate(prefix + middle, 7) + rotate(total, 31)};
}

static uint64_t hash_two_halves(const char *bytes, size_t count) {
    uint64_t end = word64(bytes + 24);
    uint64_t prefix = word64(bytes) + (count + word64(bytes + count - 16)) * k0;
    HashPair first = hash_half(prefix, word64(bytes + 8), word64(bytes + 16), end);
    prefix = word64(bytes + 16) + word64(bytes + count - 32);
    end += word64(bytes + count - 8);
    HashPair second = hash_half(prefix, word64(bytes + count - 24), word64(bytes + count - 16), end);
    uint64_t mixed = mix((first.first + second.second) * k2 + (second.first + first.second) * k0);
    return mix(mixed * k0 + first.second) * k2;
}

static HashPair seeded_block(const char *bytes, uint64_t first, uint64_t second) {
    uint64_t prefix = first + word64(bytes);
    uint64_t last = word64(bytes + 24);
    uint64_t total = prefix + word64(bytes + 8) + word64(bytes + 16);
    return (HashPair){total + last, rotate(second + prefix + last, 21) + rotate(total, 44) + prefix};
}

static uint64_t hash_long(const char *bytes, size_t count) {
    const char *end = bytes + count;
    uint64_t x = word64(end - 40);
    uint64_t y = word64(end - 16) + word64(end - 56);
    uint64_t z = hash_pair(word64(end - 48) + count, word64(end - 24));
    HashPair left = seeded_block(end - 64, count, z);
    HashPair right = seeded_block(end - 32, y + k1, x);
    x = x * k1 + word64(bytes);

    for (size_t remaining = (count - 1) & ~(size_t)63; remaining; remaining -= 64, bytes += 64) {
        x = rotate(x + y + left.first + word64(bytes + 8), 37) * k1;
        y = rotate(y + left.second + word64(bytes + 48), 42) * k1;
        x ^= right.second;
        y += left.first + word64(bytes + 40);
        z = rotate(z + right.first, 33) * k1;
        left = seeded_block(bytes, left.second * k1, x + right.first);
        right = seeded_block(bytes + 32, z + right.second, y + word64(bytes + 16));
        uint64_t previous_x = x;
        x = z;
        z = previous_x;
    }
    return hash_pair(hash_pair(left.first, right.first) + mix(y) * k1 + z,
                     hash_pair(left.second, right.second) + x);
}

uint64_t objc_run_cache_key(StrView source) {
    if (source.len <= 16) return hash_short(source.ptr, source.len);
    if (source.len <= 32) return hash_medium(source.ptr, source.len);
    if (source.len <= 64) return hash_two_halves(source.ptr, source.len);
    return hash_long(source.ptr, source.len);
}
