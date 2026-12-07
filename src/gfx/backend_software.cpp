// SoftwareRenderer2DBackend / SoftwareRenderer3DBackend: the native
// backend's CPU renderer, used when this machine has no usable OpenGL (no
// libGL, no GLX visual, no 3.3 core context -- see backend_native.cpp's
// InitWindow) or when MEP_RENDERER=software asks for it.
//
// It draws what the GL renderer draws, the same way GL would:
//
//   - The shapes are the GL renderer's own: NativeRenderer2DBackend builds
//     every rounded rectangle, ring and thick line exactly as before and
//     hands the vertices to this file (SetSink) instead of a VBO. The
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

#include "gfx/backend_native_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "gfx/vecmath.h"

namespace gfx {

namespace {

struct SoftTexture {
    int w = 0, h = 0;
    bool alpha_only = false;  // kPixelFormatAlphaWhite: samples as (1, 1, 1, coverage)
    bool nearest = false;     // SetTextureFilter(Point); textures start bilinear, as in GL
    // Render targets wrap (GL's default, which the GL renderer leaves on
    // them); everything else clamps to edge. Callers rely on the wrap:
    // a render texture is drawn flipped with a negative source height,
    // i.e. v running from 0 to -1.
    bool repeat = false;
    std::vector<uint32_t> rgba;
    std::vector<uint8_t> alpha;
};

inline uint32_t Pack(int r, int g, int b, int a) {
    return static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8) | (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(a) << 24);
}

inline int Div255(int x) { return (x + 128 + ((x + 128) >> 8)) >> 8; }

// GL's SRC_ALPHA, ONE_MINUS_SRC_ALPHA on all four channels.
inline uint32_t Blend(uint32_t dst, int r, int g, int b, int a) {
    if (a >= 255) return Pack(r, g, b, 255);
    if (a <= 0) return dst;
    const int ia = 255 - a;
    const int dr = static_cast<int>(dst & 0xFFu), dg = static_cast<int>((dst >> 8) & 0xFFu),
              db = static_cast<int>((dst >> 16) & 0xFFu), da = static_cast<int>(dst >> 24);
    return Pack(Div255(r * a + dr * ia), Div255(g * a + dg * ia), Div255(b * a + db * ia), Div255(a * a + da * ia));
}

inline int ToByte(float v) {
    if (!(v > 0.0f)) return 0;
    if (v >= 1.0f) return 255;
    return static_cast<int>(v * 255.0f + 0.5f);
}

inline void Texel(const SoftTexture &t, int x, int y, int out[4]) {
    const size_t i = static_cast<size_t>(y) * static_cast<size_t>(t.w) + static_cast<size_t>(x);
    if (t.alpha_only) {
        out[0] = out[1] = out[2] = 255;
        out[3] = t.alpha[i];
        return;
    }
    const uint32_t p = t.rgba[i];
    out[0] = static_cast<int>(p & 0xFFu);
    out[1] = static_cast<int>((p >> 8) & 0xFFu);
    out[2] = static_cast<int>((p >> 16) & 0xFFu);
    out[3] = static_cast<int>(p >> 24);
}

// A texel coordinate brought into [0, n): wrapped or clamped.
inline int WrapCoord(int i, int n, bool repeat) {
    if (repeat) {
        i %= n;
        return i < 0 ? i + n : i;
    }
    return std::clamp(i, 0, n - 1);
}

// Nearest or bilinear sampling, 0..255 per channel.
void Sample(const SoftTexture &t, float u, float v, int out[4]) {
    if (t.w <= 0 || t.h <= 0) {
        out[0] = out[1] = out[2] = out[3] = 255;
        return;
    }
    if (t.repeat) {  // keep the float math small on huge coordinates
        u -= std::floor(u);
        v -= std::floor(v);
    }
    if (t.nearest) {
        const int x = WrapCoord(static_cast<int>(std::floor(u * static_cast<float>(t.w))), t.w, t.repeat);
        const int y = WrapCoord(static_cast<int>(std::floor(v * static_cast<float>(t.h))), t.h, t.repeat);
        Texel(t, x, y, out);
        return;
    }
    const float fx = u * static_cast<float>(t.w) - 0.5f, fy = v * static_cast<float>(t.h) - 0.5f;
    const float flx = std::floor(fx), fly = std::floor(fy);
    const int ax = static_cast<int>((fx - flx) * 256.0f), ay = static_cast<int>((fy - fly) * 256.0f);
    const int x0 = WrapCoord(static_cast<int>(flx), t.w, t.repeat), x1 = WrapCoord(static_cast<int>(flx) + 1, t.w, t.repeat);
    const int y0 = WrapCoord(static_cast<int>(fly), t.h, t.repeat), y1 = WrapCoord(static_cast<int>(fly) + 1, t.h, t.repeat);
    if (ax == 0 && ay == 0) {
        Texel(t, x0, y0, out);
        return;
    }
    int a[4], b[4], c[4], d[4];
    Texel(t, x0, y0, a);
    Texel(t, x1, y0, b);
    Texel(t, x0, y1, c);
    Texel(t, x1, y1, d);
    for (int k = 0; k < 4; k++) {
        const int top = a[k] * (256 - ax) + b[k] * ax;
        const int bottom = c[k] * (256 - ax) + d[k] * ax;
        out[k] = (top * (256 - ay) + bottom * ay + (1 << 15)) >> 16;
    }
}

// Pixels whose centres fall in [lo, hi): GL's coverage of an axis-aligned
// edge pair (the top-left rule makes the low edge inclusive).
inline void CoveredSpan(float lo, float hi, int *first, int *end) {
    *first = static_cast<int>(std::ceil(lo - 0.5f));
    *end = static_cast<int>(std::ceil(hi - 0.5f));
}

}  // namespace

