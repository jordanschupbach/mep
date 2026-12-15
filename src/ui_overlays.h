#ifndef MEP_UI_OVERLAYS_H
#define MEP_UI_OVERLAYS_H

// Modal overlays: the generic float frame every overlay is drawn in, the
// prompt/confirm/select overlays, the which-key and `z` fold-prefix hint
// panels, the help/text overlay, the Org block settings popup, the
// read-only preview float, the file preview float and the fuzzy picker.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "editor_picker.h"
#include "gfx/types.h"

#ifdef __cplusplus
extern "C" {
#endif

// A float frame's box and where its content starts.
typedef struct UiFloatFrame {
    int box_x, box_y, box_w, box_h;
    float content_x, content_y;
} UiFloatFrame;

/**
 * @brief Dims the screen (when `dim_background`), draws a centred bordered
 * box (at `top_y` when that is >= 0) with an optional title line, and
 * returns where content starts. `title.ptr` is drawn as a C string, so it
 * must be NUL-terminated when `title.len` is not 0.
 */
UiFloatFrame ui_float_frame(int w, int h, StrView title, int top_y, bool dim_background);

// The accent rule down the `z` fold hint panel's left edge (and a folded
// row's), in pixels.
#define UI_FOLD_PANEL_EDGE_WIDTH 3

/** @brief The single-line text-input prompt (Prompt mode); a masked prompt shows one '*' per byte. */
void ui_prompt_overlay_draw(void);
/** @brief The yes/no confirmation (Confirm mode); a danger confirm gets a red header and border. */
void ui_confirm_overlay_draw(void);
/** @brief The single-choice list (Select mode); an item's embedded newlines are further rows of it. */
void ui_select_overlay_draw(void);
/** @brief The which-key panel (WhichKey mode), docked above the status/command bars. */
void ui_whichkey_overlay_draw(void);
/** @brief The `z` prefix's fold hint panel, docked like which-key (a hint, not a modal). */
void ui_fold_prefix_overlay_draw(void);
/** @brief Opens the help/text overlay with `text` (copied). */
void ui_show_overlay(StrView text);
/** @brief The centered help/text overlay (g_show_help_overlay), dismissed on Escape or click. */
void ui_help_overlay_draw(void);

/**
 * @brief The settings popup (Mode::OrgBlockSettings) -- org block header args, a mepml block's, or
 * mep's own preferences -- and its open drop-down; clicks focus/edit rows and pick choices.
 */
void ui_org_settings_overlay_draw(void);
/** @brief The read-only text preview float (Mode::Preview); diff '+'/'-' lines tinted Add/Red. */
void ui_preview_overlay_draw(void);
/** @brief Ticks the file previews, syncs their textures and draws the file tree's preview float. */
void ui_file_preview_float_draw(void);
/** @brief The fuzzy picker (Mode::Picker): prompt, filtered results and the preview column. */
void ui_picker_overlay_draw(void);

/**
 * @brief The per-byte colours of `text` (`colors` has text.len entries): `default_color`, overlaid
 * by every non-background span (of `row`, or all of them when `row` < 0) in order, later winning.
 */
void ui_picker_line_colors(StrView text, const PickerHlSpan *spans, size_t span_count, int row, GfxColor default_color,
                           GfxColor *colors);
/** @brief Draws text[start, start + len) at (x, y), one call per run of one colour; the x past it. */
float ui_picker_draw_colored_run(StrView text, const GfxColor *colors, size_t start, size_t len, float x, float y);

// Defined by the C++ HTML painter (ui_html.cpp): the picker's HTML page
// preview (Editor::PickerDocPreview, kHtml) in the given column.
void ui_html_draw_picker_preview(float px, float py, float pw, float ph);

#ifdef __cplusplus
}
#endif

#endif  // MEP_UI_OVERLAYS_H
