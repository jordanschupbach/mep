#ifndef MEP_GIT_SHA1_H
#define MEP_GIT_SHA1_H

// SHA-1 (FIPS 180-4) for git object ids. Not a security boundary here:
// git uses it as a content address, and mep only needs to agree with the
// ids git itself computes. (A hardened/collision-detecting variant belongs
// in the Phase 2 crypto module if anything ever needs one.)

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GitSha1 {
    uint32_t h[5];
    uint8_t buf[64];
    size_t buf_len;
    uint64_t total;
} GitSha1;

void git_sha1_init(GitSha1 *s);
void git_sha1_update(GitSha1 *s, const void *data, size_t len);
void git_sha1_final(GitSha1 *s, uint8_t out[20]);
void git_sha1_hash(const void *data, size_t len, uint8_t out[20]);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <array>
#include <cstdint>
#include <string_view>

namespace mep::git {
class Sha1 {
public:
    Sha1() { git_sha1_init(&s_); }
    void Update(const void *data, size_t len) { git_sha1_update(&s_, data, len); }
    void Update(std::string_view s) { Update(s.data(), s.size()); }
    std::array<uint8_t, 20> Final() {
        std::array<uint8_t, 20> out{};
        git_sha1_final(&s_, out.data());
        return out;
    }
    static std::array<uint8_t, 20> Hash(std::string_view s) {
        std::array<uint8_t, 20> out{};
        git_sha1_hash(s.data(), s.size(), out.data());
        return out;
    }

private:
    GitSha1 s_;
};
}  // namespace mep::git
#endif

#endif  // MEP_GIT_SHA1_H
