#ifndef MEP_GFX_RENDERER2D_H
#define MEP_GFX_RENDERER2D_H

// Facade over GfxRenderer2DBackend (see gfx/backend.h). Covers the ~86
// Draw* chrome/pane functions in the UI -- 2D primitives, scissoring,
// textures, render targets, and the raw screen readback backing the
// mep_screenshot RPC.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gfx/backend.h"
#include "gfx/types.h"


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


#endif  // MEP_GFX_RENDERER2D_H
