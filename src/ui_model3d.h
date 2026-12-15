#ifndef MEP_UI_MODEL3D_H
#define MEP_UI_MODEL3D_H

// The in-pane 3D modeler (MODEL3D.md): the pane (menubar and its
// dropdowns, the tool sidebar, the Outliner/Inspector sidebar and the
// viewport with its camera, picking, gizmo and vertex drags), the per-buffer
// GPU mesh/texture caches and render targets, and the off-screen renders
// behind model.renderToImage / model.renderAnimationToVideo and File >
// Render Image. The model and its keys are editor_model3d.h's.

#include <stdbool.h>

#include "base/str.h"
#include "editor_model3d.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UI_MODEL3D_MENUBAR_H 26.0f
#define UI_MODEL3D_TOOL_SIDEBAR_W 92.0f
#define UI_MODEL3D_SIDEBAR_W 240.0f
// A plain click (box drag under this many pixels) in mesh-edit mode clears
// the vertex selection instead of box-selecting.
#define UI_MODEL3D_BOX_SELECT_MIN_PX 4.0f
// Default supersample factor for offscreen renders (renderToImage/renderAnimationToVideo):
// render at width*S, height*S then box-downsample -- a real, if brute-force, anti-aliasing win
// (CHESS_REALISM_PLAN.md Phase 2) with no new GL entry points needed. Clamped low (<=4) since cost
// grows with the square of the factor.
#define UI_MODEL3D_DEFAULT_SUPERSAMPLE 2

/**
 * @brief Renders a 3D-modeler scene to an off-screen texture and exports it as an image file --
 * the shared body behind both the `model.renderToImage` RPC/MCP tool and the pane's own
 * File > Render Image... menu item (MODEL3D_PLAN.md Part XXXI).
 * @param path Output image file path (format inferred from its extension, e.g. ".png").
 * @param supersample Render at this multiple of the size, then box-downsample (<= 0 means 1).
 * @return True on success; false if `buffer_id` isn't a 3D-modeler buffer or the export failed.
 */
bool ui_model3d_render_to_image_file(int buffer_id, const char *path, int width, int height, bool transparent, bool show_grid,
                                     bool wireframe, bool show_textures, bool unlit, int supersample);

/**
 * @brief Renders the session's camera and object keyframe animation to a Motion-JPEG `.mov`
 * (ANIMATION_VIDEO_PLAN.md Phase 4): one frame every 1/fps second across the longest track.
 * @param out_error Set to a human-readable reason on failure (may be NULL).
 */
bool ui_model3d_render_animation_to_video_file(int buffer_id, const char *path, int fps, int width, int height, int quality,
                                               bool show_grid, bool wireframe, bool show_textures, bool unlit, int supersample,
                                               Str *out_error);

/** @brief Draws the pane and handles its mouse. */
void ui_model3d_draw_pane(int pane_id, int buffer_id, Model3DSession *sess, float x, float y, float w, float h, bool is_active);

#ifdef __cplusplus
}
#endif

#endif  // MEP_UI_MODEL3D_H
