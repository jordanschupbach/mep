#ifndef MEP_SHEET_VIEW_H
#define MEP_SHEET_VIEW_H

#include "base/defaults.h"
#include "sheet_doc.h"

// Deliberately raylib-free, for the same reason sheet_doc.h is: this is
// how a sheet is *shown* -- sizes, zoom, which rows are visible and in
// what order -- as pure data plus integer arithmetic, with no GL context
// and no font metrics anywhere in it. main.cpp's grid renderer and
// Editor::ResizeSheetViewport both compute their geometry by calling the
// functions below and nothing else, which is the whole point of the
// module: those two *must* agree exactly (the same requirement
// kPdfPageGapPx's comment in editor.h describes), and the only way to
// guarantee that is to give them one shared implementation that a unit
// test can pin down (sheet_view_test.cpp).
//
// The division of labour against sheet_doc.h is strict: nothing here
// ever changes a Cell, with the single exception of
// SheetApplyOrderToData, which exists precisely to turn a view into an
// edit and says so in its name. Sorting and filtering are otherwise
// non-destructive -- a Workbook loaded from a file and then sorted six
// ways still saves byte-identically.
//
// The one thing this module cannot do is measure text: autofit needs
// MeasureTextEx, which only exists on the renderer side. So autofit is
// split -- main.cpp measures, sheet_set_col_width stores.
//
// SheetView, SheetFilter and the small result structs are shared by C and
// C++ the way sheet_doc.h's Workbook is (see its top comment).

#ifdef __cplusplus
enum class SheetSortKind : int { None, Auto, Text, Number };
enum class SheetFilterOp : int { Equals, NotEquals, Contains, NotContains, Greater, Less, Empty, NonEmpty, Regex, OneOf };
#endif

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// Grid geometry defaults (screen pixels at zoom 1.0)
// ============================================================================
//
// These used to live in editor.h as the *only* grid geometry there was,
// with a comment explaining that fixed-size slots were what let
// ResizeSheetViewport do scroll-follow in raylib-free code with plain
// integer division. Slots are no longer fixed -- per-column widths,
// per-row heights, a zoom factor and filtered-out rows all break that
// arithmetic -- so the reasoning has moved rather than been abandoned:
// scroll-follow is still raylib-free integer arithmetic, it just lives
// here as a running sum instead of a multiplication, and the renderer
// calls the same function instead of reimplementing it.
#define kSheetRowHeaderW 50
#define kSheetColWidth 90
#define kSheetRowHeight 22

// Clamps on user-set sizes. The minima are what keep a column/row
// clickable and resizable after a user has dragged it down to nothing:
// a zero-width column cannot be grabbed again to widen it, which is a
// one-way trip for anyone who overshoots.
#define kSheetMinColWidth 24
#define kSheetMaxColWidth 1200
#define kSheetMinRowHeight 12
#define kSheetMaxRowHeight 400

// One Alt+arrow press worth of resize, and the keyboard zoom step.
// kSheetZoomStep matches kImageZoomStep/kPdfZoomStep's 1.25 being a bit
// coarse for a grid of text -- a sheet is read at a size, not fitted to
// a page, so it wants finer control.
#define kSheetColWidthStep 10
#define kSheetRowHeightStep 3

// Autofit scans at most this many rows of a column, and sizes at most this
// many columns per "fit everything" request. Each scanned cell costs one
// EvaluateCell plus one MeasureTextEx, so a true full-column scan of a
// 100k-row CSV is seconds of work, not milliseconds -- and a frame spent
// measuring is a frame the editor is not drawing. The cap is a sample, and
// the status line says so when it bit, rather than letting a column that
// was fitted to the first few thousand rows look like it was fitted to all
// of them.
#define kSheetAutofitScanRows 4000
#define kSheetAutofitMaxCols 256
#define kSheetZoomStep 1.1f
#define kSheetMinZoom 0.4f
#define kSheetMaxZoom 4.0f

// ============================================================================
// Sorting and filtering
// ============================================================================

// SortKind::Auto decides per column from the data (numeric if a majority
// of the column's non-empty cells evaluate to a number), which is what
// makes a single "sort this column" key do the right thing on both a
// name column and a price column without the user having to say which.
typedef enum SheetSortMode { SHEET_SORT_NONE, SHEET_SORT_AUTO, SHEET_SORT_TEXT, SHEET_SORT_NUMBER } SheetSortMode;

typedef struct SheetSort {
    int col MEP_DEFAULT(-1);  // -1 == no sort; display order is the sheet's own row order
    MEP_SHEET_FIELD(SheetSortKind, SheetSortMode) kind MEP_DEFAULT(SheetSortKind::Auto);
    bool descending MEP_DEFAULT(false);
} SheetSort;

/** @brief No sort (col -1, Auto, ascending). */
void sheet_sort_init(SheetSort *s);

// Row predicates, ANDed together across the whole filter list. Text ops
// compare against the cell's *displayed* text (FormatCellValue of its
// evaluated value, so a formula filters by its result, not its source)
// and are case-insensitive, because a filter the user typed by hand
// should not miss "Boston" because they typed "boston". Greater/Less
// compare numerically when both sides parse as numbers and lexically
// otherwise, so ">2024-01-01" on a text date column still does something
// sensible.
typedef enum SheetFilterKind {
    SHEET_FILTER_EQUALS,
    SHEET_FILTER_NOT_EQUALS,
    SHEET_FILTER_CONTAINS,
    SHEET_FILTER_NOT_CONTAINS,
    SHEET_FILTER_GREATER,
    SHEET_FILTER_LESS,
    SHEET_FILTER_EMPTY,
    SHEET_FILTER_NON_EMPTY,
    SHEET_FILTER_REGEX,
    SHEET_FILTER_ONE_OF,
} SheetFilterKind;

