// Presentation pane: slide layout, shapes, text, caret, toolbar and mouse.
// See ui_pres.h.

#include "ui_pres.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/map.h"
#include "editor_bridge.h"
#include "editor_state.h"
#include "gfx/input.h"
#include "gfx/platform.h"
#include "gfx/renderer2d.h"
#include "gfx/text.h"
#include "gfx/vecmath.h"
#include "image_doc.h"
#include "theme_recolor.h"
#include "ui_click.h"
#include "ui_globals.h"
#include "ui_office.h"
#include "ui_pdf.h"
#include "ui_text.h"

static GfxColor pres_hl(const char *group) { return ui_resolve_hl_group(sv_from_cstr(group)); }

// std::max / std::min with their operand order (the first argument wins a tie).
static float pres_maxf(float a, float b) { return (a < b) ? b : a; }
static float pres_minf(float a, float b) { return (b < a) ? b : a; }
static int pres_maxi(int a, int b) { return (a < b) ? b : a; }
static long pres_maxl(long a, long b) { return (a < b) ? b : a; }
static long pres_minl(long a, long b) { return (b < a) ? b : a; }
// std::clamp(v, lo, hi).
static float pres_clampf(float v, float lo, float hi) { return (v < lo) ? lo : (hi < v) ? hi : v; }
static int pres_clampi(int v, int lo, int hi) { return (v < lo) ? lo : (hi < v) ? hi : v; }

static const GfxColor kPresWhite = GFX_WHITE_INIT;
static const GfxColor kPresBlack = GFX_BLACK_INIT;
static const GfxColor kPresBlank = GFX_BLANK_INIT;

static GfxColor pres_rgba(unsigned char r, unsigned char g, unsigned char b, unsigned char a) {
    GfxColor c;
    c.r = r;
    c.g = g;
    c.b = b;
    c.a = a;
    return c;
}

static GfxColor pres_theme(GfxColor c) {
    if (!g_pres_themed) return c;
    // Built per call rather than cached: this maps single colours (a
    // slide's text/accent), not megapixels, so the 256-entry build is
    // already far more work than the one lookup it serves -- but sharing
    // the ramp keeps a themed slide and a themed PDF page agreeing about
    // what a given lightness looks like.
    const unsigned char rgb[3] = {c.r, c.g, c.b};
    unsigned char out[3] = {0, 0, 0};
    const ThemeRamp ramp = ui_make_themed_pdf_ramp(g_pres_theme_fg, g_pres_theme_bg);
    theme_ramp_apply(&ramp, rgb, out);
    return pres_rgba(out[0], out[1], out[2], c.a);
}

// A file's RRGGBB as drawn (not themed: the toolbar's swatches).
static GfxColor pres_raw_color(StrView rgb, GfxColor fallback) {
    if (rgb.len != 6) return fallback;
    char buf[7];
    memcpy(buf, rgb.ptr, 6);
    buf[6] = '\0';
    const long v = strtol(buf, NULL, 16);
    return pres_rgba((unsigned char)((v >> 16) & 0xFF), (unsigned char)((v >> 8) & 0xFF), (unsigned char)(v & 0xFF), 255);
}

// A slide's RRGGBB, themed when the pane is; `fallback` (for "" or not a
// colour) is returned as given -- callers theme a literal fallback
// themselves, and pass an already-themed one through untouched.
static GfxColor pres_color(const Str *rgb, GfxColor fallback) {
    if (rgb->len != 6) return fallback;
    return pres_theme(pres_raw_color(str_view(rgb), fallback));
}

static bool pres_contains(StrView s, const char *needle) { return sv_find(s, sv_from_cstr(needle), 0) != SIZE_MAX; }

// The office face a run is drawn in: its family from the font's name
// (anything we have no face for is the sans), then bold and italic.
static const GfxFont *pres_font(const PresRun *r) {
    Str f = str_from(str_view(&r->font));
    str_ascii_lower(&f);
    const StrView v = str_view(&f);
    DocFormat fmt;
    doc_format_init(&fmt);
    fmt.bold = r->bold;
    fmt.italic = r->italic;
    if (pres_contains(v, "mono") || pres_contains(v, "courier") || pres_contains(v, "consolas"))
        fmt.font_family = DOC_FONT_MONO;
    else if (pres_contains(v, "serif") && !pres_contains(v, "sans"))
        fmt.font_family = DOC_FONT_SERIF;
    else if (pres_contains(v, "times") || pres_contains(v, "georgia") || pres_contains(v, "cambria") || pres_contains(v, "garamond"))
        fmt.font_family = DOC_FONT_SERIF;
    str_free(&f);
    return ui_office_font_for(&fmt);
}

// ---- Maths layout cache --------------------------------------------------

// A maths run typeset at a size, kept between frames (the canvas and every
// thumbnail lay their slides out again each frame). Boxed: the layouts of
// one call hold pointers into it.
static StrMap g_pres_math_cache;
static bool g_pres_math_cache_ready;

static void pres_math_cache_clear(void) {
    for (size_t i = 0; i < strmap_len(&g_pres_math_cache); i++) {
        UiMathLayout *m = *(UiMathLayout **)strmap_value_at(&g_pres_math_cache, i);
        ui_math_layout_free(m);
        free(m);
    }
    strmap_clear(&g_pres_math_cache);
}

static void pres_bind_math_fonts(void) {
    ui_math_bind_fonts(&g_math_font, &g_math_serif_font, &g_math_serif_italic_font, &g_math_serif_bold_font);
}

static const UiMathLayout *pres_math_layout(const Str *tex, float size, bool display) {
    if (!g_pres_math_cache_ready) {
        strmap_init(&g_pres_math_cache, sizeof(UiMathLayout *));
        g_pres_math_cache_ready = true;
    }
    char key_size[32];
    snprintf(key_size, sizeof key_size, "%.1f|%d|", (double)size, display ? 1 : 0);
    Str key = str_from_cstr(key_size);
    str_append(&key, str_view(tex));
    UiMathLayout **slot = strmap_get(&g_pres_math_cache, str_view(&key));
    if (!slot) {
        UiMathLayout *m = malloc(sizeof *m);
        if (!m) abort();
        pres_bind_math_fonts();
        ui_math_layout_expression(str_view(tex), size, display, m);
        slot = strmap_put(&g_pres_math_cache, str_view(&key), NULL);
        *slot = m;
    }
    str_free(&key);
    return *slot;
}

// ---- Text segments -------------------------------------------------------

static bool pres_font_has(const GfxFont *f, int cp) {
    const int i = gfx_get_glyph_index(*f, cp);
    return f->glyphs != NULL && i >= 0 && i < f->glyphCount && f->glyphs[i].value == cp;
}

typedef struct PresSeg {
    const GfxFont *face;
    Str text;
} PresSeg;
typedef ARRAY(PresSeg) PresSegs;

static void pres_segs_free(PresSegs *segs) {
    for (size_t i = 0; i < segs->len; i++) str_free(&segs->items[i].text);
    array_free(segs);
}

// Text split where the run's face has no glyph (a maths symbol typed as
// text, ∈ or ℝ): those characters come from mep's maths faces instead. A
// tab reads as four spaces (the faces have no glyph for it).
static void pres_segments(const GfxFont *f, StrView text, PresSegs *out) {
    Str shown = STR_INIT;
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == '\t') str_append_cstr(&shown, "    ");
        else str_push(&shown, text.ptr[i]);
    }
    const char *s = str_cstr(&shown);
    for (size_t i = 0; i < shown.len;) {
        int n = 1;
        const int cp = gfx_get_codepoint_next(s + i, &n);
        const GfxFont *face = f;
        if (cp >= 0x80 && !pres_font_has(f, cp)) {
            if (pres_font_has(&g_math_serif_font, cp)) face = &g_math_serif_font;
            else if (pres_font_has(&g_math_font, cp)) face = &g_math_font;
        }
        if (out->len == 0 || array_last(out).face != face) {
            const PresSeg seg = {face, STR_INIT};
            array_push(out, seg);
        }
        str_append_n(&array_last(out).text, s + i, (size_t)n);
        i += (size_t)n;
    }
    str_free(&shown);
}

