#include "ui_pane_internal.h"
#include <stdlib.h>
#include <string.h>

static int row_max(int a, int b) {
    return a > b ? a : b;
}
static int row_min(int a, int b) {
    return a < b ? a : b;
}
typedef struct {
    int buffer, cell, output;
    GfxRectangle rect;
} NotebookHit;
static void open_figure(void *data) {
    const NotebookHit *f = data;
    ed_notebook_open_figure(&g_editor, f->buffer, f->cell, f->output);
}
static void run_cell(void *data) {
    const NotebookHit *f = data;
    ed_notebook_run_cell(&g_editor, f->buffer, f->cell);
}
static void kernel_menu(void *data) {
    const NotebookHit *f = data;
    bool close = g_notebook_kernel_menu_buffer == f->buffer && g_notebook_kernel_menu_cell == f->cell;
    g_notebook_kernel_menu_buffer = close ? -1 : f->buffer;
    g_notebook_kernel_menu_cell = close ? -1 : f->cell;
    if (!close) g_notebook_kernel_menu_anchor = f->rect;
}
static void marker_click(void *data) {
    ed_toggle_fold_at_row(&g_editor, *(int *)data);
}
typedef struct {
    int pane_id, target;
} JumpHit;
static void jump_click(void *data) {
    const JumpHit *jump = data;
    ed_focus_pane_by_id(&g_editor, jump->pane_id);
    ed_set_cursor_for_lua(&g_editor, jump->target, 0);
}

static int fold_summary(TextPaneCtx *tp, int fold_row, float fold_ly) {
    StrView raw = str_view(&tp->buf->lines.items[fold_row]);
    const MepmlFoldSummary *sum =
        ed_mepml_fold_summary_for_row(&g_editor, tp->buf, fold_row, tp->is_active ? tp->pane->cursor.row : -1);
    if (sum) {
        int cols = StyledRunCols(str_view(&sum->title), sum->title_scale, SV_LIT(""), true, false);
        DrawStyledRun(str_view(&sum->title), tp->text_x, fold_ly, cols, sum->title_scale, SV_LIT(""), true, false, 0.0f,
                      ResolveHlGroup(str_view(&sum->title_hl)));
        if (sum->detail.len) {
            DrawLineFast(str_view(&sum->detail), tp->text_x + (float)(cols)*g_char_width, fold_ly, g_font_size,
                         ResolveHlGroup(SV_LIT("Comment")), 0);
            cols += ByteOffsetToColumn(str_view(&sum->detail), (int)(sum->detail.len));
        }
        return cols;
    }
    const int star_hide = (tp->is_heading_buffer && tp->show_org_conceal &&
                           !(tp->is_active && fold_row == tp->pane->cursor.row && !tp->buf->mepml_view))
                              ? ed_heading_hide_len_for_row(tp->buf, fold_row)
                              : 0;
    const int star_indent = ed_heading_indent_cols_for_row(tp->buf, fold_row);
    const int star_shift = star_hide > 0 ? star_hide - star_indent : 0;

    Str collapsed = {0};
    if (star_hide > 0) {
        for (int i = 0; i < star_indent; ++i)
            str_append(&collapsed, SV_LIT(" "));
        str_append(&collapsed, sv_sub(raw, (size_t)star_hide, SIZE_MAX));
    }
    StrView line = star_hide > 0 ? str_view(&collapsed) : raw;
    DrawLineFast(line, tp->text_x, fold_ly, g_font_size, ResolveHlGroup(SV_LIT("Normal")), 0);
    const UiPaneDecoPtrList *list = intmap_get(&tp->decos_by_row, (uint64_t)fold_row);
    UiPaneDecoWalk walk = {0};
    if (list)
        for (const Decoration *each; (each = ui_pane_next_deco(list, &walk)) != NULL;) {
            const Decoration d = *each;
            if (d.whole_line || d.underline || d.bold || d.italic || d.col_end <= d.col_start) continue;
            if (!d.hl_group.len && !d.has_fg_color) continue;
            const int dstart = d.col_start - star_shift;
            const int dend = d.col_end - star_shift;
            if (dend <= 0) continue;
            int a, b;
            if (d.has_fg_color) {
                a = row_min((int)(line.len), (int)(ColumnToByteOffset(line, row_max(0, dstart))));
                b = row_min((int)(line.len), (int)(ColumnToByteOffset(line, dend)));
            } else {
                a = row_min((int)(line.len), row_max(0, dstart));
                b = row_min((int)(line.len), dend);
            }
            if (b <= a) continue;
            GfxColor c = d.has_fg_color ? (GfxColor){d.fg_color.r, d.fg_color.g, d.fg_color.b, d.fg_color.a}
                                        : ResolveHlGroup(str_view(&d.hl_group));
            int col_a = d.has_fg_color ? row_max(0, dstart) : a;

            Str piece = str_from(sv_sub(line, (size_t)a, (size_t)(b - a)));
            if (d.has_fg_color) {
                gfx_draw_text_ex(g_terminal_font, str_cstr(&piece),
                                 (GfxVector2){tp->text_x + (float)(col_a)*g_char_width, fold_ly}, g_font_size, 0, c);

                str_free(&piece);
                continue;
            }
            float dx = tp->text_x + (float)(col_a)*g_char_width;
            const char *ps = str_cstr(&piece);
            int plen = (int)(piece.len);
            for (int pi = 0; pi < plen;) {
                int cp_size = 0;
                int cp = gfx_get_codepoint_next(&ps[pi], &cp_size);

                if (cp_size < 1 || cp_size > 4 || pi + cp_size > plen) break;
                char glyph[5] = {0};
                memcpy(glyph, ps + pi, (size_t)cp_size);
                pi += cp_size;
                if (cp != ' ' && cp != '\t') {
                    gfx_draw_text_ex(*BufferGlyphFont(cp), glyph, (GfxVector2){dx, fold_ly}, g_font_size, 0, c);
                }
                dx += g_char_width;
            }

            str_free(&piece);
        }
    str_free(&collapsed);
    return (int)line.len;
}

