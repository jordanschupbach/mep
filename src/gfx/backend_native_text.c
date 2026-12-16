// The native backend's text: font rasterization for Stage B's native backend, via
// mep's own in-house TrueType parser/rasterizer (gfx/truetype.h -- see
// STB_TRUETYPE_REMOVAL_PLAN.md for the removal writeup; stb_truetype.h
// used to live here). Bakes one atlas per
// LoadFontFromMemory/LoadFontData+GenImageFontAtlas call, using a simple
// shelf packer (good enough for a few thousand glyphs at UI sizes; not
// worth a more sophisticated packer until this backend is actually swapped
// in and atlas memory/rebuild-time is a measured problem).
//
// Atlas pixels are baked as white RGB + coverage alpha, not a bare
// single-channel bitmap -- see backend_native_renderer2d.c's top
// comment for why: ui_text.c's DrawLineFast (and gfx_draw_text_ex/
// gfx_draw_text_codepoint below) draw glyphs through the *same* textured-quad
// shader as everything else (a plain gfx_draw_texture_pro call), so the
// atlas has to look like an ordinary tinted RGBA texture when sampled,
// not something a special shader is needed to interpret.

#include "base/tls.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/thread.h"
#include "gfx/backend_native_internal.h"
#include "gfx/truetype.h"

typedef struct BakedGlyph {
    const unsigned char *bitmap;  // single-channel coverage, tightly cropped (the glyph image's own pixels)
    int width, height;
    int atlas_x, atlas_y;  // filled in by the shelf packer
} BakedGlyph;

// Raylib's own PIXELFORMAT_UNCOMPRESSED_GRAYSCALE value -- not one of
// gfx/types.h's shared GFX_PIXEL_FORMAT_* constants since nothing outside
// this file ever reads a LoadFontData-produced glyph image's .format
// (GenImageFontAtlas reads its raw bytes directly; gfx_unload_image just
// frees .data regardless of format).
enum { kGlyphBitmapFormat = 1 };

// Simple shelf packer: glyphs placed left-to-right, wrapping to a new
// "shelf" (row) when one doesn't fit; `padding` empty pixels are reserved
// around every glyph so DrawLineFast's own padding-expansion trick (see
// its comment in ui_text.c) samples transparent pixels instead of a
// neighboring glyph.
//
// The width starts at kMinAtlasWidth and doubles while the packed atlas
// would come out taller than it is wide. A fixed 2048 width made the
// ~3,500-glyph icon font's atlas 2048 x ~18,900 at its 96px bake cap
// (font size >= 48) -- past the 16384 GL_MAX_TEXTURE_SIZE of common
// GPUs, so glTexImage2D silently failed and every icon drew as a solid
// black box. Keeping it roughly square holds that bake to ~8192 x ~4700.
enum { kMinAtlasWidth = 2048, kMaxAtlasWidth = 16384 };

static int pack_shelf_at_width(BakedGlyph *glyphs, int count, int padding, int atlas_width) {
    int pen_x = padding, pen_y = padding, shelf_h = 0;
    for (int i = 0; i < count; i++) {
        BakedGlyph *g = &glyphs[i];
        const int cell_w = g->width + padding * 2;
        const int cell_h = g->height + padding * 2;
        if (pen_x + cell_w > atlas_width) {
            pen_x = padding;
            pen_y += shelf_h + padding;
            shelf_h = 0;
        }
        g->atlas_x = pen_x + padding;
        g->atlas_y = pen_y + padding;
        pen_x += cell_w;
        if (shelf_h < cell_h) shelf_h = cell_h;
    }
    return pen_y + shelf_h + padding;
}

static void pack_shelf(BakedGlyph *glyphs, int count, int padding, int *out_width, int *out_height) {
    int width = kMinAtlasWidth;
    int height = pack_shelf_at_width(glyphs, count, padding, width);
    while (height > width && width < kMaxAtlasWidth) {
        width *= 2;
        height = pack_shelf_at_width(glyphs, count, padding, width);
    }
    *out_width = width;
    *out_height = height;
}

