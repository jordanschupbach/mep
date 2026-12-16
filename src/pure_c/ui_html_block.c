#include "ui_html_internal.h"
#include <float.h>

void HtmlLayoutPreNode(DomNode *node, const ComputedStyle *style, HtmlPreCursor *cur, const HtmlLayoutCtx *ctx,
                       HtmlLayout *out) {
    if (node->type == DOM_TEXT) {
        StrView text = str_view(&node->text);
        if (!cur->stripped_leading_newline) {
            cur->stripped_leading_newline = true;
            if (text.len && text.ptr[0] == '\n') text = sv_sub(text, 1, SIZE_MAX);
        }
        GfxColor color = HtmlResolveColor(style, ctx);
        size_t start = 0;
        while (start <= text.len) {
            size_t nl = sv_find_char(text, '\n', start);
            size_t end = nl == SIZE_MAX ? text.len : nl;
            if (end > start) {
                HtmlRun run = {.x = cur->x,
                               .y = cur->start_y + (float)cur->line_index * cur->line_h,
                               .font_size = cur->font_size,
                               .text = str_from(sv_sub(text, start, end - start)),
                               .color = color,
                               .bold = style->bold,
                               .italic = style->italic};
                array_push(&out->runs, run);
                cur->x += gfx_measure_text_ex(g_font, str_cstr(&run.text), cur->font_size, 0).x;
            }
            if (nl == SIZE_MAX) break;
            cur->x = cur->indent_x;
            cur->line_index++;
            start = nl + 1;
        }
        return;
    }
    if (node->style.display_none) return;
    for (size_t i = 0; i < node->children.len; i++)
        HtmlLayoutPreNode(node->children.items[i], &node->style, cur, ctx, out);
}

void HtmlLayoutPreformatted(DomNode *node, float indent_x, float *y, const HtmlLayoutCtx *ctx, HtmlLayout *out) {
    HtmlPreCursor cur = {
        .x = indent_x, .indent_x = indent_x, .start_y = *y, .font_size = ctx->base_font_size * node->style.font_scale};
    cur.line_h = HtmlLineHeight(cur.font_size);
    for (size_t i = 0; i < node->children.len; i++)
        HtmlLayoutPreNode(node->children.items[i], &node->style, &cur, ctx, out);
    *y = cur.start_y + ((float)(cur.line_index + 1)) * cur.line_h;
}

void HtmlLayoutBlock(DomNode *node, float indent_x, float *y, const HtmlLayoutCtx *ctx, HtmlLayout *out) {
    if (node->style.display_none) return;
    float y0 = *y;
    // Remember just the lengths. Child layout can reallocate every list.
    const HtmlLayout before = *out;
    HtmlLayoutBlockContent(node, indent_x, y, ctx, out);
    bool hidden = node->style.visibility_hidden || node->style.faded;
    if (hidden || node->style.overflow_clip) {
        float bottom = node->layout_y + node->layout_h;
#define CLIP_RUNS(field, release)                                                                                      \
    do {                                                                                                               \
        size_t keep = before.field.len;                                                                                \
        for (size_t i = keep; i < out->field.len; i++) {                                                               \
            if (hidden || out->field.items[i].y >= bottom) {                                                           \
                release;                                                                                               \
            } else                                                                                                     \
                out->field.items[keep++] = out->field.items[i];                                                        \
        }                                                                                                              \
        out->field.len = keep;                                                                                         \
    } while (0)
        CLIP_RUNS(runs, str_free(&out->runs.items[i].text); str_free(&out->runs.items[i].link_href));
        CLIP_RUNS(images, str_free(&out->images.items[i].path); str_free(&out->images.items[i].link_href));
        CLIP_RUNS(math_runs, ui_math_layout_free(&out->math_runs.items[i].layout));
        CLIP_RUNS(rules, (void)0);
        CLIP_RUNS(canvases, (void)0);
        CLIP_RUNS(svgs, (void)0);
        CLIP_RUNS(backgrounds, (void)0);
        CLIP_RUNS(borders, (void)0);
#undef CLIP_RUNS
    }
    array_push(&out->boxes, ((HtmlHitBox){indent_x, y0, fmaxf(0, ctx->layout_width - indent_x),
                                          *y + out->pending_margin_bottom - y0, node}));
}