void TextPaneLineNumber(const TextPaneCtx *tp, bool row_in_column, int num_row, float num_ly) {
    if (tp->number_w <= 0.0f || row_in_column) return; // (no number in the middle of the tp->pane)
    const bool current_line = num_row == tp->pane->cursor.row;
    const bool relative = ed_show_relative_numbers(&g_editor);

    char num[32];
    snprintf(num, sizeof num, "%d", relative && !current_line ? abs(num_row - tp->pane->cursor.row) : num_row + 1);
    const float num_w = gfx_measure_text_ex(g_font, num, g_font_size, 0).x;
    const float num_x =
        (relative && current_line) ? (tp->text_x_left - tp->number_w) : (tp->text_x_left - g_char_width - num_w);
    gfx_draw_text_ex(g_font, num, (GfxVector2){num_x, num_ly}, g_font_size, 0, ResolveHlGroup(SV_LIT("LineNr")));
}

static int notebook_output(TextPaneCtx *tp, float ly, int row_wrap_slots) {
    const int nb_cell_idx = nb_span_at_row(tp->nb_sess->spans.items, tp->nb_sess->spans.len, tp->row);
    const NbCellSpan *nb_span = nb_cell_idx >= 0 ? &tp->nb_sess->spans.items[(size_t)(nb_cell_idx)] : NULL;
    const NbCell *nb_cell = (nb_cell_idx >= 0 && nb_cell_idx < (int)(tp->nb_sess->doc.cells.len))
                                ? &tp->nb_sess->doc.cells.items[(size_t)(nb_cell_idx)]
                                : NULL;
    const bool nb_cursor_in_cell =
        nb_span && tp->is_active &&
        nb_span_at_row(tp->nb_sess->spans.items, tp->nb_sess->spans.len, tp->pane->cursor.row) == nb_cell_idx;
    const float nb_row_h = (float)(tp->line_height * row_wrap_slots);
    const GfxColor nb_accent = ResolveHlGroup(SV_LIT("Accent"));
    const GfxColor nb_border = ResolveHlGroup(SV_LIT("Border"));
    const float nb_card_x = fmaxf(tp->x + 3.0f, tp->text_x - g_char_width * 0.5f);
    const float nb_card_w = (tp->x + tp->w - (float)(kMarginX + 4)) - nb_card_x;
    if (nb_span && tp->row == nb_span->marker_row) {
        gfx_draw_rectangle((int)(nb_card_x), (int)(ly), (int)(nb_card_w), tp->line_height,
                           gfx_fade(nb_cursor_in_cell ? nb_accent : nb_border, nb_cursor_in_cell ? 0.20f : 0.12f));
    }
    const int nb_trailing = ed_notebook_trailing_slots(&g_editor, tp->pane->buffer_id, tp->row);
    if (nb_trailing > 0 && nb_cell) {
        const float block_y = ly + nb_row_h;
        const float block_h = (float)(nb_trailing * tp->line_height);
        gfx_draw_rectangle((int)(nb_card_x), (int)(block_y), (int)(nb_card_w), (int)(block_h),
                           gfx_fade(ResolveHlGroup(SV_LIT("CursorLine")), 0.4f));
        gfx_draw_line((int)(nb_card_x), (int)(block_y), (int)(nb_card_x + nb_card_w), (int)(block_y),
                      gfx_fade(nb_cursor_in_cell ? nb_accent : nb_border, nb_cursor_in_cell ? 0.80f : 0.65f));
        const float avail_w = fmaxf(40.0f, tp->w - (tp->text_x - tp->x) - kMarginX);
        float oy = block_y;

        for (size_t out_i = 0; out_i < nb_cell->outputs.len; ++out_i) {
            const NbOutput *out = &nb_cell->outputs.items[out_i];
            int out_slots = nb_output_slots(out, ed_render_char_aspect(&g_editor));
            if (out_slots <= 0) continue;
            const float out_h = (float)(out_slots * tp->line_height);
            if (out->image_png.len) {
                const GfxTexture2D *tex = GetOrLoadNotebookImageTexture(out);
                if (tex) {
                    float target_w = fminf(avail_w, (float)(NB_IMAGE_WIDTH_CHARS)*g_char_width);
                    float scale = fminf(target_w / (float)(tex->width), out_h / (float)(tex->height));
                    gfx_draw_texture_ex(*tex, (GfxVector2){tp->text_x, oy}, 0.0f, scale, (GfxColor)GFX_WHITE_INIT);

                    NotebookHit f = {.buffer = tp->pane->buffer_id, .cell = nb_cell_idx, .output = (int)out_i};
                    RegisterClickRegionOnTop(
                        (GfxRectangle){tp->text_x, oy, (float)tex->width * scale, (float)tex->height * scale},
                        ui_action_with_data(open_figure, &f, sizeof f));
                } else {
                    gfx_draw_text_ex(g_font, "[image/png: could not decode]", (GfxVector2){tp->text_x, oy}, g_font_size,
                                     0, ResolveHlGroup(SV_LIT("Warn")));
                }
            } else {

                bool is_err = out->kind == NB_OUT_ERROR;
                bool is_stderr = out->kind == NB_OUT_STREAM && sv_eq_cstr(str_view(&out->name), "stderr");
                if (is_err || is_stderr)
                    gfx_draw_rectangle((int)nb_card_x, (int)oy, (int)nb_card_w, (int)out_h,
                                       gfx_fade(ResolveHlGroup(is_err ? SV_LIT("Error") : SV_LIT("Warn")), 0.1f));
                GfxColor out_color = ResolveHlGroup(is_err      ? SV_LIT("Error")
                                                    : is_stderr ? SV_LIT("Warn")
                                                                : SV_LIT("Normal"));
                StrList out_lines = {0};
                nb_output_display_lines(out, &out_lines);
                for (size_t li = 0; li < out_lines.len; ++li)
                    DrawLineFast(str_view(&out_lines.items[li]), tp->text_x, oy + (float)li * (float)tp->line_height,
                                 g_font_size, out_color, 0);
                strlist_free(&out_lines);
                if (out->kind == NB_OUT_EXECUTE_RESULT && tp->text_x - tp->x >= 5 * g_char_width + kMarginX) {
                    char tag[48] = "Out";
                    if (out->execution_count >= 0) snprintf(tag, sizeof tag, "Out[%d]", out->execution_count);
                    float tag_w = (float)(strlen(tag)) * g_char_width;
                    gfx_draw_text_ex(
                        g_font, tag,
                        (GfxVector2){fmaxf(tp->x + kMarginX, tp->text_x - tag_w - g_char_width * 0.5f), oy},
                        g_font_size, 0, ResolveHlGroup(SV_LIT("Comment")));
                }
            }
            oy += out_h;
        }

        return nb_trailing;
    }
    return 0;
}
static void notebook_controls(TextPaneCtx *tp, float ly) {
    const int nb_cell_idx = nb_span_at_row(tp->nb_sess->spans.items, tp->nb_sess->spans.len, tp->row);
    const NbCellSpan *nb_span = nb_cell_idx >= 0 ? &tp->nb_sess->spans.items[(size_t)(nb_cell_idx)] : NULL;
    if (nb_span && tp->row == nb_span->marker_row) {
        const NbCell *nb_cell = (nb_cell_idx < (int)(tp->nb_sess->doc.cells.len))
                                    ? &tp->nb_sess->doc.cells.items[(size_t)(nb_cell_idx)]
                                    : NULL;
        const bool nb_cursor_in_cell = tp->is_active && nb_span_at_row(tp->nb_sess->spans.items, tp->nb_sess->spans.len,
                                                                       tp->pane->cursor.row) == nb_cell_idx;
        const GfxColor nb_accent = ResolveHlGroup(SV_LIT("Accent"));

        char label[48];
        if (nb_span->type == NB_CELL_CODE) {
            if (nb_cell && nb_cell->run_state != NB_RUN_IDLE)
                strcpy(label, "In [*]:");
            else if (nb_cell && nb_cell->execution_count >= 0)
                snprintf(label, sizeof label, "In [%d]:", nb_cell->execution_count);
            else
                strcpy(label, "In [ ]:");
        } else
            strcpy(label, nb_span->type == NB_CELL_MARKDOWN ? "Markdown" : "Raw");
        StrView nb_label = sv_from_cstr(label);
        const GfxColor nb_label_color = nb_cursor_in_cell ? nb_accent : ResolveHlGroup(SV_LIT("Comment"));
        float nb_right = tp->x + tp->w - kMarginX - 2.0f;
        if (nb_span->type == NB_CELL_CODE && tp->is_active) {
            StrView nb_run_text = SV_LIT("Run");
            const float nb_run_w = MeasureUiText(nb_run_text, g_font_size) + 10.0f;
            GfxRectangle nb_run_rect = {nb_right - nb_run_w, ly + 1.0f, nb_run_w, (float)(tp->line_height - 2)};
            gfx_draw_rectangle_rounded(nb_run_rect, 0.3f, 4, gfx_fade(nb_accent, 0.35f));
            gfx_draw_rectangle_rounded_lines(nb_run_rect, 0.3f, 4, nb_accent);
            DrawUiText(nb_run_text, (GfxVector2){nb_run_rect.x + 5.0f, ly}, g_font_size,
                       ResolveHlGroup(SV_LIT("Normal")), false);

            NotebookHit hit = {.buffer = tp->pane->buffer_id, .cell = nb_cell_idx};
            RegisterClickRegionOnTop(nb_run_rect, ui_action_with_data(run_cell, &hit, sizeof hit));
            nb_right = nb_run_rect.x - 8.0f;
        }
        if (nb_span->type == NB_CELL_CODE) {

            Str kernel = ed_notebook_cell_kernel_name(&g_editor, tp->pane->buffer_id, nb_cell_idx);
            const NbKernelSpecArray *specs = ed_notebook_kernels(&g_editor);
            const Str *chip_label = &kernel;
            for (size_t i = 0; i < specs->len; ++i) {
                const NbKernelSpec *spec = &specs->items[i];
                if (sv_eq(str_view(&spec->name), str_view(&kernel)) && spec->display_name.len) {
                    chip_label = &spec->display_name;
                    break;
                }
            }
            const NotebookKernelProc *kp = ed_notebook_kernel_state(&g_editor, tp->pane->buffer_id, str_view(&kernel));
            const char *dot = kp && sv_eq_cstr(str_view(&kp->status), "busy")   ? " *"
                              : kp && sv_eq_cstr(str_view(&kp->status), "dead") ? " tp->x"
                                                                                : "";
            Str chip_text = str_printf("%s%s", str_cstr(chip_label), dot);
            str_free(&kernel);
            const float chip_caret_w = 14.0f;
            const float chip_w = MeasureUiText(str_view(&chip_text), g_font_size) + 12.0f + chip_caret_w;
            GfxRectangle chip_rect = {nb_right - chip_w, ly + 1.0f, chip_w, (float)(tp->line_height - 2)};
            const GfxColor chip_fg = nb_cursor_in_cell ? nb_accent : ResolveHlGroup(SV_LIT("Comment"));
            const GfxColor chip_border = nb_cursor_in_cell ? nb_accent : ResolveHlGroup(SV_LIT("Border"));
            gfx_draw_rectangle_rounded(chip_rect, 0.3f, 4, gfx_fade(ResolveHlGroup(SV_LIT("Comment")), 0.12f));
            gfx_draw_rectangle_rounded_lines(chip_rect, 0.3f, 4, chip_border);
            DrawUiText(str_view(&chip_text), (GfxVector2){chip_rect.x + 6.0f, ly}, g_font_size, chip_fg, false);
            {
                const float tx = chip_rect.x + chip_rect.width - 9.0f, ty = chip_rect.y + chip_rect.height / 2.0f;
                gfx_draw_triangle((GfxVector2){tx + 3.5f, ty - 2.0f}, (GfxVector2){tx - 3.5f, ty - 2.0f},
                                  (GfxVector2){tx, ty + 2.5f}, chip_fg);
            }
            if (tp->is_active && tp->nb_sess->format != NB_FORMAT_RMD) {

                NotebookHit hit = {.buffer = tp->pane->buffer_id, .cell = nb_cell_idx, .rect = chip_rect};
                RegisterClickRegionOnTop(chip_rect, ui_action_with_data(kernel_menu, &hit, sizeof hit));
            }
            str_free(&chip_text);
            nb_right = chip_rect.x - 8.0f;
        }
        const float nb_label_w = MeasureUiText(nb_label, g_font_size);
        DrawUiText(nb_label, (GfxVector2){nb_right - nb_label_w, ly}, g_font_size, nb_label_color, false);
    }
}

