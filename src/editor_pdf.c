// The PDF viewer's editor state: buffer and pane stores, rasterizing on a
// worker job, scrolling and zoom, search, the annotate-mode caret and
// selections, annotations and their save, auto-reload and the
// Pdf/PdfNav/PdfAnnotate keys. See editor_pdf.h.

#include "editor_pdf.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/thread.h"
#include "editor_notify.h"
#include "editor_state.h"
#include "gfx/input.h"
#include "job.h"
#include "text_quality.h"

// Zoom steps and limits for +/-/= and the wheel.
static const float kPdfZoomStep = 1.25f;
static const float kMinPdfZoom = 0.1f;
static const float kMaxPdfZoom = 8.0f;
// When a drifted `zoom` gets folded into a fresh render at a new
// rendered_scale, i.e. when the page stops being a resampled bitmap and
// becomes a real render again. The band is tight enough that the raster is
// always within a few percent of its displayed size, and the re-render is
// debounced: while the user is still zooming, the cheap GPU scale carries
// the view, and a real render replaces it once they stop. The hard band is
// for a jump too big to leave on screen even briefly.
static const float kZoomSettleLo = 0.96f, kZoomSettleHi = 1.04f;
static const float kZoomSettleHardLo = 0.5f, kZoomSettleHardHi = 2.0f;
// Long enough that holding +/- or spinning a wheel re-renders once at the
// end rather than at every step, short enough not to read as lag.
static const double kZoomSettleDelaySec = 0.15;
// Budget for one pane's cached page rasters: raster bytes grow with the
// square of rendered_scale, so the number of pages kept falls as the scale
// rises. At the 2.0 baseline this is ~24 letter pages.
static const size_t kPdfRasterBudgetBytes = 192u * 1024u * 1024u;
// ...and a ceiling on any single page's raster (about 415dpi on a letter
// page), which is what stops the scale itself from running away.
static const size_t kPdfPageRasterCapBytes = 64u * 1024u * 1024u;
// How often the auto-reload watcher stat()s the open PDFs' files, and how
// long a changed stamp must hold still before the file is re-read.
static const double kPdfAutoReloadPollSec = 0.25;
static const double kPdfAutoReloadSettleSec = 0.4;
// The wheel's step (one notch) for scrolling and Ctrl-zoom, as in the
// image and HTML panes.
static const float kWheelPixelsPerNotch = 50.0f;
static const float kWheelZoomStepPerNotch = 1.25f;
// The `/` picker's context-snippet limit.
static const size_t kFindResultLimit = 2000;

// std::min/std::max/std::clamp, exactly (NaN included).
static double dmin(double a, double b) { return b < a ? b : a; }
static double dmax(double a, double b) { return a < b ? b : a; }
static int imin(int a, int b) { return b < a ? b : a; }
static int imax(int a, int b) { return a < b ? b : a; }
static float fmaxf_(float a, float b) { return a < b ? b : a; }
static int iclamp(int v, int lo, int hi) { return v < lo ? lo : hi < v ? hi : v; }
static float fclamp(float v, float lo, float hi) { return v < lo ? lo : hi < v ? hi : v; }
static double dclamp(double v, double lo, double hi) { return v < lo ? lo : hi < v ? hi : v; }

static double monotonic_seconds(void) { return (double)time_monotonic_ns() / 1e9; }

static void set_status(struct EditorState *editor, StrView msg) { str_set(&editor->status_message_, msg); }
static void set_status_cstr(struct EditorState *editor, const char *msg) { set_status(editor, sv_from_cstr(msg)); }

static void notify_warn(struct EditorState *editor, StrView msg) {
    editor_notify_push(editor, msg, EDITOR_NOTIFY_WARN, sv_from_cstr(""), NULL, 0, 0, 0, false);
}

static void mark_buffer_modified(struct EditorState *editor, int buffer_id) {
    BufferCore *buf = editor_pdf_host_buffer(editor, buffer_id);
    if (buf) buf->modified = true;
}

static bool stamp_eq(DiskStamp a, DiskStamp b) { return a.valid == b.valid && a.mtime == b.mtime && a.size == b.size; }
static DiskStamp stamp_none(void) {
    DiskStamp s;
    s.valid = false;
    s.mtime = 0;
    s.size = -1;
    return s;
}

