#include "ui_pane_internal.h"
#include "ui_html_internal.h"
#include "url_util.h"
#include "base/fs.h"

static HtmlLayoutCtx page_context(const HtmlSession *hs, float w, float h, float pad) {
    HtmlLayoutCtx ctx = HTML_LAYOUT_CTX_INIT;
    ctx.layout_width = fmaxf(50, w - 2 * pad);
    ctx.base_font_size = g_font_size * hs->zoom;
    ctx.default_color = ResolveHlGroup(SV_LIT("Normal"));
    ctx.base_dir = url_is_http(str_view(&hs->origin)) ? str_view(&hs->origin) : path_dirname(str_view(&hs->source));
    ctx.zoom = hs->zoom;
    if (hs->css_px_images) ctx.image_scale = ctx.base_font_size / 16;
    ctx.viewport_w = fmaxf(50, w);
    ctx.viewport_h = h;
    return ctx;
}

static DomNode *hit_box(const HtmlLayout *layout, float x, float y) {
    for (size_t i = 0; i < layout->boxes.len; i++) {
        const HtmlHitBox *b = &layout->boxes.items[i];
        if (x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h) return b->node;
    }
    return NULL;
}

static DomNode *hover_target(const HtmlLayout *layout, float x, float y, float pad, float scroll) {
    for (size_t i = layout->fixed_layers.len; i > 0; i--) {
        HtmlFixedLayer *f = layout->fixed_layers.items[i - 1];
        if (!f->content || x < f->x || x >= f->x + f->w || y < f->y || y >= f->y + f->h) continue;
        DomNode *hit = hit_box(f->content, x - f->x, y - f->y + (f->node ? f->node->fixed_scroll_y : 0));
        return hit ? hit : f->node;
    }
    return hit_box(layout, x - pad, y + scroll);
}

static void paint_panel(const Pane *pane, const HtmlLayoutCtx *ctx, HtmlFixedLayer *f, float x, float y, float w,
                        float h, bool theme) {
    float fx = x + f->x, fy = y + f->y, cx = fmaxf(fx, x), cy = fmaxf(fy, y);
    float cw = fminf(fx + f->w, x + w) - cx, ch = fminf(fy + f->h, y + h) - cy;
    if (!f->content || cw <= 0 || ch <= 0) return;
    float max_scroll = fmaxf(0, f->content_h - f->h), scroll = 0;
    if (f->node) {
        scroll = f->node->fixed_scroll_y = fminf(max_scroll, fmaxf(0, f->node->fixed_scroll_y));
        ed_add_html_fixed_panel(&g_editor, pane->buffer_id, f->node, cx, cy, cw, ch, max_scroll);
    }
    // Occluded links must not receive clicks through a floating panel.
    size_t kept = 0;
    for (size_t i = 0; i < g_html_click_rects.len; i++) {
        HtmlClickRect r = g_html_click_rects.items[i];
        if (r.pane_id == pane->id && r.rect.x < cx + cw && r.rect.x + r.rect.width > cx && r.rect.y < cy + ch &&
            r.rect.y + r.rect.height > cy)
            str_free(&r.link_href);
        else
            g_html_click_rects.items[kept++] = r;
    }
    g_html_click_rects.len = kept;
    if (f->shadow_blur > 0) {
        gfx_begin_scissor_mode((int)(x), (int)(y), (int)(w), (int)(h));
        DrawHtmlShadow(fx, fy, f->w, f->h, f->radius, f->shadow_blur, f->shadow);
        gfx_end_scissor_mode();
    }
    gfx_begin_scissor_mode((int)(cx), (int)(cy), (int)(cw), (int)(ch));
    if (f->has_bg) {
        GfxColor bg = theme && f->bg.a == 255 ? ResolveHlGroup(SV_LIT("NormalBg")) : f->bg;
        if (f->radius > 0)
            gfx_draw_rectangle_rounded((GfxRectangle){fx, fy, f->w, f->h}, HtmlRoundness(f->radius, f->w, f->h), 8, bg);
        else
            gfx_draw_rectangle((int)(cx), (int)(cy), (int)(cw), (int)(ch), bg);
    }
    PaintHtmlLayout(f->content, ctx, fx, 0, fy - scroll, cy, ch, theme, pane->id, pane->buffer_id, true);
    if (f->node && html_tag(f->node, "button"))
        array_push(&g_html_click_rects, ((HtmlClickRect){pane->id, pane->buffer_id, {cx, cy, cw, ch}, f->node, {0}}));
    gfx_end_scissor_mode();
}

