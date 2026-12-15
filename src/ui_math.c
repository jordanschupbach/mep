// TeX math layout and drawing (inline/display maths, PNG rendering). See
// ui_math.h.

#include "ui_math.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "gfx/renderer2d.h"
#include "gfx/text.h"

// std::max / std::min exactly (including which operand a NaN comparison
// keeps), so the layout stays what the C++ engine computed.
static float fmax_std(float a, float b) { return a < b ? b : a; }
static float fmin_std(float a, float b) { return b < a ? b : a; }

static const int kSerifCodepoints[] = {UI_MATH_SERIF_CODEPOINTS};

static struct {
    const GfxFont *mono, *serif, *serif_italic, *serif_bold;
} g_fonts;

void ui_math_bind_fonts(const GfxFont *mono, const GfxFont *serif, const GfxFont *serif_italic,
                        const GfxFont *serif_bold) {
    g_fonts.mono = mono;
    g_fonts.serif = serif;
    g_fonts.serif_italic = serif_italic;
    g_fonts.serif_bold = serif_bold;
}

void ui_math_layout_init(UiMathLayout *m) { memset(m, 0, sizeof *m); }

void ui_math_layout_free(UiMathLayout *m) {
    for (size_t i = 0; i < m->glyphs.len; i++) str_free(&m->glyphs.items[i].text);
    array_free(&m->glyphs);
    array_free(&m->bars);
    array_free(&m->radicals);
    array_free(&m->delims);
    ui_math_layout_init(m);
}

void ui_math_layout_copy(UiMathLayout *dst, const UiMathLayout *src) {
    ui_math_layout_init(dst);
    dst->width = src->width;
    dst->height = src->height;
    dst->baseline = src->baseline;
    for (size_t i = 0; i < src->glyphs.len; i++) {
        UiMathGlyphRun g = src->glyphs.items[i];
        g.text = str_from(str_view(&src->glyphs.items[i].text));
        array_push(&dst->glyphs, g);
    }
    for (size_t i = 0; i < src->bars.len; i++) array_push(&dst->bars, src->bars.items[i]);
    for (size_t i = 0; i < src->radicals.len; i++) array_push(&dst->radicals, src->radicals.items[i]);
    for (size_t i = 0; i < src->delims.len; i++) array_push(&dst->delims, src->delims.items[i]);
}

UiMathStyle ui_math_script_style(UiMathStyle s) {
    return s == UI_MATH_DISPLAY || s == UI_MATH_TEXT ? UI_MATH_SCRIPT : UI_MATH_SCRIPT_SCRIPT;
}

UiMathStyle ui_math_frac_style(UiMathStyle s) {
    if (s == UI_MATH_DISPLAY) return UI_MATH_TEXT;
    return ui_math_script_style(s);
}

float ui_math_style_scale(UiMathStyle s) {
    switch (s) {
        case UI_MATH_SCRIPT:
            return 0.7f;
        case UI_MATH_SCRIPT_SCRIPT:
            return 0.5f;
        default:
            return 1.0f;
    }
}

bool ui_math_is_script_style(UiMathStyle s) { return s == UI_MATH_SCRIPT || s == UI_MATH_SCRIPT_SCRIPT; }

// Which baked face a glyph draws from. Liberation Serif carries the
// letters, the digits, the Greek and most of the common operators, which
// is what makes an equation read as an equation; the set-theory and logic
// symbols it has no glyph for fall back to JetBrains Mono rather than to a
// missing-glyph box (UI_MATH_SERIF_CODEPOINTS is the generated split).
// The run's first codepoint decides.
const GfxFont *ui_math_glyph_font(StrView text, TexMathFace face) {
    if (face == TEX_MATH_MONO) return g_fonts.mono;
    // A UTF-8 sequence is at most 4 bytes, so a NUL-terminated copy of the
    // first 4 decodes the same first codepoint the whole text would.
    char head[5];
    const size_t head_len = text.len < 4 ? text.len : 4;
    if (head_len != 0) memcpy(head, text.ptr, head_len);
    head[head_len] = '\0';
    int cp_size = 0;
    const int cp = text.len == 0 ? 0 : gfx_get_codepoint_next(head, &cp_size);
    bool serif_has = cp < 0x80;
    if (!serif_has) {
        for (size_t i = 0; i < sizeof kSerifCodepoints / sizeof kSerifCodepoints[0]; i++) {
            if (kSerifCodepoints[i] == cp) {
                serif_has = true;
                break;
            }
        }
    }
    if (!serif_has) return g_fonts.mono;
    switch (face) {
        case TEX_MATH_ITALIC:
        case TEX_MATH_BOLD_ITALIC:
            return g_fonts.serif_italic;
        case TEX_MATH_BOLD:
            return g_fonts.serif_bold;
        default:
            return g_fonts.serif;
    }
}

// The top and bottom of a run's actual *ink*, as offsets from the box
// gfx_draw_text_ex would draw it in. Accents need this: `\hat{x}` and
// `\hat{\beta}` must put the mark the same small distance above the
// letter, and those two letters' ink tops are half an em apart. Read
// straight out of the baked atlas (GfxGlyphInfo::offsetY is the gap from
// the line-box top to the glyph bitmap, GfxRectangle::height the bitmap's
// own height), scaled from the bake size to the drawn size.
static void ink_extent(const GfxFont *font, const Str *text, float size, float *out_top, float *out_bottom) {
    *out_top = size * 0.25f;
    *out_bottom = size * 0.75f;
    if (font->baseSize <= 0 || font->glyphs == NULL || font->recs == NULL || text->len == 0) return;
    const float scale = size / (float)font->baseSize;
    bool any = false;
    float top = 0, bottom = 0;
    const char *s = str_cstr(text);
    for (size_t i = 0; i < text->len;) {
        int cp_size = 1;
        const int cp = gfx_get_codepoint_next(s + i, &cp_size);
        i += (size_t)cp_size;
        const int index = gfx_get_glyph_index(*font, cp);
        if (index < 0 || index >= font->glyphCount) continue;
        const float glyph_top = (float)font->glyphs[index].offsetY * scale;
        const float glyph_bottom = glyph_top + font->recs[index].height * scale;
        top = any ? fmin_std(top, glyph_top) : glyph_top;
        bottom = any ? fmax_std(bottom, glyph_bottom) : glyph_bottom;
        any = true;
    }
    if (!any) return;
    *out_top = top;
    *out_bottom = bottom;
}

