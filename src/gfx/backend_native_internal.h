#pragma once

#include <cstdint>
#include <functional>
#include <vector>

// Internal wiring shared by gfx/backend_native.cpp and its
// renderer2d/text implementation files (backend_native_renderer2d.cpp,
// backend_native_text.cpp) -- not part of gfx/'s public API, just split
// out so those two substantial implementations don't have to live
// inline inside backend_native.cpp itself.

#include "gfx/backend.h"

namespace gfx {

// The same NativeContext backend_native.cpp's Platform/Input classes use
// (defined there); forward-declared here so the renderer2d/text classes
// below can take a pointer to it without a circular include. Only the
// framebuffer size and swap-buffers operations are touched from outside
// backend_native.cpp today -- exposed as plain functions rather than the
// underlying X11 Display*/Window/GLXContext themselves, so those types
// (and the Xlib.h/GL/glx.h includes they'd require) stay confined to
// backend_native.cpp.
struct NativeContext;
void NativeContextFramebufferSize(NativeContext *ctx, int *w, int *h);
void NativeContextSwapBuffers(NativeContext *ctx);
// The 2D renderer's pending batch drawn now: whatever else issues GL
// (the 3D renderer, a texture's filter changing) calls this first, so
// draws reach the screen in the order they were made.
void NativeContextFlush2D(NativeContext *ctx);
void NativeContextSetFlush2D(NativeContext *ctx, std::function<void()> fn);
// The CPU renderer's counterpart of NativeContextSwapBuffers: shows a
// finished frame (tightly packed RGBA8 rows, top row first) in the window
// with a plain XPutImage, then paces the frame the same way.
void NativeContextPresentPixels(NativeContext *ctx, const uint32_t *rgba, int w, int h);

// One vertex of the 2D renderer's draw stream: position, texture
// coordinate, colour (0..1 floats). The GL renderer batches these into a
// VBO; the CPU renderer rasterizes them (see Renderer2DSink below).
struct NativeVtx2D {
    float x, y, u, v, r, g, b, a;
};

// Where NativeRenderer2DBackend's draws go instead of GL when a sink is
// installed: `texture` is 0 for a solid fill, `mode` is 1 (lines), 2 (a
// line loop) or 4 (triangles) -- GL's own primitive numbers.
using Renderer2DSink = std::function<void(unsigned texture, const NativeVtx2D *verts, int count, int mode)>;

// Geometry the GL 3D renderer builds for its debug/gizmo primitives,
// shared with the CPU renderer so both draw the same shapes (flat
// triangle lists, x/y/z per vertex).
namespace native3d {
void AppendCubeTris(std::vector<Vector3> &out, Vector3 center, float half_w, float half_h, float half_l);
void AppendSphereTris(std::vector<Vector3> &out, Vector3 center, float radius);
void AppendCylinderTris(std::vector<Vector3> &out, Vector3 start, Vector3 end, float r0, float r1, int sides);
// Per-vertex normals for a mesh that has none (area-weighted, the same
// fallback UploadMesh computes for the GL path).
std::vector<float> FallbackNormals(const Mesh &mesh);
}  // namespace native3d

class NativeAudioBackend : public IAudioBackend {
public:
    NativeAudioBackend();
    ~NativeAudioBackend() override;
    NativeAudioBackend(const NativeAudioBackend &) = delete;
    NativeAudioBackend &operator=(const NativeAudioBackend &) = delete;

    void InitAudioDevice() override;
    bool IsAudioDeviceReady() override;
    Sound LoadSound(const char *file_name) override;
    Sound LoadSoundFromPcm(const int16_t *samples, size_t count, int channels, int rate) override;
    void UnloadSound(Sound sound) override;
    void PlaySound(Sound sound) override;
    void PauseSound(Sound sound) override;
    void ResumeSound(Sound sound) override;
    bool IsSoundPlaying(Sound sound) override;
    void SetSoundVolume(Sound sound, float volume) override;
    double GetSoundTimePlayed(Sound sound) override;
    AudioStream OpenAudioStream(int channels, int rate) override;
    void CloseAudioStream(AudioStream stream) override;
    void PushAudioStream(AudioStream stream, const int16_t *samples, size_t count) override;
    size_t AudioStreamQueuedFrames(AudioStream stream) override;
    double AudioStreamPlayedSeconds(AudioStream stream) override;
    void SetAudioStreamPaused(AudioStream stream, bool paused) override;
    void SetAudioStreamVolume(AudioStream stream, float volume) override;

private:
    struct Impl;
    Impl *impl_;
};

class NativeRenderer2DBackend : public IRenderer2DBackend {
public:
    explicit NativeRenderer2DBackend(NativeContext *ctx);
    ~NativeRenderer2DBackend() override;
    NativeRenderer2DBackend(const NativeRenderer2DBackend &) = delete;
    NativeRenderer2DBackend &operator=(const NativeRenderer2DBackend &) = delete;