typedef struct SheetFilter {
    int col;
    MEP_SHEET_FIELD(SheetFilterOp, SheetFilterKind) op;
    MEP_SHEET_FIELD(sheet_cxx::StrField, Str) value;           // every op except OneOf
    MEP_SHEET_FIELD(sheet_cxx::StrListField, StrList) values;  // OneOf -- the header menu's value checklist
#ifdef __cplusplus
    // C++ makes these on its own (a command's or the header menu's new
    // filter): sheet_filter_init/copy/free underneath.
    SheetFilter();
    SheetFilter(const SheetFilter &o);
    SheetFilter &operator=(const SheetFilter &o);
    ~SheetFilter();
#endif
} SheetFilter;

/** @brief Column 0, Contains, no value. */
void sheet_filter_init(SheetFilter *f);
void sheet_filter_free(SheetFilter *f);
/** @brief Replaces `dst`'s contents (dst already initialised) with a copy of `src`. */
void sheet_filter_assign(SheetFilter *dst, const SheetFilter *src);

typedef struct SheetFilterList {
    SheetFilter *items;
    size_t len, cap;
} SheetFilterList;

typedef struct SheetIntList {
    int *items;
    size_t len, cap;
} SheetIntList;

// ============================================================================
// SheetView
// ============================================================================

// Per-*sheet* presentation state. Lives in SheetSession::views, kept
// parallel to Workbook::sheets exactly the way Workbook::xlsx_sheet_paths
// is, so switching sheets in a workbook keeps each sheet's own widths,
// sort and filters instead of sharing one set between them. The pane's
// zoom is deliberately NOT in here -- it belongs to the pane, not the
// sheet, so flipping between sheets must not change the magnification
// (see SheetSession::zoom).
typedef struct SheetView {
    // Sparse per-column/per-row overrides in UNZOOMED pixels -- absent
    // means "the default". Sparse rather than a vector because a user
    // resizes a handful of columns out of however many the file has, and
    // row heights on a 100k-row CSV would otherwise be a 400KB vector
    // holding one interesting value. (IntMaps of int.)
    MEP_SHEET_FIELD(sheet_cxx::IntIntMapField, IntMap) col_w;
    MEP_SHEET_FIELD(sheet_cxx::IntIntMapField, IntMap) row_h;

    // Rows/columns pinned against the top/left edge while the rest
    // scrolls. Frozen rows are also exempt from sorting and filtering --
    // a header row that sorted itself into the middle of the data would
    // be a bug, not a feature.
    int freeze_rows, freeze_cols;

    SheetSort sort;
    MEP_SHEET_FIELD(sheet_cxx::ListField<SheetFilter>, SheetFilterList) filters;

    // Set once the renderer has sized this sheet's columns to their
    // contents on first sight (main.cpp's DrawPane). A fixed default width
    // clipped nearly every real column, so opening fits them -- once, so a
    // width the user then sets is never taken back.
    bool fitted;
    // Every row's height has been fitted to its wrapped text
    // (:MepSheetWrap). Toggling it off puts the heights back to default.
    bool wrapped;

    // The rendered font's line height in pixels, pushed in once per frame
    // by main.cpp (Editor::SetSheetFontMetrics). The model cannot measure
    // a font -- that needs MeasureTextEx and a GL context -- but it does
    // need the number, because a row shorter than its own text clips it:
    // the editor's global font size (Ctrl+Shift+=) can outgrow the
    // geometric 22px row on its own, with no sheet zoom involved. Zero
    // until the first frame, which simply means no floor is applied yet.
    float font_line_height;
    // The same handshake for the row-number gutter: the font's character
    // advance (rendered pixels) and how many digits the largest row number
    // on show has. The gutter used to be a fixed 50px, so at a larger font
    // "174" was clipped to "74" -- a row number that silently lies.
    float font_char_w;
    int row_label_digits;  // 1 for a new view

    // ---- Derived. Rebuilt by RebuildSheetOrder; never assigned directly.
    //
    // `order` is the display order: display index -> sheet row. Its first
    // `freeze_rows` entries are always rows 0..freeze_rows-1 in that
    // order (never sorted, never filtered away), which is what lets every
    // consumer -- renderer, cursor motion, scroll-follow, stats, find --
    // treat a display index as a single uniform coordinate instead of
    // special-casing the frozen band. `display_of` is the exact inverse,
    // sized max_row+1, with -1 for a row the filter hid.
    MEP_SHEET_FIELD(sheet_cxx::ListField<int>, SheetIntList) order;
    MEP_SHEET_FIELD(sheet_cxx::ListField<int>, SheetIntList) display_of;
    // Set by MarkSheetOrderDirty on anything that could change the order
    // (an edit, a filter, a sort, a freeze change) and cleared by
    // RebuildSheetOrder. Starts true so a never-built view is never read
    // as "no rows".
    bool order_dirty;
    // For the "N of M rows" readout. total_rows counts the sheet's used
    // range; visible_rows counts what survived the filters, frozen rows
    // included (they are always visible).
    int total_rows, visible_rows;

#ifdef __cplusplus
    // Held by value in SheetSession::views (a std::vector): sheet_view_init/
    // copy/free underneath.
    SheetView();
    SheetView(const SheetView &o);
    SheetView(SheetView &&o) noexcept;
    SheetView &operator=(const SheetView &o);
    SheetView &operator=(SheetView &&o) noexcept;
    ~SheetView();
#endif
} SheetView;

