#ifndef MEP_GFX_PLATFORM_H
#define MEP_GFX_PLATFORM_H

// Facade over GfxPlatformBackend (see gfx/backend.h). Free functions with
// the same names/shapes as the raylib calls they replace, so retargeting
// main.cpp's window-lifecycle code is a mechanical `gfx::` prefix.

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

MEP_END_C_STRUCT_RETURNS

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>
#include <cstdlib>

namespace gfx {
inline void InitWindow(int width, int height, const char *title) {
    gfx_init_window(width, height, title);
}
inline void CloseWindow() {
    gfx_close_window();
}
inline bool IsWindowReady() {
    return gfx_is_window_ready();
}
inline bool WindowShouldClose() {
    return gfx_window_should_close();
}
inline void SetWindowResizable() {
    gfx_set_window_resizable();
}
inline void MaximizeWindow() {
    gfx_maximize_window();
}
inline bool IsWindowMaximized() {
    return gfx_is_window_maximized();
}
inline void SetWindowFullscreen(bool on) {
    gfx_set_window_fullscreen(on);
}
inline bool SupportsWindowTitleBarToggle() {
    return gfx_supports_window_title_bar_toggle();
}
inline bool IsWindowTitleBarVisible() {
    return gfx_is_window_title_bar_visible();
}
inline void SetWindowTitleBarVisible(bool visible) {
    gfx_set_window_title_bar_visible(visible);
}
inline void SetKeyboardFocusProxy(bool on) {
    gfx_set_keyboard_focus_proxy(on);
}
inline void SetTargetFPS(int fps) {
    gfx_set_target_fps(fps);
}
inline bool EventsThisFrame() {
    return gfx_events_this_frame();
}
inline void WaitEvents(double timeout_sec, int extra_fd = -1) {
    gfx_wait_events(timeout_sec, extra_fd);
}
inline int GetScreenWidth() {
    return gfx_get_screen_width();
}
inline int GetScreenHeight() {
    return gfx_get_screen_height();
}
inline double GetTime() {
    return gfx_get_time();
}
inline float GetFrameTime() {
    return gfx_get_frame_time();
}
inline void SetExitKey(Key key) {
    gfx_set_exit_key(static_cast<GfxKey>(key));
}
inline std::string GetClipboardText() {
    size_t len = 0;
    char *p = gfx_get_clipboard_text(&len);
    std::string out(p ? p : "", p ? len : 0);
    std::free(p);
    return out;
}
inline void SetClipboardText(const std::string &text) {
    gfx_set_clipboard_text(text.data(), text.size());
}
inline void SetMouseCursor(MouseCursor cursor) {
    gfx_set_mouse_cursor(static_cast<GfxMouseCursor>(cursor));
}
inline void * GetNativeWindowHandle() {
    return gfx_get_native_window_handle();
}
inline void SetTraceLogCallback(IPlatformBackend::TraceLogCallback callback) {
    gfx_set_trace_log_callback(callback);
}
}  // namespace gfx
#endif

#endif  // MEP_GFX_PLATFORM_H
