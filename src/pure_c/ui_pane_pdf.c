#include "ui_pane_internal.h"
#include "lua_env.h"
#include <ctype.h>
#include <stdlib.h>

typedef struct {
    int idx;
    GfxVector2 pos;
    float w, h;
    const PdfPageRaster *raster;
} DrawnPdfPage;
typedef struct {
    const PaneFrame *pf;
    float top, height;
    GfxVector2 mouse;
    const PdfAnnotOverlay *hover;
    StrView popup;
    float popup_x, popup_y;
    ARRAY(DrawnPdfPage) pages;
} PdfDraw;

static unsigned char to255(float f) {
    return (unsigned char)(fminf(1, fmaxf(0, f)) * 255 + 0.5f);
}
static float note_top(float y, float lo, float hi) {
    return fminf(hi, fmaxf(lo, y));
}

static StrList wrap_pdf_words(const char *text, float size, float width, bool styled) {
    StrList result = {0};
    Str line = {0};
    const char *p = text;
    while (*p) {
        while (isspace((unsigned char)*p))
            ++p;
        if (!*p) break;
        const char *start = p;
        while (*p && !isspace((unsigned char)*p))
            ++p;
        StrView word = {start, (size_t)(p - start)};
        size_t prev = line.len;
        if (prev) str_append(&line, SV_LIT(" "));
        str_append(&line, word);
        float measured =
            styled ? MeasureUiText(str_view(&line), size) : gfx_measure_text_ex(g_font, str_cstr(&line), size, 0).x;
        if (prev && measured > width) {
            str_truncate(&line, prev);
            strlist_push(&result, str_view(&line));
            str_set(&line, word);
        }
    }
    if (line.len) strlist_push(&result, str_view(&line));
    str_free(&line);
    return result;
}