    void BeginDrawing() override;
    // Draws the pending batch now (see this class's .cpp).
    virtual void FlushBatch();
    // The text backend's SetTextureFilter lands here, since what a
    // texture is depends on which renderer made it.
    virtual void SetTextureFilter(Texture2D texture, TextureFilter filter);
    void EndDrawing() override;
    void ClearBackground(Color color) override;
    void BeginScissorMode(int x, int y, int width, int height) override;
    void EndScissorMode() override;

    void DrawRectangle(int x, int y, int width, int height, Color color) override;
    void DrawRectangleRec(Rectangle rec, Color color) override;
    void DrawRectangleGradientEx(Rectangle rec, Color top_left, Color bottom_left, Color top_right,
                                  Color bottom_right) override;
    void DrawRectangleLines(int x, int y, int width, int height, Color color) override;
    void DrawRectangleLinesEx(Rectangle rec, float line_thick, Color color) override;
    void DrawRectangleRounded(Rectangle rec, float roundness, int segments, Color color) override;
    void DrawRectangleRoundedLines(Rectangle rec, float roundness, int segments, Color color) override;
    void DrawRectangleRoundedLinesEx(Rectangle rec, float roundness, int segments, float line_thick,
                                      Color color) override;
    void DrawEllipseLines(int center_x, int center_y, float radius_h, float radius_v, Color color) override;
    void DrawLine(int start_x, int start_y, int end_x, int end_y, Color color) override;
    void DrawLineEx(Vector2 start, Vector2 end, float thick, Color color) override;
    void DrawCircle(int center_x, int center_y, float radius, Color color) override;
    void DrawCircleV(Vector2 center, float radius, Color color) override;
    void DrawCircleLines(int center_x, int center_y, float radius, Color color) override;
    void DrawRing(Vector2 center, float inner_radius, float outer_radius, float start_angle, float end_angle,
                  int segments, Color color) override;
    void DrawTriangle(Vector2 v1, Vector2 v2, Vector2 v3, Color color) override;
    void DrawTriangleFan(const Vector2 *points, int point_count, Color color) override;

    bool CheckCollisionPointRec(Vector2 point, Rectangle rec) override;

    Image LoadImage(const char *file_name) override;
    Image GenImageColor(int width, int height, Color color) override;
    Image ImageFromImage(Image image, Rectangle rec) override;
    void ImageFormat(Image *image, int new_format) override;
    void ImageFlipVertical(Image *image) override;
    void ImageCrop(Image *image, Rectangle crop) override;
    void UnloadImage(Image image) override;
    bool ExportImage(Image image, const char *file_name) override;
    std::vector<unsigned char> ExportImageToMemory(Image image, const char *file_type) override;
    Vector3 ColorToHSV(Color color) override;
    Color ColorFromHSV(float hue, float saturation, float value) override;

    Texture2D LoadTextureFromImage(Image image) override;
    void UpdateTexture(Texture2D texture, const void *pixels) override;
    void UnloadTexture(Texture2D texture) override;
    void DrawTextureEx(Texture2D texture, Vector2 position, float rotation, float scale, Color tint) override;
    void DrawTextureRec(Texture2D texture, Rectangle source, Vector2 position, Color tint) override;
    void DrawTexturePro(Texture2D texture, Rectangle source, Rectangle dest, Vector2 origin, float rotation,
                         Color tint) override;

    RenderTexture2D LoadRenderTexture(int width, int height) override;
    void UnloadRenderTexture(RenderTexture2D target) override;
    void BeginTextureMode(RenderTexture2D target) override;
    void EndTextureMode() override;
    Image LoadImageFromTexture(Texture2D texture) override;
    Image LoadImageFromScreen() override;
    unsigned char *ReadScreenPixels(int width, int height) override;

protected:
    // Routes every primitive this class builds (rounded rectangles, rings,
    // thick lines, ...) to `sink` instead of GL -- how the CPU renderer
    // reuses the geometry below without a GL context.
    void SetSink(Renderer2DSink sink);

private:
    void EnsureInit();