// Matches raylib's own LoadFontFromMemory(..., NULL, 0) default:
// printable ASCII, 32 ('space') through 126 ('~').
enum { kDefaultFirst = 32, kDefaultLast = 126, kDefaultCount = kDefaultLast - kDefaultFirst + 1 };

typedef struct NativeText {
    GfxTextBackend base;
    GfxNativeRenderer2D *renderer2d;
} NativeText;

static NativeText *text_of(GfxTextBackend *b) { return (NativeText *)(void *)b; }

static GfxRenderer2DBackend *r2d(GfxTextBackend *self) { return &text_of(self)->renderer2d->base; }

// One worker's share of nt_load_font_data: glyphs [from, to). The font
// info is only read, and each worker writes its own slice of `out`.
typedef struct GlyphRange {
    const TtFontInfo *font_info;
    float scale;
    int ascent_offset;
    const int *codepoints;
    GfxGlyphInfo *out;
    int from, to;
} GlyphRange;

static void load_glyph_range(void *ctx) {
    const GlyphRange *r = (const GlyphRange *)ctx;
    for (int i = r->from; i < r->to; i++) {
        const int cp = r->codepoints[i];
        int advance = 0, lsb = 0;
        tt_get_codepoint_h_metrics(r->font_info, cp, &advance, &lsb);
        int w = 0, h = 0, xoff = 0, yoff = 0;
        unsigned char *bitmap = tt_get_codepoint_bitmap(r->font_info, r->scale, r->scale, cp, &w, &h, &xoff, &yoff);

        r->out[i].value = cp;
        r->out[i].offsetX = xoff;
        r->out[i].offsetY = yoff + r->ascent_offset;
        r->out[i].advanceX = (int)((float)advance * r->scale);
        r->out[i].image.width = w;
        r->out[i].image.height = h;
        r->out[i].image.mipmaps = 1;
        r->out[i].image.format = kGlyphBitmapFormat;
        // The bitmap is a plain heap block (tt_free_bitmap is free), so the
        // glyph image takes it over rather than copying it.
        if (bitmap != NULL && w > 0 && h > 0) {
            r->out[i].image.data = bitmap;
        } else {
            r->out[i].image.data = NULL;
            tt_free_bitmap(bitmap);
        }
    }
}

// Rasterizing a few thousand glyphs (the icon and emoji fallback fonts,
// the twelve office faces) is most of startup: split it across threads.
// Each glyph is rasterized on its own, so the result is the same.
enum { kMaxGlyphWorkers = 8, kMinGlyphsPerWorker = 64 };