// ---------------------------------------------------------------------------
// 2D
// ---------------------------------------------------------------------------

struct SoftwareRenderer2DBackend::Soft {
    NativeContext *ctx = nullptr;

    std::unordered_map<unsigned, SoftTexture> textures;
    unsigned next_texture = 1;
    struct Target {
        unsigned texture = 0;
        std::vector<float> depth;
    };
    std::unordered_map<unsigned, Target> targets;
    unsigned next_target = 1;

    std::vector<uint32_t> screen;
    std::vector<float> screen_depth;
    int screen_w = 0, screen_h = 0;

    // The surface draws land on: the window's frame or a render target.
    uint32_t *px = nullptr;
    float *depth = nullptr;
    int w = 0, h = 0;
    bool flip = false;  // render target: stored bottom row first, like GL

    bool scissor = false;
    int sx = 0, sy = 0, sw = 0, sh = 0;
    // The clip rectangle (surface bounds, then the scissor), [x0, x1) x [y0, y1).
    int cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;

    const SoftTexture *Find(unsigned id) const {
        if (id == 0) return nullptr;
        auto it = textures.find(id);
        return it == textures.end() ? nullptr : &it->second;
    }

    size_t Index(int x, int y) const {
        const int row = flip ? h - 1 - y : y;
        return static_cast<size_t>(row) * static_cast<size_t>(w) + static_cast<size_t>(x);
    }

    void UpdateClip() {
        cx0 = 0;
        cy0 = 0;
        cx1 = w;
        cy1 = h;
        if (scissor) {
            cx0 = std::max(cx0, sx);
            cy0 = std::max(cy0, sy);
            cx1 = std::min(cx1, sx + sw);
            cy1 = std::min(cy1, sy + sh);
        }
    }

    void BindScreen() {
        px = screen.data();
        depth = screen_depth.data();
        w = screen_w;
        h = screen_h;
        flip = false;
        UpdateClip();
    }

    void FillRect(float x0, float y0, float x1, float y1, Color c) {
        if (c.a == 0) return;
        int fx, ex, fy, ey;
        CoveredSpan(std::min(x0, x1), std::max(x0, x1), &fx, &ex);
        CoveredSpan(std::min(y0, y1), std::max(y0, y1), &fy, &ey);
        fx = std::max(fx, cx0);
        ex = std::min(ex, cx1);
        fy = std::max(fy, cy0);
        ey = std::min(ey, cy1);
        if (fx >= ex || fy >= ey) return;
        const uint32_t solid = Pack(c.r, c.g, c.b, 255);
        for (int y = fy; y < ey; y++) {
            uint32_t *row = px + Index(fx, y);
            if (c.a == 255) {
                std::fill(row, row + (ex - fx), solid);
            } else {
                for (int x = 0; x < ex - fx; x++) row[x] = Blend(row[x], c.r, c.g, c.b, c.a);
            }
        }
    }

    // An unrotated textured quad: dest rectangle, normalized source UVs.
    void Blit(const SoftTexture &t, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1,
              Color tint) {
        if (x1 < x0) {
            std::swap(x0, x1);
            std::swap(u0, u1);
        }
        if (y1 < y0) {
            std::swap(y0, y1);
            std::swap(v0, v1);
        }
        if (x1 - x0 <= 0.0f || y1 - y0 <= 0.0f || tint.a == 0) return;
        int fx, ex, fy, ey;
        CoveredSpan(x0, x1, &fx, &ex);
        CoveredSpan(y0, y1, &fy, &ey);
        fx = std::max(fx, cx0);
        ex = std::min(ex, cx1);
        fy = std::max(fy, cy0);
        ey = std::min(ey, cy1);
        if (fx >= ex || fy >= ey) return;
        const float du = (u1 - u0) / (x1 - x0), dv = (v1 - v0) / (y1 - y0);
        const bool white = tint.r == 255 && tint.g == 255 && tint.b == 255 && tint.a == 255;
        for (int y = fy; y < ey; y++) {
            const float v = v0 + (static_cast<float>(y) + 0.5f - y0) * dv;
            uint32_t *row = px + Index(0, y);
            float u = u0 + (static_cast<float>(fx) + 0.5f - x0) * du;
            for (int x = fx; x < ex; x++, u += du) {
                int s[4];
                Sample(t, u, v, s);
                if (!white) {
                    s[0] = Div255(s[0] * tint.r);
                    s[1] = Div255(s[1] * tint.g);
                    s[2] = Div255(s[2] * tint.b);
                    s[3] = Div255(s[3] * tint.a);
                }
                row[x] = Blend(row[x], s[0], s[1], s[2], s[3]);
            }
        }
    }

    void Shade(size_t i, const SoftTexture *tex, float u, float v, float r, float g, float b, float a, float sr,
               float sg, float sb) {
        float tr = 1.0f, tg = 1.0f, tb = 1.0f, ta = 1.0f;
        if (tex != nullptr) {
            int s[4];
            Sample(*tex, u, v, s);
            tr = static_cast<float>(s[0]) / 255.0f;
            tg = static_cast<float>(s[1]) / 255.0f;
            tb = static_cast<float>(s[2]) / 255.0f;
            ta = static_cast<float>(s[3]) / 255.0f;
        }
        px[i] = Blend(px[i], ToByte(tr * r + sr), ToByte(tg * g + sg), ToByte(tb * b + sb), ToByte(ta * a));
    }

