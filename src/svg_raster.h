#ifndef MEP_SVG_RASTER_H
#define MEP_SVG_RASTER_H

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "svg_doc.h"

// An SVG file as a picture: the inline-image path (an org [[file:x.svg]]
// link, a mepml \image(x.svg), a block's file= figure) decodes PNG/JPEG/
// GIF/BMP through image_codec, and an SVG through this instead. The SVG
// grammar is svg_doc's (svg_build_display_list, the same flattening inline
// <svg> in an HTML page goes through); this fills its shapes on the CPU
// with gfx/rasterizer's antialiased scanline filler and draws its text with
// gfx/truetype, so the result is an ordinary RGBA image any texture upload
// takes. Kept apart from image_codec so the many small targets that link
// that one do not pull in the HTML parser and font stack.

#ifdef __cplusplus
extern "C" {
#endif

// Whether `bytes` look like an SVG document (an <svg element near the top,
// after any XML declaration, doctype or comments).
bool svg_raster_looks_like_svg(const unsigned char *bytes, size_t len);

// The document's size in pixels: its width/height, else its viewBox's.
// False when it is not an SVG or gives neither.
bool svg_raster_dimensions(const unsigned char *bytes, size_t len, int *width, int *height);

// Renders the document at its own size (scaled down to fit `max_side` on
// its longer side, and up to `min_side` when it is smaller -- an icon a
// viewer will zoom into) into straight-alpha RGBA8 `*rgba` (malloc'd,
// width*height*4 bytes, transparent where nothing is drawn; the caller
// frees it). Text is set in `font_ttf` (a TrueType font's bytes, which
// must outlive the call); with no font (NULL), text is left out. False,
// with `*error` (if non-NULL) saying why, when it cannot.
bool svg_raster_rasterize(const unsigned char *bytes, size_t len, unsigned char **rgba, int *width, int *height, Str *error,
                          const unsigned char *font_ttf, size_t font_len, int max_side, int min_side);

// Sets one text shape (an SVG_SHAPE_TEXT, its rotation included) in
// `font_ttf` into a tight straight-alpha RGBA8 image (malloc'd into
// `*rgba`), the way svg_raster_rasterize draws it: for a caller that draws
// the rest of an SVG itself but cannot turn text (the HTML pane, for a
// rotated axis label). `*left` and `*top` are the image's top-left corner
// relative to the shape's anchor point. False when there is no font or
// nothing to draw.
bool svg_raster_text(const SvgShape *shape, const unsigned char *font_ttf, size_t font_len, unsigned char **rgba, int *width,
                     int *height, int *left, int *top);

#ifdef __cplusplus
}
#endif

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#ifdef __cplusplus
#include <cstdlib>
#include <string>
#include <vector>

namespace svg_raster {

inline bool LooksLikeSvg(const unsigned char *bytes, size_t len) { return svg_raster_looks_like_svg(bytes, len); }
inline bool Dimensions(const unsigned char *bytes, size_t len, int *width, int *height) {
    return svg_raster_dimensions(bytes, len, width, height);
}
inline bool Rasterize(const unsigned char *bytes, size_t len, std::vector<unsigned char> *rgba, int *width, int *height,
                      std::string *error, const unsigned char *font_ttf = nullptr, size_t font_len = 0, int max_side = 4096,
                      int min_side = 0) {
    unsigned char *px = nullptr;
    Str err = STR_INIT;
    const bool ok = svg_raster_rasterize(bytes, len, &px, width, height, &err, font_ttf, font_len, max_side, min_side);
    if (ok) rgba->assign(px, px + static_cast<size_t>(*width) * static_cast<size_t>(*height) * 4);
    else if (error) *error = std::string(str_cstr(&err), err.len);
    std::free(px);
    str_free(&err);
    return ok;
}
inline bool RasterizeText(const SvgShape &shape, const unsigned char *font_ttf, size_t font_len, std::vector<unsigned char> *rgba,
                          int *width, int *height, int *left, int *top) {
    unsigned char *px = nullptr;
    const bool ok = svg_raster_text(&shape, font_ttf, font_len, &px, width, height, left, top);
    if (ok) rgba->assign(px, px + static_cast<size_t>(*width) * static_cast<size_t>(*height) * 4);
    std::free(px);
    return ok;
}

}  // namespace svg_raster
#endif

#endif
