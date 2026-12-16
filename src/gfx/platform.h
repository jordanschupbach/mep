#ifndef MEP_GFX_PLATFORM_H
#define MEP_GFX_PLATFORM_H

// Facade over GfxPlatformBackend (see gfx/backend.h). Free functions with
// the same shapes as the raylib calls they replace (gfx_ + snake_case
// names), so the window-lifecycle code maps onto raylib's one to one.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gfx/backend.h"
#include "gfx/types.h"


void gfx_init_window(int width, int height, const char *title);
void gfx_close_window(void);
bool gfx_is_window_ready(void);
bool gfx_window_should_close(void);
void gfx_set_window_resizable(void);
void gfx_maximize_window(void);
bool gfx_is_window_maximized(void);
void gfx_set_window_fullscreen(bool on);
bool gfx_supports_window_title_bar_toggle(void);
bool gfx_is_window_title_bar_visible(void);
void gfx_set_window_title_bar_visible(bool visible);
void gfx_set_keyboard_focus_proxy(bool on);
void gfx_set_target_fps(int fps);
bool gfx_events_this_frame(void);
void gfx_wait_events(double timeout_sec, int extra_fd);
int gfx_get_screen_width(void);
int gfx_get_screen_height(void);
double gfx_get_time(void);
float gfx_get_frame_time(void);
void gfx_set_exit_key(GfxKey key);
char *gfx_get_clipboard_text(size_t *out_len);  // malloc'd; caller frees
void gfx_set_clipboard_text(const char *text, size_t text_len);
void gfx_set_mouse_cursor(GfxMouseCursor cursor);
void *gfx_get_native_window_handle(void);
void gfx_set_trace_log_callback(GfxTraceLogCallback callback);


#endif  // MEP_GFX_PLATFORM_H