// Appends `cp` as UTF-8, as the C++ editor's AppendUtf8 did (no validation).
static void append_utf8(Str *s, int cp) {
    if (cp < 0x80) {
        str_push(s, (char)cp);
    } else if (cp < 0x800) {
        str_push(s, (char)(0xC0 | (cp >> 6)));
        str_push(s, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        str_push(s, (char)(0xE0 | (cp >> 12)));
        str_push(s, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(s, (char)(0x80 | (cp & 0x3F)));
    } else {
        str_push(s, (char)(0xF0 | (cp >> 18)));
        str_push(s, (char)(0x80 | ((cp >> 12) & 0x3F)));
        str_push(s, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(s, (char)(0x80 | (cp & 0x3F)));
    }
}

// --- Annotation targets -------------------------------------------------------------

void editor_pdf_annot_target_init(PdfAnnotTarget *t) {
    memset(t, 0, sizeof *t);
    t->page = -1;
    t->pending_index = -1;
}

void editor_pdf_annot_target_free(PdfAnnotTarget *t) { str_free(&t->contents); }

void editor_pdf_annot_target_copy(PdfAnnotTarget *dst, const PdfAnnotTarget *src) {
    *dst = *src;
    dst->contents = str_from(str_view(&src->contents));
}

static void target_assign(PdfAnnotTarget *dst, const PdfAnnotTarget *src) {
    if (dst == src) return;
    editor_pdf_annot_target_free(dst);
    editor_pdf_annot_target_copy(dst, src);
}

// --- Small list helpers -------------------------------------------------------------

static void markup_list_clear(PdfMarkupAnnotList *l) {
    for (size_t i = 0; i < l->len; i++) pdf_markup_annot_free(&l->items[i]);
    l->len = 0;
}

static void markup_list_remove(PdfMarkupAnnotList *l, size_t i) {
    pdf_markup_annot_free(&l->items[i]);
    array_remove(l, i);
}

// Drops every edit of file object `src_obj`, keeping the others in order.
static void edits_remove_obj(PdfMarkupAnnotList *edits, int src_obj) {
    size_t w = 0;
    for (size_t r = 0; r < edits->len; r++) {
        if (edits->items[r].src_obj == src_obj) {
            pdf_markup_annot_free(&edits->items[r]);
        } else {
            edits->items[w++] = edits->items[r];
        }
    }
    edits->len = w;
}

static void caret_rows_clear(PdfCaretRows *rows) {
    for (size_t i = 0; i < rows->len; i++) array_free(&rows->items[i]);
    rows->len = 0;
}

static void caret_rows_free(PdfCaretRows *rows) {
    caret_rows_clear(rows);
    array_free(rows);
}

// A page's navigable rows: every non-empty visual row, equations included
// (their glyphs are ordered so walking one is monotonic).
static void page_rows(const PdfDocCore *doc, int page, PdfCaretRows *out) {
    PdfGlyphRowList rows = {NULL, 0, 0};
    if (pdf_file_page_text_rows(doc->file, page, &rows)) {
        for (size_t i = 0; i < rows.len; i++) {
            const PdfTextIndices *g = &rows.items[i].glyphs;
            if (g->len == 0) continue;
            PdfIntList row = {NULL, 0, 0};
            array_reserve(&row, g->len);
            memcpy(row.items, g->items, g->len * sizeof *g->items);
            row.len = g->len;
            array_push(out, row);
        }
        pdf_glyph_row_list_free(&rows);
    }
}

static void caret_rows_copy(PdfCaretRows *dst, const PdfCaretRows *src) {
    for (size_t i = 0; i < src->len; i++) {
        PdfIntList row = {NULL, 0, 0};
        if (src->items[i].len) {
            array_reserve(&row, src->items[i].len);
            memcpy(row.items, src->items[i].items, src->items[i].len * sizeof *row.items);
            row.len = src->items[i].len;
        }
        array_push(dst, row);
    }
}

void editor_pdf_page_quads_clear(PdfPageQuadsList *l) {
    for (size_t i = 0; i < l->len; i++) array_free(&l->items[i].quads);
    l->len = 0;
}

static const PdfQuadList *quads_pages_find(const PdfPageQuadsList *l, int page) {
    for (size_t i = 0; i < l->len; i++)
        if (l->items[i].page == page) return &l->items[i].quads;
    return NULL;
}

static void quads_copy(PdfQuadList *dst, const PdfQuadList *src) {
    dst->len = 0;
    if (!src->len) return;
    array_reserve(dst, src->len);
    memcpy(dst->items, src->items, src->len * sizeof *src->items);
    dst->len = src->len;
}

static PdfQuad quad_of_box(double left, double top, double right, double bottom) {
    // Point space, y-up (top >= bottom). QuadPoints order UL,UR,LL,LR.
    PdfQuad q;
    q.x1 = left;
    q.y1 = top;
    q.x2 = right;
    q.y2 = top;
    q.x3 = left;
    q.y3 = bottom;
    q.x4 = right;
    q.y4 = bottom;
    return q;
}

static void clear_selection(PdfSession *sess) {
    sess->sel_quads.len = 0;
    editor_pdf_page_quads_clear(&sess->sel_quads_pages);
}

// --- Rasters -------------------------------------------------------------------------

static void raster_clear(PdfPageRaster *r) {
    array_free(&r->rgba);
    array_free(&r->highlights);
    pdf_page_link_list_free(&r->links);
    pdf_annot_overlay_list_free(&r->annots);
    pdf_described_region_list_free(&r->described);
    r->w = r->h = 0;
    r->generation = 0;
}

void editor_pdf_rasters_clear(PdfPageRasterList *l) {
    for (size_t i = 0; i < l->len; i++) raster_clear(&l->items[i]);
    l->len = 0;
}

static PdfPageRaster *raster_find(const PdfPageRasterList *l, int page) {
    for (size_t i = 0; i < l->len; i++)
        if (l->items[i].page == page) return &l->items[i];
    return NULL;
}

// The slot for `page`, emptied (what `rasters[page] = ...` replaced).
static PdfPageRaster *raster_slot(PdfPageRasterList *l, int page) {
    PdfPageRaster *r = raster_find(l, page);
    if (r) {
        raster_clear(r);
        return r;
    }
    PdfPageRaster blank;
    memset(&blank, 0, sizeof blank);
    blank.page = page;
    array_push(l, blank);
    return &array_last(l);
}

static void page_highlights(const PdfSession *sess, int page, PdfTextHighlightList *out) {
    out->len = 0;
    if (sess->search_matches.len == 0) return;
    PdfTextHighlightList l = {NULL, 0, 0};
    pdf_file_match_rects_for_page(sess->doc->file, page, sess->rendered_scale, sess->search_matches.items,
                                  sess->search_matches.len, &l);
    array_free(out);
    *out = l;
}

static void page_annots(const PdfSession *sess, int page, PdfAnnotOverlayList *out) {
    PdfAnnotOverlayList l = {NULL, 0, 0};
    const PdfBufferState *bs = sess->shared;
    pdf_file_annot_draw_for_page(sess->doc->file, page, sess->rendered_scale, bs->pending_annots.items, bs->pending_annots.len,
                                 bs->annot_edits.items, bs->annot_edits.len, bs->annot_deletes.items, bs->annot_deletes.len, &l);
    pdf_annot_overlay_list_free(out);
    *out = l;
}

// --- The render job ----------------------------------------------------------------

struct EditorPdfRender {
    MepJob *job;
    PdfDocCore *doc;  // a reference of its own
    int page;
    float scale;
    // Results, written by the worker before the job is marked finished.
    bool ok;
    PdfByteList rgba;
    int w, h;
    Str warning;
};

static bool pdf_prof(void) {
    static int cached = -1;
    if (cached < 0) cached = getenv("MEP_PDF_PROF") != NULL;
    return cached != 0;
}

static int render_run(void *ctx, MepJob *job) {
    (void)job;
    EditorPdfRender *r = (EditorPdfRender *)ctx;
    const int64_t t0 = time_monotonic_ns();
    int w = 0, h = 0;
    if (pdf_file_render_size(r->doc->file, r->page, r->scale, &w, &h)) {
        const size_t n = (size_t)w * (size_t)h * 4;
        PdfByteList rgba = {NULL, 0, 0};
        array_reserve(&rgba, n ? n : 1);
        memset(rgba.items, 255, n);
        rgba.len = n;
        PdfCanvas canvas = {w, h, rgba.items};
        Str warning = STR_INIT;
        if (pdf_file_render_page_into(r->doc->file, r->page, r->scale, &canvas, &warning)) {
            r->ok = true;
            r->rgba = rgba;
            r->w = w;
            r->h = h;
        } else {
            array_free(&rgba);
        }
        if (warning.len) str_set(&r->warning, str_view(&warning));
        str_free(&warning);
    }
    if (pdf_prof()) {
        const double ms = (double)(time_monotonic_ns() - t0) / 1e6;
        fprintf(stderr, "[PDFPROF] RenderPage(%d) worker: %.0f ms %dx%d\n", r->page, ms, r->w, r->h);
    }
    return 0;
}

static EditorPdfRender *render_start(PdfDocCore *doc, int page, float scale) {
    EditorPdfRender *r = (EditorPdfRender *)xmalloc(sizeof *r);
    memset(r, 0, sizeof *r);
    r->doc = pdf_doc_ref(doc);
    r->page = page;
    r->scale = scale;
    JobTask task = {render_run, NULL, NULL, r};
    r->job = job_spawn_task(task);
    return r;
}

static bool render_done(const EditorPdfRender *r) { return job_finished(r->job) || job_spawn_failed(r->job); }

// Blocks until the worker is done with the document (the render stays to be collected).
static void render_wait(const EditorPdfRender *r) {
    while (!render_done(r)) thread_sleep_ms(1);
}

// Joins the worker and releases everything the render still holds.
static void render_free(EditorPdfRender *r) {
    if (!r) return;
    job_free(r->job);
    pdf_doc_unref(r->doc);
    array_free(&r->rgba);
    str_free(&r->warning);
    free(r);
}

EditorPdfRender *editor_pdf_render_start(PdfDocCore *doc, int page, float scale) { return render_start(doc, page, scale); }
bool editor_pdf_render_done(const EditorPdfRender *r) { return render_done(r); }
const PdfDocCore *editor_pdf_render_doc(const EditorPdfRender *r) { return r->doc; }
bool editor_pdf_render_take(EditorPdfRender *r, PdfByteList *rgba, int *w, int *h) {
    array_free(rgba);
    *rgba = r->rgba;
    r->rgba.items = NULL;
    r->rgba.len = r->rgba.cap = 0;
    *w = r->w;
    *h = r->h;
    return r->ok;
}
void editor_pdf_render_free(EditorPdfRender *r) { render_free(r); }

// --- Stores --------------------------------------------------------------------------

static void buffer_state_unref(PdfBufferState *bs) {
    if (!bs || --bs->refs > 0) return;
    pdf_doc_unref(bs->doc);
    pdf_markup_annot_list_free(&bs->pending_annots);
    pdf_markup_annot_list_free(&bs->annot_edits);
    array_free(&bs->annot_deletes);
    str_free(&bs->find_query);
    pdf_text_hit_list_free(&bs->find_matches);
    free(bs);
}

static void session_free(PdfSession *s) {
    render_free(s->render_job);
    editor_pdf_rasters_clear(&s->rasters);
    array_free(&s->rasters);
    intmap_free(&s->page_size_pt);
    str_free(&s->search_input);
    str_free(&s->search_query);
    pdf_text_hit_list_free(&s->search_matches);
    str_free(&s->nav_goto_input);
    array_free(&s->sel_quads);
    array_free(&s->caret_glyphs);
    caret_rows_free(&s->caret_rows);
    editor_pdf_page_quads_clear(&s->sel_quads_pages);
    array_free(&s->sel_quads_pages);
    editor_pdf_annot_target_free(&s->hover_annot);
    editor_pdf_annot_target_free(&s->note_edit_target);
    str_free(&s->note_input);
    pdf_doc_unref(s->doc);
    buffer_state_unref(s->shared);
    free(s);
}

bool editor_pdf_is_buffer(const EditorState *editor, int buffer_id) { return editor_pdf_buffer(editor, buffer_id) != NULL; }

PdfSession *editor_pdf_find(const EditorState *editor, int pane_id) {
    PdfSession **slot = intmap_get(&editor->pdfs_, (uint64_t)(int64_t)pane_id);
    return slot ? *slot : NULL;
}

PdfBufferState *editor_pdf_buffer(const EditorState *editor, int buffer_id) {
    PdfBufferState **slot = intmap_get(&editor->pdf_buffers_, (uint64_t)(int64_t)buffer_id);
    return slot ? *slot : NULL;
}

size_t editor_pdf_count(const EditorState *editor) { return intmap_len(&editor->pdfs_); }

PdfSession *editor_pdf_at(const EditorState *editor, size_t index) {
    PdfSession **slot = intmap_value_at(&editor->pdfs_, index);
    return slot ? *slot : NULL;
}

size_t editor_pdf_buffer_count(const EditorState *editor) { return intmap_len(&editor->pdf_buffers_); }

PdfBufferState *editor_pdf_buffer_at(const EditorState *editor, size_t index) {
    PdfBufferState **slot = intmap_value_at(&editor->pdf_buffers_, index);
    return slot ? *slot : NULL;
}

PdfBufferState *editor_pdf_add_buffer(EditorState *editor, int buffer_id, PdfDocCore *doc) {
    PdfBufferState *bs = (PdfBufferState *)xmalloc(sizeof *bs);
    memset(bs, 0, sizeof *bs);
    bs->buffer_id = buffer_id;
    bs->doc = doc;
    bs->disk = stamp_none();
    bs->seen = stamp_none();
    bs->refs = 1;
    IntMap *map = &editor->pdf_buffers_;
    if (!map->core.value_size) intmap_init(map, sizeof(PdfBufferState *));
    bool added = false;
    PdfBufferState **slot = intmap_put(map, (uint64_t)(int64_t)buffer_id, &added);
    if (!added) buffer_state_unref(*slot);
    *slot = bs;
    editor_pdf_stamp_buffer(editor, bs);
    return bs;
}

PdfSession *editor_pdf_ensure_session(EditorState *editor, int pane_id, int buffer_id) {
    PdfBufferState *bs = editor_pdf_buffer(editor, buffer_id);
    if (!bs) return NULL;  // not a PDF buffer
    PdfSession *old = editor_pdf_find(editor, pane_id);
    // Re-create if this pane never had a PDF session, or was showing a
    // *different* PDF before (a buffer switch reuses the pane id).
    if (old && old->buffer_id == buffer_id) return old;
    PdfSession *s = (PdfSession *)xmalloc(sizeof *s);
    memset(s, 0, sizeof *s);
    s->pane_id = pane_id;
    s->buffer_id = buffer_id;
    s->shared = bs;
    bs->refs++;
    s->doc = bs->doc ? pdf_doc_ref(bs->doc) : NULL;  // alias the shared document
    s->last_annot_generation = bs->annot_generation;
    s->zoom = 1.0f;
    s->rendered_scale = 144.0f / 72.0f;  // baseline ~144dpi
    s->theme_colors = true;
    s->next_raster_generation = 1;
    s->render_job_page = -1;
    intmap_init(&s->page_size_pt, 2 * sizeof(double));
    s->search_current = -1;
    s->sel_page = -1;
    s->caret_page = -1;
    s->caret_glyph = -1;
    s->caret_row = s->caret_col = -1;
    s->visual_anchor_row = s->visual_anchor_col = -1;
    s->visual_anchor_page = -1;
    editor_pdf_annot_target_init(&s->hover_annot);
    editor_pdf_annot_target_init(&s->note_edit_target);
    IntMap *map = &editor->pdfs_;
    if (!map->core.value_size) intmap_init(map, sizeof(PdfSession *));
    PdfSession **slot = intmap_put(map, (uint64_t)(int64_t)pane_id, NULL);
    if (old) session_free(old);
    *slot = s;
    return s;
}

PdfSession *editor_pdf_any_session_for_buffer(EditorState *editor, int buffer_id) {
    // Prefer the active pane's own session, if it's on this buffer.
    PdfSession *s = editor_pdf_find(editor, editor_pdf_host_active_pane(editor));
    if (s && s->buffer_id == buffer_id) return s;
    // Otherwise the lowest pane id (the order was a hash map's, unspecified).
    PdfSession *best = NULL;
    for (size_t i = 0; i < editor_pdf_count(editor); i++) {
        PdfSession *c = editor_pdf_at(editor, i);
        if (c->buffer_id == buffer_id && (!best || c->pane_id < best->pane_id)) best = c;
    }
    return best;
}

void editor_pdf_close_pane(EditorState *editor, int pane_id) {
    PdfSession *s = NULL;
    if (editor->pdfs_.core.value_size && intmap_remove(&editor->pdfs_, (uint64_t)(int64_t)pane_id, &s)) session_free(s);
}

void editor_pdf_free_all(EditorState *editor) {
    IntMap *map = &editor->pdfs_;
    for (size_t i = 0; i < intmap_len(map); i++) session_free(*(PdfSession **)intmap_value_at(map, i));
    intmap_free(map);
    IntMap *bufs = &editor->pdf_buffers_;
    for (size_t i = 0; i < intmap_len(bufs); i++) buffer_state_unref(*(PdfBufferState **)intmap_value_at(bufs, i));
    intmap_free(bufs);
}

// --- Navigation and viewport -----------------------------------------------------------

void editor_pdf_goto_page_pane(EditorState *editor, int pane_id, int page) {
    PdfSession *s = editor_pdf_find(editor, pane_id);
    if (!s || !s->doc) return;
    const int page_count = pdf_file_page_count(s->doc->file);
    if (page_count <= 0) return;
    s->page = iclamp(page, 0, page_count - 1);
    s->scroll_y = 0;
}

void editor_pdf_goto_page(EditorState *editor, int buffer_id, int page) {
    // Buffer-scoped: move every pane viewing this document (the outline
    // sidebar's click-to-jump names no single pane).
    const PdfBufferState *bs = editor_pdf_buffer(editor, buffer_id);
    if (!bs || !bs->doc) return;
    const int page_count = pdf_file_page_count(bs->doc->file);
    if (page_count <= 0) return;
    const int clamped = iclamp(page, 0, page_count - 1);
    for (size_t i = 0; i < editor_pdf_count(editor); i++) {
        PdfSession *s = editor_pdf_at(editor, i);
        if (s->buffer_id != buffer_id) continue;
        s->page = clamped;
        s->scroll_y = 0;
    }
}

const PdfTextHitList *editor_pdf_find_matches(EditorState *editor, int buffer_id, StrView query) {
    PdfBufferState *bs = editor_pdf_buffer(editor, buffer_id);
    if (!bs || !bs->doc) return NULL;
    if (!sv_eq(query, str_view(&bs->find_query)) || query.len == 0) {
        str_set(&bs->find_query, query);
        pdf_text_hit_list_free(&bs->find_matches);
        pdf_file_search(bs->doc->file, query, kFindResultLimit, &bs->find_matches);
    }
    return &bs->find_matches;
}

void editor_pdf_goto_find_match(EditorState *editor, int buffer_id, int index) {
    PdfBufferState *bs = editor_pdf_buffer(editor, buffer_id);
    PdfSession *sess = editor_pdf_any_session_for_buffer(editor, buffer_id);
    if (!bs || !sess || !sess->doc) return;
    if (index < 0 || index >= (int)bs->find_matches.len) return;
    sess->search_active = false;
    str_set(&sess->search_query, str_view(&bs->find_query));
    pdf_text_hit_list_assign(&sess->search_matches, &bs->find_matches);
    sess->search_current = -1;
    editor_pdf_recompute_highlights(sess);
    editor_pdf_goto_match(editor, sess, index);
}

void editor_pdf_clear_search(EditorState *editor, PdfSession *sess) {
    str_clear(&editor->status_message_);
    str_clear(&sess->search_query);
    pdf_text_hit_list_free(&sess->search_matches);
    sess->search_current = -1;
    editor_pdf_recompute_highlights(sess);
}

void editor_pdf_page_size_pt(PdfSession *sess, int page_index, double *w, double *h) {
    const double *cached = intmap_get(&sess->page_size_pt, (uint64_t)(int64_t)page_index);
    if (cached) {
        *w = cached[0];
        *h = cached[1];
        return;
    }
    double pw = 0, ph = 0;
    if (sess->doc) {
        pw = pdf_file_page_width_pt(sess->doc->file, page_index);
        ph = pdf_file_page_height_pt(sess->doc->file, page_index);
    }
    double *slot = intmap_put(&sess->page_size_pt, (uint64_t)(int64_t)page_index, NULL);
    slot[0] = pw;
    slot[1] = ph;
    *w = pw;
    *h = ph;
}

float editor_pdf_page_screen_height(PdfSession *sess, int page_index) {
    double w, h;
    editor_pdf_page_size_pt(sess, page_index, &w, &h);
    return (float)(h * (double)sess->rendered_scale * (double)sess->zoom);
}

void editor_pdf_fit_page(PdfSession *sess) {
    if (sess->viewport_w <= 0 || sess->viewport_h <= 0 || !sess->doc || pdf_file_page_count(sess->doc->file) <= 0) return;
    double pw, ph;
    editor_pdf_page_size_pt(sess, sess->page, &pw, &ph);
    const double base_w = pw * (double)sess->rendered_scale, base_h = ph * (double)sess->rendered_scale;
    if (base_w <= 0 || base_h <= 0) return;
    const float fw = (float)sess->viewport_w / (float)base_w, fh = (float)sess->viewport_h / (float)base_h;
    const float fit = fh < fw ? fh : fw;
    sess->zoom = fclamp(fit, kMinPdfZoom, kMaxPdfZoom);
    sess->pan_x = 0;
    sess->scroll_y = 0;
    editor_pdf_settle_zoom(sess);
}

void editor_pdf_request_fit_page(EditorState *editor, int buffer_id) {
    PdfBufferState *state = editor_pdf_buffer(editor, buffer_id);
    if (!state) return;
    bool fitted = false;
    for (size_t i = 0; i < editor_pdf_count(editor); i++) {
        PdfSession *sess = editor_pdf_at(editor, i);
        if (sess->buffer_id != buffer_id || sess->viewport_w <= 0 || sess->viewport_h <= 0) continue;
        editor_pdf_fit_page(sess);
        fitted = true;
    }
    state->fit_page_pending = !fitted;
}

void editor_pdf_resize_viewport(EditorState *editor, int pane_id, int w, int h) {
    PdfSession *sess = editor_pdf_find(editor, pane_id);
    if (!sess) return;
    sess->viewport_w = w;
    sess->viewport_h = h;
    if (!sess->doc || pdf_file_page_count(sess->doc->file) <= 0) return;
    PdfBufferState *state = editor_pdf_buffer(editor, sess->buffer_id);
    if (state && state->fit_page_pending && w > 0 && h > 0) {
        state->fit_page_pending = false;
        editor_pdf_fit_page(sess);
    }
    double page_w_pt, page_h_pt;
    editor_pdf_page_size_pt(sess, sess->page, &page_w_pt, &page_h_pt);
    const int page_w_px = (int)(page_w_pt * (double)sess->rendered_scale * (double)sess->zoom);
    const int max_pan_x = imax(0, page_w_px - w);
    sess->pan_x = iclamp(sess->pan_x, 0, max_pan_x);
}

static void prof_log(int64_t t0, const char *what) {
    if (!pdf_prof()) return;
    const double ms = (double)(time_monotonic_ns() - t0) / 1e6;
    if (ms > 30.0) fprintf(stderr, "[PDFPROF] EnsurePdfPagesRastered %s: %.0f ms\n", what, ms);
}

void editor_pdf_ensure_rastered(EditorState *editor, int pane_id) {
    const int64_t prof_t0 = time_monotonic_ns();
    PdfSession *sess = editor_pdf_find(editor, pane_id);
    if (!sess || !sess->doc) return;
    // The debounced re-render editor_pdf_settle_zoom armed. Fired from here
    // because this already runs once per frame per visible pane, so the
    // deadline needs no timer of its own.
    if (sess->zoom_settle_deadline > 0.0 && monotonic_seconds() >= sess->zoom_settle_deadline) {
        editor_pdf_apply_rescale(sess);
        prof_log(prof_t0, "rescaled");
    }
    const int page_count = pdf_file_page_count(sess->doc->file);
    if (page_count <= 0) return;
    // A sibling pane changed the shared annotation set: rebuild this pane's
    // cached page overlays so the new/edited/deleted annotation shows here
    // too. (Newly rendered pages below already read the shared set.)
    if (sess->shared && sess->last_annot_generation != sess->shared->annot_generation) {
        editor_pdf_recompute_annots(sess);
        sess->last_annot_generation = sess->shared->annot_generation;
    }

    // Pages render on a worker job, one at a time: this frame collects a
    // finished render, then starts the next page the view needs -- anchor
    // first, then its neighbours, two either side so continuous j/k
    // scrolling finds the next page ready. A page not rendered yet is
    // simply skipped by the UI (briefly blank), never waited on.
    if (sess->render_job && render_done(sess->render_job)) {
        EditorPdfRender *res = sess->render_job;
        sess->render_job = NULL;
        job_free(res->job);
        res->job = NULL;
        const int idx = sess->render_job_page;
        sess->render_job_page = -1;
        // Stale: the document was reloaded or the page re-scaled (zoom
        // settle) while it rendered.
        const bool current = sess->render_job_doc == sess->doc && sess->render_job_scale == sess->rendered_scale;
        if (res->ok && current && idx >= 0 && idx < page_count) {
            // Surface a silently-blank/partial page once per document rather
            // than every frame it stays on screen.
            if (res->warning.len && !sess->content_warning_shown) {
                Str msg = str_from_cstr("PDF: ");
                str_append(&msg, str_view(&res->warning));
                notify_warn(editor, str_view(&msg));
                str_free(&msg);
                sess->content_warning_shown = true;
            }
            PdfPageRaster *pr = raster_slot(&sess->rasters, idx);
            pr->rgba = res->rgba;
            res->rgba = (PdfByteList){NULL, 0, 0};
            pr->w = res->w;
            pr->h = res->h;
            pr->generation = sess->next_raster_generation++;
            page_highlights(sess, idx, &pr->highlights);
            pdf_file_page_links(sess->doc->file, idx, sess->rendered_scale, &pr->links);
            page_annots(sess, idx, &pr->annots);
            pdf_file_described_boxes(sess->doc->file, idx, sess->rendered_scale, &pr->described);
        } else if (!res->ok && current) {
            // A failed render still takes a raster slot (an empty one, which
            // the UI skips) so it isn't retried every frame.
            raster_slot(&sess->rasters, idx);
        }
        render_free(res);
    }
    // How many pages past the anchor the viewport actually shows -- a deck
    // of short 16:9 slides fits several at a time. Measured in the same
    // screen pixels the scroll-rebase math uses, starting from the top edge
    // of page + 1. Capped so a pathologically zoomed-out view can't queue
    // the whole document.
    enum { kMaxPagesAhead = 12 };
    // How many pages the raster budget allows at the current scale.
    int budget_pages = kMaxPagesAhead + 4;
    {
        double bw, bh;
        editor_pdf_page_size_pt(sess, sess->page, &bw, &bh);
        const double sc = (double)sess->rendered_scale;
        const double bytes = bw * sc * bh * sc * 4.0;
        if (bytes > 1.0) {
            budget_pages = (int)((double)kPdfRasterBudgetBytes / bytes);
            budget_pages = iclamp(budget_pages, 1, kMaxPagesAhead + 4);
        }
    }
    int ahead = 0;
    {
        const float vh = (float)sess->viewport_h;
        float top = editor_pdf_page_screen_height(sess, sess->page) + EDITOR_PDF_PAGE_GAP_PX - sess->scroll_y;
        while (top < vh && sess->page + ahead + 1 < page_count && ahead < kMaxPagesAhead && ahead + 1 < budget_pages) {
            ++ahead;
            top += editor_pdf_page_screen_height(sess, sess->page + ahead) + EDITOR_PDF_PAGE_GAP_PX;
        }
        ahead = imax(ahead, 2);  // the old lookahead, so held j/k still finds the next page ready
    }
    if (!sess->render_job) {
        // Anchor first, then the page either side (what a single j/k step
        // needs), then the rest of the visible run forward and the second
        // page back.
        int order[kMaxPagesAhead + 4];
        int n = 0;
        order[n++] = sess->page;
        order[n++] = sess->page + 1;
        order[n++] = sess->page - 1;
        for (int d = 2; d <= ahead; ++d) order[n++] = sess->page + d;
        order[n++] = sess->page - 2;
        for (int k = 0; k < n; k++) {
            const int idx = order[k];
            if (idx < 0 || idx >= page_count) continue;
            if (raster_find(&sess->rasters, idx)) continue;
            const float scale = sess->rendered_scale;
            sess->render_job_page = idx;
            sess->render_job_scale = scale;
            sess->render_job_doc = sess->doc;
            sess->render_job = render_start(sess->doc, idx, scale);
            prof_log(prof_t0, "started-render");
            break;
        }
    }
    // Eviction keeps a wider band than the render window: pages outside it
    // were already paid for, and PdfNav's back-and-forth paging kept
    // re-rendering the page just left when eviction hugged the render
    // window. The +-3 band, narrowed to what the budget allows.
    const int back = iclamp(budget_pages / 2, 0, 3);
    const int fwd = imax(0, imin(imax(3, ahead + 1), budget_pages - 1 - back));
    const int keep_lo = imax(0, sess->page - back);
    const int keep_hi = imin(page_count - 1, sess->page + fwd);
    for (size_t i = 0; i < sess->rasters.len;) {
        PdfPageRaster *r = &sess->rasters.items[i];
        if (r->page < keep_lo || r->page > keep_hi) {
            raster_clear(r);
            array_swap_remove(&sess->rasters, i);
        } else {
            ++i;
        }
    }
}

void editor_pdf_recompute_highlights(PdfSession *sess) {
    if (!sess->doc) return;
    for (size_t i = 0; i < sess->rasters.len; i++) {
        PdfPageRaster *r = &sess->rasters.items[i];
        page_highlights(sess, r->page, &r->highlights);
    }
}

void editor_pdf_recompute_annots(PdfSession *sess) {
    if (!sess->doc || !sess->shared) return;
    for (size_t i = 0; i < sess->rasters.len; i++) {
        PdfPageRaster *r = &sess->rasters.items[i];
        page_annots(sess, r->page, &r->annots);
    }
}

// Crosses `page` forward/backward as scroll_y drifts past the current
// anchor page's on-screen bounds, re-basing scroll_y relative to the new
// anchor each time -- this is what makes j/k (or the mouse wheel) held
// down scroll smoothly *through* page boundaries. Also called after zoom
// changes, and clamps at the very top of page 0 / the end of the document.
void editor_pdf_rebase_scroll(PdfSession *sess) {
    const int page_count = sess->doc ? pdf_file_page_count(sess->doc->file) : 0;
    if (page_count <= 0) return;
    for (;;) {
        const float cur_h = editor_pdf_page_screen_height(sess, sess->page);
        if (sess->scroll_y >= cur_h + EDITOR_PDF_PAGE_GAP_PX && sess->page + 1 < page_count) {
            sess->scroll_y -= (cur_h + EDITOR_PDF_PAGE_GAP_PX);
            sess->page += 1;
        } else if (sess->scroll_y < 0 && sess->page > 0) {
            sess->page -= 1;
            sess->scroll_y += (editor_pdf_page_screen_height(sess, sess->page) + EDITOR_PDF_PAGE_GAP_PX);
        } else {
            break;
        }
    }
    if (sess->page == 0 && sess->scroll_y < 0) sess->scroll_y = 0;
    // Stop at the end of the document: the furthest the view may scroll is
    // with the LAST page's bottom pulled up to half a viewport above the
    // viewport's bottom edge. Measured from the anchor page's top through
    // every page after it (several short slides can be on screen at once),
    // stopping once the tail is long enough that no clamp can apply.
    const float end_gap = (float)sess->viewport_h * 0.5f;
    const float need = (float)sess->viewport_h + sess->scroll_y - end_gap;
    float tail = 0.0f;
    for (int idx = sess->page; idx < page_count && tail < need; ++idx) {
        if (idx > sess->page) tail += EDITOR_PDF_PAGE_GAP_PX;
        tail += editor_pdf_page_screen_height(sess, idx);
    }
    const float max_scroll = fmaxf_(0.0f, tail + end_gap - (float)sess->viewport_h);
    if (sess->scroll_y > max_scroll) sess->scroll_y = max_scroll;
}

// Clamps pan_x against the anchor page's on-screen width at the current
// zoom/rendered_scale.
void editor_pdf_clamp_pan_x(PdfSession *sess) {
    double page_w_pt, page_h_pt;
    editor_pdf_page_size_pt(sess, sess->page, &page_w_pt, &page_h_pt);
    const int page_w_px = (int)(page_w_pt * (double)sess->rendered_scale * (double)sess->zoom);
    // When the current page carries margin notes (a sticky /Text note, or a
    // highlight that has a comment), allow panning a little past the page's
    // right edge so those margin note boxes -- drawn beyond the page --
    // become reachable when zoomed in.
    int gutter = 0;
    const PdfPageRaster *r = raster_find(&sess->rasters, sess->page);
    if (r) {
        for (size_t i = 0; i < r->annots.len; i++) {
            const PdfAnnotOverlay *ad = &r->annots.items[i];
            if (ad->kind == 1 || (ad->kind == 0 && ad->contents.len != 0)) {
                gutter = 280;
                break;
            }
        }
    }
    const int mx = imax(0, page_w_px + gutter - sess->viewport_w);
    sess->pan_x = iclamp(sess->pan_x, 0, mx);
}

// Folds the current `zoom` into `rendered_scale` and drops every cached
// raster, so the pages come back rendered at the size they are shown at.
// The on-screen size of a page is unchanged by this.
void editor_pdf_apply_rescale(PdfSession *sess) {
    float want = sess->rendered_scale * sess->zoom;
    // The scale is capped by a per-page byte budget and the remainder is
    // left in `zoom` -- beyond roughly 400dpi the view goes back to
    // magnifying a bitmap.
    double pw, ph;
    editor_pdf_page_size_pt(sess, sess->page, &pw, &ph);
    if (pw > 0 && ph > 0) {
        const double max_scale = sqrt((double)kPdfPageRasterCapBytes / (pw * ph * 4.0));
        if ((double)want > max_scale) want = (float)max_scale;
    }
    if (want <= 0.0f) return;
    // Whatever the cap did not absorb stays as a GPU scale.
    sess->zoom = (sess->rendered_scale * sess->zoom) / want;
    sess->rendered_scale = want;
    sess->zoom_settle_deadline = 0.0;
    editor_pdf_rasters_clear(&sess->rasters);
}

void editor_pdf_settle_zoom(PdfSession *sess) {
    // Too far off to leave on screen as a resampled bitmap even for a
    // moment: re-render now and accept one soft frame.
    if (sess->zoom < kZoomSettleHardLo || sess->zoom > kZoomSettleHardHi) {
        editor_pdf_apply_rescale(sess);
        return;
    }
    // Off 1.0 at all: arm a re-render. Re-arming on every zoom step is what
    // debounces a held +/- or a wheel spin into one render at the end.
    if (sess->zoom < kZoomSettleLo || sess->zoom > kZoomSettleHi)
        sess->zoom_settle_deadline = monotonic_seconds() + kZoomSettleDelaySec;
    else
        sess->zoom_settle_deadline = 0.0;
}

void editor_pdf_apply_zoom(PdfSession *sess, float new_zoom) {
    new_zoom = fclamp(new_zoom, kMinPdfZoom, kMaxPdfZoom);
    const float ratio = new_zoom / sess->zoom;
    const float center_x = (float)sess->pan_x + (float)sess->viewport_w / 2.0f;
    const float center_y = sess->scroll_y + (float)sess->viewport_h / 2.0f;
    sess->zoom = new_zoom;
    sess->pan_x = (int)(center_x * ratio - (float)sess->viewport_w / 2.0f);
    sess->scroll_y = center_y * ratio - (float)sess->viewport_h / 2.0f;
    editor_pdf_settle_zoom(sess);
    editor_pdf_rebase_scroll(sess);
    editor_pdf_clamp_pan_x(sess);
}

void editor_pdf_wheel(EditorState *editor, float dx, float dy) {
    PdfSession *sess =
        editor_pdf_ensure_session(editor, editor_pdf_host_current_pane(editor), editor_pdf_host_current_buffer(editor));
    if (!sess) return;
    if (sess->search_active) return;  // don't fight the search-input overlay
    const int page_count = sess->doc ? pdf_file_page_count(sess->doc->file) : 0;
    if (page_count <= 0) return;
    // Ctrl-scroll zooms instead of scrolling/panning -- same center-anchored
    // math as the +/- zoom keys, driven by the wheel's vertical delta.
    if ((gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL)) && dy != 0.0f) {
        editor_pdf_apply_zoom(sess, sess->zoom * powf(kWheelZoomStepPerNotch, dy));
        return;
    }
    if (dy != 0.0f) {
        sess->scroll_y += -dy * kWheelPixelsPerNotch;
        editor_pdf_rebase_scroll(sess);
    }
    if (dx != 0.0f) {
        sess->pan_x += (int)(dx * kWheelPixelsPerNotch);
        editor_pdf_clamp_pan_x(sess);
    }
}

// --- Search ----------------------------------------------------------------------------

void editor_pdf_run_search(PdfSession *sess, StrView query) {
    str_set(&sess->search_query, query);
    pdf_text_hit_list_free(&sess->search_matches);
    if (sess->doc) pdf_file_search(sess->doc->file, query, 0, &sess->search_matches);
    sess->search_current = -1;
    editor_pdf_recompute_highlights(sess);
}

void editor_pdf_goto_match(EditorState *editor, PdfSession *sess, int index) {
    if (sess->search_matches.len == 0 || !sess->doc) return;
    const int n = (int)sess->search_matches.len;
    index = ((index % n) + n) % n;
    sess->search_current = index;
    Str msg = STR_INIT;
    str_appendf(&msg, "[%d/%d] ", index + 1, n);
    str_append(&msg, str_view(&sess->search_query));
    set_status(editor, str_view(&msg));
    str_free(&msg);
    const PdfTextHit *m = &sess->search_matches.items[index];
    sess->page = m->page;
    sess->pan_x = 0;
    sess->scroll_y = 0;
    if (m->rects_pt.len) {
        // A one-off conversion (the page may be far outside the cached
        // window) just to position scroll_y, roughly centring the match.
        PdfTextHighlightList rects = {NULL, 0, 0};
        pdf_file_match_rects_for_page(sess->doc->file, m->page, sess->rendered_scale, m, 1, &rects);
        if (rects.len) {
            sess->scroll_y = rects.items[0].y0 - (float)sess->viewport_h / 2.0f;
            if (sess->scroll_y < 0) sess->scroll_y = 0;
        }
        array_free(&rects);
    }
}

// The first match at/after the current page, else the very first.
static int first_match_from_page(const PdfSession *sess) {
    for (size_t i = 0; i < sess->search_matches.len; i++)
        if (sess->search_matches.items[i].page >= sess->page) return (int)i;
    return 0;
}

void editor_pdf_search_command(EditorState *editor, StrView query) {
    PdfSession *sess = editor_pdf_find(editor, editor_pdf_host_current_pane(editor));
    if (!sess || !sess->doc) return;
    if (query.len == 0) {
        set_status_cstr(editor, "Usage: :pdfsearch <text>");
        return;
    }
    editor_pdf_run_search(sess, query);
    if (sess->search_matches.len == 0) {
        Str msg = str_from_cstr("No matches for \"");
        str_append(&msg, query);
        str_push(&msg, '"');
        set_status(editor, str_view(&msg));
        str_free(&msg);
        return;
    }
    editor_pdf_goto_match(editor, sess, first_match_from_page(sess));
}

// --- Annotations -------------------------------------------------------------------

// The highlight colour palette (RGB 0..1) the annotate UI cycles/picks from.
typedef struct PdfHiColor {
    const char *name;
    double r, g, b;
} PdfHiColor;
static const PdfHiColor kPdfHighlightPalette[] = {
    {"yellow", 1.00, 0.90, 0.20}, {"green", 0.55, 0.90, 0.45}, {"blue", 0.50, 0.75, 1.00},
    {"pink", 1.00, 0.60, 0.80},   {"orange", 1.00, 0.72, 0.30},
};
enum { kPdfPaletteCount = (int)(sizeof kPdfHighlightPalette / sizeof kPdfHighlightPalette[0]) };

int editor_pdf_highlight_color_count(void) { return kPdfPaletteCount; }

const char *editor_pdf_highlight_color_name(int index) {
    return (index >= 0 && index < kPdfPaletteCount) ? kPdfHighlightPalette[index].name : "";
}

void editor_pdf_set_highlight_color(EditorState *editor, int index) {
    PdfSession *s = editor_pdf_find(editor, editor_pdf_host_current_pane(editor));
    if (!s || index < 0 || index >= kPdfPaletteCount) return;
    s->active_color = index;
    Str msg = str_from_cstr("Highlight colour: ");
    str_append(&msg, sv_from_cstr(kPdfHighlightPalette[index].name));
    set_status(editor, str_view(&msg));
    str_free(&msg);
}

bool editor_pdf_set_highlight_color_by_name(EditorState *editor, StrView name) {
    for (int i = 0; i < kPdfPaletteCount; i++) {
        if (sv_eq_cstr(name, kPdfHighlightPalette[i].name)) {
            editor_pdf_set_highlight_color(editor, i);
            return true;
        }
    }
    Str msg = str_from_cstr("Unknown highlight colour: ");
    str_append(&msg, name);
    set_status(editor, str_view(&msg));
    str_free(&msg);
    return false;
}

// The annotation set changed: sibling panes pick it up next frame, this one now.
static void annots_changed(EditorState *editor, PdfSession *sess, int buffer_id) {
    sess->shared->annots_dirty = true;
    sess->shared->annot_generation++;
    // Mark the buffer modified so the "unsaved" indicator shows and :w/:wa
    // pick it up.
    mark_buffer_modified(editor, buffer_id);
    editor_pdf_recompute_annots(sess);
    sess->last_annot_generation = sess->shared->annot_generation;
}

void editor_pdf_add_pending_annot(EditorState *editor, PdfSession *sess, int buffer_id, PdfMarkupAnnot *a) {
    if (!sess->shared) {
        pdf_markup_annot_free(a);
        return;
    }
    array_push(&sess->shared->pending_annots, *a);
    memset(a, 0, sizeof *a);  // taken: left empty (no allocations)
    annots_changed(editor, sess, buffer_id);
}

void editor_pdf_enter_annotate_mode(EditorState *editor) {
    if (!editor_pdf_is_buffer(editor, editor_pdf_host_current_buffer(editor))) {
        set_status_cstr(editor, "Not a PDF pane");
        return;
    }
    editor->mode_ = EDITOR_MODE_PDF_ANNOTATE;
    PdfSession *s = editor_pdf_find(editor, editor_pdf_host_current_pane(editor));
    if (s) {
        // On the first line the reader can actually see, not the top of
        // the anchor page: the view is usually scrolled partway down a
        // page, and a caret starting off-screen either sat invisible or,
        // on the first keystroke, yanked the view back up to it.
        editor_pdf_caret_place_in_view(s);
        // The caret starts fresh, but a selection the mouse already made
        // does NOT: dragging over a passage and then pressing `a` to do
        // something with it is the obvious way round.
        s->visual_active = false;
        s->annot_leader = false;
    }
    set_status_cstr(editor, "PDF annotate: hjkl/w/b move, v select, y yank, K ask, A discuss, C to Claude Code; <space> annotations");
}

void editor_pdf_note_prompt(EditorState *editor) {
    PdfSession *s = editor_pdf_find(editor, editor_pdf_host_current_pane(editor));
    if (!s) {
        set_status_cstr(editor, "Not a PDF pane");
        return;
    }
    // If an annotation is under the mouse OR under the vim caret, add/edit
    // ITS note, prefilled with the current text. Otherwise create a
    // standalone sticky note.
    PdfAnnotTarget t;
    editor_pdf_active_annot_target(s, &t);
    if (t.valid) {
        target_assign(&s->note_edit_target, &t);
        str_set(&s->note_input, str_view(&t.contents));
    } else {
        s->note_edit_target.valid = false;
        str_clear(&s->note_input);
    }
    editor_pdf_annot_target_free(&t);
    s->note_caret = s->note_input.len;  // caret at end of prefilled text
    s->note_input_active = true;
}

// The annotation an edit/delete acts on: the one under the mouse if the
// mouse is hovering one, else the highlight whose region contains the vim
// caret -- so keyboard-only annotate mode can edit/delete.
void editor_pdf_active_annot_target(PdfSession *sess, PdfAnnotTarget *out) {
    if (sess->hover_annot.valid) {
        editor_pdf_annot_target_copy(out, &sess->hover_annot);
        return;
    }
    editor_pdf_resolve_annot_target_at_caret(sess, out);
}

static bool point_in_quads(const PdfQuad *quads, size_t n, double cx, double cy) {
    for (size_t i = 0; i < n; i++) {
        const PdfQuad *q = &quads[i];
        const double minx = dmin(dmin(q->x1, q->x2), dmin(q->x3, q->x4));
        const double maxx = dmax(dmax(q->x1, q->x2), dmax(q->x3, q->x4));
        const double miny = dmin(dmin(q->y1, q->y2), dmin(q->y3, q->y4));
        const double maxy = dmax(dmax(q->y1, q->y2), dmax(q->y3, q->y4));
        if (cx >= minx && cx <= maxx && cy >= miny && cy <= maxy) return true;
    }
    return false;
}

static bool delete_scheduled(const PdfBufferState *bs, int page, int obj) {
    for (size_t i = 0; i < bs->annot_deletes.len; i++)
        if (bs->annot_deletes.items[i].page == page && bs->annot_deletes.items[i].obj_num == obj) return true;
    return false;
}

// Hit-tests the caret glyph (point space) against every highlight on the
// caret page -- session (pending) highlights first since they draw on top,
// then file highlights (skipping any scheduled for deletion, and preferring
// an in-flight edit's text). Invalid if the caret isn't inside a highlight.
void editor_pdf_resolve_annot_target_at_caret(PdfSession *sess, PdfAnnotTarget *out) {
    editor_pdf_annot_target_init(out);
    if (sess->caret_page < 0 || sess->caret_glyph < 0 || sess->caret_glyph >= (int)sess->caret_glyphs.len) return;
    const PdfGlyphBox *g = &sess->caret_glyphs.items[sess->caret_glyph];
    const double cx = (g->left + g->right) * 0.5;
    const double cy = (g->top + g->bottom) * 0.5;
    if (!sess->shared) return;
    const PdfBufferState *bs = sess->shared;
    for (int i = (int)bs->pending_annots.len - 1; i >= 0; --i) {
        const PdfMarkupAnnot *a = &bs->pending_annots.items[i];
        if (a->page != sess->caret_page || a->kind != PDF_ANNOT_HIGHLIGHT) continue;
        if (point_in_quads(a->quads.items, a->quads.len, cx, cy)) {
            out->valid = true;
            out->from_file = false;
            out->page = a->page;
            out->pending_index = i;
            out->kind = 0;
            str_set(&out->contents, str_view(&a->contents));
            return;
        }
    }
    if (!sess->doc) return;
    PdfMarkupAnnotList file = {NULL, 0, 0};
    pdf_file_page_annots(sess->doc->file, sess->caret_page, &file);
    for (size_t k = 0; k < file.len; k++) {
        const PdfMarkupAnnot *a = &file.items[k];
        if (a->kind != PDF_ANNOT_HIGHLIGHT) continue;
        if (delete_scheduled(bs, a->page, a->src_obj)) continue;
        if (point_in_quads(a->quads.items, a->quads.len, cx, cy)) {
            out->valid = true;
            out->from_file = true;
            out->page = a->page;
            out->src_obj = a->src_obj;
            out->src_gen = a->src_gen;
            out->kind = 0;
            str_set(&out->contents, str_view(&a->contents));
            for (size_t e = 0; e < bs->annot_edits.len; e++)
                if (bs->annot_edits.items[e].src_obj == a->src_obj) str_set(&out->contents, str_view(&bs->annot_edits.items[e].contents));
            break;
        }
    }
    pdf_markup_annot_list_free(&file);
}

// Applies `text` as the note contents of `t` (a highlight's /Contents, or a
// sticky note's) -- session annots are mutated in place; file annots become
// an entry in annot_edits (re-emitted on :w).
void editor_pdf_apply_note_to_target(EditorState *editor, PdfSession *sess, const PdfAnnotTarget *t, StrView text) {
    if (!t->valid || !sess->shared) return;
    PdfBufferState *bs = sess->shared;
    if (!t->from_file) {
        if (t->pending_index >= 0 && t->pending_index < (int)bs->pending_annots.len)
            str_set(&bs->pending_annots.items[t->pending_index].contents, text);
    } else if (sess->doc && t->src_obj > 0) {
        // Fetch the full file annotation (geometry/colour), set its new
        // text, and record it as an edit (replacing any prior edit of the
        // same object).
        PdfMarkupAnnotList file = {NULL, 0, 0};
        pdf_file_page_annots(sess->doc->file, t->page, &file);
        for (size_t k = 0; k < file.len; k++) {
            if (file.items[k].src_obj != t->src_obj) continue;
            PdfMarkupAnnot ed;
            pdf_markup_annot_init(&ed);
            pdf_markup_annot_copy(&ed, &file.items[k]);
            str_set(&ed.contents, text);
            edits_remove_obj(&bs->annot_edits, t->src_obj);
            array_push(&bs->annot_edits, ed);
            break;
        }
        pdf_markup_annot_list_free(&file);
    }
    annots_changed(editor, sess, editor_pdf_host_current_buffer(editor));
}

// Deletes the active annotation (a highlight and its note, or a sticky note).
void editor_pdf_delete_target(EditorState *editor) {
    const int bid = editor_pdf_host_current_buffer(editor);
    PdfSession *s = editor_pdf_find(editor, editor_pdf_host_current_pane(editor));
    if (!s || !s->shared) return;
    PdfAnnotTarget t;
    editor_pdf_active_annot_target(s, &t);
    if (!t.valid) {
        editor_pdf_annot_target_free(&t);
        set_status_cstr(editor, "Hover over, or place the caret in, an annotation to delete it");
        return;
    }
    PdfBufferState *bs = s->shared;
    if (!t.from_file) {
        if (t.pending_index >= 0 && t.pending_index < (int)bs->pending_annots.len)
            markup_list_remove(&bs->pending_annots, (size_t)t.pending_index);
    } else if (t.src_obj > 0) {
        // Drop any pending edit of it, then schedule the file deletion.
        edits_remove_obj(&bs->annot_edits, t.src_obj);
        PdfAnnotDelete d = {t.page, t.src_obj};
        array_push(&bs->annot_deletes, d);
    }
    editor_pdf_annot_target_free(&t);
    s->hover_annot.valid = false;
    annots_changed(editor, s, bid);
    set_status_cstr(editor, "Deleted annotation (:w to save)");
}

void editor_pdf_highlight_current_match(EditorState *editor) {
    const int bid = editor_pdf_host_current_buffer(editor);
    PdfSession *sess = editor_pdf_find(editor, editor_pdf_host_current_pane(editor));
    if (!sess || !sess->doc) return;

    PdfMarkupAnnot a;
    pdf_markup_annot_init(&a);
    a.kind = PDF_ANNOT_HIGHLIGHT;
    const PdfHiColor *pc = &kPdfHighlightPalette[iclamp(sess->active_color, 0, kPdfPaletteCount - 1)];
    a.color[0] = pc->r;
    a.color[1] = pc->g;
    a.color[2] = pc->b;
    a.opacity = 0.4;
    double minx = 1e30, miny = 1e30, maxx = -1e30, maxy = -1e30;
#define EXTEND(l, t, r, b)                    \
    do {                                      \
        minx = dmin(minx, dmin((l), (r)));    \
        maxx = dmax(maxx, dmax((l), (r)));    \
        miny = dmin(miny, dmin((t), (b)));    \
        maxy = dmax(maxy, dmax((t), (b)));    \
    } while (0)

    const char *what = NULL;
    if (sess->sel_page >= 0 && sess->sel_quads.len) {
        // A click-drag text selection takes precedence over the search match.
        a.page = sess->sel_page;
        for (size_t i = 0; i < sess->sel_quads.len; i++) {
            const PdfQuad q = sess->sel_quads.items[i];
            array_push(&a.quads, q);
            EXTEND(dmin(q.x1, q.x3), dmax(q.y1, q.y2), dmax(q.x2, q.x4), dmin(q.y3, q.y4));
        }
        what = "selection";
    } else if (sess->search_current >= 0 && sess->search_current < (int)sess->search_matches.len) {
        const PdfTextHit *m = &sess->search_matches.items[sess->search_current];
        if (m->rects_pt.len == 0) {
            pdf_markup_annot_free(&a);
            return;
        }
        a.page = m->page;
        for (size_t i = 0; i < m->rects_pt.len; i++) {
            const PdfTextRect *r = &m->rects_pt.items[i];
            array_push(&a.quads, quad_of_box(r->left, r->top, r->right, r->bottom));
            EXTEND(r->left, r->top, r->right, r->bottom);
        }
        what = "match";
    } else {
        pdf_markup_annot_free(&a);
        set_status_cstr(editor, "Nothing to highlight (drag to select text, or search with /)");
        return;
    }
#undef EXTEND

    a.rect[0] = minx;
    a.rect[1] = miny;
    a.rect[2] = maxx;
    a.rect[3] = maxy;
    editor_pdf_add_pending_annot(editor, sess, bid, &a);
    // Consume the selection so a second :pdfhighlight doesn't re-add it.
    sess->sel_page = -1;
    clear_selection(sess);
    Str msg = str_from_cstr("Highlighted ");
    str_append(&msg, sv_from_cstr(what));
    str_append(&msg, sv_from_cstr(" (:w to save into the PDF)"));
    set_status(editor, str_view(&msg));
    str_free(&msg);
}

void editor_pdf_add_note(EditorState *editor, StrView text) {
    const int bid = editor_pdf_host_current_buffer(editor);
    PdfSession *sess = editor_pdf_find(editor, editor_pdf_host_current_pane(editor));
    if (!sess || !sess->doc) return;
    if (text.len == 0) {
        set_status_cstr(editor, "Usage: :pdfnote <text>");
        return;
    }
    PdfMarkupAnnot a;
    pdf_markup_annot_init(&a);
    a.kind = PDF_ANNOT_TEXT;
    str_set(&a.contents, text);
    str_set(&a.icon, sv_from_cstr("Note"));
    a.color[0] = 1.0;
    a.color[1] = 1.0;
    a.color[2] = 0.0;
    a.page = sess->page;
    double px = 36, py = 36;
    if (sess->search_current >= 0 && sess->search_current < (int)sess->search_matches.len) {
        // Anchor the note to the current search match, if any.
        const PdfTextHit *m = &sess->search_matches.items[sess->search_current];
        a.page = m->page;
        if (m->rects_pt.len) {
            px = m->rects_pt.items[0].right;
            py = m->rects_pt.items[0].top;
        }
    } else {
        // Otherwise the current page's top-left (point space is y-up).
        const double hpt = pdf_file_page_height_pt(sess->doc->file, sess->page);
        if (hpt > 0) py = hpt - 36;
    }
    a.rect[0] = px;
    a.rect[1] = py - 18;
    a.rect[2] = px + 18;
    a.rect[3] = py;
    editor_pdf_add_pending_annot(editor, sess, bid, &a);
    set_status_cstr(editor, "Added note (:w to save into the PDF)");
}

bool editor_pdf_save_annotations(EditorState *editor, int buffer_id, StrView path, StrView io_path) {
    // A plain PDF viewer pane has nothing to write; a pane with unsaved
    // markup annotations writes them into the file's /Annots as an
    // appended incremental-update revision.
    PdfBufferState *bs = editor_pdf_buffer(editor, buffer_id);
    if (!bs || !bs->doc || (bs->pending_annots.len == 0 && bs->annot_edits.len == 0 && bs->annot_deletes.len == 0)) {
        set_status_cstr(editor, "E382: Cannot write, PDF buffer (no annotations to save)");
        return false;
    }
    Str bytes = STR_INIT;
    pdf_doc_bytes_with_annot_changes(bs->doc, bs->pending_annots.items, bs->pending_annots.len, bs->annot_edits.items,
                                     bs->annot_edits.len, bs->annot_deletes.items, bs->annot_deletes.len, time(NULL), &bytes);
    if (bytes.len == 0) {
        Str msg = str_from_cstr("E212: Can't write \"");
        str_append(&msg, path);
        str_append(&msg, sv_from_cstr("\": "));
        str_append(&msg, str_view(&bs->doc->error));
        set_status(editor, str_view(&msg));
        str_free(&msg);
        str_free(&bytes);
        return false;
    }
    // One-time backup of the pristine original before the first write.
    Str io = str_from(io_path);
    Str bak = str_from(io_path);
    str_append(&bak, sv_from_cstr(".bak"));
    if (!fs_exists(str_cstr(&bak))) (void)fs_copy_file(str_cstr(&io), str_cstr(&bak));
    str_free(&bak);
    const bool wrote = fs_write_file(str_cstr(&io), str_view(&bytes));
    str_free(&io);
    if (!wrote) {
        set_status_cstr(editor, "E212: Can't open file for writing");
        str_free(&bytes);
        return false;
    }
    // Every pane viewing this buffer aliases bs->doc and may be rendering a
    // page from it; let those workers finish before reloading the document
    // in place.
    for (size_t i = 0; i < editor_pdf_count(editor); i++) {
        PdfSession *s = editor_pdf_at(editor, i);
        if (s->buffer_id == buffer_id && s->render_job) render_wait(s->render_job);
    }
    // Re-load from the just-written bytes so the newly-added annotations
    // become ordinary existing ones, and clear the shared pending set. Bump
    // annot_generation and drop every pane's rasters so all views' overlays
    // recompute from the file.
    (void)pdf_doc_load(bs->doc, (const unsigned char *)bytes.ptr, bytes.len);
    str_free(&bytes);
    markup_list_clear(&bs->pending_annots);
    markup_list_clear(&bs->annot_edits);
    bs->annot_deletes.len = 0;
    bs->annots_dirty = false;
    bs->annot_generation++;
    for (size_t i = 0; i < editor_pdf_count(editor); i++) {
        PdfSession *s = editor_pdf_at(editor, i);
        if (s->buffer_id == buffer_id) editor_pdf_rasters_clear(&s->rasters);
    }
    return true;
}

// --- The annotate-mode caret ------------------------------------------------------------

void editor_pdf_load_caret_glyphs(PdfSession *sess, int page) {
    sess->caret_page = page;
    sess->caret_glyphs.len = 0;
    if (sess->doc) pdf_file_page_glyphs(sess->doc->file, page, &sess->caret_glyphs);
    caret_rows_clear(&sess->caret_rows);
    // Every non-empty row, equations included (see PdfSession's comment).
    if (sess->doc) page_rows(sess->doc, page, &sess->caret_rows);
    sess->caret_row = sess->caret_rows.len == 0 ? -1 : 0;
    sess->caret_col = sess->caret_rows.len == 0 ? -1 : 0;
    editor_pdf_sync_caret_glyph(sess);
}

void editor_pdf_sync_caret_glyph(PdfSession *sess) {
    if (sess->caret_row < 0 || sess->caret_row >= (int)sess->caret_rows.len) {
        sess->caret_glyph = -1;
        return;
    }
    const PdfIntList *row = &sess->caret_rows.items[sess->caret_row];
    sess->caret_col = iclamp(sess->caret_col, 0, (int)row->len - 1);
    sess->caret_glyph = row->items[sess->caret_col];
}

// The bounding quad of glyphs row[from..to] (false when the range is empty).
static bool row_quad(const PdfIntList *row, const PdfGlyphBox *glyphs, int from, int to, PdfQuad *out) {
    bool have = false;
    double left = 0, right = 0, top = 0, bottom = 0;
    for (int i = from; i <= to; ++i) {
        const PdfGlyphBox *g = &glyphs[row->items[i]];
        if (!have) {
            left = g->left;
            right = g->right;
            top = g->top;
            bottom = g->bottom;
            have = true;
        } else {
            left = dmin(left, g->left);
            right = dmax(right, g->right);
            top = dmax(top, g->top);
            bottom = dmin(bottom, g->bottom);
        }
    }
    if (have) *out = quad_of_box(left, top, right, bottom);
    return have;
}

void editor_pdf_caret_update_visual(PdfSession *sess) {
    if (!sess->visual_active || !sess->doc || sess->caret_row < 0 || sess->visual_anchor_row < 0) return;
    sess->sel_page = sess->caret_page;
    clear_selection(sess);

    // A selection that runs across a page break: every page between the
    // anchor's and the caret's contributes. The anchor page gives
    // everything from its anchor row onward, the caret page everything up
    // to the caret, and any page between them all of its rows.
    const int anchor_page = sess->visual_anchor_page >= 0 ? sess->visual_anchor_page : sess->caret_page;
    if (anchor_page != sess->caret_page) {
        const int lo = imin(anchor_page, sess->caret_page);
        const int hi = imax(anchor_page, sess->caret_page);
        for (int p = lo; p <= hi; ++p) {
            // The current page's rows are already loaded; others come from
            // the document.
            PdfCaretRows prows = {NULL, 0, 0};
            PdfGlyphBoxList pglyphs = {NULL, 0, 0};
            if (p == sess->caret_page) {
                caret_rows_copy(&prows, &sess->caret_rows);
                if (sess->caret_glyphs.len) {
                    array_reserve(&pglyphs, sess->caret_glyphs.len);
                    memcpy(pglyphs.items, sess->caret_glyphs.items, sess->caret_glyphs.len * sizeof *pglyphs.items);
                    pglyphs.len = sess->caret_glyphs.len;
                }
            } else {
                pdf_file_page_glyphs(sess->doc->file, p, &pglyphs);
                page_rows(sess->doc, p, &prows);
            }
            if (prows.len == 0) {
                caret_rows_free(&prows);
                array_free(&pglyphs);
                continue;
            }
            const bool at_anchor = (p == anchor_page), at_caret = (p == sess->caret_page);
            // Which end of this page the selection starts and stops at.
            const bool forward = sess->caret_page > anchor_page;
            int r0 = 0, c0 = 0;
            int r1 = (int)prows.len - 1;
            int c1 = (int)array_last(&prows).len - 1;
            if (at_anchor && forward) {
                r0 = iclamp(sess->visual_anchor_row, 0, (int)prows.len - 1);
                c0 = sess->visual_anchor_col;
            } else if (at_anchor && !forward) {
                r1 = iclamp(sess->visual_anchor_row, 0, (int)prows.len - 1);
                c1 = sess->visual_anchor_col;
            }
            if (at_caret && forward) {
                r1 = iclamp(sess->caret_row, 0, (int)prows.len - 1);
                c1 = sess->caret_col;
            } else if (at_caret && !forward) {
                r0 = iclamp(sess->caret_row, 0, (int)prows.len - 1);
                c0 = sess->caret_col;
            }
            PdfQuadList quads = {NULL, 0, 0};
            for (int r = r0; r <= r1 && r < (int)prows.len; ++r) {
                const PdfIntList *row = &prows.items[r];
                if (row->len == 0) continue;
                const int last = (int)row->len - 1;
                const int from = iclamp((r == r0) ? c0 : 0, 0, last);
                const int to = iclamp((r == r1) ? c1 : last, 0, last);
                PdfQuad q;
                if (row_quad(row, pglyphs.items, from, to, &q)) array_push(&quads, q);
            }
            if (quads.len) {
                PdfPageQuads pq;
                memset(&pq, 0, sizeof pq);
                pq.page = p;
                pq.quads = quads;
                array_push(&sess->sel_quads_pages, pq);  // p ascends: stays sorted
            } else {
                array_free(&quads);
            }
            caret_rows_free(&prows);
            array_free(&pglyphs);
        }
        // Keep the current page's own quads in sel_quads too, so any caller
        // that only knows about the single-page fields still sees something
        // sensible.
        const PdfQuadList *cur = quads_pages_find(&sess->sel_quads_pages, sess->caret_page);
        if (cur) quads_copy(&sess->sel_quads, cur);
        return;
    }
    // One quad per visual row between anchor and caret, built from
    // caret_rows directly rather than from a glyph-index range: the caret
    // moves in visual order, which is not always glyph-index order.
    int r0 = sess->visual_anchor_row, c0 = sess->visual_anchor_col;
    int r1 = sess->caret_row, c1 = sess->caret_col;
    if (r1 < r0 || (r1 == r0 && c1 < c0)) {
        int t = r0;
        r0 = r1;
        r1 = t;
        t = c0;
        c0 = c1;
        c1 = t;
    }
    for (int r = r0; r <= r1 && r < (int)sess->caret_rows.len; ++r) {
        const PdfIntList *row = &sess->caret_rows.items[r];
        if (row->len == 0) continue;
        const int from = iclamp((r == r0) ? c0 : 0, 0, (int)row->len - 1);
        const int to = iclamp((r == r1) ? c1 : (int)row->len - 1, 0, (int)row->len - 1);
        PdfQuad q;
        if (row_quad(row, sess->caret_glyphs.items, from, to, &q)) array_push(&sess->sel_quads, q);
    }
}

// Appends row[from..to]'s glyph indices for each row r0..r1 (the column
// bounds apply to the first and last row).
static void row_range_indices(const PdfCaretRows *rows, int r0, int c0, int r1, int c1, PdfIntList *out) {
    for (int r = r0; r <= r1 && r < (int)rows->len; ++r) {
        const PdfIntList *row = &rows->items[r];
        if (row->len == 0) continue;
        const int last = (int)row->len - 1;
        const int from = iclamp((r == r0) ? c0 : 0, 0, last);
        const int to = iclamp((r == r1) ? c1 : last, 0, last);
        for (int i = from; i <= to; ++i) array_push(out, row->items[i]);
    }
}

// --- The selection as text (yank, and quoting it to a model) ---
//
// The keyboard visual selection already knows which glyphs it covers
// (caret_rows holds their indices), so it is read straight off. A mouse
// drag only recorded where it started and the quads it drew, so it is
// resolved back through the same nearest-glyph-to-each-end rule the drawn
// quads used -- which is why the drag's head is kept. visual_active wins
// when both are live.
void editor_pdf_selection_text(const PdfSession *sess, Str *out) {
    str_clear(out);
    if (!sess->doc) return;
    if (sess->visual_active && sess->caret_row >= 0 && sess->visual_anchor_row >= 0) {
        // A selection across a page break reads as one passage, page by
        // page in order.
        const int anchor_page = sess->visual_anchor_page >= 0 ? sess->visual_anchor_page : sess->caret_page;
        if (anchor_page != sess->caret_page && sess->sel_quads_pages.len) {
            const int lo = imin(anchor_page, sess->caret_page);
            const int hi = imax(anchor_page, sess->caret_page);
            const bool forward = sess->caret_page > anchor_page;
            for (int p = lo; p <= hi; ++p) {
                PdfCaretRows prows = {NULL, 0, 0};
                if (p == sess->caret_page) caret_rows_copy(&prows, &sess->caret_rows);
                else page_rows(sess->doc, p, &prows);
                if (prows.len == 0) {
                    caret_rows_free(&prows);
                    continue;
                }
                int r0 = 0, c0 = 0;
                int r1 = (int)prows.len - 1;
                int c1 = (int)array_last(&prows).len - 1;
                if (p == anchor_page) {
                    if (forward) {
                        r0 = iclamp(sess->visual_anchor_row, 0, (int)prows.len - 1);
                        c0 = sess->visual_anchor_col;
                    } else {
                        r1 = iclamp(sess->visual_anchor_row, 0, (int)prows.len - 1);
                        c1 = sess->visual_anchor_col;
                    }
                }
                if (p == sess->caret_page) {
                    if (forward) {
                        r1 = iclamp(sess->caret_row, 0, (int)prows.len - 1);
                        c1 = sess->caret_col;
                    } else {
                        r0 = iclamp(sess->caret_row, 0, (int)prows.len - 1);
                        c0 = sess->caret_col;
                    }
                }
                PdfIntList indices = {NULL, 0, 0};
                row_range_indices(&prows, r0, c0, r1, c1, &indices);
                Str part = STR_INIT;
                pdf_file_text_for_glyphs(sess->doc->file, p, indices.items, indices.len, &part);
                if (part.len) {
                    if (out->len) str_push(out, '\n');
                    str_append(out, str_view(&part));
                }
                str_free(&part);
                array_free(&indices);
                caret_rows_free(&prows);
            }
            return;
        }
        int r0 = sess->visual_anchor_row, c0 = sess->visual_anchor_col;
        int r1 = sess->caret_row, c1 = sess->caret_col;
        if (r1 < r0 || (r1 == r0 && c1 < c0)) {
            int t = r0;
            r0 = r1;
            r1 = t;
            t = c0;
            c0 = c1;
            c1 = t;
        }
        PdfIntList indices = {NULL, 0, 0};
        row_range_indices(&sess->caret_rows, r0, c0, r1, c1, &indices);
        pdf_file_text_for_glyphs(sess->doc->file, sess->caret_page, indices.items, indices.len, out);
        array_free(&indices);
        return;
    }
    if (sess->sel_page >= 0 && sess->sel_quads.len) {
        pdf_file_selection_text(sess->doc->file, sess->sel_page, sess->rendered_scale, sess->sel_anchor_dx, sess->sel_anchor_dy,
                                sess->sel_head_dx, sess->sel_head_dy, out);
    }
}

// The 0-based page the current selection is on, or -1.
int editor_pdf_selection_page(const PdfSession *sess) {
    if (sess->visual_active && sess->caret_row >= 0 && sess->visual_anchor_row >= 0) return sess->caret_page;
    if (sess->sel_page >= 0 && sess->sel_quads.len) return sess->sel_page;
    return -1;
}

// Copies the selection, leaving it in place -- unlike turning it into a
// highlight, which consumes it.
void editor_pdf_yank_selection(EditorState *editor, PdfSession *sess) {
    Str text = STR_INIT;
    editor_pdf_selection_text(sess, &text);
    if (text.len == 0) {
        notify_warn(editor, sv_from_cstr("Nothing selected (v to select, or drag)"));
        str_free(&text);
        return;
    }
    editor_pdf_host_yank(editor, str_view(&text));
    const int page = editor_pdf_selection_page(sess);
    Str msg = STR_INIT;
    str_appendf(&msg, "Yanked %zu chars", text.len);
    if (page >= 0) str_appendf(&msg, " from page %d", page + 1);
    set_status(editor, str_view(&msg));
    str_free(&msg);
    str_free(&text);
}

bool editor_pdf_yank_current_selection(EditorState *editor) {
    PdfSession *sess = editor_pdf_find(editor, editor_pdf_host_active_pane(editor));
    if (!sess) return false;
    editor_pdf_yank_selection(editor, sess);
    return true;
}

void editor_pdf_text_under_annot(PdfSession *sess, const PdfAnnotTarget *t, Str *out) {
    str_clear(out);
    if (!t->valid || t->kind != 0 || !sess->doc || t->page < 0) return;
    // The target carries the annotation's identity, not its geometry, so
    // recover the quads from whichever list it came out of.
    PdfMarkupAnnotList file = {NULL, 0, 0};
    const PdfQuad *quads = NULL;
    size_t nquads = 0;
    if (!t->from_file) {
        if (!sess->shared || t->pending_index < 0 || t->pending_index >= (int)sess->shared->pending_annots.len) return;
        const PdfMarkupAnnot *a = &sess->shared->pending_annots.items[t->pending_index];
        quads = a->quads.items;
        nquads = a->quads.len;
    } else {
        pdf_file_page_annots(sess->doc->file, t->page, &file);
        for (size_t k = 0; k < file.len; k++) {
            if (file.items[k].src_obj == t->src_obj) {
                quads = file.items[k].quads.items;
                nquads = file.items[k].quads.len;
                break;
            }
        }
    }
    if (quads && nquads) {
        // The centre-in-quad hit test, run the other way round: every glyph
        // of the page against the annotation (ascending, which is what the
        // text reconstruction needs).
        PdfGlyphBoxList glyphs = {NULL, 0, 0};
        pdf_file_page_glyphs(sess->doc->file, t->page, &glyphs);
        PdfIntList indices = {NULL, 0, 0};
        for (size_t i = 0; i < glyphs.len; i++) {
            const PdfGlyphBox *g = &glyphs.items[i];
            const double cx = (g->left + g->right) * 0.5;
            const double cy = (g->top + g->bottom) * 0.5;
            if (point_in_quads(quads, nquads, cx, cy)) array_push(&indices, (int)i);
        }
        if (indices.len) pdf_file_text_for_glyphs(sess->doc->file, t->page, indices.items, indices.len, out);
        array_free(&indices);
        array_free(&glyphs);
    }
    pdf_markup_annot_list_free(&file);
}

void editor_pdf_newest_pending_highlight(const PdfSession *sess, int page, PdfAnnotTarget *out) {
    editor_pdf_annot_target_init(out);
    if (!sess->shared || page < 0) return;
    // Backwards: last pushed is the most recently made, and that is the one
    // "the highlight I just made" means.
    const PdfMarkupAnnotList *l = &sess->shared->pending_annots;
    for (int i = (int)l->len - 1; i >= 0; --i) {
        const PdfMarkupAnnot *a = &l->items[i];
        if (a->page != page || a->kind != PDF_ANNOT_HIGHLIGHT) continue;
        out->valid = true;
        out->from_file = false;
        out->page = a->page;
        out->pending_index = i;
        out->kind = 0;
        str_set(&out->contents, str_view(&a->contents));
        return;
    }
}

bool editor_pdf_ask_passage(PdfSession *sess, Str *text, int *page, Str *source) {
    if (!text || !page) return false;
    // 1. A live selection always wins: it is the more specific statement of
    // intent, and it is what the reader just made.
    editor_pdf_selection_text(sess, text);
    if (text->len) {
        *page = editor_pdf_selection_page(sess);
        if (source) str_set(source, sv_from_cstr("selection"));
        return true;
    }
    // 2. The highlight under the mouse, else the one the caret sits in.
    PdfAnnotTarget t;
    editor_pdf_active_annot_target(sess, &t);
    editor_pdf_text_under_annot(sess, &t, text);
    if (text->len) {
        *page = t.page;
        if (source) str_set(source, sv_from_cstr("the highlight here"));
        editor_pdf_annot_target_free(&t);
        return true;
    }
    editor_pdf_annot_target_free(&t);
    // 3. The newest highlight on the page being displayed -- a plain PDF
    // pane has no caret at all, and the mouse is usually nowhere near the
    // text. Scoped to sess->page so this can never quote something
    // off-screen.
    editor_pdf_newest_pending_highlight(sess, sess->page, &t);
    editor_pdf_text_under_annot(sess, &t, text);
    if (text->len) {
        *page = t.page;
        if (source) str_set(source, sv_from_cstr("the newest highlight on this page"));
        editor_pdf_annot_target_free(&t);
        return true;
    }
    editor_pdf_annot_target_free(&t);
    *page = -1;
    return false;
}

void editor_pdf_ask_about_selection(EditorState *editor, PdfSession *sess, int how) {
    Str text = STR_INIT, source = STR_INIT;
    int page = -1;
    const bool have_passage = editor_pdf_ask_passage(sess, &text, &page, &source);
    // Whether this page's words are worth sending at all: a page with no
    // text layer has nothing to select, and a page whose glyphs map to
    // arbitrary letters has text that is a lie. Either way: fall through
    // with an empty passage and let the Lua side send the page as a
    // picture. Judged on the whole page, a big enough sample.
    const int judge_page = (have_passage && page >= 0) ? page : sess->page;
    bool usable = false;
    if (sess->doc) {
        Str page_text = STR_INIT;
        pdf_file_page_text(sess->doc->file, judge_page, &page_text);
        const TextQuality q = text_quality_measure(str_view(&page_text));
        usable = q.chars > 0 && !text_quality_degenerate(&q);
        str_free(&page_text);
    }
    if (!usable) {
        str_clear(&text);
        page = judge_page;
        str_set(&source, sv_from_cstr("the page image"));
    } else if (!have_passage) {
        notify_warn(editor, sv_from_cstr("Nothing selected (v to select, or drag) and no highlight on this page"));
        str_free(&text);
        str_free(&source);
        return;
    }
    // Say which passage this is about whenever it was not the obvious one.
    if (!sv_eq_cstr(str_view(&source), "selection") && !sv_eq_cstr(str_view(&source), "the page image")) {
        Str msg = str_from_cstr("Asking about ");
        str_append(&msg, str_view(&source));
        set_status(editor, str_view(&msg));
        str_free(&msg);
    }
    Str where = STR_INIT;
    const BufferCore *buf = editor_pdf_host_buffer(editor, sess->buffer_id);
    if (buf) {
        const StrView path = str_view(&buf->filename);
        size_t slash = path.len;
        for (size_t i = path.len; i-- > 0;)
            if (path.ptr[i] == '/') {
                slash = i;
                break;
            }
        str_set(&where, slash == path.len ? path : sv_make(path.ptr + slash + 1, path.len - slash - 1));
    }
    // The page the viewer counts by, which is the one the reader can type
    // into the page box -- not the folio printed on the paper.
    Str page_str = STR_INIT;
    if (page >= 0) {
        if (where.len) str_append(&where, sv_from_cstr(", "));
        str_appendf(&where, "page %d", page + 1);
        str_appendf(&page_str, "%d", page + 1);
    }
    const char *fn = how == 'C' ? "mep_pdf_ai_claude" : "mep_pdf_ai_popup";
    // The page goes over too (1-based, "" when unknown): for a very short
    // passage the Lua side quotes the rest of its page as background.
    editor_pdf_host_lua_call(editor, fn, 3, str_view(&text), str_view(&where), str_view(&page_str));
    str_free(&page_str);
    str_free(&where);
    str_free(&text);
    str_free(&source);
}

void editor_pdf_caret_ensure_visible(PdfSession *sess) {
    if (!sess->doc || sess->caret_page != sess->page || sess->caret_glyph < 0 || sess->caret_glyph >= (int)sess->caret_glyphs.len)
        return;
    const PdfGlyphBox *g = &sess->caret_glyphs.items[sess->caret_glyph];
    const PdfQuad q = quad_of_box(g->left, g->top, g->right, g->bottom);
    PdfAnnotRectList dr = {NULL, 0, 0};
    pdf_file_quads_to_device_rects(sess->doc->file, sess->caret_page, sess->rendered_scale, &q, 1, &dr);
    if (dr.len == 0) {
        array_free(&dr);
        return;
    }
    const double top = (double)dr.items[0].y0 * (double)sess->zoom;  // page-relative screen px
    const double bot = (double)dr.items[0].y1 * (double)sess->zoom;
    array_free(&dr);
    const double margin = 40;
    const double sy = (double)sess->scroll_y;
    if (top - sy < margin)
        sess->scroll_y = (float)(top - margin);
    else if (bot - sy > (double)sess->viewport_h - margin)
        sess->scroll_y = (float)(bot - (double)sess->viewport_h + margin);
    // A view whose top is above the anchor page (scroll_y < 0) is showing
    // the end of the page before it -- what a reader wants on screen while
    // the caret is on this page's first lines. editor_pdf_rebase_scroll
    // would re-anchor on that previous page, and the caret can only stand
    // on the anchor page, so its next motion would be thrown back there.
    // Keep the anchor instead, limited to what the UI draws above it (the
    // one page before: DrawPdfContent).
    if (sess->scroll_y < 0.0f) {
        const float floor =
            sess->page > 0 ? -(editor_pdf_page_screen_height(sess, sess->page - 1) + EDITOR_PDF_PAGE_GAP_PX) : 0.0f;
        if (sess->scroll_y < floor) sess->scroll_y = floor;
        return;
    }
    editor_pdf_rebase_scroll(sess);
}

bool editor_pdf_caret_on_screen(PdfSession *sess) {
    if (!sess->doc || sess->caret_page != sess->page || sess->caret_glyph < 0 ||
        sess->caret_glyph >= (int)sess->caret_glyphs.len || sess->viewport_h <= 0)
        return false;
    const PdfGlyphBox *g = &sess->caret_glyphs.items[sess->caret_glyph];
    const PdfQuad q = quad_of_box(g->left, g->top, g->right, g->bottom);
    PdfAnnotRectList dr = {NULL, 0, 0};
    pdf_file_quads_to_device_rects(sess->doc->file, sess->caret_page, sess->rendered_scale, &q, 1, &dr);
    if (dr.len == 0) {
        array_free(&dr);
        return false;
    }
    const double sy = (double)sess->scroll_y, zoom = (double)sess->zoom;
    const double top = (double)dr.items[0].y0 * zoom - sy, bot = (double)dr.items[0].y1 * zoom - sy;
    array_free(&dr);
    return bot > 0 && top < (double)sess->viewport_h;
}

bool editor_pdf_caret_place_in_view(PdfSession *sess) {
    if (!sess->doc) return false;
    // The view's top can sit in the gap below the anchor page, or in its
    // bottom margin below the last line; the reader is then looking at
    // the top of the next page, and that is where the caret belongs.
    // Re-anchoring there is the same move editor_pdf_rebase_scroll makes,
    // done a little early, so the view itself does not shift.
    const int page_count = pdf_file_page_count(sess->doc->file);
    PdfQuadList quads = {NULL, 0, 0};
    PdfAnnotRectList dr = {NULL, 0, 0};
    for (int guard = 0; guard < 2; ++guard) {
        if (sess->caret_page != sess->page) editor_pdf_load_caret_glyphs(sess, sess->page);
        if (sess->caret_rows.len == 0) {
            array_free(&quads);
            array_free(&dr);
            return false;
        }
        if (sess->viewport_h <= 0) {  // nothing on screen to measure against; row 0 it is
            array_free(&quads);
            array_free(&dr);
            return true;
        }
        const double sy = (double)sess->scroll_y, zoom = (double)sess->zoom;
        const double vh = (double)sess->viewport_h;
        // Each row's on-screen extent, px below the viewport's top edge.
        quads.len = 0;
        for (size_t ri = 0; ri < sess->caret_rows.len; ++ri) {
            const PdfIntList *row = &sess->caret_rows.items[ri];
            double l = 1e30, r = -1e30, t = -1e30, b = 1e30;
            for (size_t k = 0; k < row->len; ++k) {
                const PdfGlyphBox *g = &sess->caret_glyphs.items[row->items[k]];
                l = dmin(l, g->left);
                r = dmax(r, g->right);
                t = dmax(t, g->top);
                b = dmin(b, g->bottom);
            }
            array_push(&quads, quad_of_box(l, t, r, b));
        }
        dr.len = 0;
        pdf_file_quads_to_device_rects(sess->doc->file, sess->caret_page, sess->rendered_scale, quads.items, quads.len,
                                       &dr);
        int whole = -1, part = -1;
        for (size_t i = 0; i < dr.len && i < sess->caret_rows.len; ++i) {
            const double top = (double)dr.items[i].y0 * zoom - sy;
            const double bot = (double)dr.items[i].y1 * zoom - sy;
            if (whole < 0 && top >= 0 && bot <= vh) whole = (int)i;
            if (part < 0 && bot > 0 && top < vh) part = (int)i;
        }
        // The first row in reading order that is wholly on screen -- on a
        // two-column page that is the top visible line of the left column
        // -- else one that is at least partly on screen.
        const int pick = whole >= 0 ? whole : part;
        if (pick >= 0) {
            sess->caret_row = pick;
            sess->caret_col = 0;
            editor_pdf_sync_caret_glyph(sess);
            array_free(&quads);
            array_free(&dr);
            return true;
        }
        // Nothing of this page on screen. If the view's top is below the
        // page's last line, the next page is what is showing.
        bool below_all = dr.len != 0;
        for (size_t i = 0; i < dr.len; ++i)
            if ((double)dr.items[i].y1 * zoom - sy > 0) below_all = false;
        if (!below_all || sess->page + 1 >= page_count) break;
        // The caret can only stand on the anchor page, so anchor on the
        // next one. Its top is at most this page's bottom margin plus the
        // page gap below the viewport's top, so the view nudges down by
        // that much at most -- a blank strip, not text the reader loses.
        const float h = editor_pdf_page_screen_height(sess, sess->page) + EDITOR_PDF_PAGE_GAP_PX;
        sess->scroll_y = fmaxf(0.0f, sess->scroll_y - h);
        sess->page += 1;
    }
    array_free(&quads);
    array_free(&dr);
    // Fall back to the anchor page's first row; the caller's motion (or
    // the next one) scrolls it into view.
    if (sess->caret_page != sess->page) editor_pdf_load_caret_glyphs(sess, sess->page);
    return sess->caret_rows.len != 0;
}

static const PdfGlyphBox *caret_box(const PdfSession *sess, int row, int col) {
    return &sess->caret_glyphs.items[sess->caret_rows.items[row].items[col]];
}

static int last_col(const PdfSession *sess, int row) { return (int)sess->caret_rows.items[row].len - 1; }

static double mid_x(const PdfSession *sess, int row, int col) {
    const PdfGlyphBox *g = caret_box(sess, row, col);
    return (g->left + g->right) / 2.0;
}

// The glyph nearest `x` on `row` -- what j/k aim at, so a vertical motion
// keeps its column the way it does in a text buffer.
static int nearest_col(const PdfSession *sess, int row, double x) {
    int best = 0;
    double bd = 1e30;
    for (int k = 0; k <= last_col(sess, row); ++k) {
        const double d = fabs(mid_x(sess, row, k) - x);
        if (d < bd) {
            bd = d;
            best = k;
        }
    }
    return best;
}

// A word starts after a gap wide enough to read as one. Within a row only
// -- the first glyph of a row always starts a word.
static bool word_start(const PdfSession *sess, int row, int col) {
    if (col <= 0) return true;
    const PdfGlyphBox *g = caret_box(sess, row, col);
    const PdfGlyphBox *p = caret_box(sess, row, col - 1);
    double h = g->top - g->bottom;
    if (h < p->top - p->bottom) h = p->top - p->bottom;
    if (h < 1e-6) h = 1e-6;
    return (g->left - p->right) > 0.05 * h;
}

void editor_pdf_caret_move(PdfSession *sess, int cp) {
    // The view was scrolled away from the caret (mouse wheel, PageDown,
    // a page jump): carry on from what is on screen, as vim keeps its
    // cursor inside the window, instead of dragging the view back to
    // wherever the caret was left. A live visual selection is the
    // exception -- its anchor and caret are the selection, and moving
    // one because the view moved would change what is selected.
    if (sess->caret_page != sess->page || (!sess->visual_active && !editor_pdf_caret_on_screen(sess)))
        editor_pdf_caret_place_in_view(sess);
    if (sess->caret_rows.len == 0) return;
    const int rows = (int)sess->caret_rows.len;
    int r = iclamp(sess->caret_row, 0, rows - 1);
    int c = iclamp(sess->caret_col, 0, last_col(sess, r));
    const double cx = mid_x(sess, r, c);
    const int page_count = sess->doc ? pdf_file_page_count(sess->doc->file) : 1;
    switch (cp) {
        case 'h':
            if (c > 0) {
                --c;
            } else if (r > 0) {
                --r;
                c = last_col(sess, r);
            }
            break;
        case 'l':
            if (c < last_col(sess, r)) {
                ++c;
            } else if (r < rows - 1) {
                ++r;
                c = 0;
            }
            break;
        case '0':
            c = 0;
            break;
        // gg / G, as vim means them with the page as the buffer: the first
        // and last navigable rows.
        case 'g':
            r = 0;
            c = 0;
            break;
        case 'G':
            r = rows - 1;
            c = last_col(sess, r);
            break;
        case '$':
            c = last_col(sess, r);
            break;
        case 'w': {
            int rr = r, cc = c + 1;
            for (;;) {
                if (cc > last_col(sess, rr)) {
                    if (rr >= rows - 1) {
                        cc = last_col(sess, rr);
                        break;
                    }
                    ++rr;
                    cc = 0;
                    break;  // the start of the next row is itself a word start
                }
                if (word_start(sess, rr, cc)) break;
                ++cc;
            }
            r = rr;
            c = imin(cc, last_col(sess, rr));
            break;
        }
        case 'b': {
            int rr = r, cc = c - 1;
            for (;;) {
                if (cc < 0) {
                    if (rr <= 0) {
                        cc = 0;
                        break;
                    }
                    --rr;
                    cc = last_col(sess, rr);
                }
                if (word_start(sess, rr, cc)) break;
                --cc;
            }
            r = rr;
            c = imax(cc, 0);
            break;
        }
        case 'e': {
            // The last glyph of the current word: scan forward to the glyph
            // before the next word start.
            int rr = r, cc = c + 1;
            while (cc < last_col(sess, rr) && !word_start(sess, rr, cc + 1)) ++cc;
            if (cc > last_col(sess, rr)) {
                if (rr < rows - 1) {
                    ++rr;
                    cc = 0;
                    while (cc < last_col(sess, rr) && !word_start(sess, rr, cc + 1)) ++cc;
                } else {
                    cc = last_col(sess, rr);
                }
            }
            r = rr;
            c = imin(cc, last_col(sess, rr));
            break;
        }
        case 'j':
            if (r < rows - 1) {
                ++r;
                c = nearest_col(sess, r, cx);
            } else if (sess->page < page_count - 1) {
                // Past the last row: on to the next page's first row (a
                // live visual selection follows across the break). The
                // view stays where it is -- re-measured from the new
                // anchor's top -- and scrolls only as far as that row
                // needs, so the end of the page just left stays on
                // screen above it rather than the new page jumping to
                // the top.
                sess->scroll_y -= editor_pdf_page_screen_height(sess, sess->page) + EDITOR_PDF_PAGE_GAP_PX;
                sess->page++;
                editor_pdf_load_caret_glyphs(sess, sess->page);
                if (sess->visual_active) editor_pdf_caret_update_visual(sess);
                editor_pdf_caret_ensure_visible(sess);
                return;
            }
            break;
        case 'k':
            if (r > 0) {
                --r;
                c = nearest_col(sess, r, cx);
            } else if (sess->page > 0) {
                sess->page--;
                editor_pdf_load_caret_glyphs(sess, sess->page);
                if (sess->caret_rows.len) {
                    sess->caret_row = (int)sess->caret_rows.len - 1;
                    sess->caret_col = (int)array_last(&sess->caret_rows).len - 1;
                    editor_pdf_sync_caret_glyph(sess);
                }
                // The same in reverse: the view stays put, re-measured
                // from the previous page's top, and scrolls only as far
                // as its last row (the caret) needs -- usually not at
                // all, since that row was just above the caret.
                sess->scroll_y += editor_pdf_page_screen_height(sess, sess->page) + EDITOR_PDF_PAGE_GAP_PX;
                editor_pdf_caret_ensure_visible(sess);
                if (sess->visual_active) editor_pdf_caret_update_visual(sess);
                return;
            }
            break;
        default:
            break;
    }
    sess->caret_row = r;
    sess->caret_col = c;
    editor_pdf_sync_caret_glyph(sess);
    if (sess->visual_active) editor_pdf_caret_update_visual(sess);
    editor_pdf_caret_ensure_visible(sess);
}

void editor_pdf_caret_place_at_device(EditorState *editor, int pane_id, int page, double dx, double dy) {
    PdfSession *s = editor_pdf_find(editor, pane_id);
    if (!s || !s->doc) return;
    if (s->caret_page != page) editor_pdf_load_caret_glyphs(s, page);
    if (s->caret_rows.len == 0) return;
    double px, py;
    if (!pdf_file_device_px_to_point(s->doc->file, page, s->rendered_scale, dx, dy, &px, &py)) return;
    // Nearest navigable glyph, searched over caret_rows rather than over
    // every glyph on the page: a click lands where the caret can go.
    int best_row = -1, best_col = -1;
    double bestd = 1e30;
    for (size_t r = 0; r < s->caret_rows.len; ++r) {
        const PdfIntList *row = &s->caret_rows.items[r];
        for (size_t i = 0; i < row->len; ++i) {
            const PdfGlyphBox *g = &s->caret_glyphs.items[row->items[i]];
            const double cx = dclamp(px, g->left, g->right);
            const double cy = dclamp(py, g->bottom, g->top);
            const double d = (px - cx) * (px - cx) + (py - cy) * (py - cy);
            if (d < bestd) {
                bestd = d;
                best_row = (int)r;
                best_col = (int)i;
            }
        }
    }
    if (best_row >= 0) {
        s->caret_row = best_row;
        s->caret_col = best_col;
        editor_pdf_sync_caret_glyph(s);
        if (s->visual_active) editor_pdf_caret_update_visual(s);
    }
}

bool editor_pdf_caret_state(EditorState *editor, PdfCaretReport *out) {
    if (editor->mode_ != EDITOR_MODE_PDF_ANNOTATE) return false;
    PdfSession *s = editor_pdf_find(editor, editor_pdf_host_current_pane(editor));
    if (!s || !s->doc || s->caret_page != s->page || s->caret_glyph < 0 || s->caret_glyph >= (int)s->caret_glyphs.len)
        return false;
    const PdfGlyphBox *g = &s->caret_glyphs.items[s->caret_glyph];
    out->page = s->caret_page;
    out->row = s->caret_row;
    out->col = s->caret_col;
    out->rows = (int)s->caret_rows.len;
    out->left = g->left;
    out->top = g->top;
    out->right = g->right;
    out->bottom = g->bottom;
    const int gi = s->caret_glyph;
    pdf_file_text_for_glyphs(s->doc->file, s->caret_page, &gi, 1, &out->text);
    out->scroll_y = (double)s->scroll_y;
    out->viewport_h = s->viewport_h;
    out->screen_top = 0;
    out->screen_bottom = 0;
    const PdfQuad q = quad_of_box(g->left, g->top, g->right, g->bottom);
    PdfAnnotRectList dr = {NULL, 0, 0};
    pdf_file_quads_to_device_rects(s->doc->file, s->caret_page, s->rendered_scale, &q, 1, &dr);
    if (dr.len) {
        out->screen_top = (double)dr.items[0].y0 * (double)s->zoom - out->scroll_y;
        out->screen_bottom = (double)dr.items[0].y1 * (double)s->zoom - out->scroll_y;
    }
    array_free(&dr);
    return true;
}

bool editor_pdf_caret_key(EditorState *editor, int cp) {
    if (editor->mode_ != EDITOR_MODE_PDF_ANNOTATE) return false;
    PdfSession *s = editor_pdf_find(editor, editor_pdf_host_current_pane(editor));
    if (!s || !s->doc) return false;
    switch (cp) {
        case 'h':
        case 'l':
        case 'j':
        case 'k':
        case 'w':
        case 'b':
        case 'e':
        case '0':
        case '$':
        case 'g':
        case 'G':
            editor_pdf_caret_move(s, cp);
            return true;
        case 'v':
            editor_pdf_caret_toggle_visual(s);
            return true;
        default:
            return false;
    }
}

void editor_pdf_caret_toggle_visual(PdfSession *sess) {
    if (sess->caret_glyph < 0) return;
    sess->visual_active = !sess->visual_active;
    if (sess->visual_active) {
        sess->visual_anchor_page = sess->caret_page;
        sess->visual_anchor_row = sess->caret_row;
        sess->visual_anchor_col = sess->caret_col;
        editor_pdf_caret_update_visual(sess);
    } else {
        clear_selection(sess);
        sess->sel_page = -1;
    }
}

void editor_pdf_annot_leader_action(EditorState *editor, PdfSession *sess, int cp) {
    switch (cp) {
        case 'h':  // highlight the visual selection (or current search match)
            editor_pdf_highlight_current_match(editor);
            sess->visual_active = false;
            break;
        case 'n':  // note: highlight the selection + attach a note, else edit the hovered/standalone note
            if (sess->visual_active && sess->sel_quads.len) {
                editor_pdf_highlight_current_match(editor);
                sess->visual_active = false;
                if (sess->shared && sess->shared->pending_annots.len) {
                    PdfAnnotTarget *t = &sess->note_edit_target;
                    t->valid = true;
                    t->from_file = false;
                    t->page = array_last(&sess->shared->pending_annots).page;
                    t->pending_index = (int)sess->shared->pending_annots.len - 1;
                    t->kind = 0;
                    str_clear(&t->contents);
                    str_clear(&sess->note_input);
                    sess->note_caret = 0;
                    sess->note_input_active = true;
                }
            } else {
                editor_pdf_note_prompt(editor);
            }
            break;
        case 'd':  // delete the annotation under the mouse
            editor_pdf_delete_target(editor);
            break;
        case 'c':  // cycle the highlight colour
            editor_pdf_set_highlight_color(editor, (sess->active_color + 1) % kPdfPaletteCount);
            break;
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
            editor_pdf_set_highlight_color(editor, cp - '1');
            break;
        case 'q':  // leave annotate mode
            editor->mode_ = EDITOR_MODE_PDF;
            sess->visual_active = false;
            clear_selection(sess);
            sess->sel_page = -1;
            set_status_cstr(editor, "");
            break;
        default:
            set_status_cstr(editor, "annotate: unknown action");
            break;
    }
}

// --- Reload ----------------------------------------------------------------------------

void editor_pdf_reload_buffer(EditorState *editor, int buffer_id, const unsigned char *bytes, size_t len, bool keep_view) {
    PdfBufferState *bs = editor_pdf_buffer(editor, buffer_id);
    if (!bs || !bs->doc) return;
    // Every pane viewing this buffer aliases bs->doc; a worker may be
    // rendering a page from it right now. Let those renders finish before
    // mutating the document in place.
    for (size_t i = 0; i < editor_pdf_count(editor); i++) {
        PdfSession *s = editor_pdf_at(editor, i);
        if (s->buffer_id == buffer_id && s->render_job) render_wait(s->render_job);
    }
    if (!pdf_doc_load(bs->doc, bytes, len)) {
        Str msg = str_from_cstr("E-reload: ");
        str_append(&msg, str_view(&bs->doc->error));
        set_status(editor, str_view(&msg));
        str_free(&msg);
        return;
    }
    // Reloaded in place: every pane's aliased `doc` already sees the new
    // content. Reset each view -- or, for an automatic reload of a
    // recompiled document, keep it where the reader was (the page clamped
    // should the document have become shorter). The cached page sizes are
    // dropped with the rasters, so the next frame's rebase settles scroll_y
    // against the new geometry.
    const int page_count = pdf_file_page_count(bs->doc->file);
    for (size_t i = 0; i < editor_pdf_count(editor); i++) {
        PdfSession *sess = editor_pdf_at(editor, i);
        if (sess->buffer_id != buffer_id) continue;
        if (keep_view) {
            sess->page = page_count > 0 ? iclamp(sess->page, 0, page_count - 1) : 0;
        } else {
            sess->page = 0;
            sess->scroll_y = 0;
            sess->pan_x = 0;
        }
        editor_pdf_rasters_clear(&sess->rasters);
        intmap_clear(&sess->page_size_pt);
        sess->search_active = false;
        str_clear(&sess->search_input);
        str_clear(&sess->search_query);
        pdf_text_hit_list_free(&sess->search_matches);
        sess->search_current = -1;
    }
    str_clear(&bs->find_query);
    pdf_text_hit_list_free(&bs->find_matches);
    // The file's own annotations may have moved objects; every pane's
    // overlays rebuild from the fresh document.
    bs->annot_generation++;
    // The bytes just decoded are what the file holds now, so the watcher
    // must not see this very reload as a change to react to.
    editor_pdf_stamp_buffer(editor, bs);
}

void editor_pdf_stamp_buffer(EditorState *editor, PdfBufferState *bs) {
    Str path = STR_INIT;
    editor_pdf_host_buffer_path(editor, bs->buffer_id, &path);
    editor_pdf_host_stat(str_view(&path), &bs->disk);
    str_free(&path);
    bs->seen = stamp_none();
    bs->seen_at = 0.0;
}

// pdflatex writes its output across the whole run -- a stat in the middle
// sees a real mtime change on a truncated file -- so the first differing
// stamp starts a wait, and only a stamp that stopped moving is decoded.
void editor_pdf_tick_auto_reload(EditorState *editor, double now) {
    if (!editor->pdf_auto_reload_ || editor_pdf_buffer_count(editor) == 0) return;
    if (editor->pdf_watch_checked_ >= 0.0 && now - editor->pdf_watch_checked_ < kPdfAutoReloadPollSec) return;
    editor->pdf_watch_checked_ = now;
    for (size_t i = 0; i < editor_pdf_buffer_count(editor); i++) {
        PdfBufferState *bs = editor_pdf_buffer_at(editor, i);
        // Unstamped means no file to follow.
        if (!bs->doc || !bs->disk.valid) continue;
        Str path = STR_INIT;
        editor_pdf_host_buffer_path(editor, bs->buffer_id, &path);
        if (path.len == 0) {
            str_free(&path);
            continue;
        }
        DiskStamp cur;
        editor_pdf_host_stat(str_view(&path), &cur);
        // Gone (a build that deletes its output before rewriting it): the
        // stale document stays up until the file is back.
        if (!cur.valid || stamp_eq(cur, bs->disk)) {
            bs->seen = stamp_none();
            str_free(&path);
            continue;
        }
        if (!stamp_eq(cur, bs->seen)) {
            // A new (or still-moving) stamp: (re)start the settle wait.
            bs->seen = cur;
            bs->seen_at = now;
            str_free(&path);
            continue;
        }
        if (now - bs->seen_at < kPdfAutoReloadSettleSec) {
            str_free(&path);
            continue;
        }
        // Held still: read what is there now. A successful reload re-stamps;
        // on a decode failure the stamp is still taken, so a file a failed
        // build left behind is not re-read every poll.
        Str bytes = STR_INIT;
        const bool read = fs_read_file(str_cstr(&path), &bytes);
        str_free(&path);
        if (!read) {
            str_free(&bytes);
            bs->seen = stamp_none();
            continue;
        }
        editor_pdf_reload_buffer(editor, bs->buffer_id, (const unsigned char *)bytes.ptr, bytes.len, true);
        str_free(&bytes);
        if (!stamp_eq(bs->disk, cur)) {
            bs->disk = cur;
            bs->seen = stamp_none();
        }
    }
}

// --- Keys ------------------------------------------------------------------------------

static bool held(GfxKey key) { return gfx_is_key_pressed(key) || gfx_is_key_pressed_repeat(key); }

static void goto_page_clamped(PdfSession *sess, int page_count, int new_page) {
    sess->page = iclamp(new_page, 0, page_count - 1);
    sess->scroll_y = 0;
}

// Consumes the pending count prefix (PdfNav digits), defaulting to 1.
static int take_count(EditorState *editor) {
    const int n = editor->pending_count_ > 0 ? editor->pending_count_ : 1;
    editor->pending_count_ = 0;
    return n;
}

// Serves Mode::Pdf, Mode::PdfNav and Mode::PdfAnnotate: ~everything is
// common to all three, and the input-drain loops consume the whole queue,
// so a second copy would drift. `nav` gates the nav-only branches,
// `annotate` the annotate-only ones.
void editor_pdf_handle_input(EditorState *editor) {
    PdfSession *sess =
        editor_pdf_ensure_session(editor, editor_pdf_host_current_pane(editor), editor_pdf_host_current_buffer(editor));
    if (!sess) {
        editor->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    if (sess->search_active) {
        editor_pdf_handle_search_input(editor, sess);
        return;
    }
    if (sess->note_input_active) {
        editor_pdf_handle_note_input(editor, sess);
        return;
    }
    const bool nav = (editor->mode_ == EDITOR_MODE_PDF_NAV);
    const bool annotate = (editor->mode_ == EDITOR_MODE_PDF_ANNOTATE);
    if (nav && sess->nav_goto_active) {
        editor_pdf_handle_nav_goto_input(sess);
        return;
    }
    const int page_count = sess->doc ? pdf_file_page_count(sess->doc->file) : 0;
    if (page_count <= 0) return;

    enum { kScrollStep = 40 };
    bool scrolled = false;
    // In annotate mode j/k/h/l are caret motions (handled in the char
    // loop), so only the arrow keys scroll/pan there.
    if ((!annotate && held(GFX_KEY_J)) || held(GFX_KEY_DOWN)) {
        sess->scroll_y += (float)kScrollStep;
        scrolled = true;
    }
    if ((!annotate && held(GFX_KEY_K)) || held(GFX_KEY_UP)) {
        sess->scroll_y -= (float)kScrollStep;
        scrolled = true;
    }
    if (scrolled) editor_pdf_rebase_scroll(sess);
    if ((!annotate && held(GFX_KEY_H)) || held(GFX_KEY_LEFT)) {
        sess->pan_x -= kScrollStep;
        editor_pdf_clamp_pan_x(sess);
    }
    if ((!annotate && held(GFX_KEY_L)) || held(GFX_KEY_RIGHT)) {
        sess->pan_x += kScrollStep;
        editor_pdf_clamp_pan_x(sess);
    }

    // Ctrl-f/Ctrl-b/Ctrl-r: drained from the key queue while ctrl is held
    // (an IsKeyPressed check alone was flaky under slow frames).
    const bool ctrl = gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL);
    const bool shift = gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT);
    // Ctrl-f/Ctrl-b and PageDown/PageUp are full-viewport scrolls, not page
    // jumps (zathura's FULL_DOWN/FULL_UP). Whole-page jumps stay on f/b
    // (nav) and gg/G.
    bool full_down = false, full_up = false, toggle_theme = false;
    if (ctrl && held(GFX_KEY_D)) {
        sess->scroll_y += (float)sess->viewport_h * 0.5f;
        editor_pdf_rebase_scroll(sess);
    }
    if (ctrl && held(GFX_KEY_U)) {
        sess->scroll_y -= (float)sess->viewport_h * 0.5f;
        editor_pdf_rebase_scroll(sess);
    }
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_PAGE_DOWN) {
            full_down = true;
        } else if (key == GFX_KEY_PAGE_UP) {
            full_up = true;
        } else if (ctrl && key == GFX_KEY_F) {
            full_down = true;
        } else if (ctrl && key == GFX_KEY_B) {
            full_up = true;
        } else if (ctrl && key == GFX_KEY_R) {
            toggle_theme = true;
        } else if ((nav || annotate) && key == GFX_KEY_ESCAPE) {
            // Escape unwinds one layer at a time, the way it does in Visual
            // mode: with a passage selected it drops the SELECTION and stays
            // in annotate mode, and only an Escape with nothing selected
            // leaves for plain Mode::Pdf. Both kinds of selection count.
            const bool has_selection = annotate && (sess->visual_active || sess->sel_quads.len);
            if (has_selection) {
                sess->visual_active = false;
                clear_selection(sess);
                sess->sel_page = -1;
                editor->pending_count_ = 0;
            } else {
                editor->mode_ = EDITOR_MODE_PDF;
                editor->pending_count_ = 0;
            }
        } else if (key == GFX_KEY_ESCAPE && sess->search_matches.len) {
            // Plain Mode::Pdf: Escape drops the `/` search's highlights.
            editor_pdf_clear_search(editor, sess);
            editor->pending_count_ = 0;
        }
    }
    if (full_down) {
        sess->scroll_y += (float)sess->viewport_h;
        editor_pdf_rebase_scroll(sess);
    }
    if (full_up) {
        sess->scroll_y -= (float)sess->viewport_h;
        editor_pdf_rebase_scroll(sess);
    }
    if (toggle_theme) sess->theme_colors = !sess->theme_colors;

    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        if (annotate && sess->annot_leader) {
            // A <space> leader is pending: this key is the annotation action.
            sess->annot_leader = false;
            editor_pdf_annot_leader_action(editor, sess, cp);
            if (editor->mode_ != EDITOR_MODE_PDF_ANNOTATE) return;  // e.g. 'q' left annotate mode
            continue;
        }
        if (cp == ':') {
            editor_pdf_host_enter_command(editor);
            return;  // mode_ is no longer Pdf -- stop draining as this mode
        } else if (annotate && cp == ' ') {
            // Annotate-mode local leader: capture the next key as an action.
            sess->annot_leader = true;
            set_status_cstr(editor, "annotate  <space> h highlight  n note  d delete  c colour  1-5 colour  q exit");
        } else if (nav && cp == ' ') {
            // Checked ahead of the leader branch: scroll-on-Space is nav
            // mode's whole point. One full viewport height per press,
            // scrolling continuously through the page stack (zathura's
            // FULL_DOWN/FULL_UP); Shift+Space scrolls back.
            const int n = take_count(editor);
            sess->scroll_y += (float)sess->viewport_h * (float)(shift ? -n : n);
            editor_pdf_rebase_scroll(sess);
        } else if (!annotate && cp == (int)editor->leader_key_ && editor_pdf_host_leader(editor)) {
            // Global leader only in normal PDF / nav mode; annotate mode has
            // its own <space> leader handled above.
            return;
        } else if (cp == '+') {
            editor_pdf_apply_zoom(sess, sess->zoom * kPdfZoomStep);
        } else if (cp == '-') {
            editor_pdf_apply_zoom(sess, sess->zoom / kPdfZoomStep);
        } else if (cp == '=') {
            editor_pdf_fit_page(sess);
        } else if (((nav || annotate) && cp >= '1' && cp <= '9') || ((nav || annotate) && cp == '0' && editor->pending_count_ != 0)) {
            // Count prefix -- for Space/f/b in nav, and for the caret
            // motions in annotate (a bare '0' there is the line-start
            // motion, the same rule vim uses). Capped before the multiply so
            // absurd input can't overflow.
            if (editor->pending_count_ < 100000000) editor->pending_count_ = editor->pending_count_ * 10 + (cp - '0');
        } else if (nav && cp == 'g') {
            // Nav's 'g' opens the go-to-page prompt instead of gg.
            sess->nav_goto_active = true;
            str_clear(&sess->nav_goto_input);
            editor->pending_count_ = 0;
        } else if (nav && (cp == 'd' || cp == 'u')) {
            sess->scroll_y += (float)sess->viewport_h * (cp == 'd' ? 0.5f : -0.5f);
            editor_pdf_rebase_scroll(sess);
        } else if (nav && (cp == 'f' || cp == 'b')) {
            const int n = take_count(editor);
            goto_page_clamped(sess, page_count, sess->page + (cp == 'f' ? n : -n));
        } else if (cp == 'g') {
            // gg -> first page (pending_g_ is reset on entry to this mode).
            // In annotate mode a caret motion to the first row instead.
            if (editor->pending_g_) {
                editor->pending_g_ = false;
                if (annotate && sess->caret_row >= 0) editor_pdf_caret_move(sess, 'g');
                else goto_page_clamped(sess, page_count, 0);
            } else {
                editor->pending_g_ = true;
            }
        } else if (cp == 'G') {
            editor->pending_g_ = false;
            editor->pending_count_ = 0;
            if (annotate && sess->caret_row >= 0) editor_pdf_caret_move(sess, 'G');  // last row of the page
            else goto_page_clamped(sess, page_count, page_count - 1);
        } else if (cp == '/') {
            // Find in the document: a picker of every occurrence of what is
            // typed (mep.pdf_search). The in-pane prompt stays as the
            // fallback for a build without the Lua side.
            editor->pending_g_ = false;
            editor->pending_count_ = 0;
            if (editor_pdf_host_lua_has(editor, "mep_pdf_search")) {
                editor_pdf_host_lua_call(editor, "mep_pdf_search", 2, sv_from_cstr(""), sv_from_cstr(""), sv_from_cstr(""));
                return;  // mode_ is Picker now -- stop draining as this mode
            }
            sess->search_active = true;
            str_clear(&sess->search_input);
        } else if (!annotate && (cp == 'n' || cp == 'p' || cp == 'N' || cp == 'P') && sess->search_matches.len) {
            // A search is up: n/p (and N/P) step through its matches,
            // count-prefixed like vim's n.
            editor->pending_g_ = false;
            const int steps = take_count(editor);
            const bool fwd = cp == 'n' || cp == 'N';
            editor_pdf_goto_match(editor, sess, sess->search_current + (fwd ? steps : -steps));
        } else if (!nav && !annotate && cp == 'n') {
            // Enter Mode::PdfNav when there is no search to step through.
            editor->pending_g_ = false;
            editor->pending_count_ = 0;
            editor->mode_ = EDITOR_MODE_PDF_NAV;
            return;
        } else if (!nav && !annotate && cp == 'a') {
            // Enter Mode::PdfAnnotate (caret + <space>-leader actions).
            editor->pending_g_ = false;
            editor->pending_count_ = 0;
            editor_pdf_enter_annotate_mode(editor);
            return;
        } else if (annotate && (cp == 'h' || cp == 'l' || cp == 'j' || cp == 'k' || cp == 'w' || cp == 'b' || cp == 'e' ||
                                cp == '0' || cp == '$')) {
            // Vim caret motions, count-prefixed like every other vim motion
            // (capped so a mistyped `999999j` cannot stall a frame).
            editor->pending_g_ = false;
            const int repeat = iclamp(editor->pending_count_ > 0 ? editor->pending_count_ : 1, 1, 1000);
            editor->pending_count_ = 0;
            for (int i = 0; i < repeat; ++i) editor_pdf_caret_move(sess, cp);
        } else if (annotate && cp == 'v') {
            // Start/stop a visual selection at the caret.
            editor->pending_g_ = false;
            editor->pending_count_ = 0;
            editor_pdf_caret_toggle_visual(sess);
        } else if (annotate && cp == 'y') {
            // Copy the selection (what `y` means in Visual mode).
            editor->pending_g_ = false;
            editor->pending_count_ = 0;
            editor_pdf_yank_selection(editor, sess);
        } else if (cp == 'K' || cp == 'C') {
            // Ask about the selection: K answers in a popup; C hands the
            // passage to Claude Code in a pane. Not gated on annotate mode:
            // a mouse drag in a plain PDF pane leaves a perfectly good
            // selection too.
            editor->pending_g_ = false;
            editor->pending_count_ = 0;
            if (cp == 'C') {
                // Handing the passage over splits the pane and moves focus
                // into a terminal: leave annotate/nav mode and stop draining
                // first, or the rest of this loop would undo the split.
                editor->mode_ = EDITOR_MODE_PDF;
                editor_pdf_ask_about_selection(editor, sess, cp);
                return;
            }
            editor_pdf_ask_about_selection(editor, sess, cp);
        } else {
            editor->pending_g_ = false;
            editor->pending_count_ = 0;
        }
        // Every other printable key is a deliberate no-op (read-only content).
    }
}