static float pres_measure(const GfxFont *f, StrView text, float size) {
    if (text.len == 0) return 0.0f;
    float w = 0;
    PresSegs segs = ARRAY_INIT;
    pres_segments(f, text, &segs);
    for (size_t i = 0; i < segs.len; i++) w += gfx_measure_text_ex(*segs.items[i].face, str_cstr(&segs.items[i].text), size, 0).x;
    pres_segs_free(&segs);
    return w;
}

// ---- Layout --------------------------------------------------------------

void ui_pres_layout_free(UiPresLayout *lay) {
    for (size_t i = 0; i < lay->lines.len; i++) {
        UiPresLine *l = &lay->lines.items[i];
        for (size_t j = 0; j < l->runs.len; j++) str_free(&l->runs.items[j].text);
        array_free(&l->runs);
        str_free(&l->label);
    }
    array_free(&lay->lines);
}

// Words: text up to and including the spaces after it.
typedef struct PresWord {
    size_t run;
    int off;
    Str text;
    float w;
    const UiMathLayout *math;
} PresWord;
typedef ARRAY(PresWord) PresWords;

static bool pres_is_blank(char c) { return c == ' ' || c == '\t'; }

void ui_pres_layout_text(const PresShape *sh, float k, UiPresLayout *out) {
    memset(out, 0, sizeof *out);
    if (!pres_shape_has_text(sh)) return;
    // The maths cache is trimmed here, between layouts, never while one
    // holds pointers into it.
    if (g_pres_math_cache_ready && strmap_len(&g_pres_math_cache) > 2000) pres_math_cache_clear();
    const float box_w = fabsf((float)sh->w) * k, box_h = fabsf((float)sh->h) * k;
    const float ins_x = 91440.0f * k, ins_y = 45720.0f * k;
    const float pt_px = 12700.0f * k;
    const GfxColor default_color = pres_color(&sh->text_color, pres_theme(pres_rgba(0, 0, 0, 255)));
    for (float fit = 1.0f; fit >= 0.3f; fit -= 0.08f) {
        ui_pres_layout_free(out);
        float y = 0;
        IntMap numbers;  // a numbered list's count, per level
        intmap_init(&numbers, sizeof(int));
        for (size_t pi = 0; pi < sh->paras.len; ++pi) {
            const PresPara *p = &sh->paras.items[pi];
            const bool listed = p->bullet || p->numbered;
            const float indent = 342900.0f * k * (float)(p->level + (listed ? 1 : 0));
            const float avail = pres_maxf(4.0f, box_w - 2 * ins_x - indent);
            if (!p->numbered) intmap_remove(&numbers, (uint64_t)(int64_t)p->level, NULL);
            float para_size = (float)sh->font_pt * pt_px * fit;
            PresWords words = ARRAY_INIT;
            int off = 0;
            for (size_t ri = 0; ri < p->runs.len; ++ri) {
                const PresRun *r = &p->runs.items[ri];
                const float size = (float)(r->size_pt > 0 ? r->size_pt : sh->font_pt) * pt_px * fit * (r->baseline ? 0.62f : 1.0f);
                if (ri == 0) para_size = size;
                if (pres_run_is_math(r)) {
                    // One piece, with a little air either side when inline.
                    const UiMathLayout *m = pres_math_layout(&r->tex, size, r->display);
                    const PresWord wd = {ri, off, str_from(str_view(&r->text)), m->width + (r->display ? 0.0f : size * 0.15f), m};
                    array_push(&words, wd);
                    off += (int)r->text.len;
                    continue;
                }
                const GfxFont *f = pres_font(r);
                const char *t = str_cstr(&r->text);
                const size_t tn = r->text.len;
                size_t i = 0;
                while (i < tn) {
                    size_t j = i;
                    while (j < tn && !pres_is_blank(t[j])) j++;
                    while (j < tn && pres_is_blank(t[j])) j++;
                    PresWord wd = {ri, off + (int)i, str_from(sv_make(t + i, j - i)), 0, NULL};
                    wd.w = pres_measure(f, str_view(&wd.text), size);
                    array_push(&words, wd);
                    i = j;
                }
                off += (int)r->text.len;
            }
            const float spacing = pi == 0 ? 0.0f : para_size * 0.2f;
            y += spacing;
            // Break into lines: line li is words [starts[li], starts[li + 1]).
            ARRAY(size_t) starts = ARRAY_INIT;
            array_push(&starts, (size_t)0);
            float line_w = 0;
            for (size_t wi = 0; wi < words.len; wi++) {
                const PresWord *wd = &words.items[wi];
                if (wi > array_last(&starts) && line_w + wd->w > avail) {
                    array_push(&starts, wi);
                    line_w = 0;
                }
                line_w += wd->w;
            }
            const size_t nlines = starts.len;
            for (size_t li = 0; li < nlines; ++li) {
                const size_t w0 = starts.items[li];
                const size_t w1 = li + 1 < nlines ? starts.items[li + 1] : words.len;
                const bool empty = w0 == w1;
                UiPresLine line;
                memset(&line, 0, sizeof line);
                line.para = (int)pi;
                line.max_size = empty ? para_size : 0.0f;
                line.start = empty ? (li == 0 ? 0 : off) : words.items[w0].off;
                line.end = li + 1 < nlines && starts.items[li + 1] < words.len ? words.items[starts.items[li + 1]].off : off;
                float x = 0;
                float asc = empty ? para_size * 0.9f : 0.0f, desc = empty ? para_size * 0.3f : 0.0f;
                for (size_t wi = w0; wi < w1; wi++) {
                    const PresWord *wd = &words.items[wi];
                    const PresRun *r = &p->runs.items[wd->run];
                    const float full = (float)(r->size_pt > 0 ? r->size_pt : sh->font_pt) * pt_px * fit;
                    const float size = full * (r->baseline ? 0.62f : 1.0f);
                    line.max_size = pres_maxf(line.max_size, full);
                    if (wd->math) {
                        UiPresRun lr;
                        memset(&lr, 0, sizeof lr);
                        lr.text = str_from(str_view(&wd->text));
                        lr.font = pres_font(r);
                        lr.size = size;
                        lr.color = pres_color(&r->color, default_color);
                        lr.x = x + (r->display ? 0.0f : size * 0.075f);
                        lr.w = wd->w;
                        lr.off = wd->off;
                        lr.math = wd->math;
                        asc = pres_maxf(asc, wd->math->baseline);
                        desc = pres_maxf(desc, wd->math->height - wd->math->baseline);
                        array_push(&line.runs, lr);
                        x += wd->w;
                        continue;
                    }
                    asc = pres_maxf(asc, full * 0.9f);
                    desc = pres_maxf(desc, full * 0.3f);
                    UiPresRun *back = line.runs.len ? &array_last(&line.runs) : NULL;
                    if (back && !back->math && back->off + (int)back->text.len == wd->off && back->font == pres_font(r) && back->size == size &&
                        back->baseline == r->baseline && back->color.r == pres_color(&r->color, default_color).r &&
                        back->color.g == pres_color(&r->color, default_color).g && back->color.b == pres_color(&r->color, default_color).b) {
                        str_append(&back->text, str_view(&wd->text));
                        back->w += wd->w;
                    } else {
                        UiPresRun lr;
                        memset(&lr, 0, sizeof lr);
                        lr.text = str_from(str_view(&wd->text));
                        lr.font = pres_font(r);
                        lr.size = size;
                        lr.color = pres_color(&r->color, default_color);
                        lr.underline = r->underline || r->link.len != 0;
                        lr.strike = r->strike;
                        lr.baseline = r->baseline;
                        lr.x = x;
                        lr.w = wd->w;
                        lr.off = wd->off;
                        array_push(&line.runs, lr);
                    }
                    x += wd->w;
                }
                // Trailing spaces do not count when aligning.
                float text_w = x;
                if (line.runs.len && !array_last(&line.runs).math) {
                    const UiPresRun *last = &array_last(&line.runs);
                    StrView trimmed = str_view(&last->text);
                    while (trimmed.len > 0 && pres_is_blank(trimmed.ptr[trimmed.len - 1])) trimmed.len--;
                    text_w = last->x + pres_measure(last->font, trimmed, last->size);
                }
                float dx = 0;
                if (p->align == PRES_ALIGN_CENTER) dx = (avail - text_w) / 2;
                else if (p->align == PRES_ALIGN_RIGHT) dx = avail - text_w;
                line.x = ins_x + indent + pres_maxf(0.0f, dx);
                for (size_t ri = 0; ri < line.runs.len; ri++) line.runs.items[ri].x += line.x;
                line.asc = asc;
                line.h = asc + desc;
                line.y = y;
                if (li == 0 && listed) {
                    if (p->numbered) {
                        bool added = false;
                        int *count = intmap_put(&numbers, (uint64_t)(int64_t)p->level, &added);
                        if (added) *count = 0;
                        line.label = str_printf("%d.", ++*count);
                    } else {
                        line.label = str_from_cstr(p->level % 2 ? "\xE2\x80\x93" : "\xE2\x80\xA2");  // en dash / bullet
                    }
                    line.label_size = para_size;
                    line.label_x = ins_x + indent - 342900.0f * k;
                    line.label_color = p->runs.len == 0 ? default_color : pres_color(&p->runs.items[0].color, default_color);
                }
                y += line.h;
                array_push(&out->lines, line);
            }
            array_free(&starts);
            for (size_t wi = 0; wi < words.len; wi++) str_free(&words.items[wi].text);
            array_free(&words);
        }
        intmap_free(&numbers);
        const float total = y + 2 * ins_y;
        if (!sh->autofit || total <= box_h || fit - 0.08f < 0.3f) {
            float dy = ins_y;
            if (sh->valign == PRES_VALIGN_MIDDLE) dy = (box_h - y) / 2;
            else if (sh->valign == PRES_VALIGN_BOTTOM) dy = box_h - ins_y - y;
            for (size_t li = 0; li < out->lines.len; li++) out->lines.items[li].y += dy;
            break;
        }
    }
}

