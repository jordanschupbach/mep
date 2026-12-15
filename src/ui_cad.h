#ifndef MEP_UI_CAD_H
#define MEP_UI_CAD_H

// The CAD panes (plans/CAD_FEM_PLAN.md Parts D.5, F.5 and L): the 2D
// sketcher, the part pane and the viewer -- their drawing and their mouse.
// The sessions and every edit are editor_cad.h's.
//
// THE PART IS SHADED HERE, IN SOFTWARE, and that is a deliberate choice
// rather than a shortcut. A CAD part is a few thousand triangles that
// change only when the tree is rebuilt, so there is nothing to be gained
// from uploading it to the GPU and a good deal of lifecycle bookkeeping
// to be lost. Painter's algorithm: cull what faces away, sort by depth,
// draw back to front.
//
// The viewer's picture is made by the *same rasteriser the films are made
// by* (fem_movie.h), rendered on the CPU into a texture (one per buffer,
// cached here) and blitted, re-rendered only when the camera, the time or
// the scene changed, and at half resolution while a drag is in progress.

#include <stdbool.h>

#include "editor_cad.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UI_VIEWER_TIMELINE_H 32.0f

/** @brief Draws a viewer pane and handles its mouse (orbit, pan, timeline scrub, play). */
void ui_cad_draw_viewer_pane(int buffer_id, ViewerSession *sess, float x, float y, float w, float h, bool is_active);
/** @brief Draws a CAD part pane (outliner, shaded part, triad, footer) and handles its camera drags. */
void ui_cad_draw_part_pane(int buffer_id, CadSession *sess, float x, float y, float w, float h, bool is_active);
/** @brief Draws a 2D sketch pane (grid, profiles, geometry, points, status) and handles its tools. */
void ui_cad_draw_sketch_pane(int buffer_id, CadSketchSession *sess, float x, float y, float w, float h, bool is_active);

#ifdef __cplusplus
}
#endif

#endif  // MEP_UI_CAD_H
