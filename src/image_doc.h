#ifndef MEP_IMAGE_DOC_H
#define MEP_IMAGE_DOC_H



#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

typedef struct ImageData {
    unsigned char *pixels;  // RGBA8, owned (free)
    int width, height;
    Str error;
} ImageData;

void image_data_init(ImageData *img);
void image_data_free(ImageData *img);
/** @brief Decodes PNG/JPEG/BMP/GIF bytes into `img` (replacing its pixels); false with `img->error` set. */
bool image_data_load(ImageData *img, const unsigned char *bytes, size_t len);
/** @brief Copies a width*height RGBA8 buffer of `len` bytes into `img`; false ("bad pixel buffer") on a size mismatch. */
bool image_data_load_rgba(ImageData *img, const unsigned char *rgba, size_t len, int width, int height);

// Extension check (case-insensitive) for the raster formats image_codec
// supports: png, jpg/jpeg, bmp, gif.
/**
 * @brief Checks whether a path's extension names a raster format this module can decode.
 * @param path File path (or bare filename) to check.
 * @return true if the extension (case-insensitive) is png, jpg, jpeg, bmp, or gif.
 */
bool image_is_path(StrView path);
// What opens in the image viewer (ed_load_file, the file tree's image
// gallery): the formats above, SVG (rasterized, svg_raster.h), and other
// still-image formats the in-house codecs don't read, which the viewer
// converts with ffmpeg when it is installed (IsConvertedImagePath).
bool image_is_viewer_path(StrView path);
// Whether the extension is SVG (.svg / .svgz is not -- it is gzipped).
bool image_is_svg_path(StrView path);
// Still-image formats only ffmpeg reads here: webp, tiff, ico, tga, the
// netpbm family, qoi, avif, heic/heif, jxl, jp2, exr, dds, psd.
bool image_is_converted_path(StrView path);
// Decodes a standard base64 string (the wasm build's /read-binary bridge
// response body, see the comment above mep_js_read_file_binary in
// pure_c/editor_impl_1.c) into raw bytes. Returns false on malformed input
// -- callers treat that the same as "file didn't decode".
/**
 * @brief Decodes a standard base64-encoded string into raw bytes.
 * @param b64 The base64-encoded input string (whitespace and '=' padding are tolerated).
 * @return False if the input contains characters outside the base64 alphabet.
 */
/* Appends the decoded bytes to `out`; false (appending nothing) on malformed input. */
bool image_base64_decode(StrView b64, Str *out);

#endif  // MEP_IMAGE_DOC_H