static void shift_all(UiMathLayout *m, float dy) {
    for (size_t i = 0; i < m->glyphs.len; i++) m->glyphs.items[i].rel_y += dy;
    for (size_t i = 0; i < m->bars.len; i++) m->bars.items[i].rel_y += dy;
    for (size_t i = 0; i < m->radicals.len; i++) m->radicals.items[i].rel_y += dy;
    for (size_t i = 0; i < m->delims.len; i++) m->delims.items[i].rel_y += dy;
}

// Pulls a laid-out box's contents down so nothing sits above its own top
// edge, and grows its height to cover everything in it.
static void normalize_box(UiMathLayout *m) {
    float min_y = 0;
    for (size_t i = 0; i < m->glyphs.len; i++) min_y = fmin_std(min_y, m->glyphs.items[i].rel_y);
    for (size_t i = 0; i < m->bars.len; i++) min_y = fmin_std(min_y, m->bars.items[i].rel_y);
    for (size_t i = 0; i < m->radicals.len; i++) min_y = fmin_std(min_y, m->radicals.items[i].rel_y);
    for (size_t i = 0; i < m->delims.len; i++) min_y = fmin_std(min_y, m->delims.items[i].rel_y);
    if (min_y < 0) {
        const float dy = -min_y;
        shift_all(m, dy);
        m->baseline += dy;
        m->height += dy;
    }
    for (size_t i = 0; i < m->glyphs.len; i++) {
        const UiMathGlyphRun *g = &m->glyphs.items[i];
        m->height = fmax_std(m->height, g->rel_y + g->font_size);
    }
    for (size_t i = 0; i < m->bars.len; i++) {
        const UiMathBarRun *b = &m->bars.items[i];
        m->height = fmax_std(m->height, b->rel_y + b->thickness);
    }
    for (size_t i = 0; i < m->radicals.len; i++) {
        const UiMathRadicalRun *r = &m->radicals.items[i];
        m->height = fmax_std(m->height, r->rel_y + r->h);
    }
    for (size_t i = 0; i < m->delims.len; i++) {
        const UiMathDelimRun *d = &m->delims.items[i];
        m->height = fmax_std(m->height, d->rel_y + d->h);
    }
}

// Copies one laid-out box's glyphs, bars, radicals and delimiters into
// another at an offset.
static void append_shifted(UiMathLayout *dst, const UiMathLayout *src, float dx, float dy) {
    for (size_t i = 0; i < src->glyphs.len; i++) {
        UiMathGlyphRun g = src->glyphs.items[i];
        g.text = str_from(str_view(&src->glyphs.items[i].text));
        g.rel_x += dx;
        g.rel_y += dy;
        array_push(&dst->glyphs, g);
    }
    for (size_t i = 0; i < src->bars.len; i++) {
        UiMathBarRun b = src->bars.items[i];
        b.rel_x += dx;
        b.rel_y += dy;
        array_push(&dst->bars, b);
    }
    for (size_t i = 0; i < src->radicals.len; i++) {
        UiMathRadicalRun r = src->radicals.items[i];
        r.rel_x += dx;
        r.rel_y += dy;
        array_push(&dst->radicals, r);
    }
    for (size_t i = 0; i < src->delims.len; i++) {
        UiMathDelimRun d = src->delims.items[i];
        d.rel_x += dx;
        d.rel_y += dy;
        array_push(&dst->delims, d);
    }
}

typedef struct InkAcc {
    bool any;
    float top, bottom;
} InkAcc;

static void ink_note(InkAcc *a, float t, float b) {
    a->top = a->any ? fmin_std(a->top, t) : t;
    a->bottom = a->any ? fmax_std(a->bottom, b) : b;
    a->any = true;
}

// The same measurement one level up: where a whole laid-out box's ink
// starts and stops. An accent sits against the ink, not against the em
// box, or `\bar{x}` floats half an em above the x.
static void layout_ink_extent(const UiMathLayout *m, float *out_top, float *out_bottom) {
    InkAcc a = {false, 0, 0};
    for (size_t i = 0; i < m->glyphs.len; i++) {
        const UiMathGlyphRun *g = &m->glyphs.items[i];
        float gt = 0, gb = 0;
        ink_extent(g->font ? g->font : g_fonts.mono, &g->text, g->font_size, &gt, &gb);
        ink_note(&a, g->rel_y + gt, g->rel_y + gb);
    }
    for (size_t i = 0; i < m->bars.len; i++) {
        const UiMathBarRun *b = &m->bars.items[i];
        ink_note(&a, b->rel_y, b->rel_y + b->thickness);
    }
    for (size_t i = 0; i < m->radicals.len; i++) {
        const UiMathRadicalRun *r = &m->radicals.items[i];
        ink_note(&a, r->rel_y, r->rel_y + r->h);
    }
    for (size_t i = 0; i < m->delims.len; i++) {
        const UiMathDelimRun *d = &m->delims.items[i];
        ink_note(&a, d->rel_y, d->rel_y + d->h);
    }
    if (!a.any) {
        *out_top = 0;
        *out_bottom = m->height;
        return;
    }
    *out_top = a.top;
    *out_bottom = a.bottom;
}

