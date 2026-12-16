#include "ui_pane_internal.h"
#include "formula.h"

typedef enum {
    HEADER_FOCUS,
    HEADER_TAB,
    HEADER_PRESENT,
    HEADER_RENDER,
    HEADER_VIEW,
    HEADER_HTML,
    HEADER_EXPORT,
    HEADER_BLOCK,
    HEADER_RUN,
    HEADER_VSPLIT,
    HEADER_SPLIT,
    HEADER_CLOSE
} HeaderAction;
typedef struct {
    HeaderAction action;
    int pane, tab;
    GfxRectangle rect;
} HeaderClick;

static void header_click(void *ctx) {
    const HeaderClick *c = ctx;
    ed_focus_pane_by_id(&g_editor, c->pane);
    switch (c->action) {
        case HEADER_FOCUS: break;
        case HEADER_TAB: ed_go_to_pane_buffer_tab(&g_editor, c->tab); break;
        case HEADER_PRESENT: ed_run_command(&g_editor, SV_LIT("MepmlPresent")); break;
        case HEADER_RENDER: ed_run_command(&g_editor, SV_LIT("MepmlRawToggle")); break;
        case HEADER_VIEW: ed_run_command(&g_editor, SV_LIT("DocViewToggle")); break;
        case HEADER_HTML: ed_run_command(&g_editor, SV_LIT("HtmlViewToggle")); break;
        case HEADER_EXPORT:
            g_org_export_menu_pane = g_org_export_menu_pane == c->pane ? -1 : c->pane;
            g_org_export_menu_anchor = c->rect;
            break;
        case HEADER_BLOCK:
            g_org_block_menu_pane = g_org_block_menu_pane == c->pane ? -1 : c->pane;
            g_org_block_menu_anchor = c->rect;
            break;
        case HEADER_RUN: ed_run_command(&g_editor, SV_LIT("lua mep.run_button_run()")); break;
        case HEADER_VSPLIT: ed_run_command(&g_editor, SV_LIT("vsplit")); break;
        case HEADER_SPLIT: ed_run_command(&g_editor, SV_LIT("split")); break;
        case HEADER_CLOSE: ed_pane_close_buffer_tab(&g_editor); break;
    }
}

typedef struct {
    HeaderAction action;
    const char *label, *color, *tooltip;
    float size, width;
} HeaderButton;
typedef struct {
    HeaderButton items[9];
    int count;
    float width;
} HeaderButtons;

static void add_button(HeaderButtons *buttons, HeaderAction action, const char *label, const char *color,
                       const char *tooltip, float size) {
    float width = MeasureUiText(sv_from_cstr(label), size);
    buttons->items[buttons->count++] = (HeaderButton){action, label, color, tooltip, size, width};
    buttons->width += width;
}

