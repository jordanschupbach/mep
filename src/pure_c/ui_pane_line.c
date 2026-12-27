#include "ui_pane_internal.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int start, end, width, until;
    bool math;
} ConcealRun;

typedef struct {
    StrView raw, draw;
    Str expanded;
    UiPaneDecoPtrList decos;
    ARRAY(ConcealRun) runs;
    EdIntList byte_col, col_byte;
    bool headline, table, indexed;
} DisplayLine;

static int row_min(int a, int b) {
    return a < b ? a : b;
}
static int row_max(int a, int b) {
    return a > b ? a : b;
}

static void add_run(DisplayLine *line, int start, int end, int width, bool math) {
    ConcealRun run = {start, end, width, INT_MAX, math};
    if (line->table) {
        // The next separator restores the original grid of the table.
        if (width >= end - start) return;
        size_t bar = sv_find_char(line->raw, '|', (size_t)(row_min(end, (int)line->raw.len)));
        if (bar != SIZE_MAX) run.until = (int)bar;
    }
    array_push(&line->runs, run);
}

static void order_runs(DisplayLine *line, size_t math_start) {
    ConcealRun *runs = line->runs.items;
    size_t n = 0;
    for (size_t i = 0; i < line->runs.len; i++) {
        ConcealRun run = runs[i];
        bool skip = false;
        for (size_t j = math_start; j < line->runs.len; j++) {
            if (run.start == runs[j].start && run.end == runs[j].end) break;
            if (run.start < runs[j].end && run.end > runs[j].start) {
                skip = true;
                break;
            }
        }
        if (skip) continue;
        runs[n++] = run;
    }
    for (size_t i = 1; i < n; i++) {
        ConcealRun run = runs[i];
        size_t at = i;
        while (at && runs[at - 1].start > run.start) {
            runs[at] = runs[at - 1];
            --at;
        }
        runs[at] = run;
    }
    size_t kept = 0;
    for (size_t i = 0; i < n; i++) {
        if (kept && runs[i].start < runs[kept - 1].end) continue;
        runs[kept++] = runs[i];
    }
    line->runs.len = kept;
}

static void collect_runs(DisplayLine *line, TextPaneCtx *tp, const TextRowLayout *layout) {
    const BufferCore *buf = tp->buf;
    int row = tp->row;
    line->raw = str_view(&buf->lines.items[row]);
    const UiPaneDecoPtrList *list = intmap_get(&tp->decos_by_row, (uint64_t)row);
    if (list) line->decos = *list;
    line->headline = tp->is_heading_buffer && tp->show_org_head_scale && ed_heading_level_for_row(buf, row) > 0;
    size_t lead = 0;
    while (lead < line->raw.len && (line->raw.ptr[lead] == ' ' || line->raw.ptr[lead] == '\t'))
        lead++;
    line->table = !tp->is_mepml_buffer && lead < line->raw.len && line->raw.ptr[lead] == '|';
    if (layout->tbl_wrap || layout->ghost) return;
    if (tp->is_heading_buffer && tp->show_org_conceal && !layout->plain_row &&
        !(tp->is_active && row == tp->pane->cursor.row && !buf->mepml_view)) {
        int hide = ed_heading_hide_len_for_row(buf, row);
        if (hide > 0)
            array_push(&line->runs, ((ConcealRun){0, hide, ed_heading_indent_cols_for_row(buf, row), INT_MAX, false}));
    }
    if (line->headline) return;
    for (size_t i = 0; i < line->decos.len; i++) {
        const Decoration *d = line->decos.items[i];
        if ((layout->plain_row && !d->virt_insert) || d->whole_line || !d->virt_overlay ||
            (!d->virt_text.len && !d->conceal) || d->virt_text_eol || (d->col_end <= d->col_start && !d->virt_insert))
            continue;
        StrView text = str_view(&d->virt_text);
        int width = d->virt_scale != 1.0f || d->virt_family.len
                        ? StyledRunCols(text, d->virt_scale, str_view(&d->virt_family), d->bold, d->italic)
                        : ByteOffsetToColumn(text, (int)text.len);
        add_run(line, d->col_start, d->virt_insert ? d->col_start : d->col_end, width, false);
    }
    size_t math_start = line->runs.len;
    const OrgLatexInlineRowEntry *entry =
        tp->show_org_latex ? editor_org_row_map_get(&buf->org_latex_inline, row) : NULL;
    if (entry)
        for (size_t i = 0; i < entry->value.len; i++) {
            const OrgLatexInlineSpan *span = &entry->value.items[i];
            if (span->col_end <= span->col_start ||
                ed_org_latex_inline_revealed(&g_editor, buf, span, row, layout->latex_reveal_cursor))
                continue;
            int cols = 0;
            if (span->path.len) {
                const GfxTexture2D *tex = GetOrLoadOrgLatexTexture(str_view(&span->path));
                if (!tex) continue;
                cols = row_max(1, (int)ceilf((float)tex->width / g_char_width - 0.05f));
            }
            add_run(line, span->col_start, span->col_end, cols, true);
        }
    order_runs(line, math_start);
}

static void append_spaces(Str *s, int count) {
    for (int i = 0; i < count; i++)
        str_push(s, ' ');
}

static void prepare_line(DisplayLine *line, TextPaneCtx *tp, const TextRowLayout *layout) {
    collect_runs(line, tp, layout);
    line->draw = line->raw;
    bool cursor = tp->is_active && tp->row == tp->pane->cursor.row;
    if (cursor) tp->cursor_insert_shift = 0;
    if (!line->runs.len) return;
    int caret = cursor ? ByteOffsetToColumn(line->raw, tp->pane->cursor.col) : 0;
    int pos = 0, len = (int)line->raw.len;
    int until = INT_MAX, padding = 0;
    for (size_t i = 0; i <= line->runs.len; i++) {
        const ConcealRun *run = i < line->runs.len ? &line->runs.items[i] : NULL;
        int at = run ? row_max(pos, row_min(run->start, len)) : len;
        if (until <= at) {
            int bar = row_max(pos, until);
            str_append(&line->expanded, sv_sub(line->raw, (size_t)pos, (size_t)(bar - pos)));
            append_spaces(&line->expanded, padding);
            pos = bar;
            until = INT_MAX;
            padding = 0;
        }
        str_append(&line->expanded, sv_sub(line->raw, (size_t)pos, (size_t)(at - pos)));
        if (!run) break;
        append_spaces(&line->expanded, run->width);
        pos = row_max(at, row_min(run->end, len));
        if (run->until != INT_MAX) {
            until = run->until;
            padding += run->end - run->start - run->width;
        }
        if (cursor && run->end == run->start && caret >= run->start) tp->cursor_insert_shift += run->width;
    }
    line->draw = str_view(&line->expanded);
}

static void free_line(DisplayLine *line) {
    str_free(&line->expanded);
    array_free(&line->runs);
    array_free(&line->byte_col);
    array_free(&line->col_byte);
}

static int display_byte(const DisplayLine *line, int c) {
    int shift = 0;
    for (size_t i = 0; i < line->runs.len; i++) {
        const ConcealRun *r = &line->runs.items[i];
        if (c >= r->until) continue;
        if (c >= r->end) {
            shift += r->end - r->start - r->width;
            continue;
        }
        if (c > r->start) return r->start - shift + row_min(c - r->start, r->width);
        break;
    }
    return c - shift;
}

