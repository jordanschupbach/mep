#ifndef MEP_GFX_INPUT_H
#define MEP_GFX_INPUT_H

// Facade over GfxInputBackend (see gfx/backend.h). Same call shapes as the
// raylib input-polling calls they replace.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gfx/backend.h"
#include "gfx/types.h"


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


#endif  // MEP_GFX_INPUT_H