// Whether an accent's base slants, so the mark can be nudged right to sit
// over the letter's visual centre rather than over its advance width --
// the difference between a readable `\hat{\beta}` and one whose hat has
// slid off to the left. True when the subtree's leading glyph slants.
static bool node_is_italic(const TexMathNode *n) {
    if (n->kind == TEX_MATH_TEXT && n->text.len != 0) {
        return n->face == TEX_MATH_ITALIC || n->face == TEX_MATH_BOLD_ITALIC;
    }
    for (size_t i = 0; i < n->children.len; i++) {
        const TexMathNode *c = &n->children.items[i];
        if (c->kind == TEX_MATH_TEXT && c->text.len == 0) continue;
        return node_is_italic(c);
    }
    return false;
}

// A big operator's scripts, stacked over and under it rather than set
// beside it -- what display style does to `\sum_{i=1}^{n}` and `\lim_{x \to
// 0}`, and the single most recognisable thing about a displayed formula.
// The combined box keeps the operator's own baseline.
static void stack_limits(const UiMathLayout *core, const TexMathNode *t, float base_size, UiMathStyle style,
                         UiMathLayout *r) {
    const UiMathStyle script_style = ui_math_script_style(style);
    UiMathLayout above, below;
    ui_math_layout_init(&above);
    ui_math_layout_init(&below);
    if (t->sup.len != 0) ui_math_layout_atom(&t->sup.items[0], base_size, script_style, &above);
    if (t->sub.len != 0) ui_math_layout_atom(&t->sub.items[0], base_size, script_style, &below);
    const float gap = base_size * 0.12f;
    ui_math_layout_init(r);
    r->width = fmax_std(fmax_std(core->width, above.width), below.width);
    float y = 0;
    if (t->sup.len != 0) {
        append_shifted(r, &above, (r->width - above.width) / 2.0f, y);
        y += above.height + gap;
    }
    append_shifted(r, core, (r->width - core->width) / 2.0f, y);
    r->baseline = y + core->baseline;
    y += core->height;
    if (t->sub.len != 0) {
        y += gap;
        append_shifted(r, &below, (r->width - below.width) / 2.0f, y);
        y += below.height;
    }
    r->height = y;
    ui_math_layout_free(&above);
    ui_math_layout_free(&below);
}

typedef struct Placed {
    UiMathLayout layout;
    float x;
} Placed;

// Composes `terms` left-to-right, each already carrying its own optional
// sup/sub (see TexMathNode::sup/sub), aligning every term's own baseline to
// the row's shared (tallest-above-baseline) value.
static void layout_row(const TexMathNodeList *terms, float base_size, UiMathStyle style, UiMathLayout *row) {
    const float font_size = base_size * ui_math_style_scale(style);
    const size_t n = terms->len;
    Placed *placed = n ? (Placed *)xmalloc(n * sizeof *placed) : NULL;
    size_t placed_len = 0;
    float x = 0;
    float shared_baseline = 0;
    TexMathClass *classes = n ? (TexMathClass *)xmalloc(n * sizeof *classes) : NULL;
    tex_math_row_classes(terms->items, n, classes);
    const bool script_style = ui_math_is_script_style(style);
    size_t prev_atom_index = n;  // "no atom yet"
    for (size_t here = 0; here < n; here++) {
        const TexMathNode *t = &terms->items[here];
        if (t->kind != TEX_MATH_SPACE) {
            if (prev_atom_index < n) {
                const int units = tex_math_atom_space_units(classes[prev_atom_index], classes[here], script_style);
                x += (float)units / 18.0f * font_size;
            }
            prev_atom_index = here;
        }
        UiMathLayout core;
        ui_math_layout_atom(t, base_size, style, &core);
        if (t->sup.len == 0 && t->sub.len == 0) {
            shared_baseline = fmax_std(shared_baseline, core.baseline);
            placed[placed_len].layout = core;
            placed[placed_len].x = x;
            x += placed[placed_len].layout.width;
            placed_len++;
            continue;
        }
        UiMathLayout combined;
        if ((t->limits_above && style == UI_MATH_DISPLAY) || t->limits_always) {
            stack_limits(&core, t, base_size, style, &combined);
        } else {
            ui_math_layout_init(&combined);
            const UiMathStyle script_style_here = ui_math_script_style(style);
            const float axis = font_size * UI_MATH_AXIS_RATIO;
            const float script_x = core.width + font_size * 0.02f;
            float max_script_w = 0;
            append_shifted(&combined, &core, 0, 0);
            if (t->sup.len != 0) {
                UiMathLayout sup;
                ui_math_layout_atom(&t->sup.items[0], base_size, script_style_here, &sup);
                float shift = fmax_std(font_size * 0.45f, core.baseline - axis * 1.2f);
                append_shifted(&combined, &sup, script_x, core.baseline - shift - sup.baseline);
                max_script_w = fmax_std(max_script_w, sup.width);
                ui_math_layout_free(&sup);
            }
            if (t->sub.len != 0) {
                UiMathLayout sub;
                ui_math_layout_atom(&t->sub.items[0], base_size, script_style_here, &sub);
                float drop = fmax_std(font_size * 0.2f, core.height - core.baseline + font_size * 0.05f);
                append_shifted(&combined, &sub, script_x, core.baseline + drop - sub.baseline);
                max_script_w = fmax_std(max_script_w, sub.width);
                ui_math_layout_free(&sub);
            }
            combined.width = script_x + max_script_w;
            combined.baseline = core.baseline;
            combined.height = core.height;
        }
        ui_math_layout_free(&core);
        normalize_box(&combined);
        shared_baseline = fmax_std(shared_baseline, combined.baseline);
        placed[placed_len].layout = combined;
        placed[placed_len].x = x;
        x += placed[placed_len].layout.width;
        placed_len++;
    }
    free(classes);
    ui_math_layout_init(row);
    row->width = x;
    float max_below = 0;
    for (size_t i = 0; i < placed_len; i++) {
        const Placed *p = &placed[i];
        const float dy = shared_baseline - p->layout.baseline;
        append_shifted(row, &p->layout, p->x, dy);
        max_below = fmax_std(max_below, p->layout.height - p->layout.baseline + dy);
    }
    for (size_t i = 0; i < placed_len; i++) ui_math_layout_free(&placed[i].layout);
    free(placed);
    row->baseline = shared_baseline;
    row->height = shared_baseline + max_below;
    normalize_box(row);
}

