#include "pdf_doc.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "a11y_pdf.h"
#include "base/array.h"
#include "base/mem.h"
#include "pdf_content.h"
#include "pdf_document.h"
#include "pdf_links.h"
#include "pdf_outline.h"
#include "pdf_struct.h"
#include "pdf_text.h"
#include "pdf_writer.h"
#include "pdf_xref.h"

// std::min / std::max exactly (NaN included).
static double dmin(double a, double b) { return b < a ? b : a; }
static double dmax(double a, double b) { return a < b ? b : a; }
static float fminf_std(float a, float b) { return b < a ? b : a; }
static float fmaxf_std(float a, float b) { return a < b ? b : a; }

bool pdf_is_pdf_path(StrView path) {
    size_t dot = sv_rfind_char(path, '.');
    if (dot == SV_NPOS) return false;
    return sv_eq_ignore_ascii_case(sv_tail(path, dot + 1), SV_LIT("pdf"));
}

// PDFIUM_REMOVAL_PLAN.md Phase 13: the loaded document now drives mep's
// own in-house parser/interpreter/rasterizer (pdf_document.h/pdf_content.h/
// pdf_text.h/pdf_xref.h, Phases 2-12) instead of PDFium's FPDF_* API --
// this is now the ONLY implementation, native and Emscripten/wasm alike
// (the old PDFium-backed version had a separate `#if
// defined(__EMSCRIPTEN__)` stub, since PDFium itself is a native-only
// prebuilt shared library CMakeLists.txt never even links for wasm --
// the new engine is pure, portable code with no OS/platform dependency
// at all -- confirmed by grepping every module it touches for
// WIN32/__linux__/pthread/std::thread/etc. before writing this, finding
// none -- so wasm gets real PDF support as a side effect of this swap,
// not just a smaller stub).
typedef struct PdfLoaded {
    // Kept alive for the document's whole lifetime: pdf_page_content/
    // pdf_render_content_stream/search all re-read directly from these
    // raw bytes on every call, the same lazy-reparse-from-source design
    // this header's own top comment already documented even back when
    // PDFium (which has the identical "doesn't copy the buffer itself"
    // requirement for FPDF_LoadMemDocument) was the backend.
    unsigned char *file_data;
    size_t file_len;
    PdfDocument document;
    // Decoded font programs and rasterized glyphs, shared by every
    // render of this document. Thread-safe, which matters because
    // pdf_file_render_page runs on a worker thread and several panes can
    // hold the same document.
    PdfRenderCache *render_cache;

    // Point-space glyph boxes for the page a text selection is currently
    // being dragged on, extracted once and reused across the drag.
    int glyph_cache_page;
    PdfTextBoxList glyph_cache;
    // The cached page's own /Rotate. Glyph boxes are in the page's
    // unrotated point space (annotation quads round-trip through it), so
    // on a landscape page the axis text advances along is not the one
    // row grouping and word-gap detection would assume -- they need to
    // be told. See pdf_text_page_rows.
    int glyph_cache_rotate;
    // The structure tree and the accessibility document made from it, each
    // read the first time it is asked for.
    PdfStructTree *struct_tree;
    A11yDocument *a11y;
    // Every page's text for search, extracted on the first search and
    // kept: the `/` picker searches on every keystroke. Only the UI thread
    // searches, so it needs no lock.
    PdfSearchIndex *search_index;
} PdfLoaded;

struct PdfFile {
    PdfLoaded *impl;  // NULL until a load succeeds
    Str error;
};

static void loaded_free(PdfLoaded *l) {
    if (!l) return;
    free(l->file_data);
    pdf_document_free(&l->document);
    pdf_render_cache_free(l->render_cache);
    pdf_text_box_list_free(&l->glyph_cache);
    if (l->struct_tree) {
        pdf_struct_tree_free(l->struct_tree);
        free(l->struct_tree);
    }
    if (l->a11y) {
        a11y_document_free(l->a11y);
        free(l->a11y);
    }
    if (l->search_index) {
        pdf_search_index_free(l->search_index);
        free(l->search_index);
    }
    free(l);
}

PdfFile *pdf_file_new(void) {
    PdfFile *f = (PdfFile *)xcalloc(1, sizeof *f);
    return f;
}

void pdf_file_free(PdfFile *f) {
    if (!f) return;
    loaded_free(f->impl);
    str_free(&f->error);
    free(f);
}

StrView pdf_file_error(const PdfFile *f) { return str_view(&f->error); }

// Fills the glyph cache for `page_index` if it holds another page, and
// says whether there is a page there at all -- every glyph-space
// function below opens with this.
static bool ensure_glyph_cache(PdfLoaded *l, int page_index) {
    if (l->glyph_cache_page == page_index) return true;
    const PdfPage *page = pdf_document_page(&l->document, page_index);
    if (!page) return false;
    pdf_text_page_glyph_boxes(l->file_data, l->file_len, &l->document.xref, page, &l->glyph_cache);
    l->glyph_cache_page = page_index;
    l->glyph_cache_rotate = page->rotate;
    return true;
}