/** @brief A fresh view: no overrides, no sort or filters, order_dirty set, row_label_digits 1. */
void sheet_view_init(SheetView *view);
void sheet_view_free(SheetView *view);
/** @brief Replaces `dst`'s contents (dst already initialised) with a deep copy of `src`. */
void sheet_view_assign(SheetView *dst, const SheetView *src);

// Binds a view to the pane's current zoom. Built fresh at each call site
// rather than stored, so a zoom change can never leave a stale copy
// behind; it is two words, so passing it by value costs nothing.
typedef struct SheetGeom {
    const SheetView *view MEP_DEFAULT(nullptr);
    float zoom MEP_DEFAULT(1.0f);
} SheetGeom;

MEP_BEGIN_C_STRUCT_RETURNS

/**
 * @brief Pairs a view with a zoom factor for the geometry functions below.
 * @param view The sheet's view state.
 * @param zoom The pane's zoom factor; clamped into [kSheetMinZoom, kSheetMaxZoom].
 * @return A SheetGeom referring to `view` (which must outlive it).
 */
SheetGeom sheet_make_geom(const SheetView *view, float zoom);
MEP_END_C_STRUCT_RETURNS

/**
 * @brief Clamps a zoom factor into the supported range.
 * @param zoom Requested zoom.
 * @return The zoom clamped to [kSheetMinZoom, kSheetMaxZoom].
 */
float sheet_clamp_zoom(float zoom);

/**
 * @brief The row-number gutter's width: wide enough for every digit of the largest row number shown.
 * @param g The view and zoom; uses the view's font_char_w and row_label_digits once main.cpp has measured them.
 * @return The width in rendered pixels, never below the default kSheetRowHeaderW (scaled).
 */
int sheet_row_header_width(const SheetGeom *g);

/**
 * @brief Counts the decimal digits of a non-negative number (0 has one).
 * @param n The number.
 * @return Its digit count.
 */
int sheet_digit_count(int n);

/**
 * @brief Guesses whether a sheet's first row is a row of column names rather than data.
 * @param sh The sheet.
 * @return True when row 1 is wholly non-empty, non-numeric, distinct text and the sheet has rows below it.
 *
 * The same idea as Python's csv.Sniffer.has_header, kept simpler: a row of
 * labels is all text, has no blanks and no repeats. A first row with a
 * number in it is data, which is what keeps a headerless numeric CSV from
 * having its first record frozen out of the sort.
 */
bool sheet_looks_like_header(const Sheet *sh);

/**
 * @brief Lays a cell's text out in a box so many characters wide and lines tall.
 * @param text The cell's displayed text; it may hold newlines (a quoted CSV field can).
 * @param max_cols Characters per line -- the grid's font is monospace, so a width is a character count.
 * @param max_lines Lines the row has room for.
 * @param out Receives (appended) the lines to draw. Text that does not fit ends in an ellipsis rather than being cut off
 * silently, and in a one-line box an embedded newline is shown as a return mark rather than dropped.
 */
void sheet_layout_cell_text(StrView text, int max_cols, int max_lines, StrList *out);

/**
 * @brief Counts the lines a cell's text wraps to at a given width, with no limit on how many.
 * @param text The cell's displayed text.
 * @param max_cols Characters per line.
 * @return The line count; at least 1.
 */
int sheet_wrapped_line_count(StrView text, int max_cols);

/**
 * @brief Counts a UTF-8 string's codepoints, which in the grid's monospace font is its width in characters.
 * @param text The text.
 * @return The number of codepoints.
 */
int sheet_text_columns(StrView text);

// Extra room, in unzoomed pixels, a fitted column gets beyond its widest
// value -- the cell's own left/right text inset plus a little air -- and
// the widest a column is made when a file is first opened. Beyond that cap
// the value is shown with an ellipsis: one long notes column fitted to its
// longest paragraph would otherwise push every other column off screen.
// An explicit autofit (double-click, :MepSheetAutofit) is not capped.
#define kSheetFitPadding 18
#define kSheetOpenFitMaxWidth 360
#define kSheetOpenFitMinWidth 44
// Space between a cell's text and its edges, unzoomed: the horizontal
// inset, and what a row keeps above and below its line(s).
#define kSheetCellPadX 7
#define kSheetCellPadY 4

// ============================================================================
// Geometry
// ============================================================================

/**
 * @brief Returns a column's on-screen width in pixels (override or default, times zoom, clamped).
 * @param g View plus zoom.
 * @param col Zero-based column index.
 * @return Width in screen pixels, never below 1.
 */
int sheet_col_width(const SheetGeom *g, int col);
/**
 * @brief Returns a sheet row's on-screen height in pixels (override or default, times zoom, clamped).
 * @param g View plus zoom.
 * @param row Zero-based *sheet* row index (heights follow the data, so a sorted row keeps its height).
 * @return Height in screen pixels, never below 1.
 */
int sheet_row_height(const SheetGeom *g, int row);
/**
 * @brief Returns the on-screen height of the row currently shown at a display index.
 * @param g View plus zoom.
 * @param disp Display index into SheetView::order.
 * @return Height in screen pixels; the default height if `disp` is out of range.
 */
int sheet_display_row_height(const SheetGeom *g, int disp);

/**
 * @brief Stores a column width override in unzoomed pixels, clamped to the supported range.
 * @param view View to modify.
 * @param col Zero-based column index.
 * @param px Desired unzoomed width.
 */
