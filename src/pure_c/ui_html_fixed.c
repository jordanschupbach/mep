#include "ui_html_internal.h"
#include <float.h>

void LayoutFixedElement(DomNode *node, const HtmlLayoutCtx *ctx, HtmlLayout *root_out) {
    const ComputedStyle *s = &node->style;
    const float vw = ctx->viewport_w, vh = ctx->viewport_h;
    const float font = ctx->base_font_size;
    const bool left_set = s->pos_left.set && !s->pos_left.auto_value;
    const bool right_set = s->pos_right.set && !s->pos_right.auto_value;
    const bool top_set = s->pos_top.set && !s->pos_top.auto_value;
    const bool bottom_set = s->pos_bottom.set && !s->pos_bottom.auto_value;
    const bool auto_w = !(s->width.set && !s->width.auto_value);

    // Provisional width: an explicit `width` wins; an auto width stretches
    // between left+right when BOTH are given; otherwise it is shrink-to-fit
    // (computed from the laid-out content below). Laying auto content out at
    // the full viewport first just gives the widest line room not to wrap.
    float box_w;
    if (!auto_w)
        box_w = fminf(vw, fmaxf(0, ResolveCssLength(&s->width, font, vw, font)));
    else if (left_set && right_set)
        box_w = fmaxf(0.0f, vw - ResolveCssLength(&s->pos_left, font, vw, font) -
                                ResolveCssLength(&s->pos_right, font, vw, font));
    else
        box_w = vw;
    // A max-width bounds even an explicit width -- the mobile-drawer idiom is
    // `width: 82vw; max-width: 300px`, whose panel must not track the pane
    // past its cap.
    if (s->max_width.set && !s->max_width.auto_value)
        box_w = fminf(box_w, ResolveCssLength(&s->max_width, font, vw, font));

    HtmlFixedLayer *layer = calloc(1, sizeof *layer);
    if (!layer) abort();
    layer->content = calloc(1, sizeof *layer->content);
    if (!layer->content) abort();
    HtmlLayoutCtx sub = *ctx;
    sub.layout_width = box_w;
    sub.in_fixed_subtree = true; // a nested fixed element inside isn't re-escaped
    float cy = 0.0f;
    HtmlLayoutBlock(node, 0.0f, &cy, &sub, layer->content);
    const float content_h = cy + layer->content->pending_margin_bottom;

    // Height: an explicit `height` wins; else stretch between top+bottom when
    // both are given; else shrink-to-fit the content. NOT the full viewport --
    // an auto-height fixed widget (a floating toolbar/button) that defaulted to
    // 100vh would blanket the column behind it with its own background. A
    // `height:100vh` sidebar can't be parsed (vh isn't a unit here) so it falls
    // to content height too, which for a real nav overflows the viewport and is
    // clipped to it at paint time anyway -- the same full-height result.
    float box_h;
    if (s->height.set && !s->height.auto_value)
        box_h = ResolveCssLength(&s->height, font, vh, font);
    else if (top_set && bottom_set)
        box_h = fmaxf(0.0f, vh - ResolveCssLength(&s->pos_top, font, vh, font) -
                                ResolveCssLength(&s->pos_bottom, font, vh, font));
    else
        box_h = content_h;

    // Shrink-to-fit an auto width (unless stretched between left+right): a
    // `position:fixed` element with no width is only as wide as its content in
    // a real browser -- NOT the whole viewport, which would let an opaque
    // JS-injected overlay (MathJax's measurement nodes, a toast, ...) blanket
    // the page. Measured from visible content only, never the element's own
    // full-box background/border rects.
    if (auto_w && !(left_set && right_set)) {
        float content_w = 0.0f;
        for (size_t i = 0; i < layer->content->runs.len; i++) {
            HtmlRun *r = &layer->content->runs.items[i];
            content_w =
                fmaxf(content_w,
                      r->x + gfx_measure_text_ex(r->font ? *r->font : g_font, str_cstr(&r->text), r->font_size, 0).x);
        }
        for (size_t i = 0; i < layer->content->images.len; i++) {
            HtmlImageRun *im = &layer->content->images.items[i];
            content_w = fmaxf(content_w, im->x + im->w);
        }
        for (size_t i = 0; i < layer->content->canvases.len; i++) {
            HtmlCanvasRun *c = &layer->content->canvases.items[i];
            content_w = fmaxf(content_w, c->x + c->w);
        }
        for (size_t i = 0; i < layer->content->svgs.len; i++) {
            HtmlSvgRun *sv = &layer->content->svgs.items[i];
            content_w = fmaxf(content_w, sv->x + sv->w);
        }
        // Runs start at pad_l (already inside content_w via r.x), but the
        // box's own RIGHT padding/border is part of its width too -- without
        // it a right-anchored button (`right: 1.25rem`) lands short-box too
        // far right and its label clips at the pane edge.
        content_w += ResolveCssLength(&s->padding.right, font, vw, font) +
                     (s->border_right.present ? s->border_right.width_px * (font / 16.0f) : 0.0f);
        box_w = fminf(vw, fmaxf(0, content_w));
    }

    // text-overflow:ellipsis -- in a clipped panel (a nav sidebar), a nowrap
    // label wider than the box gets its tail replaced with an ellipsis rather
    // than hard-cut at the clip edge. Applied only to runs whose own element
    // opted in (`.nav-tree a { text-overflow: ellipsis }`), so ordinary
    // overflowing content is still just clipped. `inset` keeps the ellipsis off
    // the panel's right border, standing in for the box's right padding.
    if (s->overflow_clip) {
        const float kEllipsisInset = 12.0f;
        const float clip_right = box_w - kEllipsisInset;
        // Three ASCII dots rather than U+2026: the HTML text font atlas doesn't
        // bake the ellipsis glyph, so "…" would measure and draw as nothing.
        const char *ell = "...";
        for (size_t i = 0; i < layer->content->runs.len; i++) {
            HtmlRun *r = &layer->content->runs.items[i];
            if (!r->node || !r->node->style.text_overflow_ellipsis) continue;
            GfxFont f = r->font ? *r->font : g_font;
            const float avail = clip_right - r->x;
            if (avail <= 0.0f) {
                str_clear(&r->text);
                continue;
            } // starts past the edge
            if (gfx_measure_text_ex(f, str_cstr(&r->text), r->font_size, 0).x <= avail) continue; // fits
            const float target = fmaxf(0.0f, avail - gfx_measure_text_ex(f, ell, r->font_size, 0).x);
            while (r->text.len && gfx_measure_text_ex(f, str_cstr(&r->text), r->font_size, 0).x > target) {
                size_t n = r->text.len - 1;
                while (n && ((unsigned char)r->text.ptr[n] & 0xc0) == 0x80)
                    n--;
                str_truncate(&r->text, n);
            }
            while (r->text.len && r->text.ptr[r->text.len - 1] == ' ')
                str_truncate(&r->text, r->text.len - 1);
            str_append(&r->text, sv_from_cstr(ell));
        }
    }

    // Flex centering (`align-items`/`justify-content: center`) -- the icon-
    // button idiom: a fixed 2.6rem box whose only content is a glyph. Measure
    // the laid-out content's extents and shift every visible piece so it sits
    // centered in the box; backgrounds/borders stay put (they ARE the box).
    if ((s->align_items_center || s->justify_content_center) && layer->content->runs.len) {
        float min_x = FLT_MAX, max_x = -FLT_MAX;
        float min_y = FLT_MAX, max_y = -FLT_MAX;
        for (size_t i = 0; i < layer->content->runs.len; i++) {
            HtmlRun *r = &layer->content->runs.items[i];
            if (!r->text.len) continue;
            float rw = gfx_measure_text_ex(r->font ? *r->font : g_font, str_cstr(&r->text), r->font_size, 0).x;
            min_x = fminf(min_x, r->x);
            max_x = fmaxf(max_x, r->x + rw);
            min_y = fminf(min_y, r->y);
            max_y = fmaxf(max_y, r->y + r->font_size);
        }
        if (min_x <= max_x) {
            float dx = s->justify_content_center ? (box_w - (max_x - min_x)) / 2.0f - min_x : 0.0f;
            float dy = s->align_items_center ? (box_h - (max_y - min_y)) / 2.0f - min_y : 0.0f;
            if (dx != 0.0f || dy != 0.0f) {
                for (size_t i = 0; i < layer->content->runs.len; i++) {
                    HtmlRun *r = &layer->content->runs.items[i];
                    r->x += dx;
                    r->y += dy;
                }
                for (size_t i = 0; i < layer->content->images.len; i++) {
                    HtmlImageRun *im = &layer->content->images.items[i];
                    im->x += dx;
                    im->y += dy;
                }
                for (size_t i = 0; i < layer->content->svgs.len; i++) {
                    HtmlSvgRun *sv = &layer->content->svgs.items[i];
                    sv->x += dx;
                    sv->y += dy;
                }
                for (size_t i = 0; i < layer->content->math_runs.len; i++) {
                    HtmlMathRun *mr = &layer->content->math_runs.items[i];
                    mr->x += dx;
                    mr->y += dy;
                }
                // Descendant boxes (a centered modal's own card background)
                // move with their content; the fixed element's OWN full-box
                // background stays put -- it IS the box being centered into.
                for (size_t i = 0; i < layer->content->backgrounds.len; i++) {
                    HtmlBgRect *bg = &layer->content->backgrounds.items[i];
                    if (bg->owner != node) {
                        bg->x += dx;
                        bg->y += dy;
                    }
                }
                for (size_t i = 0; i < layer->content->borders.len; i++) {
                    HtmlBorderRect *br = &layer->content->borders.items[i];
                    if (br->owner != node) {
                        br->x += dx;
                        br->y += dy;
                    }
                }
            }
        }
    }

    // Placement, now that the final width is known. Left wins, else
    // right-anchored, else flush left; same for top/bottom.
    float box_x = 0.0f;
    if (left_set)
        box_x = ResolveCssLength(&s->pos_left, font, vw, font);
    else if (right_set)
        box_x = vw - ResolveCssLength(&s->pos_right, font, vw, font) - box_w;
    float box_y = 0.0f;
    if (top_set)
        box_y = ResolveCssLength(&s->pos_top, font, vh, font);
    else if (bottom_set)
        box_y = vh - ResolveCssLength(&s->pos_bottom, font, vh, font) - box_h;

    // CSS transform: translate shifts the whole panel (its background, content,
    // and the wheel hit-rect all move with box_x/box_y). translate percentages
    // are relative to the element's own box -- translateX(-100%) = -box_w, which
    // slides an off-canvas drawer fully off the left edge; translateX(0) (set by
    // a `body.nav-open` rule after the re-cascade) brings it back on screen.
    if (s->has_transform || node->anim_translate_init) {
        float target_tx = s->has_transform ? ResolveCssLength(&s->transform_x, font, box_w, font) : 0.0f;
        float tx = target_tx;
        // `transition: transform` eases the panel toward its target instead
        // of jumping -- the off-canvas drawer's slide. State lives on the
        // node (anim_translate_x) so it survives the per-frame relayout; the
        // first sighting snaps to the target so nothing flies in on load.
        if (s->transition_transform_s > 0.0f) {
            if (!node->anim_translate_init) {
                node->anim_translate_x = target_tx;
                node->anim_translate_init = true;
            }
            const float dt = gfx_get_frame_time();
            const float tau = fmaxf(0.03f, s->transition_transform_s / 3.0f);
            node->anim_translate_x += (target_tx - node->anim_translate_x) * (1.0f - expf(-dt / tau));
            if (fabsf(target_tx - node->anim_translate_x) < 0.5f) node->anim_translate_x = target_tx;
            tx = node->anim_translate_x;
        } else {
            node->anim_translate_x = target_tx;
            node->anim_translate_init = true;
        }
        box_x += tx;
        box_y += ResolveCssLength(&s->transform_y, font, box_h, font);
    }

    layer->x = box_x;
    layer->y = box_y;
    layer->w = box_w;
    layer->h = box_h;
    layer->content_h = content_h;
    layer->node = node;
    layer->clip = s->overflow_clip;
    layer->radius = ResolveCssLength(&s->border_radius, font, box_w, font);
    if (s->has_shadow) {
        layer->shadow_blur = fmaxf(4.0f, ResolveCssLength(&s->shadow_blur, font, box_w, font));
        layer->shadow = (GfxColor){s->shadow_r, s->shadow_g, s->shadow_b, s->shadow_a};
    }
    if (s->has_bg) {
        layer->has_bg = true;
        layer->bg = (GfxColor){s->bg_r, s->bg_g, s->bg_b, (unsigned char)((float)s->bg_a * s->opacity)};
    }
    array_push(&root_out->fixed_layers, layer);
}