// Raw span ends round up inside a codepoint. Concealed glyphs belong to
// the column at the start of the codepoint. Build both directions lazily.
static void index_line(DisplayLine *line) {
    if (line->indexed) return;
    line->indexed = true;
    int len = (int)line->draw.len;
    int i = 0;
    while (i < len && (unsigned char)line->draw.ptr[i] < 128)
        i++;
    if (i == len) return;
    array_resize(&line->byte_col, line->draw.len + 1);
    for (i = 0; i < len;) {
        int size = 0, col = (int)line->col_byte.len;
        array_push(&line->col_byte, i);
        gfx_get_codepoint_next(line->draw.ptr + i, &size);
        int end = row_min(len, i + row_max(1, size));
        line->byte_col.items[i++] = col;
        while (i < end)
            line->byte_col.items[i++] = col + !line->runs.len;
    }
    line->byte_col.items[len] = (int)line->col_byte.len;
    array_push(&line->col_byte, len);
}

static int display_col(DisplayLine *line, int c) {
    int b = display_byte(line, c);
    if (!line->runs.len || b <= 0) return b;
    index_line(line);
    if (!line->col_byte.len) return b;
    int at = row_min(b, (int)line->draw.len);
    return line->byte_col.items[at] + (b - at);
}

static int span_col(DisplayLine *line, int byte) {
    if (line->runs.len) return byte;
    if (byte <= 0) return 0;
    index_line(line);
    int at = row_min(byte, (int)line->raw.len);
    return line->col_byte.len ? line->byte_col.items[at] : at;
}

static int draw_byte(DisplayLine *line, int col) {
    if (col <= 0) return 0;
    index_line(line);
    if (!line->col_byte.len) return row_min(col, (int)line->draw.len);
    return line->col_byte.items[row_min(col, (int)line->col_byte.len - 1)];
}

static bool collapsed_run(const DisplayLine *line, const Decoration *d) {
    for (size_t i = 0; i < line->runs.len; i++) {
        const ConcealRun *r = &line->runs.items[i];
        if (r->start == d->col_start && r->end == d->col_end) return true;
    }
    return false;
}

typedef struct {
    const OrgDocTableWrapRun *run;
    StrView text;
    int start, end;
    size_t next;
} TablePiece;

static bool next_table_piece(TablePiece *piece, const OrgTableWrapRow *table, int a, int b) {
    while (table && piece->next < table->runs.len) {
        const OrgDocTableWrapRun *r = &table->runs.items[piece->next++];
        if (r->src_end <= a || r->src_start >= b || r->line < 0 || r->line >= (int)table->lines.len) continue;
        int start = r->col_start, end = r->col_end;
        if (r->verbatim) {
            start += row_max(a, r->src_start) - r->src_start;
            end = r->col_start + row_min(b, r->src_end) - r->src_start;
        }
        piece->run = r;
        piece->text = str_view(&table->lines.items[r->line].text);
        piece->start = row_max(0, row_min(start, (int)piece->text.len));
        piece->end = row_min(end, (int)piece->text.len);
        if (piece->end > piece->start) return true;
    }
    return false;
}

typedef struct {
    int height;
    GfxColor fill;
} SelectionFill;

static void fill_selection(void *ctx, float y, float x0, float x1, int first, int last) {
    (void)first;
    (void)last;
    const SelectionFill *selection = ctx;
    gfx_draw_rectangle((int)x0, (int)y, (int)(x1 - x0), selection->height, selection->fill);
}

static bool selected_row(const TextPaneCtx *tp) {
    return tp->block_selection ? tp->row >= tp->block_top && tp->row <= tp->block_bottom
                               : tp->has_selection && tp->row >= tp->sel_start.row && tp->row <= tp->sel_end.row;
}

static size_t leading_spaces(StrView text) {
    size_t n = 0;
    while (n < text.len && text.ptr[n] == ' ')
        n++;
    return n;
}

static void align_line(TextPaneCtx *tp, const TextRowLayout *layout, StrView draw) {
    if (layout->row_wrap_slots != 1 || (tp->row == tp->pane->cursor.row && !tp->buf->mepml_view)) return;
    const MepmlRowIntEntry *align = editor_org_row_map_get(&tp->buf->mepml_row_align, tp->row);
    if (!align) return;
    int lead = (int)leading_spaces(draw);
    if (lead == (int)draw.len) return;
    int end = (int)draw.len;
    while (end > lead && draw.ptr[end - 1] == ' ')
        end--;
    int avail = row_min(ed_text_width(&g_editor), (int)((tp->w - (tp->text_x - tp->x) - kMarginX) / g_char_width));
    int room = avail - ByteOffsetToColumn(draw, end);
    if (room > 0) tp->text_x += (align->value == 1 ? (float)((room + lead) / 2 - lead) : (float)room) * g_char_width;
}

static void draw_selection(TextPaneCtx *tp, const TextRowLayout *layout, DisplayLine *line) {
    if (!selected_row(tp)) return;
    int len = (int)line->raw.len;
    int a = 0, b = len + 1;
    if (tp->block_selection) {
        a = tp->block_left;
        if (tp->block_right >= 0) b = tp->block_right + 1;
    } else if (!tp->linewise_selection) {
        if (tp->row == tp->sel_start.row) a = tp->sel_start.col;
        if (tp->row == tp->sel_end.row) b = tp->sel_end.col + 1;
    }
    SelectionFill sel = {tp->line_height, ResolveHlGroup(SV_LIT("Visual"))};
    sel.fill.a = 160;
    const OrgTableWrapRow *table = layout->tbl_wrap;
    if (!layout->tbl_wrap_runs) {
        ForEachWrapPiece(display_col(line, a), display_col(line, b), layout->row_wrap_cols, tp->text_x, layout->ly,
                         layout->row_pitch, fill_selection, &sel);
    } else if (a <= 0 && b > len) {
        gfx_draw_rectangle((int)(tp->text_x + (float)table->indent * g_char_width), (int)layout->ly,
                           (int)((float)table->width * g_char_width), tp->line_height * (int)table->lines.len,
                           sel.fill);
    } else {
        TablePiece part = {0};
        while (next_table_piece(&part, table, a, b)) {
            int c0 = ByteOffsetToColumn(part.text, part.start), c1 = ByteOffsetToColumn(part.text, part.end);
            gfx_draw_rectangle((int)(tp->text_x + (float)c0 * g_char_width),
                               (int)(layout->ly + (float)(part.run->line * tp->line_height)),
                               (int)(((float)(c1 - c0)) * g_char_width), tp->line_height, sel.fill);
        }
    }
}

