#ifndef MEP_MAIL_CRYPTO_H
#define MEP_MAIL_CRYPTO_H

// The mail vault's primitives (mail_net.c's "vault" secret store): an
// encrypted file of account secrets for machines with no OS credential
// store (Linux without a Secret Service keyring), unlocked with a master
// passphrase. Standard constructions only, each checked against its RFC's
// test vectors in mail_test.cpp:
//
//   * ChaCha20-Poly1305 AEAD (RFC 8439) -- authenticated encryption, so a
//     wrong passphrase or a tampered file is detected, never decrypted to
//     garbage;
//   * PBKDF2-HMAC-SHA256 (RFC 8018 / RFC 7914 vectors) -- turns the
//     passphrase into the key, slowly on purpose;
//   * the OS random generator (getentropy / arc4random / BCryptGenRandom)
//     for salts, nonces and OAuth state.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Replaces `*out` with `n` bytes from the operating system's cryptographic random generator.
 * @return False (and `*out` emptied) when there is no secure source: no safe key or nonce, so callers refuse.
 */
bool mail_secure_random(size_t n, Str *out);
/** @brief HMAC-SHA256 (RFC 2104): 32 raw bytes. */
Str mail_hmac_sha256(StrView key, StrView data);
/** @brief PBKDF2 with HMAC-SHA256: `length` bytes from `password`, `salt`, `iterations`. */
Str mail_pbkdf2_sha256(StrView password, StrView salt, uint32_t iterations, size_t length);
/** @brief ChaCha20-Poly1305 encryption: ciphertext followed by the 16-byte tag. `key` 32 bytes, `nonce` 12; "" otherwise. */
Str mail_aead_seal(StrView key, StrView nonce, StrView plaintext, StrView aad);
/** @brief Verifies and decrypts mail_aead_seal's output into `*plaintext`; false (and it untouched) if anything was altered. */
bool mail_aead_open(StrView key, StrView nonce, StrView sealed, StrView aad, Str *plaintext);
/** @brief Overwrites a string's bytes, then empties it (best effort against lingering secrets). */
void mail_wipe(Str *s);

#ifdef __cplusplus
}
#endif

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#ifdef __cplusplus
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

#include "base/cxx_shim.h"

namespace mail {

/** @brief `n` bytes from the operating system's cryptographic random generator; throws when there is none. */
inline std::string SecureRandom(size_t n) {
    ::Str s = STR_INIT;
    if (!mail_secure_random(n, &s)) {
        str_free(&s);
        throw std::runtime_error("no secure random source");
    }
    return mepc::take_std(s);
}

inline std::string HmacSha256(std::string_view key, std::string_view data) {
    ::Str s = mail_hmac_sha256(mepc::sv(key), mepc::sv(data));
    return mepc::take_std(s);
}

inline std::string Pbkdf2Sha256(std::string_view password, std::string_view salt, uint32_t iterations, size_t length) {
    ::Str s = mail_pbkdf2_sha256(mepc::sv(password), mepc::sv(salt), iterations, length);
    std::string out = mepc::to_std(s);
    mail_wipe(&s);
    str_free(&s);
    return out;
}

inline std::string AeadSeal(std::string_view key, std::string_view nonce, std::string_view plaintext, std::string_view aad) {
    ::Str s = mail_aead_seal(mepc::sv(key), mepc::sv(nonce), mepc::sv(plaintext), mepc::sv(aad));
    return mepc::take_std(s);
}

inline bool AeadOpen(std::string_view key, std::string_view nonce, std::string_view sealed, std::string_view aad,
                     std::string *plaintext) {
    ::Str s = STR_INIT;
    const bool ok = mail_aead_open(mepc::sv(key), mepc::sv(nonce), mepc::sv(sealed), mepc::sv(aad), &s);
    if (ok) *plaintext = mepc::to_std(s);
    mail_wipe(&s);
    str_free(&s);
    return ok;
}

/** @brief Overwrites a string's bytes before it is released (best effort against lingering secrets). */
inline void Wipe(std::string *s) {
    volatile char *p = s->data();
    for (size_t i = 0; i < s->size(); i++) p[i] = 0;
    s->clear();
}

}  // namespace mail
#endif

#endif  // MEP_MAIL_CRYPTO_H
