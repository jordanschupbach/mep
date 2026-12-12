#include "gfx/backend.h"

#include <stdio.h>
#include <stdlib.h>

#include "gfx/audio.h"
#include "gfx/input.h"
#include "gfx/platform.h"
#include "gfx/renderer2d.h"
#include "gfx/renderer3d.h"
#include "gfx/text.h"

static GfxBackends g_backends;
static bool g_backends_set = false;

void gfx_set_backends(const GfxBackends *backends) {
    g_backends = *backends;
    g_backends_set = true;
}

void gfx_replace_renderers(GfxRenderer2DBackend *from_2d, GfxRenderer2DBackend *to_2d, GfxRenderer3DBackend *from_3d,
                           GfxRenderer3DBackend *to_3d) {
    if (g_backends.renderer2d == from_2d) g_backends.renderer2d = to_2d;
    if (g_backends.renderer3d == from_3d) g_backends.renderer3d = to_3d;
}

const GfxBackends *gfx_get_backends(void) {
    // A plain assert() here was tried first and stripped by NDEBUG in the
    // Release build (mep's default CMAKE_BUILD_TYPE) -- every gfx_* call
    // then silently dereferenced a null backend pointer and segfaulted
    // with no diagnostic. This check runs in every build configuration on
    // purpose: it should never fire (main() installs a backend before
    // anything else), but if it ever does, a clear message beats a
    // silent crash.
    if (!g_backends_set) {
        fputs("gfx::GetBackends() called before gfx::SetBackends() -- no backend installed\n", stderr);
        abort();
    }
    return &g_backends;
}

// -- Platform facade --

void gfx_init_window(int width, int height, const char *title) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    b->ops->init_window(b, width, height, title);
}

void gfx_close_window(void) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    b->ops->close_window(b);
}

bool gfx_is_window_ready(void) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    return b->ops->is_window_ready(b);
}

bool gfx_window_should_close(void) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    return b->ops->window_should_close(b);
}

void gfx_set_window_resizable(void) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    b->ops->set_window_resizable(b);
}

void gfx_maximize_window(void) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    b->ops->maximize_window(b);
}

bool gfx_is_window_maximized(void) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    return b->ops->is_window_maximized(b);
}

void gfx_set_window_fullscreen(bool on) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    if (!b->ops->set_window_fullscreen) return;
    b->ops->set_window_fullscreen(b, on);
}

bool gfx_supports_window_title_bar_toggle(void) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    if (!b->ops->supports_window_title_bar_toggle) return false;
    return b->ops->supports_window_title_bar_toggle(b);
}

bool gfx_is_window_title_bar_visible(void) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    if (!b->ops->is_window_title_bar_visible) return true;
    return b->ops->is_window_title_bar_visible(b);
}

void gfx_set_window_title_bar_visible(bool visible) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    if (!b->ops->set_window_title_bar_visible) return;
    b->ops->set_window_title_bar_visible(b, visible);
}

void gfx_set_keyboard_focus_proxy(bool on) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    if (!b->ops->set_keyboard_focus_proxy) return;
    b->ops->set_keyboard_focus_proxy(b, on);
}

void gfx_set_target_fps(int fps) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    b->ops->set_target_fps(b, fps);
}

bool gfx_events_this_frame(void) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    if (!b->ops->events_this_frame) return true;
    return b->ops->events_this_frame(b);
}

void gfx_wait_events(double timeout_sec, int extra_fd) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    if (!b->ops->wait_events) return;
    b->ops->wait_events(b, timeout_sec, extra_fd);
}

int gfx_get_screen_width(void) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    return b->ops->get_screen_width(b);
}

int gfx_get_screen_height(void) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    return b->ops->get_screen_height(b);
}

double gfx_get_time(void) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    return b->ops->get_time(b);
}

float gfx_get_frame_time(void) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    return b->ops->get_frame_time(b);
}

void gfx_set_exit_key(GfxKey key) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    b->ops->set_exit_key(b, key);
}

