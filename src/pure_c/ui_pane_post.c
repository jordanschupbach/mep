#include "ui_pane_internal.h"

static int post_max(int a, int b) {
    return a > b ? a : b;
}
static int index_in(int at, size_t len) {
    return at < 0 ? 0 : (size_t)at < len ? at : (int)len - 1;
}

int TextPaneRowSlot(const TextPaneCtx *tp, int target) {
    return tp->draw_first_slot +
           ed_pane_slots_between(&g_editor, tp->pane, tp->buf, tp->draw_first_row, target, tp->pane_wrap_cols) +
           ed_row_top_pad_slots(&g_editor, tp->buf, target, tp->pane->text_cols);
}

void TextPaneUnclipRow(TextPaneCtx *tp) {
    if (!tp->row_clipped) return;
    gfx_end_scissor_mode();
    gfx_begin_scissor_mode((int)tp->x, (int)tp->content_y, (int)tp->pane_w, (int)tp->content_h);
    tp->row_clipped = false;
}

void TextPaneCoverCardWash(TextPaneCtx *tp, int row, float x, float y, float w, float h) {
    UiPaneColorList *list = intmap_get(&tp->org_card_row_wash, (uint64_t)row);
    if (list)
        for (size_t i = 0; i < list->len; ++i)
            gfx_draw_rectangle((int)x, (int)y, (int)w, (int)h, list->items[i]);
}

void TextPaneDrawOrgTableBand(TextPaneCtx *tp, GfxRectangle b, bool round_top, bool round_bot, bool inset_l,
                              bool inset_r, GfxColor c) {
    if (b.width <= 0.0f || b.height <= 0.0f) return;
    const float r = fminf(tp->org_table_corner, fminf(b.height / 2.0f, b.width / 2.0f));
    const float top = round_top ? r : 0.0f;
    const float bot = round_bot ? r : 0.0f;
    const float li = inset_l ? r : 0.0f;
    const float ri = inset_r ? r : 0.0f;
    // Absolute pixel edges, each truncated once and then shared by
    // the rect above and the rect below it, so no seam can open up.
    const int x0 = (int)(b.x), x1 = (int)(b.x + li);
    const int x2 = (int)(b.x + b.width - ri), x3 = (int)(b.x + b.width);
    const int y0 = (int)(b.y), y1 = (int)(b.y + top);
    const int y2 = (int)(b.y + b.height - bot), y3 = (int)(b.y + b.height);
    if (y1 > y0 && x2 > x1) gfx_draw_rectangle(x1, y0, x2 - x1, y1 - y0, c);
    if (y2 > y1) gfx_draw_rectangle(x0, y1, x3 - x0, y2 - y1, c);
    if (y3 > y2 && x2 > x1) gfx_draw_rectangle(x1, y2, x2 - x1, y3 - y2, c);
}

typedef struct {
    int set, tab;
} TabClick;
static void select_tab(void *data) {
    TabClick *c = data;
    ed_mepml_select_tab(&g_editor, c->set, c->tab);
}
void TextPaneDrawTabStrip(TextPaneCtx *tp, const MepmlTabRow *tr, float top, float left, const EdIntList *lines) {
    float x = left;
    int h = tp->line_height;
    for (size_t k = 0; k < tr->titles.len && k < lines->len; ++k) {
        if (k && lines->items[k] != lines->items[k - 1]) x = left;
        float y = top + (float)(lines->items[k] * h);
        Str chip = str_printf(" %s ", str_cstr(&tr->titles.items[k]));
        float width = (float)(ByteOffsetToColumn(str_view(&chip), (int)chip.len)) * g_char_width;
        bool active = (int)k == tr->active;
        if (active) {
            GfxColor wash = ResolveHlGroup(SV_LIT("Accent"));
            wash.a = 48;
            gfx_draw_rectangle((int)x, (int)y, (int)width, h, wash);
            gfx_draw_rectangle((int)x, (int)y + h - 2, (int)width, 2, ResolveHlGroup(SV_LIT("Accent")));
        }
        DrawLineFast(str_view(&chip), x, y, g_font_size, ResolveHlGroup(active ? SV_LIT("Accent") : SV_LIT("MutedFg")),
                     0);
        str_free(&chip);
        if (tp->is_active) {
            TabClick click = {tr->set, (int)k};
            RegisterClickRegionOnTop((GfxRectangle){x, y, width, (float)h},
                                     ui_action_with_data(select_tab, &click, sizeof click));
        }
        x += width + g_char_width;
    }
}