static HeaderButtons header_buttons(const PaneFrame *pf) {
    HeaderButtons buttons = {0};
    float size = pf->font_size;
    int id = pf->pane->buffer_id;
    if (!pf->term_sess && !pf->img_sess && !pf->pdf_sess && !pf->video_sess && !pf->music_sess && !pf->office_sess &&
        !pf->sheet_sess && !pf->kanban_sess && !pf->gantt_sess) {
        if (html_is_path(str_view(&pf->buf->filename)))
            add_button(&buttons, HEADER_HTML, pf->html_sess ? " \uf121 " : " \uf0ac ", pf->html_sess ? "Cyan" : "Comment",
                       pf->html_sess ? "Show the page's source (<Space>bv)" : "Render the page (<Space>bv)", size);
    }
    if (!pf->term_sess && !pf->img_sess && !pf->pdf_sess && !pf->video_sess && !pf->music_sess && !pf->office_sess &&
        !pf->sheet_sess && !pf->kanban_sess && !pf->gantt_sess && !pf->html_sess) {
        Str ft = LspFiletype(str_view(&pf->buf->filename));
        bool mepml = sv_eq_cstr(str_view(&ft), "mepml"), org = sv_eq_cstr(str_view(&ft), "org");
        if (mepml) {
            if (ed_mepml_is_presentation(&g_editor, id))
                add_button(&buttons, HEADER_PRESENT, " \uf108 ", "Orange",
                           "Present the slides (<Space>kp; right click or <Space>kP: full screen)", size);
            bool raw = ed_mepml_raw(&g_editor, id);
            add_button(&buttons, HEADER_RENDER, raw ? " \uf070 " : " \uf06e ", raw ? "Comment" : "Cyan",
                       raw ? "Show rendered document (<Space>kr)" : "Show raw text (<Space>kr)", size);
        }
        if (mepml || org || IsMarkdownFiletype(str_view(&ft))) {
            bool view = ed_mepml_view(&g_editor, id);
            add_button(&buttons, HEADER_VIEW, " \uf02d ", view ? "Green" : "Comment",
                       view ? "Leave view mode: edit the line under the cursor (<Space>kv)"
                            : "View mode: rendered on every line (<Space>kv)",
                       size);
        }
        if (org) {
            add_button(&buttons, HEADER_EXPORT, " \uf045 ", "Blue", "Export document (<Space>oee)", size);
            add_button(&buttons, HEADER_BLOCK, " \uf121 ", "Purple", "Insert code block (<Space>oi)", size);
        }
        if (RunButtonSupportsExtension(str_view(&ft)))
            add_button(&buttons, HEADER_RUN, " \uf04b ", "Green", "Run (<Space>rr)", size);
        str_free(&ft);
    }
    add_button(&buttons, HEADER_VSPLIT, " \ueb56 ", "Cyan", "Split vertically (Ctrl-W v / Alt+v)", size * 0.5f);
    add_button(&buttons, HEADER_SPLIT, " \ueb57 ", "Yellow", "Split horizontally (Ctrl-W s / Alt+s)", size * 0.5f);
    add_button(&buttons, HEADER_CLOSE, " \uf00d ", "Red", "Close pane (Ctrl-W c / Alt+d)", size * 0.5f);
    return buttons;
}

static void draw_buttons(const PaneFrame *pf, const HeaderButtons *buttons, float x, GfxColor bg) {
    gfx_draw_rectangle_rec((GfxRectangle){x, pf->y, buttons->width, (float)pf->header_h}, bg);
    int id = pf->pane->id;
    GfxVector2 mouse = gfx_get_mouse_position();
    for (int i = 0; i < buttons->count; ++i) {
        const HeaderButton *b = &buttons->items[i];
        GfxRectangle rect = {x, pf->y, b->width, (float)pf->header_h};
        bool hover = PointInRect(mouse, &rect);
        DrawUiText(sv_from_cstr(b->label), (GfxVector2){x, pf->y + ((float)pf->header_h - b->size) / 2}, b->size,
                   ResolveHlGroup(sv_from_cstr(hover ? "Normal" : b->color)), false);
        if (hover) {
            str_set(&g_pane_control_tooltip_text, sv_from_cstr(b->tooltip));
            g_pane_control_tooltip_anchor = rect;
            if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_RIGHT)) {
                if (b->action == HEADER_RUN) {
                    g_run_button_menu_pane = g_run_button_menu_pane == id ? -1 : id;
                    g_run_button_menu_anchor = rect;
                } else if (b->action == HEADER_PRESENT) {
                    ed_focus_pane_by_id(&g_editor, id);
                    ed_run_command(&g_editor, SV_LIT("MepmlPresent full"));
                }
            }
        }
        HeaderClick click = {b->action, id, 0, rect};
        RegisterClickRegion(rect, ui_action_with_data(header_click, &click, sizeof click));
        if (b->action == HEADER_EXPORT && id == g_org_export_menu_pane) g_org_export_button_drawn = true;
        if (b->action == HEADER_BLOCK && id == g_org_block_menu_pane) g_org_block_button_drawn = true;
        x += b->width;
    }
}

static void register_chip(int pane, int buffer, int tab, GfxRectangle rect) {
    array_push(&g_pane_tab_chip_rects, ((PaneTabChipRect){pane, buffer, rect}));
    HeaderClick click = {tab < 0 ? HEADER_FOCUS : HEADER_TAB, pane, tab, rect};
    RegisterClickRegion(rect, ui_action_with_data(header_click, &click, sizeof click));
}