char *gfx_get_clipboard_text(size_t *out_len) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    return b->ops->get_clipboard_text(b, out_len);
}

void gfx_set_clipboard_text(const char *text, size_t text_len) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    b->ops->set_clipboard_text(b, text, text_len);
}

void gfx_set_mouse_cursor(GfxMouseCursor cursor) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    b->ops->set_mouse_cursor(b, cursor);
}

void *gfx_get_native_window_handle(void) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    return b->ops->get_native_window_handle(b);
}

void gfx_set_trace_log_callback(GfxTraceLogCallback callback) {
    GfxPlatformBackend *b = gfx_get_backends()->platform;
    b->ops->set_trace_log_callback(b, callback);
}

// -- Input facade --

bool gfx_is_key_pressed(GfxKey key) {
    GfxInputBackend *b = gfx_get_backends()->input;
    return b->ops->is_key_pressed(b, key);
}

bool gfx_is_key_pressed_repeat(GfxKey key) {
    GfxInputBackend *b = gfx_get_backends()->input;
    return b->ops->is_key_pressed_repeat(b, key);
}

bool gfx_get_key_repeat_rate(double *delay_sec, double *interval_sec) {
    GfxInputBackend *b = gfx_get_backends()->input;
    if (!b->ops->get_key_repeat_rate) return false;
    return b->ops->get_key_repeat_rate(b, delay_sec, interval_sec);
}

bool gfx_is_key_down(GfxKey key) {
    GfxInputBackend *b = gfx_get_backends()->input;
    return b->ops->is_key_down(b, key);
}

bool gfx_is_key_released(GfxKey key) {
    GfxInputBackend *b = gfx_get_backends()->input;
    return b->ops->is_key_released(b, key);
}

GfxKey gfx_get_key_pressed(void) {
    GfxInputBackend *b = gfx_get_backends()->input;
    return b->ops->get_key_pressed(b);
}

int gfx_get_char_pressed(void) {
    GfxInputBackend *b = gfx_get_backends()->input;
    return b->ops->get_char_pressed(b);
}

bool gfx_window_focus_lost_this_frame(void) {
    GfxInputBackend *b = gfx_get_backends()->input;
    return b->ops->window_focus_lost_this_frame(b);
}

bool gfx_is_mouse_button_pressed(GfxMouseButton button) {
    GfxInputBackend *b = gfx_get_backends()->input;
    return b->ops->is_mouse_button_pressed(b, button);
}

bool gfx_is_mouse_button_down(GfxMouseButton button) {
    GfxInputBackend *b = gfx_get_backends()->input;
    return b->ops->is_mouse_button_down(b, button);
}

bool gfx_is_mouse_button_released(GfxMouseButton button) {
    GfxInputBackend *b = gfx_get_backends()->input;
    return b->ops->is_mouse_button_released(b, button);
}

GfxVector2 gfx_get_mouse_position(void) {
    GfxInputBackend *b = gfx_get_backends()->input;
    return b->ops->get_mouse_position(b);
}

GfxVector2 gfx_get_mouse_wheel_move_v(void) {
    GfxInputBackend *b = gfx_get_backends()->input;
    return b->ops->get_mouse_wheel_move_v(b);
}

// -- Audio facade --

void gfx_init_audio_device(void) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    b->ops->init_audio_device(b);
}

bool gfx_is_audio_device_ready(void) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    return b->ops->is_audio_device_ready(b);
}

GfxSound gfx_load_sound(const char *file_name) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    return b->ops->load_sound(b, file_name);
}

GfxSound gfx_load_sound_from_pcm(const int16_t *samples, size_t count, int channels, int rate) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    return b->ops->load_sound_from_pcm(b, samples, count, channels, rate);
}

void gfx_unload_sound(GfxSound sound) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    b->ops->unload_sound(b, sound);
}

void gfx_play_sound(GfxSound sound) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    b->ops->play_sound(b, sound);
}

void gfx_pause_sound(GfxSound sound) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    b->ops->pause_sound(b, sound);
}

void gfx_resume_sound(GfxSound sound) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    b->ops->resume_sound(b, sound);
}