    void Triangle(const RasterVtx &v0, const RasterVtx &v1_in, const RasterVtx &v2_in, const SoftTexture *tex,
                  bool use_depth) {
        // E(a, b, p) >= 0 inside, for the vertex order with positive area.
        auto edge = [](const RasterVtx &a, const RasterVtx &b, float x, float y) {
            return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x);
        };
        const RasterVtx *a = &v0, *b = &v1_in, *c = &v2_in;
        float area = edge(*a, *b, c->x, c->y);
        if (!(std::fabs(area) > 1e-12f)) return;
        if (area < 0.0f) {
            std::swap(b, c);
            area = -area;
        }
        const float minx = std::min({a->x, b->x, c->x}), maxx = std::max({a->x, b->x, c->x});
        const float miny = std::min({a->y, b->y, c->y}), maxy = std::max({a->y, b->y, c->y});
        const int fx = std::max(cx0, static_cast<int>(std::floor(minx))), ex = std::min(cx1, static_cast<int>(std::ceil(maxx)) + 1);
        const int fy = std::max(cy0, static_cast<int>(std::floor(miny))), ey = std::min(cy1, static_cast<int>(std::ceil(maxy)) + 1);
        if (fx >= ex || fy >= ey) return;
        // Top-left rule (y down): an edge owns its pixels if it is a top
        // edge (horizontal, running +x) or a left one (running -y).
        auto top_left = [](const RasterVtx &p, const RasterVtx &q) {
            const float dx = q.x - p.x, dy = q.y - p.y;
            return (dy == 0.0f && dx > 0.0f) || dy < 0.0f;
        };
        const bool tl0 = top_left(*b, *c), tl1 = top_left(*c, *a), tl2 = top_left(*a, *b);
        // Edge functions are linear: E = A*x + B*y + C.
        const float a0 = -(c->y - b->y), a1 = -(a->y - c->y), a2 = -(b->y - a->y);
        const float inv_area = 1.0f / area;
        for (int y = fy; y < ey; y++) {
            const float py = static_cast<float>(y) + 0.5f;
            const float pxs = static_cast<float>(fx) + 0.5f;
            float w0 = edge(*b, *c, pxs, py), w1 = edge(*c, *a, pxs, py), w2 = edge(*a, *b, pxs, py);
            for (int x = fx; x < ex; x++, w0 += a0, w1 += a1, w2 += a2) {
                if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;
                if ((w0 == 0.0f && !tl0) || (w1 == 0.0f && !tl1) || (w2 == 0.0f && !tl2)) continue;
                const float l0 = w0 * inv_area, l1 = w1 * inv_area, l2 = w2 * inv_area;
                const size_t i = Index(x, y);
                if (use_depth) {
                    const float z = l0 * a->z + l1 * b->z + l2 * c->z;
                    if (!(z < depth[i])) continue;
                    depth[i] = z;
                }
                // Perspective-correct weights (all w_inv are 1 in 2D).
                float q0 = l0 * a->w_inv, q1 = l1 * b->w_inv, q2 = l2 * c->w_inv;
                const float qs = q0 + q1 + q2;
                if (qs != 0.0f) {
                    q0 /= qs;
                    q1 /= qs;
                    q2 /= qs;
                }
                auto lerp = [&](float RasterVtx::*m) { return q0 * (a->*m) + q1 * (b->*m) + q2 * (c->*m); };
                Shade(i, tex, lerp(&RasterVtx::u), lerp(&RasterVtx::v), lerp(&RasterVtx::r), lerp(&RasterVtx::g),
                      lerp(&RasterVtx::b), lerp(&RasterVtx::a), lerp(&RasterVtx::sr), lerp(&RasterVtx::sg),
                      lerp(&RasterVtx::sb));
            }
        }
    }

    void Line(const RasterVtx &p, const RasterVtx &q, bool use_depth) {
        const float dx = q.x - p.x, dy = q.y - p.y;
        const int n = static_cast<int>(std::ceil(std::max(std::fabs(dx), std::fabs(dy))));
        if (n <= 0) return;
        for (int k = 0; k < n; k++) {
            const float t = (static_cast<float>(k) + 0.5f) / static_cast<float>(n);
            const int x = static_cast<int>(std::floor(p.x + dx * t)), y = static_cast<int>(std::floor(p.y + dy * t));
            if (x < cx0 || x >= cx1 || y < cy0 || y >= cy1) continue;
            const size_t i = Index(x, y);
            if (use_depth) {
                const float z = p.z + (q.z - p.z) * t;
                if (!(z < depth[i])) continue;
                depth[i] = z;
            }
            auto lerp = [&](float RasterVtx::*m) { return p.*m + (q.*m - p.*m) * t; };
            Shade(i, nullptr, 0, 0, lerp(&RasterVtx::r), lerp(&RasterVtx::g), lerp(&RasterVtx::b), lerp(&RasterVtx::a),
                  lerp(&RasterVtx::sr), lerp(&RasterVtx::sg), lerp(&RasterVtx::sb));
        }
    }

    // The renderer's sink: every primitive the base class builds.
    void Draw(unsigned texture, const NativeVtx2D *verts, int count, int mode) {
        auto rv = [](const NativeVtx2D &v) { return RasterVtx{v.x, v.y, 0, 1, v.u, v.v, v.r, v.g, v.b, v.a, 0, 0, 0}; };
        if (mode == 4) {  // GL_TRIANGLES
            const SoftTexture *tex = Find(texture);
            for (int i = 0; i + 2 < count; i += 3) Triangle(rv(verts[i]), rv(verts[i + 1]), rv(verts[i + 2]), tex, false);
        } else if (mode == 1) {  // GL_LINES
            for (int i = 0; i + 1 < count; i += 2) Line(rv(verts[i]), rv(verts[i + 1]), false);
        } else if (mode == 2) {  // GL_LINE_LOOP
            for (int i = 0; i < count && count >= 2; i++) Line(rv(verts[i]), rv(verts[(i + 1) % count]), false);
        }
    }

    unsigned char *ReadTopDown(int width, int height) {
        auto *out = static_cast<unsigned char *>(std::calloc(static_cast<size_t>(width) * static_cast<size_t>(height), 4));
        for (int y = 0; y < std::min(height, h); y++) {
            for (int x = 0; x < std::min(width, w); x++) {
                const uint32_t p = px[Index(x, y)] | 0xFF000000u;  // opaque, as GL's readback path makes it
                std::memcpy(out + (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4, &p, 4);
            }
        }
        return out;
    }
};

