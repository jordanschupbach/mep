#include "ui_pane_internal.h"
#include "formula.h"

static int sheet_min(int a, int b) {
    return a < b ? a : b;
}
static int sheet_max(int a, int b) {
    return a > b ? a : b;
}
typedef struct {
    const Sheet *sh;
    const SheetSession *session;
    int id;
    bool csv;
    float char_w, line_h, pad_x, pad_y;
} SheetDraw;

static Str cell_text(const SheetDraw *ctx, int row, int col, SheetValue *out) {
    const Cell *cell = sheet_find_cell(ctx->sh, row, col);
    if (!cell) return (Str){0};
    SheetValue v = ed_evaluate_sheet_cell(&g_editor, ctx->id, row, col);
    Str text = ctx->csv && cell->kind == SHEET_CELL_NUMBER ? str_from(str_view(&cell->raw)) : sheet_format_value(&v);
    if (out)
        *out = v;
    else
        sheet_value_free(&v);
    return text;
}

static int widest_line(StrView text) {
    int widest = 0;
    for (size_t start = 0; start < text.len;) {
        size_t end = start;
        while (end < text.len && text.ptr[end] != '\n')
            ++end;
        widest = sheet_max(widest, sheet_text_columns((StrView){text.ptr + start, end - start}));
        start = end + 1;
    }
    return widest;
}

static bool fit_columns(const SheetDraw *ctx, int first, int last, int cap, bool skip_empty) {
    const Sheet *sh = ctx->sh;
    const SheetSession *sheet_sess = ctx->session;
    float cell_char_w = ctx->char_w;
    const SheetView *fv = ed_sheet_view_for(&g_editor, ctx->id);
    if (!fv) return false;
    const int display_rows = sheet_display_count(fv);
    const float zoom = fmaxf(0.01f, sheet_sess->zoom);
    bool sampled = false;
    for (int c = first; c <= last; c++) {

        Str letters = formula_column_index_to_letters(c);
        int widest = (int)letters.len + 2;
        str_free(&letters);
        bool any = false;
        int scanned = 0;
        for (int d = 0; d < display_rows; d++) {
            if (scanned >= kSheetAutofitScanRows) {
                sampled = true;
                break;
            }
            const int row = sheet_row_at_display(fv, d);
            if (row < 0) continue;
            scanned++;
            if (!sheet_find_cell(sh, row, c)) continue;
            any = true;

            Str text = cell_text(ctx, row, c, NULL);
            widest = sheet_max(widest, widest_line(str_view(&text)));
            str_free(&text);
        }
        if (skip_empty && !any) continue;
        int px = (int)(ceilf((float)(widest)*cell_char_w / zoom)) + kSheetFitPadding;
        if (cap > 0) px = sheet_max(kSheetOpenFitMinWidth, sheet_min(px, cap));
        ed_sheet_set_column_width(&g_editor, ctx->id, c, px);
    }
    return sampled;
}
static bool fit_row(const SheetDraw *ctx, const SheetView *fv, int row) {
    float zoom = fmaxf(0.01f, ctx->session->zoom);
    int lines = 1;
    SheetGeom geom = sheet_make_geom(fv, zoom);
    for (int c = 0; c <= ctx->sh->max_col; ++c) {
        if (!sheet_find_cell(ctx->sh, row, c)) continue;
        int cols = sheet_max(1, (int)(((float)(sheet_col_width(&geom, c)) - 2 * ctx->pad_x) / ctx->char_w));
        Str text = cell_text(ctx, row, c, NULL);
        lines = sheet_max(lines, sheet_wrapped_line_count(str_view(&text), cols));
        str_free(&text);
    }
    float px = ((float)(sheet_min(lines, 40)) * ctx->line_h + 2 * ctx->pad_y) / zoom;
    ed_sheet_set_row_height_px(&g_editor, ctx->id, row, lines <= 1 ? kSheetRowHeight : (int)ceilf(px));
    return lines > 1;
}

