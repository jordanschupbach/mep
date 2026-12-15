#include "ui_pane_internal.h"

typedef enum {
    OC_DROPDOWN,
    OC_FORMAT,
    OC_ALIGN,
    OC_SUPER,
    OC_SUB,
    OC_LIST,
    OC_MATH,
    OC_TABLE,
    OC_IMAGE,
    OC_UNDO,
    OC_REDO,
    OC_FAMILY,
    OC_SIZE,
    OC_CLEAR,
    OC_COLOR,
    OC_HIGHLIGHT,
    OC_SYMBOL
} OfficeCommand;
typedef struct {
    OfficeCommand cmd;
    int value;
    GfxColor color;
} OfficeClick;
typedef struct {
    GfxRectangle family, size, color, highlight, symbol;
} OfficeToolbar;

static void office_click(void *data) {
    const OfficeClick *c = data;
    switch (c->cmd) {
        case OC_DROPDOWN: g_office_dropdown_open = g_office_dropdown_open == c->value ? -1 : c->value; return;
        case OC_FORMAT: ed_toggle_office_format(&g_editor, (char)c->value); return;
        case OC_ALIGN: ed_set_office_alignment(&g_editor, (DocAlign)c->value); return;
        case OC_SUPER: ed_toggle_office_superscript(&g_editor); return;
        case OC_SUB: ed_toggle_office_subscript(&g_editor); return;
        case OC_LIST: ed_set_office_list_kind(&g_editor, (DocListKind)c->value); return;
        case OC_MATH: ed_insert_office_math(&g_editor); return;
        case OC_TABLE: ed_insert_office_table_prompt(&g_editor); return;
        case OC_IMAGE: ed_insert_office_image_prompt(&g_editor); return;
        case OC_UNDO: ed_undo_office(&g_editor); return;
        case OC_REDO: ed_redo_office(&g_editor); return;
        case OC_FAMILY: ed_set_office_font_family(&g_editor, (DocFontFamily)c->value); break;
        case OC_SIZE: ed_set_office_font_size_pt(&g_editor, (float)c->value); break;
        case OC_CLEAR:
            if (c->value)
                ed_clear_office_highlight(&g_editor);
            else
                ed_clear_office_color(&g_editor);
            break;
        case OC_COLOR: ed_set_office_color(&g_editor, c->color.r, c->color.g, c->color.b); break;
        case OC_HIGHLIGHT: ed_set_office_highlight(&g_editor, c->color.r, c->color.g, c->color.b); break;
        case OC_SYMBOL: {
            Str glyph = Utf8FromCodepoint(c->value);
            ed_insert_office_text(&g_editor, str_view(&glyph));
            str_free(&glyph);
            break;
        }
    }
    g_office_dropdown_open = -1;
}
static void office_register(GfxRectangle rect, OfficeClick click) {
    RegisterClickRegion(rect, ui_action_with_data(office_click, &click, sizeof click));
}

static GfxColor btn_bg(GfxRectangle rect, bool active) {
    bool hovered = gfx_check_collision_point_rec(gfx_get_mouse_position(), rect);
    if (active)
        gfx_draw_rectangle_rounded(rect, 0.25f, 6, ResolveHlGroup(SV_LIT("AccentTint")));
    else if (hovered)
        gfx_draw_rectangle_rounded(rect, 0.25f, 6, ResolveHlGroup(SV_LIT("CursorLine")));
    return active ? ResolveHlGroup(SV_LIT("Accent")) : ResolveHlGroup(SV_LIT("Normal"));
}
static void add_sep(float *bx, float by, float btn_h) {
    *bx += 5.0f;
    gfx_draw_line_ex((GfxVector2){*bx, by + 4.0f}, (GfxVector2){*bx, by + btn_h - 4.0f}, 1.0f,
                     ResolveHlGroup(SV_LIT("Border")));
    *bx += 9.0f;
}
static GfxRectangle office_label_button(float *bx, float by, float btn_h, float font_size, const char *label,
                                        int dropdown) {
    GfxVector2 ls = gfx_measure_text_ex(g_font, label, font_size * 0.92f, 0);
    GfxRectangle rect = {*bx, by, ls.x + (dropdown ? 22 : 14), btn_h};
    GfxColor color = btn_bg(rect, dropdown && g_office_dropdown_open == dropdown);
    gfx_draw_text_ex(g_font, label, (GfxVector2){rect.x + 7.0f, rect.y + (rect.height - font_size * 0.92f) / 2.0f},
                     font_size * 0.92f, 0, color);

    if (dropdown) {
        float tx = rect.x + rect.width - 12.0f, ty = rect.y + rect.height / 2.0f;
        gfx_draw_triangle((GfxVector2){tx + 4.0f, ty - 2.0f}, (GfxVector2){tx - 4.0f, ty - 2.0f},
                          (GfxVector2){tx, ty + 3.0f}, color);
    }
    office_register(rect, (OfficeClick){.cmd = dropdown ? OC_DROPDOWN : OC_MATH, .value = dropdown});
    *bx += rect.width + 2;
    return rect;
}
static void draw_undo_redo_icon(GfxRectangle rect, GfxColor color, bool redo) {
    float cx = rect.x + rect.width / 2.0f;
    float cy = rect.y + rect.height / 2.0f + 1.0f;
    float r = rect.height * 0.28f;
    float a0 = redo ? 200.0f : -20.0f;
    float a1 = redo ? 470.0f : 250.0f;
    gfx_draw_ring((GfxVector2){cx, cy}, r - 1.3f, r + 1.3f, a0, a1, 20, color);
    float tip_ang = (redo ? a0 : a1) * 0.01745329251994329577f;
    float tipx = cx + r * cosf(tip_ang), tipy = cy + r * sinf(tip_ang);
    float tangent = tip_ang + (redo ? -1.5708f : 1.5708f);
    GfxVector2 dir = {cosf(tangent), sinf(tangent)};
    GfxVector2 normal = {-dir.y, dir.x};
    float s = r * 0.7f;
    GfxVector2 p1 = {tipx + dir.x * s, tipy + dir.y * s};
    GfxVector2 p2 = {tipx - normal.x * s * 0.7f, tipy - normal.y * s * 0.7f};
    GfxVector2 p3 = {tipx + normal.x * s * 0.7f, tipy + normal.y * s * 0.7f};
    gfx_draw_triangle(p1, p2, p3, color);
}