SoftwareRenderer2DBackend::SoftwareRenderer2DBackend(NativeContext *ctx)
    : NativeRenderer2DBackend(ctx), soft_(new Soft()) {
    soft_->ctx = ctx;
    SetSink([this](unsigned texture, const NativeVtx2D *verts, int count, int mode) {
        soft_->Draw(texture, verts, count, mode);
    });
}

SoftwareRenderer2DBackend::~SoftwareRenderer2DBackend() { delete soft_; }

void SoftwareRenderer2DBackend::BeginDrawing() {
    int w = 0, h = 0;
    NativeContextFramebufferSize(soft_->ctx, &w, &h);
    w = std::max(w, 0);
    h = std::max(h, 0);
    if (w != soft_->screen_w || h != soft_->screen_h) {
        soft_->screen_w = w;
        soft_->screen_h = h;
        soft_->screen.assign(static_cast<size_t>(w) * static_cast<size_t>(h), Pack(0, 0, 0, 255));
        soft_->screen_depth.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 1.0f);
    }
    soft_->BindScreen();
}

void SoftwareRenderer2DBackend::EndDrawing() {
    NativeContextPresentPixels(soft_->ctx, soft_->screen.data(), soft_->screen_w, soft_->screen_h);
}

void SoftwareRenderer2DBackend::SetTextureFilter(Texture2D texture, TextureFilter filter) {
    auto it = soft_->textures.find(texture.id);
    if (it != soft_->textures.end()) it->second.nearest = filter == TextureFilter::Point;
}

void SoftwareRenderer2DBackend::ClearBackground(Color color) {
    // Like glClear: the colour as is (no blending), depth back to 1,
    // inside the scissor when one is on.
    Soft &s = *soft_;
    const uint32_t c = Pack(color.r, color.g, color.b, color.a);
    for (int y = s.cy0; y < s.cy1; y++) {
        const size_t i = s.Index(s.cx0, y);
        std::fill(s.px + i, s.px + i + (s.cx1 - s.cx0), c);
        if (s.depth != nullptr) std::fill(s.depth + i, s.depth + i + (s.cx1 - s.cx0), 1.0f);
    }
}

void SoftwareRenderer2DBackend::BeginScissorMode(int x, int y, int width, int height) {
    soft_->scissor = true;
    soft_->sx = x;
    soft_->sy = y;
    soft_->sw = width;
    soft_->sh = height;
    soft_->UpdateClip();
}

void SoftwareRenderer2DBackend::EndScissorMode() {
    soft_->scissor = false;
    soft_->UpdateClip();
}

void SoftwareRenderer2DBackend::DrawRectangle(int x, int y, int width, int height, Color color) {
    soft_->FillRect(static_cast<float>(x), static_cast<float>(y), static_cast<float>(x + width), static_cast<float>(y + height), color);
}

void SoftwareRenderer2DBackend::DrawRectangleRec(Rectangle rec, Color color) {
    soft_->FillRect(rec.x, rec.y, rec.x + rec.width, rec.y + rec.height, color);
}

void SoftwareRenderer2DBackend::DrawTexturePro(Texture2D texture, Rectangle source, Rectangle dest, Vector2 origin,
                                               float rotation, Color tint) {
    const SoftTexture *t = soft_->Find(texture.id);
    if (t == nullptr || texture.width <= 0 || texture.height <= 0) return;
    const float tw = static_cast<float>(texture.width), th = static_cast<float>(texture.height);
    const float u0 = source.x / tw, v0 = source.y / th;
    const float u1 = (source.x + source.width) / tw, v1 = (source.y + source.height) / th;
    if (rotation == 0.0f) {
        const float x0 = dest.x - origin.x, y0 = dest.y - origin.y;
        soft_->Blit(*t, x0, y0, x0 + dest.width, y0 + dest.height, u0, v0, u1, v1, tint);
        return;
    }
    const float rad = rotation * kDeg2Rad, c = std::cos(rad), s = std::sin(rad);
    auto corner = [&](float x, float y, float u, float v) {
        return RasterVtx{dest.x + x * c - y * s,
                         dest.y + x * s + y * c,
                         0,
                         1,
                         u,
                         v,
                         static_cast<float>(tint.r) / 255.0f,
                         static_cast<float>(tint.g) / 255.0f,
                         static_cast<float>(tint.b) / 255.0f,
                         static_cast<float>(tint.a) / 255.0f,
                         0,
                         0,
                         0};
    };
    const float x0 = -origin.x, y0 = -origin.y, x1 = dest.width - origin.x, y1 = dest.height - origin.y;
    const RasterVtx p0 = corner(x0, y0, u0, v0), p1 = corner(x1, y0, u1, v0), p2 = corner(x1, y1, u1, v1),
                    p3 = corner(x0, y1, u0, v1);
    soft_->Triangle(p0, p1, p2, t, false);
    soft_->Triangle(p0, p2, p3, t, false);
}

Texture2D SoftwareRenderer2DBackend::LoadTextureFromImage(Image image) {
    if (image.data == nullptr || image.width <= 0 || image.height <= 0) return Texture2D{};
    SoftTexture t;
    t.w = image.width;
    t.h = image.height;
    const size_t n = static_cast<size_t>(t.w) * static_cast<size_t>(t.h);
    if (image.format == kPixelFormatAlphaWhite) {
        t.alpha_only = true;
        t.alpha.assign(static_cast<const uint8_t *>(image.data), static_cast<const uint8_t *>(image.data) + n);
    } else {
        t.rgba.resize(n);
        std::memcpy(t.rgba.data(), image.data, n * 4);
    }
    const unsigned id = soft_->next_texture++;
    soft_->textures.emplace(id, std::move(t));
    return Texture2D{id, image.width, image.height, 1, image.format};
}