static bool definite(CssLength l) {
    return l.set && !l.auto_value && l.unit != CSS_UNIT_PERCENT;
}

static int flex_order(const DomNode *node) {
    return node->type == DOM_ELEMENT ? node->style.flex_order : 0;
}

static void add_generated(HtmlPendingWordList *words, DomNode *node, const HtmlLayoutCtx *ctx, const Str *text) {
    if (!text->len) return;
    const ComputedStyle *style = &node->style;
    HtmlPendingWord gen = {.text = SubstituteHtmlIconGlyphs(str_view(text)),
                           .font_size = ctx->base_font_size * style->font_scale,
                           .color = HtmlResolveColor(style, ctx),
                           .bold = style->bold,
                           .italic = style->italic,
                           .font = HtmlFontFor(style),
                           .node = node};
    array_push(words, gen);
}

static void layout_children(DomNode *node, float content_x, float *y, const HtmlLayoutCtx *ctx, HtmlLayout *out,
                            float available_w) {
    const ComputedStyle *style = &node->style;
    const DomNodeList *children = node->shadow_root ? &node->shadow_root->children : &node->children;
    float font_size = ctx->base_font_size * style->font_scale;
    float gap = style->column_gap.set
                    ? ResolveCssLength(&style->column_gap, font_size, available_w, ctx->base_font_size)
                    : font_size;
    if (style->column_count > 1) {
        int count = style->column_count;
        float width = fmaxf(50, (fmaxf(0, ctx->layout_width - content_x) - gap * ((float)(count - 1))) / (float)count);
        float *heights = calloc((size_t)count, sizeof(float));
        if (!heights) abort();
        for (size_t i = 0; i < children->len; i++) {
            DomNode *child = children->items[i];
            if (child->type != DOM_ELEMENT || child->style.display_none) continue;
            int best = 0;
            for (int k = 1; k < count; k++)
                if (heights[k] < heights[best]) best = k;
            float x = content_x + (float)best * (width + gap);
            HtmlLayoutCtx column = *ctx;
            column.layout_width = x + width;
            HtmlLayout tmp = {0};
            float cy = *y + heights[best];
            HtmlLayoutBlock(child, x, &cy, &column, &tmp);
            heights[best] = cy + tmp.pending_margin_bottom - *y;
            tmp.boxes.len = 0;
            HtmlAppendShifted(out, &tmp, 0, 0);
            HtmlLayoutFree(&tmp);
        }
        float tallest = 0;
        for (int i = 0; i < count; i++)
            tallest = fmaxf(tallest, heights[i]);
        *y += tallest;
        free(heights);
        return;
    }
    HtmlPendingWordList words = {0};
    if (style->is_list_item && !style->list_marker_none) {
        HtmlPendingWord marker = {.font_size = font_size,
                                  .color = HtmlResolveColor(style, ctx),
                                  .bold = style->bold,
                                  .italic = style->italic};
        if (style->ordered_list_item)
            str_appendf(&marker.text, "%d. ", style->list_item_index);
        else
            marker.text = str_from_cstr("* ");
        array_push(&words, marker);
    }
    add_generated(&words, node, ctx, &style->content_before);
    bool flex = style->flex_container && !style->flex_column;
    DomNodePtrList flow = {0};
    if (flex) {
        for (size_t i = 0; i < children->len; i++) {
            DomNode *child = children->items[i];
            size_t at = flow.len;
            while (at && flex_order(flow.items[at - 1]) > flex_order(child))
                at--;
            array_insert(&flow, at, child);
        }
    }
    for (size_t k = 0; k < children->len; k++) {
        DomNode *child = flex ? flow.items[k] : children->items[k];
        if (html_tag(node, "details") && !node->details_open &&
            (child->type != DOM_ELEMENT || !html_tag(child, "summary")))
            continue;
        if (child->type == DOM_TEXT) {
            size_t first = words.len;
            HtmlCollectTextWords(str_view(&child->text), style, ctx, &words);
            for (size_t j = first; j < words.len; j++)
                words.items[j].node = node;
            continue;
        }
        if (child->style.display_none) continue;
        if ((child->style.position == CSS_POS_FIXED || child->style.position == CSS_POS_STICKY) &&
            ctx->viewport_w > 0 && !ctx->in_fixed_subtree) {
            LayoutFixedElement(child, ctx, out);
            continue;
        }
        if (child->style.block) {
            *y = HtmlFlushWords(&words, content_x, *y, ctx, out);
            HtmlLayoutBlock(child, content_x, y, ctx, out);
        } else {
            if (flex && style->column_gap.set && words.len && gap > 0) {
                array_push(&words,
                           ((HtmlPendingWord){.font_size = font_size, .fixed_advance = gap, .glue_prev = true}));
            }
            HtmlCollectInlineChild(child, style, ctx, &words);
        }
    }
    array_free(&flow);
    add_generated(&words, node, ctx, &style->content_after);
    *y = HtmlFlushWords(&words, content_x, *y, ctx, out);
}