    struct Impl;
    Impl *impl_;
};

class NativeTextBackend : public ITextBackend {
public:
    explicit NativeTextBackend(NativeRenderer2DBackend *renderer2d);
    ~NativeTextBackend() override;
    // Glyphs draw through this renderer (InitWindow switches it to the CPU
    // one when there is no usable OpenGL).
    void SetRenderer2D(NativeRenderer2DBackend *renderer2d);
    NativeTextBackend(const NativeTextBackend &) = delete;
    NativeTextBackend &operator=(const NativeTextBackend &) = delete;

    Font LoadFontFromMemory(const char *file_type, const unsigned char *file_data, int data_size, int font_size,
                             int *codepoints, int codepoint_count) override;
    void UnloadFont(Font font) override;
    void SetTextureFilter(Texture2D texture, TextureFilter filter) override;
    GlyphInfo *LoadFontData(const unsigned char *file_data, int data_size, int font_size, int *codepoints,
                             int codepoint_count) override;
    Image GenImageFontAtlas(const GlyphInfo *glyphs, Rectangle **glyph_recs, int glyph_count, int font_size,
                             int padding) override;
    void UnloadFontData(GlyphInfo *glyphs, int glyph_count) override;
    void FreeGlyphRects(Rectangle *recs) override;
    int GetGlyphIndex(Font font, int codepoint) override;
    Vector2 MeasureTextEx(Font font, const char *text, float font_size, float spacing) override;
    void DrawTextEx(Font font, const char *text, Vector2 position, float font_size, float spacing,
                     Color tint) override;
    void DrawTextCodepoint(Font font, int codepoint, Vector2 position, float font_size, Color tint) override;
    int GetCodepointNext(const char *text, int *codepoint_size) override;

private:
    struct Impl;
    Impl *impl_;
};

class NativeRenderer3DBackend : public IRenderer3DBackend {
public:
    explicit NativeRenderer3DBackend(NativeContext *ctx);
    ~NativeRenderer3DBackend() override;
    NativeRenderer3DBackend(const NativeRenderer3DBackend &) = delete;
    NativeRenderer3DBackend &operator=(const NativeRenderer3DBackend &) = delete;

    void BeginMode3D(Camera3D camera, int render_width, int render_height) override;
    void EndMode3D() override;
    void DrawGrid(int slices, float spacing) override;
    void DrawLine3D(Vector3 start, Vector3 end, Color color) override;
    void DrawCube(Vector3 position, float width, float height, float length, Color color) override;
    void DrawSphere(Vector3 center, float radius, Color color) override;
    void DrawCylinderEx(Vector3 start, Vector3 end, float start_radius, float end_radius, int sides,
                         Color color) override;
    void DrawBoundingBox(BoundingBox box, Color color) override;

    Ray GetScreenToWorldRayEx(Vector2 position, Camera3D camera, int width, int height) override;
    Vector2 GetWorldToScreenEx(Vector3 position, Camera3D camera, int width, int height) override;

    Model LoadModel(const char *file_name) override;
    void UnloadModel(Model model) override;
    void UnloadMesh(Mesh mesh) override;
    void UploadMesh(Mesh *mesh, bool dynamic) override;
    void DrawMesh(Mesh mesh, Material material, Matrix transform) override;
    Material LoadMaterialDefault() override;

    Mesh GenMeshCube(float width, float height, float length) override;
    Mesh GenMeshSphere(float radius, int rings, int slices) override;
    Mesh GenMeshCylinder(float radius, float height, int slices) override;
    Mesh GenMeshCone(float radius, float height, int slices) override;
    Mesh GenMeshPlane(float width, float length, int res_x, int res_z) override;
    Mesh GenMeshTorus(float radius, float size, int rad_seg, int sides) override;

    RayCollision GetRayCollisionMesh(Ray ray, Mesh mesh, Matrix transform) override;
    RayCollision GetRayCollisionBox(Ray ray, BoundingBox box) override;

    void EnableWireMode() override;
    void DisableWireMode() override;
    void SetUnlitMode(bool unlit) override;
    void SetSceneLights(const SceneLight *lights, int count) override;
    void BeginShadowPass(Vector3 light_dir, Vector3 scene_min, Vector3 scene_max) override;
    void DrawMeshShadow(Mesh mesh, Matrix transform) override;
    void EndShadowPass() override;
    void PushMatrix() override;
    void PopMatrix() override;
    void TranslateMatrix(float x, float y, float z) override;
    void MultMatrix(const float *matrix_16_column_major) override;

private:
    struct Impl;
    Impl *impl_;
};

// The CPU fallback for machines with no usable OpenGL (no libGL, no GLX
// visual, or no 3.3 core context): draws into an RGBA8 framebuffer in
// memory and shows it with XPutImage. Shapes come from the GL renderer's
// own geometry (via SetSink); textures and render targets live in memory.
// See backend_software.cpp.
class SoftwareRenderer2DBackend : public NativeRenderer2DBackend {
public:
    explicit SoftwareRenderer2DBackend(NativeContext *ctx);
    ~SoftwareRenderer2DBackend() override;