// Maps a delimiter's UTF-8 bytes to the stroked shape that can be drawn at
// any height; false when this delimiter cannot be stretched.
static bool delim_shape(StrView delim, UiMathDelimKind *out_kind, bool *out_mirrored) {
    static const struct {
        const char *text;
        UiMathDelimKind kind;
        bool mirrored;
    } kShapes[] = {
        {"(", UI_MATH_DELIM_PAREN, false},
        {")", UI_MATH_DELIM_PAREN, true},
        {"[", UI_MATH_DELIM_BRACKET, false},
        {"]", UI_MATH_DELIM_BRACKET, true},
        {"{", UI_MATH_DELIM_BRACE, false},
        {"}", UI_MATH_DELIM_BRACE, true},
        {"|", UI_MATH_DELIM_BAR, false},
        {"\xe2\x80\x96", UI_MATH_DELIM_DOUBLE_BAR, false},
        {"\xe2\x8c\x8a", UI_MATH_DELIM_FLOOR, false},
        {"\xe2\x8c\x8b", UI_MATH_DELIM_FLOOR, true},
        {"\xe2\x8c\x88", UI_MATH_DELIM_CEIL, false},
        {"\xe2\x8c\x89", UI_MATH_DELIM_CEIL, true},
        {"\xe2\x9f\xa8", UI_MATH_DELIM_ANGLE, false},
        {"\xe2\x9f\xa9", UI_MATH_DELIM_ANGLE, true},
        {"/", UI_MATH_DELIM_SLASH, false},
        {"\\", UI_MATH_DELIM_SLASH, true},
    };
    for (size_t i = 0; i < sizeof kShapes / sizeof kShapes[0]; i++) {
        if (sv_eq_cstr(delim, kShapes[i].text)) {
            *out_kind = kShapes[i].kind;
            *out_mirrored = kShapes[i].mirrored;
            return true;
        }
    }
    return false;
}

// Appends one delimiter to a layout, grown to `needed_h` and centered on
// the math axis (nothing for an empty delimiter); returns its advance.
static float append_delimiter(UiMathLayout *out, const Str *delim, float x, float axis_y, float needed_h,
                              float font_size) {
    if (delim->len == 0) return 0;
    const GfxFont *font = ui_math_glyph_font(str_view(delim), TEX_MATH_UPRIGHT);
    const float natural_w = gfx_measure_text_ex(*font, str_cstr(delim), font_size, 0).x;
    UiMathDelimKind kind = UI_MATH_DELIM_PAREN;
    bool mirrored = false;
    if (needed_h > font_size * 1.05f && delim_shape(str_view(delim), &kind, &mirrored)) {
        UiMathDelimRun d = {0, 0, 0, 0, 1, UI_MATH_DELIM_PAREN, false};
        d.kind = kind;
        d.mirrored = mirrored;
        d.h = needed_h;
        d.w = fmax_std(natural_w, fmin_std(font_size * 0.52f, needed_h * 0.2f));
        d.thickness = fmax_std(1.0f, font_size * 0.055f);
        d.rel_x = x;
        d.rel_y = axis_y - needed_h / 2.0f;
        array_push(&out->delims, d);
        return d.w + font_size * 0.06f;
    }
    UiMathGlyphRun g;
    g.text = str_from(str_view(delim));
    g.font_size = font_size;
    g.font = font;
    g.rel_x = x;
    g.rel_y = axis_y - (font_size * UI_MATH_BASELINE_RATIO - font_size * UI_MATH_AXIS_RATIO);
    array_push(&out->glyphs, g);
    return natural_w;
}

static void layout_child0(const TexMathNode *n, float base_size, UiMathStyle style, UiMathLayout *out) {
    if (n->children.len == 0) {
        ui_math_layout_init(out);
        return;
    }
    ui_math_layout_atom(&n->children.items[0], base_size, style, out);
}

static void layout_accent(const TexMathNode *n, float base_size, UiMathStyle style, float font_size,
                          UiMathLayout *r) {
    UiMathLayout base;
    layout_child0(n, base_size, style, &base);
    const float rule = fmax_std(1.0f, font_size * 0.045f);
    const float gap = font_size * 0.11f;
    float ink_top = 0, ink_bottom = base.height;
    layout_ink_extent(&base, &ink_top, &ink_bottom);
    ui_math_layout_init(r);
    r->width = base.width;
    r->baseline = base.baseline;
    r->height = base.height;
    append_shifted(r, &base, 0, 0);
    if (n->accent_brace) {
        UiMathDelimRun d = {0, 0, 0, 0, 1, UI_MATH_DELIM_PAREN, false};
        d.kind = UI_MATH_DELIM_HBRACE;
        d.mirrored = !n->accent_below;
        d.w = base.width;
        d.h = fmax_std(3.0f, font_size * 0.3f);
        d.thickness = fmax_std(1.0f, font_size * 0.05f);
        d.rel_x = 0;
        d.rel_y = n->accent_below ? ink_bottom + gap : ink_top - gap - d.h;
        array_push(&r->delims, d);
        normalize_box(r);
        ui_math_layout_free(&base);
        return;
    }
    if (n->accent.len == 0) {
        UiMathBarRun bar;
        if (n->accent_below) {
            bar = (UiMathBarRun){0, ink_bottom + gap, base.width, rule};
        } else {
            bar = (UiMathBarRun){0, ink_top - gap - rule, base.width, rule};
        }
        array_push(&r->bars, bar);
        normalize_box(r);
        ui_math_layout_free(&base);
        return;
    }
    const GfxFont *font = ui_math_glyph_font(str_view(&n->accent), TEX_MATH_UPRIGHT);
    const StrView accent = str_view(&n->accent);
    const bool ascii_mark = sv_eq_cstr(accent, "^") || sv_eq_cstr(accent, "~");
    const float mark_size = n->accent_stretch
                                ? fmin_std(font_size * 2.0f, fmax_std(font_size, base.width * 1.1f))
                            : ascii_mark ? font_size * 0.72f
                                         : font_size;
    const float mark_w = gfx_measure_text_ex(*font, str_cstr(&n->accent), mark_size, 0).x;
    float mark_ink_top = 0, mark_ink_bottom = mark_size;
    ink_extent(font, &n->accent, mark_size, &mark_ink_top, &mark_ink_bottom);
    const float italic_shift =
        node_is_italic(n->children.len == 0 ? n : &n->children.items[0]) ? font_size * 0.07f : 0.0f;
    UiMathGlyphRun mark;
    mark.text = str_from(accent);
    mark.font_size = mark_size;
    mark.font = font;
    mark.rel_x = fmax_std(0.0f, (base.width - mark_w) / 2.0f) + italic_shift;
    if (n->accent_below) {
        mark.rel_y = ink_bottom + gap - mark_ink_top;
    } else {
        mark.rel_y = ink_top - gap - mark_ink_bottom;
    }
    r->width = fmax_std(base.width, mark.rel_x + mark_w);
    const float mark_top = mark.rel_y + mark_ink_top;
    const float mark_bottom = mark.rel_y + mark_ink_bottom;
    array_push(&r->glyphs, mark);
    if (mark_top < 0) {
        const float dy = -mark_top;
        shift_all(r, dy);
        r->baseline += dy;
        r->height += dy;
    }
    r->height = fmax_std(r->height, mark_bottom + fmax_std(0.0f, -mark_top));
    ui_math_layout_free(&base);
}

