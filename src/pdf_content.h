#ifndef MEP_PDF_CONTENT_H
#define MEP_PDF_CONTENT_H

// mep's own in-house PDF content-stream interpreter -- see
// PDFIUM_REMOVAL_PLAN.md Phase 7 (graphics state & paths) onward
// (Phase 8 adds images, Phase 9-10 add text). Renders a page's content
// stream(s) onto an RGBA8 canvas: graphics-state stack (q/Q/cm/gs),
// path construction (m/l/c/v/y/re/h) and painting (S/s/f/F/f*/B/B*/b/
// b*/n) via gfx/rasterizer.h, clipping (W/W*), device/Indexed/
// Separation-DeviceN color (g/G/rg/RG/k/K/cs/CS/sc/SC/scn/SCN), and
// Form XObjects (Do, recursing into this same interpreter with a
// concatenated matrix and the Form's own /BBox as an additional clip --
// not in this plan's original phase breakdown, added here since it's a
// small, cheap extension of the same machinery and Form XObjects are
// extremely common in real PDFs, e.g. hyperref link annotation
// appearance streams). Image XObjects (`/Subtype /Image`) are a no-op
// until Phase 8.

#include <stdbool.h>
#include <stddef.h>

#include "base/defaults.h"
#include "base/str.h"
#include "pdf_document.h"
#include "pdf_font.h"
#include "pdf_object.h"
#include "pdf_xref.h"

