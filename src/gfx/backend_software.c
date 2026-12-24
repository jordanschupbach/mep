// The native backend's CPU renderer, used when this machine has no usable OpenGL (no
// libGL, no GLX visual, no 3.3 core context -- see backend_native.c's
// InitWindow) or when MEP_RENDERER=software asks for it.
//
// It draws what the GL renderer draws, the same way GL would:
//
//   - The shapes are the GL renderer's own: the GL 2D renderer builds
//     every rounded rectangle, ring and thick line exactly as before and
//     hands the vertices to this file (its sink) instead of a VBO. The
//     hot paths -- solid rectangles and unrotated textured quads, i.e.
//     backgrounds and every glyph -- skip the triangle setup and fill or
//     copy spans directly.
//   - Rasterization follows GL's rules: pixel centres at +0.5, the
//     top-left fill rule, SRC_ALPHA/ONE_MINUS_SRC_ALPHA blending on all
//     four channels, scissor in top-left coordinates, LESS depth test.
//   - Render targets are stored bottom row first, as a GL framebuffer's
//     colour texture is, so callers that flip a render texture when they
//     draw it (the negative source height trick) or read it back get the
//     same picture.
//
// 3D is simplified where per-pixel work would be too slow: lighting is
// evaluated per vertex (Gouraud) with the GL shader's formula, using the
// material's roughness/metallic values but not its normal, roughness or
// metallic maps, and there are no shadow maps. Unlit mode, wireframe,
// albedo textures, vertex colours and scene lights all work.

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "gfx/backend_native_internal.h"
#include "gfx/vecmath.h"

typedef GfxRasterVtx RasterVtx;

typedef struct SoftTexture {
    int w, h;
    bool alpha_only;  // GFX_PIXEL_FORMAT_ALPHA_WHITE: samples as (1, 1, 1, coverage)
    bool nearest;     // SetTextureFilter(Point); textures start bilinear, as in GL
    // Render targets wrap (GL's default, which the GL renderer leaves on
    // them); everything else clamps to edge. Callers rely on the wrap:
    // a render texture is drawn flipped with a negative source height,
    // i.e. v running from 0 to -1.
    bool repeat;
    struct {
        uint32_t *items;
        size_t len, cap;
    } rgba;
    struct {
        uint8_t *items;
        size_t len, cap;
    } alpha;
} SoftTexture;

static int min_i(int a, int b) { return b < a ? b : a; }
static int max_i(int a, int b) { return a < b ? b : a; }
static float min_f(float a, float b) { return b < a ? b : a; }
static float max_f(float a, float b) { return a < b ? b : a; }

static uint32_t pack(int r, int g, int b, int a) {
    return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24);
}

static int div255(int x) { return (x + 128 + ((x + 128) >> 8)) >> 8; }

// GL's SRC_ALPHA, ONE_MINUS_SRC_ALPHA on all four channels.
static uint32_t blend(uint32_t dst, int r, int g, int b, int a) {
    if (a >= 255) return pack(r, g, b, 255);
    if (a <= 0) return dst;
    const int ia = 255 - a;
    const int dr = (int)(dst & 0xFFu), dg = (int)((dst >> 8) & 0xFFu), db = (int)((dst >> 16) & 0xFFu), da = (int)(dst >> 24);
    return pack(div255(r * a + dr * ia), div255(g * a + dg * ia), div255(b * a + db * ia), div255(a * a + da * ia));
}

static int to_byte(float v) {
    if (!(v > 0.0f)) return 0;
    if (v >= 1.0f) return 255;
    return (int)(v * 255.0f + 0.5f);
}

static void texel(const SoftTexture *t, int x, int y, int out[4]) {
    const size_t i = (size_t)y * (size_t)t->w + (size_t)x;
    if (t->alpha_only) {
        out[0] = out[1] = out[2] = 255;
        out[3] = t->alpha.items[i];
        return;
    }
    const uint32_t p = t->rgba.items[i];
    out[0] = (int)(p & 0xFFu);
    out[1] = (int)((p >> 8) & 0xFFu);
    out[2] = (int)((p >> 16) & 0xFFu);
    out[3] = (int)(p >> 24);
}

// A texel coordinate brought into [0, n): wrapped or clamped.
static int wrap_coord(int i, int n, bool repeat) {
    if (repeat) {
        i %= n;
        return i < 0 ? i + n : i;
    }
    return i < 0 ? 0 : (n - 1 < i ? n - 1 : i);
}

// Nearest or bilinear sampling, 0..255 per channel.
static void sample(const SoftTexture *t, float u, float v, int out[4]) {
    if (t->w <= 0 || t->h <= 0) {
        out[0] = out[1] = out[2] = out[3] = 255;
        return;
    }
    if (t->repeat) {  // keep the float math small on huge coordinates
        u -= floorf(u);
        v -= floorf(v);
    }
    if (t->nearest) {
        const int x = wrap_coord((int)floorf(u * (float)t->w), t->w, t->repeat);
        const int y = wrap_coord((int)floorf(v * (float)t->h), t->h, t->repeat);
        texel(t, x, y, out);
        return;
    }
    const float fx = u * (float)t->w - 0.5f, fy = v * (float)t->h - 0.5f;
    const float flx = floorf(fx), fly = floorf(fy);
    const int ax = (int)((fx - flx) * 256.0f), ay = (int)((fy - fly) * 256.0f);
    const int x0 = wrap_coord((int)flx, t->w, t->repeat), x1 = wrap_coord((int)flx + 1, t->w, t->repeat);
    const int y0 = wrap_coord((int)fly, t->h, t->repeat), y1 = wrap_coord((int)fly + 1, t->h, t->repeat);
    if (ax == 0 && ay == 0) {
        texel(t, x0, y0, out);
        return;
    }
    int a[4], b[4], c[4], d[4];
    texel(t, x0, y0, a);
    texel(t, x1, y0, b);
    texel(t, x0, y1, c);
    texel(t, x1, y1, d);
    for (int k = 0; k < 4; k++) {
        const int top = a[k] * (256 - ax) + b[k] * ax;
        const int bottom = c[k] * (256 - ax) + d[k] * ax;
        out[k] = (top * (256 - ay) + bottom * ay + (1 << 15)) >> 16;
    }
}

// Pixels whose centres fall in [lo, hi): GL's coverage of an axis-aligned
// edge pair (the top-left rule makes the low edge inclusive).
static void covered_span(float lo, float hi, int *first, int *end) {
    *first = (int)ceilf(lo - 0.5f);
    *end = (int)ceilf(hi - 0.5f);
}

// ---------------------------------------------------------------------------
// 2D
// ---------------------------------------------------------------------------

typedef struct SoftTarget {
    unsigned texture;
    struct {
        float *items;
        size_t len, cap;
    } depth;
} SoftTarget;

typedef struct Soft {
    GfxNativeContext *ctx;

    IntMap textures;  // unsigned id -> SoftTexture
    unsigned next_texture;
    IntMap targets;  // unsigned id -> SoftTarget
    unsigned next_target;

    struct {
        uint32_t *items;
        size_t len, cap;
    } screen;
    struct {
        float *items;
        size_t len, cap;
    } screen_depth;
    int screen_w, screen_h;

    // The surface draws land on: the window's frame or a render target.
    uint32_t *px;
    float *depth;
    int w, h;
    bool flip;  // render target: stored bottom row first, like GL

    bool scissor;
    int sx, sy, sw, sh;
    // The clip rectangle (surface bounds, then the scissor), [x0, x1) x [y0, y1).
    int cx0, cy0, cx1, cy1;
} Soft;

