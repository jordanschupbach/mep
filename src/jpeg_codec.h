#ifndef MEP_JPEG_CODEC_H
#define MEP_JPEG_CODEC_H

// mep's own in-house baseline JPEG codec -- see STB_IMAGE_REMOVAL_PLAN.md
// for the decoder's original writeup. Replaces stb_image.h's JPEG path.
// Decode always produces RGBA8 output (alpha always 255 -- JPEG has no
// alpha channel), matching every real call site's fixed
// `desired_channels=4` request.
//
// Encode was added for ANIMATION_VIDEO_PLAN.md Phase 2, whose Motion-JPEG
// `.mov` export is the first real call site that writes JPEG -- until
// then this really was decode-only. Baseline sequential DCT only
// (Huffman-coded, SOF0) in both directions -- progressive JPEG (SOF2)
// and arithmetic coding remain out of scope, unused by anything in-tree.

#include <stddef.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// Decodes a JPEG file's bytes into freshly-malloc'd RGBA8 pixels
// (row-major, width*4 bytes per row, alpha always 255). Returns NULL
// on failure with `*out_error` set; caller frees a non-null result with
// free.
unsigned char *jpeg_decode(const unsigned char *data, size_t len, int *width, int *height, Str *out_error);

// Encodes pixel data (row-major, `stride_bytes` per row, `comp` channels
// per pixel: 1=gray, 3=RGB, 4=RGBA with alpha silently dropped -- JPEG
// has no alpha channel, so unlike png_encode there is no 2=gray+alpha
// case) into a complete baseline sequential JFIF file, appended to `out`. `quality` is
// 1-100 (IJG-style quantization scaling, clamped). Appends nothing on
// failure (width/height <= 0, or an unsupported `comp`).
void jpeg_encode(int width, int height, int comp, const unsigned char *pixels, int stride_bytes, int quality, Str *out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstddef>
#include <string>

#include "base/cxx_shim.h"

namespace jpeg {
inline unsigned char *Decode(const unsigned char *data, size_t len, int *width, int *height, std::string *out_error) {
    Str e = STR_INIT;
    unsigned char *px = jpeg_decode(data, len, width, height, &e);
    if (!px && out_error) *out_error = mepc::to_std(e);
    str_free(&e);
    return px;
}
inline std::string Encode(int width, int height, int comp, const unsigned char *pixels, int stride_bytes, int quality) {
    Str s = STR_INIT;
    jpeg_encode(width, height, comp, pixels, stride_bytes, quality, &s);
    return mepc::take_std(s);
}
}  // namespace jpeg
#endif

#endif  // MEP_JPEG_CODEC_H