static void fit_sheet(const SheetDraw *ctx) {
    const Sheet *sh = ctx->sh;
    SheetView *first_view = ed_sheet_view_mutable(&g_editor, ctx->id);
    if (first_view && !first_view->fitted) {
        first_view->fitted = true;
        fit_columns(ctx, 0, sheet_min(sh->max_col, kSheetAutofitMaxCols - 1), kSheetOpenFitMaxWidth, true);
    }

    SheetSession *fit = ed_get_sheet_mutable(&g_editor, ctx->id);
    if (fit && fit->autofit_pending) {
        fit->autofit_pending = false;
        const int only = fit->autofit_request;
        const int first = only < 0 ? 0 : only;
        const int last = only < 0 ? sheet_min(sh->max_col, first + kSheetAutofitMaxCols - 1) : only;
        const bool sampled = fit_columns(ctx, first, last, 0, false);

        Str letters = only < 0 ? (Str){0} : formula_column_index_to_letters(only);
        Str note = only < 0 ? str_printf("autofit: %d columns", last - first + 1)
                            : str_printf("autofit: column %s", str_cstr(&letters));
        str_free(&letters);
        if (sampled) str_appendf(&note, " (widest of the first %d rows)", kSheetAutofitScanRows);
        ed_notify(&g_editor, str_view(&note), EDITOR_NOTIFY_INFO);
        str_free(&note);
    }
    if (fit && fit->rowfit_pending) {
        fit->rowfit_pending = false;
        const SheetView *fv = ed_sheet_view_for(&g_editor, ctx->id);
        const int only = fit->rowfit_request;
        int fitted_rows = 0, tall_rows = 0;
        bool sampled = false;
        if (fv && only >= 0) {
            tall_rows += fit_row(ctx, fv, only);
            ++fitted_rows;
        } else if (fv) {
            const int display_rows = sheet_display_count(fv);
            for (int d = 0; d < display_rows; d++) {
                if (fitted_rows >= 20000) {
                    sampled = true;
                    break;
                }
                const int row = sheet_row_at_display(fv, d);
                if (row >= 0) {
                    tall_rows += fit_row(ctx, fv, row);
                    ++fitted_rows;
                }
            }
        }

        Str note = only >= 0 ? str_printf("row %d: fitted to its text", only + 1)
                             : str_printf("wrap: %d of %d rows need more than one line", tall_rows, fitted_rows);
        if (sampled) str_append(&note, SV_LIT(" (first 20000 rows)"));
        ed_notify(&g_editor, str_view(&note), EDITOR_NOTIFY_INFO);
        str_free(&note);
    }
}

typedef enum {
    NO_ACTION,
    SORT_ASC,
    SORT_DESC,
    CLEAR_SORT,
    FIT_COLUMN,
    FREEZE_COLUMN,
    COLUMN_STATS,
    TOGGLE_VALUE,
    APPLY_FILTER,
    CHECK_ALL,
    CHECK_NONE
} ColumnAction;
typedef struct {
    int bid, col;
    ColumnAction action;
    size_t index;
} ColumnClick;
typedef struct {
    Str label;
    ColumnAction action;
    bool separator, checked;
    size_t index;
} ColumnItem;
typedef ARRAY(ColumnItem) ColumnItems;
static void column_click(void *data) {
    const ColumnClick *c = data;
    int id = c->bid;
    switch (c->action) {
        case NO_ACTION: return;
        case SORT_ASC:
        case SORT_DESC: ed_sheet_sort_column(&g_editor, id, c->col, SHEET_SORT_AUTO, c->action == SORT_DESC); break;
        case CLEAR_SORT: ed_sheet_sort_clear(&g_editor, id); break;
        case FIT_COLUMN: ed_sheet_request_autofit(&g_editor, id, c->col); break;
        case FREEZE_COLUMN: {
            const SheetView *v = ed_sheet_view_for(&g_editor, id);
            ed_sheet_freeze(&g_editor, id, v ? v->freeze_rows : 0, c->col + 1);
            break;
        }
        case COLUMN_STATS: ed_sheet_report_stats(&g_editor, id, c->col); break;
        case APPLY_FILTER: ApplySheetColumnMenuFilter(id); return;
        case CHECK_ALL:
        case CHECK_NONE:
        case TOGGLE_VALUE: {
            SheetSession *s = ed_get_sheet_mutable(&g_editor, id);
            if (!s) return;
            if (c->action == TOGGLE_VALUE) {
                if (c->index < s->menu_checked.len) s->menu_checked.items[c->index] = !s->menu_checked.items[c->index];
            } else if (s->menu_checked.len)
                memset(s->menu_checked.items, c->action == CHECK_ALL, s->menu_checked.len);
            return;
        }
    }
    OpenSheetColumnMenu(id, -1);
}
static void column_item(ColumnItems *items, const char *label, ColumnAction action) {
    array_push(items, ((ColumnItem){.label = str_from(sv_from_cstr(label)), .action = action, .separator = !*label}));
}
static void consume_click(void *ctx) {
    (void)ctx;
}