static const PdfStructTree *struct_tree(PdfLoaded *l) {
    if (!l->struct_tree) {
        l->struct_tree = (PdfStructTree *)xmalloc(sizeof *l->struct_tree);
        pdf_struct_tree_init(l->struct_tree);
        pdf_struct_read(l->file_data, l->file_len, &l->document.xref, &l->document, l->struct_tree);
    }
    return l->struct_tree;
}

bool pdf_file_load_from_memory(PdfFile *f, const unsigned char *bytes, size_t len) {
    PdfLoaded *l = (PdfLoaded *)xcalloc(1, sizeof *l);
    l->file_data = (unsigned char *)xmalloc(len ? len : 1);
    if (len) memcpy(l->file_data, bytes, len);
    l->file_len = len;
    pdf_document_init(&l->document);
    l->render_cache = pdf_render_cache_new();
    l->glyph_cache_page = -1;
    pdf_document_load(&l->document, l->file_data, l->file_len);

    // PDFIUM_REMOVAL_PLAN.md Phase 12: a document that's encrypted but
    // couldn't be unlocked with an empty password reports the same
    // outcome PDFium's own FPDF_ERR_PASSWORD gave -- checked before the
    // generic "no pages" case below since pdf_document_load already
    // leaves the page list empty for this exact situation (both have no
    // pages, but this one has a more specific, useful message).
    // A failed load keeps whatever was loaded before.
    if (pdf_xref_is_encrypted(&l->document.xref) && !pdf_xref_encryption(&l->document.xref)) {
        str_set(&f->error, SV_LIT("password-protected (encrypted PDFs are not supported)"));
        loaded_free(l);
        return false;
    }
    if (pdf_document_page_count(&l->document) <= 0) {
        str_set(&f->error, SV_LIT("document has no pages"));
        loaded_free(l);
        return false;
    }
    loaded_free(f->impl);
    f->impl = l;
    return true;
}

int pdf_file_page_count(const PdfFile *f) { return f->impl ? pdf_document_page_count(&f->impl->document) : 0; }

double pdf_file_page_width_pt(const PdfFile *f, int page_index) {
    return f->impl ? pdf_document_page_width_pt(&f->impl->document, page_index) : 0;
}

double pdf_file_page_height_pt(const PdfFile *f, int page_index) {
    return f->impl ? pdf_document_page_height_pt(&f->impl->document, page_index) : 0;
}

// A hard ceiling on raster dimensions, enforced by reducing the scale
// rather than by clamping the pixel counts. Clamping them independently
// of the scale (which is what this did) silently *cropped* the page: the
// matrix below still placed content for the full requested size, so
// everything past 8192px simply fell off. Unreachable while
// rendered_scale was pinned near 2.0, and very reachable now that it
// follows the zoom.
enum { kMaxRasterPx = 8192 };

// One raster dimension: lround'ed, then at least 1 and at most kMaxRasterPx.
static int raster_px(double v) {
    const int r = (int)lround(v);
    return r < kMaxRasterPx ? (r < 1 ? 1 : r) : kMaxRasterPx;
}

static double render_scale(const PdfLoaded *l, int page_index, float px_per_pt, int *w, int *h) {
    const double page_w_pt = pdf_document_page_width_pt(&l->document, page_index);
    const double page_h_pt = pdf_document_page_height_pt(&l->document, page_index);
    double scale = (double)px_per_pt;
    if (page_w_pt > 0 && page_h_pt > 0) {
        const double max_scale = dmin((double)kMaxRasterPx / page_w_pt, (double)kMaxRasterPx / page_h_pt);
        if (scale > max_scale) scale = max_scale;
    }
    *w = raster_px(page_w_pt * scale);
    *h = raster_px(page_h_pt * scale);
    return scale;
}

bool pdf_file_render_size(const PdfFile *f, int page_index, float px_per_pt, int *out_w, int *out_h) {
    if (!f->impl) return false;
    if (!pdf_document_page(&f->impl->document, page_index)) return false;
    render_scale(f->impl, page_index, px_per_pt, out_w, out_h);
    return true;
}

