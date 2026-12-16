// The native backend's 2D renderer: the in-house 2D rendering engine for Stage B's
// native backend. A single textured-quad shader handles everything --
// solid fills (a 1x1 white texture stands in for "no texture", the same
// trick raylib's own rlgl uses internally), real image/photo textures,
// and font glyphs. Glyphs work through this same shader/path because
// ui_text.c's DrawLineFast (ported mechanically in Stage A) draws glyphs
// via a plain gfx_draw_texture_pro call, with no separate glyph-drawing
// entry point of its own -- so backend_native_text.c's font atlas is
// baked as white RGB + coverage alpha (see its own comment) specifically
// so sampling it through this ordinary "texture.rgba * tint" shader
// already produces correctly tinted, anti-aliased glyphs.
//
// Batched: triangles go into one vertex batch and reach GL as a single
// draw per run of the same texture (flush()). It used to be one
// glBufferData+glDrawArrays per Draw* call -- a glyph each -- which put
// ~2000 draws and 14000 GL calls into every frame of a screen of text;
// on a real driver that kept Mesa's glthread and the driver's submission
// thread busy (1.5 cores between them at 165 Hz) for an idle editor.
// Solid fills carry a sentinel UV the shader reads as "untextured", so a
// rectangle between two runs of text does not break their batch. The
// batch is drawn before anything else touches GL state (scissor, render
// target, clear, readback, a texture's contents, the 3D renderer: see
// flush_batch_impl's callers and gfx_native_context_flush_2d).

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"
#include "base/thread.h"
#include "embed/shaders/solid.frag.h"
#include "embed/shaders/solid.vert.h"
#include "gfx/backend_native_internal.h"
#include "gfx/gl_shader.h"
#include "gfx/vecmath.h"
#include "image_codec.h"
#include "png_codec.h"

typedef NativeVtx2D Vtx;

typedef struct VtxArray {
    Vtx *items;
    size_t len, cap;
} VtxArray;

typedef struct Vec2Array {
    GfxVector2 *items;
    size_t len, cap;
} Vec2Array;

static int max_i(int a, int b) { return a < b ? b : a; }
static float min_f(float a, float b) { return b < a ? b : a; }
static float max_f(float a, float b) { return a < b ? b : a; }

static Vtx make_vtx(float x, float y, float u, float v, GfxColor c) {
    Vtx out = {x, y, u, v, (float)c.r / 255.0f, (float)c.g / 255.0f, (float)c.b / 255.0f, (float)c.a / 255.0f};
    return out;
}

// The same quad into a caller's fixed array: the per-frame primitives (every
// glyph, every rectangle -- thousands a frame) build their six vertices on
// the stack instead of in a heap-allocated array (plans/PERFORMANCE_PLAN.md R5).
static void fill_solid_quad(Vtx out[6], float x, float y, float w, float h, GfxColor c) {
    out[0] = make_vtx(x, y, 0, 0, c);
    out[1] = make_vtx(x + w, y, 0, 0, c);
    out[2] = make_vtx(x, y + h, 0, 0, c);
    out[3] = make_vtx(x + w, y, 0, 0, c);
    out[4] = make_vtx(x + w, y + h, 0, 0, c);
    out[5] = make_vtx(x, y + h, 0, 0, c);
}

// Non-mitered thick polyline: one independent quad per segment. Corners
// show a small gap/overlap instead of a true miter join -- an accepted
// simplification (see this file's own top comment); good enough for the
// UI-chrome outlines this backs (panel borders, rounded-rect outlines).
static void append_thick_polyline(VtxArray *out, const GfxVector2 *pts, int count, float thick, GfxColor c, bool closed) {
    if (count < 2) return;
    const int segs = closed ? count : count - 1;
    for (int i = 0; i < segs; i++) {
        const GfxVector2 a = pts[i];
        const GfxVector2 b = pts[(i + 1) % count];
        const float dx = b.x - a.x, dy = b.y - a.y;
        const float len = sqrtf(dx * dx + dy * dy);
        if (len < 1e-6f) continue;
        const float nx = -dy / len * thick * 0.5f;
        const float ny = dx / len * thick * 0.5f;
        const GfxVector2 p0 = {a.x + nx, a.y + ny}, p1 = {b.x + nx, b.y + ny}, p2 = {b.x - nx, b.y - ny}, p3 = {a.x - nx, a.y - ny};
        array_push(out, make_vtx(p0.x, p0.y, 0, 0, c));
        array_push(out, make_vtx(p1.x, p1.y, 0, 0, c));
        array_push(out, make_vtx(p2.x, p2.y, 0, 0, c));
        array_push(out, make_vtx(p0.x, p0.y, 0, 0, c));
        array_push(out, make_vtx(p2.x, p2.y, 0, 0, c));
        array_push(out, make_vtx(p3.x, p3.y, 0, 0, c));
    }
}

static void arc(Vec2Array *pts, float radius, int segments, float cx, float cy, float start_deg, float end_deg) {
    for (int i = 0; i <= segments; i++) {
        const float t = start_deg + (end_deg - start_deg) * (float)i / (float)segments;
        const float rad = t * GFX_DEG2RAD;
        const GfxVector2 p = {cx + radius * cosf(rad), cy + radius * sinf(rad)};
        array_push(pts, p);
    }
}

// Rounded-rectangle boundary (corner arcs + implied straight edges, in
// winding order), used by DrawRectangleRounded/RoundedLines/RoundedLinesEx.
// `roundness` is a 0..1 fraction of the shorter side, matching raylib's
// own convention. Caller frees `*pts`.
static void rounded_rect_boundary(Vec2Array *pts, GfxRectangle rec, float roundness, int segments) {
    const float radius = roundness * min_f(rec.width, rec.height) * 0.5f;
    segments = max_i(segments, 2);
    if (radius <= 0.01f) {
        const GfxVector2 corners[4] = {{rec.x, rec.y}, {rec.x + rec.width, rec.y}, {rec.x + rec.width, rec.y + rec.height}, {rec.x, rec.y + rec.height}};
        for (int i = 0; i < 4; i++) array_push(pts, corners[i]);
        return;
    }
    const float x = rec.x, y = rec.y, w = rec.width, h = rec.height;
    arc(pts, radius, segments, x + radius, y + radius, 180, 270);
    arc(pts, radius, segments, x + w - radius, y + radius, 270, 360);
    arc(pts, radius, segments, x + w - radius, y + h - radius, 0, 90);
    arc(pts, radius, segments, x + radius, y + h - radius, 90, 180);
}

