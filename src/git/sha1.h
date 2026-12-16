#ifndef MEP_GIT_SHA1_H
#define MEP_GIT_SHA1_H

// SHA-1 (FIPS 180-4) for git object ids. Not a security boundary here:
// git uses it as a content address, and mep only needs to agree with the
// ids git itself computes. (A hardened/collision-detecting variant belongs
// in the Phase 2 crypto module if anything ever needs one.)

#include <stddef.h>
#include <stdint.h>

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

#endif  // MEP_GIT_SHA1_H