bool pdf_file_render_page_into(PdfFile *f, int page_index, float px_per_pt, PdfCanvas *canvas, Str *out_warning) {
    if (!f->impl) return false;
    const PdfLoaded *l = f->impl;
    const PdfPage *page = pdf_document_page(&l->document, page_index);
    if (!page) return false;
    int w = 0, h = 0;
    const double scale = render_scale(l, page_index, px_per_pt, &w, &h);
    if (canvas->width != w || canvas->height != h) return false;

    const PdfMat ctm = pdf_page_to_device_matrix(page->effective_box[0], page->effective_box[1], page->effective_box[2],
                                                 page->effective_box[3], page->rotate, scale);
    PdfPageContentStatus status = {0, 0};
    Str content = STR_INIT;
    pdf_page_content(l->file_data, l->file_len, &l->document.xref, page, &content, &status);
    pdf_render_content_stream(str_view(&content), canvas, &ctm, &page->resources, l->file_data, l->file_len,
                              &l->document.xref, l->render_cache);
    str_free(&content);

    // A page whose /Contents stream(s) couldn't be resolved/decoded rendered
    // blank (all failed) or partial (some failed) with no other signal --
    // report it so the caller can warn instead of showing a silent white page.
    if (out_warning && status.streams_failed > 0) {
        bool all = status.streams_failed >= status.streams_total;
        str_clear(out_warning);
        str_appendf(out_warning,
                    "page %d rendered %s: %d of %d content stream(s) could not be decoded (unsupported or corrupt "
                    "PDF feature)",
                    page_index + 1, all ? "blank" : "partially", status.streams_failed, status.streams_total);
    }
    return true;
}

bool pdf_file_render_page(PdfFile *f, int page_index, float px_per_pt, PdfCanvas *out, Str *out_warning) {
    int w = 0, h = 0;
    if (!pdf_file_render_size(f, page_index, px_per_pt, &w, &h)) return false;
    pdf_canvas_init_white(out, w, h);
    return pdf_file_render_page_into(f, page_index, px_per_pt, out, out_warning);
}

void pdf_file_search(PdfFile *f, StrView query, size_t context_limit, PdfTextHitList *out) {
    if (!f->impl) return;
    if (query.len == 0) return;
    PdfLoaded *l = f->impl;
    if (!l->search_index) {
        l->search_index = (PdfSearchIndex *)xcalloc(1, sizeof *l->search_index);
        pdf_text_build_search_index(l->file_data, l->file_len, &l->document, l->search_index);
    }
    pdf_text_search(l->search_index, query, context_limit, out);
}

void pdf_file_match_rects_for_page(const PdfFile *f, int page_index, float px_per_pt, const PdfTextHit *matches,
                                   size_t nmatches, PdfTextHighlightList *out) {
    out->len = 0;
    if (!f->impl) return;
    // match_index in the result indexes back into `matches`.
    pdf_text_match_rects_for_page(&f->impl->document, page_index, px_per_pt, matches, nmatches, out);
}

void pdf_file_outline(const PdfFile *f, PdfOutlineList *out) {
    if (!f->impl) return;
    pdf_outline_read(f->impl->file_data, f->impl->file_len, &f->impl->document.xref, &f->impl->document, out);
}

void pdf_file_page_links(const PdfFile *f, int page_index, float px_per_pt, PdfPageLinkList *out) {
    if (!f->impl) return;
    pdf_links_page(f->impl->file_data, f->impl->file_len, &f->impl->document.xref, &f->impl->document, page_index,
                   px_per_pt, out);
}

void pdf_file_page_annots(const PdfFile *f, int page_index, PdfMarkupAnnotList *out) {
    if (!f->impl) return;
    pdf_annots_page(f->impl->file_data, f->impl->file_len, &f->impl->document.xref, &f->impl->document, page_index,
                    out);
}

void pdf_annot_overlay_init(PdfAnnotOverlay *o) {
    memset(o, 0, sizeof *o);
    o->r = 1;
    o->g = 1;
    o->a = 0.4f;
    o->from_file = true;
    o->pending_index = -1;
}

void pdf_annot_overlay_free(PdfAnnotOverlay *o) {
    array_free(&o->rects);
    str_free(&o->contents);
}

void pdf_annot_overlay_copy(PdfAnnotOverlay *dst, const PdfAnnotOverlay *src) {
    *dst = *src;
    dst->rects = (PdfAnnotRectList){NULL, 0, 0};
    if (src->rects.len) {
        array_reserve(&dst->rects, src->rects.len);
        memcpy(dst->rects.items, src->rects.items, src->rects.len * sizeof *src->rects.items);
        dst->rects.len = src->rects.len;
    }
    dst->contents = str_from(str_view(&src->contents));
}

void pdf_annot_overlay_list_free(PdfAnnotOverlayList *list) {
    for (size_t i = 0; i < list->len; i++) pdf_annot_overlay_free(&list->items[i]);
    array_free(list);
}

// Transforms a point-space axis-aligned box (two opposite corners) into a
// device-pixel PdfAnnotRect (normalized so x0<=x1, y0<=y1).
static PdfAnnotRect to_device(const PdfMat *m, double px0, double py0, double px1, double py1) {
    double ax, ay, bx, by;
    pdf_mat_transform(m, px0, py0, &ax, &ay);
    pdf_mat_transform(m, px1, py1, &bx, &by);
    PdfAnnotRect r;
    r.x0 = (float)dmin(ax, bx);
    r.x1 = (float)dmax(ax, bx);
    r.y0 = (float)dmin(ay, by);
    r.y1 = (float)dmax(ay, by);
    return r;
}