static int circle_segments(float radius) {
    const int r = (int)radius;
    return r < 12 ? 12 : (r > 64 ? 64 : r);
}

// No #version line here (or in kSolidFragmentSrc below) -- gl_shader.c's
// gfxgl_compile_shader_stage prepends the right one for the target platform.
static const char *const kSolidVertexSrc = kEmbed_shaders_solid_vert;
static const char *const kSolidFragmentSrc = kEmbed_shaders_solid_frag;

// One entry per LoadRenderTexture, so UnloadRenderTexture/EndTextureMode
// know what to tear down / restore. Keyed by the fbo id stored in the
// GfxRenderTexture2D the caller holds.
typedef struct TargetInfo {
    GLuint fbo;
    GLuint color_tex;
    GLuint depth_rb;
    int width, height;
} TargetInfo;

struct Native2DImpl {
    GfxNativeContext *ctx;

    GLuint solid_program;
    GLint solid_proj_loc;

    GLuint vao, vbo;
    GLuint white_texture;

    float proj[16];
    int target_width, target_height;
    GLuint current_fbo;

    struct {
        TargetInfo *items;
        size_t len, cap;
    } targets;

    // MEP_GFX_STATS=1: frames, draw calls and vertices a second, on stderr.
    long stat_draws, stat_verts, stat_frames;
    double stat_since;

    // The pending batch: triangles all drawn with `batch_tex` (0 while it
    // holds only solid fills, which any texture's batch can take).
    VtxArray batch;
    GLuint batch_tex;

    // gfx_native_renderer2d_set_sink: the CPU renderer takes every draw instead of GL.
    NativeRenderer2DSink sink;
    void *sink_user;
};

static struct Native2DImpl *impl_of(GfxRenderer2DBackend *self) { return ((GfxNativeRenderer2D *)(void *)self)->impl; }

static void update_projection(struct Native2DImpl *m, int w, int h) {
    m->target_width = w;
    m->target_height = h;
    const float ortho[16] = {2.0f / (float)w, 0, 0, 0, 0, -2.0f / (float)h, 0, 0, 0, 0, -1, 0, -1, 1, 0, 1};
    memcpy(m->proj, ortho, sizeof(m->proj));
}

static void draw(struct Native2DImpl *m, GLuint program, GLint proj_loc, GLuint texture, const Vtx *verts, int count, GLenum mode) {
    ++m->stat_draws;
    m->stat_verts += count;
    gfxglUseProgram(program);
    gfxglUniformMatrix4fv(proj_loc, 1, GL_FALSE_, m->proj);
    gfxglActiveTexture(GL_TEXTURE0);
    gfxglBindTexture(GL_TEXTURE_2D, texture);
    gfxglBindVertexArray(m->vao);
    gfxglBindBuffer(GL_ARRAY_BUFFER, m->vbo);
    gfxglBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(Vtx) * count, verts, GL_STREAM_DRAW);
    gfxglDrawArrays(mode, 0, count);
}

static void flush_batch_impl(struct Native2DImpl *m) {
    if (m->batch.len == 0) return;
    draw(m, m->solid_program, m->solid_proj_loc, m->batch_tex != 0 ? m->batch_tex : m->white_texture, m->batch.items,
         (int)m->batch.len, GL_TRIANGLES);
    array_clear(&m->batch);
    m->batch_tex = 0;
}

static void flush(struct Native2DImpl *m, GLuint program, GLint proj_loc, GLuint texture, const Vtx *verts, int count, GLenum mode) {
    if (count <= 0) return;
    if (m->sink) {
        m->sink(m->sink_user, texture, verts, count, (int)mode);
        return;
    }
    // MEP_GFX_NOBATCH=1: one draw per call, as before batching (for
    // comparing the two pixel for pixel).
    static int no_batch = -1;
    if (no_batch < 0) no_batch = getenv("MEP_GFX_NOBATCH") != NULL;
    if (mode == GL_TRIANGLES && program == m->solid_program && !no_batch) {
        const bool solid = texture == m->white_texture;
        if (!solid && m->batch_tex != 0 && m->batch_tex != texture) flush_batch_impl(m);
        if (!solid) m->batch_tex = texture;
        const size_t at = m->batch.len;
        array_reserve(&m->batch, m->batch.len + (size_t)count);
        memcpy(m->batch.items + m->batch.len, verts, (size_t)count * sizeof(Vtx));
        m->batch.len += (size_t)count;
        if (solid)
            for (size_t i = at; i < m->batch.len; ++i) m->batch.items[i].u = m->batch.items[i].v = -2.0f;
        if (m->batch.len >= 96000) flush_batch_impl(m);
        return;
    }
    flush_batch_impl(m);
    draw(m, program, proj_loc, texture, verts, count, mode);
}

static void flush_solid(struct Native2DImpl *m, const VtxArray *verts, GLenum mode) {
    flush(m, m->solid_program, m->solid_proj_loc, m->white_texture, verts->items, (int)verts->len, mode);
}

static void flush_quad(struct Native2DImpl *m, GLuint texture, const Vtx verts[6]) {
    flush(m, m->solid_program, m->solid_proj_loc, texture, verts, 6, GL_TRIANGLES);
}

static void flush_2d_hook(void *user) { flush_batch_impl((struct Native2DImpl *)user); }

// Lazily builds shaders/VAO/white-texture on first real use (BeginDrawing,
// called once InitWindow has already made a GL context current) rather
// than in the constructor, which runs before InitWindow.
static void ensure_init(struct Native2DImpl *m) {
    if (m->solid_program != 0) return;
    gfx_native_context_set_flush_2d(m->ctx, flush_2d_hook, m, NULL);
    m->solid_program = gfxgl_build_program(kSolidVertexSrc, kSolidFragmentSrc);
    m->solid_proj_loc = gfxglGetUniformLocation(m->solid_program, "uProj");

    gfxglGenVertexArrays(1, &m->vao);
    gfxglBindVertexArray(m->vao);
    gfxglGenBuffers(1, &m->vbo);
    gfxglBindBuffer(GL_ARRAY_BUFFER, m->vbo);
    gfxglEnableVertexAttribArray(0);
    gfxglVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE_, sizeof(Vtx), NULL);
    gfxglEnableVertexAttribArray(1);
    gfxglVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE_, sizeof(Vtx), (const void *)(sizeof(float) * 2));
    gfxglEnableVertexAttribArray(2);
    gfxglVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE_, sizeof(Vtx), (const void *)(sizeof(float) * 4));

    const unsigned char white_pixels[4] = {255, 255, 255, 255};
    gfxglGenTextures(1, &m->white_texture);
    gfxglBindTexture(GL_TEXTURE_2D, m->white_texture);
    gfxglTexImage2D(GL_TEXTURE_2D, 0, (GLint)GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white_pixels);
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)GL_NEAREST);
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (GLint)GL_NEAREST);

    gfxglEnable(GL_BLEND);
    gfxglBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