static GfxGlyphInfo *nt_load_font_data(GfxTextBackend *self, const unsigned char *file_data, int data_size, int font_size, int *codepoints,
                                       int codepoint_count) {
    (void)self;
    (void)data_size;  // tt_init_font trusts the buffer like raylib's own LoadFontData does
    TtFontInfo font_info;
    memset(&font_info, 0, sizeof font_info);
    font_info.units_per_em = 1000;
    if (!tt_init_font(&font_info, file_data, data_size, 0)) {
        fprintf(stderr, "gfx native: gfx::tt::InitFont failed\n");
        return NULL;
    }
    const float scale = tt_scale_for_pixel_height(&font_info, (float)font_size);
    // tt_get_codepoint_bitmap's own yoff is relative to the glyph's
    // baseline (typically negative -- most glyphs sit above it), not to
    // the top of a font-size-tall line box. Adding the (scaled) font
    // ascent -- the baseline's own distance down from the top of that
    // box -- converts it to a top-of-line-relative offset, matching
    // raylib's own LoadFontData (rtext.c) exactly. Without this, every
    // glyph renders "ascent pixels" too high relative to the rest of the
    // UI (rectangles, cursors, line/pane chrome -- none of which go
    // through this offset at all).
    int ascent = 0, descent = 0, line_gap = 0;
    tt_get_font_v_metrics(&font_info, &ascent, &descent, &line_gap);
    const int ascent_offset = (int)((float)ascent * scale);

    int owned_codepoints[kDefaultCount];
    if (codepoints == NULL || codepoint_count <= 0) {
        for (int c = 0; c < kDefaultCount; c++) owned_codepoints[c] = kDefaultFirst + c;
        codepoints = owned_codepoints;
        codepoint_count = kDefaultCount;
    }

    // Each glyph's `.image` is a real, independently malloc'd single-
    // channel coverage bitmap -- not an internal carrier for some other
    // structure -- so it behaves exactly like any other GfxImage to a
    // caller: GenImageFontAtlas reads it to pack the final atlas, and
    // ui_text.c's icon-font async-bake path (ApplyFontSize) is free to
    // gfx_unload_image() a glyph's image and replace it with a fresh
    // gfx_image_from_image() crop, exactly as raylib's own LoadFontData
    // output supports. (A previous version of this function instead
    // stashed a pointer into a side-table here, which broke exactly that
    // UnloadImage call -- freeing a non-heap pointer and corrupting the
    // heap the first time the icon font's async bake result was consumed.)
    GfxGlyphInfo *out = (GfxGlyphInfo *)xcalloc((size_t)codepoint_count, sizeof *out);
    int workers = 1;
#if !defined(__EMSCRIPTEN__)
    workers = thread_hardware_concurrency();
    if (workers > kMaxGlyphWorkers) workers = kMaxGlyphWorkers;
    if (workers > codepoint_count / kMinGlyphsPerWorker) workers = codepoint_count / kMinGlyphsPerWorker;
#endif
    if (workers <= 1) {
        const GlyphRange all = {&font_info, scale, ascent_offset, codepoints, out, 0, codepoint_count};
        load_glyph_range((void *)&all);
        return out;
    }
    GlyphRange ranges[kMaxGlyphWorkers];
    Thread threads[kMaxGlyphWorkers];
    bool started[kMaxGlyphWorkers] = {false};
    for (int w = 0; w < workers; w++) {
        const int from = (int)((long long)codepoint_count * w / workers);
        const int to = (int)((long long)codepoint_count * (w + 1) / workers);
        ranges[w] = (GlyphRange){&font_info, scale, ascent_offset, codepoints, out, from, to};
    }
    // Range 0 runs here, and so does any range whose thread did not start.
    for (int w = 1; w < workers; w++) started[w] = thread_start(&threads[w], load_glyph_range, &ranges[w]);
    load_glyph_range(&ranges[0]);
    for (int w = 1; w < workers; w++) {
        if (started[w]) thread_join(&threads[w]);
        else load_glyph_range(&ranges[w]);
    }
    return out;
}

static GfxImage nt_gen_image_font_atlas(GfxTextBackend *self, const GfxGlyphInfo *glyphs, GfxRectangle **glyph_recs, int glyph_count,
                                        int font_size, int padding) {
    (void)self;
    (void)font_size;
    BakedGlyph *baked = (BakedGlyph *)xcalloc((size_t)(glyph_count > 0 ? glyph_count : 0), sizeof *baked);
    for (int i = 0; i < glyph_count; i++) {
        BakedGlyph *g = &baked[i];
        g->width = glyphs[i].image.width;
        g->height = glyphs[i].image.height;
        if (g->width > 0 && g->height > 0 && glyphs[i].image.data != NULL) g->bitmap = (const unsigned char *)glyphs[i].image.data;
    }

    int atlas_w = 0, atlas_h = 0;
    pack_shelf(baked, glyph_count, padding, &atlas_w, &atlas_h);

    // One coverage byte per pixel (GFX_PIXEL_FORMAT_ALPHA_WHITE): the
    // glyphs are white, so RGBA spent three of every four bytes on 255s
    // -- 59 of the emoji atlas's 79 MB.
    unsigned char *pixels = (unsigned char *)calloc((size_t)atlas_w * (size_t)atlas_h, 1);
    GfxRectangle *recs = (GfxRectangle *)xcalloc((size_t)(glyph_count > 0 ? glyph_count : 0), sizeof *recs);
    for (int i = 0; i < glyph_count; i++) {
        const BakedGlyph *g = &baked[i];
        // A sized glyph with no pixels (never made by LoadFontData) copies
        // nothing -- the C++ version indexed an empty vector there.
        if (g->bitmap != NULL) {
            for (int y = 0; y < g->height; y++)
                memcpy(pixels + (size_t)(g->atlas_y + y) * (size_t)atlas_w + (size_t)g->atlas_x,
                       g->bitmap + (size_t)y * (size_t)g->width, (size_t)g->width);
        }
        const GfxRectangle r = {(float)g->atlas_x, (float)g->atlas_y, (float)g->width, (float)g->height};
        recs[i] = r;
    }
    free(baked);
    *glyph_recs = recs;
    const GfxImage atlas = {pixels, atlas_w, atlas_h, 1, GFX_PIXEL_FORMAT_ALPHA_WHITE};
    return atlas;
}