static size_t prev_boundary(const Str *t, size_t i) {
    if (i == 0) return 0;
    --i;
    while (i > 0 && ((unsigned char)t->ptr[i] & 0xC0) == 0x80) --i;
    return i;
}

static size_t next_boundary(const Str *t, size_t i) {
    if (i >= t->len) return t->len;
    ++i;
    while (i < t->len && ((unsigned char)t->ptr[i] & 0xC0) == 0x80) ++i;
    return i;
}

// The search prompt's text-capture shape, committing a sticky note on Enter
// instead of running a search -- with a movable insertion caret (a byte
// offset kept on UTF-8 boundaries).
void editor_pdf_handle_note_input(EditorState *editor, PdfSession *sess) {
    Str *t = &sess->note_input;
    size_t *c = &sess->note_caret;
    if (*c > t->len) *c = t->len;
    if (gfx_is_key_pressed(GFX_KEY_ESCAPE)) {
        sess->note_input_active = false;
        str_clear(t);
        *c = 0;
        sess->note_edit_target.valid = false;
        return;
    }
    if (gfx_is_key_pressed(GFX_KEY_ENTER) || gfx_is_key_pressed(GFX_KEY_KP_ENTER)) {
        sess->note_input_active = false;
        if (sess->note_edit_target.valid) {
            // Editing/attaching a note on an existing annotation (empty text
            // clears its note).
            PdfAnnotTarget target;
            editor_pdf_annot_target_copy(&target, &sess->note_edit_target);
            Str text = str_from(str_view(t));
            editor_pdf_apply_note_to_target(editor, sess, &target, str_view(&text));
            str_free(&text);
            editor_pdf_annot_target_free(&target);
        } else if (t->len) {
            Str text = str_from(str_view(t));
            editor_pdf_add_note(editor, str_view(&text));  // standalone sticky note
            str_free(&text);
        }
        str_clear(t);
        *c = 0;
        sess->note_edit_target.valid = false;
        return;
    }
    // Caret motion (repeat so holding the key keeps moving).
    if (held(GFX_KEY_LEFT)) *c = prev_boundary(t, *c);
    if (held(GFX_KEY_RIGHT)) *c = next_boundary(t, *c);
    if (gfx_is_key_pressed(GFX_KEY_HOME)) *c = 0;
    if (gfx_is_key_pressed(GFX_KEY_END)) *c = t->len;
    // Deletion, either side of the caret.
    if (held(GFX_KEY_BACKSPACE)) {
        if (*c > 0) {
            const size_t p = prev_boundary(t, *c);
            str_erase(t, p, *c - p);
            *c = p;
        }
    }
    if (held(GFX_KEY_DELETE)) {
        if (*c < t->len) str_erase(t, *c, next_boundary(t, *c) - *c);
    }
    // Insert typed characters at the caret.
    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        Str enc = STR_INIT;
        append_utf8(&enc, cp);
        str_insert(t, *c, str_view(&enc));
        *c += enc.len;
        str_free(&enc);
    }
}