static void draw_cursor(TextPaneCtx *tp) {
    if (tp->is_active && !IsCommandLineMode(ed_current_mode(&g_editor)) &&
        tp->pane->cursor.row >= tp->pane->scroll_row && tp->pane->cursor.row < tp->row) {
        int cursor_slot = TextPaneRowSlot(tp, tp->pane->cursor.row);

        const OrgImageRowEntry *cursor_img_it = editor_org_row_map_get(&tp->buf->org_image_rows, tp->pane->cursor.row);
        bool cursor_on_image = tp->show_org_images && cursor_img_it;
        const OrgLatexRender *cursor_latex =
            ed_org_latex_render_for_row(&g_editor, tp->buf, tp->pane->cursor.row, tp->latex_cursor_row, tp->org_plain);
        bool cursor_on_latex = cursor_latex != NULL;
        const bool cursor_view_band =
            tp->is_heading_buffer && tp->buf->mepml_view && !cursor_on_image && !cursor_on_latex;
        int cursor_view_slots = 1;
        if (cursor_view_band) {
            cursor_on_latex = true;
            const int cur_row_wrap =
                tp->wrap_cols > 0 ? ed_mepml_row_cols(&g_editor, tp->buf, tp->pane->cursor.row, tp->wrap_cols) : 0;
            int sublines =
                cur_row_wrap > 0
                    ? post_max(1, (ed_wrap_len_for_row(&g_editor, tp->buf, tp->pane->cursor.row, tp->pane->cursor.row) +
                                   cur_row_wrap - 1) /
                                      cur_row_wrap)
                    : 1;

            const OrgTableWrapRowEntry *tw =
                editor_org_row_map_get(&tp->buf->org_table_wrap_rows, tp->pane->cursor.row);
            if (tw && tw->value.lines.len) sublines = (int)tw->value.lines.len;
            cursor_view_slots =
                sublines * post_max(1, ed_row_line_pitch_slots(&g_editor, tp->buf, tp->pane->cursor.row));
        }
        const MepmlVirtualBlock *cursor_vb =
            ed_mepml_virtual_block_for_row(&g_editor, tp->buf, tp->pane->cursor.row, -1);
        if (cursor_vb != NULL) {
            cursor_on_latex = true;
            cursor_slot += ed_virtual_line_of(tp->pane, (int)(cursor_vb->lines.len));
        }
        const MepmlFoldSummary *cursor_sum = NULL;
        if (!cursor_on_image && !cursor_on_latex) {

            for (size_t i = 0; i < tp->buf->folds.len; ++i) {
                const FoldSpan f = tp->buf->folds.items[i];
                if (f.closed && f.start_row == tp->pane->cursor.row) {
                    const MepmlFoldSummary *sum =
                        ed_mepml_fold_summary_for_row(&g_editor, tp->buf, tp->pane->cursor.row, tp->pane->cursor.row);
                    if (sum && sum->keep_under_cursor) cursor_sum = sum;
                }
            }
        }
        int cursor_wrap_cols = (!cursor_on_image && !cursor_on_latex) ? tp->wrap_cols : 0;

        if (editor_org_row_map_get(&tp->buf->mepml_single_line_rows, tp->pane->cursor.row)) cursor_wrap_cols = 0;
        StrView cursor_line = str_view(&tp->buf->lines.items[tp->pane->cursor.row]);
        int cursor_display_col = ByteOffsetToColumn(cursor_line, tp->pane->cursor.col) + tp->cursor_insert_shift;
        GfxVector2 cursor_pos =
            WrapPos(cursor_display_col, cursor_wrap_cols, tp->text_x - tp->cursor_row_shift,
                    tp->content_y + (float)(cursor_slot * tp->line_height),
                    tp->line_height * ed_row_line_pitch_slots(&g_editor, tp->buf, tp->pane->cursor.row));
        float cursor_x = cursor_pos.x, cursor_y = cursor_pos.y;

        StrView cursor_tbl_glyph = {0};
        bool cursor_in_tbl_layout = false;
        if (tp->is_heading_buffer && tp->show_org_table_wrap && !cursor_on_image && !cursor_on_latex) {
            const OrgTableWrapRow *cursor_tw = ed_table_wrap_row_for(&g_editor, tp->buf, tp->pane->cursor.row);

            if (cursor_tw && cursor_tw->caret.len && cursor_tw->lines.len) {
                OrgTableWrapPos p = cursor_tw->caret.items[index_in(tp->pane->cursor.col, cursor_tw->caret.len)];
                int tl = index_in(p.line, cursor_tw->lines.len);
                cursor_x = tp->text_x + (float)(p.col) * g_char_width;
                cursor_y = tp->content_y + (float)((cursor_slot + tl) * tp->line_height);
                cursor_in_tbl_layout = true;

                StrView tline = str_view(&cursor_tw->lines.items[tl].text);
                int at = 0;
                for (int c = 0; c < p.col && at < (int)(tline.len); c++) {
                    int len = 0;
                    gfx_get_codepoint_next(&tline.ptr[(size_t)(at)], &len);
                    at += post_max(1, len);
                }
                if (at < (int)(tline.len)) {
                    int len = 0;
                    gfx_get_codepoint_next(&tline.ptr[(size_t)(at)], &len);

                    cursor_tbl_glyph = sv_sub(tline, (size_t)at, (size_t)(post_max(1, len)));
                }
            }
        }
        const OrgImageLayout cursor_img_lay =
            cursor_on_image ? ed_org_image_layout_for_row(&g_editor, &cursor_img_it->value, tp->pane->text_cols)
                            : (OrgImageLayout){0};
        int cursor_slots = cursor_on_image                           ? cursor_img_lay.slots
                           : cursor_latex                            ? cursor_latex->slots
                           : (cursor_view_band && cursor_vb == NULL) ? cursor_view_slots
                                                                     : 1; // (a \toc/\bibliography: its selected line)
        float row_extent = (cursor_on_image || cursor_on_latex) ? (float)(tp->line_height) * (float)(cursor_slots)
                                                                : (float)(tp->line_height);
        if (tp->buf->row_cursor) {
        } else if (cursor_on_image) {
            gfx_draw_rectangle_lines((int)(tp->text_x + cursor_img_lay.offset_x), (int)(cursor_y),
                                     (int)(cursor_img_lay.width), (int)(cursor_img_lay.height),
                                     ResolveHlGroup(SV_LIT("Normal")));
        } else if (cursor_on_latex && cursor_vb != NULL) {
            int widest = 0;

            for (size_t i = 0; i < cursor_vb->lines.len; ++i) {
                StrView text = str_view(&cursor_vb->lines.items[i].text);
                widest = post_max(widest, ByteOffsetToColumn(text, (int)text.len));
            }
            const float card_x = tp->text_x - g_char_width * 0.5f;
            const float card_w =
                fminf(tp->x + tp->w - card_x - (float)(kMarginX), (float)(post_max(widest + 2, 24)) * g_char_width);
            gfx_draw_rectangle_lines((int)(card_x), (int)(cursor_y), (int)(card_w), (int)(row_extent),
                                     ResolveHlGroup(SV_LIT("Normal")));
        } else if (cursor_sum != NULL) {
            const int cols =
                StyledRunCols(str_view(&cursor_sum->title), cursor_sum->title_scale, SV_LIT(""), true, false) +
                ByteOffsetToColumn(str_view(&cursor_sum->detail), (int)(cursor_sum->detail.len)) + 4;
            const float card_x = tp->text_x - g_char_width * 0.5f;
            gfx_draw_rectangle_lines((int)(card_x), (int)(cursor_y), (int)((float)(cols + 1) * g_char_width),
                                     tp->line_height, ResolveHlGroup(SV_LIT("Normal")));
        } else if (cursor_on_latex) {
            float avail_w = fmaxf(40.0f, tp->w - (tp->text_x - tp->x) - kMarginX);
            gfx_draw_rectangle_lines((int)(tp->text_x), (int)(cursor_y), (int)(avail_w), (int)(row_extent),
                                     ResolveHlGroup(SV_LIT("Normal")));
        } else if (ed_current_mode(&g_editor) == EDITOR_MODE_INSERT) {
            gfx_draw_rectangle((int)(cursor_x), (int)(cursor_y), 2, (int)(g_font_size),
                               ResolveHlGroup(SV_LIT("Normal")));
        } else {
            GfxColor cursor_bg = ResolveHlGroup(SV_LIT("Normal"));
            gfx_draw_rectangle((int)(cursor_x), (int)(cursor_y), (int)(g_char_width), tp->line_height,
                               (GfxColor){cursor_bg.r, cursor_bg.g, cursor_bg.b, 180});

            StrView line = cursor_line;
            const bool plain_cursor_row = ed_org_plain_cursor_line_visible(&g_editor);
            bool cursor_in_concealed_latex = false;
            if (tp->show_org_latex && !plain_cursor_row) {

                const OrgLatexInlineRowEntry *it =
                    editor_org_row_map_get(&tp->buf->org_latex_inline, tp->pane->cursor.row);
                if (it) {
                    for (size_t i = 0; i < it->value.len; ++i) {
                        const OrgLatexInlineSpan span = it->value.items[i];
                        if (cursor_display_col >= span.col_start && cursor_display_col < span.col_end) {
                            cursor_in_concealed_latex = true;
                            break;
                        }
                    }
                }
            }
            if (cursor_in_tbl_layout) {
                if (cursor_tbl_glyph.len)
                    DrawLineFast(cursor_tbl_glyph, cursor_x, cursor_y, g_font_size, ResolveHlGroup(SV_LIT("NormalBg")),
                                 0);
            } else if (!cursor_in_concealed_latex && tp->pane->cursor.col < (int)(line.len)) {
                int codepoint_size = 0;
                int codepoint = gfx_get_codepoint_next(&line.ptr[(size_t)(tp->pane->cursor.col)], &codepoint_size);

                Str ch = str_from(sv_sub(line, (size_t)tp->pane->cursor.col, (size_t)codepoint_size));
                const GfxFont punch_font = IsIconCodepoint(codepoint)     ? g_icon_font
                                           : IsSymbolCodepoint(codepoint) ? g_symbol_font
                                                                          : g_font;
                gfx_draw_text_ex(punch_font, str_cstr(&ch), (GfxVector2){cursor_x, cursor_y}, g_font_size, 0,
                                 ResolveHlGroup(SV_LIT("NormalBg")));

                str_free(&ch);
            }
        }
        if (!cursor_on_image && !cursor_on_latex && ed_inline_suggestion_visible(&g_editor)) {
            StrView ghost = ed_inline_suggestion_text(&g_editor);
            GfxColor ghost_color = ResolveHlGroup(SV_LIT("Comment"));
            ghost_color.a = (unsigned char)(ghost_color.a * 3 / 5);
            const GfxColor ghost_bg = ResolveHlGroup(SV_LIT("NormalBg"));
            float avail_w = fmaxf(40.0f, tp->w - (tp->text_x - tp->x) - kMarginX);
            size_t start = 0;
            int ghost_row = 0;
            const float ghost_bottom = tp->content_y + tp->content_h;
            while (start <= ghost.len) {

                size_t nl = sv_find_char(ghost, '\n', start);
                StrView piece = sv_sub(ghost, start, nl == SIZE_MAX ? ghost.len - start : nl - start);
                float gy = cursor_y + (float)(ghost_row * tp->line_height);
                if (gy + (float)(tp->line_height) > ghost_bottom) break;
                if (ghost_row == 0) {
                    DrawLineFast(piece, cursor_x, gy, g_font_size, ghost_color, 0);
                } else {
                    gfx_draw_rectangle((int)(tp->text_x), (int)(gy), (int)(avail_w), tp->line_height, ghost_bg);
                    DrawLineFast(piece, tp->text_x, gy, g_font_size, ghost_color, 0);
                }
                if (nl == SIZE_MAX) break;
                start = nl + 1;
                ghost_row++;
            }
        }
        if (!cursor_on_image && !cursor_on_latex && ed_current_mode(&g_editor) == EDITOR_MODE_INSERT &&
            ed_is_completion_open(&g_editor)) {
            DrawCompletionPopup(cursor_x, cursor_y + (float)(tp->line_height));
        }
        tp->hover_cursor_x = cursor_x;
        tp->hover_cursor_y = cursor_y + row_extent;
        tp->hover_cursor_row_top = cursor_y;
        tp->hover_cursor_prefer_above = ed_is_hover_sticky(&g_editor) &&
                                        ed_current_mode(&g_editor) == EDITOR_MODE_INSERT &&
                                        ed_is_completion_open(&g_editor);
        tp->hover_cursor_valid = true;
    }
}
static void draw_participants(TextPaneCtx *tp) {
    ParticipantInfoList list = ed_participants(&g_editor);
    for (size_t i = 0; i < list.len; ++i) {
        const ParticipantInfo participant = list.items[i];
        if (!participant.has_location || participant.buffer_id != tp->pane->buffer_id) continue;
        if (participant.row < tp->pane->scroll_row || participant.row >= tp->pane->scroll_row + tp->pane->visible_lines)
            continue;
        bool p_on_image = tp->show_org_images && editor_org_row_map_get(&tp->buf->org_image_rows, participant.row);
        bool p_on_latex = ed_org_latex_render_for_row(&g_editor, tp->buf, participant.row, tp->latex_cursor_row,
                                                      tp->org_plain) != NULL;
        int p_wrap_cols = (!p_on_image && !p_on_latex) ? tp->wrap_cols : 0;
        GfxVector2 p_pos = WrapPos(participant.col, p_wrap_cols, tp->text_x,
                                   tp->content_y + (float)(TextPaneRowSlot(tp, participant.row) * tp->line_height),
                                   tp->line_height * ed_row_line_pitch_slots(&g_editor, tp->buf, participant.row));
        const float px = p_pos.x, py = p_pos.y;
        const GfxColor color = ToRaylib(ParticipantColor(str_view(&participant.id)));
        gfx_draw_rectangle((int)(px), (int)(py), post_max(2, (int)(g_char_width * 0.25f)), tp->line_height, color);
        const bool is_agent = participant.kind == PARTICIPANT_KIND_AGENT;
        const Str *label_text = participant.name.len ? &participant.name : &participant.id;
        const float label_icon_w = is_agent ? (float)(tp->line_height) * 0.8f + 4.0f : 0.0f;
        const float label_text_w = gfx_measure_text_ex(g_font, str_cstr(label_text), g_font_size, 0).x;
        const float label_pad = 4.0f;
        const float label_w = label_icon_w + label_text_w + label_pad * 2.0f;
        const float label_h = (float)(tp->line_height);
        const float label_x = px;
        const float p_label_y = (py - label_h < tp->content_y) ? (py + (float)(tp->line_height)) : (py - label_h);
        gfx_draw_rectangle_rounded((GfxRectangle){label_x, p_label_y, label_w, label_h}, 0.3f, 4,
                                   gfx_fade(color, 0.92f));
        float text_draw_x = label_x + label_pad;
        if (is_agent) {
            DrawRobotIcon((GfxVector2){text_draw_x, p_label_y + (label_h - (float)(tp->line_height) * 0.8f) / 2.0f},
                          (float)(tp->line_height) * 0.8f, (GfxColor)GFX_WHITE_INIT);
            text_draw_x += label_icon_w;
        }
        gfx_draw_text_ex(g_font, str_cstr(label_text),
                         (GfxVector2){text_draw_x, p_label_y + (label_h - g_font_size) / 2.0f}, g_font_size, 0,
                         (GfxColor)GFX_WHITE_INIT);
    }

    participant_info_list_free(&list);
}
static void draw_table_lines(TextPaneCtx *tp) {
    for (size_t i = 0; i < tp->org_table_conceals.len; ++i) {
        OrgTableConceal tc = tp->org_table_conceals.items[i];
        TextPaneDrawOrgTableBand(tp, tc.rect, false, false, tc.inset_l, tc.inset_r, tp->page_bg);
        TextPaneDrawOrgTableBand(tp, tc.rect, tc.round_top, tc.round_bot, tc.inset_l, tc.inset_r, tc.wash);
    }
    if (tp->org_table_rules.len) {
        const GfxColor plain_rule_c = ResolveHlGroup(SV_LIT("Comment"));

        for (size_t i = 0; i < tp->org_table_rules.len; ++i) {
            OrgTableRule tr = tp->org_table_rules.items[i];
            const GfxColor rule_c = tr.colored ? tr.color : plain_rule_c;
            if (tr.horizontal) {
                TextPaneDrawOrgTableBand(tp, tr.rect, tr.round_top, tr.round_bot, true, true, tp->page_bg);
                TextPaneDrawOrgTableBand(tp, tr.rect, tr.round_top, tr.round_bot, true, true, tr.wash);
                gfx_draw_rectangle((int)(tr.rect.x), (int)(tr.rect.y + tr.rect.height / 2.0f), (int)(tr.rect.width), 1,
                                   rule_c);
            } else {
                gfx_draw_rectangle((int)(tr.rect.x), (int)(tr.rect.y), 1, (int)(tr.rect.height), rule_c);
            }
        }
    }

    for (size_t i = 0; i < intmap_len(&tp->org_table_boxes); ++i) {
        const OrgTableGrid *table = (const OrgTableGrid *)(uintptr_t)intmap_key_at(&tp->org_table_boxes, i);
        const OrgTableBox box = *(const OrgTableBox *)intmap_value_at(&tp->org_table_boxes, i);
        if (box.rect.width <= 0.0f || box.rect.height <= 0.0f) continue;
        const GfxColor accent = ResolveHlGroup(SV_LIT("Accent"));
        GfxColor border = box.active ? gfx_fade(accent, 0.55f) : gfx_fade(ResolveHlGroup(SV_LIT("Border")), 0.7f);
        const OrgCardColor own_border = box.active ? table->look.border_active : table->look.border;
        if (own_border.set)
            border = !own_border.hl.len ? (GfxColor){0, 0, 0, 0}
                                        : gfx_fade(ResolveHlGroup(str_view(&own_border.hl)), own_border.alpha);
        const float rr = fminf(1.0f, 2.0f * tp->org_table_corner / fmaxf(1.0f, fminf(box.rect.width, box.rect.height)));
        gfx_draw_rectangle_rounded_lines_ex(box.rect, rr, 6, box.active ? 2.0f : 1.0f, border);
    }
}