static Soft *soft_of(GfxRenderer2DBackend *self) { return (Soft *)((GfxNativeRenderer2D *)(void *)self)->ext; }

static SoftTexture *find_texture(const Soft *s, unsigned id) {
    if (id == 0) return NULL;
    return (SoftTexture *)intmap_get(&s->textures, id);
}

static void soft_texture_free(SoftTexture *t) {
    array_free(&t->rgba);
    array_free(&t->alpha);
}

static size_t index_of(const Soft *s, int x, int y) {
    const int row = s->flip ? s->h - 1 - y : y;
    return (size_t)row * (size_t)s->w + (size_t)x;
}

static void update_clip(Soft *s) {
    s->cx0 = 0;
    s->cy0 = 0;
    s->cx1 = s->w;
    s->cy1 = s->h;
    if (s->scissor) {
        s->cx0 = max_i(s->cx0, s->sx);
        s->cy0 = max_i(s->cy0, s->sy);
        s->cx1 = min_i(s->cx1, s->sx + s->sw);
        s->cy1 = min_i(s->cy1, s->sy + s->sh);
    }
}

static void bind_screen(Soft *s) {
    s->px = s->screen.items;
    s->depth = s->screen_depth.items;
    s->w = s->screen_w;
    s->h = s->screen_h;
    s->flip = false;
    update_clip(s);
}

static void fill_rect(Soft *s, float x0, float y0, float x1, float y1, GfxColor c) {
    if (c.a == 0) return;
    int fx, ex, fy, ey;
    covered_span(min_f(x0, x1), max_f(x0, x1), &fx, &ex);
    covered_span(min_f(y0, y1), max_f(y0, y1), &fy, &ey);
    fx = max_i(fx, s->cx0);
    ex = min_i(ex, s->cx1);
    fy = max_i(fy, s->cy0);
    ey = min_i(ey, s->cy1);
    if (fx >= ex || fy >= ey) return;
    const uint32_t solid = pack(c.r, c.g, c.b, 255);
    const uint32_t *first = NULL;  // an opaque fill's first row, copied into the rest
    for (int y = fy; y < ey; y++) {
        uint32_t *row = s->px + index_of(s, fx, y);
        if (c.a == 255) {
            if (first) {
                memcpy(row, first, (size_t)(ex - fx) * sizeof *row);
            } else {
                for (int x = 0; x < ex - fx; x++) row[x] = solid;
                first = row;
            }
        } else {
            for (int x = 0; x < ex - fx; x++) row[x] = blend(row[x], c.r, c.g, c.b, c.a);
        }
    }
}

// blit() for a coverage texture (alpha_only, clamped): text, every glyph
// of which is one of these quads. The same pixels as the general loop --
// a coverage texel samples as (255, 255, 255, a), so tinted it is the tint
// at alpha a (times the tint's own alpha), and a zero-coverage pixel
// leaves the destination as it is -- but sampling one byte channel and
// skipping the empty pixels that make up most of a glyph's cell, instead
// of four RGBA texels and a blend for each of them. Text is most of what
// the CPU renderer draws.
static void blit_coverage(Soft *s, const SoftTexture *t, int fx, int ex, int fy, int ey, float x0, float y0, float u0,
                          float v0, float du, float dv, GfxColor tint, bool white) {
    const uint8_t *cov = t->alpha.items;
    const int tw = t->w, th = t->h;
    for (int y = fy; y < ey; y++) {
        const float v = v0 + ((float)y + 0.5f - y0) * dv;
        uint32_t *row = s->px + index_of(s, 0, y);
        float u = u0 + ((float)fx + 0.5f - x0) * du;
        if (t->nearest) {
            const int ty = wrap_coord((int)floorf(v * (float)th), th, false);
            const uint8_t *line = cov + (size_t)ty * (size_t)tw;
            for (int x = fx; x < ex; x++, u += du) {
                int a = line[wrap_coord((int)floorf(u * (float)tw), tw, false)];
                if (a == 0) continue;
                if (!white) a = div255(a * tint.a);
                row[x] = blend(row[x], tint.r, tint.g, tint.b, a);
            }
            continue;
        }
        const float sy = v * (float)th - 0.5f, fly = floorf(sy);
        const int ay = (int)((sy - fly) * 256.0f);
        const int ya = wrap_coord((int)fly, th, false), yb = wrap_coord((int)fly + 1, th, false);
        const uint8_t *la = cov + (size_t)ya * (size_t)tw, *lb = cov + (size_t)yb * (size_t)tw;
        for (int x = fx; x < ex; x++, u += du) {
            const float sx = u * (float)tw - 0.5f, flx = floorf(sx);
            const int ax = (int)((sx - flx) * 256.0f);
            const int xa = wrap_coord((int)flx, tw, false), xb = wrap_coord((int)flx + 1, tw, false);
            int a;
            if (ax == 0 && ay == 0) {
                a = la[xa];
            } else {
                const int top = la[xa] * (256 - ax) + la[xb] * ax;
                const int bottom = lb[xa] * (256 - ax) + lb[xb] * ax;
                a = (top * (256 - ay) + bottom * ay + (1 << 15)) >> 16;
            }
            if (a == 0) continue;
            if (!white) a = div255(a * tint.a);
            row[x] = blend(row[x], tint.r, tint.g, tint.b, a);
        }
    }
}

// An unrotated textured quad: dest rectangle, normalized source UVs.
static void blit(Soft *s, const SoftTexture *t, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1,
                 GfxColor tint) {
    if (x1 < x0) {
        float tmp = x0;
        x0 = x1;
        x1 = tmp;
        tmp = u0;
        u0 = u1;
        u1 = tmp;
    }
    if (y1 < y0) {
        float tmp = y0;
        y0 = y1;
        y1 = tmp;
        tmp = v0;
        v0 = v1;
        v1 = tmp;
    }
    if (x1 - x0 <= 0.0f || y1 - y0 <= 0.0f || tint.a == 0) return;
    int fx, ex, fy, ey;
    covered_span(x0, x1, &fx, &ex);
    covered_span(y0, y1, &fy, &ey);
    fx = max_i(fx, s->cx0);
    ex = min_i(ex, s->cx1);
    fy = max_i(fy, s->cy0);
    ey = min_i(ey, s->cy1);
    if (fx >= ex || fy >= ey) return;
    const float du = (u1 - u0) / (x1 - x0), dv = (v1 - v0) / (y1 - y0);
    const bool white = tint.r == 255 && tint.g == 255 && tint.b == 255 && tint.a == 255;
    if (t->alpha_only && !t->repeat && t->w > 0 && t->h > 0) {
        blit_coverage(s, t, fx, ex, fy, ey, x0, y0, u0, v0, du, dv, tint, white);
        return;
    }
    for (int y = fy; y < ey; y++) {
        const float v = v0 + ((float)y + 0.5f - y0) * dv;
        uint32_t *row = s->px + index_of(s, 0, y);
        float u = u0 + ((float)fx + 0.5f - x0) * du;
        for (int x = fx; x < ex; x++, u += du) {
            int smp[4];
            sample(t, u, v, smp);
            if (!white) {
                smp[0] = div255(smp[0] * tint.r);
                smp[1] = div255(smp[1] * tint.g);
                smp[2] = div255(smp[2] * tint.b);
                smp[3] = div255(smp[3] * tint.a);
            }
            row[x] = blend(row[x], smp[0], smp[1], smp[2], smp[3]);
        }
    }
}