void DrawTextRows(TextPaneCtx *tp) {
    int ghost_first_row = -1, ghost_row_count = 0;
    if (tp->is_active && ed_inline_suggestion_visible(&g_editor)) {
        ghost_first_row = tp->pane->cursor.row;
        ghost_row_count = 1;
        StrView ghost = ed_inline_suggestion_text(&g_editor);
        for (size_t i = 0; i < ghost.len; ++i)
            if (ghost.ptr[i] == '\n') ++ghost_row_count;
    }
    int visual_slot = tp->draw_first_slot;
    tp->row = tp->draw_first_row;
    tp->pane_text_x_left = tp->text_x_left = tp->text_x;
    tp->pane_w = tp->w;
    tp->pane_wrap_cols = tp->wrap_cols;
    tp->row_clipped = false;
    tp->cursor_row_shift = 0;
    tp->alt_mouse = gfx_get_mouse_position();
    tp->alt_hover_row = tp->alt_hover_col = -1;
    enum { kFoldEdgeWidth = 3 };
    for (; tp->row < (int)tp->buf->lines.len &&
           (visual_slot < tp->visible_lines || editor_org_row_map_get(&tp->buf->mepml_col_place, tp->row));
         ++tp->row) {
        TextPaneUnclipRow(tp);
        tp->text_x_left = tp->pane_text_x_left;
        tp->w = tp->pane_w;
        tp->wrap_cols = tp->pane_wrap_cols;
        int row_text_cols = tp->pane->text_cols;
        bool row_in_column = false;
        const MepmlColumnPlaceEntry *pl = editor_org_row_map_get(&tp->buf->mepml_col_place, tp->row);
        if (pl) {
            row_in_column = pl->value.x_cols > 0;
            tp->text_x_left += (float)(pl->value.x_cols) * g_char_width;
            tp->w = fminf(tp->pane_w,
                          (tp->text_x_left - tp->x) + (float)(pl->value.w_cols) * g_char_width + (float)(kMarginX));
            if (tp->wrap_cols > 0) tp->wrap_cols = row_min(tp->wrap_cols, pl->value.w_cols);
            row_text_cols = row_min(row_text_cols, pl->value.w_cols);
        }

        tp->text_x = tp->text_x_left;
        const OrgLatexRender *gone =
            ed_org_latex_render_for_row(&g_editor, tp->buf, tp->row, tp->latex_cursor_row, tp->org_plain);
        if (gone && gone->slots == 0) {
            tp->row = gone->end_row;
            continue;
        }
        visual_slot += ed_row_top_pad_slots(&g_editor, tp->buf, tp->row, tp->pane->text_cols);
        float ly = tp->content_y + (float)(visual_slot * tp->line_height);
        visual_slot++;
        const bool plain_row = tp->is_org_buffer && ed_org_plain_cursor_line_visible(&g_editor) && tp->is_active &&
                               tp->row == tp->pane->cursor.row && !tp->buf->mepml_view;
        const int latex_reveal_cursor = tp->is_active ? tp->pane->cursor.row : -1;

        const FoldSpan *fold_here = NULL;
        for (size_t i = 0; i < tp->buf->folds.len; ++i) {
            const FoldSpan *f = &tp->buf->folds.items[i];
            if (f->closed && f->start_row == tp->row && (!fold_here || f->end_row > fold_here->end_row)) fold_here = f;
        }
        bool row_bg_plain = true;
        const OrgTableWrapRow *tbl_wrap = NULL;
        if (!fold_here && tp->is_heading_buffer && tp->show_org_table_wrap) {
            tbl_wrap = ed_table_wrap_row_for(&g_editor, tp->buf, tp->row);
        }
        const bool tbl_wrap_runs = tbl_wrap != NULL && tbl_wrap->runs.len;
        bool row_wraps = false;
        int row_wrap_slots = 1;
        if (tbl_wrap != NULL) {
            row_wrap_slots = (int)(tbl_wrap->lines.len);
            visual_slot += row_wrap_slots - 1; // visual_slot++ above already accounted for 1
        } else if (!fold_here && tp->wrap_cols > 0) {
            bool is_org_image = tp->show_org_images && editor_org_row_map_get(&tp->buf->org_image_rows, tp->row);
            bool is_org_latex =
                !is_org_image &&
                ed_org_latex_render_for_row(&g_editor, tp->buf, tp->row, tp->latex_cursor_row, tp->org_plain) != NULL;
            if (!is_org_image && !is_org_latex && !editor_org_row_map_get(&tp->buf->mepml_single_line_rows, tp->row)) {
                row_wraps = true;
                int len = ed_wrap_len_for_row(&g_editor, tp->buf, tp->row, tp->pane->cursor.row);
                row_wrap_slots = row_max(1, (len + tp->wrap_cols - 1) / tp->wrap_cols);
                visual_slot += row_wrap_slots - 1; // visual_slot++ above already accounted for 1
            }
        }
        int row_wrap_cols = row_wraps ? tp->wrap_cols : 0; // fed to WrapPos/ForEachWrapPiece below
        InlineMathPad row_math_pad = {0};
        if (!fold_here && tbl_wrap == NULL && editor_org_row_map_get(&tp->buf->org_latex_inline, tp->row) &&
            !(tp->show_org_images && editor_org_row_map_get(&tp->buf->org_image_rows, tp->row)) &&
            ed_org_latex_render_for_row(&g_editor, tp->buf, tp->row, tp->latex_cursor_row, tp->org_plain) == NULL &&
            ed_mepml_virtual_block_for_row(&g_editor, tp->buf, tp->row, tp->latex_cursor_row) == NULL) {
            row_math_pad = ed_inline_math_pad_for(&g_editor, tp->buf, tp->row);
        }
        const int row_pitch = tp->line_height * (1 + row_math_pad.top + row_math_pad.bottom);
        const int row_math_extra = (row_math_pad.top + row_math_pad.bottom) > 0
                                       ? ed_row_math_extra_slots(&g_editor, tp->buf, tp->row, row_wrap_slots,
                                                                 row_wrap_cols, tp->pane->cursor.row)
                                       : 0;
        visual_slot += row_math_extra;
        const int row_body_h = (row_wrap_slots + row_math_extra) * tp->line_height;
        const float row_block_y = ly - (float)(row_math_pad.top * tp->line_height);
        const int row_block_h = row_body_h + row_math_pad.top * tp->line_height;

        if (tp->nb_sess && !fold_here) visual_slot += notebook_output(tp, ly, row_wrap_slots);
        if (tp->is_active && (ed_show_cursor_line(&g_editor) || tp->buf->row_cursor) &&
            !IsCommandLineMode(ed_current_mode(&g_editor)) &&
            (tp->pane->cursor.row == tp->row || (fold_here && tp->pane->cursor.row >= fold_here->start_row &&
                                                 tp->pane->cursor.row <= fold_here->end_row))) {
            int tint_slots = (row_wraps && tp->pane->cursor.row == tp->row) ? row_wrap_slots : 1;
            if (tp->buf->row_cursor && tp->pane->cursor.row == tp->row)
                g_row_cursor_anchor = (RowCursorAnchor){tp->pane->id, row_block_y};
            int tint_offset = 0;
            if (!fold_here && tp->pane->cursor.row == tp->row) {

                const MepmlVirtualBlock *cvb =
                    ed_mepml_virtual_block_for_row(&g_editor, tp->buf, tp->row, tp->latex_cursor_row);
                if (cvb) tint_offset = ed_virtual_line_of(tp->pane, (int)cvb->lines.len) * tp->line_height;
            }
            if (tint_slots > 1) {
                gfx_draw_rectangle((int)(tp->x), (int)(row_block_y), (int)(tp->w), row_block_h,
                                   ResolveHlGroup(SV_LIT("CursorLine")));
            } else {
                gfx_draw_rectangle((int)(tp->x), (int)(row_block_y) + tint_offset, (int)(tp->w), row_pitch,
                                   ResolveHlGroup(SV_LIT("CursorLine")));
            }
            row_bg_plain = false;
        }
        const MepmlTabRow *tab_row = NULL;

        if (fold_here && sv_eq_cstr(str_view(&fold_here->provider), "mepml-tabs") && !tp->buf->mepml_raw) {
            const MepmlTabRowEntry *tr = editor_org_row_map_get(&tp->buf->mepml_tab_rows, tp->row);
            if (tr) tab_row = &tr->value;
        }
        if (fold_here && !intmap_get(&tp->org_card_folded_rows, (uint64_t)tp->row) && !tab_row) {
            const int fold_pad =
                ed_row_top_pad_slots(&g_editor, tp->buf, tp->row, tp->pane->text_cols) * tp->line_height;
            gfx_draw_rectangle((int)(tp->x), (int)(ly)-fold_pad, (int)(tp->w), tp->line_height + fold_pad,
                               ResolveHlGroup(SV_LIT("Folded")));
            gfx_draw_rectangle((int)(tp->x) + kMarginX, (int)(ly)-fold_pad, kFoldEdgeWidth, tp->line_height + fold_pad,
                               ResolveHlGroup(SV_LIT("FoldedEdge")));
            row_bg_plain = false;
        }

        for (size_t i = 0; i < tp->scope_guides.len; ++i) {
            UiScopeGuide guide = tp->scope_guides.items[i];
            if (tp->row <= guide.open_row || tp->row >= guide.close_row) continue;
            const int guide_col = ByteOffsetToColumn(str_view(&tp->buf->lines.items[guide.close_row]), guide.close_col);
            const bool active_scope =
                tp->is_active && tp->pane->cursor.row > guide.open_row && tp->pane->cursor.row < guide.close_row;
            const GfxColor guide_color = ResolveHlGroup(active_scope ? SV_LIT("Accent") : SV_LIT("Border"));
            const float guide_x = tp->text_x + (float)(guide_col)*g_char_width + g_char_width * 0.5f;
            gfx_draw_rectangle((int)(guide_x), (int)(row_block_y), 2, row_block_h,
                               gfx_fade(guide_color, active_scope ? 0.9f : 0.55f));
        }

        if (tp->nb_sess && !fold_here) notebook_controls(tp, ly);
        if (!fold_here && tp->show_org_images) {
            const OrgImageRowEntry *entry = editor_org_row_map_get(&tp->buf->org_image_rows, tp->row);
            if (entry) {
                const OrgImageRender img = entry->value;
                const OrgImageLayout lay = ed_org_image_layout_for_row(&g_editor, &img, row_text_cols);
                if (img.video) {
                    DrawInlineVideoRow(&img, &lay, tp->text_x, ly, tp->line_height, tp->is_active);
                    visual_slot += lay.slots - 1;
                    continue;
                }
                const GfxTexture2D *tex = GetOrLoadOrgInlineImageTexture(str_view(&img.path));
                if (tex) {
                    if (tex->width != img.width || tex->height != img.height) {
                        ed_set_org_image_row_size(&g_editor, tp->pane->buffer_id, tp->row, tex->width, tex->height);
                    }
                    const float scale = img.width > 0 ? lay.width / (float)(img.width) : 1.0f;
                    gfx_draw_texture_ex(*tex, (GfxVector2){tp->text_x + lay.offset_x, ly}, 0.0f, scale,
                                        (GfxColor)GFX_WHITE_INIT);
                } else {

                    Str msg = str_printf("[[file: image not found: %s]]", str_cstr(&img.path));
                    gfx_draw_text_ex(g_font, str_cstr(&msg), (GfxVector2){tp->text_x, ly}, g_font_size, 0,
                                     ResolveHlGroup(SV_LIT("Warn")));
                    str_free(&msg);
                }
                visual_slot += lay.slots - 1; // visual_slot++ above already accounted for 1
                continue;                     // the for-loop's own `tp->row++` advances past this one tp->row
            }
        }
        if (!fold_here) {

            const MepmlVirtualBlock *vb =
                ed_mepml_virtual_block_for_row(&g_editor, tp->buf, tp->row, tp->latex_cursor_row);
            if (vb) {
                int nlines = (int)vb->lines.len;
                float block_h = (float)(nlines * tp->line_height);
                int widest = 0;
                for (int i = 0; i < nlines; ++i) {
                    StrView text = str_view(&vb->lines.items[i].text);
                    widest = row_max(widest, ByteOffsetToColumn(text, (int)text.len));
                }
                const float card_x = tp->text_x - g_char_width * 0.5f;
                const float card_w =
                    fminf(tp->x + tp->w - card_x - (float)(kMarginX), (float)(row_max(widest + 2, 24)) * g_char_width);
                const GfxRectangle card = {card_x, ly + 1.0f, card_w, block_h - 2.0f};
                const float rr = fminf(1.0f, 14.0f / fmaxf(1.0f, fminf(card.width, card.height)));
                const GfxColor vb_wash =
                    TextPaneCardColor(vb->wash, gfx_fade(ResolveHlGroup(SV_LIT("Comment")), 0.08f));
                gfx_draw_rectangle_rounded(card, rr, 6, vb_wash);
                gfx_draw_rectangle_rounded_lines_ex(
                    card, rr, 6, 1.0f, TextPaneCardColor(vb->border, gfx_fade(ResolveHlGroup(SV_LIT("Border")), 0.7f)));
                const int sel_line =
                    (tp->is_active && tp->pane->cursor.row == tp->row) ? ed_virtual_line_of(tp->pane, nlines) : -1;
                const GfxColor sel_tint = gfx_fade(ResolveHlGroup(SV_LIT("Accent")), 0.16f);
                if (sel_line >= 0) {
                    const int sy = (int)(ly + (float)(sel_line * tp->line_height));
                    gfx_draw_rectangle((int)(card.x + 1.0f), sy, (int)(card.width - 2.0f), tp->line_height, sel_tint);
                    gfx_draw_rectangle((int)(card.x + 1.0f), sy + 2, 3, tp->line_height - 4,
                                       ResolveHlGroup(SV_LIT("Accent")));
                }
                for (int i = 0; i < nlines; ++i) {

                    const MepmlRenderedLine l = vb->lines.items[i];
                    StrView text = str_view(&l.text);
                    const float yy = ly + (float)(i * tp->line_height);
                    const float tx = tp->text_x + g_char_width * 0.5f;

                    DrawLineFast(text, tx, yy, g_font_size, ResolveHlGroup(SV_LIT("Normal")), 0);
                    for (size_t si = 0; si < l.spans.len; ++si) {
                        const MepmlRenderedSpan sp = l.spans.items[si];
                        if (sp.col_end <= sp.col_start) continue;
                        StrView piece = sv_sub(text, (size_t)sp.col_start, (size_t)(sp.col_end - sp.col_start));
                        const float px = tx + (float)(ByteOffsetToColumn(text, sp.col_start)) * g_char_width;
                        const float pw = (float)(ByteOffsetToColumn(piece, (int)(piece.len))) * g_char_width;
                        const char *group = sp.hl.len ? str_cstr(&sp.hl)
                                            : (sp.style & MEPML_STYLE_HEADING)
                                                ? (sp.heading_level <= 1   ? "OrgHeadlineLevel1"
                                                   : sp.heading_level == 2 ? "OrgHeadlineLevel2"
                                                                           : "OrgHeadlineLevel3")
                                            : (sp.style & MEPML_STYLE_CITE)    ? "Blue"
                                            : (sp.style & MEPML_STYLE_COMMENT) ? "Comment"
                                                                               : "Normal";
                        const GfxColor c = ResolveHlGroup(sv_from_cstr(group));
                        if (i != sel_line) {
                            gfx_draw_rectangle((int)(px), (int)(yy), (int)(pw), tp->line_height, tp->page_bg);
                            gfx_draw_rectangle((int)(px), (int)(yy), (int)(pw), tp->line_height, vb_wash);
                        } else {
                            gfx_draw_rectangle((int)(px), (int)(yy), (int)(pw), tp->line_height,
                                               ResolveHlGroup(ed_show_cursor_line(&g_editor) ? SV_LIT("CursorLine")
                                                                                             : SV_LIT("NormalBg")));
                            gfx_draw_rectangle((int)(px), (int)(yy), (int)(pw), tp->line_height, vb_wash);
                            gfx_draw_rectangle((int)(px), (int)(yy), (int)(pw), tp->line_height, sel_tint);
                        }
                        if (sp.style & MEPML_STYLE_ITALIC)
                            DrawItalicColumns(piece, px, yy, c);
                        else
                            DrawGridText(piece, px, yy, c, (sp.style & MEPML_STYLE_BOLD) != 0);
                    }
                    if (l.target_line >= 0) {
                        const GfxRectangle hit = {tx, yy, card_w - g_char_width, (float)(tp->line_height)};
                        const bool hover = PointInRect(gfx_get_mouse_position(), &hit);
                        if (hover) {
                            gfx_draw_rectangle((int)(hit.x), (int)(yy + (float)(tp->line_height) - 3.0f),
                                               (int)((float)(ByteOffsetToColumn(text, (int)(text.len))) * g_char_width),
                                               1, ResolveHlGroup(SV_LIT("Accent")));
                        }

                        JumpHit jump = {tp->pane->id, l.target_line};
                        RegisterClickRegionOnTop(hit, ui_action_with_data(jump_click, &jump, sizeof jump));
                    }
                }
                visual_slot += nlines - 1; // visual_slot++ above already accounted for 1
                continue;
            }
        }
        if (!fold_here) {
            const OrgLatexRender *latex_render =
                ed_org_latex_render_for_row(&g_editor, tp->buf, tp->row, tp->latex_cursor_row, tp->org_plain);
            if (latex_render != NULL) {

                const OrgLatexRender render = *latex_render;
                if (render.term_run >= 0) {
                    const float slot_h = (float)(tp->line_height) * (float)(render.slots);
                    if (ed_mepml_is_gui_run(&g_editor, render.term_run))
                        DrawMepmlGui(render.term_run, tp->text_x, ly,
                                     fmaxf(40.0f, tp->w - (tp->text_x - tp->x) - kMarginX), slot_h,
                                     &(GfxRectangle){tp->x, tp->content_y, tp->w, tp->content_h});
                    else
                        DrawMepmlTerminal(render.term_run, tp->text_x, ly, slot_h);
                    visual_slot += render.slots - 1;
                    tp->row = render.end_row;
                    continue;
                }
                if (render.styled.len) {
                    for (size_t i = 0; i < render.styled.len; ++i)
                        DrawRenderedLine(&render.styled.items[i], tp->text_x,
                                         ly + (float)(i) * (float)(tp->line_height), render.styled_scale);
                    visual_slot += render.slots - 1;
                    tp->row = render.end_row;
                    continue;
                }
                if (render.html.len) {
                    DrawMepmlHtmlResult(&render, tp->text_x, ly, (float)(tp->line_height) * (float)(render.slots));
                    visual_slot += render.slots - 1;
                    tp->row = render.end_row;
                    continue;
                }
                float slot_h = (float)(tp->line_height) * (float)(render.slots);
                float pane_avail_w = fmaxf(40.0f, tp->w - (tp->text_x - tp->x) - kMarginX);
                const GfxTexture2D *tex = GetOrLoadOrgLatexTexture(str_view(&render.path));
                if (tex) {

                    float scale = fminf(1, fminf(pane_avail_w / (float)tex->width, slot_h / (float)tex->height));
                    gfx_draw_texture_ex(*tex, (GfxVector2){tp->text_x, ly}, 0.0f, scale, (GfxColor)GFX_WHITE_INIT);
                } else {

                    Str msg = str_printf("[LaTeX: render not found -- %s]", str_cstr(&render.path));
                    gfx_draw_text_ex(g_font, str_cstr(&msg), (GfxVector2){tp->text_x, ly}, g_font_size, 0,
                                     ResolveHlGroup(SV_LIT("Warn")));
                    str_free(&msg);
                }
                visual_slot += render.slots - 1; // visual_slot++ above already accounted for 1
                tp->row = render.end_row;        // skip the fragment's remaining raw source rows outright
                continue;                        // the for-loop's own `tp->row++` advances past this one tp->row
            }
        }
        if (tab_row) {
            const float rule_y = ly + (float)(tp->line_height) - 1.0f;
            const float rule_w = fmaxf(0.0f, tp->x + tp->w - (float)(kMarginX)-tp->text_x);
            if (!tab_row->footer) {

                EdIntList lines = ed_mepml_tab_strip_lines(
                    tab_row, ed_mepml_row_cols(&g_editor, tp->buf, tp->row, tp->pane->text_cols));
                if (lines.len)
                    TextPaneDrawTabStrip(tp, tab_row, ly - (float)(lines.items[lines.len - 1] * tp->line_height),
                                         tp->text_x, &lines);
                array_free(&lines);
            }
            gfx_draw_rectangle((int)(tp->text_x),
                               (int)(tab_row->footer ? ly + (float)(tp->line_height) / 2.0f : rule_y), (int)(rule_w), 1,
                               ResolveHlGroup(SV_LIT("Border")));
            tp->row = fold_here->end_row;
            continue;
        }
        if (fold_here) {

            TextPaneLineNumber(tp, row_in_column, tp->row, ly);
            int folded_cols = fold_summary(tp, tp->row, ly);
            int hidden_lines = fold_here->end_row - fold_here->start_row + 1;
            char fold_tail[48];
            snprintf(fold_tail, sizeof fold_tail, "  ...  %d lines", hidden_lines);
            gfx_draw_text_ex(g_font, fold_tail, (GfxVector2){tp->text_x + (float)(folded_cols)*g_char_width, ly},
                             g_font_size, 0, ResolveHlGroup(SV_LIT("FoldedCount")));
            if (tp->is_active) {
                gfx_draw_text_ex(g_font, "+", (GfxVector2){tp->text_x - g_char_width, ly}, g_font_size, 0,
                                 ResolveHlGroup(SV_LIT("FoldedEdge")));
                int marker_row = tp->row;
                RegisterClickRegion(
                    (GfxRectangle){tp->text_x - g_char_width, ly, g_char_width, (float)(tp->line_height)},

                    ui_action_with_data(marker_click, &marker_row, sizeof marker_row));
            }
            tp->row = fold_here->end_row;
            continue;
        }
        {
            bool starts_here = false, ends_here = false, inside = false;

            for (size_t i = 0; i < tp->buf->folds.len; ++i) {
                FoldSpan f = tp->buf->folds.items[i];
                if (f.closed || tp->row < f.start_row || tp->row > f.end_row) continue;
                if (f.start_row == tp->row)
                    starts_here = true;
                else if (f.end_row == tp->row)
                    ends_here = true;
                else
                    inside = true;
            }
            const char *marker = starts_here ? "-" : ends_here ? "_" : inside ? "|" : NULL;
            if (marker != NULL) {
                gfx_draw_text_ex(g_font, marker, (GfxVector2){tp->text_x - g_char_width, ly}, g_font_size, 0,
                                 ResolveHlGroup(SV_LIT("LineNr")));
            }
            if (starts_here && tp->is_active) {
                int marker_row = tp->row;
                RegisterClickRegion(
                    (GfxRectangle){tp->text_x - g_char_width, ly, g_char_width, (float)(tp->line_height)},

                    ui_action_with_data(marker_click, &marker_row, sizeof marker_row));
            }
        }
        const TextRowLayout layout = {.ly = ly,
                                      .row_block_y = row_block_y,
                                      .row_block_h = row_block_h,
                                      .row_body_h = row_body_h,
                                      .row_pitch = row_pitch,
                                      .row_wrap_cols = row_wrap_cols,
                                      .row_wrap_slots = row_wrap_slots,
                                      .row_math_pad = row_math_pad,
                                      .tbl_wrap = tbl_wrap,
                                      .tbl_wrap_runs = tbl_wrap_runs,
                                      .plain_row = plain_row,
                                      .row_in_column = row_in_column,
                                      .row_bg_plain = row_bg_plain,
                                      .ghost = ghost_first_row >= 0 && tp->row >= ghost_first_row &&
                                               tp->row < ghost_first_row + ghost_row_count,
                                      .latex_reveal_cursor = latex_reveal_cursor};
        visual_slot += TextPaneDrawLine(tp, &layout);
    }
}