static void n2_flush_batch(GfxNativeRenderer2D *self) { flush_batch_impl(self->impl); }

static void n2_set_texture_filter(GfxNativeRenderer2D *self, GfxTexture2D texture, GfxTextureFilter filter) {
    flush_batch_impl(self->impl);  // (a pending draw with this texture keeps its old filter)
    gfxglBindTexture(GL_TEXTURE_2D, texture.id);
    const GLint f = filter == GFX_TEXTURE_FILTER_BILINEAR ? (GLint)GL_LINEAR : (GLint)GL_NEAREST;
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
}

static void n2_begin_drawing(GfxRenderer2DBackend *self) {
    struct Native2DImpl *m = impl_of(self);
    ensure_init(m);
    flush_batch_impl(m);
    int w = 0, h = 0;
    gfx_native_context_framebuffer_size(m->ctx, &w, &h);
    gfxglViewport(0, 0, w, h);
    update_projection(m, w, h);
}

static void n2_end_drawing(GfxRenderer2DBackend *self) {
    struct Native2DImpl *m = impl_of(self);
    static int stats = -1;
    if (stats < 0) stats = getenv("MEP_GFX_STATS") != NULL;
    if (stats) {
        ++m->stat_frames;
        // Whole milliseconds of the steady clock, in seconds.
        const double now = (double)(time_monotonic_ns() / 1000000) / 1000.0;
        if (m->stat_since < 0) m->stat_since = now;
        if (now - m->stat_since >= 2.0) {
            const double dt = now - m->stat_since;
            const long frames = m->stat_frames > 1 ? m->stat_frames : 1;
            fprintf(stderr, "[gfx] %.0f fps, %.0f draws/frame, %.0f verts/frame\n", (double)m->stat_frames / dt,
                    (double)m->stat_draws / (double)frames, (double)m->stat_verts / (double)frames);
            m->stat_frames = m->stat_draws = m->stat_verts = 0;
            m->stat_since = now;
        }
    }
    flush_batch_impl(m);
    gfx_native_context_swap_buffers(m->ctx);
}