static void nt_unload_font_data(GfxTextBackend *self, GfxGlyphInfo *glyphs, int glyph_count) {
    (void)self;
    for (int i = 0; i < glyph_count; i++) free(glyphs[i].image.data);
    free(glyphs);
}

static void nt_free_glyph_rects(GfxTextBackend *self, GfxRectangle *recs) {
    (void)self;
    free(recs);
}

static GfxFont nt_load_font_from_memory(GfxTextBackend *self, const char *file_type, const unsigned char *file_data, int data_size,
                                        int font_size, int *codepoints, int codepoint_count) {
    (void)file_type;
    GfxFont font;
    memset(&font, 0, sizeof font);
    font.texture.mipmaps = 1;
    GfxGlyphInfo *glyphs = nt_load_font_data(self, file_data, data_size, font_size, codepoints, codepoint_count);
    if (glyphs == NULL) return font;
    const int actual_count = codepoint_count > 0 ? codepoint_count : kDefaultCount;
    GfxRectangle *recs = NULL;
    const GfxImage atlas = nt_gen_image_font_atlas(self, glyphs, &recs, actual_count, font_size, 2);

    font.baseSize = font_size;
    font.glyphCount = actual_count;
    font.glyphPadding = 2;
    font.texture = r2d(self)->ops->load_texture_from_image(r2d(self), atlas);
    font.recs = recs;
    font.glyphs = glyphs;
    free(atlas.data);
    return font;
}

// GetGlyphIndex was two linear scans of the font's glyph array per glyph
// drawn or measured -- and DrawTextEx asked twice per glyph -- so a missing
// codepoint cost two full passes over a ~650-glyph font (plans/
// PERFORMANCE_PLAN.md R4). A table per glyph array instead: direct for
// ASCII, hashed for the rest, the '?' fallback found once. Per thread (fonts
// are also baked and measured off the main thread), and self-checking: a
// hit is verified against the glyph it names, and a changed glyph count
// rebuilds, so a font whose array was replaced or regrown in place can
// never be answered from a stale table.
typedef struct GlyphLookup {
    int count;
    int fallback;
    int ascii[128];
    IntMap rest;  // codepoint -> index (int)
} GlyphLookup;

MEP_TLS_DEFINE(static, IntMap, t_lookups)
#ifdef __TINYC__
#define t_lookups (*t_lookups_slot())
#endif  // GfxGlyphInfo * -> GlyphLookup
MEP_TLS_DEFINE(static, bool, t_lookups_ready)
#ifdef __TINYC__
#define t_lookups_ready (*t_lookups_ready_slot())
#endif

static IntMap *glyph_lookups(void) {
    if (!t_lookups_ready) {
        intmap_init(&t_lookups, sizeof(GlyphLookup));
        t_lookups_ready = true;
    }
    return &t_lookups;
}

static uint64_t key_of(const GfxGlyphInfo *glyphs) { return (uint64_t)(uintptr_t)glyphs; }

