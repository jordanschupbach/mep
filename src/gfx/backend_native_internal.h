#ifndef MEP_GFX_BACKEND_NATIVE_INTERNAL_H
#define MEP_GFX_BACKEND_NATIVE_INTERNAL_H

// Internal wiring shared by the native backend's files -- not part of
// gfx/'s public API, just split out so the substantial renderer/text
// implementations don't have to live inline in one file.

#include <stdint.h>

#include "gfx/backend.h"

#ifdef __cplusplus
extern "C" {
#endif

// The window/context the platform layer owns and the renderers draw
// through (X11: backend_native.c). Only the framebuffer size and
// present operations are touched from outside the platform layer --
// exposed as plain functions rather than the underlying X11 Display*/
// Window/GLXContext themselves, so those types (and the Xlib.h includes
// they'd require) stay confined to the platform file.
typedef struct GfxNativeContext GfxNativeContext;
void gfx_native_context_framebuffer_size(GfxNativeContext *ctx, int *w, int *h);
void gfx_native_context_swap_buffers(GfxNativeContext *ctx);
// The 2D renderer's pending batch drawn now: whatever else issues GL
// (the 3D renderer, a texture's filter changing) calls this first, so
// draws reach the screen in the order they were made.
void gfx_native_context_flush_2d(GfxNativeContext *ctx);
// Replaces the flush hook; `free_user` (may be NULL) releases the
// previous `user` when it is replaced.
void gfx_native_context_set_flush_2d(GfxNativeContext *ctx, void (*fn)(void *user), void *user, void (*free_user)(void *user));
// The CPU renderer's counterpart of gfx_native_context_swap_buffers:
// shows a finished frame (tightly packed RGBA8 rows, top row first) in
// the window with a plain XPutImage, then paces the frame the same way.
void gfx_native_context_present_pixels(GfxNativeContext *ctx, const uint32_t *rgba, int w, int h);

#if !defined(_WIN32) && !defined(__APPLE__)
// The platform layer in C (X11: backend_native.c; the browser:
// backend_native_emscripten.c).
GfxNativeContext *gfx_native_context_new(void);
// Called by InitWindow once it has fallen back to the CPU renderer.
void gfx_native_context_set_on_software(GfxNativeContext *ctx, void (*fn)(void *user), void *user);
GfxPlatformBackend *gfx_native_platform_new(GfxNativeContext *ctx);
GfxInputBackend *gfx_native_input_new(GfxNativeContext *ctx);
#endif

// -- The 2D renderer (backend_native_renderer2d.c) --------------------------

// One vertex of the 2D renderer's draw stream: position, texture
// coordinate, colour (0..1 floats). The GL renderer batches these into a
// VBO; the CPU renderer rasterizes them (see NativeRenderer2DSink below).
typedef struct NativeVtx2D {
    float x, y, u, v, r, g, b, a;
} NativeVtx2D;

// Where the native 2D renderer's draws go instead of GL when a sink is
// installed: `texture` is 0 for a solid fill, `mode` is 1 (lines), 2 (a
// line loop) or 4 (triangles) -- GL's own primitive numbers.
typedef void (*NativeRenderer2DSink)(void *user, unsigned texture, const NativeVtx2D *verts, int count, int mode);

typedef struct GfxNativeRenderer2D GfxNativeRenderer2D;

// The 2D renderer's ops: the interface's, plus two of its own that the
// CPU renderer overrides too.
typedef struct GfxNativeRenderer2DOps {
    GfxRenderer2DBackendOps base;
    // Draws the pending batch now (see backend_native_renderer2d.c).
    void (*flush_batch)(GfxNativeRenderer2D *self);
    // The text backend's SetTextureFilter lands here, since what a
    // texture is depends on which renderer made it.
    void (*set_texture_filter)(GfxNativeRenderer2D *self, GfxTexture2D texture, GfxTextureFilter filter);
} GfxNativeRenderer2DOps;

struct GfxNativeRenderer2D {
    GfxRenderer2DBackend base;  // base.ops is a GfxNativeRenderer2DOps
    struct Native2DImpl *impl;
    void *ext;  // the CPU renderer's own state
};

// The GL renderer's own ops, for a renderer that overrides some of them
// (the CPU one) to start from.
const GfxNativeRenderer2DOps *gfx_native_renderer2d_ops(void);
// `ops` NULL: the GL renderer's.
GfxNativeRenderer2D *gfx_native_renderer2d_new(GfxNativeContext *ctx, const GfxNativeRenderer2DOps *ops);
// Routes every primitive the renderer builds (rounded rectangles, rings,
// thick lines, ...) to `sink` instead of GL -- how the CPU renderer
// reuses that geometry without a GL context.
void gfx_native_renderer2d_set_sink(GfxNativeRenderer2D *r, NativeRenderer2DSink sink, void *user);
void gfx_native_renderer2d_flush_batch(GfxNativeRenderer2D *r);
void gfx_native_renderer2d_set_texture_filter(GfxNativeRenderer2D *r, GfxTexture2D texture, GfxTextureFilter filter);

// -- The text backend (backend_native_text.c) --------------------------------

// Glyphs draw through `renderer2d` (InitWindow switches it to the CPU
// one when there is no usable OpenGL).
GfxTextBackend *gfx_native_text_new(GfxNativeRenderer2D *renderer2d);
void gfx_native_text_set_renderer2d(GfxTextBackend *text, GfxNativeRenderer2D *renderer2d);

// -- The 3D renderer (backend_native_renderer3d.c) ---------------------------

typedef struct GfxNativeRenderer3D GfxNativeRenderer3D;

struct GfxNativeRenderer3D {
    GfxRenderer3DBackend base;
    struct Native3DImpl *impl;
    void *ext;  // the CPU renderer's own state
};

// The GL renderer's own ops, for a renderer that overrides some of them
// (the CPU one) to start from.
const GfxRenderer3DBackendOps *gfx_native_renderer3d_ops(void);
// `ops` NULL: the GL renderer's.
GfxNativeRenderer3D *gfx_native_renderer3d_new(GfxNativeContext *ctx, const GfxRenderer3DBackendOps *ops);

// Geometry the GL 3D renderer builds for its debug/gizmo primitives,
// shared with the CPU renderer so both draw the same shapes (flat
// triangle lists / line pairs, x/y/z per vertex).
typedef struct GfxVec3Array {
    GfxVector3 *items;
    size_t len, cap;
} GfxVec3Array;
void gfx_native3d_append_cube_tris(GfxVec3Array *out, GfxVector3 center, float half_w, float half_h, float half_l);
void gfx_native3d_append_sphere_tris(GfxVec3Array *out, GfxVector3 center, float radius);
void gfx_native3d_append_cylinder_tris(GfxVec3Array *out, GfxVector3 start, GfxVector3 end, float r0, float r1, int sides);
void gfx_native3d_grid_lines(GfxVec3Array *out, int slices, float spacing);
void gfx_native3d_box_lines(GfxVec3Array *out, GfxBoundingBox box);
// Per-vertex normals for a mesh that has none (area-weighted, the same
// fallback UploadMesh computes for the GL path): malloc'd, vertexCount*3.
float *gfx_native3d_fallback_normals(const GfxMesh *mesh);
MEP_BEGIN_C_STRUCT_RETURNS
// The single light a scene with none of its own is lit by.
GfxSceneLight gfx_native3d_legacy_key_light(void);
MEP_END_C_STRUCT_RETURNS

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32) && !defined(__APPLE__)
// -- The CPU renderer's 2D half (backend_software.c) -------------------------

