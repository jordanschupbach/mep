#ifndef MEP_PDF_FONT_H
#define MEP_PDF_FONT_H

// mep's own in-house PDF font-dict wiring -- see PDFIUM_REMOVAL_PLAN.md
// Phase 10. Resolves a Font resource dict (simple Type1/TrueType, or
// composite Type0/CID) into a `PdfFont`: a code (1 byte for simple
// fonts, 2 bytes for the overwhelmingly-common Identity-H composite
// case -- see Scoping decision below) -> (glyph outline, advance width)
// resolver, bridging into Phase 9's gfx/truetype.h/gfx/cff.h outline
// engines. Text-showing operators (Tj/TJ/etc., PDFIUM_REMOVAL_PLAN.md
// Phase 10's other half) live in pdf_content.c and call this module
// per glyph; this header only resolves the font itself.
//
// Font programs handled: embedded TrueType (/FontFile2), bare CFF or
// OpenType-wrapped CFF (/FontFile3), Type 1 (/FontFile -- gfx/type1.h,
// what pdflatex/dvips embed for every Computer Modern font), Type 3
// (glyphs as content streams, run by pdf_content.c -- see pdf_font_is_type3),
// and standard-14 substitution when nothing is embedded. A simple
// font's code -> glyph resolution follows spec 9.6.6: /Differences,
// then an explicit base encoding, then the embedded program's OWN
// built-in encoding (the "Builtin" case every dvipdfmx-embedded math
// font relies on), then StandardEncoding for non-symbolic fonts.
//
// Scoping decisions:
// - Composite fonts: `/Encoding Identity-H` (2-byte, direct CID==code)
//   and a `/CIDToGIDMap` that's either `/Identity` or an embedded
//   stream -- confirmed "the overwhelmingly common case" by Phase 1's
//   fixture audit (both tectonic and jpeg_test's composite fonts use
//   Identity-H). An embedded CMap *stream* for `/Encoding` (a full
//   PostScript-like CMap program mapping arbitrary variable-width byte
//   sequences to CIDs) is a documented non-goal -- real-world usage
//   overwhelmingly sticks to the predefined Identity-H/Identity-V CMaps
//   for exactly the reason mep's own LaTeX export path does: simpler,
//   and PDF readers already have to support it as a baseline. A font
//   with a real embedded encoding CMap falls back to treating it as
//   Identity-H (2-byte, direct), which is wrong but no worse than
//   producing nothing.
// - Standard-14 non-embedded fonts are substituted with mep's own
//   already-vendored Liberation Sans/Serif/Mono (OFL-1.1, see
//   src/office_font_data*.h) rather than fetching/deriving separate
//   Adobe AFM metrics: since the substitute's own glyph outlines are
//   what's actually drawn, using that SAME font's own hmtx advance
//   widths (falling back only when neither /Widths nor the PDF's own
//   default width apply) keeps shape and spacing self-consistent,
//   rather than mixing Liberation glyphs with a different foundry's
//   metrics. A deliberate, documented departure from this plan's
//   original "AFM-derived metrics" phrasing -- see
//   PDFIUM_REMOVAL_PLAN.md's Phase 10 writeup.
// - Symbol/ZapfDingbats (non-embedded, no Liberation equivalent):
//   glyphs render as empty (skipped, not a placeholder box) while
//   widths still come from /Widths if present -- text flow/spacing
//   stays approximately right even though nothing is drawn, matching
//   this codebase's general "degrade gracefully" convention.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"
#include "pdf_object.h"
#include "pdf_xref.h"