void sheet_set_col_width(SheetView *view, int col, int px);
/**
 * @brief Stores a row height override in unzoomed pixels, clamped to the supported range.
 * @param view View to modify.
 * @param row Zero-based sheet row index.
 * @param px Desired unzoomed height.
 */
void sheet_set_row_height(SheetView *view, int row, int px);
/**
 * @brief Returns a column's stored unzoomed width, or the default when it has no override.
 * @param view View to read.
 * @param col Zero-based column index.
 * @return Unzoomed width in pixels.
 */
int sheet_stored_col_width(const SheetView *view, int col);
/**
 * @brief Returns a row's stored unzoomed height, or the default when it has no override.
 * @param view View to read.
 * @param row Zero-based sheet row index.
 * @return Unzoomed height in pixels.
 */
int sheet_stored_row_height(const SheetView *view, int row);

// Everything a pane's grid layout is derived from, computed once and
// shared, so the renderer and the editor cannot disagree about where the
// scrollable area starts or how big it is. `grid_h` is the pane height
// already minus the formula bar.
typedef struct SheetPaneMetrics {
    int header_w MEP_DEFAULT(0);      // row-number gutter on the left
    int col_header_h MEP_DEFAULT(0);  // column-letter strip across the top
    int frozen_w MEP_DEFAULT(0);      // pinned columns, just right of the gutter
    int frozen_h MEP_DEFAULT(0);      // pinned rows, just below the column letters
    int avail_w MEP_DEFAULT(0);       // width left for scrolling columns
    int avail_h MEP_DEFAULT(0);       // height left for scrolling rows
} SheetPaneMetrics;

/**
 * @brief Splits a pane's grid rectangle into gutter, headers, frozen bands and the scrollable area.
 * @param g View plus zoom.
 * @param pane_w Full pane width in pixels.
 * @param grid_h Pane height below the formula bar, in pixels.
 * @return The metrics every other geometry call takes its avail_w/avail_h from.
 */
MEP_BEGIN_C_STRUCT_RETURNS
SheetPaneMetrics sheet_measure_pane(const SheetGeom *g, int pane_w, int grid_h);
MEP_END_C_STRUCT_RETURNS

/**
 * @brief Returns the x offset of a column relative to the start of the scrollable column area.
 * @param g View plus zoom.
 * @param scroll_col Leftmost scrolling column.
 * @param col Column to locate; may be left of scroll_col, in which case the result is negative.
 * @return Offset in pixels.
 */
int sheet_col_offset_x(const SheetGeom *g, int scroll_col, int col);
/**
 * @brief Returns the y offset of a display row relative to the start of the scrollable row area.
 * @param g View plus zoom.
 * @param scroll_disp Topmost scrolling display index.
 * @param disp Display index to locate; may be above scroll_disp, in which case the result is negative.
 * @return Offset in pixels.
 */
int sheet_row_offset_y(const SheetGeom *g, int scroll_disp, int disp);

/**
 * @brief Counts how many columns starting at scroll_col fit in the available width.
 * @param g View plus zoom.
 * @param avail_w Width of the scrollable column area.
 * @param scroll_col Leftmost scrolling column.
 * @return Column count, at least 1 (a column too wide for the pane is still shown, clipped).
 */
int sheet_visible_cols(const SheetGeom *g, int avail_w, int scroll_col);
/**
 * @brief Counts how many display rows starting at scroll_disp fit in the available height.
 * @param g View plus zoom.
 * @param avail_h Height of the scrollable row area.
 * @param scroll_disp Topmost scrolling display index.
 * @return Row count, at least 1.
 */
int sheet_visible_rows(const SheetGeom *g, int avail_h, int scroll_disp);

/**
 * @brief Hit-tests an x offset inside the scrollable column area to a column index.
 * @param g View plus zoom.
 * @param scroll_col Leftmost scrolling column.
 * @param x_rel Offset in pixels from the start of the scrollable column area.
 * @return The column under that offset; scroll_col for a negative offset.
 */
int sheet_col_at_x(const SheetGeom *g, int scroll_col, int x_rel);
/**
 * @brief Hit-tests a y offset inside the scrollable row area to a display index.
 * @param g View plus zoom.
 * @param scroll_disp Topmost scrolling display index.
 * @param y_rel Offset in pixels from the start of the scrollable row area.
 * @return The display index under that offset, clamped to the last one; scroll_disp for a negative offset.
 */
int sheet_display_at_y(const SheetGeom *g, int scroll_disp, int y_rel);

/**
 * @brief Finds which column's right-hand edge an x offset is within `tol` pixels of (drag-to-resize).
 * @param g View plus zoom.
 * @param scroll_col Leftmost scrolling column.
 * @param x_rel Offset in pixels from the start of the scrollable column area.
 * @param tol Half-width of the grab zone in pixels.
 * @param avail_w Width of the scrollable column area; edges beyond it are not offered.
 * @return The column whose right edge is nearest within tolerance, or -1.
 */
int sheet_col_edge_at_x(const SheetGeom *g, int scroll_col, int x_rel, int tol, int avail_w);
/**
 * @brief Finds which display row's bottom edge a y offset is within `tol` pixels of (drag-to-resize).
 * @param g View plus zoom.
 * @param scroll_disp Topmost scrolling display index.
 * @param y_rel Offset in pixels from the start of the scrollable row area.
 * @param tol Half-height of the grab zone in pixels.
 * @param avail_h Height of the scrollable row area; edges beyond it are not offered.
 * @return The display index whose bottom edge is nearest within tolerance, or -1.
 */