static void emit_note(PdfDraw *ctx, float page_right, const PdfAnnotOverlay *note, float mx, float my) {
    const float font_size = ctx->pf->font_size, x = ctx->pf->x, w = ctx->pf->w;
    const float content_y = ctx->top, content_h = ctx->height;
    const GfxVector2 annot_mouse = ctx->mouse;
    const PdfAnnotOverlay ad = *note;
    const float ms = fmaxf(14.0f, font_size + 4.0f);
    GfxColor outline = {to255(ad.r * 0.6f), to255(ad.g * 0.6f), to255(ad.b * 0.6f), 230};
    GfxColor marker = {to255(ad.r), to255(ad.g), to255(ad.b), 235};
    GfxColor conn_line = {to255(ad.r), to255(ad.g), to255(ad.b), 90};
    gfx_draw_rectangle((int)(mx), (int)(my), (int)(ms), (int)(ms), marker);
    gfx_draw_rectangle_lines((int)(mx), (int)(my), (int)(ms), (int)(ms), outline);
    if (annot_mouse.x >= mx && annot_mouse.x <= mx + ms && annot_mouse.y >= my && annot_mouse.y <= my + ms) {
        ctx->hover = note;
        if (ad.contents.len) {

            ctx->popup_x = mx + ms + 4;
            ctx->popup_y = my;
            ctx->popup = str_view(&ad.contents);
        }
    }
    float avail = (x + w) - page_right - 12.0f;
    if (ad.contents.len && avail >= 130.0f) {
        const float nfs = fmaxf(13.0f, font_size), npad = 6.0f, nlh = nfs + 3.0f;
        float boxw = fminf(avail, fmaxf(240.0f, font_size * 16.0f));
        bool drew_math = false;

        if (strchr(str_cstr(&ad.contents), '$')) {
            Str key = str_printf("pdfnote:%llu", (unsigned long long)sv_hash(str_view(&ad.contents)));
            if (!ed_pdf_note_latex_requested(&g_editor, str_view(&key))) {
                lua_env_call_global_2_strings(g_editor.lua_, "mep_pdf_note_latex", str_view(&key),
                                              str_view(&ad.contents));
                ed_set_pdf_note_latex_png(&g_editor, str_view(&key), SV_LIT(""));
            }
            Str png = ed_pdf_note_latex_png(&g_editor, str_view(&key));
            const GfxTexture2D *mt = png.len ? GetOrLoadOrgLatexTexture(str_view(&png)) : NULL;
            str_free(&png);
            str_free(&key);
            if (mt && mt->width > 0) {
                float scale = fminf((boxw - 2 * npad) / (float)(mt->width), 1.5f);
                float bw = (float)(mt->width) * scale + 2 * npad;
                float bh = (float)(mt->height) * scale + 2 * npad;
                float bx = page_right + 10.0f;
                float by = note_top(my - nlh, content_y, content_y + content_h - bh);
                gfx_draw_line_ex((GfxVector2){mx + ms, my + ms / 2}, (GfxVector2){bx, by + npad}, 1.5f, conn_line);
                gfx_draw_rectangle((int)(bx), (int)(by), (int)(bw), (int)(bh), ResolveHlGroup(SV_LIT("FloatBg")));
                gfx_draw_rectangle_lines((int)(bx), (int)(by), (int)(bw), (int)(bh), outline);
                gfx_draw_texture_ex(*mt, (GfxVector2){bx + npad, by + npad}, 0.0f, scale, (GfxColor)GFX_WHITE_INIT);
                drew_math = true;
            }
        }
        if (!drew_math) {

            StrList lines = wrap_pdf_words(str_cstr(&ad.contents), nfs, boxw - 2 * npad, false);
            if (!lines.len) strlist_push(&lines, str_view(&ad.contents));
            size_t shown = lines.len > 8 ? 8 : lines.len;
            if (lines.len > shown) str_append(&lines.items[shown - 1], SV_LIT(" ..."));
            float boxh = (float)(shown)*nlh + 2 * npad;
            float boxx = page_right + 10.0f;
            float boxy = note_top(my - nlh, content_y, content_y + content_h - boxh);
            gfx_draw_line_ex((GfxVector2){mx + ms, my + ms / 2}, (GfxVector2){boxx, boxy + npad}, 1.5f, conn_line);
            GfxColor notebg = {to255(ad.r * 0.4f + 0.6f), to255(ad.g * 0.4f + 0.6f), to255(ad.b * 0.4f + 0.6f), 240};
            gfx_draw_rectangle((int)(boxx), (int)(boxy), (int)(boxw), (int)(boxh), notebg);
            gfx_draw_rectangle_lines((int)(boxx), (int)(boxy), (int)(boxw), (int)(boxh), outline);
            GfxColor txt = {40, 40, 40, 255};
            for (size_t li = 0; li < shown; ++li) {
                gfx_draw_text_ex(g_font, str_cstr(&lines.items[li]),
                                 (GfxVector2){boxx + npad, boxy + npad + (float)(li)*nlh}, nfs, 0, txt);
            }

            strlist_free(&lines);
        }
    }
}

static float page_height(const PdfSession *s, int idx) {
    return (float)(pdf_file_page_height_pt(s->doc->file, idx) * (double)s->rendered_scale * (double)s->zoom);
}