static OfficeToolbar draw_toolbar(float ocx, float ocw, float content_y, float row_h, float font_size) {
    OfficeToolbar bar;
    float toolbar_h = row_h * 2;
    gfx_draw_rectangle((int)(ocx), (int)(content_y), (int)(ocw), (int)(toolbar_h), ResolveHlGroup(SV_LIT("MenuBar")));
    gfx_draw_rectangle((int)(ocx), (int)(content_y + toolbar_h - 1.0f), (int)(ocw), 1,
                       ResolveHlGroup(SV_LIT("Border")));
    float btn_h = row_h - 6.0f;
    float row1_y = content_y + 3.0f;
    float row2_y = content_y + row_h + 3.0f;
    float row1_x = ocx + 8, row2_x = ocx + 8;

    bar.family = office_label_button(&row1_x, row1_y, btn_h, font_size, "Font", kOfficeDropdownFontFamily);
    bar.size = office_label_button(&row1_x, row1_y, btn_h, font_size, "Size", kOfficeDropdownFontSize);
    add_sep(&row1_x, row1_y, btn_h);
    struct StyleBtn {
        char which;
        const char *ch;
        bool bold, italic, underline, strike;
    };
    static const struct StyleBtn kStyleBtns[] = {{'b', "B", true, false, false, false},
                                                 {'i', "I", false, true, false, false},
                                                 {'u', "U", false, false, true, false},
                                                 {'s', "S", false, false, false, true}};

    for (size_t si = 0; si < sizeof kStyleBtns / sizeof kStyleBtns[0]; ++si) {
        struct StyleBtn sb = kStyleBtns[si];
        {
            GfxRectangle rect = {row1_x, row1_y, btn_h, btn_h};
            GfxColor color = btn_bg(rect, ed_office_format_active(&g_editor, sb.which));

            GfxVector2 ts = gfx_measure_text_ex(g_font, sb.ch, font_size, 0);
            GfxVector2 pos = {rect.x + (rect.width - ts.x) / 2.0f, rect.y + (rect.height - font_size) / 2.0f};
            if (sb.italic) {
                gfx_push_matrix();
                float baseline_y = pos.y + font_size;
                gfx_translate_matrix(pos.x, baseline_y, 0);
                const float shear[16] = {1.0f, 0.0f, 0.0f, 0.0f, -0.22f, 1.0f, 0.0f, 0.0f,
                                         0.0f, 0.0f, 1.0f, 0.0f, 0.0f,   0.0f, 0.0f, 1.0f};
                gfx_mult_matrix(shear);
                gfx_translate_matrix(-pos.x, -baseline_y, 0);
                gfx_draw_text_ex(g_font, sb.ch, pos, font_size, 0, color);
                gfx_pop_matrix();
            } else {
                gfx_draw_text_ex(g_font, sb.ch, pos, font_size, 0, color);
                if (sb.bold) gfx_draw_text_ex(g_font, sb.ch, (GfxVector2){pos.x + 0.7f, pos.y}, font_size, 0, color);
            }
            if (sb.underline) {
                float uy = pos.y + font_size * 0.95f;
                gfx_draw_line_ex((GfxVector2){pos.x, uy}, (GfxVector2){pos.x + ts.x, uy}, 1.3f, color);
            }
            if (sb.strike) {
                float sy = pos.y + font_size * 0.52f;
                gfx_draw_line_ex((GfxVector2){pos.x, sy}, (GfxVector2){pos.x + ts.x, sy}, 1.3f, color);
            }

            office_register(rect, (OfficeClick){.cmd = OC_FORMAT, .value = sb.which});
            row1_x += btn_h + 2;
        }
    }
    add_sep(&row1_x, row1_y, btn_h);
    struct AlignBtn {
        DocAlign align;
        int kind;
    };
    static const struct AlignBtn kAlignBtns[] = {
        {DOC_ALIGN_LEFT, 0}, {DOC_ALIGN_CENTER, 1}, {DOC_ALIGN_RIGHT, 2}, {DOC_ALIGN_JUSTIFY, 3}};

    for (size_t ai = 0; ai < sizeof kAlignBtns / sizeof kAlignBtns[0]; ++ai) {
        struct AlignBtn ab = kAlignBtns[ai];
        int kind = ab.kind;
        {
            GfxRectangle rect = {row1_x, row1_y, btn_h, btn_h};
            GfxColor color = btn_bg(rect, ed_office_alignment_active(&g_editor, ab.align));

            float pad = rect.width * 0.2f;
            float full = rect.width - 2.0f * pad;
            float bar_h = 2.0f;
            float gap = (rect.height - 4.0f * bar_h) / 5.0f;
            float widths[4] = {full, full * 0.62f, full, full * 0.8f};
            for (int i = 0; i < 4; i++) {
                float bw = (kind == 3) ? full : widths[i];
                float by = rect.y + gap * (float)(i + 1) + bar_h * (float)(i);
                float bx0 = rect.x + pad;
                if (kind == 1)
                    bx0 = rect.x + (rect.width - bw) / 2.0f;
                else if (kind == 2)
                    bx0 = rect.x + rect.width - pad - bw;
                gfx_draw_rectangle((int)(bx0), (int)(by), (int)(bw), (int)(bar_h), color);
            }

            office_register(rect, (OfficeClick){.cmd = OC_ALIGN, .value = (int)ab.align});
            row1_x += btn_h + 2;
        }
    }
    add_sep(&row1_x, row1_y, btn_h);
    {
        GfxRectangle rect = {row1_x, row1_y, btn_h, btn_h};
        GfxColor color = btn_bg(rect, false);

        GfxVector2 xs = gfx_measure_text_ex(g_font, "x", font_size * 0.85f, 0);
        float small = font_size * 0.6f;
        float total_w = xs.x + small * 0.7f;
        float x0 = rect.x + (rect.width - total_w) / 2.0f;
        gfx_draw_text_ex(g_font, "x", (GfxVector2){x0, rect.y + (rect.height - font_size * 0.85f) / 2.0f + 3.0f},
                         font_size * 0.85f, 0, color);
        gfx_draw_text_ex(g_font, "2", (GfxVector2){x0 + xs.x, rect.y + (rect.height - small) / 2.0f - 4.0f}, small, 0,
                         color);

        office_register(rect, (OfficeClick){.cmd = OC_SUPER, .value = 0});
        row1_x += btn_h + 2;
    }
    {
        GfxRectangle rect = {row1_x, row1_y, btn_h, btn_h};
        GfxColor color = btn_bg(rect, false);

        GfxVector2 xs = gfx_measure_text_ex(g_font, "x", font_size * 0.85f, 0);
        float small = font_size * 0.6f;
        float total_w = xs.x + small * 0.7f;
        float x0 = rect.x + (rect.width - total_w) / 2.0f;
        gfx_draw_text_ex(g_font, "x", (GfxVector2){x0, rect.y + (rect.height - font_size * 0.85f) / 2.0f - 3.0f},
                         font_size * 0.85f, 0, color);
        gfx_draw_text_ex(g_font, "2", (GfxVector2){x0 + xs.x, rect.y + (rect.height - small) / 2.0f + 4.0f}, small, 0,
                         color);

        office_register(rect, (OfficeClick){.cmd = OC_SUB, .value = 0});
        row1_x += btn_h + 2;
    }
    add_sep(&row1_x, row1_y, btn_h);
    {
        GfxRectangle rect = {row1_x, row1_y, btn_h, btn_h};
        GfxColor color = btn_bg(rect, g_office_dropdown_open == kOfficeDropdownTextColor);
        bar.color = rect;
        GfxVector2 ts = gfx_measure_text_ex(g_font, "A", font_size * 0.85f, 0);
        gfx_draw_text_ex(g_font, "A", (GfxVector2){rect.x + (rect.width - ts.x) / 2.0f, rect.y + 2.0f},
                         font_size * 0.85f, 0, color);
        float bw = rect.width * 0.55f;
        gfx_draw_rectangle((int)(rect.x + (rect.width - bw) / 2.0f), (int)(rect.y + rect.height - 6.0f), (int)(bw), 3,
                           (GfxColor){211, 47, 47, 255});

        office_register(rect, (OfficeClick){.cmd = OC_DROPDOWN, .value = kOfficeDropdownTextColor});
        row1_x += btn_h + 2;
    }
    {
        GfxRectangle rect = {row1_x, row1_y, btn_h, btn_h};
        GfxColor color = btn_bg(rect, g_office_dropdown_open == kOfficeDropdownHighlight);
        bar.highlight = rect;
        GfxVector2 ts = gfx_measure_text_ex(g_font, "A", font_size * 0.85f, 0);
        gfx_draw_text_ex(g_font, "A", (GfxVector2){rect.x + (rect.width - ts.x) / 2.0f, rect.y + 2.0f},
                         font_size * 0.85f, 0, color);
        float bw = rect.width * 0.55f;
        gfx_draw_rectangle((int)(rect.x + (rect.width - bw) / 2.0f), (int)(rect.y + rect.height - 6.0f), (int)(bw), 3,
                           (GfxColor){255, 212, 42, 255});

        office_register(rect, (OfficeClick){.cmd = OC_DROPDOWN, .value = kOfficeDropdownHighlight});
        row1_x += btn_h + 2;
    }
    {
        GfxRectangle rect = {row2_x, row2_y, btn_h, btn_h};
        GfxColor color = btn_bg(rect, ed_office_list_kind_active(&g_editor, DOC_LIST_BULLET));

        float pad = rect.width * 0.16f;
        float gap = rect.height / 4.0f;
        for (int i = 0; i < 3; i++) {
            float cy = rect.y + gap * (float)(i + 1);
            gfx_draw_circle((int)(rect.x + pad), (int)(cy), 1.6f, color);
            gfx_draw_rectangle((int)(rect.x + pad * 2.4f), (int)(cy - 1.0f), (int)(rect.width - pad * 3.4f), 2, color);
        }

        office_register(rect, (OfficeClick){.cmd = OC_LIST, .value = DOC_LIST_BULLET});
        row2_x += btn_h + 2;
    }
    {
        GfxRectangle rect = {row2_x, row2_y, btn_h, btn_h};
        GfxColor color = btn_bg(rect, ed_office_list_kind_active(&g_editor, DOC_LIST_NUMBERED));

        float pad = rect.width * 0.14f;
        float gap = rect.height / 4.0f;
        float num_size = fmaxf(7.0f, rect.height * 0.3f);
        for (int i = 0; i < 3; i++) {
            float cy = rect.y + gap * (float)(i + 1);
            char d[] = {(char)('1' + i), '.', 0};
            gfx_draw_text_ex(g_font, d, (GfxVector2){rect.x + pad * 0.4f, cy - num_size * 0.5f}, num_size, 0, color);
            gfx_draw_rectangle((int)(rect.x + pad * 3.0f), (int)(cy - 1.0f), (int)(rect.width - pad * 4.0f), 2, color);
        }

        office_register(rect, (OfficeClick){.cmd = OC_LIST, .value = DOC_LIST_NUMBERED});
        row2_x += btn_h + 2;
    }
    add_sep(&row2_x, row2_y, btn_h);

    bar.symbol = office_label_button(&row2_x, row2_y, btn_h, font_size, "Sym", kOfficeDropdownSpecialChars);
    office_label_button(&row2_x, row2_y, btn_h, font_size, "fx", 0);
    add_sep(&row2_x, row2_y, btn_h);
    {
        GfxRectangle rect = {row2_x, row2_y, btn_h, btn_h};
        GfxColor color = btn_bg(rect, false);

        float pad = rect.width * 0.18f;
        GfxRectangle grid = {rect.x + pad, rect.y + pad * 0.6f, rect.width - 2.0f * pad, rect.height - 1.2f * pad};
        gfx_draw_rectangle_lines_ex(grid, 1.2f, color);
        gfx_draw_line_ex((GfxVector2){grid.x, grid.y + grid.height / 2.0f},
                         (GfxVector2){grid.x + grid.width, grid.y + grid.height / 2.0f}, 1.0f, color);
        gfx_draw_line_ex((GfxVector2){grid.x + grid.width / 2.0f, grid.y},
                         (GfxVector2){grid.x + grid.width / 2.0f, grid.y + grid.height}, 1.0f, color);

        office_register(rect, (OfficeClick){.cmd = OC_TABLE, .value = 0});
        row2_x += btn_h + 2;
    }
    {
        GfxRectangle rect = {row2_x, row2_y, btn_h, btn_h};
        GfxColor color = btn_bg(rect, false);

        float pad = rect.width * 0.16f;
        GfxRectangle frame = {rect.x + pad, rect.y + pad * 0.7f, rect.width - 2.0f * pad, rect.height - 1.4f * pad};
        gfx_draw_rectangle_lines_ex(frame, 1.2f, color);
        gfx_draw_circle((int)(frame.x + frame.width * 0.3f), (int)(frame.y + frame.height * 0.32f),
                        fmaxf(1.2f, frame.height * 0.11f), color);
        GfxVector2 p1 = {frame.x + 1.5f, frame.y + frame.height - 1.5f};
        GfxVector2 p2 = {frame.x + frame.width * 0.4f, frame.y + frame.height * 0.42f};
        GfxVector2 p3 = {frame.x + frame.width - 1.5f, frame.y + frame.height - 1.5f};
        gfx_draw_triangle(p2, p1, p3, color);

        office_register(rect, (OfficeClick){.cmd = OC_IMAGE, .value = 0});
        row2_x += btn_h + 2;
    }
    add_sep(&row2_x, row2_y, btn_h);
    {
        GfxRectangle rect = {row2_x, row2_y, btn_h, btn_h};
        GfxColor color = btn_bg(rect, false);

        draw_undo_redo_icon(rect, color, false);
        office_register(rect, (OfficeClick){.cmd = OC_UNDO, .value = 0});
        row2_x += btn_h + 2;
    }
    {
        GfxRectangle rect = {row2_x, row2_y, btn_h, btn_h};
        GfxColor color = btn_bg(rect, false);

        draw_undo_redo_icon(rect, color, true);
        office_register(rect, (OfficeClick){.cmd = OC_REDO, .value = 0});
        row2_x += btn_h + 2;
    }

    return bar;
}
static void draw_popup_bg(GfxRectangle r) {
    gfx_draw_rectangle((int)(r.x), (int)(r.y), (int)(r.width), (int)(r.height), ResolveHlGroup(SV_LIT("OfficePage")));
    gfx_draw_rectangle_lines_ex(r, 1.0f, ResolveHlGroup(SV_LIT("Border")));
}
static void draw_dropdowns(OfficeToolbar bar, float content_y, float row_h, float font_size) {
    if (g_office_dropdown_open == kOfficeDropdownFontFamily) {
        struct FamItem {
            DocFontFamily fam;
            const char *label;
        };
        static const struct FamItem items[] = {{DOC_FONT_SANS, "Sans (Liberation Sans)"},
                                               {DOC_FONT_SERIF, "Serif (Liberation Serif)"},
                                               {DOC_FONT_MONO, "Mono (Liberation Mono)"}};
        float pw = 220.0f, item_h = row_h;
        GfxRectangle popup = {bar.family.x, content_y, pw, item_h * 3};
        draw_popup_bg(popup);
        float iy = popup.y;

        for (size_t i = 0; i < sizeof items / sizeof items[0]; ++i) {
            struct FamItem it = items[i];
            GfxRectangle rect = {popup.x, iy, pw, item_h};
            if (gfx_check_collision_point_rec(gfx_get_mouse_position(), rect))
                gfx_draw_rectangle_rec(rect, ResolveHlGroup(SV_LIT("CursorLine")));
            gfx_draw_text_ex(g_font, it.label, (GfxVector2){rect.x + 6, rect.y + (item_h - font_size) / 2.0f},
                             font_size, 0, ResolveHlGroup(SV_LIT("Normal")));

            office_register(rect, (OfficeClick){.cmd = OC_FAMILY, .value = (int)it.fam});
            iy += item_h;
        }
    } else if (g_office_dropdown_open == kOfficeDropdownFontSize) {
        static const float sizes[] = {8, 9, 10, 11, 12, 14, 16, 18, 20, 24, 28, 32, 36, 48};
        float pw = 70.0f, item_h = row_h * 0.85f;
        int n = (int)(sizeof(sizes) / sizeof(sizes[0]));
        GfxRectangle popup = {bar.size.x, content_y, pw, item_h * (float)(n)};
        draw_popup_bg(popup);
        float iy = popup.y;

        for (int i = 0; i < n; ++i) {
            float sz = sizes[i];
            GfxRectangle rect = {popup.x, iy, pw, item_h};
            if (gfx_check_collision_point_rec(gfx_get_mouse_position(), rect))
                gfx_draw_rectangle_rec(rect, ResolveHlGroup(SV_LIT("CursorLine")));

            char label[16];
            snprintf(label, sizeof label, "%d", (int)sz);
            gfx_draw_text_ex(g_font, label, (GfxVector2){rect.x + 8, rect.y + (item_h - font_size) / 2.0f}, font_size,
                             0, ResolveHlGroup(SV_LIT("Normal")));

            office_register(rect, (OfficeClick){.cmd = OC_SIZE, .value = (int)sz});
            iy += item_h;
        }
    } else if (g_office_dropdown_open == kOfficeDropdownTextColor ||
               g_office_dropdown_open == kOfficeDropdownHighlight) {
        bool is_highlight = g_office_dropdown_open == kOfficeDropdownHighlight;
        struct Swatch {
            unsigned char r, g, b;
        };
        static const struct Swatch swatches[] = {{0, 0, 0},       {220, 50, 50},   {230, 140, 30},  {220, 200, 40},
                                                 {40, 160, 70},   {50, 110, 220},  {130, 70, 200},  {150, 150, 150},
                                                 {255, 255, 255}, {255, 240, 150}, {180, 230, 180}, {180, 220, 255}};
        float cell = 24.0f, gap = 4.0f, cols = 4.0f;
        int n = (int)(sizeof(swatches) / sizeof(swatches[0]));
        int rows = (n + (int)(cols)-1) / (int)(cols);
        GfxRectangle anchor = is_highlight ? bar.highlight : bar.color;
        float pw = cols * (cell + gap) + gap;
        float ph = (float)(rows) * (cell + gap) + gap + row_h * 0.7f;
        GfxRectangle popup = {anchor.x, content_y, pw, ph};
        draw_popup_bg(popup);
        GfxRectangle clear_rect = {popup.x, popup.y, pw, row_h * 0.7f};
        gfx_draw_text_ex(g_font, "Clear", (GfxVector2){clear_rect.x + 6, clear_rect.y + 4}, font_size * 0.85f, 0,
                         ResolveHlGroup(SV_LIT("Normal")));

        office_register(clear_rect, (OfficeClick){.cmd = OC_CLEAR, .value = is_highlight});
        for (int i = 0; i < n; i++) {
            int col = i % (int)(cols);
            int row = i / (int)(cols);
            float sx = popup.x + gap + (float)(col) * (cell + gap);
            float sy = clear_rect.y + clear_rect.height + gap + (float)(row) * (cell + gap);
            GfxColor c = {swatches[i].r, swatches[i].g, swatches[i].b, 255};
            gfx_draw_rectangle((int)(sx), (int)(sy), (int)(cell), (int)(cell), c);
            gfx_draw_rectangle_lines((int)(sx), (int)(sy), (int)(cell), (int)(cell), ResolveHlGroup(SV_LIT("Border")));

            office_register((GfxRectangle){sx, sy, cell, cell},
                            (OfficeClick){.cmd = is_highlight ? OC_HIGHLIGHT : OC_COLOR, .color = c});
        }
    } else if (g_office_dropdown_open == kOfficeDropdownSpecialChars) {
        float cell = 32.0f, gap = 4.0f, cols = 8.0f;
        int n = kOfficeSpecialCharCount;
        int rows = (n + (int)(cols)-1) / (int)(cols);
        float pw = cols * (cell + gap) + gap;
        float ph = (float)(rows) * (cell + gap) + gap;
        GfxRectangle popup = {bar.symbol.x, content_y, pw, ph};
        draw_popup_bg(popup);
        const GfxFont sym_font = g_office_font_regular;
        for (int i = 0; i < n; i++) {
            int col = i % (int)(cols);
            int row = i / (int)(cols);
            float sx = popup.x + gap + (float)(col) * (cell + gap);
            float sy = popup.y + gap + (float)(row) * (cell + gap);

            int cp = ui_office_special_chars[i];
            Str glyph = Utf8FromCodepoint(cp);
            GfxVector2 gs = gfx_measure_text_ex(sym_font, str_cstr(&glyph), cell * 0.7f, 0);
            gfx_draw_text_ex(sym_font, str_cstr(&glyph),
                             (GfxVector2){sx + (cell - gs.x) / 2.0f, sy + (cell - gs.y) / 2.0f}, cell * 0.7f, 0,
                             ResolveHlGroup(SV_LIT("Normal")));

            str_free(&glyph);
            office_register((GfxRectangle){sx, sy, cell, cell}, (OfficeClick){.cmd = OC_SYMBOL, .value = cp});
        }
    }
}