static const Decoration *line_background(TextPaneCtx *tp, const TextRowLayout *layout, const DisplayLine *line,
                                         bool *plain) {
    float shift = 0;
    if (tp->row == tp->pane->cursor.row && editor_org_row_map_get(&tp->buf->mepml_single_line_rows, tp->row)) {
        int avail = (int)((tp->x + tp->w - kMarginX - tp->text_x_left) / g_char_width);
        int over = ByteOffsetToColumn(line->raw, tp->pane->cursor.col) - row_max(1, avail - 6);
        if (over > 0) shift = (float)over * g_char_width;
        tp->cursor_row_shift = shift;
        tp->text_x -= shift;
    }
    TextPaneLineNumber(tp, layout->row_in_column, tp->row, layout->ly);
    if (shift > 0) {
        gfx_end_scissor_mode();
        gfx_begin_scissor_mode((int)tp->text_x_left, (int)tp->content_y, (int)(tp->x + tp->w - tp->text_x_left),
                               (int)tp->content_h);
        tp->row_clipped = true;
    }
    const Decoration *sign = NULL;
    for (size_t i = 0; i < line->decos.len; i++) {
        const Decoration *d = line->decos.items[i];
        if (d->whole_line && d->hl_group.len) {
            GfxColor tint = ResolveHlGroup(str_view(&d->hl_group));
            tint.a = 40;
            gfx_draw_rectangle((int)tp->x, (int)layout->row_block_y, (int)tp->w, layout->row_block_h, tint);
            *plain = false;
        }
        if ((d->sign.len || d->sign_shape.len) && d->priority > (sign ? sign->priority : -1) && !tp->presenting)
            sign = d;
    }
    return sign;
}

static bool has_row(const MepmlInts *rows, int row) {
    for (size_t i = 0; i < rows->len; i++)
        if (rows->items[i] == row) return true;
    return false;
}

static void add_rule(TextPaneCtx *tp, const OrgTableGrid *table, OrgTableRule rule) {
    if (table->rule.set) {
        rule.colored = true;
        rule.color =
            table->rule.hl.len ? gfx_fade(ResolveHlGroup(str_view(&table->rule.hl)), table->rule.alpha) : (GfxColor){0};
    }
    array_push(&tp->org_table_rules, rule);
}

static void table_background(TextPaneCtx *tp, const TextRowLayout *layout, const OrgTableGrid *tbl, StrView raw,
                             bool plain) {
    const OrgTableWrapRow *wrap = layout->tbl_wrap;
    int indent = wrap ? wrap->indent : tbl->indent, width = wrap ? wrap->width : tbl->width;
    float x = tp->text_x + (float)indent * g_char_width, w = (float)width * g_char_width;
    float pad = (float)(ed_row_top_pad_slots(&g_editor, tp->buf, tp->row, tp->pane->text_cols) * tp->line_height);
    float y = layout->ly - pad, h = (float)layout->row_body_h;
    bool header = tbl->header_end_row >= 0 && tp->row <= tbl->header_end_row;
    const int *stripe = intmap_get(&tp->org_table_stripe, (uint64_t)tp->row);
    int alpha = header ? 44 : stripe && *stripe == 1 ? 26 : 12;
    bool first = tp->row == tbl->start_row, last = tp->row == tbl->end_row;
    GfxColor wash = ResolveHlGroup(SV_LIT("Accent"));
    float strength = 1;
    if (tbl->look.wash.set) {
        wash = tbl->look.wash.hl.len ? ResolveHlGroup(str_view(&tbl->look.wash.hl)) : (GfxColor){0};
        strength = tbl->look.wash.hl.len ? fminf(1, fmaxf(0, tbl->look.wash.alpha)) : 0;
    }
    wash.a = (unsigned char)lroundf((float)alpha * strength);
    TextPaneDrawOrgTableBand(tp, (GfxRectangle){x, y, w, h + pad}, first, last, true, true, wash);
    bool fresh = false;
    OrgTableBox *box = intmap_put(&tp->org_table_boxes, (uintptr_t)tbl, &fresh);
    float top = y - (first ? 0 : (float)tp->line_height), bot = layout->ly + h + (last ? 0 : (float)tp->line_height);
    if (fresh || box->rect.width <= 0) {
        box->rect = (GfxRectangle){x, top, w, bot - top};
        box->active = tp->is_active && tp->pane->cursor.row >= tbl->start_row && tp->pane->cursor.row <= tbl->end_row;
    } else {
        float right = fmaxf(box->rect.x + box->rect.width, x + w);
        float bottom = fmaxf(box->rect.y + box->rect.height, bot);
        box->rect.x = fminf(box->rect.x, x);
        box->rect.y = fminf(box->rect.y, top);
        box->rect.width = right - box->rect.x;
        box->rect.height = bottom - box->rect.y;
    }
    if (has_row(&tbl->sep_rows, tp->row)) {
        add_rule(tp, tbl,
                 (OrgTableRule){.rect = {x, layout->ly, w, h},
                                .horizontal = true,
                                .wash = wash,
                                .round_top = first,
                                .round_bot = last});
        return;
    }
    if (plain && !selected_row(tp)) {
        size_t left = sv_find_char(raw, '|', 0), right = sv_rfind_char(raw, '|');
        int caret = tp->is_active && tp->pane->cursor.row == tp->row ? tp->pane->cursor.col : -1;
        if (caret < 0 || left == SIZE_MAX || caret > (int)left)
            array_push(&tp->org_table_conceals,
                       ((OrgTableConceal){{x, layout->ly, g_char_width, h}, wash, first, last, true, false}));
        if (caret < 0 || right == SIZE_MAX || caret < (int)right)
            array_push(&tp->org_table_conceals,
                       ((OrgTableConceal){
                           {x + w - g_char_width, layout->ly, g_char_width, h}, wash, first, last, false, true}));
    }
    for (size_t i = 0; i < tbl->rule_cols.len; i++) {
        int rc = tbl->rule_cols.items[i];
        if (rc == indent || rc == indent + width - 1) continue;
        add_rule(tp, tbl, (OrgTableRule){.rect = {tp->text_x + ((float)rc + 0.5f) * g_char_width, y, 1, h + pad}});
    }
}

static void draw_table_features(TextPaneCtx *tp, const TextRowLayout *layout, StrView raw, bool plain) {
    const OrgTableGrid *const *entry = intmap_get(&tp->org_table_of_row, (uint64_t)tp->row);
    bool raw_row = !entry || has_row(&(*entry)->raw_rows, tp->row);
    if (!raw_row) table_background(tp, layout, *entry, raw, plain);
    if (!tp->is_mepml_buffer) return;
    MepmlCellImageBoxList pics = {0};
    int slots = ed_mepml_table_image_boxes(&g_editor, tp->buf, tp->row, &pics);
    if (slots) {
        float top = layout->ly - (float)(slots * tp->line_height) +
                    (raw_row ? 0 : (float)(tp->line_height * layout->row_wrap_slots) * 0.5f);
        for (size_t i = 0; i < pics.len; i++) {
            const MepmlCellImageBox *pic = &pics.items[i];
            const GfxTexture2D *tex = GetOrLoadOrgInlineImageTexture(str_view(&pic->image->path));
            if (!tex || tex->width <= 0) continue;
            gfx_draw_texture_pro(*tex, (GfxRectangle){0, 0, (float)tex->width, (float)tex->height},
                                 (GfxRectangle){tp->text_x + pic->x, top + pic->y, pic->w, pic->h}, (GfxVector2){0}, 0,
                                 (GfxColor)GFX_WHITE_INIT);
        }
    }
    array_free(&pics);
}

static void heading_text(StrView text, float x, float y, float fs, float cw, const MepmlHeadingLook *look,
                         GfxColor color) {
    if (!look->bold && !look->italic)
        DrawLineFast(text, x, y, fs, color, cw);
    else
        DrawStyledRun(text, x, y - 0.78f * (g_font_size - fs), ByteOffsetToColumn(text, (int)text.len),
                      fs / g_font_size, SV_LIT(""), look->bold, look->italic, 0, color);
}