static GlyphLookup *build_glyph_lookup(const GfxFont *font) {
    bool added = false;
    GlyphLookup *g = (GlyphLookup *)intmap_put(glyph_lookups(), key_of(font->glyphs), &added);
    if (added) intmap_init(&g->rest, sizeof(int));
    g->count = font->glyphCount;
    intmap_clear(&g->rest);
    g->fallback = -1;
    for (int i = 0; i < 128; i++) g->ascii[i] = -1;
    // First occurrence wins, matching the linear scan this replaces.
    for (int i = 0; i < font->glyphCount; i++) {
        const int v = font->glyphs[i].value;
        if (v >= 0 && v < 128) {
            if (g->ascii[v] < 0) g->ascii[v] = i;
        } else {
            bool fresh = false;
            int *slot = (int *)intmap_put(&g->rest, (uint64_t)(int64_t)v, &fresh);
            if (fresh) *slot = i;
        }
    }
    g->fallback = g->ascii['?'] >= 0 ? g->ascii['?'] : 0;
    for (int i = 0; i < 128; i++)
        if (g->ascii[i] < 0) g->ascii[i] = g->fallback;
    return g;
}

static int lookup_glyph(const GfxFont *font, int codepoint) {
    if (!font->glyphs || font->glyphCount <= 0) return 0;
    GlyphLookup *g = (GlyphLookup *)intmap_get(glyph_lookups(), key_of(font->glyphs));
    if (g == NULL || g->count != font->glyphCount) g = build_glyph_lookup(font);
    for (int attempt = 0; attempt < 2; attempt++) {
        int idx = g->fallback;
        if (codepoint >= 0 && codepoint < 128) {
            idx = g->ascii[codepoint];
        } else {
            const int *r = (const int *)intmap_get(&g->rest, (uint64_t)(int64_t)codepoint);
            if (r != NULL) idx = *r;
        }
        // A found glyph must still be that codepoint; a fallback must still be '?' (or index 0 when the font has none).
        const int want = idx == g->fallback && font->glyphs[idx].value != codepoint ? '?' : codepoint;
        if (font->glyphs[idx].value == want || (idx == 0 && want == '?')) return idx;
        g = build_glyph_lookup(font);
    }
    return g->fallback;
}

static void nt_unload_font(GfxTextBackend *self, GfxFont font) {
    GlyphLookup gone;
    if (intmap_remove(glyph_lookups(), key_of(font.glyphs), &gone)) intmap_free(&gone.rest);
    r2d(self)->ops->unload_texture(r2d(self), font.texture);
    nt_unload_font_data(self, font.glyphs, font.glyphCount);
    nt_free_glyph_rects(self, font.recs);
}

static void nt_set_texture_filter(GfxTextBackend *self, GfxTexture2D texture, GfxTextureFilter filter) {
    gfx_native_renderer2d_set_texture_filter(text_of(self)->renderer2d, texture, filter);
}

static int nt_get_glyph_index(GfxTextBackend *self, GfxFont font, int codepoint) {
    (void)self;
    return lookup_glyph(&font, codepoint);
}

static int nt_get_codepoint_next(GfxTextBackend *self, const char *text, int *codepoint_size) {
    (void)self;
    const unsigned char *bytes = (const unsigned char *)text;
    if (bytes[0] < 0x80) {
        *codepoint_size = 1;
        return bytes[0];
    }
    int extra = 0, cp = 0;
    if ((bytes[0] & 0xE0) == 0xC0) {
        extra = 1;
        cp = bytes[0] & 0x1F;
    } else if ((bytes[0] & 0xF0) == 0xE0) {
        extra = 2;
        cp = bytes[0] & 0x0F;
    } else if ((bytes[0] & 0xF8) == 0xF0) {
        extra = 3;
        cp = bytes[0] & 0x07;
    } else {
        *codepoint_size = 1;
        return '?';
    }
    for (int i = 1; i <= extra; i++) {
        if ((bytes[i] & 0xC0) != 0x80) {
            *codepoint_size = 1;
            return '?';
        }
        cp = (cp << 6) | (bytes[i] & 0x3F);
    }
    *codepoint_size = extra + 1;
    return cp;
}

