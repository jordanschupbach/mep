#include "ui_html_internal.h"

static void collect_rows(const DomNode *node, DomNodePtrList *rows, bool root) {
    bool loose = false;
    for (size_t i = 0; i < node->children.len; i++) {
        DomNode *child = node->children.items[i];
        if (child->type != DOM_ELEMENT || child->style.display_none) continue;
        if (child->style.table_role == HTML_TABLE_ROW)
            array_push(rows, child);
        else if (child->style.table_role == HTML_TABLE_ROW_GROUP)
            collect_rows(child, rows, false);
        else if (root && child->style.table_role == HTML_TABLE_CELL)
            loose = true;
    }
    if (loose) array_insert(rows, 0, (DomNode *)node);
}

DomNodePtrList HtmlTableRows(const DomNode *table) {
    DomNodePtrList rows = {0};
    collect_rows(table, &rows, true);
    return rows;
}

bool HtmlIsCell(const DomNode *n) {
    return n->type == DOM_ELEMENT && n->style.table_role == HTML_TABLE_CELL;
}
const DomNode *HtmlCellTable(const DomNode *cell) {
    const DomNode *n = cell->parent;
    while (n && n->style.table_role != HTML_TABLE_TABLE) {
        if (n->style.table_role != HTML_TABLE_ROW && n->style.table_role != HTML_TABLE_ROW_GROUP) return NULL;
        n = n->parent;
    }
    return n;
}

void HtmlCellPadding(const DomNode *cell, const HtmlLayoutCtx *ctx, float *l, float *r, float *t, float *b) {
    const ComputedStyle *cst = &cell->style;
    float fs = ctx->base_font_size * cst->font_scale;
    float fallback_h = 0, fallback_v = 0;
    if (html_tag(cell, "td") || html_tag(cell, "th")) {
        fallback_h = 6;
        fallback_v = 4;
        const DomNode *table = HtmlCellTable(cell);
        if (table && dom_has_attr(table, "cellpadding"))
            fallback_h = fallback_v = fmaxf(0, attr_px(table, "cellpadding")) * ctx->base_font_size / 16;
    }
    *l = cst->padding.left.set ? ResolveCssLength(&cst->padding.left, fs, 0.0f, ctx->base_font_size) : fallback_h;
    *r = cst->padding.right.set ? ResolveCssLength(&cst->padding.right, fs, 0.0f, ctx->base_font_size) : fallback_h;
    *t = cst->padding.top.set ? ResolveCssLength(&cst->padding.top, fs, 0.0f, ctx->base_font_size) : fallback_v;
    *b = cst->padding.bottom.set ? ResolveCssLength(&cst->padding.bottom, fs, 0.0f, ctx->base_font_size) : fallback_v;
}
float HtmlCellFixedWidth(const DomNode *cell, float table_w, float pad_lr, const HtmlLayoutCtx *ctx) {
    const ComputedStyle *cst = &cell->style;
    if (!cst->width.set || cst->width.auto_value) return 0.0f;
    if (cst->width.unit == CSS_UNIT_PERCENT && table_w <= 0.0f) return 0.0f;
    const float w = ResolveCssLength(&cst->width, ctx->base_font_size * cst->font_scale, table_w, ctx->base_font_size);
    return w <= 0.0f ? 0.0f : (cst->border_box || cst->width.unit == CSS_UNIT_PERCENT ? w : w + pad_lr);
}
static float absolute_length(const CssLength *l, float fs, float base) {
    return l->unit == CSS_UNIT_PERCENT ? 0 : ResolveCssLength(l, fs, 0, base);
}