// Keep the page stack stable even while a raster is still being produced.
static float draw_page(PdfDraw *ctx, int idx, float top_y) {
    const PdfSession *pdf_sess = ctx->pf->pdf_sess;
    const Pane *pane = ctx->pf->pane;
    float x = ctx->pf->x, font_size = ctx->pf->font_size, content_y = ctx->top, content_h = ctx->height;
    GfxVector2 annot_mouse = ctx->mouse;
    float page_h = page_height(pdf_sess, idx);
    const PdfPageRaster *pr = NULL;
    for (size_t i = 0; i < pdf_sess->rasters.len; ++i)
        if (pdf_sess->rasters.items[i].page == idx) {
            pr = &pdf_sess->rasters.items[i];
            break;
        }
    if (!pr || pr->w <= 0 || pr->h <= 0) return page_h;
    GfxColor match_c = ResolveHlGroup(SV_LIT("IncSearch"));
    GfxColor match_other = (GfxColor){match_c.r, match_c.g, match_c.b, 70};
    GfxColor match_cur = (GfxColor){match_c.r, match_c.g, match_c.b, 120};
    GfxColor pdf_sel_c = ResolveHlGroup(SV_LIT("Visual"));
    pdf_sel_c.a = 110;
    GfxTexture2D tex = GetOrUpdatePdfPageTexture(pane->id, idx, pr, pdf_sess->theme_colors);
    GfxVector2 pos = {x - (float)(pdf_sess->pan_x), top_y};
    gfx_draw_texture_ex(tex, pos, 0.0f, pdf_sess->zoom, (GfxColor)GFX_WHITE_INIT);

    array_push(&ctx->pages,
               ((DrawnPdfPage){idx, pos, (float)pr->w * pdf_sess->zoom, (float)pr->h * pdf_sess->zoom, pr}));
    const PdfQuadList *page_quads = NULL;
    if (pdf_sess->sel_quads_pages.len) {
        for (size_t i = 0; i < pdf_sess->sel_quads_pages.len; ++i) {
            const PdfPageQuads *page = &pdf_sess->sel_quads_pages.items[i];
            if (page->page == idx) {
                page_quads = &page->quads;
                break;
            }
        }
    } else if (idx == pdf_sess->sel_page)
        page_quads = &pdf_sess->sel_quads;
    if (page_quads && page_quads->len) {
        PdfAnnotRectList rects = {0};
        pdf_file_quads_to_device_rects(pdf_sess->doc->file, idx, pdf_sess->rendered_scale, page_quads->items,
                                       page_quads->len, &rects);
        for (size_t j = 0; j < rects.len; ++j) {
            PdfAnnotRect sr = rects.items[j];
            gfx_draw_rectangle((int)(pos.x + sr.x0 * pdf_sess->zoom), (int)(pos.y + sr.y0 * pdf_sess->zoom),
                               (int)((sr.x1 - sr.x0) * pdf_sess->zoom), (int)((sr.y1 - sr.y0) * pdf_sess->zoom),
                               pdf_sel_c);
        }
        free(rects.items);
    }
    if (ed_current_mode(&g_editor) == EDITOR_MODE_PDF_ANNOTATE && idx == pdf_sess->caret_page &&
        pdf_sess->caret_glyph >= 0 && pdf_sess->caret_glyph < (int)(pdf_sess->caret_glyphs.len) && pdf_sess->doc) {
        const PdfGlyphBox cg = pdf_sess->caret_glyphs.items[(size_t)(pdf_sess->caret_glyph)];
        PdfQuad cq;
        cq.x1 = cg.left;
        cq.y1 = cg.top;
        cq.x2 = cg.right;
        cq.y2 = cg.top;
        cq.x3 = cg.left;
        cq.y3 = cg.bottom;
        cq.x4 = cg.right;
        cq.y4 = cg.bottom;

        PdfAnnotRectList cdr = {0};
        pdf_file_quads_to_device_rects(pdf_sess->doc->file, idx, pdf_sess->rendered_scale, &cq, 1, &cdr);
        if (cdr.len) {
            int cx0 = (int)(pos.x + cdr.items[0].x0 * pdf_sess->zoom);
            int cy0 = (int)(pos.y + cdr.items[0].y0 * pdf_sess->zoom);
            int chh = (int)((cdr.items[0].y1 - cdr.items[0].y0) * pdf_sess->zoom);
            GfxColor paper = pdf_sess->theme_colors ? ResolveHlGroup(SV_LIT("NormalBg")) : (GfxColor)GFX_WHITE_INIT;
            float paper_lum = 0.299f * paper.r + 0.587f * paper.g + 0.114f * paper.b;
            GfxColor caret_c = paper_lum > 127.5f ? (GfxColor){0, 0, 0, 255} : ResolveHlGroup(SV_LIT("Cursor"));
            gfx_draw_rectangle(cx0, cy0, (int)fmaxf(2.0f, font_size * 0.12f), chh, caret_c);
        }
        free(cdr.items);
    }
    for (size_t hr_i = 0; hr_i < pr->highlights.len; ++hr_i) {
        const PdfTextHighlight hr = pr->highlights.items[hr_i];
        bool current = hr.match_index == pdf_sess->search_current;
        const GfxRectangle box = {pos.x + hr.x0 * pdf_sess->zoom - 1.0f, pos.y + hr.y0 * pdf_sess->zoom - 1.0f,
                                  (hr.x1 - hr.x0) * pdf_sess->zoom + 2.0f, (hr.y1 - hr.y0) * pdf_sess->zoom + 2.0f};
        gfx_draw_rectangle_rec(box, current ? match_cur : match_other);
        if (current) gfx_draw_rectangle_lines_ex(box, 2.0f, (GfxColor){match_c.r, match_c.g, match_c.b, 255});
    }
    float page_right = pos.x + (float)(pr->w) * pdf_sess->zoom;
    for (size_t ad_i = 0; ad_i < pr->annots.len; ++ad_i) {
        const PdfAnnotOverlay ad = pr->annots.items[ad_i];
        GfxColor fill = {to255(ad.r), to255(ad.g), to255(ad.b), 55};
        GfxColor outline = {to255(ad.r * 0.6f), to255(ad.g * 0.6f), to255(ad.b * 0.6f), 230};
        if (ad.kind == 0) { // highlight fill (+ note if it has a comment)
            bool hovering = false;
            for (size_t rr_i = 0; rr_i < ad.rects.len; ++rr_i) {
                const PdfAnnotRect rr = ad.rects.items[rr_i];
                float rx = pos.x + rr.x0 * pdf_sess->zoom, ry = pos.y + rr.y0 * pdf_sess->zoom;
                float rw = (rr.x1 - rr.x0) * pdf_sess->zoom, rh = (rr.y1 - rr.y0) * pdf_sess->zoom;
                gfx_draw_rectangle((int)(rx), (int)(ry), (int)(rw), (int)(rh), fill);
                if (!ad.from_file) gfx_draw_rectangle_lines((int)(rx), (int)(ry), (int)(rw), (int)(rh), outline);
                if (annot_mouse.x >= rx && annot_mouse.x <= rx + rw && annot_mouse.y >= ry && annot_mouse.y <= ry + rh)
                    hovering = true;
            }
            if (hovering) ctx->hover = &pr->annots.items[ad_i];
            if (ad.contents.len) {
                emit_note(ctx, page_right, &pr->annots.items[ad_i], pos.x + ad.bx1 * pdf_sess->zoom,
                          pos.y + ad.by0 * pdf_sess->zoom);
                if (hovering) {

                    ctx->popup_x = annot_mouse.x + 12;
                    ctx->popup_y = annot_mouse.y + 12;
                    ctx->popup = str_view(&ad.contents);
                }
            }
        } else { // /Text sticky note
            emit_note(ctx, page_right, &pr->annots.items[ad_i], pos.x + ad.bx0 * pdf_sess->zoom,
                      pos.y + ad.by0 * pdf_sess->zoom);
        }
    }
    for (size_t link_i = 0; link_i < pr->links.len; ++link_i) {
        const PdfPageLink link = pr->links.items[link_i];
        float lx0 = pos.x + link.x0 * pdf_sess->zoom, ly0 = pos.y + link.y0 * pdf_sess->zoom;
        float lx1 = pos.x + link.x1 * pdf_sess->zoom, ly1 = pos.y + link.y1 * pdf_sess->zoom;
        if (ly1 < content_y || ly0 > content_y + content_h) continue;

        array_push(&g_link_hint_rects, ((LinkHintRect){pane->id,
                                                       pane->buffer_id,
                                                       {lx0, ly0, lx1 - lx0, ly1 - ly0},
                                                       true,
                                                       link.target_page,
                                                       str_from(str_view(&link.uri))}));
    }
    return page_h;
}