void SoftwareRenderer2DBackend::UpdateTexture(Texture2D texture, const void *pixels) {
    auto it = soft_->textures.find(texture.id);
    if (it == soft_->textures.end() || pixels == nullptr) return;
    SoftTexture &t = it->second;
    const size_t n = static_cast<size_t>(t.w) * static_cast<size_t>(t.h);
    t.alpha_only = false;
    t.alpha.clear();
    t.rgba.resize(n);
    std::memcpy(t.rgba.data(), pixels, n * 4);
}

void SoftwareRenderer2DBackend::UnloadTexture(Texture2D texture) { soft_->textures.erase(texture.id); }

RenderTexture2D SoftwareRenderer2DBackend::LoadRenderTexture(int width, int height) {
    width = std::max(width, 1);
    height = std::max(height, 1);
    SoftTexture t;
    t.w = width;
    t.h = height;
    t.repeat = true;
    t.rgba.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 0u);
    const unsigned tex_id = soft_->next_texture++;
    soft_->textures.emplace(tex_id, std::move(t));
    const unsigned id = soft_->next_target++;
    Soft::Target target;
    target.texture = tex_id;
    target.depth.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 1.0f);
    soft_->targets.emplace(id, std::move(target));
    RenderTexture2D rt;
    rt.id = id;
    rt.texture = Texture2D{tex_id, width, height, 1, kPixelFormatR8G8B8A8};
    rt.depth = Texture2D{id, width, height, 1, 0};
    return rt;
}

void SoftwareRenderer2DBackend::UnloadRenderTexture(RenderTexture2D target) {
    auto it = soft_->targets.find(target.id);
    if (it == soft_->targets.end()) return;
    soft_->textures.erase(it->second.texture);
    soft_->targets.erase(it);
}

void SoftwareRenderer2DBackend::BeginTextureMode(RenderTexture2D target) {
    auto it = soft_->targets.find(target.id);
    if (it == soft_->targets.end()) return;
    SoftTexture &t = soft_->textures[it->second.texture];
    soft_->px = t.rgba.data();
    soft_->depth = it->second.depth.data();
    soft_->w = t.w;
    soft_->h = t.h;
    soft_->flip = true;
    soft_->UpdateClip();
}

void SoftwareRenderer2DBackend::EndTextureMode() { soft_->BindScreen(); }

Image SoftwareRenderer2DBackend::LoadImageFromTexture(Texture2D texture) {
    const SoftTexture *t = soft_->Find(texture.id);
    if (t == nullptr) return Image{};
    const size_t n = static_cast<size_t>(t->w) * static_cast<size_t>(t->h);
    auto *data = static_cast<unsigned char *>(std::malloc(n * 4));
    for (size_t i = 0; i < n; i++) {
        const uint32_t p = t->alpha_only ? Pack(255, 255, 255, t->alpha[i]) : t->rgba[i];
        std::memcpy(data + i * 4, &p, 4);
    }
    return Image{data, t->w, t->h, 1, kPixelFormatR8G8B8A8};
}

Image SoftwareRenderer2DBackend::LoadImageFromScreen() {
    return Image{soft_->ReadTopDown(soft_->w, soft_->h), soft_->w, soft_->h, 1, kPixelFormatR8G8B8A8};
}

unsigned char *SoftwareRenderer2DBackend::ReadScreenPixels(int width, int height) {
    return soft_->ReadTopDown(width, height);
}

void SoftwareRenderer2DBackend::RasterTriangle(const RasterVtx &a, const RasterVtx &b, const RasterVtx &c,
                                               unsigned texture, bool depth) {
    soft_->Triangle(a, b, c, soft_->Find(texture), depth && soft_->depth != nullptr);
}

void SoftwareRenderer2DBackend::RasterLine(const RasterVtx &a, const RasterVtx &b, bool depth) {
    soft_->Line(a, b, depth && soft_->depth != nullptr);
}

void SoftwareRenderer2DBackend::TargetSize(int *w, int *h) const {
    *w = soft_->w;
    *h = soft_->h;
}

// ---------------------------------------------------------------------------
// 3D
// ---------------------------------------------------------------------------

namespace {

using RasterVtx = SoftwareRenderer2DBackend::RasterVtx;

// A vertex after the vertex stage: clip-space position plus what the
// fragment stage interpolates.
struct ClipVtx {
    float x, y, z, w;
    float u, v, r, g, b, a, sr, sg, sb;
};

ClipVtx LerpClip(const ClipVtx &p, const ClipVtx &q, float t) {
    ClipVtx o;
    const float *ps = &p.x, *qs = &q.x;
    float *os = &o.x;
    for (int i = 0; i < 13; i++) os[i] = ps[i] + (qs[i] - ps[i]) * t;
    return o;
}

inline float NearDist(const ClipVtx &v) { return v.z + v.w; }  // >= 0 inside GL's near plane

ClipVtx Transform(const Matrix &m, Vector3 p) {
    ClipVtx o{};
    o.x = m.m0 * p.x + m.m4 * p.y + m.m8 * p.z + m.m12;
    o.y = m.m1 * p.x + m.m5 * p.y + m.m9 * p.z + m.m13;
    o.z = m.m2 * p.x + m.m6 * p.y + m.m10 * p.z + m.m14;
    o.w = m.m3 * p.x + m.m7 * p.y + m.m11 * p.z + m.m15;
    return o;
}

}  // namespace