// ---- Picture textures ----------------------------------------------------

// A picture's texture, decoded once per image (keyed by the model's shared
// bytes, so undo's copies share it) and dropped once no deck holds the
// bytes any more. Themed pictures are a texture of their own, remade when
// the theme is. The cache holds a reference to the bytes; an entry whose
// blob nobody else references any more (refs == 1) is swept. Keyed by the
// blob's address with the themed flag in its low bit (blobs are malloc'd,
// so that bit is always clear).
typedef struct PresTexture {
    PresBlob *owner;
    GfxTexture2D tex;
    bool ok;
    int theme_epoch;
} PresTexture;
static IntMap g_pres_textures;
static bool g_pres_textures_ready;

static uint64_t pres_texture_key(const PresBlob *b, bool themed) { return (uint64_t)(uintptr_t)b | (themed ? 1u : 0u); }

static void pres_textures_init(void) {
    if (g_pres_textures_ready) return;
    intmap_init(&g_pres_textures, sizeof(PresTexture));
    g_pres_textures_ready = true;
}

static const GfxTexture2D *pres_image_texture(PresBlob *bytes) {
    if (!bytes) return NULL;
    pres_textures_init();
    const uint64_t key = pres_texture_key(bytes, g_pres_themed);
    const int epoch = g_pres_themed ? g_ui_editor->theme_epoch_ : -1;
    PresTexture *it = intmap_get(&g_pres_textures, key);
    if (it) {
        if (it->theme_epoch == epoch) return it->ok ? &it->tex : NULL;
        if (it->ok) gfx_unload_texture(it->tex);
        pres_blob_unref(it->owner);
        intmap_remove(&g_pres_textures, key, NULL);
    }
    PresTexture *e = intmap_put(&g_pres_textures, key, NULL);
    memset(e, 0, sizeof *e);
    e->owner = pres_blob_ref(bytes);
    e->theme_epoch = epoch;
    ImageData doc;
    image_data_init(&doc);
    e->ok = image_data_load(&doc, (const unsigned char *)(bytes->bytes.ptr ? bytes->bytes.ptr : ""), bytes->bytes.len);
    if (!e->ok) {
        image_data_free(&doc);
        return NULL;
    }
    unsigned char *themed = NULL;
    if (g_pres_themed) {
        const size_t n = (size_t)doc.width * (size_t)doc.height;
        themed = malloc(n > 0 ? n * 4 : 1);
        if (!themed) abort();
        memcpy(themed, doc.pixels, n * 4);
        // Every pixel through the slide's theme ramp (pres_theme's mapping;
        // the ramp depends only on the two theme colours, so it is built once).
        const ThemeRamp ramp = ui_make_themed_pdf_ramp(g_pres_theme_fg, g_pres_theme_bg);
        for (size_t i = 0; i < n; ++i) {
            unsigned char *px = &themed[i * 4];
            const unsigned char rgb[3] = {px[0], px[1], px[2]};
            theme_ramp_apply(&ramp, rgb, px);
        }
    }
    GfxImage img;
    memset(&img, 0, sizeof img);
    img.data = g_pres_themed ? themed : doc.pixels;
    img.width = doc.width;
    img.height = doc.height;
    img.mipmaps = 1;
    img.format = GFX_PIXEL_FORMAT_R8G8B8A8;
    e->tex = gfx_load_texture_from_image(img);
    gfx_set_texture_filter(e->tex, GFX_TEXTURE_FILTER_BILINEAR);
    free(themed);
    image_data_free(&doc);
    return &e->tex;
}

static void pres_sweep_textures(void) {
    pres_textures_init();
    ARRAY(uint64_t) gone = ARRAY_INIT;
    for (size_t i = 0; i < intmap_len(&g_pres_textures); i++) {
        PresTexture *t = intmap_value_at(&g_pres_textures, i);
        if (t->owner->refs == 1) {
            if (t->ok) gfx_unload_texture(t->tex);
            pres_blob_unref(t->owner);
            array_push(&gone, intmap_key_at(&g_pres_textures, i));
        }
    }
    for (size_t i = 0; i < gone.len; i++) intmap_remove(&g_pres_textures, gone.items[i], NULL);
    array_free(&gone);
}

// ---- Drawing -------------------------------------------------------------

static void pres_draw_ellipse(float cx, float cy, float rx, float ry, GfxColor c) {
    enum { kSegs = 48 };
    GfxVector2 pts[kSegs + 2];
    pts[0] = (GfxVector2){cx, cy};
    for (int i = 0; i <= kSegs; ++i) {
        // Clockwise on screen (y down), as the triangle fan wants.
        const float a = -2.0f * 3.14159265f * (float)i / (int)kSegs;
        pts[i + 1] = (GfxVector2){cx + rx * cosf(a), cy + ry * sinf(a)};
    }
    gfx_draw_triangle_fan(pts, kSegs + 2, c);
}

static void pres_draw_math(float x, float y, const UiMathLayout *m, GfxColor color) {
    pres_bind_math_fonts();
    ui_math_draw(x, y, m, color);
}