static float office_clamp(float v, float lo, float hi) {
    return fminf(hi, fmaxf(lo, v));
}
static int office_min(int a, int b) {
    return a < b ? a : b;
}
static int office_max(int a, int b) {
    return a > b ? a : b;
}

static float run_size_for(const OfficeSession *office_sess, OfficeFormatRun run, float paragraph_size) {
    float run_size = run.fmt.font_size_pt > 0.0f ? run.fmt.font_size_pt * office_sess->zoom : paragraph_size;
    if (run.fmt.superscript || run.fmt.subscript) run_size *= 0.65f;
    return run_size;
}
static bool math_source_is_active(const OfficePara *para, int cursor, OfficeFormatRun run) {
    if (!run.fmt.math || cursor < 0) return false;
    for (size_t i = 0; i < para->spans.len; ++i) {
        DocSpan span = para->spans.items[i];
        if (!span.fmt.math || cursor < span.start || cursor > span.end) continue;
        if (run.start < span.end && run.end > span.start) return true;
    }
    return false;
}

static Str run_text(const OfficePara *para, OfficeFormatRun run) {
    Str text = str_from(sv_sub(str_view(&para->text), (size_t)run.start, (size_t)(run.end - run.start)));
    for (size_t i = 0; i < text.len; ++i)
        if (text.ptr[i] == '\t') text.ptr[i] = ' ';
    return text;
}
static float run_width(const OfficeSession *session, const OfficePara *para, int cursor, OfficeFormatRun run,
                       const Str *text, float size) {
    float run_size = run_size_for(session, run, size);
    if (run.fmt.math && !math_source_is_active(para, cursor, run)) {
        MathLayoutResult math = {0};
        LayoutMathExpression(str_view(text), run_size, false, &math);
        float width = math.width;
        ui_math_layout_free(&math);
        return width;
    }
    return gfx_measure_text_ex(*OfficeFontFor(&run.fmt), str_cstr(text), run_size, 0).x;
}
static float measure_runs(const OfficeSession *session, const OfficePara *para, int cursor,
                          const OfficeFormatRunList *runs, float size) {
    float width = 0;
    for (size_t i = 0; i < runs->len; ++i) {
        OfficeFormatRun r = runs->items[i];
        Str text = run_text(para, r);
        width += run_width(session, para, cursor, r, &text, size);
        str_free(&text);
    }
    return width;
}
static float measure_range(const OfficeSession *session, const OfficePara *para, int cursor, int start, int end,
                           float size) {
    OfficeFormatRunList runs = {0};
    BuildOfficeDisplayRuns(para, start, end, cursor >= 0, session->cursor_col, &runs);
    float w = measure_runs(session, para, cursor, &runs, size);
    array_free(&runs);
    return w;
}
static void margin_marker(GfxRectangle ruler, float mx) {
    gfx_draw_triangle((GfxVector2){mx - 4.0f, ruler.y + ruler.height}, (GfxVector2){mx + 4.0f, ruler.y + ruler.height},
                      (GfxVector2){mx, ruler.y + ruler.height * 0.4f}, ResolveHlGroup(SV_LIT("Accent")));
}