bool gfx_is_sound_playing(GfxSound sound) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    return b->ops->is_sound_playing(b, sound);
}

void gfx_set_sound_volume(GfxSound sound, float volume) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    b->ops->set_sound_volume(b, sound, volume);
}

double gfx_get_sound_time_played(GfxSound sound) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    return b->ops->get_sound_time_played(b, sound);
}

GfxAudioStream gfx_open_audio_stream(int channels, int rate) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    return b->ops->open_audio_stream(b, channels, rate);
}

void gfx_close_audio_stream(GfxAudioStream stream) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    b->ops->close_audio_stream(b, stream);
}

void gfx_push_audio_stream(GfxAudioStream stream, const int16_t *samples, size_t count) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    b->ops->push_audio_stream(b, stream, samples, count);
}

size_t gfx_audio_stream_queued_frames(GfxAudioStream stream) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    return b->ops->audio_stream_queued_frames(b, stream);
}

double gfx_audio_stream_played_seconds(GfxAudioStream stream) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    return b->ops->audio_stream_played_seconds(b, stream);
}

void gfx_set_audio_stream_paused(GfxAudioStream stream, bool paused) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    b->ops->set_audio_stream_paused(b, stream, paused);
}

void gfx_set_audio_stream_volume(GfxAudioStream stream, float volume) {
    GfxAudioBackend *b = gfx_get_backends()->audio;
    b->ops->set_audio_stream_volume(b, stream, volume);
}

// -- Text facade --

GfxFont gfx_load_font_from_memory(const char *file_type, const unsigned char *file_data, int data_size, int font_size, int *codepoints, int codepoint_count) {
    GfxTextBackend *b = gfx_get_backends()->text;
    return b->ops->load_font_from_memory(b, file_type, file_data, data_size, font_size, codepoints, codepoint_count);
}

void gfx_unload_font(GfxFont font) {
    GfxTextBackend *b = gfx_get_backends()->text;
    b->ops->unload_font(b, font);
}

void gfx_set_texture_filter(GfxTexture2D texture, GfxTextureFilter filter) {
    GfxTextBackend *b = gfx_get_backends()->text;
    b->ops->set_texture_filter(b, texture, filter);
}

GfxGlyphInfo *gfx_load_font_data(const unsigned char *file_data, int data_size, int font_size, int *codepoints, int codepoint_count) {
    GfxTextBackend *b = gfx_get_backends()->text;
    return b->ops->load_font_data(b, file_data, data_size, font_size, codepoints, codepoint_count);
}

GfxImage gfx_gen_image_font_atlas(const GfxGlyphInfo *glyphs, GfxRectangle * *glyph_recs, int glyph_count, int font_size, int padding) {
    GfxTextBackend *b = gfx_get_backends()->text;
    return b->ops->gen_image_font_atlas(b, glyphs, glyph_recs, glyph_count, font_size, padding);
}

void gfx_unload_font_data(GfxGlyphInfo *glyphs, int glyph_count) {
    GfxTextBackend *b = gfx_get_backends()->text;
    b->ops->unload_font_data(b, glyphs, glyph_count);
}

void gfx_free_glyph_rects(GfxRectangle *recs) {
    GfxTextBackend *b = gfx_get_backends()->text;
    b->ops->free_glyph_rects(b, recs);
}

int gfx_get_glyph_index(GfxFont font, int codepoint) {
    GfxTextBackend *b = gfx_get_backends()->text;
    return b->ops->get_glyph_index(b, font, codepoint);
}

GfxVector2 gfx_measure_text_ex(GfxFont font, const char *text, float font_size, float spacing) {
    GfxTextBackend *b = gfx_get_backends()->text;
    return b->ops->measure_text_ex(b, font, text, font_size, spacing);
}

void gfx_draw_text_ex(GfxFont font, const char *text, GfxVector2 position, float font_size, float spacing, GfxColor tint) {
    GfxTextBackend *b = gfx_get_backends()->text;
    b->ops->draw_text_ex(b, font, text, position, font_size, spacing, tint);
}