static void n2_clear_background(GfxRenderer2DBackend *self, GfxColor color) {
    flush_batch_impl(impl_of(self));
    gfxglClearColor((float)color.r / 255.0f, (float)color.g / 255.0f, (float)color.b / 255.0f, (float)color.a / 255.0f);
    // Depth too, not just color -- matches raylib's own ClearBackground
    // (rlClearScreenBuffers clears both). Without this the depth buffer
    // keeps whatever was in it (often all-zero on this GL driver), which
    // fails every 3D fragment's default GL_LESS depth test and makes the
    // entire 3D viewport silently draw nothing.
    gfxglClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

static void n2_begin_scissor_mode(GfxRenderer2DBackend *self, int x, int y, int width, int height) {
    struct Native2DImpl *m = impl_of(self);
    flush_batch_impl(m);
    gfxglEnable(GL_SCISSOR_TEST);
    // GL's scissor origin is bottom-left; gfx's is top-left (see
    // update_projection's own Y-flip) -- flip y the same way here.
    gfxglScissor(x, m->target_height - y - height, width, height);
}

static void n2_end_scissor_mode(GfxRenderer2DBackend *self) {
    flush_batch_impl(impl_of(self));
    gfxglDisable(GL_SCISSOR_TEST);
}

static void n2_draw_rectangle(GfxRenderer2DBackend *self, int x, int y, int width, int height, GfxColor color) {
    struct Native2DImpl *m = impl_of(self);
    Vtx v[6];
    fill_solid_quad(v, (float)x, (float)y, (float)width, (float)height, color);
    flush_quad(m, m->white_texture, v);
}

static void n2_draw_rectangle_rec(GfxRenderer2DBackend *self, GfxRectangle rec, GfxColor color) {
    struct Native2DImpl *m = impl_of(self);
    Vtx v[6];
    fill_solid_quad(v, rec.x, rec.y, rec.width, rec.height, color);
    flush_quad(m, m->white_texture, v);
}

static void n2_draw_rectangle_gradient_ex(GfxRenderer2DBackend *self, GfxRectangle rec, GfxColor top_left, GfxColor bottom_left,
                                          GfxColor top_right, GfxColor bottom_right) {
    struct Native2DImpl *m = impl_of(self);
    Vtx v[6] = {
        make_vtx(rec.x, rec.y, 0, 0, top_left),
        make_vtx(rec.x + rec.width, rec.y, 0, 0, top_right),
        make_vtx(rec.x, rec.y + rec.height, 0, 0, bottom_left),
        make_vtx(rec.x + rec.width, rec.y, 0, 0, top_right),
        make_vtx(rec.x + rec.width, rec.y + rec.height, 0, 0, bottom_right),
        make_vtx(rec.x, rec.y + rec.height, 0, 0, bottom_left),
    };
    flush(m, m->solid_program, m->solid_proj_loc, m->white_texture, v, 6, GL_TRIANGLES);
}

static void flush_and_free(struct Native2DImpl *m, VtxArray *v, GLenum mode) {
    flush_solid(m, v, mode);
    array_free(v);
}

static void n2_draw_rectangle_lines(GfxRenderer2DBackend *self, int x, int y, int width, int height, GfxColor color) {
    const GfxVector2 pts[4] = {{(float)x, (float)y}, {(float)(x + width), (float)y}, {(float)(x + width), (float)(y + height)}, {(float)x, (float)(y + height)}};
    VtxArray v = {NULL, 0, 0};
    for (int i = 0; i < 4; i++) array_push(&v, make_vtx(pts[i].x, pts[i].y, 0, 0, color));
    flush_and_free(impl_of(self), &v, GL_LINE_LOOP);
}

static void n2_draw_rectangle_lines_ex(GfxRenderer2DBackend *self, GfxRectangle rec, float line_thick, GfxColor color) {
    const GfxVector2 pts[4] = {{rec.x, rec.y}, {rec.x + rec.width, rec.y}, {rec.x + rec.width, rec.y + rec.height}, {rec.x, rec.y + rec.height}};
    VtxArray v = {NULL, 0, 0};
    append_thick_polyline(&v, pts, 4, line_thick, color, true);
    flush_and_free(impl_of(self), &v, GL_TRIANGLES);
}

static void n2_draw_rectangle_rounded(GfxRenderer2DBackend *self, GfxRectangle rec, float roundness, int segments, GfxColor color) {
    Vec2Array pts = {NULL, 0, 0};
    rounded_rect_boundary(&pts, rec, roundness, max_i(segments, 4));
    const GfxVector2 center = {rec.x + rec.width / 2.0f, rec.y + rec.height / 2.0f};
    VtxArray v = {NULL, 0, 0};
    for (size_t i = 0; i < pts.len; i++) {
        const size_t j = (i + 1) % pts.len;
        array_push(&v, make_vtx(center.x, center.y, 0, 0, color));
        array_push(&v, make_vtx(pts.items[i].x, pts.items[i].y, 0, 0, color));
        array_push(&v, make_vtx(pts.items[j].x, pts.items[j].y, 0, 0, color));
    }
    array_free(&pts);
    flush_and_free(impl_of(self), &v, GL_TRIANGLES);
}

static void n2_draw_rectangle_rounded_lines(GfxRenderer2DBackend *self, GfxRectangle rec, float roundness, int segments, GfxColor color) {
    Vec2Array pts = {NULL, 0, 0};
    rounded_rect_boundary(&pts, rec, roundness, max_i(segments, 4));
    VtxArray v = {NULL, 0, 0};
    for (size_t i = 0; i < pts.len; i++) array_push(&v, make_vtx(pts.items[i].x, pts.items[i].y, 0, 0, color));
    array_free(&pts);
    flush_and_free(impl_of(self), &v, GL_LINE_LOOP);
}

static void n2_draw_rectangle_rounded_lines_ex(GfxRenderer2DBackend *self, GfxRectangle rec, float roundness, int segments,
                                               float line_thick, GfxColor color) {
    Vec2Array pts = {NULL, 0, 0};
    rounded_rect_boundary(&pts, rec, roundness, max_i(segments, 4));
    VtxArray v = {NULL, 0, 0};
    append_thick_polyline(&v, pts.items, (int)pts.len, line_thick, color, true);
    array_free(&pts);
    flush_and_free(impl_of(self), &v, GL_TRIANGLES);
}

static void n2_draw_ellipse_lines(GfxRenderer2DBackend *self, int center_x, int center_y, float radius_h, float radius_v, GfxColor color) {
    const int segs = circle_segments(max_f(radius_h, radius_v));
    VtxArray v = {NULL, 0, 0};
    for (int i = 0; i < segs; i++) {
        const float t = (float)i / (float)segs * 360.0f * GFX_DEG2RAD;
        array_push(&v, make_vtx((float)center_x + radius_h * cosf(t), (float)center_y + radius_v * sinf(t), 0, 0, color));
    }
    flush_and_free(impl_of(self), &v, GL_LINE_LOOP);
}

static void n2_draw_line(GfxRenderer2DBackend *self, int start_x, int start_y, int end_x, int end_y, GfxColor color) {
    struct Native2DImpl *m = impl_of(self);
    Vtx v[2] = {make_vtx((float)start_x, (float)start_y, 0, 0, color), make_vtx((float)end_x, (float)end_y, 0, 0, color)};
    flush(m, m->solid_program, m->solid_proj_loc, m->white_texture, v, 2, GL_LINES);
}

static void n2_draw_line_ex(GfxRenderer2DBackend *self, GfxVector2 start, GfxVector2 end, float thick, GfxColor color) {
    const GfxVector2 pts[2] = {start, end};
    VtxArray v = {NULL, 0, 0};
    append_thick_polyline(&v, pts, 2, thick, color, false);
    flush_and_free(impl_of(self), &v, GL_TRIANGLES);
}

static void n2_draw_circle(GfxRenderer2DBackend *self, int center_x, int center_y, float radius, GfxColor color) {
    const int segs = circle_segments(radius);
    VtxArray v = {NULL, 0, 0};
    const GfxVector2 c = {(float)center_x, (float)center_y};
    for (int i = 0; i < segs; i++) {
        const float t0 = (float)i / (float)segs * 360.0f * GFX_DEG2RAD;
        const float t1 = (float)(i + 1) / (float)segs * 360.0f * GFX_DEG2RAD;
        array_push(&v, make_vtx(c.x, c.y, 0, 0, color));
        array_push(&v, make_vtx(c.x + radius * cosf(t0), c.y + radius * sinf(t0), 0, 0, color));
        array_push(&v, make_vtx(c.x + radius * cosf(t1), c.y + radius * sinf(t1), 0, 0, color));
    }
    flush_and_free(impl_of(self), &v, GL_TRIANGLES);
}

static void n2_draw_circle_v(GfxRenderer2DBackend *self, GfxVector2 center, float radius, GfxColor color) {
    self->ops->draw_circle(self, (int)center.x, (int)center.y, radius, color);
}

static void n2_draw_circle_lines(GfxRenderer2DBackend *self, int center_x, int center_y, float radius, GfxColor color) {
    self->ops->draw_ellipse_lines(self, center_x, center_y, radius, radius, color);
}

static void n2_draw_ring(GfxRenderer2DBackend *self, GfxVector2 center, float inner_radius, float outer_radius, float start_angle,
                         float end_angle, int segments, GfxColor color) {
    segments = max_i(segments, 1);
    VtxArray v = {NULL, 0, 0};
    for (int i = 0; i < segments; i++) {
        const float a0 = (start_angle + (end_angle - start_angle) * (float)i / (float)segments) * GFX_DEG2RAD;
        const float a1 = (start_angle + (end_angle - start_angle) * (float)(i + 1) / (float)segments) * GFX_DEG2RAD;
        const GfxVector2 ia = {center.x + inner_radius * cosf(a0), center.y + inner_radius * sinf(a0)};
        const GfxVector2 oa = {center.x + outer_radius * cosf(a0), center.y + outer_radius * sinf(a0)};
        const GfxVector2 ib = {center.x + inner_radius * cosf(a1), center.y + inner_radius * sinf(a1)};
        const GfxVector2 ob = {center.x + outer_radius * cosf(a1), center.y + outer_radius * sinf(a1)};
        array_push(&v, make_vtx(ia.x, ia.y, 0, 0, color));
        array_push(&v, make_vtx(oa.x, oa.y, 0, 0, color));
        array_push(&v, make_vtx(ob.x, ob.y, 0, 0, color));
        array_push(&v, make_vtx(ia.x, ia.y, 0, 0, color));
        array_push(&v, make_vtx(ob.x, ob.y, 0, 0, color));
        array_push(&v, make_vtx(ib.x, ib.y, 0, 0, color));
    }
    flush_and_free(impl_of(self), &v, GL_TRIANGLES);
}

static void n2_draw_triangle(GfxRenderer2DBackend *self, GfxVector2 v1, GfxVector2 v2, GfxVector2 v3, GfxColor color) {
    struct Native2DImpl *m = impl_of(self);
    Vtx v[3] = {make_vtx(v1.x, v1.y, 0, 0, color), make_vtx(v2.x, v2.y, 0, 0, color), make_vtx(v3.x, v3.y, 0, 0, color)};
    flush(m, m->solid_program, m->solid_proj_loc, m->white_texture, v, 3, GL_TRIANGLES);
}

static void n2_draw_triangle_fan(GfxRenderer2DBackend *self, const GfxVector2 *points, int point_count, GfxColor color) {
    if (point_count < 3) return;
    VtxArray v = {NULL, 0, 0};
    for (int i = 1; i < point_count - 1; i++) {
        array_push(&v, make_vtx(points[0].x, points[0].y, 0, 0, color));
        array_push(&v, make_vtx(points[i].x, points[i].y, 0, 0, color));
        array_push(&v, make_vtx(points[i + 1].x, points[i + 1].y, 0, 0, color));
    }
    flush_and_free(impl_of(self), &v, GL_TRIANGLES);
}

static bool n2_check_collision_point_rec(GfxRenderer2DBackend *self, GfxVector2 point, GfxRectangle rec) {
    (void)self;
    return point.x >= rec.x && point.x <= rec.x + rec.width && point.y >= rec.y && point.y <= rec.y + rec.height;
}

// -- Images (pure CPU, mep's own image_codec/png_codec) -------------------

static GfxImage rgba_image(void *data, int w, int h) {
    GfxImage img = {data, w, h, 1, GFX_PIXEL_FORMAT_R8G8B8A8};
    return img;
}

static GfxImage n2_load_image(GfxRenderer2DBackend *self, const char *file_name) {
    (void)self;
    int w = 0, h = 0;
    Str error = STR_INIT;
    unsigned char *data = image_codec_decode_file(file_name, &w, &h, &error);
    str_free(&error);
    if (data == NULL) {
        GfxImage none = {NULL, 0, 0, 1, 0};
        return none;
    }
    return rgba_image(data, w, h);
}

static GfxImage n2_gen_image_color(GfxRenderer2DBackend *self, int width, int height, GfxColor color) {
    (void)self;
    unsigned char *data = (unsigned char *)malloc((size_t)width * (size_t)height * 4);
    for (int i = 0; i < width * height; i++) {
        data[i * 4 + 0] = color.r;
        data[i * 4 + 1] = color.g;
        data[i * 4 + 2] = color.b;
        data[i * 4 + 3] = color.a;
    }
    return rgba_image(data, width, height);
}

static GfxImage n2_image_from_image(GfxRenderer2DBackend *self, GfxImage image, GfxRectangle rec) {
    (void)self;
    const int rx = (int)rec.x, ry = (int)rec.y;
    const int rw = (int)rec.width, rh = (int)rec.height;
    unsigned char *out = (unsigned char *)malloc((size_t)rw * (size_t)rh * 4);
    const unsigned char *src = (const unsigned char *)image.data;
    if (image.format == GFX_PIXEL_FORMAT_ALPHA_WHITE) {
        // A font atlas (one coverage byte per pixel): the crop comes out as
        // the white-over-alpha RGBA it was before atlases went single-channel.
        for (int y = 0; y < rh; y++) {
            for (int x = 0; x < rw; x++) {
                unsigned char *o = out + ((size_t)y * (size_t)rw + (size_t)x) * 4;
                o[0] = o[1] = o[2] = 255;
                o[3] = src[(size_t)(ry + y) * (size_t)image.width + (size_t)(rx + x)];
            }
        }
        return rgba_image(out, rw, rh);
    }
    for (int y = 0; y < rh; y++) {
        memcpy(out + (size_t)y * (size_t)rw * 4, src + ((size_t)(ry + y) * (size_t)image.width + (size_t)rx) * 4, (size_t)rw * 4);
    }
    return rgba_image(out, rw, rh);
}

static void n2_image_format(GfxRenderer2DBackend *self, GfxImage *image, int new_format) {
    (void)self;
    if (new_format != GFX_PIXEL_FORMAT_R8G8B8A8) {
        fprintf(stderr, "gfx native: ImageFormat only supports RGBA8 today (requested format %d)\n", new_format);
    }
    image->format = GFX_PIXEL_FORMAT_R8G8B8A8;
}

static void n2_image_flip_vertical(GfxRenderer2DBackend *self, GfxImage *image) {
    (void)self;
    unsigned char *data = (unsigned char *)image->data;
    const size_t stride = (size_t)image->width * 4;
    unsigned char *row = (unsigned char *)xmalloc(stride);
    for (int y = 0; y < image->height / 2; y++) {
        unsigned char *a = data + (size_t)y * stride;
        unsigned char *b = data + (size_t)(image->height - 1 - y) * stride;
        memcpy(row, a, stride);
        memcpy(a, b, stride);
        memcpy(b, row, stride);
    }
    free(row);
}

static void n2_image_crop(GfxRenderer2DBackend *self, GfxImage *image, GfxRectangle crop) {
    const GfxImage cropped = self->ops->image_from_image(self, *image, crop);
    free(image->data);
    *image = cropped;
}

static void n2_unload_image(GfxRenderer2DBackend *self, GfxImage image) {
    (void)self;
    free(image.data);
}

static bool n2_export_image(GfxRenderer2DBackend *self, GfxImage image, const char *file_name) {
    (void)self;
    Str encoded = STR_INIT;
    png_encode(image.width, image.height, 4, (const unsigned char *)image.data, image.width * 4, &encoded);
    if (encoded.len == 0) {
        str_free(&encoded);
        return false;
    }
    FILE *fp = fopen(file_name, "wb");
    if (!fp) {
        str_free(&encoded);
        return false;
    }
    const size_t written = fwrite(encoded.ptr, 1, encoded.len, fp);
    fclose(fp);
    const bool ok = written == encoded.len;
    str_free(&encoded);
    return ok;
}

static unsigned char *n2_export_image_to_memory(GfxRenderer2DBackend *self, GfxImage image, const char *file_type, size_t *out_len) {
    (void)self;
    *out_len = 0;
    if (strcmp(file_type, ".png") != 0) {
        fprintf(stderr, "gfx native: ExportImageToMemory: unsupported file type '%s' (only .png)\n", file_type);
        return NULL;
    }
    Str encoded = STR_INIT;
    png_encode(image.width, image.height, 4, (const unsigned char *)image.data, image.width * 4, &encoded);
    if (encoded.len == 0) {
        str_free(&encoded);
        return NULL;
    }
    unsigned char *out = (unsigned char *)xmalloc(encoded.len);
    memcpy(out, encoded.ptr, encoded.len);
    *out_len = encoded.len;
    str_free(&encoded);
    return out;
}

static GfxVector3 n2_color_to_hsv(GfxRenderer2DBackend *self, GfxColor color) {
    (void)self;
    const float r = (float)color.r / 255.0f, g = (float)color.g / 255.0f, b = (float)color.b / 255.0f;
    // std::max({r, g, b}) / std::min({r, g, b}): the first of equals wins.
    float max_c = r, min_c = r;
    if (max_c < g) max_c = g;
    if (max_c < b) max_c = b;
    if (g < min_c) min_c = g;
    if (b < min_c) min_c = b;
    const float delta = max_c - min_c;
    float h = 0.0f;
    if (delta > 1e-6f) {
        if (max_c == r) h = 60.0f * fmodf((g - b) / delta, 6.0f);
        else if (max_c == g) h = 60.0f * ((b - r) / delta + 2.0f);
        else h = 60.0f * ((r - g) / delta + 4.0f);
    }
    if (h < 0.0f) h += 360.0f;
    const float s = max_c <= 1e-6f ? 0.0f : delta / max_c;
    const GfxVector3 out = {h, s, max_c};
    return out;
}

static GfxColor n2_color_from_hsv(GfxRenderer2DBackend *self, float hue, float saturation, float value) {
    (void)self;
    const float c = value * saturation;
    const float hp = fmodf(hue, 360.0f) / 60.0f;
    const float x = c * (1.0f - fabsf(fmodf(hp, 2.0f) - 1.0f));
    float r = 0, g = 0, b = 0;
    if (hp < 1) {
        r = c;
        g = x;
    } else if (hp < 2) {
        r = x;
        g = c;
    } else if (hp < 3) {
        g = c;
        b = x;
    } else if (hp < 4) {
        g = x;
        b = c;
    } else if (hp < 5) {
        r = x;
        b = c;
    } else {
        r = c;
        b = x;
    }
    const float m = value - c;
    const GfxColor out = {(unsigned char)lroundf((r + m) * 255.0f), (unsigned char)lroundf((g + m) * 255.0f),
                          (unsigned char)lroundf((b + m) * 255.0f), 255};
    return out;
}

// -- Textures -------------------------------------------------------------

static GfxTexture2D n2_load_texture_from_image(GfxRenderer2DBackend *self, GfxImage image) {
    (void)self;
    // MEP_GFX_TEX_LOG=1: every upload's size, and the running total, on
    // stderr -- what the GPU half of mep's memory footprint is made of.
    static int tex_log = -1;
    if (tex_log < 0) tex_log = getenv("MEP_GFX_TEX_LOG") != NULL;
    if (tex_log) {
        static double total_mb = 0;
        const double bpp = image.format == GFX_PIXEL_FORMAT_ALPHA_WHITE ? 1.0 : 4.0;
        const double mb = (double)image.width * image.height * bpp / (1024.0 * 1024.0);
        total_mb += mb;
        fprintf(stderr, "[tex] %dx%d %.2f MB (total uploaded %.1f MB)\n", image.width, image.height, mb, total_mb);
    }
    GLuint id = 0;
    gfxglGenTextures(1, &id);
    gfxglBindTexture(GL_TEXTURE_2D, id);
    if (image.format == GFX_PIXEL_FORMAT_ALPHA_WHITE) {
#if defined(__EMSCRIPTEN__)
        // WebGL2 has no texture swizzle: widen to white RGBA here instead.
        const size_t n = (size_t)image.width * (size_t)image.height;
        unsigned char *rgba = (unsigned char *)xmalloc(n * 4);
        const unsigned char *a = (const unsigned char *)image.data;
        for (size_t i = 0; i < n; i++) {
            rgba[i * 4 + 0] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = 255;
            rgba[i * 4 + 3] = a[i];
        }
        gfxglTexImage2D(GL_TEXTURE_2D, 0, (GLint)GL_RGBA8, image.width, image.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        free(rgba);
#else
        // One channel, sampled as (1, 1, 1, coverage): the shader sees
        // exactly what the RGBA atlas gave it.
        gfxglPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        gfxglTexImage2D(GL_TEXTURE_2D, 0, (GLint)GL_R8, image.width, image.height, 0, GL_RED, GL_UNSIGNED_BYTE, image.data);
        gfxglPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, (GLint)GL_ONE_SWIZZLE);
        gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, (GLint)GL_ONE_SWIZZLE);
        gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, (GLint)GL_ONE_SWIZZLE);
        gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, (GLint)GL_RED);
