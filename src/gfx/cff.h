#ifndef MEP_GFX_CFF_H
#define MEP_GFX_CFF_H

// mep's own in-house CFF (Compact Font Format) / Type2-charstring
// outline parser + rasterizer -- see PDFIUM_REMOVAL_PLAN.md Phase 9.
// The single largest net-new subsystem in the whole PDFium removal
// plan: confirmed *required*, not optional, by Phase 1's own fixture
// audit -- every font tectonic/XeLaTeX embeds (mep's own LaTeX export
// path) is CFF-flavored (`/FontFile3`, `/Subtype Type1C` or
// `CIDFontType0C`), simple and composite alike, never TrueType. Zero
// code reuse from gfx/truetype.h -- CFF's compact INDEX/DICT structures
// and Type2 charstring operator set are a completely distinct outline
// format from TrueType's glyf table.
//
// Deliberately GID-direct only (mirrors gfx/truetype.h's own
// GetGlyphBitmap sibling, added in this same phase): a CFF font's
// CharStrings INDEX is inherently indexed by glyph index already (GID
// IS the CharStrings item number, for both non-CID and CID-keyed CFF),
// so there is no separate "codepoint" entry point the way TrueType
// needs one for its cmap-based lookup -- PDF font-dict wiring (Phase
// 10) resolves a character code (or CID) to a GID itself (via
// /Encoding+/Differences+charset for simple Type1C fonts, or via the
// charset's CID<->GID mapping for CIDFontType0C) before ever calling
// into this module.
//
// Supports: Type2 charstring path operators (moveto/lineto/curveto in
// all their compact relative-coordinate forms), stem hints and
// hint/counter masks (parsed only to keep the bytestream position
// correct -- hinting itself has no effect on outline shape at the
// sizes mep renders), local/global subroutine calls (with the spec's
// own bias formula), and the 4 "flex" hint operators real font tools
// (FontForge, AFDKO) actually emit. CID-keyed CFF's FDArray/FDSelect
// (per-glyph choice of which Private DICT's local subrs apply) is
// supported since it's required simply to execute composite-font
// charstrings correctly, not just to map CID->GID (which is Phase 10's
// job via the charset table this module also exposes).
//
// Explicitly NOT supported (documented, deliberate scope limits):
// - CharstringType 1 (old Type 1 charstrings inside a CFF wrapper --
//   vanishingly rare; virtually every modern CFF-in-OpenType/PDF font
//   uses CharstringType 2).
// (The deprecated 4-argument "seac-like" form of `endchar` -- accented
// character composition via Standard Encoding codes -- IS supported:
// Type 1 fonts converted to CFF by dvipdfmx/xdvipdfmx, i.e. every
// tectonic-produced PDF's text fonts, routinely keep their seac-built
// accented glyphs.)
// - The arithmetic/logical/storage escape operators (and/or/not/abs/
//   add/sub/div/mul/sqrt/drop/put/get/ifelse/random, `12 3`-`12 28`
//   apart from the flex ones) -- a leftover-from-Type1 extension real
//   font-generation tools don't emit for ordinary outline data; treated
//   as an unrecognized operator (stack cleared, charstring continues),
//   matching this codebase's "skip unsupported content" convention.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// One INDEX structure's parsed item boundaries (CFF spec section 5) --
// a view into the font's own data buffer, same convention as
// TtFontInfo.
// (`offsets` itself is owned, freed along with the CffFontInfo).
typedef struct CffIndex {
    int count;
    uint32_t *offsets;  // count+1 entries, 0-based, relative to data_start
    const unsigned char *data_start;
} CffIndex;

// A CID-keyed font's Font DICT array entry: just the piece Phase 9's
// charstring interpreter needs (the local subrs it selects via
// FDSelect) -- the rest of each Font DICT (its own FontMatrix override,
// etc.) is out of scope for outline rendering.
typedef struct CffFdEntry {
    CffIndex local_subrs;
} CffFdEntry;