static Str buffer_label(const Buffer *buf, int id) {
    Str label = ed_is_mail_buffer(&g_editor, id) ? ed_mail_pane_title(&g_editor, id) : ed_special_buffer_name(&g_editor, id);
    if (!label.len) {
        if (buf->scratch || !buf->filename.len)
            str_set(&label, buf->scratch ? SV_LIT("[Scratch]") : SV_LIT("[No Name]"));
        else {
            str_free(&label);
            label = Basename(str_view(&buf->filename));
        }
    }
    if (buf->modified) str_append(&label, SV_LIT(" [+]"));
    return label;
}

typedef struct {
    int buffer, index;
} GanttClick;
static void gantt_export(void *ctx) {
    const GanttClick *c = ctx;
    if (c->index == 0) {
        Str path = GanttExportPath(c->buffer, "svg");
        bool ok = ExportGanttSvg(c->buffer, str_view(&path));
        Str message = str_printf("%s%s", ok ? "Exported Gantt to " : "Gantt export failed: ", str_cstr(&path));
        ed_set_status_message(&g_editor, str_view(&message));
        str_free(&message);
        str_free(&path);
    } else {
        g_pending_gantt_raster_export.buffer_id = c->buffer;
        str_set(&g_pending_gantt_raster_export.format, c->index == 1 ? SV_LIT("png") : SV_LIT("pdf"));
        g_clean_gantt_export_buffer = c->buffer;
        ed_set_status_message(&g_editor, SV_LIT("Exporting Gantt..."));
    }
}
static void gantt_buttons(const PaneFrame *pf) {
    const char *formats[] = {"SVG", "PNG", "PDF"};
    for (int i = 0; i < 3; ++i) {
        GfxRectangle r = {pf->x + pf->w - 132 + (float)(i * 44), pf->y + 3, 40, (float)(pf->header_h - 6)};
        gfx_draw_rectangle_rec(r, ResolveHlGroup(SV_LIT("CursorLine")));
        gfx_draw_rectangle_lines_ex(r, 1, ResolveHlGroup(SV_LIT("Border")));
        gfx_draw_text_ex(g_font, formats[i], (GfxVector2){r.x + 4, r.y + 2}, pf->font_size * 0.75f, 0,
                         ResolveHlGroup(SV_LIT("Normal")));
        GanttClick click = {pf->pane->buffer_id, i};
        RegisterClickRegion(r, ui_action_with_data(gantt_export, &click, sizeof click));
    }
}

static Str music_label(const MusicSession *music) {
    const char *root = str_cstr(&music->root);
    const char *base = strrchr(root, '/');
    Str label = str_printf("Music: %s", base && base[1] ? base + 1 : root);
    if (music->cur_dir.len > music->root.len) {
        const char *part = str_cstr(&music->cur_dir) + music->root.len;
        while (*part) {
            size_t len = strcspn(part, "/");
            if (len) str_appendf(&label, " / %.*s", (int)len, part);
            part += len;
            if (*part) ++part;
        }
    }
    return label;
}

static Str pdf_label(const PaneFrame *pf, size_t *caret, bool *center) {
    const PdfSession *pdf = pf->pdf_sess;
    if (pdf->nav_goto_active) {
        *caret = 6 + pdf->nav_goto_input.len;
        return str_printf(":page %s", str_cstr(&pdf->nav_goto_input));
    }
    if (pdf->note_input_active) {
        *caret = 6 + (pdf->note_caret < pdf->note_input.len ? pdf->note_caret : pdf->note_input.len);
        return str_printf("note: %s", str_cstr(&pdf->note_input));
    }
    if (pdf->search_active) {
        *caret = 1 + pdf->search_input.len;
        return str_printf("/%s", str_cstr(&pdf->search_input));
    }
    *center = true;
    Str label = pf->buf->filename.len ? Basename(str_view(&pf->buf->filename)) : str_from(SV_LIT("[No Name]"));
    if (ed_current_mode(&g_editor) == EDITOR_MODE_PDF_ANNOTATE)
        str_appendf(&label, "  [ANNOTATE y/K/A/C  h/n/1-5/c %s]",
                    ed_pdf_highlight_color_name(&g_editor, pdf->active_color));
    return label;
}

