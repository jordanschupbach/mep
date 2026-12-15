#ifndef MEP_UI_SHEET_H
#define MEP_UI_SHEET_H

// Spreadsheet panes: the visible row/column slots, the column-header
// menu and the mouse (cell clicks, drag selection, edge resizes). The
// drawing itself is DrawSheetContent (ui_pane.cpp).

#include <stdbool.h>

#include "base/array.h"
#include "editor_sheet.h"
#include "sheet_view.h"

#ifdef __cplusplus
extern "C" {
#endif

// ---- Spreadsheet grid slots ------------------------------------------
//
// Which rows and columns a sheet pane is showing, and the exact pixel slot
// each one occupies: the frozen band first (pinned against the headers,
// never scrolled), then the scrolling window. Built once per frame by
// DrawPane and again by ui_sheet_update_mouse, from the same function, so
// where a cell is *drawn* and where a click *lands* cannot disagree --
// the failure that two independent copies of this arithmetic produced
// before (see editor.h's geometry note).
typedef struct SheetRowSlot {
    int disp;  // index into the view's display order
    int row;   // the sheet row shown there
    float y;
    float h;
} SheetRowSlot;
typedef struct SheetColSlot {
    int col;
    float x;
    float w;
} SheetColSlot;
typedef ARRAY(SheetRowSlot) SheetRowSlotList;
typedef ARRAY(SheetColSlot) SheetColSlotList;

// How many distinct values the column-header menu will list, and how many
// rows it will scan to find them. Past either cap it says so and offers
// the typed "contains" filter instead of presenting a partial list as if
// it were the whole column -- a filter checklist that silently omits
// values is a filter that lies about the data.
#define UI_SHEET_MENU_VALUE_CAP 200
#define UI_SHEET_MENU_ROW_SCAN_CAP 50000

/**
 * @brief Opens (or closes) a sheet column's header dropdown, loading its distinct-value checklist.
 * @param buffer_id The spreadsheet buffer id.
 * @param col Column whose menu to open, or -1 to close whatever is open.
 */
void ui_sheet_open_column_menu(int buffer_id, int col);

/**
 * @brief Applies the header menu's ticked values as a filter on its column.
 * @param buffer_id The spreadsheet buffer id.
 */
void ui_sheet_apply_column_menu_filter(int buffer_id);

/**
 * @brief Computes the visible row and column slots of a sheet grid, frozen bands first.
 * @param sess The pane's session, for its scroll position.
 * @param view The active sheet's view, for the display order.
 * @param geom The view bound to the pane's zoom.
 * @param metrics The pane split computed by sheet_measure_pane.
 * @param grid_x Left edge of the grid box in screen pixels.
 * @param grid_y Top edge of the grid box (below the formula bar).
 * @param grid_w Width of the grid box.
 * @param grid_h Height of the grid box.
 * @param rows Receives the row slots, top to bottom (cleared first).
 * @param cols Receives the column slots, left to right (cleared first).
 */
void ui_sheet_build_slots(const SheetSession *sess, const SheetView *view, const SheetGeom *geom,
                          const SheetPaneMetrics *metrics, float grid_x, float grid_y, float grid_w, float grid_h,
                          SheetRowSlotList *rows, SheetColSlotList *cols);

/** @brief The current sheet pane's mouse: resizes, header menus, cell clicks and drag selection. */
void ui_sheet_update_mouse(void);

#ifdef __cplusplus
}
#endif

#endif