// One shape at (ox, oy) + its position * k.
static void pres_draw_shape(const PresShape *sh, float ox, float oy, float k, const UiPresLayout *lay) {
    const float x0 = ox + (float)pres_minl(sh->x, sh->x + sh->w) * k, y0 = oy + (float)pres_minl(sh->y, sh->y + sh->h) * k;
    const float w = fabsf((float)sh->w) * k, h = fabsf((float)sh->h) * k;
    const GfxRectangle r = {x0, y0, w, h};
    const float line_px = pres_maxf(1.0f, (float)sh->line_pt * 12700.0f * k);
    const bool fill = sh->fill.len != 0, stroke = sh->line.len != 0 && sh->line_pt > 0;
    const GfxColor fc = pres_color(&sh->fill, kPresBlank), lc = pres_color(&sh->line, kPresBlank);
    switch (sh->kind) {
        case PRES_SHAPE_IMAGE: {
            const GfxTexture2D *t = pres_image_texture(sh->image);
            if (t) {
                gfx_draw_texture_pro(*t, (GfxRectangle){0, 0, (float)t->width, (float)t->height}, r, (GfxVector2){0, 0}, 0.0f, kPresWhite);
            } else {
                // A format mep cannot draw (EMF/WMF, PowerPoint's own
                // metafiles): a labelled box. The picture itself is kept,
                // and saved as it came.
                gfx_draw_rectangle_rec(r, pres_theme(pres_rgba(225, 228, 232, 255)));
                gfx_draw_rectangle_lines_ex(r, 1.0f, pres_theme(pres_rgba(150, 155, 160, 255)));
                Str label = sh->image_ext.len == 0 ? str_from_cstr("picture") : str_from(str_view(&sh->image_ext));
                if (sh->image_ext.len != 0) str_append_cstr(&label, " picture");
                const float ls = pres_minf(h * 0.3f, 14.0f);
                if (ls >= 6.0f) {
                    const float lw = gfx_measure_text_ex(g_office_font_regular, str_cstr(&label), ls, 0).x;
                    if (lw < w - 4)
                        gfx_draw_text_ex(g_office_font_regular, str_cstr(&label), (GfxVector2){x0 + (w - lw) / 2, y0 + (h - ls) / 2}, ls, 0,
                                         pres_theme(pres_rgba(110, 115, 120, 255)));
                }
                str_free(&label);
            }
            return;
        }
        case PRES_SHAPE_LINE: {
            const GfxVector2 a = {ox + (float)sh->x * k, oy + (float)sh->y * k};
            const GfxVector2 b = {ox + (float)(sh->x + sh->w) * k, oy + (float)(sh->y + sh->h) * k};
            gfx_draw_line_ex(a, b, line_px, stroke ? lc : pres_theme(pres_rgba(31, 35, 40, 255)));
            return;
        }
        case PRES_SHAPE_ELLIPSE:
            if (fill) pres_draw_ellipse(x0 + w / 2, y0 + h / 2, w / 2, h / 2, fc);
            if (stroke)
                for (float t = 0; t < line_px; t += 1.0f) gfx_draw_ellipse_lines((int)(x0 + w / 2), (int)(y0 + h / 2), w / 2 - t, h / 2 - t, lc);
            break;
        case PRES_SHAPE_ROUND_RECT: {
            const float rr = pres_minf(1.0f, 0.33f);
            if (fill) gfx_draw_rectangle_rounded(r, rr, 8, fc);
            if (stroke) gfx_draw_rectangle_rounded_lines_ex(r, rr, 8, line_px, lc);
            break;
        }
        default:
            if (fill) gfx_draw_rectangle_rec(r, fc);
            if (stroke) gfx_draw_rectangle_lines_ex(r, line_px, lc);
            break;
    }
    // Text, clipped to nothing (a box's text may run past its bottom, as
    // in the programs that made it).
    for (size_t li = 0; li < lay->lines.len; li++) {
        const UiPresLine *l = &lay->lines.items[li];
        const float base = y0 + l->y;
        if (l->label.len != 0)
            gfx_draw_text_ex(g_office_font_regular, str_cstr(&l->label), (GfxVector2){x0 + l->label_x, base + l->asc - l->label_size * 0.9f},
                             l->label_size, 0, l->label_color);
        for (size_t ri = 0; ri < l->runs.len; ri++) {
            const UiPresRun *run = &l->runs.items[ri];
            if (run->math && run->size >= 2.5f) {
                pres_draw_math(x0 + run->x, base + l->asc - run->math->baseline, run->math, run->color);
                continue;
            }
            if (run->size < 2.5f) {
                // Too small to read (a thumbnail): a bar where the words are.
                gfx_draw_rectangle((int)(x0 + run->x), (int)(base + l->max_size * 0.3f), (int)pres_maxf(1.0f, run->w * 0.95f),
                                   pres_maxi(1, (int)(l->max_size * 0.5f)), gfx_fade(run->color, 0.5f));
                continue;
            }
            const float ry =
                base + l->asc - run->size * 0.9f - (run->baseline > 0 ? l->max_size * 0.32f : run->baseline < 0 ? -l->max_size * 0.08f : 0.0f);
            float sx = x0 + run->x;
            PresSegs segs = ARRAY_INIT;
            pres_segments(run->font, str_view(&run->text), &segs);
            for (size_t si = 0; si < segs.len; si++) {
                const PresSeg *seg = &segs.items[si];
                gfx_draw_text_ex(*seg->face, str_cstr(&seg->text), (GfxVector2){sx, ry}, run->size, 0, run->color);
                sx += gfx_measure_text_ex(*seg->face, str_cstr(&seg->text), run->size, 0).x;
            }
            pres_segs_free(&segs);
            if (run->underline)
                gfx_draw_rectangle((int)(x0 + run->x), (int)(ry + run->size * 0.95f), (int)run->w, pres_maxi(1, (int)(run->size / 16)), run->color);
            if (run->strike)
                gfx_draw_rectangle((int)(x0 + run->x), (int)(ry + run->size * 0.55f), (int)run->w, pres_maxi(1, (int)(run->size / 16)), run->color);
        }
    }
}

static void pres_draw_slide(const PresDeck *doc, const PresSlide *s, float x, float y, float k) {
    const GfxRectangle page = {x, y, (float)doc->width * k, (float)doc->height * k};
    gfx_draw_rectangle_rec(page, pres_color(&s->background, pres_theme(kPresWhite)));
    gfx_begin_scissor_mode((int)page.x, (int)page.y, (int)page.width + 1, (int)page.height + 1);
    for (size_t i = 0; i < s->shapes.len; i++) {
        UiPresLayout lay;
        ui_pres_layout_text(&s->shapes.items[i], k, &lay);
        pres_draw_shape(&s->shapes.items[i], x, y, k, &lay);
        ui_pres_layout_free(&lay);
    }
    gfx_end_scissor_mode();
}

// The caret's position in a laid-out shape: its top and height, relative
// to the shape.
static bool pres_caret_rect(const UiPresLayout *lay, const PresShape *sh, int para, int off, float *cx, float *cy, float *ch) {
    const UiPresLine *best = NULL;
    for (size_t i = 0; i < lay->lines.len; i++) {
        const UiPresLine *l = &lay->lines.items[i];
        if (l->para == para && off >= l->start) best = l;
    }
    if (!best) return false;
    float x = best->x;
    for (size_t i = 0; i < best->runs.len; i++) {
        const UiPresRun *r = &best->runs.items[i];
        const int len = (int)r->text.len;
        if (off <= r->off) break;
        if (off >= r->off + len || r->math) {
            x = r->x + r->w;
            continue;
        }
        x = r->x + pres_measure(r->font, sv_make(str_cstr(&r->text), (size_t)(off - r->off)), r->size);
        break;
    }
    if (best->runs.len == 0) {
        const PresPara *p = &sh->paras.items[para];
        if (p->align == PRES_ALIGN_CENTER) x = best->x;
    }
    *cx = x;
    *cy = best->y;
    *ch = best->h;
    return true;
}