#endif
    } else {
        gfxglTexImage2D(GL_TEXTURE_2D, 0, (GLint)GL_RGBA8, image.width, image.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, image.data);
    }
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)GL_LINEAR);
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (GLint)GL_LINEAR);
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, (GLint)GL_CLAMP_TO_EDGE);
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, (GLint)GL_CLAMP_TO_EDGE);
    const GfxTexture2D tex = {id, image.width, image.height, 1, image.format};
    return tex;
}

static void n2_update_texture(GfxRenderer2DBackend *self, GfxTexture2D texture, const void *pixels) {
    flush_batch_impl(impl_of(self));
    gfxglBindTexture(GL_TEXTURE_2D, texture.id);
    gfxglTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, texture.width, texture.height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
}

static void n2_unload_texture(GfxRenderer2DBackend *self, GfxTexture2D texture) {
    flush_batch_impl(impl_of(self));
    gfxglDeleteTextures(1, &texture.id);
}

static void n2_draw_texture_pro(GfxRenderer2DBackend *self, GfxTexture2D texture, GfxRectangle source, GfxRectangle dest,
                                GfxVector2 origin, float rotation, GfxColor tint) {
    const float tex_w = (float)texture.width, tex_h = (float)texture.height;
    const float u0 = source.x / tex_w, v0 = source.y / tex_h;
    const float u1 = (source.x + source.width) / tex_w, v1 = (source.y + source.height) / tex_h;

    const float x0 = -origin.x, y0 = -origin.y;
    const float x1 = dest.width - origin.x, y1 = dest.height - origin.y;
    // (Unrotated -- every glyph -- needs no sin/cos: cos 0 = 1, sin 0 = 0.)
    float c = 1.0f, s = 0.0f;
    if (rotation != 0.0f) {
        const float rad = rotation * GFX_DEG2RAD;
        c = cosf(rad);
        s = sinf(rad);
    }
#define ROT(X, Y) {dest.x + (X) * c - (Y) * s, dest.y + (X) * s + (Y) * c}
    const GfxVector2 p0 = ROT(x0, y0), p1 = ROT(x1, y0), p2 = ROT(x1, y1), p3 = ROT(x0, y1);
#undef ROT
    const Vtx v[6] = {
        make_vtx(p0.x, p0.y, u0, v0, tint), make_vtx(p1.x, p1.y, u1, v0, tint), make_vtx(p2.x, p2.y, u1, v1, tint),
        make_vtx(p0.x, p0.y, u0, v0, tint), make_vtx(p2.x, p2.y, u1, v1, tint), make_vtx(p3.x, p3.y, u0, v1, tint),
    };
    flush_quad(impl_of(self), texture.id, v);
}