void DrawSheetContent(const PaneFrame *pf, float content_y, float content_h) {
    const Pane *pane = pf->pane;
    float x = pf->x;
    float y = pf->y;
    float w = pf->w;
    float h = pf->h;
    bool is_active = pf->is_active;
    float font_size = pf->font_size;
    int bar_unit = pf->bar_unit;
    const SheetSession *sheet_sess = pf->sheet_sess;
    const float cell_font = fmaxf(6.0f, font_size * sheet_sess->zoom);
    ed_set_sheet_font_metrics(&g_editor, pane->buffer_id, gfx_measure_text_ex(g_font, "Mg", cell_font, 0).y,
                              gfx_measure_text_ex(g_font, "0", cell_font, 0).x);
    float bar_h = (float)(bar_unit);
    float grid_y = content_y + bar_h;
    float grid_h = content_h - bar_h;
    ed_resize_sheet_viewport(&g_editor, pane->buffer_id, (int)(w), (int)(grid_h));
    const Sheet *sh = &sheet_sess->wb.sheets.items[(size_t)(sheet_sess->active_sheet)];
    const SheetView *view = ed_sheet_view_for(&g_editor, pane->buffer_id);
    if (!view) {
        DrawPaneBorder(x, y, w, h, is_active);
        return;
    }
    const float cell_char_w = fmaxf(1.0f, gfx_measure_text_ex(g_font, "M", cell_font, 0).x);
    const float cell_line_h = roundf(cell_font * 1.2f);
    const float cell_pad_x = (float)(kSheetCellPadX)*sheet_sess->zoom;
    const float cell_pad_y = (float)(kSheetCellPadY)*sheet_sess->zoom;

    SheetDraw ctx = {
        sh,          sheet_sess,  pane->buffer_id, sv_eq_cstr(str_view(&sheet_sess->wb.source_format), "csv"),
        cell_char_w, cell_line_h, cell_pad_x,      cell_pad_y};
    fit_sheet(&ctx);
    const SheetGeom geom = sheet_make_geom(view, sheet_sess->zoom);
    const SheetPaneMetrics metrics = sheet_measure_pane(&geom, (int)(w), (int)(grid_h));
    SheetSession *sheet_mut = ed_get_sheet_mutable(&g_editor, pane->buffer_id);
    if (sheet_mut) {
        sheet_mut->grid_x = x;
        sheet_mut->grid_y = grid_y;
        sheet_mut->grid_w = w;
        sheet_mut->grid_h = grid_h;
    }
    gfx_draw_rectangle((int)(x), (int)(content_y), (int)(w), (int)(bar_h), ResolveHlGroup(SV_LIT("MenuBar")));

    const Cell *cur = sheet_find_cell(sh, sheet_sess->cursor_row, sheet_sess->cursor_col);
    StrView bar_text = sheet_sess->editing ? str_view(&sheet_sess->edit_buffer)
                       : cur               ? str_view(&cur->raw)
                                           : SV_LIT("");
    Str addr = formula_cell_address_to_string(sheet_sess->cursor_row, sheet_sess->cursor_col);
    str_append(&addr, SV_LIT("  "));
    GfxVector2 addr_sz = gfx_measure_text_ex(g_font, str_cstr(&addr), font_size, 0);
    str_truncate(&addr, addr.len - 2);
    gfx_draw_text_ex(g_font, str_cstr(&addr), (GfxVector2){x + 6, content_y + (bar_h - font_size) / 2.0f}, font_size, 0,
                     ResolveHlGroup(SV_LIT("Comment")));
    const float bar_text_x = x + 6 + addr_sz.x;
    DrawUiText(bar_text, (GfxVector2){bar_text_x, content_y + (bar_h - font_size) / 2.0f}, font_size,
               ResolveHlGroup(SV_LIT("Normal")), false);

    str_free(&addr);
    Str right_text = {0};
    if (sheet_sess->wb.sheets.len > 1)
        str_appendf(&right_text, "%s (%d/%zu)", str_cstr(&sh->name), sheet_sess->active_sheet + 1,
                    sheet_sess->wb.sheets.len);
    Str summary = sheet_view_summary(view);
    if (summary.len) str_appendf(&right_text, "%s%s", right_text.len ? "  |  " : "", str_cstr(&summary));
    str_free(&summary);
    if (view->filters.len || view->visible_rows != view->total_rows)
        str_appendf(&right_text, "%s%d of %d rows", right_text.len ? "  |  " : "", view->visible_rows,
                    view->total_rows);
    if (right_text.len) {
        GfxVector2 rt = gfx_measure_text_ex(g_font, str_cstr(&right_text), font_size, 0);
        gfx_draw_text_ex(g_font, str_cstr(&right_text),
                         (GfxVector2){x + w - rt.x - 6, content_y + (bar_h - font_size) / 2.0f}, font_size, 0,
                         ResolveHlGroup(SV_LIT("Comment")));
    }

    str_free(&right_text);
    gfx_begin_scissor_mode((int)(x), (int)(grid_y), (int)(w), (int)(grid_h));
    GfxColor header_row_bg = ResolveHlGroup(SV_LIT("MenuBar"));
    GfxColor text_color = ResolveHlGroup(SV_LIT("Normal"));
    GfxColor cursor_bg = ResolveHlGroup(SV_LIT("Visual"));
    GfxColor sel_bg = (GfxColor){cursor_bg.r, cursor_bg.g, cursor_bg.b, 90};
    GfxColor grid_line = (GfxColor){text_color.r, text_color.g, text_color.b, 40};
    const float header_w = (float)(metrics.header_w);
    const float col_header_h = (float)(metrics.col_header_h);

    SheetRowSlotList row_slots = {0};
    SheetColSlotList col_slots = {0};
    BuildSheetSlots(sheet_sess, view, &geom, &metrics, x, grid_y, w, grid_h, &row_slots, &col_slots);
    if (sheet_mut) {
        int last = 0;
        for (size_t i = 0; i < row_slots.len; ++i)
            last = sheet_max(last, row_slots.items[i].row);
        sheet_mut->last_row_drawn = last;
    }
    gfx_draw_rectangle((int)(x), (int)(grid_y), (int)(w), (int)(col_header_h), header_row_bg);
    for (size_t cs_i = 0; cs_i < col_slots.len; ++cs_i) {
        const SheetColSlot cs = col_slots.items[cs_i];

        Str letters = formula_column_index_to_letters(cs.col);
        if (view->sort.col == cs.col && view->sort.kind != SHEET_SORT_NONE)
            str_append(&letters, view->sort.descending ? SV_LIT(" v") : SV_LIT(" ^"));
        for (size_t i = 0; i < view->filters.len; ++i)
            if (view->filters.items[i].col == cs.col) {
                str_append(&letters, SV_LIT(" *"));
                break;
            }
        if (is_active && cs.col == sheet_sess->cursor_col) {
            gfx_draw_rectangle((int)(cs.x), (int)(grid_y), (int)(cs.w), (int)(col_header_h),
                               (GfxColor){cursor_bg.r, cursor_bg.g, cursor_bg.b, 120});
        }
        GfxVector2 sz = gfx_measure_text_ex(g_font, str_cstr(&letters), cell_font, 0);
        gfx_draw_text_ex(g_font, str_cstr(&letters),
                         (GfxVector2){cs.x + (cs.w - sz.x) / 2.0f, grid_y + (col_header_h - cell_font) / 2.0f},
                         cell_font, 0, text_color);
        str_free(&letters);
    }
    gfx_draw_rectangle((int)(x), (int)(grid_y + col_header_h), (int)(header_w), (int)(grid_h - col_header_h),
                       header_row_bg);
    for (size_t rs_i = 0; rs_i < row_slots.len; ++rs_i) {
        const SheetRowSlot rs = row_slots.items[rs_i];
        if (rs.row < 0) continue;
        if (is_active && rs.row == sheet_sess->cursor_row) {
            gfx_draw_rectangle((int)(x), (int)(rs.y), (int)(header_w), (int)(rs.h),
                               (GfxColor){cursor_bg.r, cursor_bg.g, cursor_bg.b, 120});
        }

        char rownum[32];
        snprintf(rownum, sizeof rownum, "%d", rs.row + 1);
        GfxVector2 sz = gfx_measure_text_ex(g_font, rownum, cell_font, 0);
        gfx_draw_text_ex(g_font, rownum,
                         (GfxVector2){x + header_w - sz.x - cell_pad_x, rs.y + (rs.h - cell_font) / 2.0f}, cell_font, 0,
                         text_color);
    }
    bool sheet_visual =
        is_active && ed_current_mode(&g_editor) == EDITOR_MODE_SHEET_VISUAL && sheet_sess->has_selection;
    int sel_c0 = 0, sel_c1 = -1;
    if (sheet_visual) {
        sel_c0 = sheet_min(sheet_sess->sel_anchor_col, sheet_sess->cursor_col);
        sel_c1 = sheet_max(sheet_sess->sel_anchor_col, sheet_sess->cursor_col);
    }
    const GfxColor header_text = ResolveHlGroup(SV_LIT("ProjectLabel"));
    const GfxColor accent = ResolveHlGroup(SV_LIT("BorderActive"));
    const GfxColor header_band = (GfxColor){accent.r, accent.g, accent.b, 70};
    const GfxColor stripe = (GfxColor){text_color.r, text_color.g, text_color.b, 14};
    const GfxColor faint_line = (GfxColor){text_color.r, text_color.g, text_color.b, 16};
    for (size_t rs_i = 0; rs_i < row_slots.len; ++rs_i) {
        const SheetRowSlot rs = row_slots.items[rs_i];
        if (rs.row < 0) continue;
        const bool row_in_sel = sheet_visual && sheet_display_range_contains(view, sheet_sess->sel_anchor_row,
                                                                             sheet_sess->cursor_row, rs.row);
        const bool header_row = rs.disp < view->freeze_rows;
        const bool row_in_data = rs.row <= sh->max_row;
        const int lines_fit = sheet_max(1, (int)((rs.h - 2.0f * cell_pad_y) / cell_line_h));
        for (size_t cs_i = 0; cs_i < col_slots.len; ++cs_i) {
            const SheetColSlot cs = col_slots.items[cs_i];
            const bool is_cursor = is_active && rs.row == sheet_sess->cursor_row && cs.col == sheet_sess->cursor_col;
            const bool in_sel = row_in_sel && cs.col >= sel_c0 && cs.col <= sel_c1;
            const bool in_data = row_in_data && cs.col <= sh->max_col;
            if (is_cursor) {
                gfx_draw_rectangle((int)(cs.x), (int)(rs.y), (int)(cs.w), (int)(rs.h), cursor_bg);
            } else if (in_sel) {
                gfx_draw_rectangle((int)(cs.x), (int)(rs.y), (int)(cs.w), (int)(rs.h), sel_bg);
            } else if (header_row && in_data) {
                gfx_draw_rectangle((int)(cs.x), (int)(rs.y), (int)(cs.w), (int)(rs.h), header_band);
            } else if (in_data && ((rs.disp - view->freeze_rows) % 2) == 1) {
                gfx_draw_rectangle((int)(cs.x), (int)(rs.y), (int)(cs.w), (int)(rs.h), stripe);
            }
            if (sheet_find_cell(sh, rs.row, cs.col)) {

                SheetValue v = {0};
                Str text = cell_text(&ctx, rs.row, cs.col, &v);
                int avail_cols = (int)((cs.w - 2 * cell_pad_x) / cell_char_w);
                StrList lines = {0};
                sheet_layout_cell_text(str_view(&text), avail_cols, lines_fit, &lines);
                str_free(&text);
                GfxColor cell_color = v.kind == SHEET_CELL_ERROR ? ResolveHlGroup(SV_LIT("ErrorText"))
                                      : header_row               ? header_text
                                                                 : text_color;
                const bool right = v.kind == SHEET_CELL_NUMBER && !header_row;
                float ty = lines_fit > 1 ? rs.y + cell_pad_y : rs.y + (rs.h - cell_font) / 2.0f;

                for (size_t li = 0; li < lines.len; ++li) {
                    StrView line = str_view(&lines.items[li]);
                    const float tx = right ? cs.x + cs.w - cell_pad_x - (float)(sheet_text_columns(line)) * cell_char_w
                                           : cs.x + cell_pad_x;
                    DrawUiText(line, (GfxVector2){tx, ty}, cell_font, cell_color, false);
                    ty += cell_line_h;
                }

                strlist_free(&lines);
                sheet_value_free(&v);
            }
            gfx_draw_rectangle_lines((int)(cs.x), (int)(rs.y), (int)(cs.w), (int)(rs.h),
                                     in_data ? grid_line : faint_line);
        }
    }
    if (is_active && sheet_sess->editing) {
        const SheetRowSlot *er = NULL;
        const SheetColSlot *ec = NULL;

        for (size_t i = 0; i < row_slots.len; ++i)
            if (row_slots.items[i].row == sheet_sess->cursor_row) er = &row_slots.items[i];
        for (size_t i = 0; i < col_slots.len; ++i)
            if (col_slots.items[i].col == sheet_sess->cursor_col) ec = &col_slots.items[i];
        if (er && ec) {
            StrView et = str_view(&sheet_sess->edit_buffer);
            ARRAY(StrView) chars = {0};
            int caret_chars = 0;
            for (size_t i = 0; i < et.len;) {
                size_t n = 1;
                while (i + n < et.len && ((unsigned char)et.ptr[i + n] & 0xc0) == 0x80)
                    ++n;
                if ((int)i < sheet_sess->edit_cursor) ++caret_chars;
                StrView ch = et.ptr[i] == '\n' ? SV_LIT("⏎") : (StrView){et.ptr + i, n};
                array_push(&chars, ch);
                i += n;
            }
            int total = (int)chars.len;
            const float caret_room = 3.0f;
            const float max_w = fmaxf(ec->w, x + w - ec->x);
            const float want_w = (float)(total)*cell_char_w + 2.0f * cell_pad_x + caret_room;
            const float box_w = fminf(max_w, fmaxf(ec->w, want_w));
            const int visible = sheet_max(1, (int)((box_w - 2.0f * cell_pad_x - caret_room) / cell_char_w));
            const int first = sheet_max(0, caret_chars - visible);

            Str shown = {0};
            for (int i = first; i < total && i < first + visible; ++i)
                str_append(&shown, chars.items[i]);
            array_free(&chars);
            const GfxRectangle box = {ec->x, er->y, box_w, er->h};
            gfx_draw_rectangle((int)(box.x), (int)(box.y), (int)(box.width), (int)(box.height),
                               ResolveHlGroup(SV_LIT("CursorLine")));
            const GfxColor edit_border = ResolveHlGroup(SV_LIT("BorderActive"));
            gfx_draw_rectangle_lines_ex(box, 2.0f, edit_border);
            const float lines_room = (er->h - 2.0f * cell_pad_y) / cell_line_h;
            const float ty = lines_room >= 2.0f ? er->y + cell_pad_y : er->y + (er->h - cell_font) / 2.0f;
            const float tx = box.x + cell_pad_x;

            DrawUiText(str_view(&shown), (GfxVector2){tx, ty}, cell_font, text_color, false);
            str_free(&shown);
            const float caret_x = tx + (float)(caret_chars - first) * cell_char_w;
            gfx_draw_rectangle((int)(caret_x), (int)(ty), 2, (int)(cell_font), text_color);
            SheetSession *es = ed_get_sheet_mutable(&g_editor, pane->buffer_id);
            if (es) {
                es->edit_box_x = box.x;
                es->edit_box_y = box.y;
                es->edit_box_w = box.width;
                es->edit_box_h = box.height;
                es->edit_text_x = tx;
                es->edit_char_w = cell_char_w;
                es->edit_first_char = first;
            }
        }
    }
    if (metrics.frozen_h > 0) {
        gfx_draw_rectangle((int)(x), (int)(grid_y + col_header_h + (float)(metrics.frozen_h)) - 1, (int)(w), 1,
                           text_color);
    }
    if (metrics.frozen_w > 0) {
        gfx_draw_rectangle((int)(x + header_w + (float)(metrics.frozen_w)) - 1, (int)(grid_y), 1, (int)(grid_h),
                           text_color);
    }
    gfx_end_scissor_mode();
    if (sheet_sess->header_menu_col >= 0) {
        const int menu_col = sheet_sess->header_menu_col;
        float anchor_x = x + (float)(metrics.header_w);
        bool anchored = false;
        for (size_t cs_i = 0; cs_i < col_slots.len; ++cs_i) {
            const SheetColSlot cs = col_slots.items[cs_i];
            if (cs.col == menu_col) {
                anchor_x = cs.x;
                anchored = true;
            }
        }
        if (!anchored) {
            OpenSheetColumnMenu(pane->buffer_id, -1);
        } else {
            const float item_h = font_size + 8.0f;
            const int kFixedMenuRows = 10;
            const float kSeparators = 3.0f * 7.0f;
            const float menu_budget = (y + h) - (grid_y + (float)(metrics.col_header_h)) - 12.0f;
            const int budget_rows = (int)((menu_budget - kSeparators) / item_h);
            const int room_for_values = sheet_max(0, budget_rows - kFixedMenuRows);
            const int value_rows = sheet_min(room_for_values, (int)(sheet_sess->menu_values.len));
            const bool values_clipped =
                value_rows < (int)(sheet_sess->menu_values.len) || sheet_sess->menu_values_truncated;
            SheetSession *ms = ed_get_sheet_mutable(&g_editor, pane->buffer_id);
            if (ms) {
                const int max_scroll = sheet_max(0, (int)(ms->menu_values.len) - value_rows);
                if (PointInRect(gfx_get_mouse_position(), &(GfxRectangle){x, grid_y, w, grid_h})) {
                    const float wheel = gfx_get_mouse_wheel_move_v().y;
                    if (wheel != 0.0f) ms->header_menu_scroll -= (int)(wheel) * 3;
                }
                ms->header_menu_scroll = sheet_max(0, sheet_min(ms->header_menu_scroll, max_scroll));
            }

            ColumnItems items = {0};
            int bid = pane->buffer_id;
            column_item(&items, "Sort ascending", SORT_ASC);
            column_item(&items, "Sort descending", SORT_DESC);
            column_item(&items, "Clear sort", CLEAR_SORT);
            column_item(&items, "", NO_ACTION);
            column_item(&items, "Autofit width", FIT_COLUMN);
            column_item(&items, "Freeze through this column", FREEZE_COLUMN);
            column_item(&items, "Column statistics", COLUMN_STATS);
            column_item(&items, "", NO_ACTION);
            for (int i = 0; i < value_rows; i++) {
                const size_t vi = (size_t)(sheet_sess->header_menu_scroll + i);
                if (vi >= sheet_sess->menu_values.len) break;

                Str label = str_printf("%s  (%d)", str_cstr(&sheet_sess->menu_values.items[vi].value),
                                       sheet_sess->menu_values.items[vi].count);
                bool checked = vi < sheet_sess->menu_checked.len && sheet_sess->menu_checked.items[vi];
                array_push(&items, ((ColumnItem){label, TOGGLE_VALUE, false, checked, vi}));
            }
            if (values_clipped) {
                size_t known = sheet_sess->menu_values.len;
                const char *more = sheet_sess->menu_values_truncated ? "+" : "";
                int start = sheet_sess->header_menu_scroll;
                Str note = value_rows
                               ? str_printf("(%d-%d of %zu%s values; scroll, or <leader>Sf)", start + 1,
                                            start + value_rows, known, more)
                               : str_printf("(%zu%s values -- no room here; <leader>Sf filters by text)", known, more);
                array_push(&items, ((ColumnItem){.label = note}));
            }
            if (sheet_sess->menu_values.len) {
                column_item(&items, "", NO_ACTION);
                column_item(&items, "Apply ticked values as a filter", APPLY_FILTER);
                column_item(&items, "Tick all", CHECK_ALL);
                column_item(&items, "Tick none", CHECK_NONE);
            }
            float menu_w = 240, menu_h = 8;
            for (size_t i = 0; i < items.len; ++i) {
                ColumnItem it = items.items[i];
                menu_h += it.separator ? 7 : item_h;
                if (!it.separator)
                    menu_w = fmaxf(menu_w, gfx_measure_text_ex(g_font, str_cstr(&it.label), font_size, 0).x + 46);
            }
            menu_w = fminf(menu_w, w - 8);
            float menu_x = fminf(anchor_x, x + w - menu_w - 4.0f);
            menu_x = fmaxf(menu_x, x + 2.0f);
            float menu_y = fminf(grid_y + (float)(metrics.col_header_h), y + h - menu_h - 4.0f);
            menu_y = fmaxf(menu_y, grid_y);
            gfx_draw_rectangle((int)(menu_x), (int)(menu_y), (int)(menu_w), (int)(menu_h),
                               ResolveHlGroup(SV_LIT("MenuBar")));
            gfx_draw_rectangle_lines((int)(menu_x), (int)(menu_y), (int)(menu_w), (int)(menu_h),
                                     ResolveHlGroup(SV_LIT("Normal")));
            float iy = menu_y + 4.0f;
            const GfxColor menu_text = ResolveHlGroup(SV_LIT("Normal"));

            for (size_t i = 0; i < items.len; ++i) {
                ColumnItem it = items.items[i];
                if (it.separator) {
                    gfx_draw_rectangle((int)(menu_x + 6), (int)(iy + 3), (int)(menu_w - 12), 1,
                                       (GfxColor){menu_text.r, menu_text.g, menu_text.b, 70});
                    iy += 7.0f;
                    continue;
                }
                const GfxRectangle row_rect = {menu_x, iy, menu_w, item_h};
                if (PointInRect(gfx_get_mouse_position(), &row_rect) && it.action) {
                    gfx_draw_rectangle((int)(row_rect.x), (int)(row_rect.y), (int)(row_rect.width),
                                       (int)(row_rect.height), ResolveHlGroup(SV_LIT("Visual")));
                }

                Str label = str_printf("%s%s", it.action == TOGGLE_VALUE ? (it.checked ? "[x] " : "[ ] ") : "",
                                       str_cstr(&it.label));
                gfx_draw_text_ex(g_font, str_cstr(&label), (GfxVector2){menu_x + 8, iy + (item_h - font_size) / 2.0f},
                                 font_size, 0, it.action ? menu_text : ResolveHlGroup(SV_LIT("Comment")));

                str_free(&label);
                if (it.action) {
                    ColumnClick click = {bid, menu_col, it.action, it.index};
                    RegisterClickRegionOnTop(row_rect, ui_action_with_data(column_click, &click, sizeof click));
                }
                iy += item_h;
            }
            for (size_t i = 0; i < items.len; ++i)
                str_free(&items.items[i].label);
            array_free(&items);
            RegisterClickRegionOnTop((GfxRectangle){menu_x, menu_y, menu_w, menu_h},
                                     (UiAction){consume_click, NULL, NULL, NULL});
        }
    }
    array_free(&row_slots);
    array_free(&col_slots);
    DrawPaneBorder(x, y, w, h, is_active);
    return;
}