struct SoftwareRenderer3DBackend::Soft {
    NativeContext *ctx = nullptr;
    SoftwareRenderer2DBackend *r2d = nullptr;

    Matrix view = MatrixIdentity();
    Matrix proj = MatrixIdentity();
    Vector3 camera_pos{0, 0, 0};
    std::vector<Matrix> stack{MatrixIdentity()};
    bool depth_test = false;  // between BeginMode3D and EndMode3D
    bool wire = false;
    bool unlit = false;
    std::vector<SceneLight> lights;

    // Normals UploadMesh computed for meshes that came without any.
    std::unordered_map<unsigned, std::vector<float>> fallback_normals;
    unsigned next_mesh = 1;

    Soft() { SetLights(nullptr, 0); }

    void SetLights(const SceneLight *in, int count) {
        lights.clear();
        if (in == nullptr || count <= 0) {
            // The GL renderer's legacy key light, for scenes with none.
            lights.push_back(SceneLight{LightType::Directional, Vector3Normalize(Vector3{0.4f, 0.8f, 0.5f}),
                                        Vector3{1.0f, 1.0f, 1.0f}, 1.0f, 10.0f});
            return;
        }
        for (int i = 0; i < std::min(count, 8); i++) {
            SceneLight l = in[i];
            if (l.type == LightType::Directional) l.direction_or_position = Vector3Normalize(l.direction_or_position);
            lights.push_back(l);
        }
    }

    Matrix Mvp(Matrix model) const { return MatrixMultiply(MatrixMultiply(model, stack.back()), MatrixMultiply(view, proj)); }

    RasterVtx ToScreen(const ClipVtx &c) const {
        int w = 0, h = 0;
        r2d->TargetSize(&w, &h);
        const float iw = 1.0f / c.w;
        const float nx = c.x * iw, ny = c.y * iw, nz = c.z * iw;
        return RasterVtx{(nx * 0.5f + 0.5f) * static_cast<float>(w),
                         static_cast<float>(h) - (ny * 0.5f + 0.5f) * static_cast<float>(h),
                         nz * 0.5f + 0.5f,
                         iw,
                         c.u,
                         c.v,
                         c.r,
                         c.g,
                         c.b,
                         c.a,
                         c.sr,
                         c.sg,
                         c.sb};
    }

    // Clips against the near plane (the only one that matters for
    // correctness -- everything else is clipped per pixel), then fills.
    void Triangle(const ClipVtx &a, const ClipVtx &b, const ClipVtx &c, unsigned texture) {
        const ClipVtx in[3] = {a, b, c};
        ClipVtx poly[4];
        int n = 0;
        for (int i = 0; i < 3; i++) {
            const ClipVtx &p = in[i], &q = in[(i + 1) % 3];
            const float dp = NearDist(p), dq = NearDist(q);
            if (dp >= 0.0f) poly[n++] = p;
            if ((dp >= 0.0f) != (dq >= 0.0f)) poly[n++] = LerpClip(p, q, dp / (dp - dq));
        }
        if (n < 3) return;
        RasterVtx s[4];
        for (int i = 0; i < n; i++) s[i] = ToScreen(poly[i]);
        if (wire) {
            for (int i = 0; i < n; i++) r2d->RasterLine(s[i], s[(i + 1) % n], depth_test);
            return;
        }
        for (int i = 1; i + 1 < n; i++) r2d->RasterTriangle(s[0], s[i], s[i + 1], texture, depth_test);
    }

    void Line(ClipVtx p, ClipVtx q) {
        const float dp = NearDist(p), dq = NearDist(q);
        if (dp < 0.0f && dq < 0.0f) return;
        if (dp < 0.0f) p = LerpClip(p, q, dp / (dp - dq));
        else if (dq < 0.0f) q = LerpClip(p, q, dp / (dp - dq));
        r2d->RasterLine(ToScreen(p), ToScreen(q), depth_test);
    }

    // The flat shader: a uniform colour, no lighting (gizmos, grid, boxes).
    void FlatTris(const std::vector<Vector3> &verts, Color color) {
        const Matrix mvp = Mvp(MatrixIdentity());
        auto cv = [&](Vector3 p) {
            ClipVtx v = Transform(mvp, p);
            v.r = static_cast<float>(color.r) / 255.0f;
            v.g = static_cast<float>(color.g) / 255.0f;
            v.b = static_cast<float>(color.b) / 255.0f;
            v.a = static_cast<float>(color.a) / 255.0f;
            return v;
        };
        for (size_t i = 0; i + 2 < verts.size(); i += 3) Triangle(cv(verts[i]), cv(verts[i + 1]), cv(verts[i + 2]), 0);
    }

    void FlatLines(const std::vector<Vector3> &verts, Color color) {
        const Matrix mvp = Mvp(MatrixIdentity());
        auto cv = [&](Vector3 p) {
            ClipVtx v = Transform(mvp, p);
            v.r = static_cast<float>(color.r) / 255.0f;
            v.g = static_cast<float>(color.g) / 255.0f;
            v.b = static_cast<float>(color.b) / 255.0f;
            v.a = static_cast<float>(color.a) / 255.0f;
            return v;
        };
        for (size_t i = 0; i + 1 < verts.size(); i += 2) Line(cv(verts[i]), cv(verts[i + 1]));
    }
};

SoftwareRenderer3DBackend::SoftwareRenderer3DBackend(NativeContext *ctx, SoftwareRenderer2DBackend *r2d)
    : NativeRenderer3DBackend(ctx), soft_(new Soft()) {
    soft_->ctx = ctx;
    soft_->r2d = r2d;
}

SoftwareRenderer3DBackend::~SoftwareRenderer3DBackend() { delete soft_; }