static void n2_draw_texture_ex(GfxRenderer2DBackend *self, GfxTexture2D texture, GfxVector2 position, float rotation, float scale,
                               GfxColor tint) {
    const GfxRectangle source = {0, 0, (float)texture.width, (float)texture.height};
    const GfxRectangle dest = {position.x, position.y, (float)texture.width * scale, (float)texture.height * scale};
    const GfxVector2 origin = {0, 0};
    self->ops->draw_texture_pro(self, texture, source, dest, origin, rotation, tint);
}

static void n2_draw_texture_rec(GfxRenderer2DBackend *self, GfxTexture2D texture, GfxRectangle source, GfxVector2 position,
                                GfxColor tint) {
    // `source`'s width/height may be negative (a caller's deliberate trick
    // to flip which part of the texture gets sampled -- e.g. the 3D
    // modeler's render-texture blit, DrawModel3DPane, uses a negative
    // source.height to flip a render-texture's bottom-up GL row order back
    // to top-down). That sign is meaningful ONLY for the source UV
    // computation inside DrawTexturePro below; the *destination* quad's
    // on-screen size must stay positive regardless, or its geometry gets
    // pushed in the wrong direction (found via CHESS_SET_BENCHMARK_PLAN.md's
    // GUI-toggle work: the model3d viewport blit's quad was being drawn
    // entirely above its own scissor rect and clipped away, rendering as a
    // blank pane -- this was the root cause, not the toggle/lighting code).
    const GfxRectangle dest = {position.x, position.y, fabsf(source.width), fabsf(source.height)};
    const GfxVector2 origin = {0, 0};
    self->ops->draw_texture_pro(self, texture, source, dest, origin, 0.0f, tint);
}

