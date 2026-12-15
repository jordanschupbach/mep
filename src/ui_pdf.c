// PDF theming ramp and the PDF picker preview. See ui_pdf.h.

#include "ui_pdf.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "base/str.h"
#include "editor_state.h"
#include "gfx/renderer2d.h"
#include "gfx/text.h"
#include "ui_globals.h"
#include "ui_text.h"

UiPdfPickerPreview g_pdf_picker_preview = {
    .page = -1, .tex_stale = true, .tex_epoch = -1, .job_page = -1, .rects_query = STR_INIT, .rects_page = -1};

ThemeRamp ui_make_themed_pdf_ramp(GfxColor fg, GfxColor bg) {
    ThemeRamp ramp;
    theme_ramp_make(&ramp, fg.r, fg.g, fg.b, bg.r, bg.g, bg.b);
    return ramp;
}

static GfxColor pdf_hl(const char *group) { return ui_resolve_hl_group(sv_from_cstr(group)); }

// The preview back to its initial state, dropping what it holds (but not
// a render still in flight: the caller has dealt with `job`).
static void picker_preview_reset(UiPdfPickerPreview *pp) {
    if (pp->has_tex) gfx_unload_texture(pp->tex);
    pdf_doc_unref(pp->doc);
    array_free(&pp->rgba);
    array_free(&pp->rects);
    str_free(&pp->rects_query);
    memset(pp, 0, sizeof *pp);
    pp->page = -1;
    pp->tex_stale = true;
    pp->tex_epoch = -1;
    pp->job_page = -1;
    pp->rects_page = -1;
}

void ui_pdf_release_picker_preview(void) {
    UiPdfPickerPreview *pp = &g_pdf_picker_preview;
    if (pp->job) {
        if (!editor_pdf_render_done(pp->job)) return;
        editor_pdf_render_free(pp->job);
        pp->job = NULL;
    }
    picker_preview_reset(pp);
}

// std::min / std::max / std::clamp with their operand order.
static float pdf_minf(float a, float b) { return (b < a) ? b : a; }
static float pdf_maxf(float a, float b) { return (a < b) ? b : a; }
static float pdf_clampf(float v, float lo, float hi) { return (v < lo) ? lo : (hi < v) ? hi : v; }