// The paragraph and byte offset nearest a point inside a laid-out shape.
static void pres_caret_from_point(const UiPresLayout *lay, float px, float py, int *para, int *off) {
    const UiPresLine *line = NULL;
    size_t line_index = 0;
    for (size_t i = 0; i < lay->lines.len; i++) {
        line = &lay->lines.items[i];
        line_index = i;
        if (py < line->y + line->h) break;
    }
    if (!line) {
        *para = 0;
        *off = 0;
        return;
    }
    *para = line->para;
    *off = line->start;
    for (size_t ri = 0; ri < line->runs.len; ri++) {
        const UiPresRun *r = &line->runs.items[ri];
        if (px >= r->x + r->w) {
            *off = r->off + (int)r->text.len;
            continue;
        }
        if (r->math) {
            // An equation is one character: before it or after it.
            *off = px < r->x + r->w / 2 ? r->off : r->off + (int)r->text.len;
            return;
        }
        // Within this run: the nearest character boundary.
        int best = r->off;
        float best_d = 1e9f;
        const char *t = str_cstr(&r->text);
        for (size_t i = 0; i <= r->text.len; ++i) {
            if (i < r->text.len && ((unsigned char)t[i] & 0xC0) == 0x80) continue;
            const float cx = r->x + pres_measure(r->font, sv_make(t, i), r->size);
            const float d = fabsf(cx - px);
            if (d < best_d) {
                best_d = d;
                best = r->off + (int)i;
            }
        }
        *off = best;
        return;
    }
    // Past the end: not after the line's trailing space when it wraps.
    if (*off > line->start && *off == line->end && line_index + 1 < lay->lines.len && lay->lines.items[line_index + 1].para == line->para)
        --*off;
}

// The eight resize handles of a box (0..7 clockwise from the top-left
// corner), or a line's two ends (0 and 4). Returns how many.
typedef struct PresHandle {
    int id;
    GfxVector2 at;
} PresHandle;

static int pres_handles(const PresShape *sh, float ox, float oy, float k, PresHandle out[8]) {
    const float x0 = ox + (float)sh->x * k, y0 = oy + (float)sh->y * k;
    const float x1 = ox + (float)(sh->x + sh->w) * k, y1 = oy + (float)(sh->y + sh->h) * k;
    if (sh->kind == PRES_SHAPE_LINE) {
        out[0] = (PresHandle){0, {x0, y0}};
        out[1] = (PresHandle){4, {x1, y1}};
        return 2;
    }
    const float xm = (x0 + x1) / 2, ym = (y0 + y1) / 2;
    const GfxVector2 pts[8] = {{x0, y0}, {xm, y0}, {x1, y0}, {x1, ym}, {x1, y1}, {xm, y1}, {x0, y1}, {x0, ym}};
    for (int i = 0; i < 8; ++i) out[i] = (PresHandle){i, pts[i]};
    return 8;
}

// ---- Toolbar actions -----------------------------------------------------

typedef enum PresAct {
    PRES_ACT_ADD_SLIDE,
    PRES_ACT_ADD_SHAPE,  // arg: PresShapeKind
    PRES_ACT_IMAGE,
    PRES_ACT_MATH,
    PRES_ACT_STYLE,  // arg: 'b', 'i', 'u'
    PRES_ACT_SMALLER,
    PRES_ACT_LARGER,
    PRES_ACT_ALIGN,  // arg: PresAlign
    PRES_ACT_BULLETS,
    PRES_ACT_PALETTE,  // arg: 1..4
    PRES_ACT_UNDO,
    PRES_ACT_REDO,
    PRES_ACT_THEME,
    PRES_ACT_PRESENT,
    PRES_ACT_SWATCH,  // arg: palette row (1..4), hex: the swatch
    PRES_ACT_GOTO,    // arg: slide index
} PresAct;

typedef struct PresActCtx {
    int pane_id, buffer_id;
    PresAct act;
    int arg;
    const char *hex;  // a static swatch string, for PRES_ACT_SWATCH
} PresActCtx;

static void pres_run_act(void *ctx) {
    const PresActCtx *c = ctx;
    EditorState *ed = g_ui_editor;
    editor_pane_focus(ed, c->pane_id);
    PresSession *s = editor_pres_find(ed, c->buffer_id);
    if (!s) return;
    switch (c->act) {
        case PRES_ACT_ADD_SLIDE: editor_pres_add_slide(ed, s, false); break;
        case PRES_ACT_ADD_SHAPE: editor_pres_add_shape(ed, s, (PresShapeKind)c->arg); break;
        case PRES_ACT_IMAGE: editor_pres_host_begin_command(ed, "PresImage "); break;
        case PRES_ACT_MATH: {
            const PresShape *sh = editor_pres_selected_shape(s);
            if (sh && pres_is_equation_shape(sh)) {
                editor_pres_edit_equation(ed, s);
            } else {
                s->math_from_typing = ed->mode_ == EDITOR_MODE_PRES_INSERT;
                editor_pres_host_begin_command(ed, "PresMath ");
            }
            break;
        }
        case PRES_ACT_STYLE: editor_pres_toggle_style(ed, s, (char)c->arg); break;
        case PRES_ACT_SMALLER: editor_pres_step_font_size(ed, s, 1 / 1.1); break;
        case PRES_ACT_LARGER: editor_pres_step_font_size(ed, s, 1.1); break;
        case PRES_ACT_ALIGN: editor_pres_set_align(ed, s, (PresAlign)c->arg); break;
        case PRES_ACT_BULLETS: editor_pres_toggle_bullets(ed, s); break;
        case PRES_ACT_PALETTE: s->palette = s->palette == c->arg ? 0 : c->arg; break;
        case PRES_ACT_UNDO: editor_pres_undo(ed, s); break;
        case PRES_ACT_REDO: editor_pres_redo(ed, s); break;
        case PRES_ACT_THEME: s->theme_colors = !s->theme_colors; break;
        case PRES_ACT_PRESENT: editor_pres_toggle_presenting(ed, s); break;
        case PRES_ACT_SWATCH:
            if (c->arg == 4) editor_pres_set_background(ed, s, strcmp(c->hex, "FFFFFF") == 0 ? sv_from_cstr("") : sv_from_cstr(c->hex));
            else editor_pres_set_color(ed, s, c->arg, sv_from_cstr(c->hex));
            break;
        case PRES_ACT_GOTO: editor_pres_goto_slide(ed, s, c->arg); break;
    }
}

static void pres_register_act(GfxRectangle r, int pane_id, int buffer_id, PresAct act, int arg, const char *hex) {
    const PresActCtx ctx = {pane_id, buffer_id, act, arg, hex};
    ui_click_register_on_top(r, ui_action_with_data(pres_run_act, &ctx, sizeof ctx));
}

typedef struct PresToolbar {
    float x, y, w, bar_h, fs, bx;
    GfxVector2 mouse;
    bool mouse_in_pane;
    GfxColor accent, fg, muted;
    int pane_id, buffer_id;
} PresToolbar;

static void pres_button(PresToolbar *tb, const char *label, const char *tip, bool on, PresAct act, int arg) {
    const float bw = ui_measure_text(sv_from_cstr(label), tb->fs) + 14;
    const GfxRectangle r = {tb->bx, tb->y + 4, bw, tb->bar_h - 8};
    if (tb->bx + bw > tb->x + tb->w - 4) return;
    const GfxVector2 mouse = tb->mouse;
    const bool hover = tb->mouse_in_pane && mouse.x >= r.x && mouse.x < r.x + r.width && mouse.y >= r.y && mouse.y < r.y + r.height;
    if (on || hover) gfx_draw_rectangle_rounded(r, 0.3f, 6, gfx_fade(tb->accent, on ? 0.35f : 0.18f));
    ui_draw_text(sv_from_cstr(label), (GfxVector2){r.x + 7, r.y + (r.height - tb->fs) / 2}, tb->fs, tb->fg, false);
    if (hover && tip[0] != '\0') {
        str_set(&g_pane_control_tooltip_text, sv_from_cstr(tip));
        g_pane_control_tooltip_anchor = (GfxRectangle){r.x, r.y, r.width, (float)ui_line_height()};
    }
    pres_register_act(r, tb->pane_id, tb->buffer_id, act, arg, NULL);
    tb->bx += bw + 3;
}