static void update_selection(PdfDraw *ctx) {
    const Pane *pane = ctx->pf->pane;
    const float x = ctx->pf->x, w = ctx->pf->w, content_y = ctx->top, content_h = ctx->height;
    PdfSession *sel = ed_get_pdf_mutable(&g_editor, pane->id);
    if (sel) {
        editor_pdf_annot_target_free(&sel->hover_annot);
        editor_pdf_annot_target_init(&sel->hover_annot);
        if (ctx->hover) {
            const PdfAnnotOverlay ad = *ctx->hover;
            sel->hover_annot.valid = true;
            sel->hover_annot.page = ad.page;
            sel->hover_annot.from_file = ad.from_file;
            sel->hover_annot.pending_index = ad.pending_index;
            sel->hover_annot.src_obj = ad.src_obj;
            sel->hover_annot.src_gen = ad.src_gen;
            sel->hover_annot.kind = ad.kind;
            str_set(&sel->hover_annot.contents, str_view(&ad.contents));
        }
    }
    GfxVector2 annot_mouse = ctx->mouse;
    GfxVector2 mp = annot_mouse;
    bool in_pane = mp.x >= x && mp.x <= x + w && mp.y >= content_y && mp.y <= content_y + content_h;
    int over = -1;
    GfxVector2 opos = {0};
    for (size_t dp_i = 0; dp_i < ctx->pages.len; ++dp_i) {
        const DrawnPdfPage dp = ctx->pages.items[dp_i];
        if (mp.x >= dp.pos.x && mp.x <= dp.pos.x + dp.w && mp.y >= dp.pos.y && mp.y <= dp.pos.y + dp.h) {
            over = dp.idx;
            opos = dp.pos;
            break;
        }
    }
    if (sel && in_pane && over >= 0 && sel->zoom > 0) {
        double ddx = (double)((mp.x - opos.x) / sel->zoom);
        double ddy = (double)((mp.y - opos.y) / sel->zoom);
        if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) {
            sel->selecting = true;
            sel->sel_page = over;
            sel->sel_anchor_dx = ddx;
            sel->sel_anchor_dy = ddy;
            sel->sel_head_dx = ddx;
            sel->sel_head_dy = ddy;

            sel->sel_quads.len = 0;
            editor_pdf_page_quads_clear(&sel->sel_quads_pages);
            if (ed_current_mode(&g_editor) == EDITOR_MODE_PDF_ANNOTATE)
                ed_pdf_caret_place_at_device(&g_editor, pane->id, over, ddx, ddy);
        } else if (sel->selecting && gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT) && sel->sel_page == over &&
                   sel->doc) {
            sel->sel_head_dx = ddx;
            sel->sel_head_dy = ddy;

            sel->sel_quads.len = 0;
            pdf_file_selection_quads(sel->doc->file, over, sel->rendered_scale, sel->sel_anchor_dx, sel->sel_anchor_dy,
                                     ddx, ddy, &sel->sel_quads);
        }
    }
    if (sel && gfx_is_mouse_button_released(GFX_MOUSE_BUTTON_LEFT)) sel->selecting = false;
}

