#ifndef MEP_MAIL_CRYPTO_H
#define MEP_MAIL_CRYPTO_H

// The mail vault's primitives (mail_net.c's "vault" secret store): an
// encrypted file of account secrets for machines with no OS credential
// store (Linux without a Secret Service keyring), unlocked with a master
// passphrase. Standard constructions only, each checked against its RFC's
// test vectors in mail_test.c:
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

#endif  // MEP_MAIL_CRYPTO_H