static Str session_label(const PaneFrame *pf, size_t *caret, bool *center, float *left) {
    int id = pf->pane->buffer_id;
    const Buffer *buf = pf->buf;
    const char *filename = str_cstr(&buf->filename), *suffix = buf->modified ? " [+]" : "";
    if (pf->term_sess) {
        Str label = str_from(SV_LIT("Terminal: "));
        str_append(&label, editor_term_session_title(pf->term_sess));
        if (pf->term_sess->exited) str_appendf(&label, " [exited: %d]", pf->term_sess->exit_code);
        return label;
    }
    if (pf->imgedit_active) {
        const ImageEditorSession *s = pf->imgedit_sess;
        return str_printf("%s%s (%dx%d) %ld%%%s", *filename ? "Image Editor: " : "Drawing", filename, s->width,
                          s->height, lroundf(s->zoom * 100), suffix);
    }
    if (pf->img_sess) {
        const ImageSession *s = pf->img_sess;
        Str label = str_printf("Image: %s", filename);
        if (s->doc)
            str_appendf(&label, " (%dx%d) %ld%%  [%s, Ctrl-R]", s->doc->width, s->doc->height, lroundf(s->zoom * 100),
                        s->theme_colors ? "theme" : "original");
        return label;
    }
    if (pf->model3d_sess) {
        const Model3DScene *scene = &pf->model3d_sess->scene;
        return str_printf("3D: %s (%zu objects, %d tris)%s", filename, scene->objects.len,
                          model3d_scene_total_triangles(scene), suffix);
    }
    if (pf->video_sess) {
        const VideoSession *s = pf->video_sess;
        return str_printf("Video: %s (%dx%d, %zu frames @ %ldfps)", filename, s->mov.width, s->mov.height,
                          s->mov.nframes, lround(s->mov.fps));
    }
    if (pf->youtube_sess) {
        Str label = str_from(SV_LIT("YouTube"));
        if (pf->youtube_sess->now_title.len) {
            Str title = YoutubeUiText(str_view(&pf->youtube_sess->now_title));
            str_appendf(&label, ": %s", str_cstr(&title));
            str_free(&title);
        }
        Str fit = YoutubeFitText(str_view(&label), fmaxf(0, pf->w - 110), pf->font_size);
        str_free(&label);
        return fit;
    }
    if (pf->music_sess) return music_label(pf->music_sess);
    if (pf->pdf_sess) return pdf_label(pf, caret, center);
    const PresSession *pres = ed_get_pres(&g_editor, id);
    if (pres) {
        *center = true;
        *left = 6;
        return str_printf("%s  (slide %d/%zu)%s", *filename ? filename : "Untitled presentation", pres->slide + 1,
                          pres->doc.slides.len, suffix);
    }
    if (pf->office_sess) {
        *center = true;
        *left = 6;
        return str_printf("%s%s  [%s, Ctrl-R]", *filename ? filename : "Untitled Document", suffix,
                          pf->office_sess->theme_colors ? "theme" : "paper");
    }
    if (pf->html_sess) {
        const HtmlSession *hs = pf->html_sess;
        Str mail = hs->chrome ? (Str){0} : ed_mail_pane_title(&g_editor, pf->pane->buffer_id);
        const Str *title = mail.len ? &mail : hs->doc.title.len ? &hs->doc.title : &hs->source;
        Str label = str_printf("%s%s  %ld%%  [%s, Ctrl-R]", hs->chrome ? "HTML: " : "", str_cstr(title),
                               lroundf(hs->zoom * 100), hs->theme_colors ? "theme" : "page colors");
        str_free(&mail);
        return label;
    }
    if (pf->sheet_sess) {
        const SheetSession *s = pf->sheet_sess;
        Str label = str_printf("Sheet: %s", filename);
        if ((size_t)s->active_sheet < s->wb.sheets.len) {
            Str address = formula_cell_address_to_string(s->cursor_row, s->cursor_col);
            str_appendf(&label, " (%s) %s", str_cstr(&s->wb.sheets.items[s->active_sheet].name), str_cstr(&address));
            str_free(&address);
        }
        str_append(&label, sv_from_cstr(suffix));
        return label;
    }
    if (pf->kanban_sess) return str_printf("Kanban: %s%s", filename, suffix);
    if (pf->gantt_sess)
        return str_printf("Gantt: %s  %s grid (t)  %.0fpx/day  f:fit p:progress za/zm:fold%s", filename,
                          GanttRulerScaleName(pf->gantt_sess->ruler_scale), (double)pf->gantt_sess->pixels_per_day,
                          suffix);
    *center = true;
    return buffer_label(buf, id);
}