// -- Render targets (framebuffers) ---------------------------------------

static GfxRenderTexture2D n2_load_render_texture(GfxRenderer2DBackend *self, int width, int height) {
    struct Native2DImpl *m = impl_of(self);
    TargetInfo info = {0, 0, 0, width, height};
    gfxglGenTextures(1, &info.color_tex);
    gfxglBindTexture(GL_TEXTURE_2D, info.color_tex);
    gfxglTexImage2D(GL_TEXTURE_2D, 0, (GLint)GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)GL_LINEAR);
    gfxglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (GLint)GL_LINEAR);

    gfxglGenRenderbuffers(1, &info.depth_rb);
    gfxglBindRenderbuffer(GL_RENDERBUFFER, info.depth_rb);
    gfxglRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, width, height);

    gfxglGenFramebuffers(1, &info.fbo);
    gfxglBindFramebuffer(GL_FRAMEBUFFER, info.fbo);
    gfxglFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, info.color_tex, 0);
    gfxglFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, info.depth_rb);
    if (gfxglCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "gfx native: LoadRenderTexture: incomplete framebuffer\n");
    }
    gfxglBindFramebuffer(GL_FRAMEBUFFER, m->current_fbo);

    array_push(&m->targets, info);
    GfxRenderTexture2D rt;
    rt.id = info.fbo;
    const GfxTexture2D color = {info.color_tex, width, height, 1, GFX_PIXEL_FORMAT_R8G8B8A8};
    const GfxTexture2D depth = {info.depth_rb, width, height, 1, 0};
    rt.texture = color;
    rt.depth = depth;
    return rt;
}

static void n2_unload_render_texture(GfxRenderer2DBackend *self, GfxRenderTexture2D target) {
    struct Native2DImpl *m = impl_of(self);
    flush_batch_impl(m);
    for (size_t i = 0; i < m->targets.len; i++) {
        if (m->targets.items[i].fbo == target.id) {
            gfxglDeleteFramebuffers(1, &m->targets.items[i].fbo);
            gfxglDeleteTextures(1, &m->targets.items[i].color_tex);
            gfxglDeleteRenderbuffers(1, &m->targets.items[i].depth_rb);
            array_remove(&m->targets, i);
            return;
        }
    }
}

static void n2_begin_texture_mode(GfxRenderer2DBackend *self, GfxRenderTexture2D target) {
    struct Native2DImpl *m = impl_of(self);
    flush_batch_impl(m);
    gfxglBindFramebuffer(GL_FRAMEBUFFER, target.id);
    m->current_fbo = target.id;
    gfxglViewport(0, 0, target.texture.width, target.texture.height);
    update_projection(m, target.texture.width, target.texture.height);
}

static void n2_end_texture_mode(GfxRenderer2DBackend *self) {
    struct Native2DImpl *m = impl_of(self);
    flush_batch_impl(m);
    gfxglBindFramebuffer(GL_FRAMEBUFFER, 0);
    m->current_fbo = 0;
    int w = 0, h = 0;
    gfx_native_context_framebuffer_size(m->ctx, &w, &h);
    gfxglViewport(0, 0, w, h);
    update_projection(m, w, h);
}

static GfxImage n2_load_image_from_texture(GfxRenderer2DBackend *self, GfxTexture2D texture) {
    struct Native2DImpl *m = impl_of(self);
    flush_batch_impl(m);
    // glGetTexImage doesn't exist on OpenGL ES/WebGL, so texture readback
    // has to go through a framebuffer + glReadPixels (which does) instead
    // -- attach the texture to a throwaway FBO, read it, done. Works
    // identically on desktop GL, so there's no platform branch here.
    unsigned char *data = (unsigned char *)malloc((size_t)texture.width * (size_t)texture.height * 4);
    GLuint fbo = 0;
    gfxglGenFramebuffers(1, &fbo);
    gfxglBindFramebuffer(GL_FRAMEBUFFER, fbo);
    gfxglFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture.id, 0);
    gfxglReadPixels(0, 0, texture.width, texture.height, GL_RGBA, GL_UNSIGNED_BYTE, data);
    gfxglBindFramebuffer(GL_FRAMEBUFFER, m->current_fbo);
    gfxglDeleteFramebuffers(1, &fbo);
    return rgba_image(data, texture.width, texture.height);
}