static void layout_matrix(const TexMathNode *n, float base_size, UiMathStyle style, float font_size,
                          UiMathLayout *r) {
    const int cols = n->cols > 1 ? n->cols : 1;
    const size_t ucols = (size_t)cols;
    const size_t cell_count = n->cells.len;
    const int rows = (int)((cell_count + ucols - 1) / ucols);
    const size_t urows = (size_t)(rows > 0 ? rows : 0);
    const UiMathStyle cell_style = style == UI_MATH_DISPLAY ? UI_MATH_TEXT : style;
    UiMathLayout *cells = cell_count ? (UiMathLayout *)xmalloc(cell_count * sizeof *cells) : NULL;
    for (size_t k = 0; k < cell_count; k++) ui_math_layout_atom(&n->cells.items[k], base_size, cell_style, &cells[k]);
    float *col_w = (float *)xcalloc(ucols, sizeof *col_w);
    float *row_h = urows ? (float *)xcalloc(urows, sizeof *row_h) : NULL;
    float *row_base = urows ? (float *)xcalloc(urows, sizeof *row_base) : NULL;
    for (size_t k = 0; k < cell_count; k++) {
        const size_t c = k % ucols;
        const size_t rr = k / ucols;
        col_w[c] = fmax_std(col_w[c], cells[k].width);
        row_base[rr] = fmax_std(row_base[rr], cells[k].baseline);
    }
    for (size_t k = 0; k < cell_count; k++) {
        const size_t rr = k / ucols;
        row_h[rr] = fmax_std(row_h[rr], row_base[rr] + (cells[k].height - cells[k].baseline));
    }
    const float col_gap = font_size * 0.45f;
    const float row_gap = font_size * 0.28f;
    ui_math_layout_init(r);
    float total_w = 0;
    for (size_t c = 0; c < ucols; c++) {
        total_w += col_w[c];
        if (c + 1 < ucols) total_w += col_gap;
    }
    float y = 0;
    for (size_t rr = 0; rr < urows; rr++) {
        float x = 0;
        for (size_t c = 0; c < ucols; c++) {
            const size_t k = rr * ucols + c;
            if (k < cell_count) {
                float cell_x = x + (col_w[c] - cells[k].width) / 2.0f;
                if (n->cells_pair_align) {
                    cell_x = c % 2 == 0 ? x + col_w[c] - cells[k].width : x;
                } else if (n->cells_left_align) {
                    cell_x = x;
                }
                append_shifted(r, &cells[k], cell_x, y + row_base[rr] - cells[k].baseline);
            }
            x += col_w[c] + col_gap;
        }
        y += row_h[rr];
        if (rr + 1 < urows) y += row_gap;
    }
    r->width = total_w;
    r->height = y;
    r->baseline = y / 2.0f + font_size * UI_MATH_AXIS_RATIO;
    for (size_t k = 0; k < cell_count; k++) ui_math_layout_free(&cells[k]);
    free(cells);
    free(col_w);
    free(row_h);
    free(row_base);
}

