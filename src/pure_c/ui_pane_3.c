#include "ui_pane_internal.h"

static unsigned char mix(unsigned char over, unsigned char under, float alpha) {
    return (unsigned char)lroundf((float)over * alpha + (float)under * (1.0f - alpha));
}
static int at_least_one(int n) {
    return n < 1 ? 1 : n;
}
static void focus_clicked_pane(void *ctx) {
    ed_focus_pane_by_id(&g_editor, *(int *)ctx);
}
static void call_nav_ref(void *ctx) {
    ed_call_lua_ref(&g_editor, *(int *)ctx);
}

static void draw_text_pane(const PaneFrame *pf, float content_y, float content_h) {
    TextPaneCtx tp = TEXT_PANE_CTX_INIT;
    tp.x = pf->x;
    tp.y = pf->y;
    tp.w = pf->w;
    tp.h = pf->h;
    tp.is_active = pf->is_active;
    tp.presenting = pf->presenting;
    tp.page_bg = pf->page_bg;
    tp.line_height = pf->line_height;
    tp.content_y = content_y;
    tp.content_h = content_h;
    tp.pane = pf->pane;
    tp.buf = pf->buf;
    TextPaneLayout(&tp);
    CollectOrgOverlays(&tp);
    DrawTextRows(&tp);
    DrawTextPostPasses(&tp);
    TextPaneCtxFree(&tp);
}