static void pres_gap(PresToolbar *tb) {
    gfx_draw_rectangle((int)(tb->bx + 3), (int)(tb->y + 8), 1, (int)(tb->bar_h - 16), gfx_fade(tb->muted, 0.6f));
    tb->bx += 9;
}

// A Font Awesome glyph from the icon font (ui_draw_text routes the PUA), then `rest`.
static const char *pres_icon(char buf[32], int cp, const char *rest) {
    char enc[4];
    const size_t n = utf8_encode((uint32_t)cp, enc);
    memcpy(buf, enc, n);
    buf[n] = '\0';
    strncat(buf, rest, 31 - n);
    return buf;
}

static void pres_draw_toolbar(PresToolbar *tb, PresSession *sess, const PresShape *sel) {
    char ib[32];
    pres_button(tb, pres_icon(ib, 0xf067, " Slide"), "New slide after this one (n)", false, PRES_ACT_ADD_SLIDE, 0);
    pres_button(tb, pres_icon(ib, 0xf246, ""), "Text box (t)", false, PRES_ACT_ADD_SHAPE, PRES_SHAPE_TEXT);
    pres_button(tb, pres_icon(ib, 0xf0c8, ""), "Rectangle (r)", false, PRES_ACT_ADD_SHAPE, PRES_SHAPE_RECT);
    pres_button(tb, pres_icon(ib, 0xf111, ""), "Ellipse (o)", false, PRES_ACT_ADD_SHAPE, PRES_SHAPE_ELLIPSE);
    pres_button(tb, pres_icon(ib, 0xf068, ""), "Line (L)", false, PRES_ACT_ADD_SHAPE, PRES_SHAPE_LINE);
    pres_button(tb, pres_icon(ib, 0xf03e, ""), "Insert a picture (:PresImage path)", false, PRES_ACT_IMAGE, 0);
    pres_button(tb, "\xE2\x88\x91", "Maths: an equation, or inline maths while typing (:PresMath tex)", false, PRES_ACT_MATH, 0);
    pres_gap(tb);
    const bool has_text = sel && pres_shape_has_text(sel);
    bool all_b = has_text, all_i = all_b, all_u = all_b, any_run = false;
    if (has_text)
        for (size_t pi = 0; pi < sel->paras.len; pi++)
            for (size_t ri = 0; ri < sel->paras.items[pi].runs.len; ri++) {
                const PresRun *r = &sel->paras.items[pi].runs.items[ri];
                all_b = all_b && r->bold;
                all_i = all_i && r->italic;
                all_u = all_u && r->underline;
                any_run = any_run || r->text.len != 0;
            }
    all_b = all_b && any_run;
    all_i = all_i && any_run;
    all_u = all_u && any_run;
    pres_button(tb, pres_icon(ib, 0xf032, ""), "Bold (Ctrl-B)", all_b, PRES_ACT_STYLE, 'b');
    pres_button(tb, pres_icon(ib, 0xf033, ""), "Italic (Ctrl-I)", all_i, PRES_ACT_STYLE, 'i');
    pres_button(tb, pres_icon(ib, 0xf0cd, ""), "Underline (Ctrl-U)", all_u, PRES_ACT_STYLE, 'u');
    pres_button(tb, "A-", "Smaller text (-)", false, PRES_ACT_SMALLER, 0);
    pres_button(tb, "A+", "Larger text (+)", false, PRES_ACT_LARGER, 0);
    pres_gap(tb);
    pres_button(tb, pres_icon(ib, 0xf036, ""), "Align left", false, PRES_ACT_ALIGN, PRES_ALIGN_LEFT);
    pres_button(tb, pres_icon(ib, 0xf037, ""), "Centre", false, PRES_ACT_ALIGN, PRES_ALIGN_CENTER);
    pres_button(tb, pres_icon(ib, 0xf038, ""), "Align right", false, PRES_ACT_ALIGN, PRES_ALIGN_RIGHT);
    pres_button(tb, pres_icon(ib, 0xf0ca, ""), "Bullets on/off (b)", false, PRES_ACT_BULLETS, 0);
    pres_gap(tb);
    pres_button(tb, pres_icon(ib, 0xf043, ""), "Fill colour", sess->palette == 1, PRES_ACT_PALETTE, 1);
    pres_button(tb, pres_icon(ib, 0xf031, ""), "Text colour", sess->palette == 2, PRES_ACT_PALETTE, 2);
    pres_button(tb, pres_icon(ib, 0xf096, ""), "Outline colour", sess->palette == 3, PRES_ACT_PALETTE, 3);
    pres_button(tb, pres_icon(ib, 0xf108, ""), "Slide background", sess->palette == 4, PRES_ACT_PALETTE, 4);
    pres_gap(tb);
    pres_button(tb, pres_icon(ib, 0xf0e2, ""), "Undo (u)", false, PRES_ACT_UNDO, 0);
    pres_button(tb, pres_icon(ib, 0xf01e, ""), "Redo (Ctrl-Y)", false, PRES_ACT_REDO, 0);
    pres_button(tb, pres_icon(ib, 0xf042, ""), "Theme colours: the slides in the editor's colours (Ctrl-R)", sess->theme_colors, PRES_ACT_THEME, 0);
    pres_button(tb, pres_icon(ib, 0xf04b, " Present"), "Present (P; Esc ends)", false, PRES_ACT_PRESENT, 0);
    // The colour row.
    if (sess->palette != 0) {
        static const char *const kSwatches[] = {"",       "FFFFFF", "000000", "1F2328", "59636E", "D0D7DE", "F6F8FA", "C62828", "E5A50A",
                                                "2F7D32", "0B7285", "6B8AFD", "3F5FD6", "8250DF", "C678DD", "F9E2AF", "FDDDE6", "DDF4E4"};
        const float fs = tb->fs, bar_h = tb->bar_h, y = tb->y;
        float sx = tb->x + 10;
        const float sw = bar_h - 14;
        const int which = sess->palette;
        const char *what = which == 1 ? "Fill:" : which == 2 ? "Text:" : which == 3 ? "Outline:" : "Background:";
        ui_draw_text(sv_from_cstr(what), (GfxVector2){sx, y + bar_h + (bar_h - fs) / 2}, fs, tb->muted, false);
        sx += ui_measure_text(sv_from_cstr(what), fs) + 10;
        for (size_t i = 0; i < sizeof kSwatches / sizeof kSwatches[0]; i++) {
            const char *hex = kSwatches[i];
            const GfxRectangle r = {sx, y + bar_h + 7, sw, sw};
            if (hex[0] == '\0') {
                gfx_draw_rectangle_lines_ex(r, 1.0f, tb->muted);
                gfx_draw_line_ex((GfxVector2){r.x + 2, r.y + r.height - 2}, (GfxVector2){r.x + r.width - 2, r.y + 2}, 1.5f, pres_hl("Red"));
            } else {
                gfx_draw_rectangle_rec(r, pres_raw_color(sv_from_cstr(hex), kPresWhite));
                gfx_draw_rectangle_lines_ex(r, 1.0f, gfx_fade(tb->muted, 0.7f));
            }
            pres_register_act(r, tb->pane_id, tb->buffer_id, PRES_ACT_SWATCH, which, hex);
            sx += sw + 5;
        }
    }
}

// ---- The canvas mouse ----------------------------------------------------

static void pres_shape_assign(PresShape *dst, const PresShape *src) {
    if (dst == src) return;
    pres_shape_free(dst);
    pres_shape_copy(dst, src);
}

