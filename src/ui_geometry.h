#ifndef MEP_UI_GEOMETRY_H
#define MEP_UI_GEOMETRY_H

// Per-frame hit-test geometry the driver collects while drawing (pane and
// sidebar rects, borders, tab chips) and the input code reads back. C
// structs and arrays; C++ sees each array as a mep_cxx::ListField, the
// same memory with a std::vector-shaped interface (base/cxx_fields.h).

#include <stdbool.h>

#include "base/array.h"
#include "editor_layout_state.h"
#include "gfx/types.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
#define MEP_UI_LIST(T) mep_cxx::ListField<T>
extern "C" {
#else
#define MEP_UI_LIST(T) T##s
#endif

// One leaf pane's on-screen rect this frame.
typedef struct PaneScreenRect {
    int pane_id;
    GfxRectangle rect;
} PaneScreenRect;
typedef ARRAY(PaneScreenRect) PaneScreenRects;
extern MEP_UI_LIST(PaneScreenRect) g_pane_screen_rects;

// One draggable header/tab-chip region this frame -- pushed for every
// chip in a multi-tab pane's strip AND for a single-buffer pane's whole
// plain header (dragging that pane's sole buffer counts too; see
// DrawPane's own two call sites for why both count as "a tab").
typedef struct PaneTabChipRect {
    int pane_id;
    int buffer_id;
    GfxRectangle rect;
} PaneTabChipRect;
typedef ARRAY(PaneTabChipRect) PaneTabChipRects;
extern MEP_UI_LIST(PaneTabChipRect) g_pane_tab_chip_rects;

// One resizable border's on-screen extent this frame -- `node`/
// `child_index` identify which two adjacent SplitNode children
// (node->children[child_index] and [child_index+1]) this border sits
// between, for Editor::SetPaneBorderShare. `node` is a raw pointer into
// the live pane tree, safe to hold only for the remainder of THIS frame
// or the duration of one continuous drag gesture (nothing else can
// restructure the tree while the mouse holds a drag) -- never carried
// across a tree-mutating call.
typedef struct PaneBorderRect {
    SplitNode *node;
    int child_index;
    bool vertical;       // true = a left/right (Vertical-split) border, dragged horizontally; false = top/bottom (Horizontal-split), dragged vertically
    GfxRectangle grab_rect;  // thin strip, for hover/drag-start hit-testing
    GfxRectangle pair_rect;  // combined on-screen extent of children[child_index] and [child_index+1] (NOT node's own full rect, which may span more siblings) -- for converting drag mouse position into a share fraction
} PaneBorderRect;
typedef ARRAY(PaneBorderRect) PaneBorderRects;
extern MEP_UI_LIST(PaneBorderRect) g_pane_border_rects;

// One sidebar row's on-screen rect this frame -- captured directly inside
// DrawSidebars (a flat per-sidebar loop, unlike the pane tree, so no
// separate recursion is needed the way ComputePaneScreenRects mirrors
// DrawPaneTree). Used for click-to-select-and-focus and double-click-to-
// activate hit-testing.
typedef struct SidebarRowRect {
    int sidebar_id;
    int line_index;
    GfxRectangle rect;
} SidebarRowRect;
typedef ARRAY(SidebarRowRect) SidebarRowRects;
extern MEP_UI_LIST(SidebarRowRect) g_sidebar_row_rects;

// Same idea as SidebarRowRect above, but for an ordinary buffer's own rows
// (PANE_DRAG_RESTORE) -- captured by DrawPane's row loop, but ONLY for a
// buffer id Editor::BufferHasDragResolver says has registered a row->path
// resolver (mep.buffer_set_drag_resolver), so this stays empty (and free)
// for the overwhelming majority of buffers that never register one.
// Consumed by UpdatePaneMouseInteraction exactly like g_sidebar_row_rects'
// own FileDrop-arming loop, just resolving row->path via
// Editor::BufferDragPathForRow instead of SidebarLineWidgetId.
typedef struct BufferRowRect {
    int buffer_id;
    int row;
    GfxRectangle rect;
} BufferRowRect;
typedef ARRAY(BufferRowRect) BufferRowRects;
extern MEP_UI_LIST(BufferRowRect) g_buffer_drag_row_rects;

// Same idea again, for the rows of a sidebar hosted in a *pane*
// (DrawSidebarPaneContent) rather than docked to a screen edge. Those rows
// do their own clicking through RegisterClickRegion (see that function's
// header for why they deliberately don't share the docked path's
// bookkeeping), but a drag has to be armed on mouse-*down* from
// UpdatePaneMouseInteraction like every other drag gesture, which needs
// the geometry out here. `pane_id` is the hosting pane, so a drop back
// onto the sidebar itself can be ignored rather than replacing the list
// you were dragging out of.
typedef struct SidebarPaneRowRect {
    int sidebar_id;
    int line_index;
    int pane_id;
    GfxRectangle rect;
} SidebarPaneRowRect;
typedef ARRAY(SidebarPaneRowRect) SidebarPaneRowRects;
extern MEP_UI_LIST(SidebarPaneRowRect) g_sidebar_pane_row_rects;

// One tab-strip entry's rect this frame (SidebarInstance::tabs), captured
// by DrawSidebarTabStrip from both the docked header and the popout's
// title row; DispatchChromeClicks turns a click on one into
// Editor::SelectSidebarTab.
typedef struct SidebarTabRect {
    int sidebar_id;
    int tab_index;
    GfxRectangle rect;
} SidebarTabRect;
typedef ARRAY(SidebarTabRect) SidebarTabRects;
extern MEP_UI_LIST(SidebarTabRect) g_sidebar_tab_rects;

// One sidebar's resizable inner edge (the border facing the pane tree,
// not the screen edge -- there's nothing to drag the outer edge against)
// this frame, also captured directly inside DrawSidebars. `sign` is +1 if
// dragging in the increasing-x/y direction *grows* the sidebar, -1 if it
// shrinks it -- differs by dock position (see DrawSidebars' own comment
// at its push site for the reasoning per edge).
typedef struct SidebarBorderRect {
    int sidebar_id;
    bool horizontal;  // true = left/right sidebar (dragged horizontally, resizes width); false = top/bottom (dragged vertically, resizes height)
    int sign;
    GfxRectangle grab_rect;
} SidebarBorderRect;
typedef ARRAY(SidebarBorderRect) SidebarBorderRects;
extern MEP_UI_LIST(SidebarBorderRect) g_sidebar_border_rects;

// One open sidebar's whole on-screen panel rect this frame (its docked
// column member's own slice, not the merged column) -- captured
// alongside g_sidebar_row_rects by the same DrawSidebars loop. Unlike
// the row rects (one per visible row, for clicking/activating a specific
// item), this is one entry per open sidebar as a whole, for the hint
// system's "jump keyboard focus to this sidebar" targets (HINT_SYSTEM.md)
// -- there's no other per-frame record of where a docked sidebar's own
// title row sits.
typedef struct SidebarPanelRect {
    int sidebar_id;
    GfxRectangle rect;
} SidebarPanelRect;
typedef ARRAY(SidebarPanelRect) SidebarPanelRects;
extern MEP_UI_LIST(SidebarPanelRect) g_sidebar_panel_rects;

// The divider between two sidebars stacked in the same left/right dock
// (DrawSidebars merges same-edge sidebars into one column split
// vertically by SidebarInstance::stack_share), captured per frame like
// the two lists above. Dragging it re-splits the pair's combined height
// (Editor::SetSidebarStackShares); pair_top/pair_h are the pixel extent
// the two together span, for mouse position -> fraction.
typedef struct SidebarStackRect {
    int upper_id;
    int lower_id;
    GfxRectangle grab_rect;
    float pair_top;
    float pair_h;
} SidebarStackRect;
typedef ARRAY(SidebarStackRect) SidebarStackRects;
extern MEP_UI_LIST(SidebarStackRect) g_sidebar_stack_rects;

#ifdef __cplusplus
}
#endif

#endif  // MEP_UI_GEOMETRY_H