static GfxVector2 nt_measure_text_ex(GfxTextBackend *self, GfxFont font, const char *text, float font_size, float spacing) {
    if (font.baseSize <= 0) {
        const GfxVector2 none = {0, font_size};
        return none;
    }
    const float scale = font_size / (float)font.baseSize;
    float width = 0.0f;
    const int len = (int)strlen(text);
    int i = 0;
    int glyph_count_on_line = 0;
    while (i < len) {
        int size = 0;
        const int cp = nt_get_codepoint_next(self, text + i, &size);
        i += size;
        const int idx = lookup_glyph(&font, cp);
        width += (float)font.glyphs[idx].advanceX * scale;
        glyph_count_on_line++;
    }
    if (glyph_count_on_line > 1) width += spacing * (float)(glyph_count_on_line - 1);
    const GfxVector2 out = {width, font_size};
    return out;
}

static void nt_draw_text_codepoint(GfxTextBackend *self, GfxFont font, int codepoint, GfxVector2 position, float font_size, GfxColor tint) {
    if (font.baseSize <= 0) return;
    const float scale = font_size / (float)font.baseSize;
    const int idx = lookup_glyph(&font, codepoint);
    const GfxRectangle src = font.recs[idx];
    const GfxRectangle dst = {position.x + (float)font.glyphs[idx].offsetX * scale, position.y + (float)font.glyphs[idx].offsetY * scale,
                              src.width * scale, src.height * scale};
    const GfxVector2 origin = {0, 0};
    r2d(self)->ops->draw_texture_pro(r2d(self), font.texture, src, dst, origin, 0.0f, tint);
}

static void nt_draw_text_ex(GfxTextBackend *self, GfxFont font, const char *text, GfxVector2 position, float font_size, float spacing,
                            GfxColor tint) {
    if (font.baseSize <= 0) return;
    const float scale = font_size / (float)font.baseSize;
    const int len = (int)strlen(text);
    int i = 0;
    float x = position.x;
    const GfxVector2 origin = {0, 0};
    while (i < len) {
        int size = 0;
        const int cp = nt_get_codepoint_next(self, text + i, &size);
        i += size;
        // One lookup per glyph (DrawTextCodepoint would look it up again).
        const int idx = lookup_glyph(&font, cp);
        const GfxRectangle src = font.recs[idx];
        const GfxRectangle dst = {x + (float)font.glyphs[idx].offsetX * scale, position.y + (float)font.glyphs[idx].offsetY * scale,
                                  src.width * scale, src.height * scale};
        r2d(self)->ops->draw_texture_pro(r2d(self), font.texture, src, dst, origin, 0.0f, tint);
        x += (float)font.glyphs[idx].advanceX * scale + spacing;
    }
}

static const GfxTextBackendOps kTextOps = {
    .load_font_from_memory = nt_load_font_from_memory,
    .unload_font = nt_unload_font,
    .set_texture_filter = nt_set_texture_filter,
    .load_font_data = nt_load_font_data,
    .gen_image_font_atlas = nt_gen_image_font_atlas,
    .unload_font_data = nt_unload_font_data,
    .free_glyph_rects = nt_free_glyph_rects,
    .get_glyph_index = nt_get_glyph_index,
    .measure_text_ex = nt_measure_text_ex,
    .draw_text_ex = nt_draw_text_ex,
    .draw_text_codepoint = nt_draw_text_codepoint,
    .get_codepoint_next = nt_get_codepoint_next,
};

GfxTextBackend *gfx_native_text_new(GfxNativeRenderer2D *renderer2d) {
    NativeText *t = (NativeText *)xcalloc(1, sizeof *t);
    t->base.ops = &kTextOps;
    t->renderer2d = renderer2d;
    return &t->base;
}

void gfx_native_text_set_renderer2d(GfxTextBackend *text, GfxNativeRenderer2D *renderer2d) { text_of(text)->renderer2d = renderer2d; }