#ifdef __cplusplus
extern "C" {
#endif

// A 2D affine transform, PDF's own [a b c d e f] convention:
//   [x' y' 1] = [x y 1] * [a b 0; c d 0; e f 1]
// (Also pdfrender::Mat2D, used straight from C++; identity by default there.)
typedef struct PdfMat {
    double a MEP_DEFAULT(1), b MEP_DEFAULT(0), c MEP_DEFAULT(0), d MEP_DEFAULT(1), e MEP_DEFAULT(0), f MEP_DEFAULT(0);
} PdfMat;

#define PDF_MAT_IDENTITY {1, 0, 0, 1, 0, 0}

MEP_BEGIN_C_STRUCT_RETURNS
// Returns the matrix equivalent to applying `first`, then `second`
// (matches PDF's own `cm` operator semantics: `cm`'s operand matrix is
// applied first, then the prior CTM).
PdfMat pdf_mat_multiply(const PdfMat *first, const PdfMat *second);

// The page-to-device matrix for a page whose effective (CropBox-
// clipped) box is [llx,lly,urx,ury] (PDF points) and whose /Rotate is
// `rotate` (0/90/180/270, already normalized -- see pdf_document.h),
// scaling to device pixels at `px_per_pt`. Matches PDFium's own
// FPDF_GetPageWidthF/HeightF behavior (width/height already swapped for
// 90/270), not poppler/pdfinfo's convention of reporting raw MediaBox
// dimensions separately from rotation -- see PDFIUM_REMOVAL_PLAN.md
// Phase 5's own note on this distinction.
PdfMat pdf_page_to_device_matrix(double llx, double lly, double urx, double ury, int rotate, double px_per_pt);
MEP_END_C_STRUCT_RETURNS

void pdf_mat_transform(const PdfMat *m, double x, double y, double *out_x, double *out_y);

// Decoded font programs and rasterized glyph bitmaps, reusable across
// every render of one document.
//
// Both used to be per-render. The interpreter's font cache lived on a single
// Interpreter instance, so every page render re-parsed and re-decoded
// every embedded font program from scratch, and a Form XObject's
// recursive sub-interpreter started from an empty one; no glyph bitmap
// was kept at all, so each occurrence of each letter was outlined from
// its charstring, allocated, composited and freed again.
//
// That cost is why the viewer did not re-render on zoom. It magnified a
// fixed-144dpi raster bilinearly instead, which on a high-density
// display means reading a page at roughly half the detail the renderer
// could have produced. Making a re-render cheap is what lets the scale
// follow the zoom.
//
// Thread-safe, because PdfDoc::RenderPage runs on a worker thread and
// several panes can share one document. Owned by the document, so it is
// dropped when the file is reloaded.
//
// Opaque; create with pdf_render_cache_new, release with
// pdf_render_cache_free.
typedef struct PdfRenderCache PdfRenderCache;

PdfRenderCache *pdf_render_cache_new(void);
void pdf_render_cache_free(PdfRenderCache *cache);
void pdf_render_cache_clear(PdfRenderCache *cache);
// Rough resident size of the glyph bitmaps.
size_t pdf_render_cache_glyph_bytes(const PdfRenderCache *cache);

// An RGBA8 (row-major, width*4 bytes/row) render target, opaque white
// background -- matches pdf_doc.h's RenderPage contract.
// `rgba` holds width*height*4 bytes; a canvas made by
// pdf_canvas_init_white owns it (pdf_canvas_free), one a caller points
// at its own buffer does not.
typedef struct PdfCanvas {
    int width, height;
    unsigned char *rgba;
} PdfCanvas;

/** @brief A white `width` x `height` canvas (each at least 1). */
void pdf_canvas_init_white(PdfCanvas *canvas, int width, int height);
void pdf_canvas_free(PdfCanvas *canvas);

// One rendered glyph's Unicode text + bounding rect, in whatever
// coordinate space `initial_ctm` established for the interpreter run
// that produced it (PDFIUM_REMOVAL_PLAN.md Phase 11's text extraction --
// pass an identity `initial_ctm` to pdf_extract_content_stream_text to get
// plain, unscaled PDF user-space/point coordinates suited for search).
// `utf8_text` can hold more than one character for a single glyph (a
// ligature glyph's /ToUnicode text is typically multiple characters,
// e.g. "fi") -- all of it shares this one rect, since it came from one
// rendered glyph. The rect uses an isotropic per-axis approximation of
// the glyph's own render matrix, same Scoping decision as glyph
// rendering itself (see pdf_content.c's show_text): exact for
// unrotated pages/text, approximate otherwise.
typedef struct PdfTextGlyph {
    double left, bottom, right, top;
    Str utf8_text;
    // The marked-content sequence the glyph was shown in (spec 14.6): the
    // /MCID of the innermost BDC...EMC around it that has one, -1 outside
    // any -- what ties the glyph to its element of the document's
    // structure tree (pdf_struct.h). `artifact` is set inside an /Artifact
    // sequence: page furniture, no part of what the document says.
    int mcid;
    bool artifact;
    // What the sequence says the content reads as instead of its glyphs
    // (/ActualText, spec 14.9.4); "" for none.
    Str actual_text;
} PdfTextGlyph;

typedef struct PdfTextGlyphList {
    PdfTextGlyph *items;
    size_t len, cap;
} PdfTextGlyphList;

void pdf_text_glyph_list_free(PdfTextGlyphList *list);

// Something painted that is not text -- an image, a path -- inside a
// marked-content sequence with an /MCID: its bounding box, in the same
// space as PdfTextGlyph's. A figure's place on the page.
// (Also pdfrender::MarkedBox, used straight from C++.)
typedef struct PdfMarkedBox {
    int mcid MEP_DEFAULT(-1);
    double left MEP_DEFAULT(0), bottom MEP_DEFAULT(0), right MEP_DEFAULT(0), top MEP_DEFAULT(0);
} PdfMarkedBox;

typedef struct PdfMarkedBoxList {
    PdfMarkedBox *items;
    size_t len, cap;
} PdfMarkedBoxList;

// Diagnostic tally pdf_page_content optionally fills in, so a caller can
// tell a legitimately empty page (no /Contents, or a genuinely empty
// content stream) apart from one that rendered blank because content it
// *should* have had couldn't be resolved/decoded -- an unsupported
// filter, a corrupt/mislocated stream, etc. `streams_failed > 0` is the
// "this page is missing content" signal RenderPage surfaces to the user.
// (Also pdfrender::PageContentStatus, used straight from C++.)
typedef struct PdfPageContentStatus {
    int streams_total MEP_DEFAULT(0);   // stream references /Contents pointed at
    int streams_failed MEP_DEFAULT(0);  // of those, how many failed to resolve or filter-decode
} PdfPageContentStatus;

// Reads and fully filter-decodes a page's /Contents (a single stream
// reference, or an array of them concatenated with a separating space
// per spec 7.8.2) via pdf_xref.h + pdf_filters.h. Leaves `*out`
// empty (not a failure signal, matching this codebase's tolerant
// convention) if /Contents is missing or every stream in it fails to
// resolve/decode. When `out_status` is non-NULL it receives the
// resolve/decode tally (see PdfPageContentStatus) for blank-page diagnostics.
// `*out` is replaced.
void pdf_page_content(const unsigned char *data, size_t len, const PdfXref *table, const PdfPage *page, Str *out,
                      PdfPageContentStatus *out_status);

// Executes one already-decoded content stream against `canvas`,
// starting from `initial_ctm` (typically pdf_page_to_device_matrix's result,
// or a Form XObject's concatenated matrix for a recursive call) and
// `resources` (the page's own resolved /Resources dict, or a Form
// XObject's own if it has one) for color-space/XObject lookups.
// `doc_data`/`doc_len`/`table` resolve indirect references reached
// while walking Resources (an indirect /ColorSpace entry, a Form/Image
// XObject's stream, etc.). Tolerant of malformed/unsupported content:
// individual bad operators/operands/streams are skipped rather than
// aborting the whole page, matching pdf_doc.h's own documented
// RenderPage contract ("individual bad objects/operators are skipped
// rather than failing the whole page").
// `cache` may be NULL.
void pdf_render_content_stream(StrView content, PdfCanvas *canvas, const PdfMat *initial_ctm, const PdfObj *resources,
                               const unsigned char *doc_data, size_t doc_len, const PdfXref *table,
                               PdfRenderCache *cache);

// Runs the exact same interpreter as pdf_render_content_stream (rendering
// still happens into `canvas` -- pass a small throwaway one, e.g.
// pdf_canvas_init_white(&c, 1, 1), if only the text is wanted) but additionally
// appends one PdfTextGlyph per glyph shown to `out_glyphs` (and, when non-NULL, one PdfMarkedBox per marked non-text paint to `out_marked`)
// (PDFIUM_REMOVAL_PLAN.md Phase 11). Pass an identity `initial_ctm` to
// get plain PDF user-space/point coordinates (unrotated, unscaled --
// the convention pdf_doc.h's own PdfTextMatch/Search contract expects);
// pass the same matrix pdf_render_content_stream would use for a given
// px_per_pt to get device-pixel-space glyph positions instead.
void pdf_extract_content_stream_text(StrView content, PdfCanvas *canvas, const PdfMat *initial_ctm,
                                     const PdfObj *resources, const unsigned char *doc_data, size_t doc_len,
                                     const PdfXref *table, PdfTextGlyphList *out_glyphs, PdfMarkedBoxList *out_marked,
                                     PdfRenderCache *cache);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstddef>
#include <cstdlib>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace pdfrender {

using Mat2D = PdfMat;
using MarkedBox = PdfMarkedBox;
using PageContentStatus = PdfPageContentStatus;

inline Mat2D Multiply(const Mat2D &first, const Mat2D &second) { return pdf_mat_multiply(&first, &second); }
inline void Transform(const Mat2D &m, double x, double y, double *out_x, double *out_y) {
    pdf_mat_transform(&m, x, y, out_x, out_y);
}
inline Mat2D PageToDeviceMatrix(double llx, double lly, double urx, double ury, int rotate, double px_per_pt) {
    return pdf_page_to_device_matrix(llx, lly, urx, ury, rotate, px_per_pt);
}

class RenderCache {
public:
    RenderCache() : c_(pdf_render_cache_new()) {}
    ~RenderCache() { pdf_render_cache_free(c_); }
    RenderCache(const RenderCache &) = delete;
    RenderCache &operator=(const RenderCache &) = delete;
    void Clear() { pdf_render_cache_clear(c_); }
    size_t GlyphBytes() const { return pdf_render_cache_glyph_bytes(c_); }
    PdfRenderCache *c() { return c_; }

private:
    PdfRenderCache *c_;
};

struct Canvas {
    int width = 0, height = 0;
    std::vector<unsigned char> rgba;

    static Canvas MakeWhite(int width, int height) {
        Canvas c;
        c.width = width > 1 ? width : 1;
        c.height = height > 1 ? height : 1;
        c.rgba.assign(static_cast<size_t>(c.width) * static_cast<size_t>(c.height) * 4, 255);
        return c;
    }
    PdfCanvas c() { return PdfCanvas{width, height, rgba.data()}; }
};

struct TextGlyph {
    double left = 0, bottom = 0, right = 0, top = 0;
    std::string utf8_text;
    int mcid = -1;
    bool artifact = false;
    std::string actual_text;
};

inline std::string GetPageContent(const unsigned char *data, size_t len, const pdfxref::XrefTable &table,
                                  const pdfdoc::Page &page, PageContentStatus *out_status = nullptr) {
    pdfdoc::CPage p(page);
    Str s = STR_INIT;
    pdf_page_content(data, len, table.c(), p.get(), &s, out_status);
    return mepc::take_std(s);
}

inline void RenderContentStream(const std::string &content, Canvas &canvas, const Mat2D &initial_ctm,
                                const pdfobj::Object &resources, const unsigned char *doc_data, size_t doc_len,
                                const pdfxref::XrefTable &table, RenderCache *cache = nullptr) {
    pdfobj::CObj res(resources);
    PdfCanvas cv = canvas.c();
    pdf_render_content_stream(mepc::sv(content), &cv, &initial_ctm, res.get(), doc_data, doc_len, table.c(),
                              cache ? cache->c() : nullptr);
}

inline void ExtractContentStreamText(const std::string &content, Canvas &canvas, const Mat2D &initial_ctm,
                                     const pdfobj::Object &resources, const unsigned char *doc_data, size_t doc_len,
                                     const pdfxref::XrefTable &table, std::vector<TextGlyph> *out_glyphs,
                                     std::vector<MarkedBox> *out_marked = nullptr, RenderCache *cache = nullptr) {
    pdfobj::CObj res(resources);
    PdfCanvas cv = canvas.c();
    PdfTextGlyphList glyphs = {nullptr, 0, 0};
    PdfMarkedBoxList marked = {nullptr, 0, 0};
    pdf_extract_content_stream_text(mepc::sv(content), &cv, &initial_ctm, res.get(), doc_data, doc_len, table.c(),
                                    out_glyphs ? &glyphs : nullptr, out_marked ? &marked : nullptr,
                                    cache ? cache->c() : nullptr);
    for (size_t i = 0; i < glyphs.len; ++i) {
        const PdfTextGlyph &g = glyphs.items[i];
        out_glyphs->push_back({g.left, g.bottom, g.right, g.top, mepc::to_std(g.utf8_text), g.mcid, g.artifact,
                               mepc::to_std(g.actual_text)});
    }
    pdf_text_glyph_list_free(&glyphs);
    if (out_marked) out_marked->insert(out_marked->end(), marked.items, marked.items + marked.len);
    std::free(marked.items);
}

}  // namespace pdfrender
#endif

#endif  // MEP_PDF_CONTENT_H