float HtmlMaxContentWidth(const DomNode *node, const HtmlLayoutCtx *ctx) {

    const float *cached = intmap_get(&g_html_max_content, (uintptr_t)node);
    if (cached) return *cached;
    const ComputedStyle *cs = &node->style;
    const float fs = ctx->base_font_size * cs->font_scale;
    const float px_scale = ctx->base_font_size / 16.0f;
    const bool cell = HtmlIsCell(node);
    const float extras = cell ? 0.0f
                              : absolute_length(&cs->padding.left, fs, ctx->base_font_size) +
                                    absolute_length(&cs->padding.right, fs, ctx->base_font_size) +
                                    edge_width(cs->border_left, px_scale) + edge_width(cs->border_right, px_scale) +
                                    absolute_length(&cs->margin.left, fs, ctx->base_font_size) +
                                    absolute_length(&cs->margin.right, fs, ctx->base_font_size);
    float w = 0.0f;
    if (cs->display_none) {
        w = 0.0f;
    } else if (html_tag(node, "img")) {
        w = absolute_length(&cs->width, fs, ctx->base_font_size);
        if (w <= 0.0f) w = attr_px(node, "width") * px_scale;
        if (w <= 0.0f && !(cs->width.set && cs->width.unit == CSS_UNIT_PERCENT)) {

            Str resolved = ResolveHtmlImagePath(html_attr(node, "src"), ctx->base_dir);
            StrView path = str_view(&resolved);
            const GfxTexture2D *tex = !path.len                               ? NULL
                                      : sv_starts_with(path, SV_LIT("data:")) ? GetOrLoadDataUriImageTexture(path)
                                                                              : GetOrLoadOrgInlineImageTexture(path);
            str_free(&resolved);
            if (tex) {
                w = (float)(tex->width) * (ctx->image_scale > 0.0f ? ctx->image_scale : ctx->zoom);
                const float h = attr_px(node, "height") * px_scale;
                if (h > 0.0f && tex->height > 0) {
                    w = h * (float)(tex->width) / (float)(tex->height);
                }
            }
        }
        if (cs->max_width.set && cs->max_width.unit != CSS_UNIT_PERCENT && !cs->max_width.auto_value)
            w = fminf(w, absolute_length(&cs->max_width, fs, ctx->base_font_size));
    } else if (!cell && cs->width.set && !cs->width.auto_value && cs->width.unit != CSS_UNIT_PERCENT) {
        w = absolute_length(&cs->width, fs, ctx->base_font_size) + (cs->border_box ? 0.0f : extras);
    } else if (cs->table_role == HTML_TABLE_TABLE) {

        DomNodePtrList rows = HtmlTableRows(node);
        for (size_t i = 0; i < rows.len; i++) {
            const DomNode *row = rows.items[i];
            float row_w = 0;
            for (size_t j = 0; j < row->children.len; j++) {
                const DomNode *c = row->children.items[j];
                if (!HtmlIsCell(c) || c->style.display_none) continue;
                float pl, pr, pt, pb;
                HtmlCellPadding(c, ctx, &pl, &pr, &pt, &pb);
                float fixed = HtmlCellFixedWidth(c, 0, pl + pr, ctx);
                row_w += fmaxf(fixed, HtmlMaxContentWidth(c, ctx) + pl + pr);
            }
            w = fmaxf(w, row_w);
        }
        array_free(&rows);
        w += extras;
    } else {
        float line = 0.0f, best = 0.0f;

        for (size_t i = 0; i < node->children.len; i++) {
            const DomNode *c = node->children.items[i];
            if (c->type == DOM_TEXT) {
                Str text = {0};
                bool space = false;
                for (size_t j = 0; j < c->text.len; j++) {
                    char ch = c->text.ptr[j];
                    const bool ws = ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r';
                    if (ws)
                        space = text.len;
                    else {
                        if (space) str_push(&text, ' ');
                        space = false;
                        str_push(&text, ch);
                    }
                }
                if (text.len)
                    line +=
                        gfx_measure_text_ex(*HtmlFontFor(cs), str_cstr(&text), fs, 0).x + (space ? fs * 0.3f : 0.0f);

                str_free(&text);
                continue;
            }
            if (c->type != DOM_ELEMENT || c->style.display_none) continue;
            if (html_tag(c, "br")) {
                best = fmaxf(best, line);
                line = 0.0f;
                continue;
            }
            const float cw = HtmlMaxContentWidth(c, ctx);
            if (c->style.block && !HtmlIsCell(c)) {
                best = fmaxf(best, fmaxf(line, cw));
                line = 0.0f;
            } else {
                line += cw;
            }
        }
        w = fmaxf(best, line) + extras;
    }
    if (!cell && cs->min_width.set) w = fmaxf(w, absolute_length(&cs->min_width, fs, ctx->base_font_size));

    *(float *)intmap_put(&g_html_max_content, (uintptr_t)node, NULL) = w;
    return w;
}

typedef struct {
    DomNode *node;
    size_t row, column, colspan, rowspan;
    float left, right, top, bottom, content_h;
    HtmlLayout laid;
} TableCell;
typedef ARRAY(TableCell) TableCells;
typedef ARRAY(bool) Occupied;

static size_t span_attr(const DomNode *node, const char *name) {
    const Str *attr = dom_attr(node, name);
    int span = attr ? atoi(str_cstr(attr)) : 1;
    return span > 1 ? (size_t)span : 1;
}

static void side(HtmlBorderEdge edge, float *width, GfxColor *color, float scale, bool framed) {
    if (edge.present) {
        *width = edge_width(edge, scale);
        *color = (GfxColor){edge.r, edge.g, edge.b, 255};
    } else if (framed) {
        *width = 1;
        *color = (GfxColor){128, 128, 128, 255};
    }
}