// std::min({a, b, c, d}) / std::max({...}).
static double min4(double a, double b, double c, double d) { return dmin(dmin(dmin(a, b), c), d); }
static double max4(double a, double b, double c, double d) { return dmax(dmax(dmax(a, b), c), d); }

static void emit_overlay(const PdfMat *m, const PdfMarkupAnnot *a, bool from_file, int pending_index,
                         PdfAnnotOverlayList *out) {
    PdfAnnotOverlay d;
    memset(&d, 0, sizeof d);
    d.kind = a->kind == PDF_ANNOT_HIGHLIGHT ? 0 : 1;
    d.r = (float)a->color[0];
    d.g = (float)a->color[1];
    d.b = (float)a->color[2];
    d.a = (float)a->opacity;
    str_set(&d.contents, str_view(&a->contents));
    d.from_file = from_file;
    d.pending_index = pending_index;
    d.src_obj = a->src_obj;
    d.src_gen = a->src_gen;
    d.page = a->page;
    if (a->kind == PDF_ANNOT_HIGHLIGHT) {
        for (size_t i = 0; i < a->quads.len; i++) {
            const PdfQuad *q = &a->quads.items[i];
            double minx = min4(q->x1, q->x2, q->x3, q->x4);
            double maxx = max4(q->x1, q->x2, q->x3, q->x4);
            double miny = min4(q->y1, q->y2, q->y3, q->y4);
            double maxy = max4(q->y1, q->y2, q->y3, q->y4);
            array_push(&d.rects, to_device(m, minx, miny, maxx, maxy));
        }
    }
    // Icon/hit rect from /Rect (also the note's device-pixel marker).
    PdfAnnotRect rr = to_device(m, a->rect[0], a->rect[1], a->rect[2], a->rect[3]);
    if (a->kind == PDF_ANNOT_TEXT) array_push(&d.rects, rr);
    d.bx0 = rr.x0;
    d.by0 = rr.y0;
    d.bx1 = rr.x1;
    d.by1 = rr.y1;
    // For a highlight, widen the bbox to cover all quad rects.
    for (size_t i = 0; i < d.rects.len; i++) {
        const PdfAnnotRect *r = &d.rects.items[i];
        d.bx0 = fminf_std(d.bx0, r->x0);
        d.by0 = fminf_std(d.by0, r->y0);
        d.bx1 = fmaxf_std(d.bx1, r->x1);
        d.by1 = fmaxf_std(d.by1, r->y1);
    }
    array_push(out, d);
}

static PdfMat page_matrix(const PdfPage *page, float px_per_pt) {
    return pdf_page_to_device_matrix(page->effective_box[0], page->effective_box[1], page->effective_box[2],
                                     page->effective_box[3], page->rotate, (double)px_per_pt);
}

void pdf_file_annot_draw_for_page(const PdfFile *f, int page_index, float px_per_pt, const PdfMarkupAnnot *pending,
                                  size_t npending, const PdfMarkupAnnot *edits, size_t nedits,
                                  const PdfAnnotDelete *deletes, size_t ndeletes, PdfAnnotOverlayList *out) {
    if (!f->impl) return;
    const PdfPage *page = pdf_document_page(&f->impl->document, page_index);
    if (!page) return;
    const PdfMat m = page_matrix(page, px_per_pt);

    PdfMarkupAnnotList annots = {NULL, 0, 0};
    pdf_file_page_annots(f, page_index, &annots);
    for (size_t i = 0; i < annots.len; i++) {
        const PdfMarkupAnnot *a = &annots.items[i];
        // Skip file annotations scheduled for deletion.
        bool deleted = false;
        for (size_t k = 0; k < ndeletes; k++) {
            if (deletes[k].page == page_index && deletes[k].obj_num == a->src_obj) {
                deleted = true;
                break;
            }
        }
        if (deleted) continue;
        // Apply an unsaved edit (new contents/colour) if one targets this obj.
        const PdfMarkupAnnot *shown = a;
        for (size_t k = 0; k < nedits; k++) {
            if (edits[k].src_obj == a->src_obj && edits[k].page == page_index) {
                shown = &edits[k];
                break;
            }
        }
        emit_overlay(&m, shown, /*from_file=*/true, -1, out);
    }
    pdf_markup_annot_list_free(&annots);
    for (size_t i = 0; i < npending; ++i) {
        if (pending[i].page == page_index) emit_overlay(&m, &pending[i], /*from_file=*/false, (int)i, out);
    }
}

