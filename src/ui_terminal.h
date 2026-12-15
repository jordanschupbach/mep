#ifndef MEP_UI_TERMINAL_H
#define MEP_UI_TERMINAL_H

// Drawing and mouse handling for :terminal panes (C migration Stage 11,
// `ui_terminal.c`): the cell grid, the run-timer pill, and the mouse
// forwarding/selection state machine. C++ reaches these through
// ui_state.h's old-name wrappers.

#include <stdbool.h>

#include "base/defaults.h"
#include "editor_term.h"
#include "gfx/types.h"
#include "vterm.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief A VTerm cell color resolved through the active theme. */
MEP_BEGIN_C_STRUCT_RETURNS
GfxColor ui_vterm_color(const VTermColor *c, bool is_fg);
MEP_END_C_STRUCT_RETURNS
/** @brief The font one cell's glyph (UTF-8, NUL-terminated) draws with: icon, symbol, emoji or g_terminal_font. */
const GfxFont *ui_terminal_cell_font(const char *ch);
/** @brief The run-timer pill against `right`, centred in the band at `top`; skipped left of `min_x`. */
void ui_draw_terminal_run_timer(int buffer_id, float right, float top, float band_h, float min_x);
/** @brief A terminal pane's cell grid (scrollback + live screen), selection and cursor. */
void ui_draw_terminal_grid(const EditorTerminalSession *sess, float x, float y, float w, float h);
/** @brief Mouse forwarding to the child, or local selection/paste, for the focused terminal grid. */
void ui_update_terminal_mouse(void);

#ifdef __cplusplus
}
#endif

#endif  // MEP_UI_TERMINAL_H
