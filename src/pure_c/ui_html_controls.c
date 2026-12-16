#include "ui_html_internal.h"
#include "editor_helpers.h"
#include "url_util.h"
#include "base/fs.h"

void NavigateHtmlLink(int id, StrView href) {
    if (!href.len || href.ptr[0] == '#' || ed_mail_follow_link(&g_editor, id, href)) return;
    bool mail = sv_starts_with(href, SV_LIT("mailto:"));
    const HtmlSession *hs = ed_get_html(&g_editor, id);
    Str target;
    if (!mail && hs && url_is_http(str_view(&hs->origin)))
        target = url_resolve(str_view(&hs->origin), href);
    else if (!mail && hs && !url_is_http(href) && href.ptr[0] != '/')
        target = path_join(path_dirname(str_view(&hs->source)), href);
    else
        target = str_from(href);
    Str quoted = edh_lua_quote(str_view(&target));
    Str command = str_printf("lua mep.%s(%s)", mail ? "open_url" : "browse_open_in_pane", str_cstr(&quoted));
    ed_run_command(&g_editor, str_view(&command));
    str_free(&command);
    str_free(&quoted);
    str_free(&target);
}

void DispatchHtmlLinkClicks(void) {
    if (!gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) return;
    EditorMode mode = ed_current_mode(&g_editor);
    if (IsModalOverlayMode(mode) && mode != EDITOR_MODE_SIDEBAR) return;
    GfxVector2 mouse = gfx_get_mouse_position();
    const HtmlClickRect *hit = NULL;
    for (size_t i = 0; i < g_html_click_rects.len; i++) {
        const HtmlClickRect *r = &g_html_click_rects.items[i];
        if (PointInRect(mouse, &r->rect) &&
            (!hit || r->rect.width * r->rect.height <= hit->rect.width * hit->rect.height))
            hit = r;
    }
    if (hit) {
        // A click handler can navigate and invalidate both the node and the rectangle.
        int id = hit->buffer_id;
        DomNode *node = hit->node;
        Str href = str_from(str_view(&hit->link_href));
        ed_focus_pane_by_id(&g_editor, hit->pane_id);
        if (ed_click_html_node(&g_editor, id, node)) NavigateHtmlLink(id, str_view(&href));
        str_free(&href);
        return;
    }
    for (size_t i = 0; i < g_link_hint_rects.len; i++) {
        const LinkHintRect *r = &g_link_hint_rects.items[i];
        if (r->is_pdf || !PointInRect(mouse, &r->rect)) continue;
        ed_focus_pane_by_id(&g_editor, r->pane_id);
        NavigateHtmlLink(r->buffer_id, str_view(&r->uri));
        return;
    }
}

typedef struct BarAction {
    int pane, id, button;
} BarAction;
static void bar_click(void *data) {
    BarAction a = *(BarAction *)data;
    ed_focus_pane_by_id(&g_editor, a.pane);
    if (a.button < 2)
        ed_navigate_html_history(&g_editor, a.id, a.button ? 1 : -1);
    else if (a.button == 2)
        ed_run_command(&g_editor, SV_LIT("MepBrowseReload"));
    else
        ed_begin_html_omnibar_edit(&g_editor, a.id);
}
static void bar_target(GfxRectangle rect, const Pane *pane, int button) {
    BarAction a = {pane->id, pane->buffer_id, button};
    RegisterClickRegion(rect, ui_action_with_data(bar_click, &a, sizeof a));
}
float DrawHtmlOmnibar(const Pane *pane, const HtmlSession *hs, float x, float y, float w, bool active) {
    float size = MenuFontSize(), h = (float)LineHeight() + 8, bw = size + 10, cx = x + 6, ty = y + (h - size) / 2;
    GfxColor normal = ResolveHlGroup(SV_LIT("Normal")), comment = ResolveHlGroup(SV_LIT("Comment"));
    GfxColor border = ResolveHlGroup(SV_LIT("Border")), accent = ResolveHlGroup(SV_LIT("Accent"));
    gfx_draw_rectangle((int)(x), (int)(y), (int)(w), (int)(h), ResolveHlGroup(SV_LIT("MenuBar")));
    gfx_draw_rectangle((int)(x), (int)(y + h - 1), (int)(w), (int)(1), border);
    const char *buttons[] = {"<", ">", "R"};
    bool enabled[] = {hs->history_index > 0, hs->history_index + 1 < hs->history.len, true};
    for (int i = 0; i < 3; i++, cx += bw + 2) {
        StrView label = sv_from_cstr(buttons[i]);
        DrawUiText(label, (GfxVector2){cx + (bw - MeasureUiText(label, size)) / 2, ty}, size,
                   enabled[i] ? normal : comment, false);
        if (enabled[i]) bar_target((GfxRectangle){cx, y + 3, bw, h - 7}, pane, i);
    }
    GfxRectangle field = {cx + 4, y + 3, fmaxf(40, x + w - cx - 10), h - 7};
    gfx_draw_rectangle_rec(field, ResolveHlGroup(SV_LIT("NormalBg")));
    gfx_draw_rectangle_lines_ex(field, 1, hs->omnibar_active ? accent : border);
    float left = field.x + 6, width = field.width - 12;
    gfx_begin_scissor_mode((int)(field.x + 1), (int)(field.y), (int)(field.width - 2), (int)(field.height));
    if (hs->omnibar_active) {
        StrView text = str_view(&hs->omnibar_text);
        float caret = MeasureUiText(sv_sub(text, 0, hs->omnibar_cursor), size), shift = fmaxf(0, caret - width + 4);
        if (hs->omnibar_select_all && text.len)
            gfx_draw_rectangle((int)(left - 2), (int)(field.y + 2),
                               (int)(fminf(width + 4, MeasureUiText(text, size) + 4)), (int)(field.height - 4),
                               ResolveHlGroup(SV_LIT("Visual")));
        DrawUiText(text, (GfxVector2){left - shift, ty}, size, normal, false);
        if (active && fmod(gfx_get_time(), 1) < 0.6)
            gfx_draw_rectangle((int)(left - shift + caret), (int)(field.y + 3), (int)(2), (int)(field.height - 6),
                               accent);
    } else {
        StrView title = str_view(&hs->doc.title);
        if (title.len) {
            float tw = fminf(width * 0.45f, MeasureUiText(title, size));
            DrawUiText(title, (GfxVector2){left + width - tw, ty}, size, comment, false);
            gfx_end_scissor_mode();
            gfx_begin_scissor_mode((int)(field.x + 1), (int)(field.y), (int)(fmaxf(10, field.width - 18 - tw)),
                                   (int)(field.height));
        }
        DrawUiText(str_view(&hs->origin), (GfxVector2){left, ty}, size, normal, false);
    }
    gfx_end_scissor_mode();
    bar_target(field, pane, 3);
    return h;
}