void ui_math_layout_atom(const TexMathNode *n, float base_size, UiMathStyle style, UiMathLayout *out) {
    const float font_size = base_size * ui_math_style_scale(style);
    switch (n->kind) {
        case TEX_MATH_ROW:
            layout_row(&n->children, base_size, style, out);
            return;
        case TEX_MATH_PHANTOM: {
            layout_child0(n, base_size, style, out);
            for (size_t i = 0; i < out->glyphs.len; i++) str_free(&out->glyphs.items[i].text);
            array_clear(&out->glyphs);
            array_clear(&out->bars);
            array_clear(&out->radicals);
            array_clear(&out->delims);
            return;
        }
        case TEX_MATH_FRAC: {
            const UiMathStyle inner_style = ui_math_frac_style(style);
            UiMathLayout num, den;
            ui_math_layout_init(&num);
            ui_math_layout_init(&den);
            if (n->children.len > 0) ui_math_layout_atom(&n->children.items[0], base_size, inner_style, &num);
            if (n->children.len > 1) ui_math_layout_atom(&n->children.items[1], base_size, inner_style, &den);
            const float rule = fmax_std(1.0f, font_size * 0.045f);
            const float gap = style == UI_MATH_DISPLAY ? font_size * 0.18f : font_size * 0.09f;
            const float pad = font_size * 0.12f;
            UiMathLayout *r = out;
            ui_math_layout_init(r);
            r->width = fmax_std(num.width, den.width) + 2 * pad;
            const float bar_y = num.height + gap;
            append_shifted(r, &num, (r->width - num.width) / 2.0f, 0);
            if (n->frac_bar) {
                const UiMathBarRun bar = {pad * 0.5f, bar_y, r->width - pad, rule};
                array_push(&r->bars, bar);
            }
            const float den_y = bar_y + rule + gap;
            append_shifted(r, &den, (r->width - den.width) / 2.0f, den_y);
            r->height = den_y + den.height;
            r->baseline = bar_y + rule / 2.0f + font_size * UI_MATH_AXIS_RATIO;
            ui_math_layout_free(&num);
            ui_math_layout_free(&den);
            return;
        }
        case TEX_MATH_SQRT: {
            UiMathLayout inner;
            layout_child0(n, base_size, style, &inner);
            const float rule = fmax_std(1.0f, font_size * 0.045f);
            const float clearance = font_size * 0.12f;
            const float pad = font_size * 0.1f;
            const float body_h = inner.height + clearance;
            const float rad_w = font_size * 0.55f;
            UiMathLayout *r = out;
            ui_math_layout_init(r);
            r->width = rad_w + pad + inner.width + pad;
            const UiMathRadicalRun rad = {0, 0, rad_w, body_h + rule, rule};
            array_push(&r->radicals, rad);
            const UiMathBarRun bar = {rad_w, 0, inner.width + 2 * pad, rule};
            array_push(&r->bars, bar);
            append_shifted(r, &inner, rad_w + pad, rule + clearance);
            r->height = rule + clearance + inner.height;
            r->baseline = rule + clearance + inner.baseline;
            ui_math_layout_free(&inner);
            return;
        }
        case TEX_MATH_FENCED: {
            UiMathLayout body;
            layout_child0(n, base_size, style, &body);
            const float axis_y = body.baseline - font_size * UI_MATH_AXIS_RATIO;
            const float reach = fmax_std(axis_y, body.height - axis_y);
            const float needed = fmax_std(font_size, 2.0f * reach * 1.04f);
            UiMathLayout *r = out;
            ui_math_layout_init(r);
            float x = append_delimiter(r, &n->open_delim, 0, axis_y, needed, font_size);
            append_shifted(r, &body, x, 0);
            x += body.width;
            x += append_delimiter(r, &n->close_delim, x, axis_y, needed, font_size);
            r->width = x;
            r->baseline = body.baseline;
            r->height = body.height;
            normalize_box(r);
            ui_math_layout_free(&body);
            return;
        }
        case TEX_MATH_ACCENT:
            layout_accent(n, base_size, style, font_size, out);
            return;
        case TEX_MATH_MATRIX:
            layout_matrix(n, base_size, style, font_size, out);
            return;
        case TEX_MATH_SPACE:
            ui_math_layout_init(out);
            out->width = n->space_em * font_size;
            out->height = font_size;
            out->baseline = font_size * UI_MATH_BASELINE_RATIO;
            return;
        case TEX_MATH_TEXT:
        default: {
            UiMathLayout *r = out;
            ui_math_layout_init(r);
            if (n->text.len == 0) return;
            const float glyph_size = n->big_op && style == UI_MATH_DISPLAY ? font_size * 1.6f : font_size;
            const GfxFont *font = ui_math_glyph_font(str_view(&n->text), n->face);
            UiMathGlyphRun g = {0, 0, 0, STR_INIT, NULL};
            g.text = str_from(str_view(&n->text));
            g.font_size = glyph_size;
            g.font = font;
            r->width = gfx_measure_text_ex(*font, str_cstr(&n->text), glyph_size, 0).x;
            r->height = glyph_size;
            r->baseline = glyph_size * UI_MATH_BASELINE_RATIO;
            if (n->big_op) {
                // A big operator is scaled up around the math axis, not
                // grown downward from its top: shift its baseline so the
                // axis lands where a normal-size glyph's would.
                const float axis_shift = (glyph_size - font_size) * 0.5f;
                r->baseline = glyph_size * UI_MATH_BASELINE_RATIO - axis_shift;
                g.rel_y = 0;
            }
            array_push(&r->glyphs, g);
            return;
        }
    }
}

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static bool wrapped(StrView t, const char *open, const char *close) {
    const size_t lo = strlen(open), lc = strlen(close);
    return t.len >= lo + lc && memcmp(t.ptr, open, lo) == 0 && memcmp(t.ptr + t.len - lc, close, lc) == 0;
}

Str ui_math_strip_delimiters(StrView body, bool *display) {
    size_t a = 0;
    while (a < body.len && is_space(body.ptr[a])) a++;
    if (a == body.len) {
        *display = false;
        return str_from(SV_LIT(""));
    }
    size_t z = body.len - 1;
    while (is_space(body.ptr[z])) z--;
    const StrView t = sv_sub(body, a, z - a + 1);
    *display = true;
    if (wrapped(t, "$$", "$$") || wrapped(t, "\\[", "\\]")) return str_from(sv_sub(t, 2, t.len - 4));
    *display = false;
    if (wrapped(t, "\\(", "\\)")) return str_from(sv_sub(t, 2, t.len - 4));
    if (wrapped(t, "$", "$")) return str_from(sv_sub(t, 1, t.len - 2));
    *display = true;
    return str_from(t);
}

void ui_math_layout_expression(StrView latex, float font_size, bool display, UiMathLayout *out) {
    TexMathNode root = tex_math_parse(latex);
    ui_math_layout_atom(&root, font_size, display ? UI_MATH_DISPLAY : UI_MATH_TEXT, out);
    tex_math_node_free(&root);
}