static void pres_canvas_mouse(PresSession *sess, const PresShape *sel, bool typing, bool over_canvas, bool is_active, int pane_id,
                              GfxVector2 mouse, float sx, float sy, float k) {
    EditorState *ed = g_ui_editor;
    const PresDeck *doc = &sess->doc;
    const double ex = (double)((mouse.x - sx) / k), ey = (double)((mouse.y - sy) / k);
    PresHandle hds[8];
    if (over_canvas && gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) {
        if (!is_active) editor_pane_focus(ed, pane_id);
        // A handle of the selection first (they sit on its edge).
        int handle = -1;
        if (sel && !typing) {
            const int n = pres_handles(sel, sx, sy, k, hds);
            for (int i = 0; i < n; i++)
                if (fabsf(mouse.x - hds[i].at.x) <= 6 && fabsf(mouse.y - hds[i].at.y) <= 6) handle = hds[i].id;
        }
        if (handle >= 0) {
            sess->drag = EDITOR_PRES_DRAG_RESIZE;
            sess->drag_handle = handle;
        } else {
            const int hit = editor_pres_shape_at(sess, ex, ey);
            const double now = gfx_get_time();
            const bool dbl = hit >= 0 && hit == g_pres_last_click_shape && now - g_pres_last_click_time < UI_DOUBLE_CLICK_THRESHOLD_SEC;
            g_pres_last_click_time = now;
            g_pres_last_click_shape = hit;
            if (hit >= 0 && (dbl || (typing && hit == sess->selected))) {
                // Type into it, the caret at the clicked character.
                editor_pres_select(ed, sess, hit);
                PresShape *target = &editor_pres_current_slide(sess)->shapes.items[hit];
                if (pres_is_equation_shape(target)) {
                    editor_pres_edit_equation(ed, sess);
                } else if (pres_shape_has_text(target)) {
                    UiPresLayout lay;
                    ui_pres_layout_text(target, k, &lay);
                    int para = 0, off = 0;
                    pres_caret_from_point(&lay, mouse.x - (sx + (float)pres_minl(target->x, target->x + target->w) * k),
                                          mouse.y - (sy + (float)pres_minl(target->y, target->y + target->h) * k), &para, &off);
                    ui_pres_layout_free(&lay);
                    if (ed->mode_ == EDITOR_MODE_PRES_INSERT) {
                        sess->caret_para = para;
                        sess->caret_off = off;
                    } else {
                        editor_pres_begin_text(ed, sess, para, off);
                    }
                }
                sess->drag = EDITOR_PRES_DRAG_NONE;
            } else {
                editor_pres_select(ed, sess, hit);
                sess->drag = hit >= 0 ? EDITOR_PRES_DRAG_MOVE : EDITOR_PRES_DRAG_NONE;
            }
        }
        if (sess->drag != EDITOR_PRES_DRAG_NONE) {
            const PresShape *s = editor_pres_selected_shape(sess);
            if (s) pres_shape_assign(&sess->drag_orig, s);
            sess->drag_start_x = mouse.x;
            sess->drag_start_y = mouse.y;
            sess->drag_moved = false;
        }
    }
    if (sess->drag != EDITOR_PRES_DRAG_NONE && gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) {
        const float mdx = mouse.x - sess->drag_start_x, mdy = mouse.y - sess->drag_start_y;
        if (!sess->drag_moved && fabsf(mdx) + fabsf(mdy) >= 3) {
            editor_pres_push_undo(sess);
            sess->drag_moved = true;
        }
        PresShape *s = editor_pres_selected_shape(sess);
        if (sess->drag_moved && s) {
            const long dx = lroundf(mdx / k), dy = lroundf(mdy / k);
            pres_shape_assign(s, &sess->drag_orig);
            if (sess->drag == EDITOR_PRES_DRAG_MOVE) {
                s->x += dx;
                s->y += dy;
            } else {
                const long min_size = doc->width / 100;
                const int hd = sess->drag_handle;
                const bool line = s->kind == PRES_SHAPE_LINE;
                // Which edges this handle drags.
                const bool left = !line && (hd == 0 || hd == 6 || hd == 7), right = !line && (hd == 2 || hd == 3 || hd == 4);
                const bool top_e = !line && (hd == 0 || hd == 1 || hd == 2), bottom = !line && (hd == 4 || hd == 5 || hd == 6);
                if (line) {
                    if (hd == 0) {
                        s->x += dx;
                        s->y += dy;
                        s->w -= dx;
                        s->h -= dy;
                    } else {
                        s->w += dx;
                        s->h += dy;
                    }
                } else {
                    if (left) {
                        const long nw = pres_maxl(min_size, s->w - dx);
                        s->x += s->w - nw;
                        s->w = nw;
                    }
                    if (right) s->w = pres_maxl(min_size, s->w + dx);
                    if (top_e) {
                        const long nh = pres_maxl(min_size, s->h - dy);
                        s->y += s->h - nh;
                        s->h = nh;
                    }
                    if (bottom) s->h = pres_maxl(min_size, s->h + dy);
                    // A picture keeps its shape from a corner.
                    if (s->kind == PRES_SHAPE_IMAGE && (hd % 2) == 0 && sess->drag_orig.h != 0) {
                        const double aspect = (double)sess->drag_orig.w / (double)sess->drag_orig.h;
                        const long nh = lround((double)s->w / aspect);
                        if (top_e) s->y += s->h - nh;
                        s->h = nh;
                    }
                }
            }
            editor_pres_mark_modified(ed, sess);
        }
    }
    if (sess->drag != EDITOR_PRES_DRAG_NONE && !gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) sess->drag = EDITOR_PRES_DRAG_NONE;
    // The pointer says what a press would do.
    if (over_canvas && sel && !typing && sess->drag == EDITOR_PRES_DRAG_NONE) {
        const int n = pres_handles(sel, sx, sy, k, hds);
        for (int i = 0; i < n; i++)
            if (fabsf(mouse.x - hds[i].at.x) <= 6 && fabsf(mouse.y - hds[i].at.y) <= 6)
                gfx_set_mouse_cursor(hds[i].id == 3 || hds[i].id == 7   ? GFX_MOUSE_CURSOR_RESIZE_EW
                                     : hds[i].id == 1 || hds[i].id == 5 ? GFX_MOUSE_CURSOR_RESIZE_NS
                                                                        : GFX_MOUSE_CURSOR_POINTING_HAND);
    }
}

// ---- The pane ------------------------------------------------------------