int sheet_display_edge_at_y(const SheetGeom *g, int scroll_disp, int y_rel, int tol, int avail_h);

/**
 * @brief Scrolls the minimum amount needed to bring the cursor's cell fully into view.
 * @param g View plus zoom.
 * @param scroll_disp In/out: topmost scrolling display index.
 * @param scroll_col In/out: leftmost scrolling column.
 * @param cursor_disp Display index the cursor is on.
 * @param cursor_col Column the cursor is on.
 * @param avail_w Width of the scrollable column area.
 * @param avail_h Height of the scrollable row area.
 *
 * Idempotent: calling it twice with the same arguments leaves the scroll
 * untouched the second time, which is what lets the renderer call it
 * every frame. Frozen rows/columns are never scrolled away -- the
 * scroll origin is clamped at the first non-frozen row/column.
 */
void sheet_follow_cursor(const SheetGeom *g, int *scroll_disp, int *scroll_col, int cursor_disp, int cursor_col,
                         int avail_w, int avail_h);

// ============================================================================
// Display order
// ============================================================================

/**
 * @brief Marks the derived display order stale so the next sheet_ensure_order rebuilds it.
 * @param view View to invalidate.
 */
void sheet_mark_order_dirty(SheetView *view);
/**
 * @brief Recomputes the display order from the view's filters and sort, unconditionally.
 * @param view View to rebuild; order/display_of/total_rows/visible_rows are replaced.
 * @param wb Workbook holding the sheet; non-const because sorting and filtering evaluate cells.
 * @param sheet Index of the sheet in wb.
 */
void sheet_rebuild_order(SheetView *view, Workbook *wb, int sheet);
/**
 * @brief Rebuilds the display order only if it is marked stale.
 * @param view View to refresh.
 * @param wb Workbook holding the sheet.
 * @param sheet Index of the sheet in wb.
 */
void sheet_ensure_order(SheetView *view, Workbook *wb, int sheet);

/**
 * @brief Returns how many rows the display order holds (frozen rows included).
 * @param view View to read; must have an up-to-date order.
 * @return The display row count.
 */
int sheet_display_count(const SheetView *view);
/**
 * @brief Maps a display index to the sheet row shown there.
 * @param view View to read.
 * @param disp Display index.
 * @return The sheet row, or -1 if `disp` is out of range.
 */
int sheet_row_at_display(const SheetView *view, int disp);
/**
 * @brief Maps a sheet row to its display index.
 * @param view View to read.
 * @param row Sheet row.
 * @return The display index, or -1 if the row is filtered out or beyond the used range.
 */
int sheet_display_of_row(const SheetView *view, int row);
/**
 * @brief Finds the display index to put the cursor on when its own row is hidden or gone.
 * @param view View to read.
 * @param row The sheet row the cursor was on.
 * @return The display index of that row if visible, else of the nearest visible row at or after it, else the last one; 0 when nothing is visible.
 */
int sheet_nearest_visible_display(const SheetView *view, int row);

/**
 * @brief Tests whether a row falls inside a rectangular selection's row span, measured in display order.
 * @param view View supplying the display order.
 * @param anchor_row Sheet row one end of the selection is anchored to.
 * @param cursor_row Sheet row the other end is on.
 * @param row Sheet row to test.
 * @return True if `row` is visible and lies between the two endpoints in display order.
 *
 * Display order, not sheet-row order, is what makes a Visual-mode range
 * over a filtered view mean what it looks like: the rows the user can
 * see between the two corners. Comparing sheet rows instead would sweep
 * in every hidden row that happens to lie numerically between them --
 * and `x` would then clear data that was never on screen.
 */
bool sheet_display_range_contains(const SheetView *view, int anchor_row, int cursor_row, int row);

/**
 * @brief The sheet rows a Visual range covers, in the order they are shown.
 * @param view The view, its display order current.
 * @param anchor_row The selection's anchor (a sheet row).
 * @param cursor_row The cursor's sheet row.
 * @param out Receives (appended) the rows on screen between the two corners, top to bottom -- never a row a filter
 * hides, and in a sorted view the rows as they appear, not the sheet rows numbered between the corners.
 */
void sheet_display_range_rows(const SheetView *view, int anchor_row, int cursor_row, SheetIntList *out);

/**
 * @brief Writes a block of cells as CSV text, one record per row, "\n" after each.
 * @param wb The workbook.
 * @param sheet Sheet index.
 * @param rows The rows, in the order to write them.
 * @param nrows How many rows there are.
 * @param c0 First column.
 * @param c1 Last column; every column between is written, empty ones as empty fields, so the block stays square.
 * @return The CSV text (the caller frees it).
 */
Str sheet_block_to_csv(Workbook *wb, int sheet, const int *rows, size_t nrows, int c0, int c1);

/**
 * @brief Tests one row against a filter list (all filters must pass).
 * @param wb Workbook holding the sheet; non-const because the test evaluates cells.
 * @param sheet Index of the sheet in wb.
 * @param row Zero-based sheet row to test.
 * @param filters Filters to apply; an empty list passes everything.
 * @param nfilters How many filters there are.
 * @return True if the row should be visible.
 */
bool sheet_row_passes(Workbook *wb, int sheet, int row, const SheetFilter *filters, size_t nfilters);

// ============================================================================
// Analysis helpers
// ============================================================================