static void shade(Soft *s, size_t i, const SoftTexture *tex, float u, float v, float r, float g, float b, float a, float sr, float sg,
                  float sb) {
    float tr = 1.0f, tg = 1.0f, tb = 1.0f, ta = 1.0f;
    if (tex != NULL) {
        int smp[4];
        sample(tex, u, v, smp);
        tr = (float)smp[0] / 255.0f;
        tg = (float)smp[1] / 255.0f;
        tb = (float)smp[2] / 255.0f;
        ta = (float)smp[3] / 255.0f;
    }
    s->px[i] = blend(s->px[i], to_byte(tr * r + sr), to_byte(tg * g + sg), to_byte(tb * b + sb), to_byte(ta * a));
}

// E(a, b, p) >= 0 inside, for the vertex order with positive area.
static float edge(const RasterVtx *a, const RasterVtx *b, float x, float y) { return (b->x - a->x) * (y - a->y) - (b->y - a->y) * (x - a->x); }

// Top-left rule (y down): an edge owns its pixels if it is a top edge
// (horizontal, running +x) or a left one (running -y).
static bool top_left(const RasterVtx *p, const RasterVtx *q) {
    const float dx = q->x - p->x, dy = q->y - p->y;
    return (dy == 0.0f && dx > 0.0f) || dy < 0.0f;
}

// std::min({x, y, z}) / std::max({x, y, z}): the first of equals wins.
static float min3(float x, float y, float z) {
    float r = x;
    if (y < r) r = y;
    if (z < r) r = z;
    return r;
}
static float max3(float x, float y, float z) {
    float r = x;
    if (r < y) r = y;
    if (r < z) r = z;
    return r;
}

static void triangle(Soft *s, const RasterVtx *v0, const RasterVtx *v1_in, const RasterVtx *v2_in, const SoftTexture *tex, bool use_depth) {
    const RasterVtx *a = v0, *b = v1_in, *c = v2_in;
    float area = edge(a, b, c->x, c->y);
    if (!(fabsf(area) > 1e-12f)) return;
    if (area < 0.0f) {
        const RasterVtx *tmp = b;
        b = c;
        c = tmp;
        area = -area;
    }
    const float minx = min3(a->x, b->x, c->x), maxx = max3(a->x, b->x, c->x);
    const float miny = min3(a->y, b->y, c->y), maxy = max3(a->y, b->y, c->y);
    const int fx = max_i(s->cx0, (int)floorf(minx)), ex = min_i(s->cx1, (int)ceilf(maxx) + 1);
    const int fy = max_i(s->cy0, (int)floorf(miny)), ey = min_i(s->cy1, (int)ceilf(maxy) + 1);
    if (fx >= ex || fy >= ey) return;
    const bool tl0 = top_left(b, c), tl1 = top_left(c, a), tl2 = top_left(a, b);
    // Edge functions are linear: E = A*x + B*y + C.
    const float a0 = -(c->y - b->y), a1 = -(a->y - c->y), a2 = -(b->y - a->y);
    const float inv_area = 1.0f / area;
    for (int y = fy; y < ey; y++) {
        const float py = (float)y + 0.5f;
        const float pxs = (float)fx + 0.5f;
        float w0 = edge(b, c, pxs, py), w1 = edge(c, a, pxs, py), w2 = edge(a, b, pxs, py);
        for (int x = fx; x < ex; x++, w0 += a0, w1 += a1, w2 += a2) {
            if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;
            if ((w0 == 0.0f && !tl0) || (w1 == 0.0f && !tl1) || (w2 == 0.0f && !tl2)) continue;
            const float l0 = w0 * inv_area, l1 = w1 * inv_area, l2 = w2 * inv_area;
            const size_t i = index_of(s, x, y);
            if (use_depth) {
                const float z = l0 * a->z + l1 * b->z + l2 * c->z;
                if (!(z < s->depth[i])) continue;
                s->depth[i] = z;
            }
            // Perspective-correct weights (all w_inv are 1 in 2D).
            float q0 = l0 * a->w_inv, q1 = l1 * b->w_inv, q2 = l2 * c->w_inv;
            const float qs = q0 + q1 + q2;
            if (qs != 0.0f) {
                q0 /= qs;
                q1 /= qs;
                q2 /= qs;
            }
#define LERP(m) (q0 * (a->m) + q1 * (b->m) + q2 * (c->m))
            shade(s, i, tex, LERP(u), LERP(v), LERP(r), LERP(g), LERP(b), LERP(a), LERP(sr), LERP(sg), LERP(sb));
#undef LERP
        }
    }
}

static void line(Soft *s, const RasterVtx *p, const RasterVtx *q, bool use_depth) {
    const float dx = q->x - p->x, dy = q->y - p->y;
    const int n = (int)ceilf(max_f(fabsf(dx), fabsf(dy)));
    if (n <= 0) return;
    for (int k = 0; k < n; k++) {
        const float t = ((float)k + 0.5f) / (float)n;
        const int x = (int)floorf(p->x + dx * t), y = (int)floorf(p->y + dy * t);
        if (x < s->cx0 || x >= s->cx1 || y < s->cy0 || y >= s->cy1) continue;
        const size_t i = index_of(s, x, y);
        if (use_depth) {
            const float z = p->z + (q->z - p->z) * t;
            if (!(z < s->depth[i])) continue;
            s->depth[i] = z;
        }
#define LERP(m) (p->m + (q->m - p->m) * t)
        shade(s, i, NULL, 0, 0, LERP(r), LERP(g), LERP(b), LERP(a), LERP(sr), LERP(sg), LERP(sb));
#undef LERP
    }
}

static RasterVtx raster_of(const NativeVtx2D *v) {
    const RasterVtx r = {v->x, v->y, 0, 1, v->u, v->v, v->r, v->g, v->b, v->a, 0, 0, 0};
    return r;
}

// The renderer's sink: every primitive the base renderer builds.
static void sink_draw(void *user, unsigned texture, const NativeVtx2D *verts, int count, int mode) {
    Soft *s = (Soft *)user;
    if (mode == 4) {  // GL_TRIANGLES
        const SoftTexture *tex = find_texture(s, texture);
        for (int i = 0; i + 2 < count; i += 3) {
            const RasterVtx a = raster_of(&verts[i]), b = raster_of(&verts[i + 1]), c = raster_of(&verts[i + 2]);
            triangle(s, &a, &b, &c, tex, false);
        }
    } else if (mode == 1) {  // GL_LINES
        for (int i = 0; i + 1 < count; i += 2) {
            const RasterVtx a = raster_of(&verts[i]), b = raster_of(&verts[i + 1]);
            line(s, &a, &b, false);
        }
    } else if (mode == 2) {  // GL_LINE_LOOP
        for (int i = 0; i < count && count >= 2; i++) {
            const RasterVtx a = raster_of(&verts[i]), b = raster_of(&verts[(i + 1) % count]);
            line(s, &a, &b, false);
        }
    }
}

static unsigned char *read_top_down(Soft *s, int width, int height) {
    unsigned char *out = (unsigned char *)calloc((size_t)width * (size_t)height, 4);
    for (int y = 0; y < min_i(height, s->h); y++) {
        for (int x = 0; x < min_i(width, s->w); x++) {
            const uint32_t p = s->px[index_of(s, x, y)] | 0xFF000000u;  // opaque, as GL's readback path makes it
            memcpy(out + ((size_t)y * (size_t)width + (size_t)x) * 4, &p, 4);
        }
    }
    return out;
}