void gfx_draw_text_codepoint(GfxFont font, int codepoint, GfxVector2 position, float font_size, GfxColor tint) {
    GfxTextBackend *b = gfx_get_backends()->text;
    b->ops->draw_text_codepoint(b, font, codepoint, position, font_size, tint);
}

int gfx_get_codepoint_next(const char *text, int *codepoint_size) {
    GfxTextBackend *b = gfx_get_backends()->text;
    return b->ops->get_codepoint_next(b, text, codepoint_size);
}

// -- Renderer2D facade --

void gfx_begin_drawing(void) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->begin_drawing(b);
}

void gfx_end_drawing(void) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->end_drawing(b);
}

void gfx_clear_background(GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->clear_background(b, color);
}

void gfx_begin_scissor_mode(int x, int y, int width, int height) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->begin_scissor_mode(b, x, y, width, height);
}

void gfx_end_scissor_mode(void) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->end_scissor_mode(b);
}

void gfx_draw_rectangle(int x, int y, int width, int height, GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_rectangle(b, x, y, width, height, color);
}

void gfx_draw_rectangle_rec(GfxRectangle rec, GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_rectangle_rec(b, rec, color);
}

void gfx_draw_rectangle_gradient_ex(GfxRectangle rec, GfxColor top_left, GfxColor bottom_left, GfxColor top_right, GfxColor bottom_right) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_rectangle_gradient_ex(b, rec, top_left, bottom_left, top_right, bottom_right);
}

void gfx_draw_rectangle_lines(int x, int y, int width, int height, GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_rectangle_lines(b, x, y, width, height, color);
}

void gfx_draw_rectangle_lines_ex(GfxRectangle rec, float line_thick, GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_rectangle_lines_ex(b, rec, line_thick, color);
}

void gfx_draw_rectangle_rounded(GfxRectangle rec, float roundness, int segments, GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_rectangle_rounded(b, rec, roundness, segments, color);
}

void gfx_draw_rectangle_rounded_lines(GfxRectangle rec, float roundness, int segments, GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_rectangle_rounded_lines(b, rec, roundness, segments, color);
}

void gfx_draw_rectangle_rounded_lines_ex(GfxRectangle rec, float roundness, int segments, float line_thick, GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_rectangle_rounded_lines_ex(b, rec, roundness, segments, line_thick, color);
}

void gfx_draw_ellipse_lines(int center_x, int center_y, float radius_h, float radius_v, GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_ellipse_lines(b, center_x, center_y, radius_h, radius_v, color);
}

void gfx_draw_line(int start_x, int start_y, int end_x, int end_y, GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_line(b, start_x, start_y, end_x, end_y, color);
}

void gfx_draw_line_ex(GfxVector2 start, GfxVector2 end, float thick, GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_line_ex(b, start, end, thick, color);
}

void gfx_draw_circle(int center_x, int center_y, float radius, GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_circle(b, center_x, center_y, radius, color);
}

void gfx_draw_circle_v(GfxVector2 center, float radius, GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_circle_v(b, center, radius, color);
}

void gfx_draw_circle_lines(int center_x, int center_y, float radius, GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_circle_lines(b, center_x, center_y, radius, color);
}

void gfx_draw_ring(GfxVector2 center, float inner_radius, float outer_radius, float start_angle, float end_angle, int segments, GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_ring(b, center, inner_radius, outer_radius, start_angle, end_angle, segments, color);
}

void gfx_draw_triangle(GfxVector2 v1, GfxVector2 v2, GfxVector2 v3, GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_triangle(b, v1, v2, v3, color);
}

void gfx_draw_triangle_fan(const GfxVector2 *points, int point_count, GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_triangle_fan(b, points, point_count, color);
}

bool gfx_check_collision_point_rec(GfxVector2 point, GfxRectangle rec) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    return b->ops->check_collision_point_rec(b, point, rec);
}

GfxImage gfx_load_image(const char *file_name) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    return b->ops->load_image(b, file_name);
}