    void BeginDrawing() override;
    void FlushBatch() override {}
    void SetTextureFilter(Texture2D texture, TextureFilter filter) override;
    void EndDrawing() override;
    void ClearBackground(Color color) override;
    void BeginScissorMode(int x, int y, int width, int height) override;
    void EndScissorMode() override;

    void DrawRectangle(int x, int y, int width, int height, Color color) override;
    void DrawRectangleRec(Rectangle rec, Color color) override;
    void DrawTexturePro(Texture2D texture, Rectangle source, Rectangle dest, Vector2 origin, float rotation,
                        Color tint) override;

    Texture2D LoadTextureFromImage(Image image) override;
    void UpdateTexture(Texture2D texture, const void *pixels) override;
    void UnloadTexture(Texture2D texture) override;

    RenderTexture2D LoadRenderTexture(int width, int height) override;
    void UnloadRenderTexture(RenderTexture2D target) override;
    void BeginTextureMode(RenderTexture2D target) override;
    void EndTextureMode() override;
    Image LoadImageFromTexture(Texture2D texture) override;
    Image LoadImageFromScreen() override;
    unsigned char *ReadScreenPixels(int width, int height) override;

    // -- For SoftwareRenderer3DBackend -------------------------------------
    // One vertex as the rasterizer takes it: x/y in gfx:: pixel space
    // (top-left origin), z the 0..1 window depth, w_inv 1/clip-w for
    // perspective-correct interpolation (1 in 2D), u/v texture coords,
    // r..a a multiplied colour, sr..sb an added (specular) colour.
    struct RasterVtx {
        float x, y, z, w_inv, u, v, r, g, b, a, sr, sg, sb;
    };
    // `texture` 0 = untextured. depth: test (LESS) and write the target's
    // depth buffer -- what GL_DEPTH_TEST does in BeginMode3D.
    void RasterTriangle(const RasterVtx &a, const RasterVtx &b, const RasterVtx &c, unsigned texture, bool depth);
    void RasterLine(const RasterVtx &a, const RasterVtx &b, bool depth);
    void TargetSize(int *w, int *h) const;

private:
    struct Soft;
    Soft *soft_;
};

class SoftwareRenderer3DBackend : public NativeRenderer3DBackend {
public:
    SoftwareRenderer3DBackend(NativeContext *ctx, SoftwareRenderer2DBackend *r2d);
    ~SoftwareRenderer3DBackend() override;

    void BeginMode3D(Camera3D camera, int render_width, int render_height) override;
    void EndMode3D() override;
    void DrawGrid(int slices, float spacing) override;
    void DrawLine3D(Vector3 start, Vector3 end, Color color) override;
    void DrawCube(Vector3 position, float width, float height, float length, Color color) override;
    void DrawSphere(Vector3 center, float radius, Color color) override;
    void DrawCylinderEx(Vector3 start, Vector3 end, float start_radius, float end_radius, int sides,
                        Color color) override;
    void DrawBoundingBox(BoundingBox box, Color color) override;

    void UnloadMesh(Mesh mesh) override;
    void UploadMesh(Mesh *mesh, bool dynamic) override;
    void DrawMesh(Mesh mesh, Material material, Matrix transform) override;

    void EnableWireMode() override;
    void DisableWireMode() override;
    void SetUnlitMode(bool unlit) override;
    void SetSceneLights(const SceneLight *lights, int count) override;
    // No shadow maps on the CPU: the pass is accepted and skipped.
    void BeginShadowPass(Vector3 light_dir, Vector3 scene_min, Vector3 scene_max) override;
    void DrawMeshShadow(Mesh mesh, Matrix transform) override;
    void EndShadowPass() override;
    void PushMatrix() override;
    void PopMatrix() override;
    void TranslateMatrix(float x, float y, float z) override;
    void MultMatrix(const float *matrix_16_column_major) override;

private:
    struct Soft;
    Soft *soft_;
};

}  // namespace gfx