void ui_pres_draw_pane(int pane_id, int buffer_id, PresSession *sess, float x, float y, float w, float h, bool is_active) {
    EditorState *ed = g_ui_editor;
    pres_sweep_textures();
    g_pres_themed = sess->theme_colors;
    g_pres_theme_fg = pres_hl("Normal");
    g_pres_theme_bg = pres_hl("NormalBg");
    PresDeck *doc = &sess->doc;
    if (doc->slides.len == 0) {
        PresSlide blank;
        pres_slide_init(&blank);
        array_push(&doc->slides, blank);
    }
    sess->slide = pres_clampi(sess->slide, 0, (int)doc->slides.len - 1);
    const PresSlide *slide = &doc->slides.items[sess->slide];
    const GfxVector2 mouse = gfx_get_mouse_position();
    const bool mouse_in_pane = mouse.x >= x && mouse.x < x + w && mouse.y >= y && mouse.y < y + h;
    const EditorMode mode = ed->mode_;
    // Mouse input is this pane's when it is focused in one of its own
    // modes (not with the command line or a popup open), or when it is
    // clicked while another pane has focus.
    const bool mouse_ok = mouse_in_pane && (is_active ? (mode == EDITOR_MODE_PRES_NORMAL || mode == EDITOR_MODE_PRES_INSERT) : true);

    if (sess->presenting) {
        gfx_draw_rectangle((int)x, (int)y, (int)w, (int)h, kPresBlack);
        const float k = pres_minf(w / (float)doc->width, h / (float)doc->height);
        const float sx = x + (w - (float)doc->width * k) / 2, sy = y + (h - (float)doc->height * k) / 2;
        pres_draw_slide(doc, slide, sx, sy, k);
        if (mouse_ok && gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) {
            if (!is_active) editor_pane_focus(ed, pane_id);
            editor_pres_goto_slide(ed, sess, sess->slide + 1);
        }
        return;
    }

    const float fs = ui_menu_font_size();
    const GfxColor bar_bg = pres_hl("MenuBar"), fg = pres_hl("Normal"), muted = pres_hl("Comment");
    const GfxColor accent = pres_hl("Accent");

    // --- Toolbar -----------------------------------------------------------------
    const float bar_h = roundf(fs * 2.0f);
    const float row_h = sess->palette != 0 ? bar_h : 0.0f;
    gfx_draw_rectangle((int)x, (int)y, (int)w, (int)(bar_h + row_h), bar_bg);
    g_pres_toolbar_rect = (GfxRectangle){x, y, w, bar_h + row_h};
    const PresShape *sel = editor_pres_selected_shape(sess);
    PresToolbar tb = {x, y, w, bar_h, fs, x + 6, mouse, mouse_in_pane, accent, fg, muted, pane_id, buffer_id};
    pres_draw_toolbar(&tb, sess, sel);

    // --- Thumbnails ------------------------------------------------------------
    const float top = y + bar_h + row_h;
    const float avail_h = h - (top - y);
    const float thumbs_w = w > 520 ? pres_clampf(w * 0.15f, 110.0f, 210.0f) : 0.0f;
    if (thumbs_w > 0) {
        gfx_draw_rectangle((int)x, (int)top, (int)thumbs_w, (int)avail_h, gfx_fade(bar_bg, 0.8f));
        const float tk = (thumbs_w - 34) / (float)doc->width;
        const float th = (float)doc->height * tk;
        const float step = th + 14;
        const int n = (int)doc->slides.len;
        const int visible = pres_maxi(1, (int)((avail_h - 8) / step));
        const int first = pres_clampi(sess->slide - visible + 2, 0, pres_maxi(0, n - visible));
        gfx_begin_scissor_mode((int)x, (int)top, (int)thumbs_w, (int)avail_h);
        for (int i = first; i < n && i < first + visible + 1; ++i) {
            const float tx = x + 26, ty = top + 8 + (float)(i - first) * step;
            char num[16];
            snprintf(num, sizeof num, "%d", i + 1);
            ui_draw_text(sv_from_cstr(num), (GfxVector2){x + 6, ty}, fs * 0.8f, muted, false);
            pres_draw_slide(doc, &doc->slides.items[i], tx, ty, tk);
            const GfxRectangle tr = {tx, ty, (float)doc->width * tk, th};
            gfx_draw_rectangle_lines_ex(tr, i == sess->slide ? 2.5f : 1.0f, i == sess->slide ? accent : gfx_fade(muted, 0.6f));
            pres_register_act(tr, pane_id, buffer_id, PRES_ACT_GOTO, i, NULL);
        }
        gfx_end_scissor_mode();
    }

    // --- Canvas ------------------------------------------------------------------
    const float cx0 = x + thumbs_w, cw = w - thumbs_w;
    const float footer_h = fs * 1.6f;
    const float ch = avail_h - footer_h;
    gfx_draw_rectangle((int)cx0, (int)top, (int)cw, (int)avail_h, gfx_fade(bar_bg, 0.45f));
    const float margin = 24;
    const float k = pres_maxf(1e-6f, pres_minf((cw - 2 * margin) / (float)doc->width, (ch - 2 * margin) / (float)doc->height));
    const float sx = cx0 + (cw - (float)doc->width * k) / 2, sy = top + (ch - (float)doc->height * k) / 2;
    sess->canvas_x = sx;
    sess->canvas_y = sy;
    sess->scale = k;
    const GfxRectangle page = {sx, sy, (float)doc->width * k, (float)doc->height * k};
    gfx_draw_rectangle((int)(page.x + 4), (int)(page.y + 4), (int)page.width, (int)page.height, pres_rgba(0, 0, 0, 60));
    pres_draw_slide(doc, slide, sx, sy, k);

    // Selection, handles and the caret.
    sel = editor_pres_selected_shape(sess);
    const bool typing = is_active && mode == EDITOR_MODE_PRES_INSERT && sel;
    if (sel) {
        const float x0 = sx + (float)pres_minl(sel->x, sel->x + sel->w) * k, y0 = sy + (float)pres_minl(sel->y, sel->y + sel->h) * k;
        const GfxRectangle box = {x0, y0, fabsf((float)sel->w) * k, fabsf((float)sel->h) * k};
        if (sel->kind != PRES_SHAPE_LINE) gfx_draw_rectangle_lines_ex(box, typing ? 2.0f : 1.5f, typing ? gfx_fade(accent, 0.6f) : accent);
        if (!typing) {
            PresHandle hds[8];
            const int n = pres_handles(sel, sx, sy, k, hds);
            for (int i = 0; i < n; i++) {
                const GfxRectangle hr = {hds[i].at.x - 4, hds[i].at.y - 4, 8, 8};
                gfx_draw_rectangle_rec(hr, kPresWhite);
                gfx_draw_rectangle_lines_ex(hr, 1.5f, accent);
            }
        }
        if (typing) {
            UiPresLayout lay;
            ui_pres_layout_text(sel, k, &lay);
            float cxp = 0, cyp = 0, chp = 0;
            if (pres_caret_rect(&lay, sel, sess->caret_para, sess->caret_off, &cxp, &cyp, &chp)) {
                const bool blink = fmod(gfx_get_time(), 1.0) < 0.6;
                if (blink) gfx_draw_rectangle((int)(x0 + cxp), (int)(y0 + cyp), 2, (int)pres_maxf(4.0f, chp), accent);
            }
            ui_pres_layout_free(&lay);
        }
    }

    // Footer: where you are, and what the keys do.
    {
        const float fy = top + avail_h - footer_h;
        Str info = str_printf("Slide %d / %zu", sess->slide + 1, doc->slides.len);
        if (sess->theme_colors) str_append_cstr(&info, "  \xC2\xB7  themed (Ctrl-R)");
        if (sel) {
            str_append_cstr(&info, "  \xC2\xB7  ");
            if (sel->name.len == 0) str_append_cstr(&info, "shape");
            else str_append(&info, str_view(&sel->name));
        }
        const char *keys = typing ? "typing -- Esc when done  \xC2\xB7  Enter new paragraph  \xC2\xB7  Tab indents"
                                  : "n slide  \xC2\xB7  t r o L add  \xC2\xB7  Enter edit  \xC2\xB7  x delete  \xC2\xB7  j/k slides  \xC2\xB7  P present  "
                                    "\xC2\xB7  :w save";
        ui_draw_text(str_view(&info), (GfxVector2){cx0 + 10, fy + (footer_h - fs) / 2}, fs, fg, false);
        const float kw = ui_measure_text(sv_from_cstr(keys), fs * 0.9f);
        if (cx0 + 10 + ui_measure_text(str_view(&info), fs) + 30 + kw < cx0 + cw)
            ui_draw_text(sv_from_cstr(keys), (GfxVector2){cx0 + cw - kw - 10, fy + (footer_h - fs) / 2}, fs * 0.9f, muted, false);
        str_free(&info);
    }

    // --- Mouse on the canvas -------------------------------------------------------
    const bool over_canvas = mouse_ok && mouse.x >= cx0 && mouse.y >= top && mouse.y < top + ch;
    pres_canvas_mouse(sess, sel, typing, over_canvas, is_active, pane_id, mouse, sx, sy, k);
}