bool pdf_file_device_px_to_point(const PdfFile *f, int page_index, float px_per_pt, double dx, double dy,
                                 double *out_px, double *out_py) {
    if (!f->impl) return false;
    const PdfPage *page = pdf_document_page(&f->impl->document, page_index);
    if (!page) return false;
    const PdfMat m = page_matrix(page, px_per_pt);
    // Forward: dx = a*x + c*y + e ; dy = b*x + d*y + f. Invert the 2x2.
    double det = m.a * m.d - m.c * m.b;
    if (fabs(det) < 1e-12) return false;
    double ox = dx - m.e, oy = dy - m.f;
    *out_px = (m.d * ox - m.c * oy) / det;
    *out_py = (-m.b * ox + m.a * oy) / det;
    return true;
}

static void rects_to_quads(const PdfTextRectList *rects, PdfQuadList *out) {
    for (size_t i = 0; i < rects->len; i++) {
        const PdfTextRect *r = &rects->items[i];
        PdfQuad q;
        q.x1 = r->left;
        q.y1 = r->top;
        q.x2 = r->right;
        q.y2 = r->top;
        q.x3 = r->left;
        q.y3 = r->bottom;
        q.x4 = r->right;
        q.y4 = r->bottom;
        array_push(out, q);
    }
}

void pdf_file_selection_quads(PdfFile *f, int page_index, float px_per_pt, double dax, double day, double dbx,
                              double dby, PdfQuadList *out) {
    if (!f->impl) return;
    double ax, ay, bx, by;
    if (!pdf_file_device_px_to_point(f, page_index, px_per_pt, dax, day, &ax, &ay)) return;
    if (!pdf_file_device_px_to_point(f, page_index, px_per_pt, dbx, dby, &bx, &by)) return;
    PdfLoaded *l = f->impl;
    if (!ensure_glyph_cache(l, page_index)) return;
    PdfTextRectList rects = {NULL, 0, 0};
    pdf_text_selection_rects(l->glyph_cache.items, l->glyph_cache.len, ax, ay, bx, by, l->glyph_cache_rotate, &rects);
    rects_to_quads(&rects, out);
    free(rects.items);
}

void pdf_file_page_glyphs(PdfFile *f, int page_index, PdfGlyphBoxList *out) {
    if (!f->impl) return;
    PdfLoaded *l = f->impl;
    if (!ensure_glyph_cache(l, page_index)) return;
    array_reserve(out, out->len + l->glyph_cache.len);
    for (size_t i = 0; i < l->glyph_cache.len; i++) {
        const PdfTextBox *g = &l->glyph_cache.items[i];
        PdfGlyphBox b;
        b.left = g->left;
        b.top = g->top;
        b.right = g->right;
        b.bottom = g->bottom;
        array_push(out, b);
    }
}

bool pdf_file_page_text_rows(PdfFile *f, int page_index, PdfGlyphRowList *out) {
    if (!f->impl) return false;
    PdfLoaded *l = f->impl;
    if (!ensure_glyph_cache(l, page_index)) return false;
    pdf_text_page_rows(l->glyph_cache.items, l->glyph_cache.len, l->glyph_cache_rotate, out);
    return true;
}

void pdf_file_selection_quads_for_glyphs(PdfFile *f, int page_index, int gi_a, int gi_b, PdfQuadList *out) {
    if (!f->impl) return;
    PdfLoaded *l = f->impl;
    if (!ensure_glyph_cache(l, page_index)) return;
    const PdfTextBox *g = l->glyph_cache.items;
    const size_t n = l->glyph_cache.len;
    if (n == 0) return;
    const int last = (int)n - 1;
    int lo = gi_a < gi_b ? gi_a : gi_b;
    int hi = gi_a < gi_b ? gi_b : gi_a;
    lo = lo < 0 ? 0 : lo > last ? last : lo;
    hi = hi < 0 ? 0 : hi > last ? last : hi;
    // Pass the two glyph centres so the selection picks exactly [lo..hi].
    double ax = (g[lo].left + g[lo].right) / 2.0;
    double ay = (g[lo].top + g[lo].bottom) / 2.0;
    double bx = (g[hi].left + g[hi].right) / 2.0;
    double by = (g[hi].top + g[hi].bottom) / 2.0;
    PdfTextRectList rects = {NULL, 0, 0};
    pdf_text_selection_rects(g, n, ax, ay, bx, by, l->glyph_cache_rotate, &rects);
    rects_to_quads(&rects, out);
    free(rects.items);
}