static void sw_begin_drawing(GfxRenderer2DBackend *self) {
    Soft *s = soft_of(self);
    int w = 0, h = 0;
    gfx_native_context_framebuffer_size(s->ctx, &w, &h);
    w = max_i(w, 0);
    h = max_i(h, 0);
    if (w != s->screen_w || h != s->screen_h) {
        s->screen_w = w;
        s->screen_h = h;
        const size_t n = (size_t)w * (size_t)h;
        array_resize(&s->screen, n);
        array_resize(&s->screen_depth, n);
        const uint32_t black = pack(0, 0, 0, 255);
        for (size_t i = 0; i < n; i++) {
            s->screen.items[i] = black;
            s->screen_depth.items[i] = 1.0f;
        }
    }
    bind_screen(s);
}

static void sw_end_drawing(GfxRenderer2DBackend *self) {
    Soft *s = soft_of(self);
    gfx_native_context_present_pixels(s->ctx, s->screen.items, s->screen_w, s->screen_h);
}

static void sw_flush_batch(GfxNativeRenderer2D *self) { (void)self; }

static void sw_set_texture_filter(GfxNativeRenderer2D *self, GfxTexture2D texture, GfxTextureFilter filter) {
    SoftTexture *t = (SoftTexture *)intmap_get(&soft_of(&self->base)->textures, texture.id);
    if (t) t->nearest = filter == GFX_TEXTURE_FILTER_POINT;
}

static void sw_clear_background(GfxRenderer2DBackend *self, GfxColor color) {
    // Like glClear: the colour as is (no blending), depth back to 1,
    // inside the scissor when one is on.
    Soft *s = soft_of(self);
    const uint32_t c = pack(color.r, color.g, color.b, color.a);
    const int n = s->cx1 - s->cx0;
    if (n <= 0) return;
    // The first row filled, then copied into the rest: memcpy is far faster
    // than a per-pixel store loop, and this runs over the whole window
    // every frame.
    const size_t first = s->cy0 < s->cy1 ? index_of(s, s->cx0, s->cy0) : 0;
    for (int y = s->cy0; y < s->cy1; y++) {
        const size_t i = index_of(s, s->cx0, y);
        if (y == s->cy0) {
            for (int x = 0; x < n; x++) s->px[i + (size_t)x] = c;
            if (s->depth != NULL)
                for (int x = 0; x < n; x++) s->depth[i + (size_t)x] = 1.0f;
            continue;
        }
        memcpy(s->px + i, s->px + first, (size_t)n * sizeof *s->px);
        if (s->depth != NULL) memcpy(s->depth + i, s->depth + first, (size_t)n * sizeof *s->depth);
    }
}

static void sw_begin_scissor_mode(GfxRenderer2DBackend *self, int x, int y, int width, int height) {
    Soft *s = soft_of(self);
    s->scissor = true;
    s->sx = x;
    s->sy = y;
    s->sw = width;
    s->sh = height;
    update_clip(s);
}

static void sw_end_scissor_mode(GfxRenderer2DBackend *self) {
    Soft *s = soft_of(self);
    s->scissor = false;
    update_clip(s);
}

static void sw_draw_rectangle(GfxRenderer2DBackend *self, int x, int y, int width, int height, GfxColor color) {
    fill_rect(soft_of(self), (float)x, (float)y, (float)(x + width), (float)(y + height), color);
}

static void sw_draw_rectangle_rec(GfxRenderer2DBackend *self, GfxRectangle rec, GfxColor color) {
    fill_rect(soft_of(self), rec.x, rec.y, rec.x + rec.width, rec.y + rec.height, color);
}

static void sw_draw_texture_pro(GfxRenderer2DBackend *self, GfxTexture2D texture, GfxRectangle source, GfxRectangle dest,
                                GfxVector2 origin, float rotation, GfxColor tint) {
    Soft *s = soft_of(self);
    const SoftTexture *t = find_texture(s, texture.id);
    if (t == NULL || texture.width <= 0 || texture.height <= 0) return;
    const float tw = (float)texture.width, th = (float)texture.height;
    const float u0 = source.x / tw, v0 = source.y / th;
    const float u1 = (source.x + source.width) / tw, v1 = (source.y + source.height) / th;
    if (rotation == 0.0f) {
        const float x0 = dest.x - origin.x, y0 = dest.y - origin.y;
        blit(s, t, x0, y0, x0 + dest.width, y0 + dest.height, u0, v0, u1, v1, tint);
        return;
    }
    const float rad = rotation * GFX_DEG2RAD, c = cosf(rad), sn = sinf(rad);
    const float tr = (float)tint.r / 255.0f, tg = (float)tint.g / 255.0f, tb = (float)tint.b / 255.0f, ta = (float)tint.a / 255.0f;
#define CORNER(X, Y, U, V) {dest.x + (X) * c - (Y) * sn, dest.y + (X) * sn + (Y) * c, 0, 1, (U), (V), tr, tg, tb, ta, 0, 0, 0}
    const float x0 = -origin.x, y0 = -origin.y, x1 = dest.width - origin.x, y1 = dest.height - origin.y;
    const RasterVtx p0 = CORNER(x0, y0, u0, v0), p1 = CORNER(x1, y0, u1, v0), p2 = CORNER(x1, y1, u1, v1), p3 = CORNER(x0, y1, u0, v1);
#undef CORNER
    triangle(s, &p0, &p1, &p2, t, false);
    triangle(s, &p0, &p2, &p3, t, false);
}

static SoftTexture *new_texture(Soft *s, unsigned id) {
    bool added = false;
    SoftTexture *t = (SoftTexture *)intmap_put(&s->textures, id, &added);
    memset(t, 0, sizeof *t);
    return t;
}

static GfxTexture2D sw_load_texture_from_image(GfxRenderer2DBackend *self, GfxImage image) {
    Soft *s = soft_of(self);
    if (image.data == NULL || image.width <= 0 || image.height <= 0) {
        const GfxTexture2D none = {0, 0, 0, 1, 0};
        return none;
    }
    const unsigned id = s->next_texture++;
    SoftTexture *t = new_texture(s, id);
    t->w = image.width;
    t->h = image.height;
    const size_t n = (size_t)t->w * (size_t)t->h;
    if (image.format == GFX_PIXEL_FORMAT_ALPHA_WHITE) {
        t->alpha_only = true;
        array_resize(&t->alpha, n);
        memcpy(t->alpha.items, image.data, n);
    } else {
        array_resize(&t->rgba, n);
        memcpy(t->rgba.items, image.data, n * 4);
    }
    const GfxTexture2D tex = {id, image.width, image.height, 1, image.format};
    return tex;
}

static void sw_update_texture(GfxRenderer2DBackend *self, GfxTexture2D texture, const void *pixels) {
    SoftTexture *t = find_texture(soft_of(self), texture.id);
    if (t == NULL || pixels == NULL) return;
    const size_t n = (size_t)t->w * (size_t)t->h;
    t->alpha_only = false;
    array_free(&t->alpha);
    array_resize(&t->rgba, n);
    memcpy(t->rgba.items, pixels, n * 4);
}

static void erase_texture(Soft *s, unsigned id) {
    SoftTexture t;
    if (intmap_remove(&s->textures, id, &t)) soft_texture_free(&t);
}

static void sw_unload_texture(GfxRenderer2DBackend *self, GfxTexture2D texture) { erase_texture(soft_of(self), texture.id); }

