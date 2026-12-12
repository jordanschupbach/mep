// The mail vault's primitives (mail_crypto.h).

// Must precede every system header: getentropy under -std=c17.
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif

#include "mail_crypto.h"

#include <string.h>

#include "base/fs.h"
#include "mail.h"  // mail_sha256

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#elif defined(__APPLE__)
#include <stdlib.h>  // arc4random_buf
#else
#include <unistd.h>  // getentropy
#endif

bool mail_secure_random(size_t n, Str *out) {
    str_clear(out);
    str_reserve(out, n);
    if (n == 0) return true;
    memset(out->ptr, 0, n);
    out->len = n;
    out->ptr[n] = '\0';
#if defined(_WIN32)
    if (BCryptGenRandom(NULL, (PUCHAR)out->ptr, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0) return true;
#elif defined(__APPLE__)
    arc4random_buf(out->ptr, n);
    return true;
#else
    bool ok = true;
    for (size_t off = 0; off < n && ok; off += 256) {
        const size_t chunk = n - off < 256 ? n - off : 256;  // getentropy's per-call limit
        ok = getentropy(out->ptr + off, chunk) == 0;
    }
    if (ok) return true;
    if (os_random_bytes(out->ptr, n)) return true;  // /dev/urandom
#endif
    // No randomness means no safe key or nonce: refuse rather than guess.
    mail_wipe(out);
    return false;
}

static void wipe_bytes(void *p, size_t n) {
    volatile unsigned char *v = (volatile unsigned char *)p;
    for (size_t i = 0; i < n; i++) v[i] = 0;
}

void mail_wipe(Str *s) {
    if (s->ptr) wipe_bytes(s->ptr, s->len);
    str_clear(s);
}

Str mail_hmac_sha256(StrView key, StrView data) {
    unsigned char k[64];
    memset(k, 0, sizeof(k));
    if (key.len > 64) {
        Str d = mail_sha256(key);
        memcpy(k, d.ptr, d.len);
        mail_wipe(&d);
        str_free(&d);
    } else if (key.len) {
        memcpy(k, key.ptr, key.len);
    }
    Str inner = STR_INIT;
    str_reserve(&inner, 64 + data.len);
    for (size_t i = 0; i < 64; i++) str_push(&inner, (char)(k[i] ^ 0x36));
    str_append(&inner, data);
    Str inner_hash = mail_sha256(str_view(&inner));
    Str outer = STR_INIT;
    str_reserve(&outer, 64 + 32);
    for (size_t i = 0; i < 64; i++) str_push(&outer, (char)(k[i] ^ 0x5c));
    str_append(&outer, str_view(&inner_hash));
    Str mac = mail_sha256(str_view(&outer));
    wipe_bytes(k, sizeof(k));
    mail_wipe(&inner);
    mail_wipe(&inner_hash);
    mail_wipe(&outer);
    str_free(&inner);
    str_free(&inner_hash);
    str_free(&outer);
    return mac;
}

Str mail_pbkdf2_sha256(StrView password, StrView salt, uint32_t iterations, size_t length) {
    Str out = STR_INIT;
    Str s = STR_INIT;
    for (uint32_t block = 1; out.len < length; block++) {
        str_set(&s, salt);
        str_push(&s, (char)((block >> 24) & 0xFF));
        str_push(&s, (char)((block >> 16) & 0xFF));
        str_push(&s, (char)((block >> 8) & 0xFF));
        str_push(&s, (char)(block & 0xFF));
        Str u = mail_hmac_sha256(password, str_view(&s));
        Str t = str_from(str_view(&u));
        for (uint32_t i = 1; i < iterations; i++) {
            Str next = mail_hmac_sha256(password, str_view(&u));
            mail_wipe(&u);
            str_free(&u);
            u = next;
            for (size_t j = 0; j < t.len; j++) t.ptr[j] = (char)(t.ptr[j] ^ u.ptr[j]);
        }
        str_append(&out, str_view(&t));
        mail_wipe(&u);
        mail_wipe(&t);
        str_free(&u);
        str_free(&t);
    }
    mail_wipe(&s);
    str_free(&s);
    if (out.len > length) {
        wipe_bytes(out.ptr + length, out.len - length);
        str_truncate(&out, length);
    }
    return out;
}

static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put_le32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

static uint32_t rotl(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

static void quarter_round(uint32_t *x, int a, int b, int c, int d) {
    x[a] += x[b];
    x[d] = rotl(x[d] ^ x[a], 16);
    x[c] += x[d];
    x[b] = rotl(x[b] ^ x[c], 12);
    x[a] += x[b];
    x[d] = rotl(x[d] ^ x[a], 8);
    x[c] += x[d];
    x[b] = rotl(x[b] ^ x[c], 7);
}

// One 64-byte ChaCha20 keystream block (RFC 8439 section 2.3).
static void chacha_block(const unsigned char key[32], uint32_t counter, const unsigned char nonce[12],
                         unsigned char out[64]) {
    uint32_t s[16];
    s[0] = 0x61707865;
    s[1] = 0x3320646e;
    s[2] = 0x79622d32;
    s[3] = 0x6b206574;
    for (int i = 0; i < 8; i++) s[4 + i] = le32(key + 4 * i);
    s[12] = counter;
    for (int i = 0; i < 3; i++) s[13 + i] = le32(nonce + 4 * i);
    uint32_t x[16];
    memcpy(x, s, sizeof(s));
    for (int i = 0; i < 10; i++) {
        quarter_round(x, 0, 4, 8, 12);
        quarter_round(x, 1, 5, 9, 13);
        quarter_round(x, 2, 6, 10, 14);
        quarter_round(x, 3, 7, 11, 15);
        quarter_round(x, 0, 5, 10, 15);
        quarter_round(x, 1, 6, 11, 12);
        quarter_round(x, 2, 7, 8, 13);
        quarter_round(x, 3, 4, 9, 14);
    }
    for (int i = 0; i < 16; i++) put_le32(out + 4 * i, x[i] + s[i]);
    wipe_bytes(x, sizeof(x));
    wipe_bytes(s, sizeof(s));
}

static Str chacha_xor(const unsigned char key[32], uint32_t counter, const unsigned char nonce[12], StrView in) {
    Str out = str_from(in);
    unsigned char block[64];
    for (size_t off = 0; off < out.len; off += 64) {
        chacha_block(key, counter++, nonce, block);
        const size_t n = out.len - off < 64 ? out.len - off : 64;
        for (size_t i = 0; i < n; i++) out.ptr[off + i] = (char)((unsigned char)out.ptr[off + i] ^ block[i]);
    }
    wipe_bytes(block, sizeof(block));
    return out;
}

// Poly1305 (RFC 8439 section 2.5) with 26-bit limbs: no 128-bit integers needed.
static void poly1305(const unsigned char key[32], StrView msg, unsigned char tag[16]) {
    const uint32_t r0 = le32(key) & 0x3ffffff;
    const uint32_t r1 = (le32(key + 3) >> 2) & 0x3ffff03;
    const uint32_t r2 = (le32(key + 6) >> 4) & 0x3ffc0ff;
    const uint32_t r3 = (le32(key + 9) >> 6) & 0x3f03fff;
    const uint32_t r4 = (le32(key + 12) >> 8) & 0x00fffff;
    const uint32_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
    uint32_t h0 = 0, h1 = 0, h2 = 0, h3 = 0, h4 = 0;
    const unsigned char *m = (const unsigned char *)msg.ptr;
    size_t left = msg.len;
    unsigned char buf[16];
    while (left > 0) {
        uint32_t hibit = 1u << 24;
        const unsigned char *blk = m;
        if (left < 16) {
            memset(buf, 0, sizeof(buf));
            memcpy(buf, m, left);
            buf[left] = 1;
            hibit = 0;
            blk = buf;
        }
        h0 += le32(blk) & 0x3ffffff;
        h1 += (le32(blk + 3) >> 2) & 0x3ffffff;
        h2 += (le32(blk + 6) >> 4) & 0x3ffffff;
        h3 += (le32(blk + 9) >> 6) & 0x3ffffff;
        h4 += (le32(blk + 12) >> 8) | hibit;
        const uint64_t d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 +
                            (uint64_t)h4 * s1;
        uint64_t d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
        uint64_t d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
        uint64_t d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
        uint64_t d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;
        uint32_t c = (uint32_t)(d0 >> 26);
        h0 = (uint32_t)d0 & 0x3ffffff;
        d1 += c;
        c = (uint32_t)(d1 >> 26);
        h1 = (uint32_t)d1 & 0x3ffffff;
        d2 += c;
        c = (uint32_t)(d2 >> 26);
        h2 = (uint32_t)d2 & 0x3ffffff;
        d3 += c;
        c = (uint32_t)(d3 >> 26);
        h3 = (uint32_t)d3 & 0x3ffffff;
        d4 += c;
        c = (uint32_t)(d4 >> 26);
        h4 = (uint32_t)d4 & 0x3ffffff;
        h0 += c * 5;
        c = h0 >> 26;
        h0 &= 0x3ffffff;
        h1 += c;
        const size_t step = left < 16 ? left : 16;
        m += step;
        left -= step;
    }
    // Full carry, then h - p if h >= p (constant time).
    uint32_t c = h1 >> 26;
    h1 &= 0x3ffffff;
    h2 += c;
    c = h2 >> 26;
    h2 &= 0x3ffffff;
    h3 += c;
    c = h3 >> 26;
    h3 &= 0x3ffffff;
    h4 += c;
    c = h4 >> 26;
    h4 &= 0x3ffffff;
    h0 += c * 5;
    c = h0 >> 26;
    h0 &= 0x3ffffff;
    h1 += c;
    uint32_t g0 = h0 + 5;
    c = g0 >> 26;
    g0 &= 0x3ffffff;
    uint32_t g1 = h1 + c;
    c = g1 >> 26;
    g1 &= 0x3ffffff;
    uint32_t g2 = h2 + c;
    c = g2 >> 26;
    g2 &= 0x3ffffff;
    uint32_t g3 = h3 + c;
    c = g3 >> 26;
    g3 &= 0x3ffffff;
    uint32_t g4 = h4 + c - (1u << 26);
    uint32_t mask = (g4 >> 31) - 1;
    g0 &= mask;
    g1 &= mask;
    g2 &= mask;
    g3 &= mask;
    g4 &= mask;
    mask = ~mask;
    h0 = (h0 & mask) | g0;
    h1 = (h1 & mask) | g1;
    h2 = (h2 & mask) | g2;
    h3 = (h3 & mask) | g3;
    h4 = (h4 & mask) | g4;
    h0 = h0 | (h1 << 26);
    h1 = (h1 >> 6) | (h2 << 20);
    h2 = (h2 >> 12) | (h3 << 14);
    h3 = (h3 >> 18) | (h4 << 8);
    uint64_t f = (uint64_t)h0 + le32(key + 16);
    h0 = (uint32_t)f;
    f = (uint64_t)h1 + le32(key + 20) + (f >> 32);
    h1 = (uint32_t)f;
    f = (uint64_t)h2 + le32(key + 24) + (f >> 32);
    h2 = (uint32_t)f;
    f = (uint64_t)h3 + le32(key + 28) + (f >> 32);
    h3 = (uint32_t)f;
    put_le32(tag, h0);
    put_le32(tag + 4, h1);
    put_le32(tag + 8, h2);
    put_le32(tag + 12, h3);
}

static void pad16(Str *s, size_t len) {
    for (size_t i = 0; i < (16 - len % 16) % 16; i++) str_push(s, '\0');
}

static void aead_tag(const unsigned char key[32], const unsigned char nonce[12], StrView aad, StrView ct,
                     unsigned char tag[16]) {
    unsigned char block0[64];
    chacha_block(key, 0, nonce, block0);  // the one-time Poly1305 key
    Str mac_data = str_from(aad);
    pad16(&mac_data, aad.len);
    str_append(&mac_data, ct);
    pad16(&mac_data, ct.len);
    unsigned char lens[16];
    const uint64_t la = aad.len, lc = ct.len;
    for (int i = 0; i < 8; i++) {
        lens[i] = (unsigned char)(la >> (8 * i));
        lens[8 + i] = (unsigned char)(lc >> (8 * i));
    }
    str_append_n(&mac_data, (const char *)lens, 16);
    poly1305(block0, str_view(&mac_data), tag);
    str_free(&mac_data);
    wipe_bytes(block0, sizeof(block0));
}

Str mail_aead_seal(StrView key, StrView nonce, StrView plaintext, StrView aad) {
    if (key.len != 32 || nonce.len != 12) return str_from_cstr("");
    const unsigned char *k = (const unsigned char *)key.ptr;
    const unsigned char *n = (const unsigned char *)nonce.ptr;
    Str ct = chacha_xor(k, 1, n, plaintext);
    unsigned char tag[16];
    aead_tag(k, n, aad, str_view(&ct), tag);
    str_append_n(&ct, (const char *)tag, 16);
    return ct;
}

bool mail_aead_open(StrView key, StrView nonce, StrView sealed, StrView aad, Str *plaintext) {
    if (key.len != 32 || nonce.len != 12 || sealed.len < 16) return false;
    const unsigned char *k = (const unsigned char *)key.ptr;
    const unsigned char *n = (const unsigned char *)nonce.ptr;
    const StrView ct = sv_make(sealed.ptr, sealed.len - 16);
    unsigned char want[16];
    aead_tag(k, n, aad, ct, want);
    unsigned char diff = 0;  // constant-time compare
    for (size_t i = 0; i < 16; i++) diff |= (unsigned char)(want[i] ^ (unsigned char)sealed.ptr[sealed.len - 16 + i]);
    if (diff != 0) return false;
    Str p = chacha_xor(k, 1, n, ct);
    str_free(plaintext);
    *plaintext = p;
    return true;
}