static int post_min(int a, int b) {
    return a < b ? a : b;
}
static void preview_math(TextPaneCtx *tp) {
    if (tp->is_active && ed_org_latex_popup_visible(&g_editor) && !tp->buf->mepml_view &&
        !IsCommandLineMode(ed_current_mode(&g_editor)) && tp->pane->cursor.row >= tp->pane->scroll_row &&
        tp->pane->cursor.row < tp->row) {
        const int cr = tp->pane->cursor.row;

        StrView preview_path = {0}, live_tex = {0};
        int first_row = -1, last_row = -1;
        bool math_here = tp->show_org_latex && ed_org_plain_cursor_line_visible(&g_editor);
        const OrgLatexPreview *pv = &tp->buf->org_latex_preview;
        bool pv_here = math_here && cr >= pv->first_row && cr <= pv->last_row && (pv->path.len || pv->tex.len);
        if (pv_here) {
            if (pv->tex.len && (!pv->path.len || !sv_eq(str_view(&pv->path_tex), str_view(&pv->tex))))
                live_tex = str_view(&pv->tex);
            else
                preview_path = str_view(&pv->path);
            first_row = pv->first_row;
            last_row = pv->last_row;
        }
        if (math_here && !pv_here)
            for (size_t i = 0; i < intmap_len(&tp->buf->org_latex_rows); ++i) {
                const OrgLatexRowEntry *kv = intmap_value_at(&tp->buf->org_latex_rows, i);
                if (cr >= kv->row && cr <= kv->value.end_row && kv->value.path.len) {
                    preview_path = str_view(&kv->value.path);
                    first_row = kv->row;
                    last_row = kv->value.end_row;
                    break;
                }
            }
        if (math_here && !pv_here && !preview_path.len) {
            const OrgLatexInlineRowEntry *it = editor_org_row_map_get(&tp->buf->org_latex_inline, cr);
            if (it) {
                int ccol = ByteOffsetToColumn(str_view(&tp->buf->lines.items[cr]), tp->pane->cursor.col);
                const OrgLatexInlineSpan *best = NULL;
                int best_dist = 0;
                for (size_t i = 0; i < it->value.len; ++i) {
                    const OrgLatexInlineSpan *span = &it->value.items[i];
                    if (!ed_org_latex_inline_revealed(&g_editor, tp->buf, span, cr, cr)) continue;
                    const int dist = ccol < span->col_start  ? span->col_start - ccol
                                     : ccol >= span->col_end ? ccol - span->col_end + 1
                                                             : 0;
                    if (!best || dist < best_dist) {
                        best = span;
                        best_dist = dist;
                    }
                }
                if (best) {
                    first_row = best->first_row < 0 ? cr : best->first_row;
                    last_row = best->last_row < 0 ? cr : best->last_row;
                    for (int r = first_row; r <= last_row && !preview_path.len; r++) {

                        const OrgLatexInlineRowEntry *rit = editor_org_row_map_get(&tp->buf->org_latex_inline, r);
                        if (!rit) continue;
                        for (size_t j = 0; j < rit->value.len; ++j) {
                            const OrgLatexInlineSpan span = rit->value.items[j];
                            const int sf = span.first_row < 0 ? r : span.first_row;
                            const int sl = span.last_row < 0 ? r : span.last_row;
                            if (sf == first_row && sl == last_row && span.path.len) {
                                preview_path = str_view(&span.path);
                                break;
                            }
                        }
                    }
                }
            }
        }
        const OrgLatexRender *markup = NULL;

        if (!preview_path.len && !live_tex.len && ed_org_conceal_visible(&g_editor)) {
            for (size_t i = 0; i < intmap_len(&tp->buf->mepml_html_rows); ++i) {
                const OrgLatexRowEntry *kv = intmap_value_at(&tp->buf->mepml_html_rows, i);
                if (kv->value.term_run < 0 && kv->value.html.len && cr >= kv->row && cr <= kv->value.end_row) {
                    markup = &kv->value;
                    first_row = kv->row;
                    break;
                }
            }
        }
        // Keep the last preview visible while the user types within the same region.
        static struct {
            Str key, pending, png, tex;
            int buffer_id, first;
            double since;
            OrgLatexRender markup;
        } shown;
        Str key = {0};
        if (markup || live_tex.len || preview_path.len) {
            str_append(&key, markup ? SV_LIT("H") : live_tex.len ? SV_LIT("T") : SV_LIT("P"));
            str_append(&key, markup ? str_view(&markup->html) : live_tex.len ? live_tex : preview_path);
        }
        if (!sv_eq(str_view(&key), str_view(&shown.key))) {
            bool adopt =
                !key.len || shown.buffer_id != tp->pane->buffer_id || shown.first != first_row || key.ptr[0] == 'P';
            if (!adopt) {
                double now = gfx_get_time();
                if (!sv_eq(str_view(&shown.pending), str_view(&key))) {
                    str_set(&shown.pending, str_view(&key));
                    shown.since = now;
                }
                adopt = now - shown.since >= 0.4;
            }
            if (adopt) {
                str_set(&shown.key, str_view(&key));
                shown.buffer_id = tp->pane->buffer_id;
                shown.first = first_row;
                str_clear(&shown.pending);
                str_set(&shown.png, preview_path);
                str_set(&shown.tex, live_tex);
                if (markup)
                    org_latex_render_copy(&shown.markup, markup);
                else {
                    org_latex_render_free(&shown.markup);
                    org_latex_render_init(&shown.markup);
                }
            }
        }
        str_free(&key);
        const GfxTexture2D *tex = shown.png.len ? GetOrLoadOrgLatexTexture(str_view(&shown.png)) : NULL;
        static Str live_key;
        static MathLayoutResult live_layout;
        const MathLayoutResult *layout = NULL;
        if (shown.tex.len) {
            bool display = false;
            Str inner = StripMathDelimiters(str_view(&shown.tex), &display);
            Str id = str_printf("%f%c%s", (double)g_font_size, display ? 'D' : 'T', str_cstr(&inner));
            if (!sv_eq(str_view(&live_key), str_view(&id))) {
                LayoutMathExpression(str_view(&inner), g_font_size, display, &live_layout);
                str_set(&live_key, str_view(&id));
            }
            str_free(&inner);
            str_free(&id);
            if (live_layout.width > 0 && live_layout.height > 0) layout = &live_layout;
        }
        const float pad = 6.0f;
        const float content_bottom = tp->content_y + tp->content_h;
        const float avail_w = fmaxf(40.0f, tp->w - kMarginX * 2.0f);

        HtmlLayoutCtx markup_ctx = HTML_LAYOUT_CTX_INIT;
        HtmlLayout markup_layout = {0};
        float src_w = 0, src_h = 0;
        if (shown.markup.html.len) {
            float width = fminf(avail_w, fmaxf(240, fminf(640, avail_w * 0.5f)));
            int cols = post_max(12, (int)((width - pad * 2) / fmaxf(1, g_char_width)));
            StrView base_dir = str_view(&shown.markup.base_dir);
            markup_ctx = MepmlHtmlCtx(base_dir, cols);
            markup_layout = LayoutHtmlDoc(MepmlHtmlDoc(str_view(&shown.markup.html), base_dir), &markup_ctx);
            src_w = width - pad * 2;
            src_h = fminf(markup_layout.total_height + kMepmlHtmlPad * 2.0f, tp->content_h * 0.6f);
        } else {
            src_w = layout ? layout->width : tex ? (float)(tex->width) : 0.0f;
            src_h = layout ? layout->height : tex ? (float)(tex->height) : 0.0f;
        }
        if (src_w > 0 && src_h > 0) {
            const float max_w = avail_w - pad * 2.0f;
            const float max_h = fmaxf((float)(tp->line_height), tp->content_h * 0.6f) - pad * 2.0f;

            float scale = layout || shown.markup.html.len ? 1 : fminf(1, fminf(max_w / src_w, max_h / src_h));
            const float box_w = src_w * scale + pad * 2.0f;
            const float box_h = src_h * scale + pad * 2.0f;
            const float box_x = fmaxf(tp->x, tp->x + tp->w - kMarginX - box_w);
            float box_y = tp->content_y + 4.0f;
            const float cursor_y =
                tp->content_y +
                (float)((TextPaneRowSlot(tp, cr) - ed_row_top_pad_slots(&g_editor, tp->buf, cr, tp->pane->text_cols)) *
                        tp->line_height);
            if (cursor_y + (float)(tp->line_height) > box_y && cursor_y < box_y + box_h) {
                box_y = fmaxf(tp->content_y, content_bottom - 4.0f - box_h);
            }
            gfx_draw_rectangle((int)(box_x), (int)(box_y), (int)(box_w), (int)(box_h),
                               ResolveHlGroup(SV_LIT("FloatBg")));
            gfx_draw_rectangle_lines((int)(box_x), (int)(box_y), (int)(box_w), (int)(box_h),
                                     ResolveHlGroup(SV_LIT("FloatBorder")));
            if (shown.markup.html.len) {
                gfx_begin_scissor_mode((int)(box_x), (int)(box_y), (int)(box_w), (int)(box_h));
                PaintHtmlLayout(&markup_layout, &markup_ctx, box_x + pad, kMepmlHtmlPad, box_y + pad + kMepmlHtmlPad,
                                box_y + pad, box_h - pad * 2.0f, false, -1, -1, false);
                gfx_end_scissor_mode();
                gfx_begin_scissor_mode((int)(tp->x), (int)(tp->content_y), (int)(tp->pane_w),
                                       (int)(tp->content_h)); // (the rows' own, as unclip_row restores it)
            } else if (layout) {
                DrawMathLayout(box_x + pad, box_y + pad, layout, ResolveHlGroup(SV_LIT("Normal")));
            } else {
                gfx_draw_texture_ex(*tex, (GfxVector2){box_x + pad, box_y + pad}, 0.0f, scale,
                                    (GfxColor)GFX_WHITE_INIT);
            }
        }

        HtmlLayoutFree(&markup_layout);
    }
}