GfxImage gfx_gen_image_color(int width, int height, GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    return b->ops->gen_image_color(b, width, height, color);
}

GfxImage gfx_image_from_image(GfxImage image, GfxRectangle rec) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    return b->ops->image_from_image(b, image, rec);
}

void gfx_image_format(GfxImage *image, int new_format) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->image_format(b, image, new_format);
}

void gfx_image_flip_vertical(GfxImage *image) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->image_flip_vertical(b, image);
}

void gfx_image_crop(GfxImage *image, GfxRectangle crop) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->image_crop(b, image, crop);
}

void gfx_unload_image(GfxImage image) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->unload_image(b, image);
}

bool gfx_export_image(GfxImage image, const char *file_name) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    return b->ops->export_image(b, image, file_name);
}

unsigned char *gfx_export_image_to_memory(GfxImage image, const char *file_type, size_t *out_len) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    return b->ops->export_image_to_memory(b, image, file_type, out_len);
}

GfxVector3 gfx_color_to_hsv(GfxColor color) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    return b->ops->color_to_hsv(b, color);
}

GfxColor gfx_color_from_hsv(float hue, float saturation, float value) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    return b->ops->color_from_hsv(b, hue, saturation, value);
}

GfxTexture2D gfx_load_texture_from_image(GfxImage image) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    return b->ops->load_texture_from_image(b, image);
}

void gfx_update_texture(GfxTexture2D texture, const void *pixels) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->update_texture(b, texture, pixels);
}

void gfx_unload_texture(GfxTexture2D texture) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->unload_texture(b, texture);
}

void gfx_draw_texture_ex(GfxTexture2D texture, GfxVector2 position, float rotation, float scale, GfxColor tint) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_texture_ex(b, texture, position, rotation, scale, tint);
}

void gfx_draw_texture_rec(GfxTexture2D texture, GfxRectangle source, GfxVector2 position, GfxColor tint) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_texture_rec(b, texture, source, position, tint);
}

void gfx_draw_texture_pro(GfxTexture2D texture, GfxRectangle source, GfxRectangle dest, GfxVector2 origin, float rotation, GfxColor tint) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->draw_texture_pro(b, texture, source, dest, origin, rotation, tint);
}

GfxRenderTexture2D gfx_load_render_texture(int width, int height) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    return b->ops->load_render_texture(b, width, height);
}

void gfx_unload_render_texture(GfxRenderTexture2D target) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->unload_render_texture(b, target);
}

void gfx_begin_texture_mode(GfxRenderTexture2D target) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->begin_texture_mode(b, target);
}

void gfx_end_texture_mode(void) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    b->ops->end_texture_mode(b);
}

GfxImage gfx_load_image_from_texture(GfxTexture2D texture) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    return b->ops->load_image_from_texture(b, texture);
}

GfxImage gfx_load_image_from_screen(void) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    return b->ops->load_image_from_screen(b);
}

unsigned char *gfx_read_screen_pixels(int width, int height) {
    GfxRenderer2DBackend *b = gfx_get_backends()->renderer2d;
    return b->ops->read_screen_pixels(b, width, height);
}

// -- Renderer3D facade --

void gfx_begin_mode_3d(GfxCamera3D camera, int render_width, int render_height) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->begin_mode_3d(b, camera, render_width, render_height);
}

void gfx_end_mode_3d(void) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->end_mode_3d(b);
}

void gfx_draw_grid(int slices, float spacing) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->draw_grid(b, slices, spacing);
}

void gfx_draw_line_3d(GfxVector3 start, GfxVector3 end, GfxColor color) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->draw_line_3d(b, start, end, color);
}

void gfx_draw_cube(GfxVector3 position, float width, float height, float length, GfxColor color) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->draw_cube(b, position, width, height, length, color);
}

void gfx_draw_sphere(GfxVector3 center, float radius, GfxColor color) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->draw_sphere(b, center, radius, color);
}

void gfx_draw_cylinder_ex(GfxVector3 start, GfxVector3 end, float start_radius, float end_radius, int sides, GfxColor color) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->draw_cylinder_ex(b, start, end, start_radius, end_radius, sides, color);
}