// A quadratic Bezier from a through control point b to c, as a polyline of
// thick segments -- enough for a delimiter's curves at any height.
static void draw_curve(GfxVector2 a, GfxVector2 b, GfxVector2 c, float thick, GfxColor color) {
    enum { kSegments = 14 };
    GfxVector2 prev = a;
    for (int i = 1; i <= kSegments; i++) {
        const float t = (float)i / (float)kSegments;
        const float u = 1.0f - t;
        const GfxVector2 p = {u * u * a.x + 2 * u * t * b.x + t * t * c.x, u * u * a.y + 2 * u * t * b.y + t * t * c.y};
        gfx_draw_line_ex(prev, p, thick, color);
        prev = p;
    }
}

static GfxVector2 v2(float x, float y) {
    const GfxVector2 v = {x, y};
    return v;
}

typedef struct DelimFrame {
    float left, w;
    bool mirrored;
} DelimFrame;

static float delim_at(const DelimFrame *f, float u) { return f->left + (f->mirrored ? 1.0f - u : u) * f->w; }

static void draw_delimiter(const UiMathDelimRun *d, float x, float y, GfxColor color) {
    const float top = y + d->rel_y;
    const float bottom = top + d->h;
    const float mid = (top + bottom) / 2.0f;
    const float thick = fmax_std(1.0f, d->thickness);
    const float left = x + d->rel_x;
    const DelimFrame f = {left, d->w, d->mirrored};
#define AT(u) delim_at(&f, (u))
    switch (d->kind) {
        case UI_MATH_DELIM_PAREN:
            draw_curve(v2(AT(0.82f), top), v2(AT(0.02f), mid), v2(AT(0.82f), bottom), thick, color);
            break;
        case UI_MATH_DELIM_BRACKET:
            gfx_draw_line_ex(v2(AT(0.3f), top), v2(AT(0.3f), bottom), thick, color);
            gfx_draw_line_ex(v2(AT(0.3f), top + thick * 0.5f), v2(AT(0.85f), top + thick * 0.5f), thick, color);
            gfx_draw_line_ex(v2(AT(0.3f), bottom - thick * 0.5f), v2(AT(0.85f), bottom - thick * 0.5f), thick, color);
            break;
        case UI_MATH_DELIM_BRACE: {
            const float q1 = top + (mid - top) * 0.5f;
            const float q2 = bottom - (bottom - mid) * 0.5f;
            draw_curve(v2(AT(0.9f), top), v2(AT(0.45f), top), v2(AT(0.45f), q1), thick, color);
            draw_curve(v2(AT(0.45f), q1), v2(AT(0.45f), mid), v2(AT(0.05f), mid), thick, color);
            draw_curve(v2(AT(0.05f), mid), v2(AT(0.45f), mid), v2(AT(0.45f), q2), thick, color);
            draw_curve(v2(AT(0.45f), q2), v2(AT(0.45f), bottom), v2(AT(0.9f), bottom), thick, color);
            break;
        }
        case UI_MATH_DELIM_BAR:
            gfx_draw_line_ex(v2(AT(0.5f), top), v2(AT(0.5f), bottom), thick, color);
            break;
        case UI_MATH_DELIM_DOUBLE_BAR:
            gfx_draw_line_ex(v2(AT(0.3f), top), v2(AT(0.3f), bottom), thick, color);
            gfx_draw_line_ex(v2(AT(0.7f), top), v2(AT(0.7f), bottom), thick, color);
            break;
        case UI_MATH_DELIM_FLOOR:
            gfx_draw_line_ex(v2(AT(0.3f), top), v2(AT(0.3f), bottom), thick, color);
            gfx_draw_line_ex(v2(AT(0.3f), bottom - thick * 0.5f), v2(AT(0.85f), bottom - thick * 0.5f), thick, color);
            break;
        case UI_MATH_DELIM_CEIL:
            gfx_draw_line_ex(v2(AT(0.3f), top), v2(AT(0.3f), bottom), thick, color);
            gfx_draw_line_ex(v2(AT(0.3f), top + thick * 0.5f), v2(AT(0.85f), top + thick * 0.5f), thick, color);
            break;
        case UI_MATH_DELIM_ANGLE:
            gfx_draw_line_ex(v2(AT(0.9f), top), v2(AT(0.1f), mid), thick, color);
            gfx_draw_line_ex(v2(AT(0.1f), mid), v2(AT(0.9f), bottom), thick, color);
            break;
        case UI_MATH_DELIM_SLASH:
            gfx_draw_line_ex(v2(AT(0.1f), bottom), v2(AT(0.9f), top), thick, color);
            break;
        case UI_MATH_DELIM_HBRACE: {
            const float right = left + d->w;
            const float cx = (left + right) / 2.0f;
#define V(t) (d->mirrored ? bottom - (t) * d->h : top + (t) * d->h)
            const float r = fmin_std(d->h * 0.5f, d->w * 0.25f);
            draw_curve(v2(left, V(0.0f)), v2(left, V(0.5f)), v2(left + r, V(0.5f)), thick, color);
            gfx_draw_line_ex(v2(left + r, V(0.5f)), v2(cx - r, V(0.5f)), thick, color);
            draw_curve(v2(cx - r, V(0.5f)), v2(cx, V(0.5f)), v2(cx, V(1.0f)), thick, color);
            draw_curve(v2(cx, V(1.0f)), v2(cx, V(0.5f)), v2(cx + r, V(0.5f)), thick, color);
            gfx_draw_line_ex(v2(cx + r, V(0.5f)), v2(right - r, V(0.5f)), thick, color);
            draw_curve(v2(right - r, V(0.5f)), v2(right, V(0.5f)), v2(right, V(0.0f)), thick, color);
#undef V
            break;
        }
    }
#undef AT
}