// Parsed font-wide state -- built once by cff_init_font, read by
// cff_get_glyph_bitmap. Holds non-owning pointers/offsets into the caller's
// own buffer (must outlive this struct), same contract as
// TtFontInfo.
// Its arrays are owned: start from cff_font_info_init (or
// CFF_FONT_INFO_INIT) and release with cff_font_info_free.
typedef struct CffFontInfo {
    const unsigned char *data;
    int data_size;

    CffIndex charstrings;
    CffIndex global_subrs;
    CffIndex strings;  // this font's own String INDEX -- custom glyph-name strings for SIDs beyond the ~391 predefined ones (see pdf_encodings.h's CffStandardString/CffStandardStringCount, which own that predefined table -- deliberately NOT duplicated here to keep this module PDF-agnostic/reusable, per this file's own top comment)
    int num_glyphs;

    bool is_cid;
    CffIndex local_subrs;  // valid when !is_cid
    struct {
        CffFdEntry *items;
        size_t len, cap;
    } fd_array;  // valid when is_cid
    struct {
        uint8_t *items;
        size_t len, cap;
    } fd_select;  // valid when is_cid; len == num_glyphs, gid -> fd_array index

    // Charset: gid -> SID (non-CID) or gid -> CID (CID-keyed), per spec
    // 13, indexed DIRECTLY by gid -- charset[gid] is that glyph's own
    // SID/CID (sized to num_glyphs; charset[0] is left at its default 0,
    // matching .notdef's implicit SID/CID 0, but is never separately
    // written to -- callers still index by plain `gid`, not `gid-1`; an
    // earlier caller in this plan's own Phase 10 misread this as
    // "index i holds gid (i+1)'s SID", an off-by-one that silently
    // resolved every simple CFF font's character codes to the wrong,
    // adjacent glyph -- see PDFIUM_REMOVAL_PLAN.md's Phase 10 writeup).
    // Empty if the font used a predefined charset (ISOAdobe/
    // Expert/ExpertSubset -- rare for embedded PDF fonts, whose charset
    // is essentially always custom); Phase 10's CID<->GID mapping for
    // CIDFontType0 tolerates that by falling back to identity.
    struct {
        uint16_t *items;
        size_t len, cap;
    } charset;

    // FontMatrix (spec 9182 Top DICT key 12 7), default 0.001 scale
    // (1000 units/em, the standard PostScript convention) if the font
    // doesn't override it. `a`/`d` are what cff_get_glyph_bitmap actually
    // uses for scaling (matching gfx::tt's own uniform-scale contract);
    // `b`/`c`/`e`/`f` are read but unused (a skewed/offset FontMatrix is
    // vanishingly rare in practice for embedded PDF fonts).
    double font_matrix[6];

    // Built-in Encoding (spec section 12), code -> GID -- what a PDF
    // simple font with no /Encoding of its own (a "Builtin"-encoded
    // font, e.g. every Computer Modern math font dvipdfmx embeds) uses
    // to map character codes. `encoding_standard` means the font
    // declared the predefined Standard Encoding (Top DICT Encoding
    // offset 0/absent -- resolved through this module's own code->SID
    // table plus the charset, see cff_builtin_encoding_gid); otherwise
    // `builtin_encoding` holds the custom table (256 entries, -1 =
    // unmapped). Never set for CID-keyed fonts.
    bool encoding_standard;
    struct {
        int16_t *items;
        size_t len, cap;
    } builtin_encoding;
} CffFontInfo;

#define CFF_FONT_INFO_INIT                                                                                        \
    {NULL, 0, {0, NULL, NULL}, {0, NULL, NULL}, {0, NULL, NULL}, 0, false, {0, NULL, NULL}, {NULL, 0, 0}, {NULL, 0, 0}, \
     {NULL, 0, 0}, {0.001, 0, 0, 0.001, 0, 0}, true, {NULL, 0, 0}}

void cff_font_info_init(CffFontInfo *info);
void cff_font_info_free(CffFontInfo *info);

// Parses a bare CFF table's header, top DICT, and the INDEXes/DICTs
// cff_get_glyph_bitmap needs (CharStrings, Global/Local Subrs, FDArray/
// FDSelect for CID-keyed fonts, charset). Returns false if this isn't a
// recognizable CFF table, uses CharstringType other than 2, or is
// missing CharStrings.
bool cff_init_font(CffFontInfo *info, const unsigned char *data, int data_size);