// A run of glyph indices turned into readable text, with the page's own
// visual rows deciding where the lines are.
//
// Both selection paths hand over a flat list of glyph indices that may
// span several rows -- the keyboard's one is caret_rows flattened, the
// mouse's is a contiguous range. Joining such a list glyph by glyph
// means inferring the line breaks from vertical steps, and inside a
// formula every step between baselines reads as one, which shredded a
// selected equation into a fragment per line. The rows are already
// known here, so they are used instead of guessed: indices are grouped
// by the row they fall in, rows come out in page order, and each row
// becomes one line.
static void join_indices_by_rows(const PdfLoaded *l, const int *indices, size_t nidx, Str *out) {
    const size_t n = l->glyph_cache.len;
    PdfGlyphRowList page_rows = {NULL, 0, 0};
    pdf_text_page_rows(l->glyph_cache.items, n, l->glyph_cache_rotate, &page_rows);

    // Keep each row's glyphs in the row's own left-to-right (and
    // baseline-aware) order rather than the order the caller listed
    // them, so a selection reads the way the page does.
    bool *want = (bool *)xcalloc(n ? n : 1, sizeof *want);
    for (size_t i = 0; i < nidx; i++)
        if (indices[i] >= 0 && indices[i] < (int)n) want[indices[i]] = true;
    PdfTextIndices *rows = (PdfTextIndices *)xcalloc(page_rows.len ? page_rows.len : 1, sizeof *rows);
    size_t nrows = 0;
    for (size_t r = 0; r < page_rows.len; ++r) {
        PdfTextIndices picked = {NULL, 0, 0};
        const PdfTextIndices *row = &page_rows.items[r].glyphs;
        for (size_t i = 0; i < row->len; i++)
            if (want[row->items[i]]) array_push(&picked, row->items[i]);
        if (picked.len != 0) rows[nrows++] = picked;
    }
    pdf_text_join_rows(l->glyph_cache.items, n, rows, nrows, l->glyph_cache_rotate, out);
    for (size_t r = 0; r < nrows; r++) free(rows[r].items);
    free(rows);
    free(want);
    pdf_glyph_row_list_free(&page_rows);
}

void pdf_file_text_for_glyphs(PdfFile *f, int page_index, const int *glyph_indices, size_t n, Str *out) {
    str_clear(out);
    if (!f->impl || !ensure_glyph_cache(f->impl, page_index)) return;
    join_indices_by_rows(f->impl, glyph_indices, n, out);
}

void pdf_file_selection_text(PdfFile *f, int page_index, float px_per_pt, double dax, double day, double dbx,
                             double dby, Str *out) {
    str_clear(out);
    if (!f->impl) return;
    double ax, ay, bx, by;
    if (!pdf_file_device_px_to_point(f, page_index, px_per_pt, dax, day, &ax, &ay)) return;
    if (!pdf_file_device_px_to_point(f, page_index, px_per_pt, dbx, dby, &bx, &by)) return;
    PdfLoaded *l = f->impl;
    if (!ensure_glyph_cache(l, page_index)) return;
    // The same nearest-glyph-to-each-end resolution the selection quads
    // use, so what gets copied is exactly what was drawn as selected.
    PdfTextIndices indices = {NULL, 0, 0};
    pdf_text_selection_range(l->glyph_cache.items, l->glyph_cache.len, ax, ay, bx, by, l->glyph_cache_rotate,
                             &indices);
    join_indices_by_rows(l, indices.items, indices.len, out);
    free(indices.items);
}

void pdf_file_page_text(PdfFile *f, int page_index, Str *out) {
    str_clear(out);
    if (!f->impl || !ensure_glyph_cache(f->impl, page_index)) return;
    PdfLoaded *l = f->impl;
    // Visual order, not the content stream's: a typeset page routinely
    // emits its running header and footnotes after the body, and reading
    // it back in that order gives a reader (or a model being handed the
    // page as context) the furniture spliced into the middle of a
    // sentence. pdf_text_page_rows already sorts this out for the caret.
    // Joined row by row rather than as one flat run of indices:
    // pdf_text_join_glyphs has to infer line breaks from vertical steps,
    // and inside a formula every step between baselines looks like one,
    // so a displayed equation came back shredded a fragment per line.
    // Handing the rows over means the breaks are known rather than
    // guessed.
    PdfGlyphRowList page_rows = {NULL, 0, 0};
    pdf_text_page_rows(l->glyph_cache.items, l->glyph_cache.len, l->glyph_cache_rotate, &page_rows);
    PdfTextIndices *rows = (PdfTextIndices *)xcalloc(page_rows.len ? page_rows.len : 1, sizeof *rows);
    for (size_t r = 0; r < page_rows.len; r++) rows[r] = page_rows.items[r].glyphs;
    pdf_text_join_rows(l->glyph_cache.items, l->glyph_cache.len, rows, page_rows.len, l->glyph_cache_rotate, out);
    free(rows);
    pdf_glyph_row_list_free(&page_rows);
}

void pdf_file_quads_to_device_rects(const PdfFile *f, int page_index, float px_per_pt, const PdfQuad *quads,
                                    size_t nquads, PdfAnnotRectList *out) {
    if (!f->impl) return;
    const PdfPage *page = pdf_document_page(&f->impl->document, page_index);
    if (!page) return;
    const PdfMat m = page_matrix(page, px_per_pt);
    for (size_t i = 0; i < nquads; i++) {
        const PdfQuad *q = &quads[i];
        double minx = min4(q->x1, q->x2, q->x3, q->x4);
        double maxx = max4(q->x1, q->x2, q->x3, q->x4);
        double miny = min4(q->y1, q->y2, q->y3, q->y4);
        double maxy = max4(q->y1, q->y2, q->y3, q->y4);
        array_push(out, to_device(&m, minx, miny, maxx, maxy));
    }
}