static GfxRenderTexture2D sw_load_render_texture(GfxRenderer2DBackend *self, int width, int height) {
    Soft *s = soft_of(self);
    width = max_i(width, 1);
    height = max_i(height, 1);
    const unsigned tex_id = s->next_texture++;
    SoftTexture *t = new_texture(s, tex_id);
    t->w = width;
    t->h = height;
    t->repeat = true;
    array_resize(&t->rgba, (size_t)width * (size_t)height);
    memset(t->rgba.items, 0, (size_t)width * (size_t)height * sizeof(uint32_t));
    const unsigned id = s->next_target++;
    bool added = false;
    SoftTarget *target = (SoftTarget *)intmap_put(&s->targets, id, &added);
    memset(target, 0, sizeof *target);
    target->texture = tex_id;
    array_resize(&target->depth, (size_t)width * (size_t)height);
    for (size_t i = 0; i < target->depth.len; i++) target->depth.items[i] = 1.0f;
    GfxRenderTexture2D rt;
    rt.id = id;
    const GfxTexture2D color = {tex_id, width, height, 1, GFX_PIXEL_FORMAT_R8G8B8A8};
    const GfxTexture2D depth = {id, width, height, 1, 0};
    rt.texture = color;
    rt.depth = depth;
    return rt;
}

static void sw_unload_render_texture(GfxRenderer2DBackend *self, GfxRenderTexture2D target) {
    Soft *s = soft_of(self);
    SoftTarget t;
    if (!intmap_remove(&s->targets, target.id, &t)) return;
    erase_texture(s, t.texture);
    array_free(&t.depth);
}

static void sw_begin_texture_mode(GfxRenderer2DBackend *self, GfxRenderTexture2D target) {
    Soft *s = soft_of(self);
    SoftTarget *tg = (SoftTarget *)intmap_get(&s->targets, target.id);
    if (tg == NULL) return;
    // (std::unordered_map::operator[]: a missing texture comes back empty.)
    SoftTexture *t = find_texture(s, tg->texture);
    if (t == NULL) t = new_texture(s, tg->texture);
    s->px = t->rgba.items;
    s->depth = tg->depth.items;
    s->w = t->w;
    s->h = t->h;
    s->flip = true;
    update_clip(s);
}

static void sw_end_texture_mode(GfxRenderer2DBackend *self) { bind_screen(soft_of(self)); }

static GfxImage sw_load_image_from_texture(GfxRenderer2DBackend *self, GfxTexture2D texture) {
    const SoftTexture *t = find_texture(soft_of(self), texture.id);
    if (t == NULL) {
        const GfxImage none = {NULL, 0, 0, 1, 0};
        return none;
    }
    const size_t n = (size_t)t->w * (size_t)t->h;
    unsigned char *data = (unsigned char *)malloc(n * 4);
    for (size_t i = 0; i < n; i++) {
        const uint32_t p = t->alpha_only ? pack(255, 255, 255, t->alpha.items[i]) : t->rgba.items[i];
        memcpy(data + i * 4, &p, 4);
    }
    const GfxImage img = {data, t->w, t->h, 1, GFX_PIXEL_FORMAT_R8G8B8A8};
    return img;
}

static GfxImage sw_load_image_from_screen(GfxRenderer2DBackend *self) {
    Soft *s = soft_of(self);
    const GfxImage img = {read_top_down(s, s->w, s->h), s->w, s->h, 1, GFX_PIXEL_FORMAT_R8G8B8A8};
    return img;
}

static unsigned char *sw_read_screen_pixels(GfxRenderer2DBackend *self, int width, int height) {
    return read_top_down(soft_of(self), width, height);
}

void gfx_software2d_raster_triangle(GfxNativeRenderer2D *r, const GfxRasterVtx *a, const GfxRasterVtx *b, const GfxRasterVtx *c,
                                    unsigned texture, bool depth) {
    Soft *s = (Soft *)r->ext;
    triangle(s, a, b, c, find_texture(s, texture), depth && s->depth != NULL);
}

void gfx_software2d_raster_line(GfxNativeRenderer2D *r, const GfxRasterVtx *a, const GfxRasterVtx *b, bool depth) {
    Soft *s = (Soft *)r->ext;
    line(s, a, b, depth && s->depth != NULL);
}

void gfx_software2d_target_size(GfxNativeRenderer2D *r, int *w, int *h) {
    const Soft *s = (const Soft *)r->ext;
    *w = s->w;
    *h = s->h;
}

static GfxNativeRenderer2DOps g_soft_ops;
static bool g_soft_ops_ready = false;

GfxNativeRenderer2D *gfx_software_renderer2d_new(GfxNativeContext *ctx) {
    if (!g_soft_ops_ready) {
        // The GL renderer's ops, with these overridden: everything else
        // (rounded rectangles, rings, thick lines, images) is its geometry,
        // drawn through the sink below.
        g_soft_ops = *gfx_native_renderer2d_ops();
        g_soft_ops.base.begin_drawing = sw_begin_drawing;
        g_soft_ops.base.end_drawing = sw_end_drawing;
        g_soft_ops.base.clear_background = sw_clear_background;
        g_soft_ops.base.begin_scissor_mode = sw_begin_scissor_mode;
        g_soft_ops.base.end_scissor_mode = sw_end_scissor_mode;
        g_soft_ops.base.draw_rectangle = sw_draw_rectangle;
        g_soft_ops.base.draw_rectangle_rec = sw_draw_rectangle_rec;
        g_soft_ops.base.draw_texture_pro = sw_draw_texture_pro;
        g_soft_ops.base.load_texture_from_image = sw_load_texture_from_image;
        g_soft_ops.base.update_texture = sw_update_texture;
        g_soft_ops.base.unload_texture = sw_unload_texture;
        g_soft_ops.base.load_render_texture = sw_load_render_texture;
        g_soft_ops.base.unload_render_texture = sw_unload_render_texture;
        g_soft_ops.base.begin_texture_mode = sw_begin_texture_mode;
        g_soft_ops.base.end_texture_mode = sw_end_texture_mode;
        g_soft_ops.base.load_image_from_texture = sw_load_image_from_texture;
        g_soft_ops.base.load_image_from_screen = sw_load_image_from_screen;
        g_soft_ops.base.read_screen_pixels = sw_read_screen_pixels;
        g_soft_ops.flush_batch = sw_flush_batch;
        g_soft_ops.set_texture_filter = sw_set_texture_filter;
        g_soft_ops_ready = true;
    }
    GfxNativeRenderer2D *r = gfx_native_renderer2d_new(ctx, &g_soft_ops);
    Soft *s = (Soft *)xcalloc(1, sizeof *s);
    s->ctx = ctx;
    intmap_init(&s->textures, sizeof(SoftTexture));
    s->next_texture = 1;
    intmap_init(&s->targets, sizeof(SoftTarget));
    s->next_target = 1;
    r->ext = s;
    gfx_native_renderer2d_set_sink(r, sink_draw, s);
    return r;
}

// ---------------------------------------------------------------------------
// 3D
// ---------------------------------------------------------------------------

// A vertex after the vertex stage: clip-space position plus what the
// fragment stage interpolates.
typedef struct ClipVtx {
    float x, y, z, w;
    float u, v, r, g, b, a, sr, sg, sb;
} ClipVtx;

static ClipVtx lerp_clip(const ClipVtx *p, const ClipVtx *q, float t) {
    ClipVtx o;
    const float *ps = &p->x, *qs = &q->x;
    float *os = &o.x;
    for (int i = 0; i < 13; i++) os[i] = ps[i] + (qs[i] - ps[i]) * t;
    return o;
}