// Fetches item `i` (0-based) from a parsed INDEX -- exposed so callers
// can read arbitrary INDEXes this module parses (CffFontInfo.strings, in
// particular, for custom-SID glyph-name resolution) without needing
// their own copy of the INDEX item-lookup logic. Returns false for an
// out-of-range index or an empty/never-parsed Index.
bool cff_get_index_item(const CffIndex *index, int i, const unsigned char **out_ptr, uint32_t *out_len);

// Rasterizes one glyph, addressed directly by glyph index (the
// CharStrings INDEX position -- see this file's own top comment for why
// there's no codepoint-based entry point). Same contract as
// gfx::tt::cff_get_glyph_bitmap: returns NULL for an out-of-range index or
// an empty outline (e.g. space); caller frees a non-null result via
// cff_free_bitmap. `scale_x`/`scale_y` already include both FontMatrix and
// any additional caller-side scale (multiply them together before
// calling, the same way a caller would combine gfx::tt's unitsPerEm
// scale with its own target size).
unsigned char *cff_get_glyph_bitmap(const CffFontInfo *info, float scale_x, float scale_y, int glyph_index, int *width,
                                    int *height, int *xoff, int *yoff);

// Same as cff_get_glyph_bitmap, but through a full 2x2 matrix [a b; c d]
// (font units -> device pixels, raster_outline's own
// convention: rx = a*x + c*y, ry = b*x + d*y; cff_get_glyph_bitmap itself is
// exactly this with {scale_x, 0, 0, -scale_y}) so rotated/skewed text
// renders rotated/skewed instead of upright.
unsigned char *cff_get_glyph_bitmap_matrix(const CffFontInfo *info, float a, float b, float c, float d, int glyph_index,
                                           int *width, int *height, int *xoff, int *yoff, float dx, float dy);

void cff_free_bitmap(unsigned char *bitmap);

// Standard Encoding (spec Appendix B) code -> SID; 0 for an unencoded code.
int cff_standard_encoding_sid(int code);

// GID whose charset entry is `sid` (non-CID fonts only; 0 for SID 0/
// .notdef), or -1 if the font has no such glyph.
int cff_gid_for_sid(const CffFontInfo *info, int sid);

// The font's own built-in encoding's GID for `code` (see
// CffFontInfo.encoding_standard), or -1 if the code is unencoded there.
int cff_builtin_encoding_gid(const CffFontInfo *info, int code);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
namespace gfx {
namespace cff {
using Index = CffIndex;
struct FontInfo : CffFontInfo {
    FontInfo() : CffFontInfo() { cff_font_info_init(this); }
    ~FontInfo() { cff_font_info_free(this); }
    FontInfo(const FontInfo &) = delete;
    FontInfo &operator=(const FontInfo &) = delete;
};
inline bool InitFont(FontInfo *info, const unsigned char *data, int data_size) { return cff_init_font(info, data, data_size); }
inline bool GetIndexItem(const Index &index, int i, const unsigned char **out_ptr, uint32_t *out_len) {
    return cff_get_index_item(&index, i, out_ptr, out_len);
}
inline unsigned char *GetGlyphBitmap(const FontInfo *info, float scale_x, float scale_y, int glyph_index, int *width,
                                     int *height, int *xoff, int *yoff) {
    return cff_get_glyph_bitmap(info, scale_x, scale_y, glyph_index, width, height, xoff, yoff);
}
inline unsigned char *GetGlyphBitmapMatrix(const FontInfo *info, float a, float b, float c, float d, int glyph_index,
                                           int *width, int *height, int *xoff, int *yoff, float dx = 0.0f, float dy = 0.0f) {
    return cff_get_glyph_bitmap_matrix(info, a, b, c, d, glyph_index, width, height, xoff, yoff, dx, dy);
}
inline void FreeBitmap(unsigned char *bitmap) { cff_free_bitmap(bitmap); }
inline int StandardEncodingSid(int code) { return cff_standard_encoding_sid(code); }
inline int GidForSid(const FontInfo *info, int sid) { return cff_gid_for_sid(info, sid); }
inline int BuiltinEncodingGid(const FontInfo *info, int code) { return cff_builtin_encoding_gid(info, code); }
}  // namespace cff
}  // namespace gfx
#endif

#endif  // MEP_GFX_CFF_H