bool pdf_file_is_tagged(PdfFile *f) {
    if (!f->impl) return false;
    const PdfStructTree *tree = struct_tree(f->impl);
    return tree->present && tree->roots.len != 0;
}

const A11yDocument *pdf_file_accessibility(PdfFile *f) {
    if (!f->impl) return NULL;
    PdfLoaded *l = f->impl;
    if (!l->a11y) {
        l->a11y = (A11yDocument *)xmalloc(sizeof *l->a11y);
        a11y_document_init(l->a11y);
        a11y_from_pdf(l->file_data, l->file_len, &l->document, l->a11y);
    }
    return l->a11y;
}

void pdf_described_region_init(PdfDescribedRegion *r) { memset(r, 0, sizeof *r); }

void pdf_described_region_free(PdfDescribedRegion *r) {
    str_free(&r->kind);
    str_free(&r->text);
}

void pdf_described_region_copy(PdfDescribedRegion *dst, const PdfDescribedRegion *src) {
    *dst = *src;
    dst->kind = str_from(str_view(&src->kind));
    dst->text = str_from(str_view(&src->text));
}

void pdf_described_region_list_free(PdfDescribedRegionList *list) {
    for (size_t i = 0; i < list->len; i++) pdf_described_region_free(&list->items[i]);
    array_free(list);
}

// The elements with words for what they show, and the marked content of
// this page under each (its own, and its descendants').
typedef struct Described {
    size_t element;
    PdfTextIndices mcids;
} Described;

typedef struct WalkItem {
    int index;
    size_t owner;  // index into `described` it reports to, or NPOS
} WalkItem;

#define NPOS ((size_t)-1)

typedef struct Extent {
    bool any;
    double l, b, r, t;
} Extent;

static void extent_add(const Described *d, int mcid, double left, double bottom, double right, double top, Extent *e) {
    bool found = false;
    for (size_t i = 0; i < d->mcids.len; i++)
        if (d->mcids.items[i] == mcid) {
            found = true;
            break;
        }
    if (!found) return;
    if (!e->any) e->l = left, e->b = bottom, e->r = right, e->t = top, e->any = true;
    e->l = dmin(e->l, left), e->b = dmin(e->b, bottom), e->r = dmax(e->r, right), e->t = dmax(e->t, top);
}

void pdf_file_described_boxes(PdfFile *f, int page_index, float px_per_pt, PdfDescribedRegionList *out) {
    if (!f->impl) return;
    PdfLoaded *l = f->impl;
    const PdfStructTree *tree = struct_tree(l);
    const PdfPage *page = pdf_document_page(&l->document, page_index);
    if (!page || !tree->present) return;
    ARRAY(Described) described = ARRAY_INIT;
    ARRAY(WalkItem) walk = ARRAY_INIT;
    for (size_t i = 0; i < tree->roots.len; i++) {
        WalkItem w = {tree->roots.items[i], NPOS};
        array_push(&walk, w);
    }
    while (walk.len != 0) {
        const WalkItem top = array_pop(&walk);
        const PdfStructElement *e = &tree->elements.items[top.index];
        size_t owner = top.owner;
        const StrView role = str_view(&e->role);
        const bool words = (e->alt.len != 0 && (sv_eq_cstr(role, "Figure") || sv_eq_cstr(role, "Formula"))) ||
                           (sv_eq_cstr(role, "Table") && e->summary.len != 0);
        if (words && owner == NPOS) {
            owner = described.len;
            Described d = {(size_t)top.index, {NULL, 0, 0}};
            array_push(&described, d);
        }
        for (size_t k = 0; k < e->kids.len; k++) {
            const PdfStructKid *kid = &e->kids.items[k];
            if (kid->kind == PDF_STRUCT_KID_ELEMENT) {
                WalkItem w = {kid->element, owner};
                array_push(&walk, w);
            } else if (kid->kind == PDF_STRUCT_KID_CONTENT && owner != NPOS && kid->page == page_index &&
                       kid->mcid >= 0) {
                array_push(&described.items[owner].mcids, kid->mcid);
            }
        }
    }
    free(walk.items);
    bool any_mcids = false;
    for (size_t i = 0; i < described.len; i++)
        if (described.items[i].mcids.len != 0) any_mcids = true;

    Str content = STR_INIT;
    if (any_mcids) pdf_page_content(l->file_data, l->file_len, &l->document.xref, page, &content, NULL);
    if (content.len != 0) {
        PdfCanvas canvas;
        pdf_canvas_init_white(&canvas, 1, 1);
        PdfTextGlyphList glyphs = {NULL, 0, 0};
        PdfMarkedBoxList marked = {NULL, 0, 0};
        const PdfMat identity = PDF_MAT_IDENTITY;
        pdf_extract_content_stream_text(str_view(&content), &canvas, &identity, &page->resources, l->file_data,
                                        l->file_len, &l->document.xref, &glyphs, &marked, NULL);
        pdf_canvas_free(&canvas);
        const PdfMat m = page_matrix(page, px_per_pt);
        for (size_t di = 0; di < described.len; di++) {
            const Described *d = &described.items[di];
            if (d->mcids.len == 0) continue;
            Extent e = {false, 0, 0, 0, 0};
            for (size_t i = 0; i < glyphs.len; i++) {
                const PdfTextGlyph *g = &glyphs.items[i];
                if (g->mcid >= 0) extent_add(d, g->mcid, g->left, g->bottom, g->right, g->top, &e);
            }
            for (size_t i = 0; i < marked.len; i++) {
                const PdfMarkedBox *mb = &marked.items[i];
                extent_add(d, mb->mcid, mb->left, mb->bottom, mb->right, mb->top, &e);
            }
            if (!e.any) continue;
            const PdfStructElement *el = &tree->elements.items[d->element];
            double ax, ay, bx, by;
            pdf_mat_transform(&m, e.l, e.b, &ax, &ay);
            pdf_mat_transform(&m, e.r, e.t, &bx, &by);
            PdfDescribedRegion box;
            memset(&box, 0, sizeof box);
            box.x0 = (float)dmin(ax, bx);
            box.x1 = (float)dmax(ax, bx);
            box.y0 = (float)dmin(ay, by);
            box.y1 = (float)dmax(ay, by);
            str_set(&box.kind, str_view(&el->role));
            str_set(&box.text, str_view(sv_eq_cstr(str_view(&el->role), "Table") ? &el->summary : &el->alt));
            array_push(out, box);
        }
        pdf_text_glyph_list_free(&glyphs);
        free(marked.items);
    }
    str_free(&content);
    for (size_t i = 0; i < described.len; i++) free(described.items[i].mcids.items);
    free(described.items);
}