void SoftwareRenderer3DBackend::BeginMode3D(Camera3D camera, int render_width, int render_height) {
    int w = render_width, h = render_height;
    if (w <= 0 || h <= 0) NativeContextFramebufferSize(soft_->ctx, &w, &h);
    const float aspect = h != 0 ? static_cast<float>(w) / static_cast<float>(h) : 1.0f;
    soft_->view = MatrixLookAt(camera.position, camera.target, camera.up);
    soft_->proj = MatrixPerspective(camera.fovy * kDeg2Rad, aspect, 0.05f, 4000.0f);
    soft_->camera_pos = camera.position;
    soft_->depth_test = true;
}

void SoftwareRenderer3DBackend::EndMode3D() { soft_->depth_test = false; }

void SoftwareRenderer3DBackend::DrawGrid(int slices, float spacing) {
    std::vector<Vector3> verts;
    const float half = static_cast<float>(slices) * spacing * 0.5f;
    for (int i = 0; i <= slices; i++) {
        const float pos = -half + static_cast<float>(i) * spacing;
        verts.push_back({pos, 0, -half});
        verts.push_back({pos, 0, half});
        verts.push_back({-half, 0, pos});
        verts.push_back({half, 0, pos});
    }
    soft_->FlatLines(verts, Color{130, 130, 130, 255});
}

void SoftwareRenderer3DBackend::DrawLine3D(Vector3 start, Vector3 end, Color color) { soft_->FlatLines({start, end}, color); }

void SoftwareRenderer3DBackend::DrawCube(Vector3 position, float width, float height, float length, Color color) {
    std::vector<Vector3> verts;
    native3d::AppendCubeTris(verts, position, width * 0.5f, height * 0.5f, length * 0.5f);
    soft_->FlatTris(verts, color);
}

void SoftwareRenderer3DBackend::DrawSphere(Vector3 center, float radius, Color color) {
    std::vector<Vector3> verts;
    native3d::AppendSphereTris(verts, center, radius);
    soft_->FlatTris(verts, color);
}

void SoftwareRenderer3DBackend::DrawCylinderEx(Vector3 start, Vector3 end, float start_radius, float end_radius,
                                               int sides, Color color) {
    std::vector<Vector3> verts;
    native3d::AppendCylinderTris(verts, start, end, start_radius, end_radius, sides);
    soft_->FlatTris(verts, color);
}

