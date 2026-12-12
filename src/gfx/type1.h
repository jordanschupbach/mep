#ifndef MEP_GFX_TYPE1_H
#define MEP_GFX_TYPE1_H

// mep's own in-house Type 1 font program parser + charstring
// interpreter -- the `/FontFile` sibling of gfx/cff.h (`/FontFile3`) and
// gfx/truetype.h (`/FontFile2`). Type 1 is what pdflatex/dvips embed for
// every Computer Modern / Latin Modern / AMS font (text AND math), i.e.
// the overwhelming majority of LaTeX-produced PDFs in the wild (arXiv
// papers, journal preprints); before this module such fonts fell back to
// a Liberation Sans substitute, which is merely ugly for text and simply
// wrong for math symbols (whose glyph names Liberation doesn't have).
//
// Handles both the PFA layout PDF embeds (cleartext header, `eexec`
// binary-encrypted private portion, cleartext trailer -- with
// /Length1/2/3 boundaries deliberately NOT relied upon, since real
// producers frequently get them wrong) and the segmented PFB container
// (0x80 0x01/0x02 headers, as found on disk), plus hex-encoded eexec
// sections. Decodes eexec/charstring encryption, /lenIV, /Subrs,
// /CharStrings, the built-in /Encoding (StandardEncoding or a custom
// `dup <code> /<name> put` array), and /FontMatrix.
//
// Charstring interpreter: every Type 1 path operator, hint operators
// (parsed, no outline effect), Subrs, seac (accented-character
// composition, extremely common in TeX text fonts), sbw/hsbw side
// bearings, div, and the flex/hint-replacement OtherSubrs protocol
// (OtherSubrs 0-3 emulated natively; unknown OtherSubrs hand their
// arguments back through `pop`, the standard tolerant treatment).
// Outlines feed raster_outline (shared with gfx/cff.c).
//
// Deliberately PDF-agnostic like its two siblings: code -> glyph-name
// resolution through a PDF /Encoding + /Differences is pdf_font.cpp's job
// (via t1_gid_for_name below); this module only knows the font's OWN encoding.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// A decrypted charstring (owned bytes).
typedef struct T1Blob {
    unsigned char *data;
    size_t len;
} T1Blob;

// Its arrays are owned: start from t1_font_info_init and release with
// t1_font_info_free.
typedef struct T1FontInfo {
    struct {
        char **items;
        size_t len, cap;
    } glyph_names;  // gid -> glyph name, CharStrings order (gid 0 is whatever came first, NOT necessarily .notdef)
    struct {
        T1Blob *items;
        size_t len, cap;
    } charstrings;  // gid -> decrypted charstring, lenIV bytes already stripped
    struct {
        T1Blob *items;
        size_t len, cap;
    } subrs;  // decrypted local subroutines
    int num_glyphs;
    double font_matrix[6];
    // Built-in /Encoding: code -> gid (-1 = unencoded). A font declaring
    // `/Encoding StandardEncoding def` gets it resolved here through
    // this module's own StandardEncoding name table, so callers need
    // not care which form the font used.
    int builtin_encoding[256];
    bool encoding_standard;
} T1FontInfo;

void t1_font_info_init(T1FontInfo *info);
void t1_font_info_free(T1FontInfo *info);

// Parses a Type 1 font program (PFA/PFB/PDF-embedded). Returns false if
// no eexec section or CharStrings could be found. Copies what it needs
// out of `data`, which may be freed afterwards (unlike tt_/cff_).
bool t1_init_font(T1FontInfo *info, const unsigned char *data, int data_size);
// gid for the `len`-byte glyph name `name`, or -1.
int t1_gid_for_name(const T1FontInfo *info, const char *name, size_t len);
// StandardEncoding glyph name for `code`, or NULL (also what seac's
// bchar/achar codes resolve through).
const char *t1_standard_encoding_name(int code);
// Advance width (hsbw/sbw's wx), in font units; 0 for an unknown gid.
double t1_get_glyph_advance(const T1FontInfo *info, int gid);
// Same contract as cff_get_glyph_bitmap_matrix / cff_get_glyph_bitmap
// (matrix = font units -> device pixels, rx = a*x + c*y, ry = b*x + d*y;
// caller frees via t1_free_bitmap; NULL for an empty outline).
unsigned char *t1_get_glyph_bitmap_matrix(const T1FontInfo *info, float a, float b, float c, float d, int gid, int *width,
                                          int *height, int *xoff, int *yoff, float dx, float dy);
unsigned char *t1_get_glyph_bitmap(const T1FontInfo *info, float scale_x, float scale_y, int gid, int *width, int *height,
                                   int *xoff, int *yoff);
void t1_free_bitmap(unsigned char *bitmap);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>

namespace gfx {
namespace t1 {
struct FontInfo : T1FontInfo {
    FontInfo() : T1FontInfo() { t1_font_info_init(this); }
    ~FontInfo() { t1_font_info_free(this); }
    FontInfo(const FontInfo &) = delete;
    FontInfo &operator=(const FontInfo &) = delete;
};
inline bool InitFont(FontInfo *info, const unsigned char *data, int data_size) { return t1_init_font(info, data, data_size); }
inline int GidForName(const FontInfo *info, const std::string &name) { return t1_gid_for_name(info, name.data(), name.size()); }
inline const char *StandardEncodingName(int code) { return t1_standard_encoding_name(code); }
inline double GetGlyphAdvance(const FontInfo *info, int gid) { return t1_get_glyph_advance(info, gid); }
inline unsigned char *GetGlyphBitmapMatrix(const FontInfo *info, float a, float b, float c, float d, int gid, int *width,
                                           int *height, int *xoff, int *yoff, float dx = 0.0f, float dy = 0.0f) {
    return t1_get_glyph_bitmap_matrix(info, a, b, c, d, gid, width, height, xoff, yoff, dx, dy);
}
inline unsigned char *GetGlyphBitmap(const FontInfo *info, float scale_x, float scale_y, int gid, int *width, int *height,
                                     int *xoff, int *yoff) {
    return t1_get_glyph_bitmap(info, scale_x, scale_y, gid, width, height, xoff, yoff);
}
inline void FreeBitmap(unsigned char *bitmap) { t1_free_bitmap(bitmap); }
}  // namespace t1
}  // namespace gfx
#endif

#endif  // MEP_GFX_TYPE1_H