void ui_math_draw(float x, float y, const UiMathLayout *m, GfxColor color) {
    for (size_t i = 0; i < m->glyphs.len; i++) {
        const UiMathGlyphRun *g = &m->glyphs.items[i];
        if (g->text.len == 0) continue;
        const GfxFont *font = g->font ? g->font : g_fonts.mono;
        gfx_draw_text_ex(*font, str_cstr(&g->text), v2(x + g->rel_x, y + g->rel_y), g->font_size, 0, color);
    }
    for (size_t i = 0; i < m->bars.len; i++) {
        const UiMathBarRun *b = &m->bars.items[i];
        gfx_draw_rectangle((int)(x + b->rel_x), (int)(y + b->rel_y), (int)fmax_std(1.0f, b->w),
                           (int)fmax_std(1.0f, b->thickness), color);
    }
    for (size_t i = 0; i < m->radicals.len; i++) {
        const UiMathRadicalRun *r = &m->radicals.items[i];
        const float left = x + r->rel_x;
        const float top = y + r->rel_y;
        const float bottom = top + r->h;
        const float thick = fmax_std(1.0f, r->thickness);
        gfx_draw_line_ex(v2(left, bottom - r->h * 0.38f), v2(left + r->w * 0.32f, bottom - r->h * 0.18f), thick,
                         color);
        gfx_draw_line_ex(v2(left + r->w * 0.32f, bottom - r->h * 0.18f), v2(left + r->w * 0.55f, bottom), thick,
                         color);
        gfx_draw_line_ex(v2(left + r->w * 0.55f, bottom), v2(left + r->w, top + thick * 0.5f), thick, color);
    }
    for (size_t i = 0; i < m->delims.len; i++) draw_delimiter(&m->delims.items[i], x, y, color);
}

// Draws `m` onto a white canvas `pad` pixels larger on every side and
// encodes it as a PNG (malloc'd; NULL when encoding fails).
static unsigned char *render_png(const UiMathLayout *m, int w, int h, int pad, GfxColor ink, size_t *out_len) {
    GfxRenderTexture2D rt = gfx_load_render_texture(w, h);
    gfx_begin_texture_mode(rt);
    const GfxColor white = {255, 255, 255, 255};
    gfx_clear_background(white);
    ui_math_draw((float)pad, (float)pad, m, ink);
    gfx_end_texture_mode();
    GfxImage img = gfx_load_image_from_texture(rt.texture);
    gfx_image_flip_vertical(&img);  // render textures are stored bottom-up
    *out_len = 0;
    unsigned char *png = gfx_export_image_to_memory(img, ".png", out_len);
    gfx_unload_image(img);
    gfx_unload_render_texture(rt);
    if (png != NULL && *out_len == 0) {
        free(png);
        png = NULL;
    }
    return png;
}

// Typeset at a fixed 64px and scaled by the caller's point size, so a
// picture's resolution does not depend on the size it is shown at.
bool ui_math_render_picture(StrView tex, bool display, double pt, unsigned char **out_png, size_t *out_len,
                            double *out_w_pt, double *out_h_pt) {
    const float kPx = 64.0f;
    UiMathLayout m;
    ui_math_layout_expression(tex, kPx, display, &m);
    if (m.width <= 0.0f || m.height <= 0.0f) {
        ui_math_layout_free(&m);
        return false;
    }
    const int kPad = 4;
    const int w = (int)ceilf(m.width) + 2 * kPad;
    const int h = (int)ceilf(m.height) + 2 * kPad;
    const GfxColor ink = {0x1f, 0x23, 0x28, 255};
    size_t len = 0;
    unsigned char *png = render_png(&m, w, h, kPad, ink, &len);
    ui_math_layout_free(&m);
    if (png == NULL) return false;
    *out_png = png;
    *out_len = len;
    *out_w_pt = (double)w / (double)kPx * pt;
    *out_h_pt = (double)h / (double)kPx * pt;
    return true;
}

static bool strip_pair(Str *tex, const char *open, const char *close) {
    const StrView t = str_view(tex);
    if (!wrapped(t, open, close)) return false;
    const size_t lo = strlen(open), lc = strlen(close);
    Str inner = str_from(sv_sub(t, lo, t.len - lo - lc));
    str_free(tex);
    *tex = inner;
    return true;
}

bool ui_math_render_fast_png(StrView body, float px, const char *path) {
    Str tex = str_from(body);
    bool display = false;
    if (strip_pair(&tex, "\\[", "\\]") || strip_pair(&tex, "$$", "$$")) {
        display = true;
    } else if (!strip_pair(&tex, "\\(", "\\)")) {
        strip_pair(&tex, "$", "$");
    }
    UiMathLayout m;
    ui_math_layout_expression(str_view(&tex), px, display, &m);
    str_free(&tex);
    if (m.width <= 0.0f || m.height <= 0.0f) {
        ui_math_layout_free(&m);
        return false;
    }
    const int pad_guess = (int)(px / 11.0f);
    const int pad = pad_guess > 2 ? pad_guess : 2;
    const int w = (int)ceilf(m.width) + 2 * pad;
    const int h = (int)ceilf(m.height) + 2 * pad;
    const GfxColor ink = {0, 0, 0, 255};
    size_t len = 0;
    unsigned char *png = render_png(&m, w, h, pad, ink, &len);
    const float baseline = m.baseline;
    ui_math_layout_free(&m);
    if (png == NULL) return false;
    FILE *f = fopen(path, "wb");
    bool ok = f != NULL && fwrite(png, 1, len, f) == len;
    if (f != NULL) fclose(f);
    free(png);
    if (!ok) return false;
    if (!display) {
        // The baseline's offset from the PNG's top, for aligning the
        // picture with the text around it.
        Str side = str_from_cstr(path);
        if (side.len > 4 && memcmp(str_cstr(&side) + side.len - 4, ".png", 4) == 0) str_truncate(&side, side.len - 4);
        str_append_cstr(&side, ".base");
        FILE *base = fopen(str_cstr(&side), "w");
        if (base != NULL) {
            fprintf(base, "%g\n", (double)((float)pad + baseline));
            fclose(base);
        }
        str_free(&side);
    }
    return true;
}