void pdf_file_bytes_with_annot_changes(PdfFile *f, const PdfMarkupAnnot *adds, size_t nadds,
                                       const PdfMarkupAnnot *edits, size_t nedits, const PdfAnnotDelete *deletes,
                                       size_t ndeletes, time_t now, Str *out) {
    str_clear(out);
    if (!f->impl) {
        str_set(&f->error, SV_LIT("no document loaded"));
        return;
    }
    PdfLoaded *l = f->impl;
    Str err = STR_INIT;
    const bool ok = pdfwrite_build_incremental_update(l->file_data, l->file_len, &l->document.xref, &l->document, adds,
                                                      nadds, edits, nedits, deletes, ndeletes, now, out, &err);
    // e.g. "cannot add annotations to an encrypted PDF"
    if (out->len == 0) str_set(&f->error, ok ? SV_LIT("") : str_view(&err));
    str_free(&err);
}

// --- a document shared by reference --------------------------------------

void pdf_doc_init(PdfDocCore *doc) {
    memset(doc, 0, sizeof *doc);
    doc->file = pdf_file_new();
}

void pdf_doc_free(PdfDocCore *doc) {
    if (doc->a11y && doc->a11y_free) doc->a11y_free(doc->a11y);
    doc->a11y = NULL;
    pdf_file_free(doc->file);
    doc->file = NULL;
    str_free(&doc->error);
}

PdfDocCore *pdf_doc_new(void) {
    PdfDocCore *doc = (PdfDocCore *)xmalloc(sizeof *doc);
    pdf_doc_init(doc);
    atomic_int_store(&doc->refs, 1);
    return doc;
}

PdfDocCore *pdf_doc_ref(PdfDocCore *doc) {
    atomic_int_add(&doc->refs, 1);
    return doc;
}

void pdf_doc_unref(PdfDocCore *doc) {
    if (!doc || atomic_int_add(&doc->refs, -1) != 1) return;
    pdf_doc_free(doc);
    free(doc);
}

bool pdf_doc_load(PdfDocCore *doc, const unsigned char *bytes, size_t len) {
    const bool ok = pdf_file_load_from_memory(doc->file, bytes, len);
    if (ok && doc->a11y) {
        if (doc->a11y_free) doc->a11y_free(doc->a11y);
        doc->a11y = NULL;
    }
    str_set(&doc->error, pdf_file_error(doc->file));
    return ok;
}

void pdf_doc_bytes_with_annot_changes(PdfDocCore *doc, const PdfMarkupAnnot *adds, size_t nadds, const PdfMarkupAnnot *edits,
                                      size_t nedits, const PdfAnnotDelete *deletes, size_t ndeletes, time_t now, Str *out) {
    pdf_file_bytes_with_annot_changes(doc->file, adds, nadds, edits, nedits, deletes, ndeletes, now, out);
    str_set(&doc->error, pdf_file_error(doc->file));
}
