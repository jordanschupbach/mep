#ifndef MEP_GFX_INPUT_H
#define MEP_GFX_INPUT_H

// Facade over GfxInputBackend (see gfx/backend.h). Same call shapes as the
// raylib input-polling calls used throughout editor.cpp today.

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

bool gfx_is_key_pressed(GfxKey key);
bool gfx_is_key_pressed_repeat(GfxKey key);
bool gfx_get_key_repeat_rate(double *delay_sec, double *interval_sec);
bool gfx_is_key_down(GfxKey key);
bool gfx_is_key_released(GfxKey key);
GfxKey gfx_get_key_pressed(void);
int gfx_get_char_pressed(void);
bool gfx_window_focus_lost_this_frame(void);
bool gfx_is_mouse_button_pressed(GfxMouseButton button);
bool gfx_is_mouse_button_down(GfxMouseButton button);
bool gfx_is_mouse_button_released(GfxMouseButton button);
GfxVector2 gfx_get_mouse_position(void);
GfxVector2 gfx_get_mouse_wheel_move_v(void);

MEP_END_C_STRUCT_RETURNS

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---

namespace gfx {
inline bool IsKeyPressed(Key key) {
    return gfx_is_key_pressed(static_cast<GfxKey>(key));
}
inline bool IsKeyPressedRepeat(Key key) {
    return gfx_is_key_pressed_repeat(static_cast<GfxKey>(key));
}
inline bool GetKeyRepeatRate(double *delay_sec, double *interval_sec) {
    return gfx_get_key_repeat_rate(delay_sec, interval_sec);
}
inline bool IsKeyDown(Key key) {
    return gfx_is_key_down(static_cast<GfxKey>(key));
}
inline bool IsKeyReleased(Key key) {
    return gfx_is_key_released(static_cast<GfxKey>(key));
}
inline Key GetKeyPressed() {
    return static_cast<Key>(gfx_get_key_pressed());
}
inline int GetCharPressed() {
    return gfx_get_char_pressed();
}
inline bool WindowFocusLostThisFrame() {
    return gfx_window_focus_lost_this_frame();
}
inline bool IsMouseButtonPressed(MouseButton button) {
    return gfx_is_mouse_button_pressed(static_cast<GfxMouseButton>(button));
}
inline bool IsMouseButtonDown(MouseButton button) {
    return gfx_is_mouse_button_down(static_cast<GfxMouseButton>(button));
}
inline bool IsMouseButtonReleased(MouseButton button) {
    return gfx_is_mouse_button_released(static_cast<GfxMouseButton>(button));
}
inline Vector2 GetMousePosition() {
    return gfx_get_mouse_position();
}
inline Vector2 GetMouseWheelMoveV() {
    return gfx_get_mouse_wheel_move_v();
}
}  // namespace gfx
#endif

#endif  // MEP_GFX_INPUT_H