void DrawOfficeContent(const PaneFrame *pf, float content_y, float content_h) {
    const Pane *pane = pf->pane;
    float x = pf->x;
    float y = pf->y;
    float w = pf->w;
    float h = pf->h;
    bool is_active = pf->is_active;
    float font_size = pf->font_size;
    int bar_unit = pf->bar_unit;
    const OfficeSession *office_sess = pf->office_sess;
    content_h = fmaxf(0.0f, content_h - kOfficeFooterH);
    float office_footer_y = y + h - kOfficeFooterH;
    float ocx = x, ocw = w;
    DrawOfficeSidePanels(x, w, content_y, content_h, pane->buffer_id, office_sess, &ocx, &ocw);
    float row_h = office_clamp((float)(bar_unit) * 0.78f, 30.0f, 38.0f);
    float toolbar_h = row_h * 2.0f;

    OfficeToolbar bar = draw_toolbar(ocx, ocw, content_y, row_h, font_size);
    content_y += toolbar_h;
    content_h -= toolbar_h;
    const float canvas_pad = fmaxf(14.0f, fminf(34.0f, ocw * 0.035f));
    const float page_w = fmaxf(160.0f, fminf(ocw - 2.0f * canvas_pad, 900.0f * office_sess->zoom));
    const float page_x = ocx + (ocw - page_w) * 0.5f;
    const float ruler_h = 20.0f;
    const float page_top = content_y + ruler_h + canvas_pad * 0.4f;
    const float page_h = fmaxf(40.0f, content_h - ruler_h - canvas_pad * 0.85f);
    const GfxColor canvas = ResolveHlGroup(SV_LIT("NormalBg"));
    const GfxColor paper = office_sess->theme_colors ? ResolveHlGroup(SV_LIT("OfficePage")) : (GfxColor)GFX_WHITE_INIT;
    gfx_draw_rectangle((int)(ocx), (int)(content_y), (int)(ocw), (int)(content_h), canvas);
    {
        float pad = fmaxf(24.0f, page_w * 0.09f);
        GfxRectangle ruler = {page_x, content_y + 2.0f, page_w, ruler_h - 4.0f};
        gfx_draw_rectangle_rounded(ruler, 0.3f, 4, ResolveHlGroup(SV_LIT("MenuBar")));
        float unit_px = 100.0f * office_sess->zoom;
        int unit = 1;
        for (float ux = unit_px; ux < page_w - 1.0f; ux += unit_px, unit++) {
            float tx = ruler.x + ux;
            gfx_draw_line_ex((GfxVector2){tx, ruler.y + ruler.height * 0.35f}, (GfxVector2){tx, ruler.y + ruler.height},
                             1.0f, ResolveHlGroup(SV_LIT("MutedFg")));
        }
        margin_marker(ruler, ruler.x + pad);
        margin_marker(ruler, ruler.x + page_w - pad);
    }
    gfx_draw_rectangle_rounded((GfxRectangle){page_x + 2.0f, page_top + 3.0f, page_w, page_h}, 0.012f, 8,
                               gfx_fade((GfxColor){0, 0, 0, 255}, 0.16f));
    gfx_draw_rectangle_rounded((GfxRectangle){page_x, page_top, page_w, page_h}, 0.012f, 8, paper);
    gfx_draw_rectangle_rounded_lines((GfxRectangle){page_x, page_top, page_w, page_h}, 0.012f, 8,
                                     ResolveHlGroup(SV_LIT("Border")));
    ed_resize_office_viewport(&g_editor, pane->buffer_id, (int)(page_w), (int)(page_h));

    const OfficeDocument *doc = &office_sess->doc;
    int para_count = (int)doc->paragraphs.len;
    float pad = fmaxf(24.0f, page_w * 0.09f);
    float max_width = fmaxf(50.0f, page_w - 2.0f * pad);
    float body_size = office_sess->base_font_pt * office_sess->zoom;

    int cp = office_max(0, office_min(office_sess->cursor_para, para_count - 1));
    // The footer needs the wrapped height of every paragraph. Reuse those
    // wraps for scroll tracking and painting within this frame.
    EditorOfficeWrapLines *wraps = xcalloc((size_t)para_count, sizeof *wraps);
    for (int pi = 0; pi < para_count; ++pi) {
        const OfficePara *p = &doc->paragraphs.items[pi];
        WordWrapOfficeParagraph(p, max_width, body_size * OfficeHeadingMultiplier(p->heading_level), &wraps[pi]);
    }
    EditorOfficeWrapLines cursor_wrap = wraps[cp];
    int cursor_line_in_para = 0;
    for (int li = 0; li < (int)(cursor_wrap.len); li++) {
        if (cursor_wrap.items[(size_t)(li)].start > office_sess->cursor_col) break;
        cursor_line_in_para = li;
    }

    editor_office_set_cursor_wrap_lines(&g_editor, pane->buffer_id, cp, cursor_wrap.items, cursor_wrap.len);
    int para_delta = (office_sess->scroll_follow_last_cursor_para < 0)
                         ? para_count
                         : abs(cp - office_sess->scroll_follow_last_cursor_para);
    ed_set_office_scroll_follow_cursor_para(&g_editor, pane->buffer_id, cp);
    int steps_left = office_max(1, para_delta);
    int scroll_para = office_sess->scroll_para;
    int scroll_line = office_sess->scroll_line_in_para;
    bool cursor_before_scroll = (cp < scroll_para) || (cp == scroll_para && cursor_line_in_para < scroll_line);
    if (cursor_before_scroll) {
        for (; steps_left > 0 && !(scroll_para == cp && scroll_line <= cursor_line_in_para); steps_left--) {
            if (scroll_line > 0) {
                scroll_line--;
            } else if (scroll_para > 0) {
                scroll_para--;

                scroll_line = office_max(0, (int)wraps[scroll_para].len - 1);
            } else {
                break;
            }
        }
    } else {
        for (; steps_left > 0; steps_left--) {
            float used = 0.0f;
            bool found = false;
            for (int pi = scroll_para; pi < para_count; pi++) {
                const OfficePara *para = &doc->paragraphs.items[(size_t)(pi)];
                float lh = body_size * OfficeHeadingMultiplier(para->heading_level) * 1.35f;
                int start_li = (pi == scroll_para) ? scroll_line : 0;
                bool overflowed = false;
                for (int li = start_li; li < (int)(wraps[pi].len); li++) {
                    if (pi == cp && li == cursor_line_in_para) found = true;
                    used += lh;
                    if (used > page_h) {
                        overflowed = true;
                        break;
                    }
                }
                if (!overflowed && !found) {
                    used += OfficeParagraphExtraHeight(doc, para, max_width, body_size);
                    if (used > page_h) overflowed = true;
                }
                if (overflowed || found) break;
            }
            if (found || scroll_para >= cp) break;
            if (scroll_line + 1 < (int)(wraps[scroll_para].len)) {
                scroll_line++;
            } else if (scroll_para + 1 < para_count) {
                scroll_para++;
                scroll_line = 0;
            } else {
                break;
            }
        }
    }
    if (scroll_para != office_sess->scroll_para || scroll_line != office_sess->scroll_line_in_para) {
        ed_set_office_scroll(&g_editor, pane->buffer_id, scroll_para, scroll_line);
    }
    {
        float total_h = 0.0f, height_at_scroll = 0.0f;
        int words = 0;
        for (int pi = 0; pi < para_count; pi++) {
            const OfficePara *para = &doc->paragraphs.items[(size_t)(pi)];
            float plh = body_size * OfficeHeadingMultiplier(para->heading_level) * 1.35f;

            int line_count = (int)wraps[pi].len;
            float ph =
                plh * (float)(office_max(1, line_count)) + OfficeParagraphExtraHeight(doc, para, max_width, body_size);
            if (pi < scroll_para)
                height_at_scroll += ph;
            else if (pi == scroll_para)
                height_at_scroll += plh * (float)(scroll_line);
            total_h += ph;
            bool in_word = false;
            for (size_t ci = 0; ci < para->text.len; ++ci) {
                char ch = para->text.ptr[ci];
                bool space = ch == ' ' || ch == '\t' || ch == '\n';
                if (!space && !in_word) words++;
                in_word = !space;
            }
        }
        total_h = fmaxf(total_h, 1.0f);
        g_office_status.valid = true;
        g_office_status.buffer_id = pane->buffer_id;
        g_office_status.word_count = words;
        g_office_status.zoom = office_sess->zoom;
        g_office_status.total_height = total_h;
        g_office_status.visible_fraction = office_clamp(page_h / total_h, 0.02f, 1.0f);
        g_office_status.scroll_fraction = office_clamp(height_at_scroll / total_h, 0.0f, 1.0f);
        g_office_status.page_estimate = (int)(height_at_scroll / page_h) + 1;
        g_office_status.page_total_estimate = office_max(1, (int)(ceilf(total_h / page_h)));
        g_office_status.track = (GfxRectangle){ocx + ocw - 17.0f, content_y, 8.0f, content_h - 4.0f};
        g_office_status.max_width = max_width;
        g_office_status.body_size = body_size;
        float status_font_size = fmaxf(kMinFontSize, g_font_size - 2.0f);
        gfx_draw_rectangle((int)(x), (int)(office_footer_y), (int)(w), (int)(kOfficeFooterH),
                           ResolveHlGroup(SV_LIT("MenuBar")));
        gfx_draw_rectangle((int)(x), (int)(office_footer_y), (int)(w), 1, ResolveHlGroup(SV_LIT("Border")));

        char left_label[128];
        snprintf(left_label, sizeof left_label, "Page ~%d of ~%d    %d words    English (US)",
                 g_office_status.page_estimate, g_office_status.page_total_estimate, words);
        gfx_draw_text_ex(g_font, left_label,
                         (GfxVector2){x + 12.0f, office_footer_y + (kOfficeFooterH - status_font_size) / 2.0f},
                         status_font_size, 0, ResolveHlGroup(SV_LIT("MutedFg")));
        int zoom_pct = (int)(lroundf(g_office_status.zoom * 100.0f));

        char pct_label[32];
        snprintf(pct_label, sizeof pct_label, "%d%%", zoom_pct);
        float pct_w = gfx_measure_text_ex(g_font, pct_label, status_font_size, 0).x;
        float pct_x = x + w - 12.0f - pct_w;
        gfx_draw_text_ex(g_font, pct_label,
                         (GfxVector2){pct_x, office_footer_y + (kOfficeFooterH - status_font_size) / 2.0f},
                         status_font_size, 0, ResolveHlGroup(SV_LIT("MutedFg")));
        const float kSliderW = 90.0f, kZoomMin = 0.5f, kZoomMax = 2.0f;
        GfxRectangle slider = {pct_x - kSliderW - 16.0f, office_footer_y + kOfficeFooterH / 2.0f - 2.0f, kSliderW,
                               4.0f};
        gfx_draw_rectangle_rounded(slider, 0.5f, 4, ResolveHlGroup(SV_LIT("Border")));
        float zfrac = office_clamp((g_office_status.zoom - kZoomMin) / (kZoomMax - kZoomMin), 0.0f, 1.0f);
        GfxVector2 thumb_c = {slider.x + slider.width * zfrac, slider.y + slider.height / 2.0f};
        gfx_draw_circle((int)(thumb_c.x), (int)(thumb_c.y), 6.0f, ResolveHlGroup(SV_LIT("Accent")));
        GfxRectangle slider_hit = {slider.x - 6.0f, slider.y - 8.0f, slider.width + 12.0f, 20.0f};
        GfxVector2 zmouse = gfx_get_mouse_position();
        if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT) && gfx_check_collision_point_rec(zmouse, slider_hit)) {
            g_office_zoom_drag = true;
        }
        if (g_office_zoom_drag) {
            if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) {
                float f = office_clamp((zmouse.x - slider.x) / slider.width, 0.0f, 1.0f);
                float target = kZoomMin + f * (kZoomMax - kZoomMin);
                if (g_office_status.zoom > 0.001f) ed_set_office_zoom(&g_editor, target / g_office_status.zoom);
            } else {
                g_office_zoom_drag = false;
            }
        }
    }
    gfx_begin_scissor_mode((int)(page_x), (int)(page_top), (int)(page_w), (int)(page_h));
    GfxColor text_color = office_sess->theme_colors ? ResolveHlGroup(SV_LIT("Normal")) : (GfxColor){0, 0, 0, 255};
    GfxColor sel_color = ResolveHlGroup(SV_LIT("AccentTint"));
    bool office_visual =
        is_active && ed_current_mode(&g_editor) == EDITOR_MODE_OFFICE_VISUAL && office_sess->has_selection;
    int sel_pa = 0, sel_ca = 0, sel_pb = 0, sel_cb = 0;
    if (office_visual) {
        int ap = office_sess->sel_anchor_para, ac = office_sess->sel_anchor_col;
        int ccp = office_sess->cursor_para, ccc = office_sess->cursor_col;
        if (ap < ccp || (ap == ccp && ac <= ccc)) {
            sel_pa = ap;
            sel_ca = ac;
            sel_pb = ccp;
            sel_cb = ccc;
        } else {
            sel_pa = ccp;
            sel_ca = ccc;
            sel_pb = ap;
            sel_cb = ac;
        }
    }
    const bool office_insert = is_active && ed_current_mode(&g_editor) == EDITOR_MODE_OFFICE_INSERT;
    float draw_y = page_top + pad * 0.75f;
    for (int pi = scroll_para; pi < para_count && draw_y < page_top + page_h - pad * 0.5f; pi++) {
        const OfficePara *para = &doc->paragraphs.items[(size_t)(pi)];
        float size = body_size * OfficeHeadingMultiplier(para->heading_level);
        float lh = size * 1.35f;

        int source_cursor = office_insert && pi == cp ? office_sess->cursor_col : -1;
        EditorOfficeWrapLines wl_local = wraps[pi];
        int start_li = (pi == scroll_para) ? scroll_line : 0;
        for (int li = start_li; li < (int)(wl_local.len); li++) {
            if (draw_y > page_top + page_h - pad * 0.5f) break;
            const OfficeWrapLine line = wl_local.items[(size_t)(li)];

            OfficeFormatRunList runs = {0};
            BuildOfficeDisplayRuns(para, line.start, line.end, source_cursor >= 0, office_sess->cursor_col, &runs);
            float line_x = page_x + pad;
            if (para->align == DOC_ALIGN_CENTER || para->align == DOC_ALIGN_RIGHT) {

                float total_w = measure_runs(office_sess, para, source_cursor, &runs, size);
                line_x = para->align == DOC_ALIGN_CENTER ? page_x + (page_w - total_w) / 2.0f
                                                         : page_x + page_w - pad - total_w;
            }
            if (para->list_kind == DOC_LIST_BULLET && li == 0) {
                gfx_draw_text_ex(*OfficeFontFor(&(DocFormat){0}), "\xE2\x80\xA2 ", (GfxVector2){line_x, draw_y}, size,
                                 0, text_color);
                line_x += gfx_measure_text_ex(*OfficeFontFor(&(DocFormat){0}), "\xE2\x80\xA2 ", size, 0).x;
            } else if (para->list_kind == DOC_LIST_NUMBERED && li == 0) {
                int num = 1;
                for (int k = pi - 1; k >= 0 && doc->paragraphs.items[(size_t)(k)].list_kind == DOC_LIST_NUMBERED; k--)
                    num++;

                char marker[32];
                snprintf(marker, sizeof marker, "%d. ", num);
                gfx_draw_text_ex(*OfficeFontFor(&(DocFormat){0}), marker, (GfxVector2){line_x, draw_y}, size, 0,
                                 text_color);
                line_x += gfx_measure_text_ex(*OfficeFontFor(&(DocFormat){0}), marker, size, 0).x;
            }
            if (office_visual && pi >= sel_pa && pi <= sel_pb) {
                int hl_start = (pi == sel_pa) ? sel_ca : 0;
                int hl_end = (pi == sel_pb) ? sel_cb : (int)(para->text.len);
                hl_start = office_max(hl_start, line.start);
                hl_end = office_min(hl_end, line.end);
                if (hl_end > hl_start) {

                    float hl_x0 = line_x + measure_range(office_sess, para, source_cursor, line.start, hl_start, size);
                    float hl_w = measure_range(office_sess, para, source_cursor, hl_start, hl_end, size);
                    gfx_draw_rectangle((int)(hl_x0), (int)(draw_y), (int)(hl_w), (int)(size), sel_color);
                }
            }
            float run_x = line_x;
            bool cursor_on_rendered_math = false;
            float rendered_math_cursor_x = 0.0f, rendered_math_cursor_w = 0.0f, rendered_math_cursor_h = size;

            for (size_t ri = 0; ri < runs.len; ++ri) {
                const OfficeFormatRun r = runs.items[ri];
                Str t = run_text(para, r);
                float math_height = size;
                float run_size = run_size_for(office_sess, r, size);
                float run_y = draw_y;
                if (r.fmt.superscript)
                    run_y -= size * 0.3f;
                else if (r.fmt.subscript)
                    run_y += size * 0.25f;
                GfxColor run_color =
                    r.fmt.has_color ? (GfxColor){r.fmt.color_r, r.fmt.color_g, r.fmt.color_b, 255} : text_color;
                float rw;
                if (r.fmt.math && !math_source_is_active(para, source_cursor, r)) {

                    MathLayoutResult ml = {0};
                    LayoutMathExpression(str_view(&t), run_size, false, &ml);
                    if (r.fmt.has_highlight) {
                        gfx_draw_rectangle((int)(run_x), (int)(run_y), (int)(ml.width), (int)(ml.height),
                                           (GfxColor){r.fmt.highlight_r, r.fmt.highlight_g, r.fmt.highlight_b, 255});
                    }
                    DrawMathLayout(run_x, run_y, &ml, run_color);
                    rw = ml.width;

                    math_height = ml.height;
                    ui_math_layout_free(&ml);
                } else {
                    const GfxFont f = *OfficeFontFor(&r.fmt);
                    rw = gfx_measure_text_ex(f, str_cstr(&t), run_size, 0).x;
                    if (r.fmt.has_highlight) {
                        gfx_draw_rectangle((int)(run_x), (int)(draw_y), (int)(rw), (int)(size),
                                           (GfxColor){r.fmt.highlight_r, r.fmt.highlight_g, r.fmt.highlight_b, 255});
                    }
                    gfx_draw_text_ex(f, str_cstr(&t), (GfxVector2){run_x, run_y}, run_size, 0, run_color);
                    if (r.fmt.underline || r.fmt.strike) {
                        float uy = run_y + (r.fmt.strike ? run_size * 0.5f : run_size * 0.95f);
                        gfx_draw_line_ex((GfxVector2){run_x, uy}, (GfxVector2){run_x + rw, uy}, 1.0f, run_color);
                    }
                }
                const bool cursor_in_run = office_sess->cursor_col >= r.start && office_sess->cursor_col <= r.end;
                const bool cursor_on_delimiter = r.dollar_delimited_math && office_sess->cursor_col >= r.start - 1 &&
                                                 office_sess->cursor_col <= r.end;
                if (is_active && pi == cp && li == cursor_line_in_para && !office_insert && r.fmt.math &&
                    (cursor_in_run || cursor_on_delimiter)) {
                    cursor_on_rendered_math = true;
                    rendered_math_cursor_x = run_x;
                    rendered_math_cursor_w = rw;

                    rendered_math_cursor_h = fmaxf(size, math_height);
                }
                str_free(&t);
                run_x += rw;
            }
            array_free(&runs);
            if (is_active && pi == cp && li == cursor_line_in_para) {
                if (cursor_on_rendered_math) {
                    gfx_draw_rectangle_lines((int)(rendered_math_cursor_x - 2.0f), (int)(draw_y - 2.0f),
                                             (int)(rendered_math_cursor_w + 4.0f), (int)(rendered_math_cursor_h + 4.0f),
                                             text_color);
                } else {

                    float cursor_x = line_x + measure_range(office_sess, para, source_cursor, line.start,
                                                            office_sess->cursor_col, size);
                    if (office_insert) {
                        gfx_draw_rectangle((int)(cursor_x), (int)(draw_y), 2, (int)(size), text_color);
                    } else {
                        int next_col = office_min((int)(para->text.len), office_sess->cursor_col + 1);

                        OfficeFormatRunList at_cursor = {0};
                        BuildOfficeDisplayRuns(para, office_sess->cursor_col, next_col, false, office_sess->cursor_col,
                                               &at_cursor);
                        bool has_char = at_cursor.len && at_cursor.items[0].end > at_cursor.items[0].start;
                        OfficeFormatRun r = has_char ? at_cursor.items[0] : (OfficeFormatRun){0};
                        Str t = has_char ? run_text(para, r) : (Str){0};
                        float block_w = has_char ? fmaxf(4, run_width(office_sess, para, source_cursor, r, &t, size))
                                                 : size * 0.55f;
                        gfx_draw_rectangle((int)(cursor_x), (int)(draw_y), (int)(block_w), (int)(size),
                                           gfx_fade(text_color, 0.55f));

                        if (has_char && !r.fmt.math) {
                            float run_size2 = run_size_for(office_sess, r, size);
                            float ry2 = draw_y;
                            if (r.fmt.superscript)
                                ry2 -= size * 0.3f;
                            else if (r.fmt.subscript)
                                ry2 += size * 0.25f;
                            gfx_draw_text_ex(*OfficeFontFor(&r.fmt), str_cstr(&t), (GfxVector2){cursor_x, ry2},
                                             run_size2, 0, paper);
                        }

                        str_free(&t);
                        array_free(&at_cursor);
                    }
                }
            }
            draw_y += lh;
        }
        if (para->table_ref >= 0 && para->table_ref < (int)(doc->tables.len)) {
            const OfficeTable tbl = doc->tables.items[(size_t)(para->table_ref)];
            bool in_this_table = office_sess->in_table_edit == para->table_ref;
            float cell_font = body_size * 0.85f;
            float cell_h = cell_font + 12.0f;
            float col_w = tbl.cols > 0 ? fmaxf(50.0f, max_width / (float)(tbl.cols)) : max_width;
            const GfxFont cell_fontobj = *OfficeFontFor(&(DocFormat){0});
            for (int r = 0; r < tbl.rows; r++) {
                float ry = draw_y;
                if (ry <= page_top + page_h - pad * 0.5f) {
                    for (int c = 0; c < tbl.cols; c++) {
                        float cx = page_x + pad + col_w * (float)(c);
                        bool cell_active = is_active && in_this_table && r == office_sess->table_cursor_row &&
                                           c == office_sess->table_cursor_col;
                        gfx_draw_rectangle((int)(cx), (int)(ry), (int)(col_w), (int)(cell_h),
                                           cell_active ? ResolveHlGroup(SV_LIT("AccentTint"))
                                                       : ResolveHlGroup(SV_LIT("MenuBar")));
                        gfx_draw_rectangle_lines((int)(cx), (int)(ry), (int)(col_w), (int)(cell_h),
                                                 ResolveHlGroup(SV_LIT("Border")));

                        const Str *full = office_table_cell(&tbl, r, c);
                        Str shown = full ? str_from(str_view(full)) : (Str){0};
                        while (shown.len &&
                               gfx_measure_text_ex(cell_fontobj, str_cstr(&shown), cell_font, 0).x > col_w - 8)
                            str_truncate(&shown, shown.len - 1);
                        gfx_draw_text_ex(cell_fontobj, str_cstr(&shown),
                                         (GfxVector2){cx + 4.0f, ry + (cell_h - cell_font) / 2.0f}, cell_font, 0,
                                         text_color);

                        str_free(&shown);
                        if (cell_active && office_sess->table_cell_editing && full) {
                            int cc = office_max(0, office_min(office_sess->table_cell_col, (int)full->len));
                            Str prefix = str_from((StrView){full->ptr, (size_t)cc});
                            float cur_x = cx + 4 + gfx_measure_text_ex(cell_fontobj, str_cstr(&prefix), cell_font, 0).x;
                            str_free(&prefix);
                            gfx_draw_rectangle((int)(cur_x), (int)(ry), 2, (int)(cell_h), text_color);
                        }
                    }
                }
                draw_y += cell_h;
            }
            draw_y += 8.0f;
        }
        if (para->image_ref >= 0 && para->image_ref < (int)(doc->images.len)) {
            const OfficeImage img = doc->images.items[(size_t)(para->image_ref)];
            const GfxTexture2D *tex = GetOrLoadOfficeImageTexture(pane->buffer_id, para->image_ref, &img);
            if (tex && img.natural_w > 0 && img.natural_h > 0) {
                float draw_w = (float)(img.natural_w);
                float draw_h = (float)(img.natural_h);
                if (draw_w > max_width) {
                    float scale = max_width / draw_w;
                    draw_w *= scale;
                    draw_h *= scale;
                }
                if (draw_y <= page_top + page_h - pad * 0.5f) {
                    gfx_draw_texture_pro(*tex,
                                         (GfxRectangle){0.0f, 0.0f, (float)(img.natural_w), (float)(img.natural_h)},
                                         (GfxRectangle){page_x + pad, draw_y, draw_w, draw_h}, (GfxVector2){0.0f, 0.0f},
                                         0.0f, (GfxColor)GFX_WHITE_INIT);
                }
                draw_y += draw_h + 8.0f;
            }
        }
    }
    gfx_end_scissor_mode();
    {
        const GfxRectangle track = g_office_status.track;
        gfx_draw_rectangle_rounded(track, 0.5f, 6, ResolveHlGroup(SV_LIT("MenuBar")));
        float thumb_h = fmaxf(24.0f, track.height * g_office_status.visible_fraction);
        float thumb_y = track.y + (track.height - thumb_h) * g_office_status.scroll_fraction;
        g_office_status.thumb = (GfxRectangle){track.x, thumb_y, track.width, thumb_h};
        bool hovered = gfx_check_collision_point_rec(
            gfx_get_mouse_position(), (GfxRectangle){track.x - 2, track.y, track.width + 4, track.height});
        gfx_draw_rectangle_rounded(g_office_status.thumb, 0.5f, 6,
                                   hovered || g_office_scroll_drag.active ? ResolveHlGroup(SV_LIT("MutedFg"))
                                                                          : (GfxColor){189, 193, 198, 255});
    }

    for (int pi = 0; pi < para_count; ++pi)
        array_free(&wraps[pi]);
    free(wraps);
    draw_dropdowns(bar, content_y, row_h, font_size);
    DrawPaneBorder(x, y, w, h, is_active);
    return;
}