static float near_dist(const ClipVtx *v) { return v->z + v->w; }  // >= 0 inside GL's near plane

static ClipVtx transform(const GfxMatrix *m, GfxVector3 p) {
    ClipVtx o;
    memset(&o, 0, sizeof o);
    o.x = m->m0 * p.x + m->m4 * p.y + m->m8 * p.z + m->m12;
    o.y = m->m1 * p.x + m->m5 * p.y + m->m9 * p.z + m->m13;
    o.z = m->m2 * p.x + m->m6 * p.y + m->m10 * p.z + m->m14;
    o.w = m->m3 * p.x + m->m7 * p.y + m->m11 * p.z + m->m15;
    return o;
}

typedef struct FallbackNormals {
    float *normals;  // malloc'd, vertexCount * 3
} FallbackNormals;

typedef struct Soft3D {
    GfxNativeContext *ctx;
    GfxNativeRenderer2D *r2d;

    GfxMatrix view;
    GfxMatrix proj;
    GfxVector3 camera_pos;
    struct {
        GfxMatrix *items;
        size_t len, cap;
    } stack;
    bool depth_test;  // between BeginMode3D and EndMode3D
    bool wire;
    bool unlit;
    struct {
        GfxSceneLight *items;
        size_t len, cap;
    } lights;

    // Normals UploadMesh computed for meshes that came without any.
    IntMap fallback_normals;  // vaoId -> FallbackNormals
    unsigned next_mesh;
} Soft3D;

static Soft3D *soft3d_of(GfxRenderer3DBackend *self) { return (Soft3D *)((GfxNativeRenderer3D *)(void *)self)->ext; }

static GfxMatrix *s3_top(Soft3D *s) { return &s->stack.items[s->stack.len - 1]; }

static void s3_set_lights(Soft3D *s, const GfxSceneLight *in, int count) {
    array_clear(&s->lights);
    if (in == NULL || count <= 0) {
        // The GL renderer's legacy key light, for scenes with none.
        array_push(&s->lights, gfx_native3d_legacy_key_light());
        return;
    }
    for (int i = 0; i < min_i(count, 8); i++) {
        GfxSceneLight l = in[i];
        if (l.type == GFX_LIGHT_TYPE_DIRECTIONAL) l.direction_or_position = gfx_vector3_normalize(l.direction_or_position);
        array_push(&s->lights, l);
    }
}

static GfxMatrix s3_mvp(Soft3D *s, GfxMatrix model) {
    return gfx_matrix_multiply(gfx_matrix_multiply(model, *s3_top(s)), gfx_matrix_multiply(s->view, s->proj));
}

static RasterVtx to_screen(const Soft3D *s, const ClipVtx *c) {
    int w = 0, h = 0;
    gfx_software2d_target_size(s->r2d, &w, &h);
    const float iw = 1.0f / c->w;
    const float nx = c->x * iw, ny = c->y * iw, nz = c->z * iw;
    const RasterVtx out = {(nx * 0.5f + 0.5f) * (float)w,
                           (float)h - (ny * 0.5f + 0.5f) * (float)h,
                           nz * 0.5f + 0.5f,
                           iw,
                           c->u,
                           c->v,
                           c->r,
                           c->g,
                           c->b,
                           c->a,
                           c->sr,
                           c->sg,
                           c->sb};
    return out;
}

// Clips against the near plane (the only one that matters for
// correctness -- everything else is clipped per pixel), then fills.
static void s3_triangle(Soft3D *s, const ClipVtx *a, const ClipVtx *b, const ClipVtx *c, unsigned texture) {
    const ClipVtx in[3] = {*a, *b, *c};
    ClipVtx poly[4];
    int n = 0;
    for (int i = 0; i < 3; i++) {
        const ClipVtx *p = &in[i], *q = &in[(i + 1) % 3];
        const float dp = near_dist(p), dq = near_dist(q);
        if (dp >= 0.0f) poly[n++] = *p;
        if ((dp >= 0.0f) != (dq >= 0.0f)) poly[n++] = lerp_clip(p, q, dp / (dp - dq));
    }
    if (n < 3) return;
    RasterVtx sv[4];
    for (int i = 0; i < n; i++) sv[i] = to_screen(s, &poly[i]);
    if (s->wire) {
        for (int i = 0; i < n; i++) gfx_software2d_raster_line(s->r2d, &sv[i], &sv[(i + 1) % n], s->depth_test);
        return;
    }
    for (int i = 1; i + 1 < n; i++) gfx_software2d_raster_triangle(s->r2d, &sv[0], &sv[i], &sv[i + 1], texture, s->depth_test);
}

static void s3_line(Soft3D *s, ClipVtx p, ClipVtx q) {
    const float dp = near_dist(&p), dq = near_dist(&q);
    if (dp < 0.0f && dq < 0.0f) return;
    if (dp < 0.0f) p = lerp_clip(&p, &q, dp / (dp - dq));
    else if (dq < 0.0f) q = lerp_clip(&p, &q, dp / (dp - dq));
    const RasterVtx a = to_screen(s, &p), b = to_screen(s, &q);
    gfx_software2d_raster_line(s->r2d, &a, &b, s->depth_test);
}

static ClipVtx flat_vertex(const GfxMatrix *mvp, GfxVector3 p, GfxColor color) {
    ClipVtx v = transform(mvp, p);
    v.r = (float)color.r / 255.0f;
    v.g = (float)color.g / 255.0f;
    v.b = (float)color.b / 255.0f;
    v.a = (float)color.a / 255.0f;
    return v;
}

// The flat shader: a uniform colour, no lighting (gizmos, grid, boxes).
static void s3_flat_tris(Soft3D *s, const GfxVec3Array *verts, GfxColor color) {
    const GfxMatrix mvp = s3_mvp(s, gfx_matrix_identity());
    for (size_t i = 0; i + 2 < verts->len; i += 3) {
        const ClipVtx a = flat_vertex(&mvp, verts->items[i], color), b = flat_vertex(&mvp, verts->items[i + 1], color),
                      c = flat_vertex(&mvp, verts->items[i + 2], color);
        s3_triangle(s, &a, &b, &c, 0);
    }
}

static void s3_flat_lines(Soft3D *s, const GfxVec3Array *verts, GfxColor color) {
    const GfxMatrix mvp = s3_mvp(s, gfx_matrix_identity());
    for (size_t i = 0; i + 1 < verts->len; i += 2) s3_line(s, flat_vertex(&mvp, verts->items[i], color), flat_vertex(&mvp, verts->items[i + 1], color));
}

static void s3_begin_mode_3d(GfxRenderer3DBackend *self, GfxCamera3D camera, int render_width, int render_height) {
    Soft3D *s = soft3d_of(self);
    int w = render_width, h = render_height;
    if (w <= 0 || h <= 0) gfx_native_context_framebuffer_size(s->ctx, &w, &h);
    const float aspect = h != 0 ? (float)w / (float)h : 1.0f;
    s->view = gfx_matrix_look_at(camera.position, camera.target, camera.up);
    s->proj = gfx_matrix_perspective(camera.fovy * GFX_DEG2RAD, aspect, 0.05f, 4000.0f);
    s->camera_pos = camera.position;
    s->depth_test = true;
}

static void s3_end_mode_3d(GfxRenderer3DBackend *self) { soft3d_of(self)->depth_test = false; }

