#ifndef MEP_UI_POPUPS_H
#define MEP_UI_POPUPS_H

// Transient popups drawn over the panes: the toast stack, the insert-mode
// completion list with its detail panel, the hover tooltip (passive and
// focused) and the command-line completion list.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "editor_notify.h"
#include "gfx/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The highlight-group colour a notification level is drawn in ("Normal" for an unknown level). */
GfxColor ui_notify_level_color(EditorNotifyLevel level);
/** @brief The Nerd Font glyph (UTF-8, static) for a notification level; "" for an unknown level. */
const char *ui_notify_level_glyph(EditorNotifyLevel level);

/**
 * @brief Draws the active toasts in the top-right corner, newest closest to the corner; a toast with a
 * subtitle or a preview is a card with the picture along its left edge. Releases the preview textures
 * of toasts that are gone.
 */
void ui_toast_stack_draw(void);

/** @brief A completion source kind's fixed-width badge ("lsp ", "file", "snip", "buf ", "tex ", else four spaces). */
const char *ui_completion_kind_badge(StrView kind);
/** @brief The insert-mode completion list anchored at (x, y), plus the selected LSP item's detail panel. */
void ui_completion_popup_draw(float x, float y);

/**
 * @brief The end byte of `column` codepoints of `line` from byte `start` (clamped to the line); the
 * decoder sees the line as NUL-terminated.
 */
size_t ui_hover_byte_at_column(StrView line, int column, size_t start);
/**
 * @brief The hover tooltip: below (x, y), or above `row_top` when `prefer_above` and it fits; the
 * focused (Mode::HoverFocus) form with caret and selection in that mode. Nothing when no hover is open.
 */
void ui_hover_popup_draw(float x, float y, float row_top, bool prefer_above);

/** @brief The command-line completion list, growing upward from `bottom_y`. */
void ui_cmdline_completion_popup_draw(float x, float bottom_y);

#ifdef __cplusplus
}
#endif

#endif  // MEP_UI_POPUPS_H