void gfx_draw_bounding_box(GfxBoundingBox box, GfxColor color) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->draw_bounding_box(b, box, color);
}

GfxRay gfx_get_screen_to_world_ray_ex(GfxVector2 position, GfxCamera3D camera, int width, int height) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    return b->ops->get_screen_to_world_ray_ex(b, position, camera, width, height);
}

GfxVector2 gfx_get_world_to_screen_ex(GfxVector3 position, GfxCamera3D camera, int width, int height) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    return b->ops->get_world_to_screen_ex(b, position, camera, width, height);
}

GfxModel gfx_load_model(const char *file_name) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    return b->ops->load_model(b, file_name);
}

void gfx_unload_model(GfxModel model) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->unload_model(b, model);
}

void gfx_unload_mesh(GfxMesh mesh) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->unload_mesh(b, mesh);
}

void gfx_upload_mesh(GfxMesh *mesh, bool dynamic) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->upload_mesh(b, mesh, dynamic);
}

void gfx_draw_mesh(GfxMesh mesh, GfxMaterial material, GfxMatrix transform) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->draw_mesh(b, mesh, material, transform);
}

GfxMaterial gfx_load_material_default(void) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    return b->ops->load_material_default(b);
}

GfxMesh gfx_gen_mesh_cube(float width, float height, float length) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    return b->ops->gen_mesh_cube(b, width, height, length);
}

GfxMesh gfx_gen_mesh_sphere(float radius, int rings, int slices) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    return b->ops->gen_mesh_sphere(b, radius, rings, slices);
}

GfxMesh gfx_gen_mesh_cylinder(float radius, float height, int slices) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    return b->ops->gen_mesh_cylinder(b, radius, height, slices);
}

GfxMesh gfx_gen_mesh_cone(float radius, float height, int slices) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    return b->ops->gen_mesh_cone(b, radius, height, slices);
}

GfxMesh gfx_gen_mesh_plane(float width, float length, int res_x, int res_z) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    return b->ops->gen_mesh_plane(b, width, length, res_x, res_z);
}

GfxMesh gfx_gen_mesh_torus(float radius, float size, int rad_seg, int sides) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    return b->ops->gen_mesh_torus(b, radius, size, rad_seg, sides);
}

GfxRayCollision gfx_get_ray_collision_mesh(GfxRay ray, GfxMesh mesh, GfxMatrix transform) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    return b->ops->get_ray_collision_mesh(b, ray, mesh, transform);
}

GfxRayCollision gfx_get_ray_collision_box(GfxRay ray, GfxBoundingBox box) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    return b->ops->get_ray_collision_box(b, ray, box);
}

void gfx_enable_wire_mode(void) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->enable_wire_mode(b);
}

void gfx_disable_wire_mode(void) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->disable_wire_mode(b);
}

void gfx_set_unlit_mode(bool unlit) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->set_unlit_mode(b, unlit);
}

void gfx_set_scene_lights(const GfxSceneLight *lights, int count) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->set_scene_lights(b, lights, count);
}

void gfx_begin_shadow_pass(GfxVector3 light_dir, GfxVector3 scene_min, GfxVector3 scene_max) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->begin_shadow_pass(b, light_dir, scene_min, scene_max);
}

void gfx_draw_mesh_shadow(GfxMesh mesh, GfxMatrix transform) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->draw_mesh_shadow(b, mesh, transform);
}

void gfx_end_shadow_pass(void) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->end_shadow_pass(b);
}

void gfx_push_matrix(void) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->push_matrix(b);
}

void gfx_pop_matrix(void) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->pop_matrix(b);
}

void gfx_translate_matrix(float x, float y, float z) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->translate_matrix(b, x, y, z);
}

void gfx_mult_matrix(const float *matrix_16_column_major) {
    GfxRenderer3DBackend *b = gfx_get_backends()->renderer3d;
    b->ops->mult_matrix(b, matrix_16_column_major);
}