static void draw_buffer_tabs(const PaneFrame *pf, const HeaderButtons *buttons, float label_y) {
    const Pane *pane = pf->pane;
    float x = pf->x;
    size_t n = pane->buffer_tabs.len;
    for (size_t i = 0; i < n; i++) {
        float next = i + 1 == n ? pf->x + pf->w : pf->x + pf->w * (float)(i + 1) / (float)n;
        float width = next - x;
        int id = pane->buffer_tabs.items[i];
        Str name = buffer_label(ed_get_buffer(&g_editor, id), id);
        bool active = (int)i == pane->buffer_tab_index;
        GfxColor bg = ResolveHlGroup(active          ? SV_LIT("TabActive")
                                     : pf->is_active ? SV_LIT("TabInactive")
                                                     : SV_LIT("MenuBar"));
        gfx_draw_rectangle((int)x, (int)pf->y, (int)width, pf->header_h, bg);
        float text_w = gfx_measure_text_ex(g_font, str_cstr(&name), pf->font_size, 0).x;
        bool fit = active && width - buttons->width >= text_w;
        float chip_w = fit ? width - buttons->width : width;
        gfx_begin_scissor_mode((int)x, (int)pf->y, (int)chip_w, pf->header_h);
        gfx_draw_text_ex(g_font, str_cstr(&name), (GfxVector2){x + fmaxf(0, (chip_w - text_w) / 2), label_y},
                         pf->font_size, 0, ResolveHlGroup(active ? SV_LIT("Normal") : SV_LIT("Comment")));
        gfx_end_scissor_mode();
        str_free(&name);
        if (fit) draw_buttons(pf, buttons, x + chip_w, bg);
        if (i)
            gfx_draw_line((int)x, (int)pf->y, (int)x, (int)(pf->y + (float)pf->header_h),
                          ResolveHlGroup(SV_LIT("Border")));
        register_chip(pane->id, id, (int)i, (GfxRectangle){x, pf->y, chip_w, (float)pf->header_h});
        x = next;
    }
}

void DrawPaneHeader(const PaneFrame *pf) {
    if (!pf->header_h) return;
    HeaderButtons buttons = header_buttons(pf);
    float y = pf->y + ((float)pf->header_h - pf->font_size) / 2;
    if (pf->pane->buffer_tabs.len > 1) {
        draw_buffer_tabs(pf, &buttons, y);
        return;
    }
    gfx_draw_rectangle((int)pf->x, (int)pf->y, (int)pf->w, pf->header_h, pf->header_bg);
    float controls_x = pf->x + pf->w - (pf->gantt_sess ? 132 : 0) - buttons.width;
    register_chip(pf->pane->id, pf->pane->buffer_id, -1,
                  (GfxRectangle){pf->x, pf->y, fmaxf(0, controls_x - pf->x), (float)pf->header_h});
    size_t caret = SIZE_MAX;
    bool center = false;
    float left = 0;
    Str label = session_label(pf, &caret, &center, &left);
    float x =
        pf->x +
        (center ? fmaxf(left, (pf->w - gfx_measure_text_ex(g_font, str_cstr(&label), pf->font_size, 0).x) / 2) : 6);
    GfxColor fg = ResolveHlGroup(SV_LIT("Normal"));
    gfx_draw_text_ex(g_font, str_cstr(&label), (GfxVector2){x, y}, pf->font_size, 0, fg);
    if (caret != SIZE_MAX) {
        str_truncate(&label, caret);
        float cx = x + gfx_measure_text_ex(g_font, str_cstr(&label), pf->font_size, 0).x;
        gfx_draw_rectangle((int)cx, (int)y, 2, (int)pf->font_size, fg);
    }
    str_free(&label);
    if (pf->term_sess) DrawTerminalRunTimer(pf->pane->buffer_id, controls_x - 8, pf->y, (float)pf->header_h, pf->x + 6);
    if (pf->gantt_sess) gantt_buttons(pf);
    draw_buttons(pf, &buttons, controls_x, pf->header_bg);
}