// What the stats readout reports for a column or a selected range. `sum`
// /`mean`/`min`/`max` describe the numeric cells only (`numeric` of
// them); a column of names reports count/non-empty/distinct and leaves
// the arithmetic at zero rather than inventing a number for it.
typedef struct SheetColumnStats {
    int count MEP_DEFAULT(0);     // cells examined
    int nonempty MEP_DEFAULT(0);  // cells with any content
    int numeric MEP_DEFAULT(0);   // cells whose value is a number
    int distinct MEP_DEFAULT(0);  // distinct non-empty displayed values
    double sum MEP_DEFAULT(0);
    double mean MEP_DEFAULT(0);
    double min MEP_DEFAULT(0);
    double max MEP_DEFAULT(0);
} SheetColumnStats;

/**
 * @brief Computes column statistics over a display-index range, so filtered-out rows are excluded.
 * @param wb Workbook holding the sheet; non-const because it evaluates cells.
 * @param sheet Index of the sheet in wb.
 * @param view View supplying the display order.
 * @param col Column to summarize.
 * @param disp0 First display index in the range, inclusive.
 * @param disp1 Last display index in the range, inclusive; clamped to the display count.
 * @return The statistics for that range.
 */
MEP_BEGIN_C_STRUCT_RETURNS
SheetColumnStats sheet_compute_stats(Workbook *wb, int sheet, const SheetView *view, int col, int disp0, int disp1);
MEP_END_C_STRUCT_RETURNS

// One distinct value in a column, with how many visible rows hold it.
typedef struct SheetValueTally {
    Str value;
    int count;
} SheetValueTally;

typedef struct SheetValueTallyList {
    SheetValueTally *items;
    size_t len, cap;
} SheetValueTallyList;

void sheet_value_tally_list_free(SheetValueTallyList *l);

/**
 * @brief Collects a column's distinct displayed values with frequencies, most frequent first.
 * @param wb Workbook holding the sheet; non-const because it evaluates cells.
 * @param sheet Index of the sheet in wb.
 * @param view View supplying the display order (frozen rows are skipped -- a header is not data).
 * @param col Column to scan.
 * @param value_cap Maximum distinct values to return.
 * @param row_cap Maximum rows to scan.
 * @param truncated Receives true when either cap cut the scan short, so a caller can say so rather than imply the list is complete.
 * @param out Receives (appended) up to `value_cap` values ordered by descending count, then by value.
 */
void sheet_distinct_values(Workbook *wb, int sheet, const SheetView *view, int col, int value_cap, int row_cap,
                           bool *truncated, SheetValueTallyList *out);

/**
 * @brief Searches cell text in display order and returns the next match after a starting cell.
 * @param wb Workbook holding the sheet; non-const because it evaluates cells.
 * @param sheet Index of the sheet in wb.
 * @param view View supplying the display order.
 * @param query Text to look for as a substring of a cell's displayed value.
 * @param ignore_case Whether to match case-insensitively.
 * @param from_disp Display index to start after (or before, searching backwards).
 * @param from_col Column to start after.
 * @param forward Search direction.
 * @param out_disp Receives the matching display index.
 * @param out_col Receives the matching column.
 * @return True if a match was found; the search wraps around once.
 */
bool sheet_find_next(Workbook *wb, int sheet, const SheetView *view, StrView query, bool ignore_case, int from_disp,
                     int from_col, bool forward, int *out_disp, int *out_col);

// What SheetApplyOrderToData did, so the caller can say so precisely --
// "applied" on its own would leave a user with a filter active guessing
// what happened to the rows they could not see.
typedef struct SheetApplyResult {
    bool changed MEP_DEFAULT(false);
    int moved_rows MEP_DEFAULT(0);   // rows that ended up somewhere new
    int hidden_rows MEP_DEFAULT(0);  // filtered-out rows appended after the visible ones
    bool moved_formula MEP_DEFAULT(false);
} SheetApplyResult;

/**
 * @brief Reports whether applying the current display order would relocate a cell holding a formula.
 * @param wb Workbook holding the sheet.
 * @param sheet Index of the sheet in wb.
 * @param view View supplying the display order.
 * @return True if a formula cell would move.
 *
 * Moving a row does not rewrite the relative references inside its
 * formulas, so a sheet with formulas would be silently corrupted. The
 * caller refuses on this unless the user forces it. A CSV never trips
 * it in practice: sheet_save_csv writes evaluated values, so a CSV
 * round-trip has already turned every formula into its result.
 */
bool sheet_apply_would_move_formula(const Workbook *wb, int sheet, const SheetView *view);

/**
 * @brief Rewrites the sheet's rows into the current display order, turning the view into data.
 * @param wb Workbook to modify; rows are rewritten through sheet_set_cell_raw.
 * @param sheet Index of the sheet in wb.
 * @param view View supplying the display order; its sort is cleared afterwards and its order marked stale.
 * @return What was done; `changed` is false when the order was already the identity.
 *
 * Filtered-out rows are not discarded: they are appended after the
 * visible ones in their original relative order, so the operation never
 * loses data even with a filter active. Frozen rows stay at the top.
 * Row-height overrides travel with the rows they were set on.
 */
MEP_BEGIN_C_STRUCT_RETURNS
SheetApplyResult sheet_apply_order_to_data(Workbook *wb, int sheet, SheetView *view);
MEP_END_C_STRUCT_RETURNS

/**
 * @brief Parses a column argument written as letters ("A", "ab") or a 1-based number ("3").
 * @param text Argument text; surrounding spaces are ignored.
 * @param out Receives the zero-based column index.
 * @return True if the text was a usable column reference.
 */
bool sheet_parse_column_arg(StrView text, int *out);