static float min_row_height(const ComputedStyle *style, float base) {
    float fs = base * style->font_scale;
    return fmaxf(absolute_length(&style->height, fs, base), absolute_length(&style->min_height, fs, base));
}

void HtmlLayoutTable(DomNode *table, float content_x, float *cursor_y, const HtmlLayoutCtx *ctx, HtmlLayout *out) {
    DomNodePtrList rows = HtmlTableRows(table);
    size_t row_count = rows.len;
    if (!row_count) return;
    Occupied *occupied = calloc(row_count, sizeof *occupied);
    if (!occupied) abort();
    TableCells cells = {0};
    size_t columns = 0;
    for (size_t r = 0; r < row_count; r++) {
        size_t column = 0;
        const DomNodeList *children = &rows.items[r]->children;
        for (size_t i = 0; i < children->len; i++) {
            DomNode *child = children->items[i];
            if (!HtmlIsCell(child) || child->style.display_none) continue;
            while (column < occupied[r].len && occupied[r].items[column])
                column++;
            size_t colspan = span_attr(child, "colspan"), rowspan = span_attr(child, "rowspan");
            if (rowspan > row_count - r) rowspan = row_count - r;
            size_t end = column + colspan;
            for (size_t rr = r; rr < r + rowspan; rr++) {
                if (occupied[rr].len < end) array_resize(&occupied[rr], end);
                for (size_t cc = column; cc < end; cc++)
                    occupied[rr].items[cc] = true;
            }
            array_push(&cells, ((TableCell){
                                   .node = child, .row = r, .column = column, .colspan = colspan, .rowspan = rowspan}));
            if (end > columns) columns = end;
            column = end;
        }
        array_free(&occupied[r]);
    }
    free(occupied);
    if (!columns) {
        array_free(&rows);
        return;
    }
    float table_w = fmaxf(1, ctx->layout_width - content_x);
    float *natural = calloc(columns, 3 * sizeof(float)), *row_heights = calloc(row_count, 2 * sizeof(float));
    if (!natural || !row_heights) abort();
    float *fixed = natural + columns, *widths = fixed + columns, *row_tops = row_heights + row_count;
    for (size_t i = 0; i < cells.len; i++) {
        TableCell *cell = &cells.items[i];
        HtmlCellPadding(cell->node, ctx, &cell->left, &cell->right, &cell->top, &cell->bottom);
        const float pad_lr = cell->left + cell->right;
        const float want = HtmlMaxContentWidth(cell->node, ctx) + pad_lr;
        const float own = HtmlCellFixedWidth(cell->node, table_w, pad_lr, ctx);
        const float n = (float)(cell->colspan);
        for (size_t c = cell->column; c < cell->column + cell->colspan; ++c) {
            natural[c] = fmaxf(natural[c], want / n);
            if (own > 0.0f) fixed[c] = fmaxf(fixed[c], own / n);
        }
    }
    float fixed_total = 0.0f, auto_natural = 0.0f;
    for (size_t c = 0; c < columns; ++c) {
        if (fixed[c] > 0.0f)
            fixed_total += fixed[c];
        else
            auto_natural += natural[c];
    }
    const float left_for_auto = table_w - fixed_total;
    for (size_t c = 0; c < columns; ++c) {
        if (fixed[c] > 0.0f)
            widths[c] = fixed[c];
        else if (auto_natural > 0.0f)
            widths[c] = fmaxf(0.0f, left_for_auto) * natural[c] / auto_natural;
        else
            widths[c] = fmaxf(0.0f, left_for_auto) / (float)(columns);
    }
    float total = 0.0f;

    for (size_t c = 0; c < columns; c++)
        total += widths[c];
    for (size_t c = 0; c < columns; c++) {
        if (total <= 0)
            widths[c] = table_w / (float)columns;
        else if (fabsf(total - table_w) > 0.5f)
            widths[c] *= table_w / total;
    }
    for (size_t i = 0; i < cells.len; ++i) {
        TableCell *cell = &cells.items[i];
        float cell_w = 0.0f;
        for (size_t c = 0; c < cell->colspan; ++c)
            cell_w += widths[cell->column + c];
        HtmlLayoutCtx probe_ctx = *ctx;
        probe_ctx.layout_width = fmaxf(cell->left + 1.0f, cell_w - cell->right);
        probe_ctx.content_left = cell->left;
        float probe_y = 0.0f;

        HtmlLayoutBlock(cell->node, cell->left, &probe_y, &probe_ctx, &cell->laid);
        cell->content_h = probe_y;
        float wanted =
            fmaxf(probe_y + cell->top + cell->bottom, min_row_height(&cell->node->style, ctx->base_font_size));
        float have = 0.0f;
        for (size_t rr = cell->row; rr < cell->row + cell->rowspan; ++rr)
            have += row_heights[rr];
        if (wanted > have) row_heights[cell->row + cell->rowspan - 1] += wanted - have;
    }
    for (size_t r = 0; r < row_count; ++r) {

        row_heights[r] = fmaxf(row_heights[r], min_row_height(&rows.items[r]->style, ctx->base_font_size));
    }
    float table_bottom = *cursor_y;
    for (size_t r = 0; r < row_count; ++r) {
        row_tops[r] = table_bottom;
        table_bottom += row_heights[r];
    }
    for (size_t r = 0; r < row_count; ++r) {
        for (const DomNode *n = rows.items[r]; n && n != table; n = n->parent) {
            const ComputedStyle *rst = &n->style;
            if (!rst->has_bg || rst->bg_a == 0) continue;
            HtmlBgRect row_bg = {0};
            row_bg.x = content_x;
            row_bg.y = row_tops[r];
            row_bg.w = table_w;
            row_bg.h = row_heights[r];
            row_bg.color =
                (GfxColor){rst->bg_r, rst->bg_g, rst->bg_b, (unsigned char)((float)(rst->bg_a) * rst->opacity)};
            row_bg.owner = n;
            array_push(&out->backgrounds, row_bg);
            break;
        }
    }

    bool framed = attr_px(table, "border") >= 1;
    const float px_scale = ctx->base_font_size / 16.0f;
    for (size_t i = 0; i < cells.len; ++i) {
        TableCell *cell = &cells.items[i];
        float x = content_x, cell_w = 0.0f, cell_h = 0.0f;
        for (size_t c = 0; c < cell->column; ++c)
            x += widths[c];
        for (size_t c = 0; c < cell->colspan; ++c)
            cell_w += widths[cell->column + c];
        for (size_t rr = cell->row; rr < cell->row + cell->rowspan; ++rr)
            cell_h += row_heights[rr];
        const float cpt = cell->top, cpb = cell->bottom;
        const ComputedStyle *cst = &cell->node->style;
        if (cst->has_bg && cst->bg_a > 0) {
            HtmlBgRect cell_bg = {0};
            cell_bg.x = x;
            cell_bg.y = row_tops[cell->row];
            cell_bg.w = cell_w;
            cell_bg.h = cell_h;
            cell_bg.color =
                (GfxColor){cst->bg_r, cst->bg_g, cst->bg_b, (unsigned char)((float)(cst->bg_a) * cst->opacity)};
            cell_bg.radius = ResolveCssLength(&cst->border_radius, ctx->base_font_size * cst->font_scale, cell_w,
                                              ctx->base_font_size);
            cell_bg.owner = cell->node;
            array_push(&out->backgrounds, cell_bg);
        }
        HtmlVAlign va = cst->vertical_align;
        for (const DomNode *n = cell->node->parent; va == HTML_VALIGN_UNSET && n && n != table; n = n->parent) {
            va = n->style.vertical_align;
        }
        if (va == HTML_VALIGN_UNSET) va = HTML_VALIGN_MIDDLE;
        const float slack = fmaxf(0.0f, cell_h - cpt - cpb - cell->content_h);
        const float shift = va == HTML_VALIGN_MIDDLE ? slack / 2.0f : va == HTML_VALIGN_BOTTOM ? slack : 0.0f;
        HtmlAppendShifted(out, &cell->laid, x, row_tops[cell->row] + cpt + shift);
        HtmlLayoutFree(&cell->laid);
        HtmlBorderRect br = {0};
        br.x = x;
        br.y = row_tops[cell->row];
        br.w = cell_w;
        br.h = cell_h;
        br.radius =
            ResolveCssLength(&cst->border_radius, ctx->base_font_size * cst->font_scale, cell_w, ctx->base_font_size);
        br.owner = cell->node;

        side(cst->border_top, &br.top_w, &br.top_c, px_scale, framed);
        side(cst->border_right, &br.right_w, &br.right_c, px_scale, framed);
        side(cst->border_bottom, &br.bottom_w, &br.bottom_c, px_scale, framed);
        side(cst->border_left, &br.left_w, &br.left_c, px_scale, framed);
        if (br.top_w > 0.0f || br.right_w > 0.0f || br.bottom_w > 0.0f || br.left_w > 0.0f) {
            if (table->style.border_collapse) {
                if (cell->column + cell->colspan < columns) br.right_w = 0.0f;
                if (cell->row + cell->rowspan < row_count) br.bottom_w = 0.0f;
            }
            array_push(&out->borders, br);
        }
    }

    *cursor_y = table_bottom;
    free(natural);
    free(row_heights);
    array_free(&rows);
    array_free(&cells);
}