void ui_pdf_draw_picker_preview(int buffer_id, int pane_id, int index, float px, float py, float pw, float ph) {
    const PdfBufferState *bs = editor_pdf_buffer(g_ui_editor, buffer_id);
    if (!bs || !bs->doc || bs->find_matches.len == 0) return;
    const int last = (int)bs->find_matches.len - 1;
    const int idx = (last < index) ? last : index;
    const int page = bs->find_matches.items[(size_t)idx].page;
    const double page_w_pt = pdf_file_page_width_pt(bs->doc->file, page);
    if (page_w_pt <= 0.0) return;
    // Whole pixels per 1/100 pt, so the box's own rounding never re-renders.
    const float scale = roundf((float)((double)pw / page_w_pt) * 100.0f) / 100.0f;
    UiPdfPickerPreview *pp = &g_pdf_picker_preview;
    if (pp->doc && pp->doc != bs->doc) {
        if (pp->has_tex) gfx_unload_texture(pp->tex);
        pp->has_tex = false;
        pdf_doc_unref(pp->doc);
        pp->doc = NULL;
        pp->rects_page = -1;
    }
    if (pp->job && editor_pdf_render_done(pp->job)) {
        PdfByteList rgba = {NULL, 0, 0};
        int w = 0, h = 0;
        const bool ok = editor_pdf_render_take(pp->job, &rgba, &w, &h);
        if (ok && editor_pdf_render_doc(pp->job) == bs->doc) {
            PdfDocCore *doc = pdf_doc_ref(bs->doc);
            pdf_doc_unref(pp->doc);
            pp->doc = doc;
            pp->page = pp->job_page;
            pp->scale = pp->job_scale;
            array_free(&pp->rgba);
            pp->rgba = rgba;
            rgba.items = NULL;
            rgba.len = rgba.cap = 0;
            pp->w = w;
            pp->h = h;
            pp->tex_stale = true;
        }
        array_free(&rgba);
        editor_pdf_render_free(pp->job);
        pp->job = NULL;
    }
    const bool now_shown = pp->doc == bs->doc && pp->page == page && pp->scale == scale;
    if (!now_shown && !pp->job) {
        pp->job_page = page;
        pp->job_scale = scale;
        pp->job = editor_pdf_render_start(bs->doc, page, scale);
    }
    // Upload (and recolor, the way the pane shows it) when the page or the
    // pane's colors changed.
    const PdfSession *ps = editor_pdf_find(g_ui_editor, pane_id);
    const bool theme = ps ? ps->theme_colors : true;
    const int epoch = g_ui_editor->theme_epoch_;
    if (pp->doc && pp->rgba.len > 0 && (pp->tex_stale || pp->tex_theme != theme || pp->tex_epoch != epoch)) {
        unsigned char *px_data = (unsigned char *)xmalloc(pp->rgba.len);
        memcpy(px_data, pp->rgba.items, pp->rgba.len);
        if (theme) {
            const ThemeRamp ramp = ui_make_themed_pdf_ramp(pdf_hl("Normal"), pdf_hl("NormalBg"));
            for (size_t i = 0, n = (size_t)pp->w * (size_t)pp->h; i < n; i++) {
                theme_ramp_apply(&ramp, &pp->rgba.items[i * 4], &px_data[i * 4]);
                px_data[i * 4 + 3] = 255;
            }
        }
        GfxImage img;
        memset(&img, 0, sizeof img);
        img.data = px_data;
        img.width = pp->w;
        img.height = pp->h;
        img.mipmaps = 1;
        img.format = GFX_PIXEL_FORMAT_R8G8B8A8;
        if (pp->has_tex) gfx_unload_texture(pp->tex);
        pp->tex = gfx_load_texture_from_image(img);
        free(px_data);
        pp->has_tex = true;
        pp->tex_stale = false;
        pp->tex_theme = theme;
        pp->tex_epoch = epoch;
    }
    gfx_draw_rectangle((int)px, (int)py, (int)pw, (int)ph, pdf_hl("NormalBg"));
    const GfxColor dim = pdf_hl("Comment");
    char msg[64];
    if (!pp->has_tex) {
        snprintf(msg, sizeof msg, "Rendering page %d...", page + 1);
        gfx_draw_text_ex(g_font, msg, (GfxVector2){px + 8.0f, py + 8.0f}, g_font_size, 0, dim);
        return;
    }
    // Fit the column's width (a rotated page can come out wider), then
    // scroll so the match is in the middle.
    const float fit = pdf_minf(1.0f, pw / (float)pp->w);
    const float dw = (float)pp->w * fit, dh = (float)pp->h * fit;
    if (pp->page == page && (pp->rects_page != page || pp->rects_scale != pp->scale ||
                             !sv_eq(str_view(&pp->rects_query), str_view(&bs->find_query)))) {
        array_free(&pp->rects);
        pdf_file_match_rects_for_page(bs->doc->file, page, pp->scale, bs->find_matches.items, bs->find_matches.len,
                                      &pp->rects);
        pp->rects_page = page;
        pp->rects_scale = pp->scale;
        str_set(&pp->rects_query, str_view(&bs->find_query));
    }
    const PdfTextHighlight *rects = pp->page == page ? pp->rects.items : NULL;
    const size_t nrects = pp->page == page ? pp->rects.len : 0;
    float scroll = 0.0f;
    for (size_t i = 0; i < nrects; i++) {
        const PdfTextHighlight *r = &rects[i];
        if (r->match_index != idx) continue;
        scroll = pdf_clampf((r->y0 + r->y1) / 2.0f * fit - ph / 2.0f, 0.0f, pdf_maxf(0.0f, dh - ph));
        break;
    }
    const float ox = px + (pw - dw) / 2.0f, oy = py - scroll;
    gfx_draw_texture_pro(pp->tex, (GfxRectangle){0, 0, (float)pp->w, (float)pp->h}, (GfxRectangle){ox, oy, dw, dh},
                         (GfxVector2){0, 0}, 0.0f, (GfxColor){255, 255, 255, 255});
    const GfxColor mc = pdf_hl("IncSearch");
    for (size_t i = 0; i < nrects; i++) {
        const PdfTextHighlight *r = &rects[i];
        const bool cur = r->match_index == idx;
        const GfxRectangle box = {ox + r->x0 * fit - 1.0f, oy + r->y0 * fit - 1.0f, (r->x1 - r->x0) * fit + 2.0f,
                                  (r->y1 - r->y0) * fit + 2.0f};
        gfx_draw_rectangle_rec(box, (GfxColor){mc.r, mc.g, mc.b, (unsigned char)(cur ? 120 : 60)});
        if (cur) gfx_draw_rectangle_lines_ex(box, 2.0f, (GfxColor){mc.r, mc.g, mc.b, 255});
    }
    snprintf(msg, sizeof msg, "Page %d%s", page + 1, pp->page == page ? "" : "  (rendering...)");
    const float lw = gfx_measure_text_ex(g_font, msg, g_font_size, 0).x;
    gfx_draw_rectangle((int)(px + pw - lw - 12.0f), (int)py, (int)(lw + 12.0f), (int)(g_font_size + 6.0f),
                       pdf_hl("NormalBg"));
    gfx_draw_text_ex(g_font, msg, (GfxVector2){px + pw - lw - 6.0f, py + 3.0f}, g_font_size, 0, dim);
}