static bool draw_heading(TextPaneCtx *tp, const TextRowLayout *layout, DisplayLine *line) {
    if (!line->headline || (tp->is_active && tp->row == tp->pane->cursor.row && !tp->buf->mepml_view) ||
        (tp->has_selection && tp->row >= tp->sel_start.row && tp->row <= tp->sel_end.row) ||
        (tp->block_selection && tp->row >= tp->block_top && tp->row <= tp->block_bottom) || layout->row_wrap_slots > 1)
        return false;
    OrgHeadingStyle style = ed_heading_style_for_row(tp->buf, tp->row);
    float scale = fminf(style.scale, ((float)(tp->line_height * style.slots) - 2.0f) / g_font_size);
    float avail = tp->w - (tp->text_x - tp->x) - kMarginX;
    StrView text = line->draw;
    if (text.len) scale = fminf(scale, fmaxf(1, avail) / ((float)text.len * g_char_width));
    if (scale <= 1.001f) return false;
    int level = ed_heading_level_for_row(tp->buf, tp->row);
    float fs = g_font_size * scale, cw = g_char_width * scale, x = tp->text_x, y = layout->ly;
    const MepmlHeadingLookEntry *entry = editor_org_row_map_get(&tp->buf->mepml_heading_look, tp->row);
    MepmlHeadingLook look = entry ? entry->value : (MepmlHeadingLook){0};
    StrView group = look.color_hl.len ? str_view(&look.color_hl)
                    : level == 1      ? SV_LIT("OrgHeadlineLevel1")
                    : level == 2      ? SV_LIT("OrgHeadlineLevel2")
                                      : SV_LIT("OrgHeadlineLevel3");
    size_t lead = leading_spaces(text);
    float indent = lead == text.len ? 0 : (float)lead * cw;
    float width = (float)(ByteOffsetToColumn(text, (int)text.len)) * cw;
    float room = avail - width;
    if (look.align && room > 0) x += look.align == 1 ? floorf((room + indent) * 0.5f) - indent : floorf(room);
    heading_text(text, x, y, fs, cw, &look, ResolveHlGroup(group));
    if (width > indent && (look.underline || look.strike)) {
        GfxColor c = ResolveHlGroup(look.line_hl.len ? str_view(&look.line_hl) : group);
        int thick = row_max(1, (int)roundf(fs / 14));
        if (look.underline)
            gfx_draw_rectangle((int)(x + indent), (int)(y + fs * 0.98f), (int)(width - indent), thick, c);
        if (look.strike) gfx_draw_rectangle((int)(x + indent), (int)(y + fs * 0.56f), (int)(width - indent), thick, c);
    }
    UiPaneDecoWalk walk = {0};
    for (const Decoration *d; (d = ui_pane_next_deco(&line->decos, &walk)) != NULL;) {
        if (d->whole_line || d->virt_overlay || !d->hl_group.len || d->has_fg_color || d->underline ||
            d->strikethrough || d->col_end <= d->col_start)
            continue;
        int a = row_min((int)text.len, display_col(line, row_min((int)line->raw.len, d->col_start)));
        int b = row_min((int)text.len, display_col(line, row_min((int)line->raw.len, d->col_end)));
        if (b > a)
            heading_text(sv_sub(text, (size_t)a, (size_t)(b - a)), x + (float)a * cw, y, fs, cw, &look,
                         ResolveHlGroup(str_view(&d->hl_group)));
    }
    return true;
}

typedef struct {
    int pane, row, col;
    size_t len;
    char target[];
} LinkHit;
static void follow_link(void *data) {
    const LinkHit *hit = data;
    ed_focus_pane_by_id(&g_editor, hit->pane);
    if (hit->len)
        ed_org_follow_link_target_on(&g_editor, hit->row, (StrView){hit->target, hit->len});
    else
        ed_org_follow_link_at(&g_editor, hit->row, hit->col);
}

static void register_link(const TextPaneCtx *tp, GfxRectangle rect, int col, StrView target) {
    size_t size = sizeof(LinkHit) + target.len;
    LinkHit *hit = malloc(size);
    if (!hit) return;
    hit->pane = tp->pane->id;
    hit->row = tp->row;
    hit->col = col;
    hit->len = target.len;
    if (target.len) memcpy(hit->target, target.ptr, target.len);
    RegisterClickRegionOnTop(rect, ui_action_with_data(follow_link, hit, size));
    free(hit);
}

static void span_rules(GfxRectangle rect, GfxColor color, bool underline, bool strike) {
    if (underline) gfx_draw_rectangle((int)rect.x, (int)(rect.y + rect.height - 2), (int)rect.width, 1, color);
    if (strike) gfx_draw_rectangle((int)rect.x, (int)(rect.y + rect.height / 2), (int)rect.width, 1, color);
}

static GfxColor span_color(const Decoration *d, StrView group) {
    if (d->has_fg_color) return (GfxColor){d->fg_color.r, d->fg_color.g, d->fg_color.b, d->fg_color.a};
    return ResolveHlGroup(group.len ? group : SV_LIT("Normal"));
}

static GfxColor span_tint(const Decoration *d) {
    return gfx_fade(ResolveHlGroup(d->hl_group.len ? str_view(&d->hl_group) : SV_LIT("Yellow")), 0.28f);
}

static GfxRectangle piece_rect(const TextPaneCtx *tp, const TextRowLayout *layout, const TablePiece *piece) {
    int a = ByteOffsetToColumn(piece->text, piece->start), b = ByteOffsetToColumn(piece->text, piece->end);
    return (GfxRectangle){tp->text_x + (float)a * g_char_width,
                          layout->ly + (float)(piece->run->line * tp->line_height), ((float)(b - a)) * g_char_width,
                          (float)tp->line_height};
}

typedef struct {
    int line, start, end;
} ItalicRange;
typedef ARRAY(ItalicRange) ItalicRanges;
static int compare_italic(const void *a, const void *b) {
    const ItalicRange *x = a, *y = b;
    return x->line != y->line ? x->line - y->line : x->start - y->start;
}