static void s3_draw_grid(GfxRenderer3DBackend *self, int slices, float spacing) {
    GfxVec3Array verts = {NULL, 0, 0};
    gfx_native3d_grid_lines(&verts, slices, spacing);
    const GfxColor grey = {130, 130, 130, 255};
    s3_flat_lines(soft3d_of(self), &verts, grey);
    array_free(&verts);
}

static void s3_draw_line_3d(GfxRenderer3DBackend *self, GfxVector3 start, GfxVector3 end, GfxColor color) {
    GfxVector3 pts[2] = {start, end};
    const GfxVec3Array verts = {pts, 2, 2};
    s3_flat_lines(soft3d_of(self), &verts, color);
}

static void s3_draw_cube(GfxRenderer3DBackend *self, GfxVector3 position, float width, float height, float length, GfxColor color) {
    GfxVec3Array verts = {NULL, 0, 0};
    gfx_native3d_append_cube_tris(&verts, position, width * 0.5f, height * 0.5f, length * 0.5f);
    s3_flat_tris(soft3d_of(self), &verts, color);
    array_free(&verts);
}

static void s3_draw_sphere(GfxRenderer3DBackend *self, GfxVector3 center, float radius, GfxColor color) {
    GfxVec3Array verts = {NULL, 0, 0};
    gfx_native3d_append_sphere_tris(&verts, center, radius);
    s3_flat_tris(soft3d_of(self), &verts, color);
    array_free(&verts);
}

static void s3_draw_cylinder_ex(GfxRenderer3DBackend *self, GfxVector3 start, GfxVector3 end, float start_radius, float end_radius,
                                int sides, GfxColor color) {
    GfxVec3Array verts = {NULL, 0, 0};
    gfx_native3d_append_cylinder_tris(&verts, start, end, start_radius, end_radius, sides);
    s3_flat_tris(soft3d_of(self), &verts, color);
    array_free(&verts);
}

static void s3_draw_bounding_box(GfxRenderer3DBackend *self, GfxBoundingBox box, GfxColor color) {
    GfxVec3Array verts = {NULL, 0, 0};
    gfx_native3d_box_lines(&verts, box);
    s3_flat_lines(soft3d_of(self), &verts, color);
    array_free(&verts);
}

static void s3_unload_mesh(GfxRenderer3DBackend *self, GfxMesh mesh) {
    FallbackNormals gone;
    if (intmap_remove(&soft3d_of(self)->fallback_normals, mesh.vaoId, &gone)) free(gone.normals);
    free(mesh.vertices);
    free(mesh.texcoords);
    free(mesh.normals);
    free(mesh.tangents);
    free(mesh.colors);
    free(mesh.indices);
}

static void s3_upload_mesh(GfxRenderer3DBackend *self, GfxMesh *mesh, bool dynamic) {
    (void)dynamic;
    // Nothing to upload: DrawMesh reads the mesh's own arrays, which stay
    // valid for its lifetime (GetRayCollisionMesh relies on that too).
    // vaoId just has to be non-zero, as "uploaded".
    Soft3D *s = soft3d_of(self);
    const unsigned id = s->next_mesh++;
    mesh->vaoId = id;
    if (mesh->normals == NULL && mesh->vertices != NULL) {
        bool added = false;
        FallbackNormals *f = (FallbackNormals *)intmap_put(&s->fallback_normals, id, &added);
        if (!added) free(f->normals);
        f->normals = gfx_native3d_fallback_normals(mesh);
    }
}

static float clamp_f(float v, float lo, float hi) { return v < lo ? lo : (hi < v ? hi : v); }

static void s3_draw_mesh(GfxRenderer3DBackend *self, GfxMesh mesh, GfxMaterial material, GfxMatrix xform) {
    if (mesh.vaoId == 0 || mesh.vertices == NULL || mesh.vertexCount <= 0) return;
    Soft3D *s = soft3d_of(self);
    const GfxMatrix model = gfx_matrix_multiply(xform, *s3_top(s));
    const GfxMatrix mvp = gfx_matrix_multiply(model, gfx_matrix_multiply(s->view, s->proj));
    const GfxMatrix inv = gfx_matrix_invert(model);  // normals: transpose(inverse(model 3x3))

    GfxColor tint = GFX_WHITE_INIT;
    unsigned texture = 0;
    float roughness = 0.5f, metallic = 0.0f;
    if (material.maps != NULL) {
        tint = material.maps[GFX_MATERIAL_MAP_ALBEDO].color;
        texture = material.maps[GFX_MATERIAL_MAP_ALBEDO].texture.id;
        roughness = material.maps[GFX_MATERIAL_MAP_ROUGHNESS].value;
        metallic = material.maps[GFX_MATERIAL_MAP_METALNESS].value;
    }
    roughness = clamp_f(roughness, 0.04f, 1.0f);
    const float shininess = 128.0f + (4.0f - 128.0f) * roughness;

    const float *normals = mesh.normals;
    if (normals == NULL) {
        const FallbackNormals *f = (const FallbackNormals *)intmap_get(&s->fallback_normals, mesh.vaoId);
        if (f != NULL) normals = f->normals;
    }

    // Vertex stage, once per vertex: position, and the GL fragment
    // shader's lighting evaluated here (Gouraud) as a multiplier on the
    // texture (diffuse + ambient) plus an added specular term.
    ClipVtx *out = (ClipVtx *)xcalloc((size_t)mesh.vertexCount, sizeof(ClipVtx));
    for (int i = 0; i < mesh.vertexCount; i++) {
        const GfxVector3 p = {mesh.vertices[i * 3], mesh.vertices[i * 3 + 1], mesh.vertices[i * 3 + 2]};
        ClipVtx *v = &out[i];
        *v = transform(&mvp, p);
        v->u = mesh.texcoords != NULL ? mesh.texcoords[i * 2] : 0.0f;
        v->v = mesh.texcoords != NULL ? mesh.texcoords[i * 2 + 1] : 0.0f;
        float br = (float)tint.r / 255.0f, bg = (float)tint.g / 255.0f, bb = (float)tint.b / 255.0f, ba = (float)tint.a / 255.0f;
        if (mesh.colors != NULL) {
            br *= (float)mesh.colors[i * 4] / 255.0f;
            bg *= (float)mesh.colors[i * 4 + 1] / 255.0f;
            bb *= (float)mesh.colors[i * 4 + 2] / 255.0f;
            ba *= (float)mesh.colors[i * 4 + 3] / 255.0f;
        }
        v->a = ba;
        v->sr = v->sg = v->sb = 0.0f;
        if (s->unlit) {
            v->r = br;
            v->g = bg;
            v->b = bb;
            continue;
        }
        GfxVector3 n = {0, 1, 0};
        if (normals != NULL) {
            const float nx = normals[i * 3], ny = normals[i * 3 + 1], nz = normals[i * 3 + 2];
            const GfxVector3 t = {inv.m0 * nx + inv.m1 * ny + inv.m2 * nz, inv.m4 * nx + inv.m5 * ny + inv.m6 * nz,
                                  inv.m8 * nx + inv.m9 * ny + inv.m10 * nz};
            n = gfx_vector3_normalize(t);
        }
        const GfxVector3 world = gfx_vector3_transform(p, model);
        const GfxVector3 view_dir = gfx_vector3_normalize(gfx_vector3_subtract(s->camera_pos, world));
        const float spec_r = 0.04f + (br - 0.04f) * metallic, spec_g = 0.04f + (bg - 0.04f) * metallic,
                    spec_b = 0.04f + (bb - 0.04f) * metallic;
        float dr = (1.0f - metallic) * 0.35f, dg = dr, db = dr;
        for (size_t li = 0; li < s->lights.len; li++) {
            const GfxSceneLight *l = &s->lights.items[li];
            GfxVector3 ldir;
            float atten = 1.0f;
            if (l->type == GFX_LIGHT_TYPE_POINT) {
                const GfxVector3 to_light = gfx_vector3_subtract(l->direction_or_position, world);
                const float dist = gfx_vector3_length(to_light);
                if (dist > 0.0001f) {
                    ldir = gfx_vector3_scale(to_light, 1.0f / dist);
                } else {
                    const GfxVector3 up = {0, 1, 0};
                    ldir = up;
                }
                atten = clamp_f(1.0f - dist / max_f(l->range, 0.0001f), 0.0f, 1.0f);
            } else {
                ldir = l->direction_or_position;
            }
            const GfxVector3 half = gfx_vector3_normalize(gfx_vector3_add(ldir, view_dir));
            const float ndotl = max_f(gfx_vector3_dot_product(n, ldir), 0.0f);
            const float ndoth = max_f(gfx_vector3_dot_product(n, half), 0.0f);
            const float spec = powf(ndoth, shininess) * ndotl;
            const float lr = l->color.x * l->intensity * atten, lg = l->color.y * l->intensity * atten, lb = l->color.z * l->intensity * atten;
            const float diffuse = (1.0f - metallic) * 0.65f * ndotl;
            dr += diffuse * lr;
            dg += diffuse * lg;
            db += diffuse * lb;
            v->sr += spec_r * spec * lr;
            v->sg += spec_g * spec * lg;
            v->sb += spec_b * spec * lb;
        }
        v->r = br * dr;
        v->g = bg * dg;
        v->b = bb * db;
    }

    const int tris = mesh.indices != NULL ? mesh.triangleCount : mesh.vertexCount / 3;
    for (int t = 0; t < tris; t++) {
        unsigned i0, i1, i2;
        if (mesh.indices != NULL) {
            i0 = mesh.indices[t * 3];
            i1 = mesh.indices[t * 3 + 1];
            i2 = mesh.indices[t * 3 + 2];
        } else {
            i0 = (unsigned)(t * 3);
            i1 = i0 + 1;
            i2 = i0 + 2;
        }
        const unsigned count = (unsigned)mesh.vertexCount;
        if (i0 >= count || i1 >= count || i2 >= count) continue;
        s3_triangle(s, &out[i0], &out[i1], &out[i2], texture);
    }
    free(out);
}