void HtmlLayoutBlockContent(DomNode *node, float indent_x, float *position, const HtmlLayoutCtx *context,
                            HtmlLayout *out) {
    if (html_tag(node, "slot") && node->parent && html_tag(node->parent, "#shadow-root") && node->parent->parent) {
        DomNode *host = node->parent->parent;
        StrView name = html_attr(node, "name");
        bool assigned = false;
        for (size_t i = 0; i < host->children.len; i++) {
            DomNode *light = host->children.items[i];
            if (!sv_eq(name, html_attr(light, "slot"))) continue;
            assigned = true;
            if (light->type == DOM_ELEMENT && light->style.block)
                HtmlLayoutBlock(light, indent_x, position, context, out);
            else {
                HtmlPendingWordList words = {0};
                HtmlCollectInlineChild(light, &host->style, context, &words);
                *position = HtmlFlushWords(&words, indent_x, *position, context, out);
            }
        }
        if (assigned) return;
    }
    float cursor_y = *position;
    const HtmlLayoutCtx ctx = *context;
    float line_h = HtmlLineHeight(ctx.base_font_size * node->style.font_scale);
    const float ua_margin_t = (float)(node->style.margin_top_lines) * line_h;
    const float ua_margin_b = (float)(node->style.margin_bottom_lines) * line_h;
    HtmlLayoutCtx narrowed_ctx = ctx;
    bool narrowed = false;
    if (node->style.has_max_width && node->style.margin_h_auto) {
        float avail = fmaxf(0.0f, ctx.layout_width - indent_x);
        float font_px = ctx.base_font_size * node->style.font_scale;
        float max_w_px = node->style.max_width.set
                             ? ResolveCssLength(&node->style.max_width, font_px, avail, ctx.base_font_size)
                             : font_px * node->style.max_width_em;
        if (max_w_px < avail) {
            indent_x += (avail - max_w_px) / 2.0f;
            narrowed_ctx.layout_width = indent_x + max_w_px;
            narrowed = true;
        }
    }
    const HtmlLayoutCtx eff_ctx = narrowed ? narrowed_ctx : ctx;
    const ComputedStyle *cs = &node->style;
    float font_size = eff_ctx.base_font_size * cs->font_scale;
    float available_w = fmaxf(0.0f, eff_ctx.layout_width - indent_x);
    float margin_l = ResolveCssLength(&cs->margin.left, font_size, available_w, eff_ctx.base_font_size);
    float margin_r = ResolveCssLength(&cs->margin.right, font_size, available_w, eff_ctx.base_font_size);
    float margin_t = ResolveCssLength(&cs->margin.top, font_size, available_w, eff_ctx.base_font_size);
    float margin_b = ResolveCssLength(&cs->margin.bottom, font_size, available_w, eff_ctx.base_font_size);
    const bool grid_cell = HtmlIsCell(node) && HtmlCellTable(node) != NULL;
    if (grid_cell) margin_l = margin_r = margin_t = margin_b = 0.0f;
    const float eff_margin_t = cs->margin.top.set ? margin_t : ua_margin_t;
    const float eff_margin_b = cs->margin.bottom.set ? margin_b : ua_margin_b;
    float pad_l = ResolveCssLength(&cs->padding.left, font_size, available_w, eff_ctx.base_font_size);
    float pad_r = ResolveCssLength(&cs->padding.right, font_size, available_w, eff_ctx.base_font_size);
    float pad_t = ResolveCssLength(&cs->padding.top, font_size, available_w, eff_ctx.base_font_size);
    float pad_b = ResolveCssLength(&cs->padding.bottom, font_size, available_w, eff_ctx.base_font_size);
    if (grid_cell) pad_l = pad_r = pad_t = pad_b = 0.0f;
    const float border_px_scale = eff_ctx.base_font_size / 16.0f;
    float border_l = edge_width(cs->border_left, border_px_scale);
    float border_r = edge_width(cs->border_right, border_px_scale);
    float border_t = edge_width(cs->border_top, border_px_scale);
    float border_b = edge_width(cs->border_bottom, border_px_scale);
    if (grid_cell) border_l = border_r = border_t = border_b = 0.0f;
    const bool presized = node == eff_ctx.presized;
    const bool sized = cs->width.set && !cs->width.auto_value && !grid_cell && !presized;
    float fixed_w = sized ? ResolveCssLength(&cs->width, font_size, available_w, eff_ctx.base_font_size) : 0.0f;
    float min_w = grid_cell ? 0.0f : ResolveCssLength(&cs->min_width, font_size, available_w, eff_ctx.base_font_size);
    float max_w = cs->max_width.set && !grid_cell && !presized
                      ? ResolveCssLength(&cs->max_width, font_size, available_w, eff_ctx.base_font_size)
                      : available_w;
    float extras_w = pad_l + border_l + border_r + pad_r;
    float border_w = sized ? (cs->border_box ? fixed_w : fixed_w + extras_w) : available_w - margin_l - margin_r;
    const bool is_table = cs->table_role == HTML_TABLE_TABLE;
    if (is_table && !sized) {
        border_w = fminf(border_w, HtmlMaxContentWidth(node, &eff_ctx));
    }
    if (is_table && !cs->margin.left.auto_value && !cs->margin.right.auto_value &&
        eff_ctx.block_align != HTML_ALIGN_LEFT) {
        const float room = fmaxf(0.0f, available_w - border_w - margin_l - margin_r);
        margin_l += eff_ctx.block_align == HTML_ALIGN_CENTER ? room / 2.0f : room;
    }
    border_w = fmaxf(border_w, cs->border_box ? min_w : min_w + extras_w);
    border_w = fminf(border_w, cs->border_box ? max_w : max_w + extras_w);
    border_w = fmaxf(extras_w, border_w);
    if (cs->margin.left.auto_value || cs->margin.right.auto_value) {
        float remaining = fmaxf(0.0f, available_w - border_w - (cs->margin.left.auto_value ? 0.0f : margin_l) -
                                          (cs->margin.right.auto_value ? 0.0f : margin_r));
        if (cs->margin.left.auto_value && cs->margin.right.auto_value)
            margin_l = margin_r = remaining / 2.0f;
        else if (cs->margin.left.auto_value)
            margin_l = remaining;
        else
            margin_r = remaining;
    }
    float border_x = indent_x + margin_l;
    float content_x = border_x + border_l + pad_l;
    HtmlLayoutCtx box_ctx = eff_ctx;
    box_ctx.layout_width = content_x + fmaxf(0.0f, border_w - extras_w);
    box_ctx.content_left = content_x;
    box_ctx.block_align = cs->block_align;
    box_ctx.text_align = cs->text_align;
    box_ctx.no_wrap = cs->white_space == HTML_WS_NOWRAP;
    cursor_y += fmaxf(out->pending_margin_bottom, eff_margin_t);
    out->pending_margin_bottom = 0.0f;
    float block_top = cursor_y;
    const float radius_px = ResolveCssLength(&cs->border_radius, font_size, available_w, eff_ctx.base_font_size);
    const float shadow_blur_px =
        cs->has_shadow ? fmaxf(4.0f, ResolveCssLength(&cs->shadow_blur, font_size, available_w, eff_ctx.base_font_size))
                       : 0.0f;
    const bool is_table_cell = html_tag(node, "td") || html_tag(node, "th");
    size_t bg_index = node->style.has_bg && !is_table_cell ? out->backgrounds.len : (size_t)(-1);
    if (bg_index != (size_t)(-1)) {
        HtmlBgRect bg = {0};
        bg.x = border_x;
        bg.y = block_top;
        bg.w = border_w;
        bg.color = (GfxColor){node->style.bg_r, node->style.bg_g, node->style.bg_b,
                              (unsigned char)((float)(cs->bg_a) * cs->opacity)};
        bg.radius = radius_px;
        bg.owner = node;
        bg.shadow_blur = shadow_blur_px;
        if (shadow_blur_px > 0.0f) bg.shadow = (GfxColor){cs->shadow_r, cs->shadow_g, cs->shadow_b, cs->shadow_a};
        array_push(&out->backgrounds, bg);
    }
    bool has_border =
        (cs->border_top.present || cs->border_right.present || cs->border_bottom.present || cs->border_left.present) &&
        !html_tag(node, "td") && !html_tag(node, "th");
    size_t border_index = has_border ? out->borders.len : (size_t)(-1);
    if (border_index != (size_t)(-1)) {
        HtmlBorderRect br = {0};
        br.x = border_x;
        br.y = block_top;
        br.w = border_w;
        br.radius = radius_px;
        br.owner = node;
        if (cs->border_top.present) {
            br.top_w = border_t;
            br.top_c = (GfxColor){cs->border_top.r, cs->border_top.g, cs->border_top.b, 255};
        }
        if (cs->border_right.present) {
            br.right_w = border_r;
            br.right_c = (GfxColor){cs->border_right.r, cs->border_right.g, cs->border_right.b, 255};
        }
        if (cs->border_bottom.present) {
            br.bottom_w = border_b;
            br.bottom_c = (GfxColor){cs->border_bottom.r, cs->border_bottom.g, cs->border_bottom.b, 255};
        }
        if (cs->border_left.present) {
            br.left_w = border_l;
            br.left_c = (GfxColor){cs->border_left.r, cs->border_left.g, cs->border_left.b, 255};
        }
        array_push(&out->borders, br);
    }
    cursor_y += border_t + pad_t;
    const float tail_inset = pad_b + border_b;
    const float content_top = cursor_y;
    if (html_tag(node, "hr")) {
        const bool styled = (cs->height.set && !cs->height.auto_value) || cs->has_bg || cs->border_top.present ||
                            cs->border_bottom.present || cs->border_left.present || cs->border_right.present;
        if (!styled) {
            cursor_y += line_h / 2.0f;
            array_push(&out->rules, ((HtmlRule){content_x, cursor_y, box_ctx.layout_width - content_x}));
            cursor_y += line_h / 2.0f;
        }

    } else if (node->style.preserve_whitespace) {
        HtmlLayoutPreformatted(node, content_x, &cursor_y, &box_ctx, out);
    } else if (html_tag(node, "math")) {
        Str latex = {0};
        HtmlCollectRawText(node, &latex);
        MathLayoutResult ml = {0};
        LayoutMathExpression(str_view(&latex), font_size, true, &ml);
        str_free(&latex);
        float box_x = content_x + fmaxf(0, (box_ctx.layout_width - content_x - ml.width) / 2);
        array_push(&out->math_runs, ((HtmlMathRun){box_x, cursor_y, HtmlResolveColor(&node->style, &box_ctx), ml}));
        cursor_y += ml.height;
    } else if (html_tag(node, "canvas")) {
        float natural_w = (float)(node->canvas_width);
        float natural_h = (float)(node->canvas_height);
        float canvas_w = cs->width.set ? fmaxf(1.0f, box_ctx.layout_width - content_x) : natural_w;
        float canvas_h =
            cs->height.set ? fmaxf(1.0f, ResolveCssLength(&cs->height, font_size, available_w, eff_ctx.base_font_size))
                           : natural_h;
        if (!cs->width.set && canvas_w > box_ctx.layout_width - content_x) {
            float scale = (box_ctx.layout_width - content_x) / canvas_w;
            canvas_w *= scale;
            canvas_h *= scale;
        }
        array_push(&out->canvases, ((HtmlCanvasRun){content_x, cursor_y, canvas_w, canvas_h, node}));
        cursor_y += canvas_h;

    } else if (html_tag(node, "svg")) {
        float intrinsic_w = 300.0f, intrinsic_h = 150.0f;
        svg_intrinsic_size(node, &intrinsic_w, &intrinsic_h);
        float svg_w = cs->width.set
                          ? fmaxf(1.0f, ResolveCssLength(&cs->width, font_size, available_w, eff_ctx.base_font_size))
                          : fmaxf(1.0f, intrinsic_w);
        float svg_h = cs->height.set
                          ? fmaxf(1.0f, ResolveCssLength(&cs->height, font_size, available_w, eff_ctx.base_font_size))
                          : fmaxf(1.0f, intrinsic_h);
        if (cs->width.set && !cs->height.set && intrinsic_w > 0.0f) svg_h = svg_w * intrinsic_h / intrinsic_w;
        if (!cs->width.set && svg_w > box_ctx.layout_width - content_x) {
            float scale = (box_ctx.layout_width - content_x) / svg_w;
            svg_w *= scale;
            svg_h *= scale;
        }
        float svg_x = content_x;
        const float svg_room = fmaxf(0.0f, box_ctx.layout_width - content_x - svg_w);
        if (box_ctx.text_align == HTML_ALIGN_CENTER)
            svg_x += svg_room / 2.0f;
        else if (box_ctx.text_align == HTML_ALIGN_RIGHT)
            svg_x += svg_room;
        array_push(&out->svgs, ((HtmlSvgRun){svg_x, cursor_y, svg_w, svg_h, node}));
        cursor_y += svg_h;

    } else if (html_tag(node, "img")) {
        HtmlPendingWordList words = {0};
        HtmlCollectInlineChild(node, &node->style, &box_ctx, &words);
        cursor_y = HtmlFlushWords(&words, content_x, cursor_y, &box_ctx, out);
    } else if (is_table) {
        HtmlLayoutTable(node, content_x, &cursor_y, &box_ctx, out);
    } else if (html_tag(node, "iframe")) {
        StrView src = html_attr(node, "src");
        Str label = str_from_cstr("[iframe");
        if (src.len) {
            str_append_cstr(&label, ": ");
            str_append(&label, src);
        }
        str_push(&label, ']');
        HtmlPendingWordList words = {0};
        array_push(&words,
                   ((HtmlPendingWord){
                       .text = label, .font_size = font_size, .color = HtmlResolveColor(&node->style, &box_ctx)}));
        cursor_y = HtmlFlushWords(&words, content_x, cursor_y, &box_ctx, out);
        const float requested_h =
            cs->height.set ? ResolveCssLength(&cs->height, font_size, available_w, eff_ctx.base_font_size) : 150.0f;
        cursor_y += fmaxf(0.0f, requested_h - line_h);

    } else
        layout_children(node, content_x, &cursor_y, &box_ctx, out, available_w);
    if (!grid_cell) {
        float content_h = cursor_y - content_top;
        float requested =
            definite(cs->height) ? ResolveCssLength(&cs->height, font_size, available_w, eff_ctx.base_font_size) : 0.0f;
        float min_h = definite(cs->min_height)
                          ? ResolveCssLength(&cs->min_height, font_size, available_w, eff_ctx.base_font_size)
                          : 0.0f;
        float max_h = definite(cs->max_height)
                          ? ResolveCssLength(&cs->max_height, font_size, available_w, eff_ctx.base_font_size)
                          : FLT_MAX;
        if (definite(cs->height) && cs->border_box)
            requested = fmaxf(0.0f, requested - border_t - pad_t - pad_b - border_b);
        float target = definite(cs->height) ? requested : content_h;
        target = fmaxf(target, min_h);
        const bool clipped = cs->overflow_clip && (definite(cs->height) || definite(cs->max_height));
        if (content_h == 0.0f || clipped) target = fminf(target, max_h);
        cursor_y = content_top + (clipped ? target : fmaxf(content_h, target));
    }
    cursor_y += tail_inset;
    if (bg_index != (size_t)(-1)) out->backgrounds.items[bg_index].h = cursor_y - block_top;
    if (border_index != (size_t)(-1)) out->borders.items[border_index].h = cursor_y - block_top;
    node->layout_x = border_x;
    node->layout_y = block_top;
    node->layout_w = border_w;
    node->layout_h = cursor_y - block_top;
    out->pending_margin_bottom = fmaxf(out->pending_margin_bottom, eff_margin_b);

    *position = cursor_y;
}