void editor_pdf_handle_search_input(EditorState *editor, PdfSession *sess) {
    if (gfx_is_key_pressed(GFX_KEY_ESCAPE)) {
        // Cancel: discard the in-progress query text, but leave any prior
        // *completed* search exactly as it was (vim's '/' escape).
        sess->search_active = false;
        return;
    }
    if (gfx_is_key_pressed(GFX_KEY_ENTER) || gfx_is_key_pressed(GFX_KEY_KP_ENTER)) {
        sess->search_active = false;
        Str query = str_from(str_view(&sess->search_input));
        editor_pdf_run_search(sess, str_view(&query));
        str_free(&query);
        // First match at/after the current page; wrap to the very first
        // match in the document if the rest of it has none.
        if (sess->search_matches.len) editor_pdf_goto_match(editor, sess, first_match_from_page(sess));
        return;
    }
    if (held(GFX_KEY_BACKSPACE)) {
        if (sess->search_input.len) str_truncate(&sess->search_input, sess->search_input.len - 1);
    }
    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) append_utf8(&sess->search_input, cp);
}

void editor_pdf_handle_nav_goto_input(PdfSession *sess) {
    if (gfx_is_key_pressed(GFX_KEY_ESCAPE)) {
        // Cancel the prompt only, staying in Mode::PdfNav.
        sess->nav_goto_active = false;
        str_clear(&sess->nav_goto_input);
        return;
    }
    if (gfx_is_key_pressed(GFX_KEY_ENTER) || gfx_is_key_pressed(GFX_KEY_KP_ENTER)) {
        sess->nav_goto_active = false;
        if (sess->nav_goto_input.len && sess->doc) {
            const int page_count = pdf_file_page_count(sess->doc->file);
            if (page_count > 0) {
                // Entered 1-indexed to match the pane header's "page N/M".
                const long target = strtol(str_cstr(&sess->nav_goto_input), NULL, 10);
                sess->page = iclamp((int)target - 1, 0, page_count - 1);
                sess->scroll_y = 0;
            }
        }
        str_clear(&sess->nav_goto_input);
        return;
    }
    if (held(GFX_KEY_BACKSPACE)) {
        if (sess->nav_goto_input.len) str_truncate(&sess->nav_goto_input, sess->nav_goto_input.len - 1);
    }
    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        // Digits only; the length cap keeps strtol comfortably in range.
        if (cp >= '0' && cp <= '9' && sess->nav_goto_input.len < 9) str_push(&sess->nav_goto_input, (char)cp);
    }
}