void DrawPane(const Pane *pane, float x, float y, float w, float h, bool is_active) {
    const bool presenting = ed_is_mepml_present_pane(&g_editor, pane->id, pane->buffer_id);
    GfxColor page_bg = ResolveHlGroup(SV_LIT("NormalBg"));
    if (presenting) {
        const OrgCardColor paper = ed_get_buffer(&g_editor, pane->buffer_id)->mepml_page_bg;
        if (paper.set && paper.hl.len) {
            const GfxColor c = ResolveHlGroup(str_view(&paper.hl));
            const float a = fminf(1, fmaxf(0, paper.alpha));
            page_bg = (GfxColor){mix(c.r, page_bg.r, a), mix(c.g, page_bg.g, a), mix(c.b, page_bg.b, a), 255};
            gfx_draw_rectangle((int)(x), (int)(y), (int)(w), (int)(h), page_bg);
        }
    }
    if (presenting) {
        const float mx = roundf(fminf(w * 0.05f, g_char_width * 6.0f));
        const float my = roundf(fminf(h * 0.04f, (float)(LineHeight())));
        const float num_size = MenuFontSize();
        const float bottom = fmaxf(my, num_size + 8.0f);
        Str num = str_printf("%d / %d", ed_mepml_present_page(&g_editor) + 1, ed_mepml_present_page_count(&g_editor));
        float num_w = MeasureUiText(str_view(&num), num_size);
        gfx_draw_text_ex(g_font, str_cstr(&num),
                         (GfxVector2){x + w - mx - num_w, y + h - bottom + (bottom - num_size) / 2}, num_size, 0,
                         ResolveHlGroup(SV_LIT("Comment")));
        str_free(&num);
        x += mx;
        w -= 2.0f * mx;
        y += my;
        h -= my + bottom;
        if (!ed_mepml_present_caret(&g_editor)) is_active = false;
    }
    int line_height = LineHeight();
    const int bar_unit = PaneHeaderHeight();
    int header_h = (presenting || !ed_is_pane_bar_visible(&g_editor)) ? 0 : bar_unit;
    float font_size = MenuFontSize();
    const Buffer *buf = ed_get_buffer(&g_editor, pane->buffer_id);
    GfxColor header_bg = is_active ? ResolveHlGroup(SV_LIT("TabActive")) : ResolveHlGroup(SV_LIT("MenuBar"));
    const EditorTerminalSession *term_sess = ed_get_terminal(&g_editor, pane->buffer_id);
    const ImageSession *img_sess = ed_get_image(&g_editor, pane->buffer_id);
    ImageEditorSession *imgedit_sess = ed_get_image_editor_mutable(&g_editor, pane->buffer_id);
    bool imgedit_active = imgedit_sess && imgedit_sess->active;
    const PdfSession *pdf_sess = ed_ensure_pdf_session(&g_editor, pane->id, pane->buffer_id);
    VideoSession *video_sess = ed_get_video_mutable(&g_editor, pane->buffer_id);
    MusicSession *music_sess = ed_get_music_mutable(&g_editor, pane->buffer_id);
    YoutubeSession *youtube_sess = ed_get_youtube_mutable(&g_editor, pane->buffer_id);
    Model3DSession *model3d_sess = ed_get_model3_d_mutable(&g_editor, pane->buffer_id);
    int sidebar_pane_id = ed_sidebar_id_for_pane_buffer(&g_editor, pane->buffer_id);
    const OfficeSession *office_sess = ed_get_office(&g_editor, pane->buffer_id);
    if (office_sess || imgedit_active) header_bg = ResolveHlGroup(SV_LIT("MenuBar"));
    const SheetSession *sheet_sess = ed_get_sheet(&g_editor, pane->buffer_id);
    const HtmlSession *html_sess = ed_get_html(&g_editor, pane->buffer_id);
    const KanbanSession *kanban_sess =
        ed_is_kanban_view_active(&g_editor, pane->buffer_id) ? ed_get_kanban_mutable(&g_editor, pane->buffer_id) : NULL;
    const GanttSession *gantt_sess =
        ed_is_gantt_view_active(&g_editor, pane->buffer_id) ? ed_get_gantt_mutable(&g_editor, pane->buffer_id) : NULL;
    const PaneFrame frame = {pane,
                             x,
                             y,
                             w,
                             h,
                             is_active,
                             presenting,
                             page_bg,
                             line_height,
                             bar_unit,
                             header_h,
                             font_size,
                             buf,
                             header_bg,
                             term_sess,
                             img_sess,
                             imgedit_sess,
                             imgedit_active,
                             pdf_sess,
                             video_sess,
                             music_sess,
                             youtube_sess,
                             model3d_sess,
                             sidebar_pane_id,
                             office_sess,
                             sheet_sess,
                             html_sess,
                             kanban_sess,
                             gantt_sess};
    DrawPaneHeader(&frame);
    float content_y = y + (float)(header_h);
    float content_h = h - (float)(header_h);
    g_wrap_cull_top = y;
    g_wrap_cull_bottom = y + h;
    if (ed_is_notebook_buffer(&g_editor, pane->buffer_id)) {
        const float nb_toolbar_h = (float)(bar_unit) + 4.0f;
        if (content_h > nb_toolbar_h + (float)(line_height)) {
            DrawNotebookToolbar(pane, x, content_y, w, nb_toolbar_h);
            content_y += nb_toolbar_h;
            content_h -= nb_toolbar_h;
        }
    }
    bool office_dropdown_open = office_sess && office_sess->doc.paragraphs.len && g_office_dropdown_open != -1;
    bool kanban_or_gantt_active = kanban_sess || gantt_sess;
    bool imgedit_popup_open = imgedit_active && (g_imgedit_dropdown_open != -1 || g_imgedit_picker_open);
    bool model3d_popup_open = model3d_sess && g_model3d_dropdown_open != -1;
    if (!office_dropdown_open && !kanban_or_gantt_active && !imgedit_popup_open && !model3d_popup_open) {
        float focus_click_x = x, focus_click_y = content_y, focus_click_w = w, focus_click_h = content_h;
        if (office_sess && office_sess->doc.paragraphs.len) {
            float office_toolbar_h = (float)(bar_unit) * 2.0f;
            focus_click_y += office_toolbar_h;
            focus_click_h = fmaxf(0.0f, focus_click_h - office_toolbar_h);
            focus_click_h = fmaxf(0.0f, focus_click_h - kOfficeFooterH);
            float left_excl = kOfficeRailW + (g_office_outline_open ? kOfficeOutlineW : 0.0f);
            float right_excl = g_office_format_open ? kOfficeFormatW : 0.0f;
            focus_click_x += left_excl;
            focus_click_w = fmaxf(0.0f, focus_click_w - left_excl - right_excl);
        }
        if (imgedit_active) {
            float top_excl = kImgEditMenubarH + kImgEditToolbarH;
            focus_click_y += top_excl;
            focus_click_h = fmaxf(0.0f, focus_click_h - top_excl);
            focus_click_x += kImgEditToolSidebarW;
            focus_click_w = fmaxf(0.0f, focus_click_w - kImgEditToolSidebarW);
            float right_excl = (focus_click_w - kImgEditSidebarW > 250.0f) ? kImgEditSidebarW : 0.0f;
            focus_click_w = fmaxf(0.0f, focus_click_w - right_excl);
        }
        if (model3d_sess) {
            focus_click_y += kModel3DMenubarH;
            focus_click_h = fmaxf(0.0f, focus_click_h - kModel3DMenubarH);
            focus_click_x += kModel3DToolSidebarW;
            focus_click_w = fmaxf(0.0f, focus_click_w - kModel3DToolSidebarW);
            float right_excl = (focus_click_w - kModel3DSidebarW > 200.0f) ? kModel3DSidebarW : 0.0f;
            focus_click_w = fmaxf(0.0f, focus_click_w - right_excl);
        }
        if (video_sess) {
            focus_click_h = fmaxf(0.0f, focus_click_h - kVideoTransportH);
        }
        if (youtube_sess) {
            focus_click_w = 0.0f;
            focus_click_h = 0.0f;
        }
        if (sidebar_pane_id != 0) {
            focus_click_w = 0.0f;
            focus_click_h = 0.0f;
        }
        if (img_sess && img_sess->doc && (img_sess->nav_prev_ref != 0 || img_sess->nav_next_ref != 0)) {
            float nav_h = (float)(line_height);
            focus_click_y += nav_h;
            focus_click_h = fmaxf(0.0f, focus_click_h - nav_h);
        }
        RegisterClickRegion((GfxRectangle){focus_click_x, focus_click_y, focus_click_w, focus_click_h},
                            ui_action_with_data(focus_clicked_pane, &pane->id, sizeof pane->id));
    }
    if (term_sess) {
        const float terminal_pad_left = g_char_width;
        const float terminal_x = x + terminal_pad_left;
        const float terminal_w = fmaxf(0.0f, w - terminal_pad_left);
        int cols = at_least_one((int)(terminal_w / g_char_width));
        int trows = at_least_one((int)(content_h / (float)(line_height)));
        ed_resize_terminal(&g_editor, pane->buffer_id, trows, cols);
        const EditorMode pane_mode = ed_current_mode(&g_editor);
        const bool browsing_snapshot = pane_mode == EDITOR_MODE_NORMAL || pane_mode == EDITOR_MODE_VISUAL ||
                                       pane_mode == EDITOR_MODE_VISUAL_LINE || pane_mode == EDITOR_MODE_VISUAL_BLOCK ||
                                       pane_mode == EDITOR_MODE_COMMAND || pane_mode == EDITOR_MODE_SEARCH_FORWARD ||
                                       pane_mode == EDITOR_MODE_SEARCH_BACKWARD;
        bool show_live_grid = !is_active || !browsing_snapshot;
        if (show_live_grid) {
            ed_set_terminal_grid_geometry(&g_editor, pane->buffer_id, terminal_x, content_y, g_char_width,
                                          (float)(line_height), cols, trows);
            if (is_active) {
                g_terminal_grid = (TerminalGridCapture){pane->buffer_id,      true, terminal_x, content_y, g_char_width,
                                                        (float)(line_height), cols, trows};
            }
            gfx_begin_scissor_mode((int)(terminal_x), (int)(content_y), (int)(terminal_w), (int)(content_h));
            DrawTerminalGrid(term_sess, terminal_x, content_y, terminal_w, content_h);
            if (header_h <= 0) {
                DrawTerminalRunTimer(pane->buffer_id, terminal_x + terminal_w - 6.0f, content_y + 2.0f,
                                     (float)(line_height) + 4.0f, terminal_x);
            }
            gfx_end_scissor_mode();
            DrawPaneBorder(x, y, w, h, is_active);
            goto done;
        }
    }
    if (kanban_sess) {
        DrawKanban(pane, x, content_y, w, content_h, is_active);
        DrawPaneBorder(x, y, w, h, is_active);
        goto done;
    }
    if (gantt_sess) {
        DrawGantt(pane, x, content_y, w, content_h, is_active);
        DrawPaneBorder(x, y, w, h, is_active);
        goto done;
    }
    if (imgedit_active) {
        DrawImageEditorPane(pane, imgedit_sess, x, content_y, w, content_h, is_active);
        DrawPaneBorder(x, y, w, h, is_active);
        goto done;
    }
    if (model3d_sess) {
        DrawModel3DPane(pane, model3d_sess, x, content_y, w, content_h, is_active);
        DrawPaneBorder(x, y, w, h, is_active);
        goto done;
    }
    PresSession *pres_sess = ed_get_pres_mutable(&g_editor, pane->buffer_id);
    if (pres_sess) {
        DrawPresPane(pane, pres_sess, x, content_y, w, content_h, is_active);
        DrawPaneBorder(x, y, w, h, is_active);
        goto done;
    }
    ViewerSession *viewer_sess = ed_get_viewer_mutable(&g_editor, pane->buffer_id);
    if (viewer_sess) {
        DrawViewerPane(pane, viewer_sess, x, content_y, w, content_h, is_active);
        DrawPaneBorder(x, y, w, h, is_active);
        goto done;
    }
    CadSession *cad_sess = ed_get_cad_mutable(&g_editor, pane->buffer_id);
    if (cad_sess) {
        DrawCadPane(pane, cad_sess, x, content_y, w, content_h, is_active);
        DrawPaneBorder(x, y, w, h, is_active);
        goto done;
    }
    CadSketchSession *sketch_sess = ed_get_cad_sketch_mutable(&g_editor, pane->buffer_id);
    if (sketch_sess) {
        DrawCadSketchPane(pane, sketch_sess, x, content_y, w, content_h, is_active);
        DrawPaneBorder(x, y, w, h, is_active);
        goto done;
    }
    ExecAppView exec_view = {0};
    if (ed_exec_app_view_of(&g_editor, pane->buffer_id, &exec_view)) {
        DrawExecAppPane(pane, &exec_view, x, content_y, w, content_h);
        exec_app_view_free(&exec_view);
        DrawPaneBorder(x, y, w, h, is_active);
        goto done;
    }
    if (video_sess) {
        DrawVideoPane(pane, video_sess, x, content_y, w, content_h, is_active);
        DrawPaneBorder(x, y, w, h, is_active);
        goto done;
    }
    if (music_sess) {
        DrawMusicPane(pane, music_sess, x, content_y, w, content_h, is_active);
        DrawPaneBorder(x, y, w, h, is_active);
        goto done;
    }
    if (youtube_sess) {
        DrawYoutubePane(pane, youtube_sess, x, content_y, w, content_h, is_active);
        DrawPaneBorder(x, y, w, h, is_active);
        goto done;
    }
    if (img_sess && img_sess->doc) {
        float img_y = content_y;
        float img_h = content_h;
        if (img_sess->nav_prev_ref != 0 || img_sess->nav_next_ref != 0) {
            float nav_h = (float)(line_height);
            gfx_draw_rectangle((int)(x), (int)(img_y), (int)(w), (int)(nav_h), ResolveHlGroup(SV_LIT("MenuBar")));
            float mid = x + w / 2.0f;
            GfxColor nav_color = ResolveHlGroup(SV_LIT("Normal"));
            DrawUiText(SV_LIT("<"), (GfxVector2){x + w * 0.25f - 4, img_y}, font_size, nav_color, false);
            DrawUiText(SV_LIT(">"), (GfxVector2){mid + w * 0.25f - 4, img_y}, font_size, nav_color, false);
            int prev_ref = img_sess->nav_prev_ref;
            int next_ref = img_sess->nav_next_ref;
            GfxRectangle prev_rect = {x, img_y, w / 2.0f, nav_h};
            GfxRectangle next_rect = {mid, img_y, w / 2.0f, nav_h};
            if (gfx_check_collision_point_rec(gfx_get_mouse_position(), prev_rect)) {
                str_set(&g_pane_control_tooltip_text, SV_LIT("Previous image (h)"));
                g_pane_control_tooltip_anchor = prev_rect;
            } else if (gfx_check_collision_point_rec(gfx_get_mouse_position(), next_rect)) {
                str_set(&g_pane_control_tooltip_text, SV_LIT("Next image (l)"));
                g_pane_control_tooltip_anchor = next_rect;
            }
            RegisterClickRegion(prev_rect, ui_action_with_data(call_nav_ref, &prev_ref, sizeof prev_ref));
            RegisterClickRegion(next_rect, ui_action_with_data(call_nav_ref, &next_ref, sizeof next_ref));
            img_y += nav_h;
            img_h -= nav_h;
        }
        ed_resize_image_viewport(&g_editor, pane->buffer_id, (int)(w), (int)(img_h));
        GfxTexture2D tex = GetOrLoadImageTexture(pane->buffer_id, img_sess);
        gfx_begin_scissor_mode((int)(x), (int)(img_y), (int)(w), (int)(img_h));
        gfx_draw_texture_ex(tex, (GfxVector2){x - (float)(img_sess->pan_x), img_y - (float)(img_sess->pan_y)}, 0.0f,
                            img_sess->zoom, (GfxColor)GFX_WHITE_INIT);
        gfx_end_scissor_mode();
        DrawPaneBorder(x, y, w, h, is_active);
        goto done;
    }
    if (sidebar_pane_id != 0) {
        DrawSidebarPaneContent(pane, sidebar_pane_id, x, content_y, w, content_h, is_active);
        DrawPaneBorder(x, y, w, h, is_active);
        goto done;
    }
    if (pdf_sess && pdf_sess->doc && pdf_file_page_count(pdf_sess->doc->file) > 0) {
        DrawPdfContent(&frame, content_y, content_h);
        goto done;
    }
    if (office_sess && office_sess->doc.paragraphs.len) {
        DrawOfficeContent(&frame, content_y, content_h);
        goto done;
    }
    if (sheet_sess && sheet_sess->wb.sheets.len) {
        DrawSheetContent(&frame, content_y, content_h);
        goto done;
    }
    if (html_sess) {
        DrawHtmlPaneContent(&frame, content_y, content_h);
        goto done;
    }
    draw_text_pane(&frame, content_y, content_h);
done:
    g_wrap_cull_top = -1e30f;
    g_wrap_cull_bottom = 1e30f;
}
