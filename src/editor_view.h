#ifndef MEP_EDITOR_VIEW_H
#define MEP_EDITOR_VIEW_H

// The editor's per-frame input dispatch (HandleInput), the mouse wheel and
// its hover retargeting, pane scrolling by visual slots (figures, folds,
// rendered fragments), the page/zz scroll commands and the media shutdown.
// Rows are measured as DrawPane draws them (editor_rows.h); the C++
// editor's side (editor_view.cpp) is the mode handlers still in C++ and
// the sidebar state.

#include "editor_org_render.h"
#include "editor_state.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// The wheel's step per notch: text/office column step, and the
// row-or-paragraph step of text/office/sheet/terminal panes.
#define EDITOR_WHEEL_COLS_PER_NOTCH 6.0f
#define EDITOR_WHEEL_LINES_PER_NOTCH 3.0f

void editor_view_handle_input(struct EditorState *editor);
void editor_view_shutdown_media(struct EditorState *editor);
void editor_view_tick_workspace_persistence(struct EditorState *editor, double now);

// Pane scrolling, `buffer` being the pane's own buffer.
int editor_view_next_drawn_row(const struct EditorState *editor, const Pane *pane, const BufferCore *buffer, int row);
int editor_view_prev_drawn_row(const struct EditorState *editor, const Pane *pane, const BufferCore *buffer, int row);
int editor_view_slot_offset_of_row(const struct EditorState *editor, const Pane *pane, const BufferCore *buffer, int row,
                                   int wrap_cols, int cap);
void editor_view_set_scroll_top(Pane *pane, int row, int sub);
bool editor_view_scroll_by_slots(const struct EditorState *editor, Pane *pane, const BufferCore *buffer, int slots,
                                 int wrap_cols);
bool editor_view_scroll_figure_step(struct EditorState *editor, bool down);
void editor_view_scroll_half_page(struct EditorState *editor, bool down);
void editor_view_scroll_full_page(struct EditorState *editor, bool down);
void editor_view_scroll_cursor_to(struct EditorState *editor, char where);

// How many visual slots a row is drawn in (DrawPane's row loop's rule),
// and a tall figure's (0: not one).
int editor_view_row_slots(const struct EditorState *editor, const Pane *pane, const BufferCore *buffer, int row,
                          int wrap_cols);
int editor_view_figure_slots(const struct EditorState *editor, const Pane *pane, const BufferCore *buffer, int row);
// The slots rows [from, to) take, walked as drawn.
int editor_view_slots_between(const struct EditorState *editor, const Pane *pane, const BufferCore *buffer, int from,
                              int to, int wrap_cols);
// The render whose skipped source rows hold `row` (its first row in *start), or NULL.
const OrgLatexRender *editor_view_render_containing(const struct EditorState *editor, const Pane *pane,
                                                    const BufferCore *buffer, int row, int *start);
// The per-frame scroll-follow pass for pane `pane_id` (Editor::UpdateScrollForPane).
void editor_view_update_scroll(struct EditorState *editor, int pane_id, int visible_lines, int wrap_cols);
// Places a presented slide's view (`move` slots on).
void editor_view_present_place_scroll(struct EditorState *editor, Pane *pane, const BufferCore *buffer, int wrap_cols,
                                      int move);
// A rendered \toc/\bibliography block's selected line: of the cursor row's
// block, a j/k step through it (1 moved, 0 off its edge, -1 not on one),
// and Enter on it (jumps to its target).
int editor_view_virtual_line_of(const Pane *pane, int lines);
int editor_view_virtual_line_step(struct EditorState *editor, bool down);
bool editor_view_virtual_line_activate(struct EditorState *editor);

// The mouse wheel.
int editor_view_wheel_steps(float *accum, float delta, float units_per_notch);
void editor_view_wheel_text(struct EditorState *editor, float dx, float dy);
bool editor_view_wheel_retarget_allowed(const struct EditorState *editor);
void editor_view_handle_wheel(struct EditorState *editor, float dx, float dy);
void editor_view_dispatch_wheel(struct EditorState *editor, float dx, float dy);
// The mode a buffer's pane would be in (the wheel retargets by it).
EditorMode editor_view_wheel_mode(const struct EditorState *editor, int buffer_id);

// --- Host hooks (editor_view.cpp) ---

typedef enum EditorViewAction {
    VIEW_A_TICK_COLLABORATION,
    VIEW_A_DISMISS_HOVER,
    VIEW_A_ENTER_NORMAL,
    VIEW_A_EMBEDDED_KEYS,      // returns whether consumed
    VIEW_A_MEPML_PRESENT_KEYS, // returns whether consumed
    VIEW_A_MAIL_HTML,          // returns whether the current buffer is a mail message shown as HTML
    VIEW_A_MEPML_PRESENT_SCROLL,  // a: slots; returns whether a presented slide took them
    VIEW_A_MEPML_TAB_STEP,     // a: down; returns whether consumed
    VIEW_A_SIDEBAR_FOR_PANE,   // a: buffer id; returns the sidebar id
    VIEW_A_IS_SIDEBAR_PANE,    // a: buffer id; returns whether a sidebar is hosted in it
    VIEW_A_SAVE_WORKSPACES,
} EditorViewAction;

int editor_view_host_action(struct EditorState *editor, EditorViewAction action, int a, int b);
// A program mep draws itself takes the pointer, and the wheel over it.
bool editor_view_host_embedded_pointer(struct EditorState *editor, float wheel_x, float wheel_y);
void editor_view_host_wheel_sidebar(struct EditorState *editor, int sidebar_id, float dy);
// The mode handlers still in C++ (or on C++ hosts).
void editor_view_host_mode_input(struct EditorState *editor, EditorMode mode);

#ifdef __cplusplus
}
#endif

#endif
