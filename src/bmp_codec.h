#ifndef MEP_BMP_CODEC_H
#define MEP_BMP_CODEC_H

// mep's own in-house BMP decoder -- see STB_IMAGE_REMOVAL_PLAN.md for
// the full writeup. Replaces stb_image.h's BMP path. Decode only (no
// call site ever writes BMP). Always produces RGBA8 output, matching
// every real call site's fixed `desired_channels=4` request.
//
// Scope (STB_IMAGE_REMOVAL_PLAN.md Scoping decision 3): uncompressed
// `BI_RGB` only, 24-bit (no alpha, output alpha forced to 255) or
// 32-bit (alpha channel present). RLE-compressed BMP (`BI_RLE8`/
// `BI_RLE4`) is out of scope -- a legacy format essentially never
// produced by modern tools.

#include <stddef.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// Decodes a BMP file's bytes into freshly-malloc'd RGBA8 pixels
// (row-major, top-to-bottom, width*4 bytes per row -- BMP's own
// bottom-up row order, or top-down for a negative-height header, is
// normalized away here). Returns NULL on failure with `*out_error`
// set (when given); caller frees a non-null result with free.
unsigned char *bmp_decode(const unsigned char *data, size_t len, int *width, int *height, Str *out_error);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstddef>
#include <string>

#include "base/cxx_shim.h"

namespace bmp {
inline unsigned char *Decode(const unsigned char *data, size_t len, int *width, int *height, std::string *out_error) {
    Str e = STR_INIT;
    unsigned char *px = bmp_decode(data, len, width, height, &e);
    if (!px && out_error) *out_error = mepc::to_std(e);
    str_free(&e);
    return px;
}
}  // namespace bmp
#endif

#endif  // MEP_BMP_CODEC_H