void SoftwareRenderer3DBackend::DrawBoundingBox(BoundingBox box, Color color) {
    const Vector3 p[8] = {
        {box.min.x, box.min.y, box.min.z}, {box.max.x, box.min.y, box.min.z}, {box.max.x, box.max.y, box.min.z},
        {box.min.x, box.max.y, box.min.z}, {box.min.x, box.min.y, box.max.z}, {box.max.x, box.min.y, box.max.z},
        {box.max.x, box.max.y, box.max.z}, {box.min.x, box.max.y, box.max.z},
    };
    const int edges[12][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {4, 5}, {5, 6}, {6, 7}, {7, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    std::vector<Vector3> verts;
    for (const auto &e : edges) {
        verts.push_back(p[e[0]]);
        verts.push_back(p[e[1]]);
    }
    soft_->FlatLines(verts, color);
}

void SoftwareRenderer3DBackend::UnloadMesh(Mesh mesh) {
    soft_->fallback_normals.erase(mesh.vaoId);
    delete[] mesh.vertices;
    delete[] mesh.texcoords;
    delete[] mesh.normals;
    delete[] mesh.tangents;
    delete[] mesh.colors;
    delete[] mesh.indices;
}

void SoftwareRenderer3DBackend::UploadMesh(Mesh *mesh, bool /*dynamic*/) {
    // Nothing to upload: DrawMesh reads the mesh's own arrays, which stay
    // valid for its lifetime (GetRayCollisionMesh relies on that too).
    // vaoId just has to be non-zero, as "uploaded".
    const unsigned id = soft_->next_mesh++;
    mesh->vaoId = id;
    if (mesh->normals == nullptr && mesh->vertices != nullptr) soft_->fallback_normals[id] = native3d::FallbackNormals(*mesh);
}

void SoftwareRenderer3DBackend::DrawMesh(Mesh mesh, Material material, Matrix transform) {
    if (mesh.vaoId == 0 || mesh.vertices == nullptr || mesh.vertexCount <= 0) return;
    Soft &s = *soft_;
    const Matrix model = MatrixMultiply(transform, s.stack.back());
    const Matrix mvp = MatrixMultiply(model, MatrixMultiply(s.view, s.proj));
    const Matrix inv = MatrixInvert(model);  // normals: transpose(inverse(model 3x3))

    Color tint = White;
    unsigned texture = 0;
    float roughness = 0.5f, metallic = 0.0f;
    if (material.maps != nullptr) {
        tint = material.maps[kMaterialMapAlbedo].color;
        texture = material.maps[kMaterialMapAlbedo].texture.id;
        roughness = material.maps[kMaterialMapRoughness].value;
        metallic = material.maps[kMaterialMapMetalness].value;
    }
    roughness = std::clamp(roughness, 0.04f, 1.0f);
    const float shininess = 128.0f + (4.0f - 128.0f) * roughness;

    const float *normals = mesh.normals;
    if (normals == nullptr) {
        auto it = s.fallback_normals.find(mesh.vaoId);
        if (it != s.fallback_normals.end()) normals = it->second.data();
    }

    // Vertex stage, once per vertex: position, and the GL fragment
    // shader's lighting evaluated here (Gouraud) as a multiplier on the
    // texture (diffuse + ambient) plus an added specular term.
    std::vector<ClipVtx> out(static_cast<size_t>(mesh.vertexCount));
    for (int i = 0; i < mesh.vertexCount; i++) {
        const Vector3 p{mesh.vertices[i * 3], mesh.vertices[i * 3 + 1], mesh.vertices[i * 3 + 2]};
        ClipVtx &v = out[static_cast<size_t>(i)];
        v = Transform(mvp, p);
        v.u = mesh.texcoords != nullptr ? mesh.texcoords[i * 2] : 0.0f;
        v.v = mesh.texcoords != nullptr ? mesh.texcoords[i * 2 + 1] : 0.0f;
        float br = static_cast<float>(tint.r) / 255.0f, bg = static_cast<float>(tint.g) / 255.0f,
              bb = static_cast<float>(tint.b) / 255.0f, ba = static_cast<float>(tint.a) / 255.0f;
        if (mesh.colors != nullptr) {
            br *= static_cast<float>(mesh.colors[i * 4]) / 255.0f;
            bg *= static_cast<float>(mesh.colors[i * 4 + 1]) / 255.0f;
            bb *= static_cast<float>(mesh.colors[i * 4 + 2]) / 255.0f;
            ba *= static_cast<float>(mesh.colors[i * 4 + 3]) / 255.0f;
        }
        v.a = ba;
        v.sr = v.sg = v.sb = 0.0f;
        if (s.unlit) {
            v.r = br;
            v.g = bg;
            v.b = bb;
            continue;
        }
        Vector3 n{0, 1, 0};
        if (normals != nullptr) {
            const float nx = normals[i * 3], ny = normals[i * 3 + 1], nz = normals[i * 3 + 2];
            n = Vector3Normalize(Vector3{inv.m0 * nx + inv.m1 * ny + inv.m2 * nz, inv.m4 * nx + inv.m5 * ny + inv.m6 * nz,
                                         inv.m8 * nx + inv.m9 * ny + inv.m10 * nz});
        }
        const Vector3 world = Vector3Transform(p, model);
        const Vector3 view_dir = Vector3Normalize(Vector3Subtract(s.camera_pos, world));
        const float spec_r = 0.04f + (br - 0.04f) * metallic, spec_g = 0.04f + (bg - 0.04f) * metallic,
                    spec_b = 0.04f + (bb - 0.04f) * metallic;
        float dr = (1.0f - metallic) * 0.35f, dg = dr, db = dr;
        for (const SceneLight &l : s.lights) {
            Vector3 ldir;
            float atten = 1.0f;
            if (l.type == LightType::Point) {
                const Vector3 to_light = Vector3Subtract(l.direction_or_position, world);
                const float dist = Vector3Length(to_light);
                ldir = dist > 0.0001f ? Vector3Scale(to_light, 1.0f / dist) : Vector3{0, 1, 0};
                atten = std::clamp(1.0f - dist / std::max(l.range, 0.0001f), 0.0f, 1.0f);
            } else {
                ldir = l.direction_or_position;
            }
            const Vector3 half = Vector3Normalize(Vector3Add(ldir, view_dir));
            const float ndotl = std::max(Vector3DotProduct(n, ldir), 0.0f);
            const float ndoth = std::max(Vector3DotProduct(n, half), 0.0f);
            const float spec = std::pow(ndoth, shininess) * ndotl;
            const float lr = l.color.x * l.intensity * atten, lg = l.color.y * l.intensity * atten,
                        lb = l.color.z * l.intensity * atten;
            const float diffuse = (1.0f - metallic) * 0.65f * ndotl;
            dr += diffuse * lr;
            dg += diffuse * lg;
            db += diffuse * lb;
            v.sr += spec_r * spec * lr;
            v.sg += spec_g * spec * lg;
            v.sb += spec_b * spec * lb;
        }
        v.r = br * dr;
        v.g = bg * dg;
        v.b = bb * db;
    }

    const int tris = mesh.indices != nullptr ? mesh.triangleCount : mesh.vertexCount / 3;
    for (int t = 0; t < tris; t++) {
        unsigned i0, i1, i2;
        if (mesh.indices != nullptr) {
            i0 = mesh.indices[t * 3];
            i1 = mesh.indices[t * 3 + 1];
            i2 = mesh.indices[t * 3 + 2];
        } else {
            i0 = static_cast<unsigned>(t * 3);
            i1 = i0 + 1;
            i2 = i0 + 2;
        }
        const auto count = static_cast<unsigned>(mesh.vertexCount);
        if (i0 >= count || i1 >= count || i2 >= count) continue;
        s.Triangle(out[i0], out[i1], out[i2], texture);
    }
}

void SoftwareRenderer3DBackend::EnableWireMode() { soft_->wire = true; }
void SoftwareRenderer3DBackend::DisableWireMode() { soft_->wire = false; }
void SoftwareRenderer3DBackend::SetUnlitMode(bool unlit) { soft_->unlit = unlit; }
void SoftwareRenderer3DBackend::SetSceneLights(const SceneLight *lights, int count) { soft_->SetLights(lights, count); }

void SoftwareRenderer3DBackend::BeginShadowPass(Vector3, Vector3, Vector3) {}
void SoftwareRenderer3DBackend::DrawMeshShadow(Mesh, Matrix) {}
void SoftwareRenderer3DBackend::EndShadowPass() {}

void SoftwareRenderer3DBackend::PushMatrix() { soft_->stack.push_back(soft_->stack.back()); }
void SoftwareRenderer3DBackend::PopMatrix() {
    if (soft_->stack.size() > 1) soft_->stack.pop_back();
}
void SoftwareRenderer3DBackend::TranslateMatrix(float x, float y, float z) {
    soft_->stack.back() = MatrixMultiply(MatrixTranslate(x, y, z), soft_->stack.back());
}
void SoftwareRenderer3DBackend::MultMatrix(const float *matrix_16_column_major) {
    Matrix m{};
    std::memcpy(&m, matrix_16_column_major, sizeof(float) * 16);
    soft_->stack.back() = MatrixMultiply(m, soft_->stack.back());
}

}  // namespace gfx