#ifdef __cplusplus
extern "C" {
#endif

// A loaded font; opaque. Create with pdf_font_new, release with
// pdf_font_free.
typedef struct PdfFont PdfFont;

PdfFont *pdf_font_new(void);
void pdf_font_free(PdfFont *font);

// Resolves `font_dict` (already dereferenced by the caller) into
// usable state: picks the outline engine (embedded TrueType/CFF, or
// a standard-14 substitute), builds the code/CID -> GID and
// -> width tables. Tolerant of anything it can't fully resolve --
// worst case, pdf_font_glyph_bitmap returns NULL for every code and
// pdf_font_width returns a flat default, matching this codebase's
// "degrade gracefully" convention; there's no failure return here.
// Call once per PdfFont.
void pdf_font_load(PdfFont *font, const unsigned char *doc_data, size_t doc_len, const PdfXref *table,
                   const PdfObj *font_dict);

// 2 for a composite (Type0) font (Identity-H, 2-byte codes -- see
// this header's own Scoping note), 1 for a simple font.
int pdf_font_bytes_per_code(const PdfFont *font);

// Whether word spacing (Tw) applies to `code` -- per spec 9.3.3,
// only ever true for the single-byte code 32 in a font using
// single-byte codes (never for composite/2-byte fonts, regardless
// of what the 2-byte value happens to be).
bool pdf_font_word_spacing_applies(const PdfFont *font, uint32_t code);

// Glyph-space advance width for `code`, in 1/1000 text-space units
// per em (the standard PDF convention regardless of the font's own
// internal unitsPerEm/FontMatrix) -- ready to plug into the text-
// showing advance formula (spec 9.4.3) as `w0`.
double pdf_font_width(const PdfFont *font, uint32_t code);

// Rasterizes `code`'s glyph outline (already resolved to the right
// engine + GID internally) at `scale_x`/`scale_y` (font units ->
// device pixels, i.e. already including both the font's own
// unitsPerEm/FontMatrix scale and the caller's target size --
// same convention tt_get_glyph_bitmap/cff_get_glyph_bitmap use).
// Returns NULL for an unmapped code or an empty outline (e.g.
// space), matching those engines' own contract. Caller frees a
// non-NULL result via pdf_font_free_glyph_bitmap.
unsigned char *pdf_font_glyph_bitmap(const PdfFont *font, uint32_t code, float scale_x, float scale_y, int *width,
                                     int *height, int *xoff, int *yoff);
// Same, through a full 2x2 matrix [a b; c d] mapping text-space em
// units -> device pixels (rx = a*x + c*y, ry = b*x + d*y; the text
// rendering matrix's own linear part, so rotated/skewed text renders
// rotated/skewed), offset by (dx, dy). pdf_font_glyph_bitmap is exactly
// {scale_x, 0, 0, -scale_y} with no offset.
unsigned char *pdf_font_glyph_bitmap_matrix(const PdfFont *font, uint32_t code, float a, float b, float c, float d,
                                            int *width, int *height, int *xoff, int *yoff, float dx, float dy);
void pdf_font_free_glyph_bitmap(const PdfFont *font, unsigned char *bitmap);

// Type 3 fonts (spec 9.6.5) have no outlines: each glyph is a content
// stream the caller (pdf_content.c) runs itself, with CTM =
// pdf_font_type3_matrix x text rendering matrix and
// pdf_font_type3_resources (the font's own /Resources; a Null object if
// it has none, in which case the page's apply). The glyph bitmap
// functions return NULL for these; pdf_font_width already includes the
// /FontMatrix conversion.
bool pdf_font_is_type3(const PdfFont *font);
const double *pdf_font_type3_matrix(const PdfFont *font);  // 6 entries, PDF [a b c d e f]
const PdfObj *pdf_font_type3_resources(const PdfFont *font);
// The decoded /CharProcs stream for `code`, borrowed from the font.
bool pdf_font_type3_char_proc(const PdfFont *font, uint32_t code, StrView *out_content);

// Best-known Unicode text for `code`, UTF-8 encoded, replacing *out --
// for text extraction/search (PDFIUM_REMOVAL_PLAN.md Phase 11),
// entirely independent of pdf_font_glyph_bitmap's own code->GID
// resolution (a ligature glyph, for instance, renders as ONE glyph but
// its /ToUnicode text is typically multiple characters, e.g. "fi").
// Precedence: `/ToUnicode` CMap (`bfchar`/`bfrange`) when the font
// dict has one -- the PDF author's own explicit, authoritative
// mapping; else, for a simple font, the same encoding-table-implied
// Unicode pdf_font_glyph_bitmap's named-encoding path already computes
// (StandardEncoding/WinAnsiEncoding/MacRomanEncoding + /Differences
// -> Adobe Glyph List); else empty (composite font with neither --
// Scoping decision, see this header's own top comment on non-Identity
// encodings: a composite font's CID has no inherent Unicode meaning
// without either source).
void pdf_font_unicode_text(const PdfFont *font, uint32_t code, Str *out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstddef>
#include <string>

#include "base/cxx_shim.h"

namespace pdffont {

class PdfFont {
public:
    PdfFont() : c_(pdf_font_new()) {}
    ~PdfFont() {
        if (c_) pdf_font_free(c_);
    }
    PdfFont(const PdfFont &) = delete;
    PdfFont &operator=(const PdfFont &) = delete;
    PdfFont(PdfFont &&o) noexcept : c_(o.c_), type3_resources_(std::move(o.type3_resources_)) { o.c_ = nullptr; }
    PdfFont &operator=(PdfFont &&o) noexcept {
        if (this != &o) {
            if (c_) pdf_font_free(c_);
            c_ = o.c_;
            o.c_ = nullptr;
            type3_resources_ = std::move(o.type3_resources_);
        }
        return *this;
    }

    void Load(const unsigned char *doc_data, size_t doc_len, const pdfxref::XrefTable &table,
              const pdfobj::Object &font_dict) {
        pdfobj::CObj dict(font_dict);
        pdf_font_load(c_, doc_data, doc_len, table.c(), dict.get());
        type3_resources_ = pdfobj::FromC(*pdf_font_type3_resources(c_));
    }
    int BytesPerCode() const { return pdf_font_bytes_per_code(c_); }
    bool WordSpacingApplies(uint32_t code) const { return pdf_font_word_spacing_applies(c_, code); }
    double GetWidth(uint32_t code) const { return pdf_font_width(c_, code); }
    unsigned char *GetGlyphBitmap(uint32_t code, float scale_x, float scale_y, int *width, int *height, int *xoff,
                                  int *yoff) const {
        return pdf_font_glyph_bitmap(c_, code, scale_x, scale_y, width, height, xoff, yoff);
    }
    unsigned char *GetGlyphBitmapMatrix(uint32_t code, float a, float b, float c, float d, int *width, int *height,
                                        int *xoff, int *yoff, float dx = 0.0f, float dy = 0.0f) const {
        return pdf_font_glyph_bitmap_matrix(c_, code, a, b, c, d, width, height, xoff, yoff, dx, dy);
    }
    void FreeGlyphBitmap(unsigned char *bitmap) const { pdf_font_free_glyph_bitmap(c_, bitmap); }
    bool IsType3() const { return pdf_font_is_type3(c_); }
    const double *Type3FontMatrix() const { return pdf_font_type3_matrix(c_); }
    const pdfobj::Object &Type3Resources() const { return type3_resources_; }
    bool Type3CharProc(uint32_t code, std::string *out_content) const {
        StrView v;
        if (!pdf_font_type3_char_proc(c_, code, &v)) return false;
        *out_content = mepc::to_std(v);
        return true;
    }
    std::string GetUnicodeText(uint32_t code) const {
        Str s = STR_INIT;
        pdf_font_unicode_text(c_, code, &s);
        return mepc::take_std(s);
    }

    const ::PdfFont *c() const { return c_; }

private:
    ::PdfFont *c_;
    pdfobj::Object type3_resources_;
};

}  // namespace pdffont
#endif

#endif  // MEP_PDF_FONT_H
