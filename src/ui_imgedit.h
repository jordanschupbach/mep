#ifndef MEP_UI_IMGEDIT_H
#define MEP_UI_IMGEDIT_H

// The image editor pane (an ImageEditorSession buffer): menubar with its
// dropdowns, the brush/recent-colour toolbar, the layers sidebar, the tool
// palette with the colour swatches, the canvas (checkerboard, image, grid,
// shape and selection previews, status) and the colour-picker popup. The
// model and its pointer handling are editor_imgedit.h's.

#include <stdbool.h>

#include "editor_imgedit.h"
#include "gfx/types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UI_IMGEDIT_MENUBAR_H 26.0f
#define UI_IMGEDIT_TOOLBAR_H 34.0f
#define UI_IMGEDIT_SIDEBAR_W 190.0f
#define UI_IMGEDIT_TOOL_SIDEBAR_W 76.0f  // two 32px button columns + margins/gap

// Canvas pan-drag (Pan tool, or middle-mouse-drag with any tool active) --
// a global struct grabbed at mouse-down.
extern ImageEditorPanDrag g_imgedit_pan_drag;

/** @brief A short display name for a tool, for its button tooltip and the canvas status readout. */
const char *ui_imgedit_tool_name(ImageEditorTool tool);

/** @brief Draws the pane and handles its mouse. */
void ui_imgedit_draw_pane(int pane_id, int buffer_id, ImageEditorSession *sess, float x, float y, float w, float h, bool is_active);

#ifdef __cplusplus
}
#endif

#endif  // MEP_UI_IMGEDIT_H