static void draw_wrapped_base(const TextPaneCtx *tp, const TextRowLayout *layout, const DisplayLine *line) {
    const OrgTableWrapRow *table = layout->tbl_wrap;
    ItalicRanges ranges = {0};
    if (layout->tbl_wrap_runs && !layout->plain_row) {
        for (size_t i = 0; i < line->decos.len; i++) {
            const Decoration *d = line->decos.items[i];
            if (!d->italic || d->whole_line || d->virt_text_eol || d->bg_fill || d->col_end <= d->col_start ||
                (d->virt_overlay && !d->virt_text.len))
                continue;
            TablePiece part = {0};
            while (next_table_piece(&part, table, d->col_start, d->col_end)) {
                if (!part.run->math.len) array_push(&ranges, ((ItalicRange){part.run->line, part.start, part.end}));
            }
        }
        if (ranges.len > 1) qsort(ranges.items, ranges.len, sizeof(ItalicRange), compare_italic);
    }
    size_t next = 0;
    for (size_t i = 0; i < table->lines.len; i++) {
        const OrgDocTableWrapLine *row = &table->lines.items[i];
        StrView text = str_view(&row->text);
        float y = layout->ly + (float)((int)i * tp->line_height);
        // Leave italic ranges blank for the slanted glyph pass.
        int at = 0;
        for (;;) {
            bool more = next < ranges.len && ranges.items[next].line == (int)i;
            int end = more ? ranges.items[next].start : (int)text.len;
            if (end > at)
                DrawLineFast(sv_sub(text, (size_t)at, (size_t)(end - at)),
                             tp->text_x + (float)(ByteOffsetToColumn(text, at)) * g_char_width, y, g_font_size,
                             ResolveHlGroup(SV_LIT("Normal")), 0);
            if (!more) break;
            at = row_max(at, ranges.items[next++].end);
        }
        for (size_t j = 0; j < row->links.len; j++) {
            const OrgDocTableWrapLink *lk = &row->links.items[j];
            int a = row_max(0, lk->col_start), b = row_min((int)text.len, lk->col_end);
            if (b <= a) continue;
            int start = ByteOffsetToColumn(text, a), end = ByteOffsetToColumn(text, b);
            GfxRectangle rect = {tp->text_x + (float)start * g_char_width, y, ((float)(end - start)) * g_char_width,
                                 (float)tp->line_height};
            GfxColor color = ResolveHlGroup(lk->hl.len       ? str_view(&lk->hl)
                                            : lk->target.len ? SV_LIT("Blue")
                                                             : SV_LIT("Normal"));
            StrView piece = sv_sub(text, (size_t)a, (size_t)(b - a));
            if (lk->italic)
                DrawItalicColumns(piece, rect.x, y, color);
            else
                DrawGridText(piece, rect.x, y, color, lk->bold);
            span_rules(rect, color, (lk->target.len && !lk->concealed) || lk->underline, lk->strike);
            if (lk->target.len) register_link(tp, rect, 0, str_view(&lk->target));
        }
    }
    array_free(&ranges);
}

static void draw_wrapped_table(const TextPaneCtx *tp, const TextRowLayout *layout, const DisplayLine *line) {
    draw_wrapped_base(tp, layout, line);
    if (!layout->tbl_wrap_runs) return;
    const OrgTableWrapRow *table = layout->tbl_wrap;
    UiPaneDecoWalk walk = {0};
    for (const Decoration *d; (d = ui_pane_next_deco(&line->decos, &walk)) != NULL;) {
        if (d->whole_line || d->virt_text_eol || d->col_end <= d->col_start || (d->virt_overlay && !d->virt_text.len))
            continue;
        if (layout->plain_row && !sv_eq_cstr(str_view(&d->hl_group), "IncSearch")) continue;
        int a = d->col_start, b = d->col_end;
        if (d->has_fg_color && !d->virt_overlay) {
            a = (int)ColumnToByteOffset(line->raw, a);
            b = (int)ColumnToByteOffset(line->raw, b);
        }
        StrView group = str_view(d->virt_overlay ? &d->virt_text_hl : &d->hl_group);
        if (!group.len && !d->has_fg_color && !d->bold && !d->italic && !d->underline && !d->strikethrough) continue;
        GfxColor color = span_color(d, group);
        TablePiece part = {0};
        while (next_table_piece(&part, table, a, b)) {
            if (part.run->math.len) continue;
            StrView piece = sv_sub(part.text, (size_t)part.start, (size_t)(part.end - part.start));
            GfxRectangle rect = piece_rect(tp, layout, &part);
            if (d->bg_fill) {
                gfx_draw_rectangle((int)rect.x, (int)rect.y, (int)rect.width, tp->line_height, span_tint(d));
                DrawGridText(piece, rect.x, rect.y, ResolveHlGroup(SV_LIT("Normal")), false);
                continue;
            }
            span_rules(rect, color, d->underline, d->strikethrough);
            if (d->italic)
                DrawItalicColumns(piece, rect.x, rect.y, color);
            else if (d->bold || (!d->underline && !d->strikethrough))
                DrawGridText(piece, rect.x, rect.y, color, d->bold);
        }
    }
    if (tp->show_org_latex) {
        int drawn = -1;
        for (size_t i = 0; i < table->runs.len; i++) {
            const OrgDocTableWrapRun *r = &table->runs.items[i];
            if (!r->math.len || r->src_start == drawn) continue;
            drawn = r->src_start;
            const GfxTexture2D *tex = GetOrLoadOrgLatexTexture(str_view(&r->math));
            if (!tex || r->line < 0 || r->line >= (int)table->lines.len) continue;
            StrView t = str_view(&table->lines.items[r->line].text);
            TablePiece part = {r, t, row_min(r->col_start, (int)t.len), row_min(r->col_end, (int)t.len), 0};
            GfxRectangle rect = piece_rect(tp, layout, &part);
            float scale = tex->width > 0 && rect.width < (float)tex->width ? rect.width / (float)tex->width : 1;
            OrgLatexInlineSpan span = {.height = (int)ceilf((float)r->math_height * scale),
                                       .baseline = r->math_baseline < 0 ? -1 : r->math_baseline * scale};
            float x = rect.x + (rect.width - (float)tex->width * scale) / 2,
                  y = rect.y + ed_inline_math_top_offset(&g_editor, &span);
            gfx_draw_texture_ex(*tex, (GfxVector2){x, y}, 0, scale, (GfxColor)GFX_WHITE_INIT);
        }
    }
    const OrgLinkSpanList *links = ed_org_link_spans_for_row(&g_editor, tp->pane->buffer_id, tp->row);
    if (links)
        for (size_t i = 0; i < links->len; i++) {
            const OrgDocLinkSpan *link = &links->items[i];
            TablePiece part = {0};
            while (next_table_piece(&part, table, link->col_start, link->col_end))
                register_link(tp, piece_rect(tp, layout, &part), link->col_start, SV_LIT(""));
        }
}

typedef struct {
    TextPaneCtx *tp;
    const TextRowLayout *layout;
    DisplayLine *line;
    const Decoration *d;
    GfxColor color;
    int vcol;
    float min_width;
} SpanPaint;

static void paint_pieces(SpanPaint *paint, int start, int end, WrapPieceFn fn) {
    const TextRowLayout *layout = paint->layout;
    ForEachWrapPiece(start, end, layout->row_wrap_cols, paint->tp->text_x, layout->ly, layout->row_pitch, fn, paint);
}

static void draw_fragment(GfxFont font, StrView part, float x, float y, GfxColor color, bool bold) {
    Str copy = str_from(part);
    gfx_draw_text_ex(font, str_cstr(&copy), (GfxVector2){x, y}, g_font_size, 0, color);
    if (bold) gfx_draw_text_ex(font, str_cstr(&copy), (GfxVector2){x + 1, y}, g_font_size, 0, color);
    str_free(&copy);
}

static void paint_foreground(void *ctx, float y, float x, float right, int a, int b) {
    (void)right;
    SpanPaint *p = ctx;
    int start = draw_byte(p->line, a), end = draw_byte(p->line, b);
    StrView text = sv_sub(p->line->draw, (size_t)start, (size_t)(end - start));
    if (p->d->has_bg_color || p->d->bg_fill)
        draw_fragment(g_font, text, x, y, p->color, false);
    else if (p->d->has_fg_color)
        draw_fragment(g_terminal_font, text, x, y, p->color, false);
    else
        DrawGridText(text, x, y, p->color, false);
}

static void cover_span(TextPaneCtx *tp, float x, float y, float width) {
    gfx_draw_rectangle((int)x, (int)y, (int)width, tp->line_height, tp->page_bg);
    TextPaneCoverCardWash(tp, tp->row, x, y, width, (float)tp->line_height);
}