// The CPU fallback for machines with no usable OpenGL (no libGL, no GLX
// visual, or no 3.3 core context): draws into an RGBA8 framebuffer in
// memory and shows it with XPutImage. Shapes come from the GL renderer's
// own geometry (via the sink); textures and render targets live in memory.
GfxNativeRenderer2D *gfx_software_renderer2d_new(GfxNativeContext *ctx);

// For the CPU 3D renderer: one vertex as the rasterizer takes it: x/y in
// gfx pixel space (top-left origin), z the 0..1 window depth, w_inv
// 1/clip-w for perspective-correct interpolation (1 in 2D), u/v texture
// coords, r..a a multiplied colour, sr..sb an added (specular) colour.
typedef struct GfxRasterVtx {
    float x, y, z, w_inv, u, v, r, g, b, a, sr, sg, sb;
} GfxRasterVtx;
// `texture` 0 = untextured. depth: test (LESS) and write the target's
// depth buffer -- what GL_DEPTH_TEST does in BeginMode3D.
void gfx_software2d_raster_triangle(GfxNativeRenderer2D *r, const GfxRasterVtx *a, const GfxRasterVtx *b, const GfxRasterVtx *c,
                                    unsigned texture, bool depth);
void gfx_software2d_raster_line(GfxNativeRenderer2D *r, const GfxRasterVtx *a, const GfxRasterVtx *b, bool depth);
void gfx_software2d_target_size(GfxNativeRenderer2D *r, int *w, int *h);

// The CPU renderer's 3D half: Gouraud lighting, no shadow maps; draws
// through the CPU 2D renderer `r2d`.
GfxNativeRenderer3D *gfx_software_renderer3d_new(GfxNativeContext *ctx, GfxNativeRenderer2D *r2d);
#endif

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the platform files are C. ---
#include <functional>

namespace gfx {

// The emscripten/Win32/macOS backends' own context (each defines it and
// these functions, C++ still), which their extern "C" wrappers expose as
// the GfxNativeContext API above.
struct NativeContext;
void NativeContextFramebufferSize(NativeContext *ctx, int *w, int *h);
void NativeContextSwapBuffers(NativeContext *ctx);
void NativeContextFlush2D(NativeContext *ctx);
void NativeContextSetFlush2D(NativeContext *ctx, std::function<void()> fn);

}  // namespace gfx
#endif  // __cplusplus

#endif  // MEP_GFX_BACKEND_NATIVE_INTERNAL_H