void DrawPdfContent(const PaneFrame *pf, float content_y, float content_h) {
    const Pane *pane = pf->pane;
    float x = pf->x;
    float y = pf->y;
    float w = pf->w;
    float h = pf->h;
    bool is_active = pf->is_active;
    float font_size = pf->font_size;
    const PdfSession *pdf_sess = pf->pdf_sess;
    ed_resize_pdf_viewport(&g_editor, pane->id, (int)(w), (int)(content_h));
    ed_ensure_pdf_pages_rastered(&g_editor, pane->id);
    PrunePdfPageTextures(pane->id, pdf_sess);
    gfx_begin_scissor_mode((int)(x), (int)(content_y), (int)(w), (int)(content_h));
    float anchor_y = content_y - pdf_sess->scroll_y;

    PdfDraw state = {.pf = pf, .top = content_y, .height = content_h, .mouse = gfx_get_mouse_position()};
    PdfDraw *ctx = &state;
    GfxVector2 annot_mouse = ctx->mouse;
    int pdf_page_count = pdf_file_page_count(pdf_sess->doc->file);
    float anchor_h = draw_page(ctx, pdf_sess->page, anchor_y);
    if (pdf_sess->page > 0)
        draw_page(ctx, pdf_sess->page - 1,
                  anchor_y - EDITOR_PDF_PAGE_GAP_PX - page_height(pdf_sess, pdf_sess->page - 1));
    float stack_y = anchor_y + anchor_h + EDITOR_PDF_PAGE_GAP_PX;
    for (int idx = pdf_sess->page + 1; idx < pdf_page_count && stack_y < content_y + content_h; ++idx)
        stack_y += draw_page(ctx, idx, stack_y) + EDITOR_PDF_PAGE_GAP_PX;

    if (is_active) update_selection(ctx);
    if (!ctx->popup.len) {
        for (size_t dp_i = 0; dp_i < ctx->pages.len; ++dp_i) {
            const DrawnPdfPage dp = ctx->pages.items[dp_i];

            const PdfDescribedRegion *hit = NULL;
            for (size_t bi = 0; bi < dp.raster->described.len; ++bi) {
                const PdfDescribedRegion *box = &dp.raster->described.items[bi];
                const float dx0 = dp.pos.x + box->x0 * pdf_sess->zoom, dy0 = dp.pos.y + box->y0 * pdf_sess->zoom;
                const float dx1 = dp.pos.x + box->x1 * pdf_sess->zoom, dy1 = dp.pos.y + box->y1 * pdf_sess->zoom;
                if (annot_mouse.x < dx0 || annot_mouse.x > dx1 || annot_mouse.y < dy0 || annot_mouse.y > dy1) continue;
                if (!hit || (box->x1 - box->x0) * (box->y1 - box->y0) < (hit->x1 - hit->x0) * (hit->y1 - hit->y0))
                    hit = box;
            }
            if (!hit || annot_mouse.y < content_y || annot_mouse.y > content_y + content_h) continue;
            const float fs = fmaxf(14.0f, font_size), pad = 6.0f;
            const float max_w = fmaxf(120.0f, fminf((float)(w)-24.0f, fs * 34.0f));

            Str desc = str_printf("%s: %s", str_cstr(&hit->kind), str_cstr(&hit->text));
            StrList wrapped = wrap_pdf_words(str_cstr(&desc), fs, max_w, true);
            str_free(&desc);
            float bw = 0;
            for (size_t i = 0; i < wrapped.len; ++i)
                bw = fmaxf(bw, MeasureUiText(str_view(&wrapped.items[i]), fs));
            bw += pad * 2;
            const float line_h = fs + 3.0f, bh = line_h * (float)(wrapped.len) + pad * 2;
            const float bx = fmaxf((float)(x) + 2, fminf(annot_mouse.x + 12, (float)(x + w) - bw - 2));
            const float by = fmaxf((float)(y) + 2, fminf(annot_mouse.y + 14, (float)(y + h) - bh - 2));
            gfx_draw_rectangle((int)(bx), (int)(by), (int)(bw), (int)(bh), ResolveHlGroup(SV_LIT("FloatBg")));
            gfx_draw_rectangle_lines((int)(bx), (int)(by), (int)(bw), (int)(bh), ResolveHlGroup(SV_LIT("FloatBorder")));
            for (size_t li = 0; li < wrapped.len; ++li)
                DrawUiText(str_view(&wrapped.items[li]), (GfxVector2){bx + pad, by + pad + line_h * (float)(li)}, fs,
                           ResolveHlGroup(SV_LIT("Normal")), false);
            strlist_free(&wrapped);
            break;
        }
    }
    if (ctx->popup.len) {
        float fs = fmaxf(14.0f, font_size);
        float tw = DrawUiText(ctx->popup, (GfxVector2){0, 0}, fs, (GfxColor){0}, /*measure_only=*/true);
        float pad = 6.0f;
        float bw = tw + pad * 2, bh = fs + pad * 2;
        float bx = fminf(ctx->popup_x, x + w - bw - 2);
        float by = fminf(ctx->popup_y, y + h - bh - 2);
        gfx_draw_rectangle((int)(bx), (int)(by), (int)(bw), (int)(bh), ResolveHlGroup(SV_LIT("FloatBg")));
        gfx_draw_rectangle_lines((int)(bx), (int)(by), (int)(bw), (int)(bh), ResolveHlGroup(SV_LIT("FloatBorder")));
        DrawUiText(ctx->popup, (GfxVector2){bx + pad, by + pad}, fs, ResolveHlGroup(SV_LIT("Normal")), false);
    }
    {

        char label[64];
        snprintf(label, sizeof label, "%d / %d", pdf_sess->page + 1, pdf_page_count);
        StrView page_label = sv_from_cstr(label);
        float fs = fmaxf(14.0f, font_size);
        float tw = DrawUiText(page_label, (GfxVector2){0, 0}, fs, (GfxColor){0}, /*measure_only=*/true);
        float pad = 7.0f;
        float bw = tw + pad * 2, bh = fs + pad * 2;
        float bx = x + w - bw - 12.0f;
        float by = content_y + content_h - bh - 12.0f;
        gfx_draw_rectangle((int)(bx), (int)(by), (int)(bw), (int)(bh), ResolveHlGroup(SV_LIT("FloatBg")));
        gfx_draw_rectangle_lines((int)(bx), (int)(by), (int)(bw), (int)(bh), ResolveHlGroup(SV_LIT("FloatBorder")));
        DrawUiText(page_label, (GfxVector2){bx + pad, by + pad}, fs, ResolveHlGroup(SV_LIT("Normal")), false);
    }
    array_free(&ctx->pages);
    gfx_end_scissor_mode();
    DrawPaneBorder(x, y, w, h, is_active);
    return;
}
