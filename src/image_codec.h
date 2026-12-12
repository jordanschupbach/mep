#ifndef MEP_IMAGE_CODEC_H
#define MEP_IMAGE_CODEC_H

// Format-sniffing dispatcher over mep's in-house PNG/JPEG/BMP/GIF
// decoders (png_codec.h, jpeg_codec.h, bmp_codec.h, gif_codec.h) --
// see STB_IMAGE_REMOVAL_PLAN.md. Replaces stb_image.h's
// stbi_load/stbi_load_from_memory at every real call site (all of
// which request exactly `desired_channels=4`, so this dispatcher
// always produces RGBA8 like they did).

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// Detects the format from the first bytes of `data` (PNG/JPEG/BMP/GIF
// magic) and decodes into freshly-malloc'd RGBA8 pixels (row-major,
// width*4 bytes per row). Returns NULL on failure (unrecognized
// format or a real decode error) with `*out_error` set; caller frees a
// non-null result with free.
unsigned char *image_codec_decode(const unsigned char *data, size_t len, int *width, int *height, Str *out_error);

// Reads `path` and decodes it the same way. Returns NULL (with
// `*out_error` set) if the file can't be opened or fails to decode.
unsigned char *image_codec_decode_file(const char *path, int *width, int *height, Str *out_error);

// Reads just the pixel dimensions out of an image's header, without
// decoding (or even allocating) a single pixel -- the same four formats
// image_codec_decode sniffs, each of which records its size in a fixed-position
// header field (PNG's IHDR, GIF's logical screen descriptor, BMP's DIB
// header) or an easily-walked marker chain (JPEG's SOF segment).
// Added for org-mode inline images (Buffer::org_image_rows), whose
// layout has to know a figure's native size for every row of every open
// org buffer on every rescan -- far too often to pay for a full decode,
// and the pixels themselves are the renderer's business (it uploads them
// to the GPU once and caches the texture).
//
// Returns false with `*out_error` set on an unrecognized format or a
// truncated/garbled header; `*width`/`*height` are only written on true,
// and a true result is a claim about the header, not a promise that
// image_codec_decode will succeed on the rest of the file.
bool image_codec_dimensions(const unsigned char *data, size_t len, int *width, int *height, Str *out_error);

// Reads `path` and sniffs its header the same way. Note this still reads
// the whole file (like image_codec_decode_file) -- it is the *decode*, not the read,
// that this saves.
bool image_codec_dimensions_file(const char *path, int *width, int *height, Str *out_error);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstddef>
#include <string>

#include "base/cxx_shim.h"

namespace image_codec {
namespace shim_detail {
// The C writes the error only on failure, as the C++ did; keep that.
inline void CopyError(bool failed, Str &e, std::string *out_error) {
    if (failed && out_error) *out_error = mepc::to_std(e);
    str_free(&e);
}
}  // namespace shim_detail
inline unsigned char *Decode(const unsigned char *data, size_t len, int *width, int *height, std::string *out_error) {
    Str e = STR_INIT;
    unsigned char *px = image_codec_decode(data, len, width, height, &e);
    shim_detail::CopyError(px == nullptr, e, out_error);
    return px;
}
inline unsigned char *DecodeFile(const char *path, int *width, int *height, std::string *out_error) {
    Str e = STR_INIT;
    unsigned char *px = image_codec_decode_file(path, width, height, &e);
    shim_detail::CopyError(px == nullptr, e, out_error);
    return px;
}
inline bool Dimensions(const unsigned char *data, size_t len, int *width, int *height, std::string *out_error) {
    Str e = STR_INIT;
    const bool ok = image_codec_dimensions(data, len, width, height, &e);
    shim_detail::CopyError(!ok, e, out_error);
    return ok;
}
inline bool DimensionsFile(const char *path, int *width, int *height, std::string *out_error) {
    Str e = STR_INIT;
    const bool ok = image_codec_dimensions_file(path, width, height, &e);
    shim_detail::CopyError(!ok, e, out_error);
    return ok;
}
}  // namespace image_codec
#endif

#endif  // MEP_IMAGE_CODEC_H
