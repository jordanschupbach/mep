#ifndef MEP_GFX_RENDERER2D_H
#define MEP_GFX_RENDERER2D_H

// Facade over GfxRenderer2DBackend (see gfx/backend.h). Covers the ~86
// Draw* chrome/pane functions in main.cpp -- 2D primitives, scissoring,
// textures, render targets, and the raw screen readback backing the
// mep_screenshot RPC.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/defaults.h"
#include "gfx/backend.h"
#include "gfx/types.h"

#ifdef __cplusplus
extern "C" {
#endif

MEP_BEGIN_C_STRUCT_RETURNS

void gfx_begin_drawing(void);
void gfx_end_drawing(void);
void gfx_clear_background(GfxColor color);
void gfx_begin_scissor_mode(int x, int y, int width, int height);
void gfx_end_scissor_mode(void);
void gfx_draw_rectangle(int x, int y, int width, int height, GfxColor color);
void gfx_draw_rectangle_rec(GfxRectangle rec, GfxColor color);
void gfx_draw_rectangle_gradient_ex(GfxRectangle rec, GfxColor top_left, GfxColor bottom_left, GfxColor top_right, GfxColor bottom_right);
void gfx_draw_rectangle_lines(int x, int y, int width, int height, GfxColor color);
void gfx_draw_rectangle_lines_ex(GfxRectangle rec, float line_thick, GfxColor color);
void gfx_draw_rectangle_rounded(GfxRectangle rec, float roundness, int segments, GfxColor color);
void gfx_draw_rectangle_rounded_lines(GfxRectangle rec, float roundness, int segments, GfxColor color);
void gfx_draw_rectangle_rounded_lines_ex(GfxRectangle rec, float roundness, int segments, float line_thick, GfxColor color);
void gfx_draw_ellipse_lines(int center_x, int center_y, float radius_h, float radius_v, GfxColor color);
void gfx_draw_line(int start_x, int start_y, int end_x, int end_y, GfxColor color);
void gfx_draw_line_ex(GfxVector2 start, GfxVector2 end, float thick, GfxColor color);
void gfx_draw_circle(int center_x, int center_y, float radius, GfxColor color);
void gfx_draw_circle_v(GfxVector2 center, float radius, GfxColor color);
void gfx_draw_circle_lines(int center_x, int center_y, float radius, GfxColor color);
void gfx_draw_ring(GfxVector2 center, float inner_radius, float outer_radius, float start_angle, float end_angle, int segments, GfxColor color);
void gfx_draw_triangle(GfxVector2 v1, GfxVector2 v2, GfxVector2 v3, GfxColor color);
void gfx_draw_triangle_fan(const GfxVector2 *points, int point_count, GfxColor color);
bool gfx_check_collision_point_rec(GfxVector2 point, GfxRectangle rec);
GfxImage gfx_load_image(const char *file_name);
GfxImage gfx_gen_image_color(int width, int height, GfxColor color);
GfxImage gfx_image_from_image(GfxImage image, GfxRectangle rec);
void gfx_image_format(GfxImage *image, int new_format);
void gfx_image_flip_vertical(GfxImage *image);
void gfx_image_crop(GfxImage *image, GfxRectangle crop);
void gfx_unload_image(GfxImage image);
bool gfx_export_image(GfxImage image, const char *file_name);
unsigned char *gfx_export_image_to_memory(GfxImage image, const char *file_type, size_t *out_len);  // malloc'd (NULL when empty); caller frees
GfxVector3 gfx_color_to_hsv(GfxColor color);
GfxColor gfx_color_from_hsv(float hue, float saturation, float value);
GfxTexture2D gfx_load_texture_from_image(GfxImage image);
void gfx_update_texture(GfxTexture2D texture, const void *pixels);
void gfx_unload_texture(GfxTexture2D texture);
void gfx_draw_texture_ex(GfxTexture2D texture, GfxVector2 position, float rotation, float scale, GfxColor tint);
void gfx_draw_texture_rec(GfxTexture2D texture, GfxRectangle source, GfxVector2 position, GfxColor tint);
void gfx_draw_texture_pro(GfxTexture2D texture, GfxRectangle source, GfxRectangle dest, GfxVector2 origin, float rotation, GfxColor tint);
GfxRenderTexture2D gfx_load_render_texture(int width, int height);
void gfx_unload_render_texture(GfxRenderTexture2D target);
void gfx_begin_texture_mode(GfxRenderTexture2D target);
void gfx_end_texture_mode(void);
GfxImage gfx_load_image_from_texture(GfxTexture2D texture);
GfxImage gfx_load_image_from_screen(void);
unsigned char *gfx_read_screen_pixels(int width, int height);

MEP_END_C_STRUCT_RETURNS

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <vector>
#include <cstdlib>

namespace gfx {
inline void BeginDrawing() {
    gfx_begin_drawing();
}
inline void EndDrawing() {
    gfx_end_drawing();
}
inline void ClearBackground(Color color) {
    gfx_clear_background(color);
}
inline void BeginScissorMode(int x, int y, int width, int height) {
    gfx_begin_scissor_mode(x, y, width, height);
}
inline void EndScissorMode() {
    gfx_end_scissor_mode();
}
inline void DrawRectangle(int x, int y, int width, int height, Color color) {
    gfx_draw_rectangle(x, y, width, height, color);
}
inline void DrawRectangleRec(Rectangle rec, Color color) {
    gfx_draw_rectangle_rec(rec, color);
}
inline void DrawRectangleGradientEx(Rectangle rec, Color top_left, Color bottom_left, Color top_right, Color bottom_right) {
    gfx_draw_rectangle_gradient_ex(rec, top_left, bottom_left, top_right, bottom_right);
}
inline void DrawRectangleLines(int x, int y, int width, int height, Color color) {
    gfx_draw_rectangle_lines(x, y, width, height, color);
}
inline void DrawRectangleLinesEx(Rectangle rec, float line_thick, Color color) {
    gfx_draw_rectangle_lines_ex(rec, line_thick, color);
}
inline void DrawRectangleRounded(Rectangle rec, float roundness, int segments, Color color) {
    gfx_draw_rectangle_rounded(rec, roundness, segments, color);
}
inline void DrawRectangleRoundedLines(Rectangle rec, float roundness, int segments, Color color) {
    gfx_draw_rectangle_rounded_lines(rec, roundness, segments, color);
}
inline void DrawRectangleRoundedLinesEx(Rectangle rec, float roundness, int segments, float line_thick, Color color) {
    gfx_draw_rectangle_rounded_lines_ex(rec, roundness, segments, line_thick, color);
}
inline void DrawEllipseLines(int center_x, int center_y, float radius_h, float radius_v, Color color) {
    gfx_draw_ellipse_lines(center_x, center_y, radius_h, radius_v, color);
}
inline void DrawLine(int start_x, int start_y, int end_x, int end_y, Color color) {
    gfx_draw_line(start_x, start_y, end_x, end_y, color);
}
inline void DrawLineEx(Vector2 start, Vector2 end, float thick, Color color) {
    gfx_draw_line_ex(start, end, thick, color);
}
inline void DrawCircle(int center_x, int center_y, float radius, Color color) {
    gfx_draw_circle(center_x, center_y, radius, color);
}
inline void DrawCircleV(Vector2 center, float radius, Color color) {
    gfx_draw_circle_v(center, radius, color);
}
inline void DrawCircleLines(int center_x, int center_y, float radius, Color color) {
    gfx_draw_circle_lines(center_x, center_y, radius, color);
}
inline void DrawRing(Vector2 center, float inner_radius, float outer_radius, float start_angle, float end_angle, int segments, Color color) {
    gfx_draw_ring(center, inner_radius, outer_radius, start_angle, end_angle, segments, color);
}
inline void DrawTriangle(Vector2 v1, Vector2 v2, Vector2 v3, Color color) {
    gfx_draw_triangle(v1, v2, v3, color);
}
inline void DrawTriangleFan(const Vector2 *points, int point_count, Color color) {
    gfx_draw_triangle_fan(points, point_count, color);
}
inline bool CheckCollisionPointRec(Vector2 point, Rectangle rec) {
    return gfx_check_collision_point_rec(point, rec);
}
inline Image LoadImage(const char *file_name) {
    return gfx_load_image(file_name);
}
inline Image GenImageColor(int width, int height, Color color) {
    return gfx_gen_image_color(width, height, color);
}
inline Image ImageFromImage(Image image, Rectangle rec) {
    return gfx_image_from_image(image, rec);
}
inline void ImageFormat(Image *image, int new_format) {
    gfx_image_format(image, new_format);
}
inline void ImageFlipVertical(Image *image) {
    gfx_image_flip_vertical(image);
}
inline void ImageCrop(Image *image, Rectangle crop) {
    gfx_image_crop(image, crop);
}
inline void UnloadImage(Image image) {
    gfx_unload_image(image);
}
inline bool ExportImage(Image image, const char *file_name) {
    return gfx_export_image(image, file_name);
}
inline std::vector<unsigned char> ExportImageToMemory(Image image, const char *file_type) {
    size_t len = 0;
    unsigned char *p = gfx_export_image_to_memory(image, file_type, &len);
    std::vector<unsigned char> out(p, p + (p ? len : 0));
    std::free(p);
    return out;
}
inline Vector3 ColorToHSV(Color color) {
    return gfx_color_to_hsv(color);
}
inline Color ColorFromHSV(float hue, float saturation, float value) {
    return gfx_color_from_hsv(hue, saturation, value);
}
inline Texture2D LoadTextureFromImage(Image image) {
    return gfx_load_texture_from_image(image);
}
inline void UpdateTexture(Texture2D texture, const void *pixels) {
    gfx_update_texture(texture, pixels);
}
inline void UnloadTexture(Texture2D texture) {
    gfx_unload_texture(texture);
}
inline void DrawTextureEx(Texture2D texture, Vector2 position, float rotation, float scale, Color tint) {
    gfx_draw_texture_ex(texture, position, rotation, scale, tint);
}
inline void DrawTextureRec(Texture2D texture, Rectangle source, Vector2 position, Color tint) {
    gfx_draw_texture_rec(texture, source, position, tint);
}
inline void DrawTexturePro(Texture2D texture, Rectangle source, Rectangle dest, Vector2 origin, float rotation, Color tint) {
    gfx_draw_texture_pro(texture, source, dest, origin, rotation, tint);
}
inline RenderTexture2D LoadRenderTexture(int width, int height) {
    return gfx_load_render_texture(width, height);
}
inline void UnloadRenderTexture(RenderTexture2D target) {
    gfx_unload_render_texture(target);
}
inline void BeginTextureMode(RenderTexture2D target) {
    gfx_begin_texture_mode(target);
}
inline void EndTextureMode() {
    gfx_end_texture_mode();
}
inline Image LoadImageFromTexture(Texture2D texture) {
    return gfx_load_image_from_texture(texture);
}
inline Image LoadImageFromScreen() {
    return gfx_load_image_from_screen();
}
inline unsigned char * ReadScreenPixels(int width, int height) {
    return gfx_read_screen_pixels(width, height);
}
}  // namespace gfx
#endif

#endif  // MEP_GFX_RENDERER2D_H