static void s3_enable_wire_mode(GfxRenderer3DBackend *self) { soft3d_of(self)->wire = true; }
static void s3_disable_wire_mode(GfxRenderer3DBackend *self) { soft3d_of(self)->wire = false; }
static void s3_set_unlit_mode(GfxRenderer3DBackend *self, bool unlit) { soft3d_of(self)->unlit = unlit; }
static void s3_set_scene_lights(GfxRenderer3DBackend *self, const GfxSceneLight *lights, int count) {
    s3_set_lights(soft3d_of(self), lights, count);
}

// No shadow maps on the CPU: the pass is accepted and skipped.
static void s3_begin_shadow_pass(GfxRenderer3DBackend *self, GfxVector3 light_dir, GfxVector3 scene_min, GfxVector3 scene_max) {
    (void)self;
    (void)light_dir;
    (void)scene_min;
    (void)scene_max;
}
static void s3_draw_mesh_shadow(GfxRenderer3DBackend *self, GfxMesh mesh, GfxMatrix xform) {
    (void)self;
    (void)mesh;
    (void)xform;
}
static void s3_end_shadow_pass(GfxRenderer3DBackend *self) { (void)self; }

static void s3_push_matrix(GfxRenderer3DBackend *self) {
    Soft3D *s = soft3d_of(self);
    const GfxMatrix top = *s3_top(s);
    array_push(&s->stack, top);
}
static void s3_pop_matrix(GfxRenderer3DBackend *self) {
    Soft3D *s = soft3d_of(self);
    if (s->stack.len > 1) s->stack.len--;
}
static void s3_translate_matrix(GfxRenderer3DBackend *self, float x, float y, float z) {
    Soft3D *s = soft3d_of(self);
    *s3_top(s) = gfx_matrix_multiply(gfx_matrix_translate(x, y, z), *s3_top(s));
}
static void s3_mult_matrix(GfxRenderer3DBackend *self, const float *matrix_16_column_major) {
    Soft3D *s = soft3d_of(self);
    GfxMatrix m;
    memcpy(&m, matrix_16_column_major, sizeof(float) * 16);
    *s3_top(s) = gfx_matrix_multiply(m, *s3_top(s));
}

static GfxRenderer3DBackendOps g_soft3d_ops;
static bool g_soft3d_ops_ready = false;

GfxNativeRenderer3D *gfx_software_renderer3d_new(GfxNativeContext *ctx, GfxNativeRenderer2D *r2d) {
    if (!g_soft3d_ops_ready) {
        // The GL renderer's ops (model loading, mesh generation, picking,
        // ray tests), with every drawing and state op replaced.
        g_soft3d_ops = *gfx_native_renderer3d_ops();
        g_soft3d_ops.begin_mode_3d = s3_begin_mode_3d;
        g_soft3d_ops.end_mode_3d = s3_end_mode_3d;
        g_soft3d_ops.draw_grid = s3_draw_grid;
        g_soft3d_ops.draw_line_3d = s3_draw_line_3d;
        g_soft3d_ops.draw_cube = s3_draw_cube;
        g_soft3d_ops.draw_sphere = s3_draw_sphere;
        g_soft3d_ops.draw_cylinder_ex = s3_draw_cylinder_ex;
        g_soft3d_ops.draw_bounding_box = s3_draw_bounding_box;
        g_soft3d_ops.unload_mesh = s3_unload_mesh;
        g_soft3d_ops.upload_mesh = s3_upload_mesh;
        g_soft3d_ops.draw_mesh = s3_draw_mesh;
        g_soft3d_ops.enable_wire_mode = s3_enable_wire_mode;
        g_soft3d_ops.disable_wire_mode = s3_disable_wire_mode;
        g_soft3d_ops.set_unlit_mode = s3_set_unlit_mode;
        g_soft3d_ops.set_scene_lights = s3_set_scene_lights;
        g_soft3d_ops.begin_shadow_pass = s3_begin_shadow_pass;
        g_soft3d_ops.draw_mesh_shadow = s3_draw_mesh_shadow;
        g_soft3d_ops.end_shadow_pass = s3_end_shadow_pass;
        g_soft3d_ops.push_matrix = s3_push_matrix;
        g_soft3d_ops.pop_matrix = s3_pop_matrix;
        g_soft3d_ops.translate_matrix = s3_translate_matrix;
        g_soft3d_ops.mult_matrix = s3_mult_matrix;
        g_soft3d_ops_ready = true;
    }
    GfxNativeRenderer3D *r = gfx_native_renderer3d_new(ctx, &g_soft3d_ops);
    Soft3D *s = (Soft3D *)xcalloc(1, sizeof *s);
    s->ctx = ctx;
    s->r2d = r2d;
    s->view = gfx_matrix_identity();
    s->proj = gfx_matrix_identity();
    array_push(&s->stack, gfx_matrix_identity());
    intmap_init(&s->fallback_normals, sizeof(FallbackNormals));
    s->next_mesh = 1;
    s3_set_lights(s, NULL, 0);
    r->ext = s;
    return r;
}