static void paint_face(void *ctx, float y, float x, float right, int a, int b) {
    SpanPaint *p = ctx;
    const Decoration *d = p->d;
    float h = (float)p->tp->line_height;
    span_rules((GfxRectangle){x, y, right - x, h}, p->color, d->underline, d->strikethrough);
    if (!d->bold && !d->italic) return;
    StrView text = sv_sub(p->line->draw, (size_t)a, (size_t)(b - a));
    if (d->bold) draw_fragment(g_font, text, x, y, p->color, true);
    if (d->italic) {
        float pad = h * 0.25f;
        cover_span(p->tp, x - pad, y, right - x + pad * 2);
        DrawItalicColumns(text, x, y, p->color);
    }
}

static double linear_channel(unsigned char v) {
    double c = v / 255.0;
    return c <= 0.03928 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

// Whether no part of display columns [start, end) is in the visible band
// (what ForEachWrapPiece would find, before any colour is looked up).
static bool span_off_screen(const SpanPaint *p, int start, int end) {
    const int cols = p->layout->row_wrap_cols, pitch = p->layout->row_pitch;
    if (cols <= 0 || pitch <= 0 || end <= start) return false;
    const float ly = p->layout->ly;
    return ly + (float)(((end - 1) / cols + 1) * pitch) < g_wrap_cull_top ||
           ly + (float)(start / cols * pitch) > g_wrap_cull_bottom;
}

static bool paint_source(SpanPaint *p) {
    const Decoration *d = p->d;
    DisplayLine *line = p->line;
    if (d->whole_line || d->col_end <= d->col_start) return false;
    int a = row_min((int)line->raw.len, d->col_start), b = row_min((int)line->raw.len, d->col_end);
    int start = display_col(line, span_col(line, a)), end = display_col(line, span_col(line, b));
    if (!d->has_fg_color && span_off_screen(p, start, end)) return d->has_bg_color || d->bg_fill;
    if (d->has_bg_color || d->bg_fill) {
        GfxColor bg;
        if (d->has_bg_color) {
            bg = (GfxColor){d->bg_color.r, d->bg_color.g, d->bg_color.b, 255};
            double lum = 0.2126 * linear_channel(bg.r) + 0.7152 * linear_channel(bg.g) + 0.0722 * linear_channel(bg.b);
            p->color = lum > 0.179 ? (GfxColor){0, 0, 0, 255} : (GfxColor)GFX_WHITE_INIT;
        } else {
            bg = span_tint(d);
            p->color = ResolveHlGroup(SV_LIT("Normal"));
        }
        SelectionFill fill = {p->tp->line_height, bg};
        ForEachWrapPiece(start, end, p->layout->row_wrap_cols, p->tp->text_x, p->layout->ly, p->layout->row_pitch,
                         fill_selection, &fill);
        paint_pieces(p, start, end, paint_foreground);
        return true;
    }
    if (!d->underline && !d->bold && !d->italic && (d->hl_group.len || d->has_fg_color)) {
        p->color = span_color(d, str_view(&d->hl_group));
        if (d->has_fg_color) {
            if (ColumnToByteOffset(line->raw, d->col_end) > ColumnToByteOffset(line->raw, d->col_start))
                paint_pieces(p, display_col(line, d->col_start), display_col(line, d->col_end), paint_foreground);
        } else
            paint_pieces(p, start, end, paint_foreground);
    }
    if (!(d->virt_overlay && d->virt_text.len) && (d->underline || d->strikethrough || d->bold || d->italic)) {
        p->color = ResolveHlGroup(d->hl_group.len ? str_view(&d->hl_group) : SV_LIT("Normal"));
        paint_pieces(p, start, end, paint_face);
    }
    return false;
}

static void paint_cover(void *ctx, float y, float x, float right, int a, int b) {
    (void)a;
    (void)b;
    SpanPaint *p = ctx;
    cover_span(p->tp, x, y, fmaxf(right - x, p->min_width));
    p->min_width = 0;
}

static void paint_replacement(void *ctx, float y, float x, float right, int a, int b) {
    SpanPaint *p = ctx;
    const Decoration *d = p->d;
    StrView text = str_view(&d->virt_text);
    size_t start = ColumnToByteOffset(text, a - p->vcol), end = ColumnToByteOffset(text, b - p->vcol);
    StrView part = sv_sub(text, start, end - start);
    if (d->italic && d->virt_overlay)
        DrawItalicColumns(part, x, y, p->color);
    else
        DrawGridText(part, x, y, p->color, d->bold && d->virt_overlay);
    if (d->virt_overlay && right > x)
        span_rules((GfxRectangle){x, y, right - x, (float)p->tp->line_height}, p->color, d->underline,
                   d->strikethrough);
}

static GfxVector2 line_pos(const TextPaneCtx *tp, const TextRowLayout *layout, int col) {
    return WrapPos(col, layout->row_wrap_cols, tp->text_x, layout->ly, layout->row_pitch);
}

static void paint_virtual(SpanPaint *p) {
    const Decoration *d = p->d;
    TextPaneCtx *tp = p->tp;
    const TextRowLayout *layout = p->layout;
    StrView text = str_view(&d->virt_text), group = str_view(&d->virt_text_hl);
    const OrgCardConcealedRow *card =
        d->virt_text_eol ? intmap_get(&tp->org_card_concealed_rows, (uint64_t)tp->row) : NULL;
    if (card)
        array_push(&tp->org_card_eol_texts,
                   ((OrgCardEolText){card->first, str_from(text), ResolveHlGroup(group), layout->ly, card->second}));
    if (layout->ghost) return;
    if (d->virt_overlay && (d->virt_scale != 1 || d->virt_family.len)) {
        StrView family = str_view(&d->virt_family);
        int cols = StyledRunCols(text, d->virt_scale, family, d->bold, d->italic);
        GfxVector2 pos = line_pos(tp, layout, display_col(p->line, d->col_start));
        GfxColor color = span_color(d, group);
        DrawStyledRun(text, pos.x, pos.y, cols, d->virt_scale, family, d->bold, d->italic, d->virt_raise, color);
        if (d->underline)
            gfx_draw_rectangle((int)pos.x, (int)(pos.y + (float)tp->line_height - 2), (int)((float)cols * g_char_width),
                               1, color);
        if (d->strikethrough)
            gfx_draw_rectangle((int)pos.x, (int)(pos.y + g_font_size * 0.78f - g_font_size * d->virt_scale * 0.3f),
                               (int)((float)cols * g_char_width), 1, color);
        return;
    }
    if (card) return;
    int cols = ByteOffsetToColumn(text, (int)text.len);
    int col = display_col(p->line, d->virt_text_eol ? (int)p->line->raw.len + 1 : d->col_start);
    if (d->virt_overlay && d->virt_insert) col = row_max(0, col - cols);
    p->vcol = col;
    p->color = ResolveHlGroup(group);
    float width = gfx_measure_text_ex(g_font, str_cstr(&d->virt_text), g_font_size, 0).x;
    if (d->virt_overlay && !collapsed_run(p->line, d)) {
        p->min_width = width;
        paint_pieces(p, col, row_max(display_col(p->line, d->col_end), col + cols), paint_cover);
    }
    int wrap = layout->row_wrap_cols;
    if (d->virt_overlay && wrap > 0 && col + cols > ((col / wrap) + 1) * wrap)
        paint_pieces(p, col, col + cols, paint_replacement);
    else {
        GfxVector2 pos = line_pos(tp, layout, col);
        paint_replacement(p, pos.y, pos.x, pos.x + width, col, col + cols);
    }
}

static void draw_decorations(TextPaneCtx *tp, const TextRowLayout *layout, DisplayLine *line) {
    UiPaneDecoWalk walk = {0};
    for (const Decoration *d; (d = ui_pane_next_deco(&line->decos, &walk)) != NULL;) {
        if (layout->plain_row && !d->whole_line && !d->virt_text_eol && !d->virt_insert &&
            !sv_eq_cstr(str_view(&d->hl_group), "IncSearch"))
            continue;
        bool math = false;
        if (!d->whole_line && !d->virt_text_eol)
            for (size_t j = 0; j < line->runs.len; j++) {
                const ConcealRun *r = &line->runs.items[j];
                if (r->math && d->col_start >= r->start && d->col_end <= r->end) {
                    math = true;
                    break;
                }
            }
        if (math) continue;
        SpanPaint paint = {.tp = tp, .layout = layout, .line = line, .d = d};
        if (paint_source(&paint)) continue;
        if (d->virt_text.len) paint_virtual(&paint);
        if (d->has_swatch) {
            GfxVector2 pos = line_pos(tp, layout, display_col(line, d->col_start));
            float sw = fmaxf(4, g_char_width - 2);
            gfx_draw_rectangle((int)pos.x, (int)(pos.y + ((float)tp->line_height - sw) / 2), (int)sw, (int)sw,
                               (GfxColor){d->swatch_color.r, d->swatch_color.g, d->swatch_color.b, 255});
        }
    }
}

static void draw_inline_content(TextPaneCtx *tp, const TextRowLayout *layout, DisplayLine *line) {
    if (layout->tbl_wrap) return;
    if (tp->is_heading_buffer && layout->row_wrap_slots <= 1) {
        const OrgLinkSpanList *links = ed_org_link_spans_for_row(&g_editor, tp->pane->buffer_id, tp->row);
        if (links)
            for (size_t i = 0; i < links->len; i++) {
                const OrgDocLinkSpan *link = &links->items[i];
                int col = display_col(line, link->col_start);
                int width = row_max(display_col(line, link->col_end) - col, (int)link->display.len);
                register_link(tp,
                              (GfxRectangle){tp->text_x + (float)col * g_char_width, layout->ly,
                                             (float)width * g_char_width, (float)tp->line_height},
                              link->col_start, SV_LIT(""));
            }
    }
    if (!tp->show_org_latex) return;
    const OrgLatexInlineRowEntry *entry = editor_org_row_map_get(&tp->buf->org_latex_inline, tp->row);
    if (!entry) return;
    for (size_t i = 0; i < entry->value.len; i++) {
        const OrgLatexInlineSpan *span = &entry->value.items[i];
        if (ed_org_latex_inline_revealed(&g_editor, tp->buf, span, tp->row, layout->latex_reveal_cursor)) continue;
        const GfxTexture2D *tex = GetOrLoadOrgLatexTexture(str_view(&span->path));
        if (!tex) continue;
        int start = display_col(line, span->col_start);
        GfxVector2 pos = line_pos(tp, layout, start);
        float cover = -1;
        for (size_t j = 0; j < line->runs.len; j++) {
            const ConcealRun *r = &line->runs.items[j];
            if (r->start == span->col_start && r->end == span->col_end) {
                cover = (float)r->width * g_char_width;
                break;
            }
        }
        if (cover < 0) {
            cover = fmaxf(((float)(display_col(line, span->col_end) - start)) * g_char_width,
                          (float)tex->width + g_char_width * 2);
            gfx_draw_rectangle((int)pos.x, (int)pos.y, (int)cover, tp->line_height, tp->page_bg);
        }
        float x = pos.x + (cover - (float)tex->width) / 2, y = pos.y + ed_inline_math_top_offset(&g_editor, span);
        float width = (float)layout->row_wrap_cols * g_char_width;
        if (layout->row_wrap_cols > 0 && x - tp->text_x + (float)tex->width > width + 0.5f) {
            float done = 0;
            for (int guard = 0; done < (float)tex->width && guard < 64; guard++) {
                float piece = fminf((float)tex->width - done, tp->text_x + width - x);
                if (piece > 0) {
                    gfx_draw_texture_pro(*tex, (GfxRectangle){done, 0, piece, (float)tex->height},
                                         (GfxRectangle){x, y, piece, (float)tex->height}, (GfxVector2){0}, 0,
                                         (GfxColor)GFX_WHITE_INIT);
                    done += piece;
                }
                x = tp->text_x;
                y += (float)layout->row_pitch;
            }
        } else
            gfx_draw_texture_ex(*tex, (GfxVector2){x, y}, 0, 1, (GfxColor)GFX_WHITE_INIT);
    }
}

typedef struct {
    TextPaneCtx *tp;
    int col;
    float top, height;
} HoverNote;
static void hover_note(void *ctx, float y, float x, float right, int a, int b) {
    (void)a;
    (void)b;
    const HoverNote *note = ctx;
    TextPaneCtx *tp = note->tp;
    if (PointInRect(tp->alt_mouse, &(GfxRectangle){x, y - note->top, right - x, note->height})) {
        tp->alt_hover_row = tp->row;
        tp->alt_hover_col = note->col;
    }
}

static void check_hover(TextPaneCtx *tp, const TextRowLayout *layout, DisplayLine *line) {
    if (layout->tbl_wrap_runs || !ed_mepml_alt_popup_visible(&g_editor) || tp->alt_mouse.y < layout->row_block_y ||
        tp->alt_mouse.y >= layout->row_block_y + (float)layout->row_block_h)
        return;
    for (size_t i = 0; i < tp->buf->mepml_alt_notes.len; i++) {
        const MepmlAltNote *note = &tp->buf->mepml_alt_notes.items[i];
        if (note->col_first < 0 || tp->row < note->first || tp->row > note->last) continue;
        int len = (int)line->raw.len;
        int a = tp->row == note->first ? row_min(len, note->col_first) : 0;
        int b = tp->row == note->last ? row_min(len, note->col_last) : len;
        if (b <= a) continue;
        InlineMathPad pad = layout->row_math_pad;
        HoverNote hit = {tp, a, (float)(pad.top * tp->line_height),
                         (float)((1 + pad.top + pad.bottom) * tp->line_height)};
        int start = display_col(line, a);
        ForEachWrapPiece(start, row_max(start + 1, display_col(line, b)), layout->row_wrap_cols, tp->text_x, layout->ly,
                         layout->row_pitch, hover_note, &hit);
    }
}

static void draw_sign(const TextPaneCtx *tp, float ly, const Decoration *d) {
    if (!d) return;
    StrView sign = str_view(&d->sign), sign_shape = str_view(&d->sign_shape), sign_hl = str_view(&d->sign_hl);
    bool sign_badge = d->sign_badge;
    if (sign_shape.len && !sign_badge) {
        const GfxColor mark = ResolveHlGroup(sign_hl);
        const float bar_w = fmaxf(2.0f, g_char_width * 0.26f);
        const float bar_x = tp->x + kMarginX + g_char_width * 0.22f;
        const float stripe_w = fmaxf(4.0f, g_char_width * 0.80f);
        const float stripe_h = fmaxf(3.0f, (float)(tp->line_height) * 0.16f);
        const bool bar = sv_eq_cstr(sign_shape, "bar") || sv_eq_cstr(sign_shape, "changedelete");
        if (bar) {
            gfx_draw_rectangle((int)(bar_x), (int)(ly) + 1, (int)(bar_w), row_max(1, tp->line_height - 2), mark);
        }
        if (sv_eq_cstr(sign_shape, "delete") || sv_eq_cstr(sign_shape, "changedelete")) {
            gfx_draw_rectangle((int)(bar_x), (int)(ly + (float)(tp->line_height) - stripe_h), (int)(stripe_w),
                               (int)(stripe_h), mark);
        } else if (sv_eq_cstr(sign_shape, "topdelete")) {
            gfx_draw_rectangle((int)(bar_x), (int)(ly), (int)(stripe_w), (int)(stripe_h), mark);
        }
    } else if (sign.len) {
        if (sign_badge) {
            const float cx = tp->x + kMarginX + g_char_width / 2.0f;
            const float cy = ly + (float)(tp->line_height) / 2.0f;
            const float r = g_char_width * 0.58f;
            const GfxColor badge = ResolveHlGroup(sign_hl);
            const bool hazard = sv_eq_cstr(sign_shape, "triangle");
            const float glyph_size = fmaxf(5.0f, r * (hazard ? 1.25f : 1.5f));
            float glyph_cy = cy;
            if (hazard) {
                gfx_draw_triangle((GfxVector2){cx, cy - r * 1.15f}, (GfxVector2){cx - r * 1.18f, cy + r * 0.85f},
                                  (GfxVector2){cx + r * 1.18f, cy + r * 0.85f}, badge);
                glyph_cy += r * 0.18f;
            } else {
                gfx_draw_circle((int)(cx), (int)(cy), r, badge);
            }
            const float sign_w_text = MeasureUiText(sign, glyph_size);
            DrawUiText(sign, (GfxVector2){cx - sign_w_text / 2.0f, glyph_cy - glyph_size / 2.0f}, glyph_size,
                       ResolveHlGroup(SV_LIT("NormalBg")), false);
        } else {
            DrawUiText(sign, (GfxVector2){tp->x + kMarginX, ly}, g_font_size, ResolveHlGroup(sign_hl), false);
        }
    }
}

static void draw_label(const TextPaneCtx *tp, GfxVector2 pos, const Str *label) {
    float width = gfx_measure_text_ex(g_font, str_cstr(label), g_font_size, 0).x + 4;
    gfx_draw_rectangle((int)pos.x, (int)pos.y, (int)width, tp->line_height, ResolveHlGroup(SV_LIT("PickerSelected")));
    gfx_draw_text_ex(g_font, str_cstr(label), (GfxVector2){pos.x + 2, pos.y}, g_font_size, 0,
                     ResolveHlGroup(SV_LIT("Warn")));
}

static void draw_matches(const TextPaneCtx *tp, const TextRowLayout *layout, DisplayLine *line) {
    if (tp->is_active && ed_is_hint_active(&g_editor)) {
        const HintMatchList *matches = ed_hint_matches(&g_editor);
        for (size_t i = 0; i < matches->len; i++) {
            const HintMatch *m = &matches->items[i];
            if (m->row == tp->row) draw_label(tp, line_pos(tp, layout, display_col(line, m->col)), &m->label);
        }
    }
    if (!ed_is_quick_jump_active(&g_editor)) return;
    gfx_draw_rectangle((int)tp->text_x_left, (int)layout->row_block_y, (int)(tp->x + tp->w - tp->text_x_left),
                       layout->row_block_h, gfx_fade(tp->page_bg, 0.6f));
    int len = (int)ed_quick_jump_query(&g_editor).len;
    const QuickJumpMatchList *matches = ed_quick_jump_matches(&g_editor);
    for (size_t i = 0; i < matches->len; i++) {
        const QuickJumpMatch *m = &matches->items[i];
        if (m->pane_id != tp->pane->id || m->row != tp->row) continue;
        int col = display_col(line, ByteOffsetToColumn(line->raw, m->col));
        for (int end = col + len; col < end; col++) {
            int at = draw_byte(line, col);
            if (at >= (int)line->draw.len) break;
            GfxVector2 pos = line_pos(tp, layout, col);
            gfx_draw_rectangle((int)pos.x, (int)pos.y, (int)g_char_width + 1, tp->line_height,
                               gfx_fade(ResolveHlGroup(SV_LIT("IncSearch")), 0.45f));
            draw_fragment(g_font, sv_sub(line->draw, (size_t)at, (size_t)(draw_byte(line, col + 1) - at)), pos.x, pos.y,
                          ResolveHlGroup(SV_LIT("Normal")), false);
        }
        if (m->label.len) draw_label(tp, line_pos(tp, layout, col), &m->label);
    }
}

static void draw_base(const TextPaneCtx *tp, const TextRowLayout *layout, DisplayLine *line) {
    GfxColor normal = ResolveHlGroup(SV_LIT("Normal"));
    int cols = layout->row_wrap_cols, pitch = layout->row_pitch;
    if (cols <= 0) {
        DrawLineFast(line->draw, tp->text_x, layout->ly, g_font_size, normal, 0);
        return;
    }
    int first = 0;
    if (pitch > 0 && layout->ly + (float)pitch < g_wrap_cull_top)
        first = row_min(layout->row_wrap_slots, (int)((g_wrap_cull_top - layout->ly) / (float)pitch));
    for (int s = first; s < layout->row_wrap_slots; s++) {
        float y = layout->ly + (float)(s * pitch);
        if (y > g_wrap_cull_bottom) break;
        int at = draw_byte(line, s * cols);
        if (at >= (int)line->draw.len) break;
        int end = draw_byte(line, (s + 1) * cols);
        DrawLineFast(sv_sub(line->draw, (size_t)at, (size_t)(end - at)), tp->text_x, y, g_font_size, normal, 0);
    }
}

int TextPaneDrawLine(TextPaneCtx *tp, const TextRowLayout *layout) {
    DisplayLine line = {0};
    prepare_line(&line, tp, layout);
    align_line(tp, layout, line.draw);
    draw_selection(tp, layout, &line);
    bool plain = layout->row_bg_plain;
    const Decoration *sign = line_background(tp, layout, &line, &plain);
    draw_table_features(tp, layout, line.raw, plain);
    if (ed_buffer_has_drag_resolver(&g_editor, tp->pane->buffer_id))
        array_push(
            &g_buffer_drag_row_rects,
            ((BufferRowRect){tp->pane->buffer_id, tp->row, {tp->x, layout->ly, tp->w, (float)layout->row_body_h}}));
    int extra = line.headline ? ed_heading_extra_slots_for_row(tp->buf, tp->row) : 0;
    if (!draw_heading(tp, layout, &line)) {
        if (layout->tbl_wrap)
            draw_wrapped_table(tp, layout, &line);
        else {
            draw_base(tp, layout, &line);
            draw_decorations(tp, layout, &line);
        }
    }
    draw_inline_content(tp, layout, &line);
    check_hover(tp, layout, &line);
    draw_sign(tp, layout->ly, sign);
    draw_matches(tp, layout, &line);
    free_line(&line);
    return extra;
}