/**
 * @brief Parses a filter operator token ("=", "!=", "~", "!~", ">", "<", "empty", "nonempty", "re").
 * @param text Token text.
 * @param out Receives the operator.
 * @return True if the token names an operator.
 */
bool sheet_parse_filter_op(StrView text, SheetFilterKind *out);

/**
 * @brief Renders a short human-readable summary of a view's sort and filters for the status readout.
 * @param view View to describe.
 * @return A string like "sort B desc, 2 filters", or an empty string when neither is set (the caller frees it).
 */
Str sheet_view_summary(const SheetView *view);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// SheetView/SheetFilter/SheetSort/SheetGeom and the result structs are the
// C structs above (their C++ special members defined here); the free
// functions keep their old names and reference-taking signatures.
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

static_assert(sizeof(SheetSortKind) == sizeof(SheetSortMode), "SheetSortKind must match SheetSortMode");
static_assert(static_cast<int>(SheetSortKind::Number) == SHEET_SORT_NUMBER, "SheetSortKind must match SheetSortMode");
static_assert(sizeof(SheetFilterOp) == sizeof(SheetFilterKind), "SheetFilterOp must match SheetFilterKind");
static_assert(static_cast<int>(SheetFilterOp::OneOf) == SHEET_FILTER_ONE_OF, "SheetFilterOp must match SheetFilterKind");
static_assert(sizeof(sheet_cxx::ListField<int>) == sizeof(SheetIntList), "ListField must match SheetIntList");
static_assert(sizeof(sheet_cxx::ListField<SheetFilter>) == sizeof(SheetFilterList), "ListField must match SheetFilterList");

inline SheetFilter::SheetFilter() { sheet_filter_init(this); }
inline SheetFilter::SheetFilter(const SheetFilter &o) {
    sheet_filter_init(this);
    sheet_filter_assign(this, &o);
}
inline SheetFilter &SheetFilter::operator=(const SheetFilter &o) {
    if (this != &o) sheet_filter_assign(this, &o);
    return *this;
}
inline SheetFilter::~SheetFilter() { sheet_filter_free(this); }

inline SheetView::SheetView() { sheet_view_init(this); }
inline SheetView::SheetView(const SheetView &o) {
    sheet_view_init(this);
    sheet_view_assign(this, &o);
}
inline SheetView::SheetView(SheetView &&o) noexcept {
    std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(SheetView));
    sheet_view_init(&o);
}
inline SheetView &SheetView::operator=(const SheetView &o) {
    if (this != &o) sheet_view_assign(this, &o);
    return *this;
}
inline SheetView &SheetView::operator=(SheetView &&o) noexcept {
    if (this != &o) {
        sheet_view_free(this);
        std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(SheetView));
        sheet_view_init(&o);
    }
    return *this;
}
inline SheetView::~SheetView() { sheet_view_free(this); }

struct SheetValueCount {
    std::string value;
    int count = 0;
};