void DrawHtmlPaneContent(const PaneFrame *pf, float y, float h) {
    const Pane *pane = pf->pane;
    int id = pane->buffer_id;
    const HtmlSession *hs = pf->html_sess;
    float x = pf->x, w = pf->w, pad = 12;
    if (hs->chrome) {
        float bar = DrawHtmlOmnibar(pane, hs, x, y, w, pf->is_active);
        y += bar;
        h = fmaxf(0, h - bar);
    }
    ed_resize_html_viewport(&g_editor, id, (int)w, (int)h);
    HtmlLayoutCtx ctx = page_context(hs, w, h, pad);
    ed_advance_html_media(&g_editor, id, (double)gfx_get_frame_time());
    ed_pump_html_scripts(&g_editor, id);
    ed_sync_html_viewport_state(&g_editor, id, hs->scroll_y, ctx.viewport_w, ctx.viewport_h);
    GfxColor bg = ResolveHlGroup(SV_LIT("NormalBg"));
    bool dark = 0.299 * bg.r + 0.587 * bg.g + 0.114 * bg.b < 128;
    float scale = ctx.base_font_size / 16;
    ed_restyle_html_for_viewport(&g_editor, id, ctx.viewport_w / scale, h / scale, dark);
    HtmlLayout layout = LayoutHtmlDoc(&hs->doc, &ctx);
    GfxVector2 mouse = gfx_get_mouse_position();
    DomNode *hovered = NULL;
    if (mouse.x >= x && mouse.x < x + w && mouse.y >= y && mouse.y < y + h)
        hovered = hover_target(&layout, mouse.x - x, mouse.y - y, pad, hs->scroll_y);
    if (ed_hover_html_node(&g_editor, id, hovered)) {
        HtmlLayoutFree(&layout);
        layout = LayoutHtmlDoc(&hs->doc, &ctx);
    }
    float maximum = fmaxf(0, layout.total_height - h);
    ed_advance_html_scroll_animation(&g_editor, id, maximum, gfx_get_frame_time());
    ed_clamp_html_scroll(&g_editor, id, maximum);
    bool want = ed_take_html_lines_request(&g_editor, id);
    if (want || ed_html_lines_stale(&g_editor, id, layout.total_height)) {
        HtmlTextLineList lines = HtmlLayoutTextLines(&layout);
        editor_html_set_lines(&g_editor, id, &lines, layout.total_height, want);
    }
    gfx_begin_scissor_mode((int)(x), (int)(y), (int)(w), (int)(h));
    gfx_draw_rectangle((int)(x), (int)(y), (int)(w), (int)(h), bg);
    float top = y - hs->scroll_y;
    PaintHtmlLayout(&layout, &ctx, x, pad, top, y, h, hs->theme_colors, pane->id, id, true);
    DrawHtmlMatches(&hs->search_matches, hs->search_current, x + pad, top, y, y + h);
    gfx_end_scissor_mode();
    ed_clear_html_fixed_panels(&g_editor, id);
    for (size_t i = 0; i < layout.fixed_layers.len; i++)
        paint_panel(pane, &ctx, layout.fixed_layers.items[i], x, y, w, h, hs->theme_colors);
    HtmlLayoutFree(&layout);
    DrawPaneBorder(x, pf->y, w, pf->h, pf->is_active);
}

typedef struct SavedBox {
    DomNode *node;
    float x, y, w, h, tx;
    bool initialized;
} SavedBox;
typedef ARRAY(SavedBox) SavedBoxes;
static void save_boxes(DomNode *n, SavedBoxes *saved) {
    if (!n) return;
    array_push(saved, ((SavedBox){n, n->layout_x, n->layout_y, n->layout_w, n->layout_h, n->anim_translate_x,
                                  n->anim_translate_init}));
    for (size_t i = 0; i < n->children.len; i++)
        save_boxes(n->children.items[i], saved);
    save_boxes(n->shadow_root, saved);
}

void DrawHtmlPickerPreview(const PickerDocPreview *dp, float x, float y, float w, float h) {
    const HtmlSession *hs = ed_get_html(&g_editor, dp->buffer_id);
    if (!hs || !hs->doc.root) return;
    HtmlLayoutCtx ctx = page_context(hs, w, h, 8);
    // The preview has different dimensions. Keep the live page's DOM geometry.
    SavedBoxes saved = {0};
    save_boxes(hs->doc.root, &saved);
    HtmlLayout layout = LayoutHtmlDoc(&hs->doc, &ctx);
    for (size_t i = 0; i < saved.len; i++) {
        SavedBox b = saved.items[i];
        b.node->layout_x = b.x;
        b.node->layout_y = b.y;
        b.node->layout_w = b.w;
        b.node->layout_h = b.h;
        b.node->anim_translate_x = b.tx;
        b.node->anim_translate_init = b.initialized;
    }
    array_free(&saved);
    HtmlTextLineList lines = HtmlLayoutTextLines(&layout);
    HtmlMatchList matches = {0};
    editor_html_find_matches(lines.items, lines.len, str_view(&hs->find_query), 0, &matches);
    html_text_line_list_free(&lines);
    int cur = dp->index < (int)matches.len ? dp->index : (int)matches.len - 1;
    float scroll = 0;
    if (cur >= 0 && matches.items[cur].rects.len) {
        HtmlMatchRect r = matches.items[cur].rects.items[0];
        scroll = fminf(fmaxf(0, r.y + r.h / 2 - h / 2), fmaxf(0, layout.total_height - h));
    }
    gfx_draw_rectangle((int)(x), (int)(y), (int)(w), (int)(h), ResolveHlGroup(SV_LIT("NormalBg")));
    PaintHtmlLayout(&layout, &ctx, x, 8, y - scroll, y, h, hs->theme_colors, -1, -1, false);
    DrawHtmlMatches(&matches, cur, x + 8, y - scroll, y, y + h);
    html_match_list_free(&matches);
    HtmlLayoutFree(&layout);
}
void ui_html_draw_picker_preview(float x, float y, float w, float h) {
    DrawHtmlPickerPreview(ed_get_picker_doc_preview(&g_editor), x, y, w, h);
}
