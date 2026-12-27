#ifndef MEP_PNG_CODEC_H
#define MEP_PNG_CODEC_H

// mep's own in-house PNG decoder/encoder -- see
// STB_IMAGE_REMOVAL_PLAN.md for the full writeup. Replaces stb_image.h's
// PNG path (a subset of gfx/backend_native_renderer2d.cpp's/
// image_doc.cpp's stbi_load*) and stb_image_write.h's stbi_write_png*.
// Decoding always produces RGBA8 output regardless of the source PNG's
// own color type/bit depth, matching every real call site's own
// `desired_channels=4` request (see that plan's Phase 1 survey -- no
// caller ever reads the original channel count back). Compression uses
// deflate.h's zlib-wrapped codec (Scoping decision 1: PNG's IDAT chunks
// are RFC 1950 zlib streams, the exact format MINIZ_REMOVAL_PLAN.md's
// codec already produces/consumes).
//
// Supports: color types 0/2/3/4/6 (grayscale, truecolor, indexed,
// grayscale+alpha, truecolor+alpha), bit depths 1/2/4/8/16, tRNS
// transparency (both the indexed per-palette-entry form and the
// grayscale/truecolor single-transparent-value form), multi-chunk IDAT
// concatenation. Does NOT support Adam7 interlacing (rejected with an
// error -- see that plan's Scoping decision, no real-world fixture
// needs it).

#include <stddef.h>

#include "base/str.h"

// Decodes a PNG file's bytes into freshly-malloc'd RGBA8 pixels
// (row-major, no row padding -- width*4 bytes per row). Returns NULL
// on failure with `*out_error` set (when given); caller frees a non-null result with
// free (matches stbi_image_free's contract).
unsigned char *png_decode(const unsigned char *data, size_t len, int *width, int *height, Str *out_error);

/**
 * @brief Undoes one scanline's filter (PNG spec section 6): `n` filtered bytes to `out`, given the unfiltered row
 * above (`prior`, zeros for the first) and the bytes per pixel. false: no such filter type.
 */
bool png_unfilter_row(int type, const unsigned char *filt, const unsigned char *prior, size_t n, size_t bpp,
                      unsigned char *out);

// Encodes pixel data (row-major, `stride_bytes` per row, `comp` channels
// per pixel: 1=gray, 2=gray+alpha, 3=RGB, 4=RGBA, all at 8 bits/channel)
// into a complete, ready-to-write PNG file appended to `out`. Appends nothing
// on failure
// (width/height <= 0).
void png_encode(int width, int height, int comp, const unsigned char *pixels, int stride_bytes, Str *out);

#endif  // MEP_PNG_CODEC_H