inline SheetGeom MakeSheetGeom(const SheetView &view, float zoom) { return sheet_make_geom(&view, zoom); }
inline float ClampSheetZoom(float zoom) { return sheet_clamp_zoom(zoom); }
inline int SheetRowHeaderWidth(const SheetGeom &g) { return sheet_row_header_width(&g); }
inline int SheetDigitCount(int n) { return sheet_digit_count(n); }
inline bool SheetLooksLikeHeader(const Sheet &sh) { return sheet_looks_like_header(&sh); }
inline std::vector<std::string> SheetLayoutCellText(const std::string &text, int max_cols, int max_lines) {
    StrList l = STRLIST_INIT;
    sheet_layout_cell_text(mepc::sv(text), max_cols, max_lines, &l);
    std::vector<std::string> out = mepc::to_std(l);
    strlist_free(&l);
    return out;
}
inline int SheetWrappedLineCount(const std::string &text, int max_cols) { return sheet_wrapped_line_count(mepc::sv(text), max_cols); }
inline int SheetTextColumns(const std::string &text) { return sheet_text_columns(mepc::sv(text)); }
inline int SheetColWidth(const SheetGeom &g, int col) { return sheet_col_width(&g, col); }
inline int SheetRowHeight(const SheetGeom &g, int row) { return sheet_row_height(&g, row); }
inline int SheetDisplayRowHeight(const SheetGeom &g, int disp) { return sheet_display_row_height(&g, disp); }
inline void SheetSetColWidth(SheetView &view, int col, int px) { sheet_set_col_width(&view, col, px); }
inline void SheetSetRowHeight(SheetView &view, int row, int px) { sheet_set_row_height(&view, row, px); }
inline int SheetStoredColWidth(const SheetView &view, int col) { return sheet_stored_col_width(&view, col); }
inline int SheetStoredRowHeight(const SheetView &view, int row) { return sheet_stored_row_height(&view, row); }
inline SheetPaneMetrics SheetMeasurePane(const SheetGeom &g, int pane_w, int grid_h) { return sheet_measure_pane(&g, pane_w, grid_h); }
inline int SheetColOffsetX(const SheetGeom &g, int scroll_col, int col) { return sheet_col_offset_x(&g, scroll_col, col); }
inline int SheetRowOffsetY(const SheetGeom &g, int scroll_disp, int disp) { return sheet_row_offset_y(&g, scroll_disp, disp); }
inline int SheetVisibleCols(const SheetGeom &g, int avail_w, int scroll_col) { return sheet_visible_cols(&g, avail_w, scroll_col); }
inline int SheetVisibleRows(const SheetGeom &g, int avail_h, int scroll_disp) { return sheet_visible_rows(&g, avail_h, scroll_disp); }
inline int SheetColAtX(const SheetGeom &g, int scroll_col, int x_rel) { return sheet_col_at_x(&g, scroll_col, x_rel); }
inline int SheetDisplayAtY(const SheetGeom &g, int scroll_disp, int y_rel) { return sheet_display_at_y(&g, scroll_disp, y_rel); }
inline int SheetColEdgeAtX(const SheetGeom &g, int scroll_col, int x_rel, int tol, int avail_w) {
    return sheet_col_edge_at_x(&g, scroll_col, x_rel, tol, avail_w);
}
inline int SheetDisplayEdgeAtY(const SheetGeom &g, int scroll_disp, int y_rel, int tol, int avail_h) {
    return sheet_display_edge_at_y(&g, scroll_disp, y_rel, tol, avail_h);
}
inline void SheetFollowCursor(const SheetGeom &g, int *scroll_disp, int *scroll_col, int cursor_disp, int cursor_col,
                              int avail_w, int avail_h) {
    sheet_follow_cursor(&g, scroll_disp, scroll_col, cursor_disp, cursor_col, avail_w, avail_h);
}
inline void MarkSheetOrderDirty(SheetView &view) { sheet_mark_order_dirty(&view); }
inline void RebuildSheetOrder(SheetView &view, Workbook &wb, int sheet) { sheet_rebuild_order(&view, &wb, sheet); }
inline void EnsureSheetOrder(SheetView &view, Workbook &wb, int sheet) { sheet_ensure_order(&view, &wb, sheet); }
inline int SheetDisplayCount(const SheetView &view) { return sheet_display_count(&view); }
inline int SheetRowAtDisplay(const SheetView &view, int disp) { return sheet_row_at_display(&view, disp); }
inline int SheetDisplayOfRow(const SheetView &view, int row) { return sheet_display_of_row(&view, row); }
inline int SheetNearestVisibleDisplay(const SheetView &view, int row) { return sheet_nearest_visible_display(&view, row); }
inline bool SheetDisplayRangeContains(const SheetView &view, int anchor_row, int cursor_row, int row) {
    return sheet_display_range_contains(&view, anchor_row, cursor_row, row);
}
inline std::vector<int> SheetDisplayRangeRows(const SheetView &view, int anchor_row, int cursor_row) {
    SheetIntList l = {nullptr, 0, 0};
    sheet_display_range_rows(&view, anchor_row, cursor_row, &l);
    std::vector<int> out(l.items, l.items + l.len);
    free(l.items);
    return out;
}
inline std::string SheetBlockToCsv(Workbook &wb, int sheet, const std::vector<int> &rows, int c0, int c1) {
    Str s = sheet_block_to_csv(&wb, sheet, rows.data(), rows.size(), c0, c1);
    return mepc::take_std(s);
}
inline bool SheetRowPasses(Workbook &wb, int sheet, int row, const sheet_cxx::ListField<SheetFilter> &filters) {
    return sheet_row_passes(&wb, sheet, row, filters.data(), filters.size());
}
inline bool SheetRowPasses(Workbook &wb, int sheet, int row, const std::vector<SheetFilter> &filters) {
    return sheet_row_passes(&wb, sheet, row, filters.data(), filters.size());
}
inline SheetColumnStats SheetComputeStats(Workbook &wb, int sheet, const SheetView &view, int col, int disp0, int disp1) {
    return sheet_compute_stats(&wb, sheet, &view, col, disp0, disp1);
}
inline std::vector<SheetValueCount> SheetDistinctValues(Workbook &wb, int sheet, const SheetView &view, int col, int value_cap,
                                                        int row_cap, bool *truncated) {
    SheetValueTallyList l = {nullptr, 0, 0};
    sheet_distinct_values(&wb, sheet, &view, col, value_cap, row_cap, truncated, &l);
    std::vector<SheetValueCount> out;
    out.reserve(l.len);
    for (size_t i = 0; i < l.len; i++) out.push_back(SheetValueCount{mepc::to_std(l.items[i].value), l.items[i].count});
    sheet_value_tally_list_free(&l);
    return out;
}
inline bool SheetFindNext(Workbook &wb, int sheet, const SheetView &view, const std::string &query, bool ignore_case,
                          int from_disp, int from_col, bool forward, int *out_disp, int *out_col) {
    return sheet_find_next(&wb, sheet, &view, mepc::sv(query), ignore_case, from_disp, from_col, forward, out_disp, out_col);
}
inline bool SheetApplyWouldMoveFormula(const Workbook &wb, int sheet, const SheetView &view) {
    return sheet_apply_would_move_formula(&wb, sheet, &view);
}
inline SheetApplyResult SheetApplyOrderToData(Workbook &wb, int sheet, SheetView &view) {
    return sheet_apply_order_to_data(&wb, sheet, &view);
}
inline bool ParseSheetColumnArg(const std::string &text, int *out) { return sheet_parse_column_arg(mepc::sv(text), out); }
inline bool ParseSheetFilterOp(const std::string &text, SheetFilterOp *out) {
    SheetFilterKind k = SHEET_FILTER_CONTAINS;
    const bool ok = sheet_parse_filter_op(mepc::sv(text), &k);
    if (ok && out) *out = static_cast<SheetFilterOp>(k);
    return ok;
}
inline std::string SheetViewSummary(const SheetView &view) {
    Str s = sheet_view_summary(&view);
    return mepc::take_std(s);
}
#endif

#endif  // MEP_SHEET_VIEW_H