static void preview_alt_text(TextPaneCtx *tp) {
    if (!tp->org_plain && ed_mepml_alt_popup_visible(&g_editor) && ed_org_conceal_visible(&g_editor) &&
        tp->buf->mepml_alt_notes.len && !IsCommandLineMode(ed_current_mode(&g_editor)) &&
        PointInRect(tp->alt_mouse, &(GfxRectangle){tp->x, tp->content_y, tp->w, tp->content_h})) {
        const MepmlAltNote *note = NULL;

        for (size_t i = 0; i < tp->buf->mepml_alt_notes.len; ++i) {
            const MepmlAltNote *a = &tp->buf->mepml_alt_notes.items[i];
            const bool inline_note = a->col_first >= 0;
            if (inline_note) {
                if (tp->alt_hover_row < a->first || tp->alt_hover_row > a->last ||
                    (tp->alt_hover_row == a->first && tp->alt_hover_col < a->col_first) ||
                    (tp->alt_hover_row == a->last && tp->alt_hover_col >= a->col_last))
                    continue;
            } else {
                if (a->last < tp->draw_first_row || a->first >= tp->row) continue;
                const int first = post_max(a->first, tp->draw_first_row),
                          last = post_min(a->last, (int)tp->buf->lines.len - 1);
                const float top_y =
                    tp->content_y + (float)((TextPaneRowSlot(tp, first) -
                                             ed_row_top_pad_slots(&g_editor, tp->buf, first, tp->pane->text_cols)) *
                                            tp->line_height);
                const float bottom_y =
                    tp->content_y + (float)((TextPaneRowSlot(tp, last + 1) -
                                             ed_row_top_pad_slots(&g_editor, tp->buf, last + 1, tp->pane->text_cols)) *
                                            tp->line_height);
                float left = tp->x, right = tp->x + tp->w;

                const MepmlColumnPlaceEntry *pl = editor_org_row_map_get(&tp->buf->mepml_col_place, a->first);
                if (pl) {
                    left = tp->text_x + (float)(pl->value.x_cols) * g_char_width;
                    right = fminf(right, left + (float)(pl->value.w_cols) * g_char_width);
                    if (pl->value.x_cols == 0) left = tp->x;
                }
                if (tp->alt_mouse.y < top_y || tp->alt_mouse.y >= bottom_y || tp->alt_mouse.x < left ||
                    tp->alt_mouse.x >= right)
                    continue;
            }
            const bool note_inline = note && note->col_first >= 0;
            if (!note || (inline_note && !note_inline) ||
                (inline_note == note_inline && a->last - a->first < note->last - note->first))
                note = a;
        }
        if (note) {
            const float pad = 6.0f;
            const float room = fmaxf(40.0f, tp->w - (tp->text_x - tp->x) - kMarginX) - pad * 2.0f;

            int cols = post_max(8, post_min(72, (int)(room / fmaxf(1, g_char_width))));
            Str caption = note->text.len ? str_printf("Alt text: %s", str_cstr(&note->text))
                                         : str_from(SV_LIT("(decorative: not read out)"));
            MepmlRenderedLines lines = {0};
            mepml_render_alt_text(str_view(&caption), cols, false, &lines);
            str_free(&caption);
            int widest = 0;
            for (size_t i = 0; i < lines.len; ++i) {
                StrView text = str_view(&lines.items[i].text);
                widest = post_max(widest, ByteOffsetToColumn(text, (int)text.len));
            }
            const float box_w = (float)(widest)*g_char_width + pad * 2.0f;
            const float box_h = (float)(lines.len) * (float)(tp->line_height) + pad * 2.0f;
            const float content_bottom = tp->content_y + tp->content_h;
            const int last = post_min(note->last, (int)tp->buf->lines.len - 1);
            const float bottom_y =
                tp->content_y + (float)((TextPaneRowSlot(tp, last + 1) -
                                         ed_row_top_pad_slots(&g_editor, tp->buf, last + 1, tp->pane->text_cols)) *
                                        tp->line_height);
            float box_y = bottom_y + 2.0f;
            if (box_y + box_h > content_bottom) box_y = fmaxf(tp->content_y, content_bottom - box_h - 2.0f);
            const int anchor_col =
                note->col_first >= 0 && note->first == note->last && note->first < (int)tp->buf->lines.len
                    ? ByteOffsetToColumn(str_view(&tp->buf->lines.items[note->first]), note->col_first)
                    : 0;
            const float box_x = fmaxf(
                tp->x, fminf(tp->text_x + (float)(anchor_col)*g_char_width - pad, tp->x + tp->w - kMarginX - box_w));
            gfx_draw_rectangle((int)(box_x), (int)(box_y), (int)(box_w), (int)(box_h),
                               ResolveHlGroup(SV_LIT("FloatBg")));
            gfx_draw_rectangle_lines((int)(box_x), (int)(box_y), (int)(box_w), (int)(box_h),
                                     ResolveHlGroup(SV_LIT("FloatBorder")));
            for (size_t i = 0; i < lines.len; ++i)
                DrawGridText(str_view(&lines.items[i].text), box_x + pad,
                             box_y + pad + (float)(i) * (float)(tp->line_height), ResolveHlGroup(SV_LIT("Normal")),
                             false);

            mepml_rendered_lines_free(&lines);
        }
    }
}
static void ignore_tab_click(void *data) {
    (void)data;
}
static void pinned_tabs(TextPaneCtx *tp) {
    if (!tp->buf->mepml_raw && !tp->presenting && intmap_len(&tp->buf->mepml_tab_rows)) {
        float pin_y = tp->content_y;
        EdIntPairList pins = ed_mepml_tab_pins(tp->buf, tp->pane->scroll_row);
        for (size_t i = 0; i < pins.len; ++i) {
            int srow = pins.items[i].first, frow = pins.items[i].second;
            const MepmlTabRowEntry *tr = editor_org_row_map_get(&tp->buf->mepml_tab_rows, srow);
            if (!tr) continue;
            const MepmlColumnPlaceEntry *pl = editor_org_row_map_get(&tp->buf->mepml_col_place, srow);
            float left = tp->pane_text_x_left, right = tp->x + tp->pane_w - (float)(kMarginX), band_x = tp->x;

            if (pl && pl->value.x_cols > 0) {
                left += (float)(pl->value.x_cols) * g_char_width;
                right = fminf(right, left + (float)(pl->value.w_cols) * g_char_width);
                band_x = left - g_char_width;
            }

            EdIntList lines =
                ed_mepml_tab_strip_lines(&tr->value, ed_mepml_row_cols(&g_editor, tp->buf, srow, tp->pane->text_cols));
            if (!lines.len) {
                array_free(&lines);
                continue;
            }
            float band_h = (float)((lines.items[lines.len - 1] + 1) * tp->line_height);
            float top = pin_y;
            if (frow < tp->row)
                top = fminf(top, tp->content_y + (float)(TextPaneRowSlot(tp, frow) * tp->line_height) - band_h);
            const GfxRectangle band = {band_x, top, fmaxf(0.0f, right + (float)(kMarginX)-band_x), band_h};
            gfx_draw_rectangle((int)(band.x), (int)(band.y), (int)(band.width), (int)(band.height), tp->page_bg);

            if (tp->is_active) RegisterClickRegionOnTop(band, (UiAction){ignore_tab_click, NULL, NULL, NULL});
            TextPaneDrawTabStrip(tp, &tr->value, top, left, &lines);
            array_free(&lines);
            gfx_draw_rectangle((int)(left), (int)(top + band_h) - 1, (int)(fmaxf(0.0f, right - left)), 1,
                               ResolveHlGroup(SV_LIT("Border")));
            pin_y = top + band_h;
        }

        array_free(&pins);
    }
}
void DrawTextPostPasses(TextPaneCtx *tp) {
    TextPaneUnclipRow(tp);
    tp->text_x = tp->text_x_left = tp->pane_text_x_left;
    tp->w = tp->pane_w;
    tp->wrap_cols = tp->pane_wrap_cols;
    draw_cursor(tp);
    draw_participants(tp);
    draw_table_lines(tp);
    TextPaneDrawCards(tp);
    for (size_t i = 0; i < tp->nb_cell_boxes.len; ++i) {
        NbCellBox cb = tp->nb_cell_boxes.items[i];
        GfxColor border;
        if (cb.active)
            border = ResolveHlGroup(SV_LIT("Accent"));
        else if (cb.type == NB_CELL_MARKDOWN)
            border = gfx_fade(ResolveHlGroup(SV_LIT("Purple")), 0.55f);
        else
            border = gfx_fade(ResolveHlGroup(SV_LIT("Border")), 0.9f);
        const float rr = fminf(1.0f, 16.0f / fmaxf(1.0f, fminf(cb.rect.width, cb.rect.height)));
        gfx_draw_rectangle_rounded_lines_ex(cb.rect, rr, 5, cb.active ? 2.0f : 1.0f, border);
    }

    preview_math(tp);
    preview_alt_text(tp);
    pinned_tabs(tp);
    gfx_end_scissor_mode();
    if (tp->draw_footer) {
        const float fy = tp->y + tp->h - (float)(tp->line_height);
        gfx_draw_rectangle((int)(tp->x) + 2, (int)(fy)-2, (int)(tp->w) - 4, 1, ResolveHlGroup(SV_LIT("Border")));
        gfx_begin_scissor_mode((int)(tp->x), (int)(fy), (int)(tp->w), tp->line_height);
        DrawUiText(str_view(&tp->buf->footer_hint), (GfxVector2){tp->x + 8.0f, fy + 1.0f}, MenuFontSize(),
                   ResolveHlGroup(tp->buf->footer_hint_hl.len ? str_view(&tp->buf->footer_hint_hl) : SV_LIT("Comment")),
                   false);
        gfx_end_scissor_mode();
    }
    if (!tp->presenting) DrawPaneBorder(tp->x, tp->y, tp->w, tp->h, tp->is_active);
    if (tp->presenting && !ed_mepml_present_showing(&g_editor))
        gfx_draw_rectangle((int)(tp->x) - 2, (int)(tp->y) - 2, (int)(tp->w) + 4, (int)(tp->h) + 4, tp->page_bg);

    int top = 0, visible = 0, total = 0;
    if (tp->presenting && ed_mepml_present_showing(&g_editor) &&
        ed_mepml_present_overflow(&g_editor, &top, &visible, &total)) {
        const float bar_h = fmaxf(12.0f, tp->h * (float)(visible) / (float)(total));
        const float bar_y = tp->y + (tp->h - bar_h) * (float)(top) / (float)(total - visible);
        GfxColor c = ResolveHlGroup(SV_LIT("Comment"));
        c.a = 140;
        gfx_draw_rectangle((int)(tp->x + tp->w) + 6, (int)(bar_y), 3, (int)(bar_h), c);
    }
    if (tp->hover_cursor_valid && ed_is_hover_open(&g_editor)) {
        g_hover_popup_pending = true;
        g_hover_popup_x = tp->hover_cursor_x;
        g_hover_popup_y = tp->hover_cursor_y;
        g_hover_popup_row_top = tp->hover_cursor_row_top;
        g_hover_popup_prefer_above = tp->hover_cursor_prefer_above;
    }
}