// glReadPixels returns rows bottom-up ((0,0) is the framebuffer's
// bottom-left corner) with whatever alpha the framebuffer happened to
// have -- raylib's own rlReadScreenPixels flips to top-down and forces
// opaque alpha before handing pixels back (see its own NOTE 1/2
// comments), and every caller on both sides of the gfx bridge (this
// backend's ReadScreenPixels/LoadImageFromScreen, pure_c/ui_agent.c's
// ui.screenshot/render-to-image RPCs) relies on that exact contract
// without flipping/opaquing again themselves.
static unsigned char *read_pixels_flipped(int width, int height) {
    const size_t n = (size_t)width * (size_t)height * 4;
    unsigned char *raw = (unsigned char *)xcalloc(n ? n : 1, 1);
    gfxglReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, raw);
    unsigned char *out = (unsigned char *)malloc(n);
    const size_t row_bytes = (size_t)width * 4;
    for (int y = 0; y < height; y++) {
        unsigned char *dst_row = out + (size_t)(height - 1 - y) * row_bytes;
        memcpy(dst_row, raw + (size_t)y * row_bytes, row_bytes);
        for (size_t x = 0; x < row_bytes; x += 4) dst_row[x + 3] = 255;
    }
    free(raw);
    return out;
}

static GfxImage n2_load_image_from_screen(GfxRenderer2DBackend *self) {
    struct Native2DImpl *m = impl_of(self);
    flush_batch_impl(m);
    const int w = m->target_width, h = m->target_height;
    return rgba_image(read_pixels_flipped(w, h), w, h);
}

static unsigned char *n2_read_screen_pixels(GfxRenderer2DBackend *self, int width, int height) {
    flush_batch_impl(impl_of(self));
    return read_pixels_flipped(width, height);
}

static const GfxNativeRenderer2DOps kNative2DOps = {
    .base = {
        .begin_drawing = n2_begin_drawing,
        .end_drawing = n2_end_drawing,
        .clear_background = n2_clear_background,
        .begin_scissor_mode = n2_begin_scissor_mode,
        .end_scissor_mode = n2_end_scissor_mode,
        .draw_rectangle = n2_draw_rectangle,
        .draw_rectangle_rec = n2_draw_rectangle_rec,
        .draw_rectangle_gradient_ex = n2_draw_rectangle_gradient_ex,
        .draw_rectangle_lines = n2_draw_rectangle_lines,
        .draw_rectangle_lines_ex = n2_draw_rectangle_lines_ex,
        .draw_rectangle_rounded = n2_draw_rectangle_rounded,
        .draw_rectangle_rounded_lines = n2_draw_rectangle_rounded_lines,
        .draw_rectangle_rounded_lines_ex = n2_draw_rectangle_rounded_lines_ex,
        .draw_ellipse_lines = n2_draw_ellipse_lines,
        .draw_line = n2_draw_line,
        .draw_line_ex = n2_draw_line_ex,
        .draw_circle = n2_draw_circle,
        .draw_circle_v = n2_draw_circle_v,
        .draw_circle_lines = n2_draw_circle_lines,
        .draw_ring = n2_draw_ring,
        .draw_triangle = n2_draw_triangle,
        .draw_triangle_fan = n2_draw_triangle_fan,
        .check_collision_point_rec = n2_check_collision_point_rec,
        .load_image = n2_load_image,
        .gen_image_color = n2_gen_image_color,
        .image_from_image = n2_image_from_image,
        .image_format = n2_image_format,
        .image_flip_vertical = n2_image_flip_vertical,
        .image_crop = n2_image_crop,
        .unload_image = n2_unload_image,
        .export_image = n2_export_image,
        .export_image_to_memory = n2_export_image_to_memory,
        .color_to_hsv = n2_color_to_hsv,
        .color_from_hsv = n2_color_from_hsv,
        .load_texture_from_image = n2_load_texture_from_image,
        .update_texture = n2_update_texture,
        .unload_texture = n2_unload_texture,
        .draw_texture_ex = n2_draw_texture_ex,
        .draw_texture_rec = n2_draw_texture_rec,
        .draw_texture_pro = n2_draw_texture_pro,
        .load_render_texture = n2_load_render_texture,
        .unload_render_texture = n2_unload_render_texture,
        .begin_texture_mode = n2_begin_texture_mode,
        .end_texture_mode = n2_end_texture_mode,
        .load_image_from_texture = n2_load_image_from_texture,
        .load_image_from_screen = n2_load_image_from_screen,
        .read_screen_pixels = n2_read_screen_pixels,
    },
    .flush_batch = n2_flush_batch,
    .set_texture_filter = n2_set_texture_filter,
};

const GfxNativeRenderer2DOps *gfx_native_renderer2d_ops(void) { return &kNative2DOps; }

GfxNativeRenderer2D *gfx_native_renderer2d_new(GfxNativeContext *ctx, const GfxNativeRenderer2DOps *ops) {
    GfxNativeRenderer2D *r = (GfxNativeRenderer2D *)xcalloc(1, sizeof *r);
    r->base.ops = &(ops ? ops : &kNative2DOps)->base;
    r->impl = (struct Native2DImpl *)xcalloc(1, sizeof *r->impl);
    r->impl->ctx = ctx;
    r->impl->solid_proj_loc = -1;
    r->impl->stat_since = -1.0;
    return r;
}

void gfx_native_renderer2d_set_sink(GfxNativeRenderer2D *r, NativeRenderer2DSink sink, void *user) {
    r->impl->sink = sink;
    r->impl->sink_user = user;
}

static const GfxNativeRenderer2DOps *ext_ops(GfxNativeRenderer2D *r) { return (const GfxNativeRenderer2DOps *)(const void *)r->base.ops; }

void gfx_native_renderer2d_flush_batch(GfxNativeRenderer2D *r) { ext_ops(r)->flush_batch(r); }

void gfx_native_renderer2d_set_texture_filter(GfxNativeRenderer2D *r, GfxTexture2D texture, GfxTextureFilter filter) {
    ext_ops(r)->set_texture_filter(r, texture, filter);
}
