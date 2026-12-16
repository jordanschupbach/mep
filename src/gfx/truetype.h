#ifndef MEP_GFX_TRUETYPE_H
#define MEP_GFX_TRUETYPE_H

// mep's own in-house TrueType (glyf-outline) parser + scanline
// rasterizer -- see STB_TRUETYPE_REMOVAL_PLAN.md for the full writeup.
// Replaces third_party/stb_truetype.h behind the same shape of API
// gfx/backend_native_text.cpp's LoadFontData already calls, narrowed to
// exactly what that one call site needs: parse an sfnt/TrueType font
// buffer, look up per-codepoint metrics, and rasterize one glyph's
// outline to an antialiased coverage bitmap. No dependency on anything
// in gfx/ -- this is a standalone, reusable module, same spirit as
// stb_truetype itself.
//
// Deliberately does NOT support: CFF/PostScript outlines (`CFF ` table
// -- every font mep ships uses `glyf`, confirmed by that plan's Phase 1
// font inventory; the one font that didn't was re-subsetted from its
// TrueType-flavored release instead of adding a second outline format),
// hinting instruction execution (stb_truetype doesn't either -- see that
// plan's Scoping decision 2), kerning, ligatures/shaping, variable-font
// axes, or color glyphs. Matches gfx/text.h's own flat per-codepoint API.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>


// Parsed table locations + font-wide metrics -- built once by InitFont,
// read by every other call. Holds a non-owning pointer into the
// caller's own buffer (matches stbtt_fontinfo's own contract: the
// buffer must outlive the FontInfo, which backend_native_text.cpp's
// LoadFontData already satisfies -- the FontInfo never outlives the one
// function call that owns file_data).
typedef struct TtFontInfo {
    const unsigned char *data /* default: NULL */;
    int data_size /* default: 0 */;

    uint32_t glyf_off /* default: 0 */, glyf_len /* default: 0 */;
    uint32_t loca_off /* default: 0 */, loca_len /* default: 0 */;
    uint32_t hmtx_off /* default: 0 */, hmtx_len /* default: 0 */;
    uint32_t hhea_off /* default: 0 */;
    uint32_t head_off /* default: 0 */;
    uint32_t maxp_off /* default: 0 */;
    uint32_t cmap_subtable_off /* default: 0 */;  // offset of the chosen cmap subtable (absolute, from start of `data`)
    int cmap_format /* default: 0 */;             // 4 or 12; 0 if no usable subtable was found

    int units_per_em /* default: 1000 */;
    int num_glyphs /* default: 0 */;
    int num_h_metrics /* default: 0 */;
    bool loca_long /* default: false */;  // head table's indexToLocFormat: 0 = 16-bit (halved offsets), 1 = 32-bit
} TtFontInfo;

// Parses the sfnt table directory and the head/hhea/maxp/hmtx/cmap
// tables' own headers (not glyph outlines yet -- those are decoded
// lazily, per glyph, by tt_get_codepoint_bitmap). `data` must outlive `info`.
// Returns false (matching stbtt_tt_init_font's own 0-on-failure convention)
// if this isn't a recognizable sfnt/TrueType font or is missing a
// required table.
bool tt_init_font(TtFontInfo *info, const unsigned char *data, int data_size, int offset);
// Font-units-to-pixels scale factor for a target pixel height (matches
// stbtt_ScaleForPixelHeight: pixel_height / (ascent - descent)).
float tt_scale_for_pixel_height(const TtFontInfo *info, float pixel_height);
// Ascent/descent/line-gap, in font units (unscaled) -- caller applies
// its own scale factor, matching stbtt_GetFontVMetrics.
void tt_get_font_v_metrics(const TtFontInfo *info, int *ascent, int *descent, int *line_gap);
// Advance width + left side bearing for one codepoint, in font units
// (unscaled). 0/0 if the codepoint isn't in the font's cmap.
void tt_get_codepoint_h_metrics(const TtFontInfo *info, int codepoint, int *advance_width, int *left_side_bearing);
// Same as GetCodepointHMetrics, but addressed directly by glyph index,
// bypassing cmap lookup -- the GID-direct sibling PDFIUM_REMOVAL_PLAN.md
// Phase 10 needs to compute a fallback advance width for a code that
// resolved to a glyph without going through a codepoint at all (the
// same symbolic-no-cmap / direct-code-as-GID case tt_get_glyph_bitmap's own
// sibling was added for in Phase 9). 0/0 for an out-of-range index.
void tt_get_glyph_h_metrics(const TtFontInfo *info, int glyph_index, int *advance_width, int *left_side_bearing);
// Rasterizes one codepoint's glyph outline (resolving composite glyphs
// recursively) to a tightly-cropped, antialiased single-channel coverage
// bitmap, scaled by (scale_x, scale_y). Returns nullptr (matching
// stbtt_tt_get_codepoint_bitmap's own contract) if the codepoint has no glyph
// or an empty outline (e.g. space). `*xoff`/`*yoff` are the offset from
// the glyph's origin (baseline, pen position) to the bitmap's top-left
// corner, in pixels -- yoff is typically negative (the glyph sits above
// the baseline). Caller frees the result via tt_free_bitmap.
unsigned char *tt_get_codepoint_bitmap(const TtFontInfo *info, float scale_x, float scale_y, int codepoint, int *width,
                                       int *height, int *xoff, int *yoff);
// Same as tt_get_codepoint_bitmap, but addressed directly by glyph index,
// bypassing cmap lookup entirely -- needed for PDF embedded TrueType
// fonts (PDFIUM_REMOVAL_PLAN.md Phase 9), where a character code maps
// to a glyph index via the PDF font's own `/Encoding` + `/Differences`
// or a `/CIDToGIDMap`, not necessarily the font's built-in Unicode
// cmap. `glyph_index` 0 (.notdef) is rasterized like any other index,
// not specially rejected -- only an out-of-range index or an empty
// outline (e.g. space) returns nullptr, matching
// tt_get_codepoint_bitmap's own "no outline" contract.
unsigned char *tt_get_glyph_bitmap(const TtFontInfo *info, float scale_x, float scale_y, int glyph_index, int *width,
                                   int *height, int *xoff, int *yoff);
// Same as tt_get_glyph_bitmap, but through a full 2x2 matrix [a b; c d]
// (font units -> device pixels, rx = a*x + c*y, ry = b*x + d*y --
// tt_get_glyph_bitmap itself is exactly this with {scale_x, 0, 0, -scale_y})
// so rotated/skewed PDF text renders rotated/skewed instead of upright.
unsigned char *tt_get_glyph_bitmap_matrix(const TtFontInfo *info, float a, float b, float c, float d, int glyph_index,
                                          int *width, int *height, int *xoff, int *yoff, float dx, float dy);
void tt_free_bitmap(unsigned char *bitmap);
// cmap lookup: glyph index for `codepoint`, 0 (.notdef) if the font has
// no usable cmap subtable or doesn't map it. Exposed so PDF simple-font
// wiring can try the symbolic-font (3,0) convention (code, then
// 0xF000+code) itself before falling back to code-as-GID.
int tt_find_glyph_index(const TtFontInfo *info, int codepoint);

#endif  // MEP_GFX_TRUETYPE_H
