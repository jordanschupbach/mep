#ifndef MEP_ZSTD_DECODE_H
#define MEP_ZSTD_DECODE_H

// mep's own Zstandard (RFC 8878) decompressor -- decode only, no
// dictionaries. Written for Blender's compressed .blend files (Blender >=
// 3.0 writes zstd when "Compress" is on, as several frames followed by a
// skippable seek-table frame), but container-agnostic: give it any
// sequence of zstd and skippable frames.
//
// Supports every block type (raw, RLE, compressed), all literal section
// types (raw, RLE, Huffman 1- and 4-stream, treeless/repeat), all
// sequence table modes (predefined, RLE, FSE, repeat) and verifies the
// optional XXH64 content checksum. Frames that need a dictionary
// (Dictionary_ID != 0) are rejected.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// True if `data` starts with a zstd frame magic number (0xFD2FB528) or a
// skippable frame magic (0x184D2A5?).
bool zstd_looks_like(const unsigned char *data, size_t len);

// Decompresses every frame in data[0..len) and appends the result to
// `out`. Returns false and sets *error (when given) on malformed input;
// `out` then holds whatever was decoded before the error.
// `max_output` bounds the total output size as a guard against
// decompression bombs (0 = no limit).
bool zstd_decompress(const unsigned char *data, size_t len, Str *out, Str *error, size_t max_output);

// XXH64 of data[0..len) with the given seed (exposed for tests).
uint64_t zstd_xxh64(const unsigned char *data, size_t len, uint64_t seed);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstddef>
#include <cstdint>
#include <string>

#include "base/cxx_shim.h"

namespace zstd {
inline bool LooksLikeZstd(const unsigned char *data, size_t len) { return zstd_looks_like(data, len); }
inline bool Decompress(const unsigned char *data, size_t len, std::string &out, std::string *error = nullptr,
                       size_t max_output = 0) {
    Str o = str_from(mepc::sv(out));  // appended to, as the C++ did
    Str e = STR_INIT;
    const bool ok = zstd_decompress(data, len, &o, error ? &e : nullptr, max_output);
    out = mepc::take_std(o);
    if (error && !ok) *error = mepc::to_std(e);
    str_free(&e);
    return ok;
}
inline uint64_t Xxh64(const unsigned char *data, size_t len, uint64_t seed) { return zstd_xxh64(data, len, seed); }
}  // namespace zstd
#endif

#endif  // MEP_ZSTD_DECODE_H
