#include "editor_view.h"

#include "editor_cad.h"
#include "editor_fold.h"
#include "editor_image.h"
#include "editor_imgedit.h"
#include "editor_mepml_present.h"
#include "editor_model3d.h"
#include "editor_motion.h"
#include "editor_notebook.h"
#include "editor_office.h"
#include "editor_org_render.h"
#include "editor_orgview.h"
#include "editor_pres.h"
#include "editor_rows.h"
#include "editor_sheet.h"
#include "editor_term.h"
#include "editor_video.h"
#include "editor_exec_state.h"
#include "vterm.h"
#include "mail_ui_core.h"
#include "editor_html.h"
#include "editor_inline_video.h"
#include "editor_music.h"
#include "editor_normal.h"
#include "editor_pdf.h"
#include "editor_workspace.h"
#include "editor_youtube_state.h"
#include "gfx/input.h"
#include "gfx/platform.h"

#include <stdlib.h>

static int view_max(int a, int b) { return a > b ? a : b; }
static int view_min(int a, int b) { return a < b ? a : b; }

static int act(EditorState *editor, EditorViewAction action, int a, int b) {
    return editor_view_host_action(editor, action, a, b);
}

static int line_count(const BufferCore *buffer) { return (int)buffer->lines.len; }

static const OrgLatexRender *view_render_at(const EditorState *editor, const Pane *pane, const BufferCore *buffer,
                                            int row) {
    return editor_org_latex_render_for_row(editor, buffer, buffer->mepml_view, row, pane->cursor.row,
                                           editor_pane_org_plain(editor, pane));
}

static void view_mode_input(EditorState *editor);
static void view_mode_wheel(EditorState *editor, float dx, float dy);

// --- Media shutdown and ticks -----------------------------------------------

void editor_view_shutdown_media(EditorState *editor) {
    editor_music_stop_all(editor);
    editor_inline_video_free_all(editor);
    // Idempotent in itself (it clears the job ids and audio_open it acts
    // on), so the ~Editor call is a no-op after main's own.
    for (size_t i = 0; i < editor_youtube_count(editor); ++i) editor_youtube_close(editor_youtube_at(editor, i));
    // Mail panes: cancel their IMAP/SMTP jobs (curl is killed, not awaited).
    while (editor_mail_session_count(editor)) {
        int id;
        editor_mail_session_at(editor, 0, &id);
        if (editor_mail_session_close(editor, id)) editor_html_session_remove(editor, id);
    }
}

static const BufferCore *buffer_core_of(const BufferCore *buffer) { return buffer; }

void editor_view_tick_workspace_persistence(EditorState *editor, double now) {
    if (editor_workspace_persistence_due(editor, now, buffer_core_of)) act(editor, VIEW_A_SAVE_WORKSPACES, 0, 0);
}

// --- Per-frame input ---------------------------------------------------------

static bool is_visual_mode(EditorMode mode) {
    return mode == EDITOR_MODE_VISUAL || mode == EDITOR_MODE_VISUAL_LINE || mode == EDITOR_MODE_VISUAL_BLOCK;
}

void editor_view_handle_input(EditorState *editor) {
    act(editor, VIEW_A_TICK_COLLABORATION, 0, 0);
    editor_view_tick_workspace_persistence(editor, gfx_get_time());
    editor_pdf_tick_auto_reload(editor, gfx_get_time());
    act(editor, VIEW_A_DISMISS_HOVER, 0, 0);
    {
        const GfxVector2 wheel = gfx_get_mouse_wheel_move_v();
        const bool wheel_taken = editor_view_host_embedded_pointer(editor, wheel.x, wheel.y);
        if (!wheel_taken && (wheel.x != 0.0f || wheel.y != 0.0f)) editor_view_handle_wheel(editor, wheel.x, wheel.y);
    }
    // A key-filtered buffer (the file tree) is read-only: Insert/Visual
    // carried in from another pane would type into its rows, so drop back
    // to Normal before any key is handled.
    if (editor_buffer_hook_get(editor, EDITOR_HOOK_KEY, editor_cur_pane(editor)->buffer_id) != 0 &&
        (editor->mode_ == EDITOR_MODE_INSERT || is_visual_mode(editor->mode_))) {
        act(editor, VIEW_A_ENTER_NORMAL, 0, 0);
    }
    if (editor_mod1_shortcuts(editor)) return;
    if (editor_tab_shortcuts(editor)) return;
    // A program mep draws itself holding the keyboard gets what's left.
    if (act(editor, VIEW_A_EMBEDDED_KEYS, 0, 0)) return;
    // A presentation's slide keys come before Normal mode's, unless its
    // caret mode is on.
    if (editor->mode_ == EDITOR_MODE_NORMAL && act(editor, VIEW_A_MEPML_PRESENT_KEYS, 0, 0)) return;
    // A mail message shown as HTML takes the html pane's keys.
    if (editor->mode_ == EDITOR_MODE_NORMAL && act(editor, VIEW_A_MAIL_HTML, 0, 0)) editor->mode_ = EDITOR_MODE_HTML;
    if (editor->mode_ == EDITOR_MODE_NORMAL) editor_normal_input(editor);
    else view_mode_input(editor);
    act(editor, VIEW_A_TICK_COLLABORATION, 0, 0);
}

// --- Scrolling by visual slots -----------------------------------------------

int editor_view_next_drawn_row(const EditorState *editor, const Pane *pane, const BufferCore *buffer, int row) {
    int next = row + 1;
    for (size_t i = 0; i < buffer->folds.len; i++) {
        const FoldSpan *f = &buffer->folds.items[i];
        if (f->closed && f->start_row == row) next = view_max(next, f->end_row + 1);
    }
    // A rendered fragment's remaining source rows are never drawn.
    const OrgLatexRender *r = view_render_at(editor, pane, buffer, row);
    if (r) next = view_max(next, r->end_row + 1);
    return next;
}

int editor_view_prev_drawn_row(const EditorState *editor, const Pane *pane, const BufferCore *buffer, int row) {
    int prev = row - 1;
    if (prev <= 0) return view_max(0, prev);
    // A row hidden inside a closed fold is never drawn: the outermost
    // fold's start row (its summary line) is what the view sits on.
    int outermost_start = -1;
    for (size_t i = 0; i < buffer->folds.len; i++) {
        const FoldSpan *f = &buffer->folds.items[i];
        if (!f->closed || prev <= f->start_row || prev > f->end_row) continue;
        if (outermost_start < 0 || f->start_row < outermost_start) outermost_start = f->start_row;
    }
    if (outermost_start >= 0) prev = outermost_start;
    // Inside a rendered fragment's skipped source rows: rewind to the row
    // it is drawn on.
    int start = 0;
    if (editor_view_render_containing(editor, pane, buffer, prev, &start)) prev = start;
    return view_max(0, prev);
}

// `cap` bounds the walk, never the answer: exact within cap, something past
// cap in the right direction otherwise. scroll_sub is taken away before
// any clamping (a figure taller than the cap, part-way off the top, must
// still read as passed or not -- see ScrollFigureStep).
int editor_view_slot_offset_of_row(const EditorState *editor, const Pane *pane, const BufferCore *buffer, int row,
                                   int wrap_cols, int cap) {
    cap = view_max(1, cap);
    int slots = 0;
    if (row >= pane->scroll_row) {
        for (int r = pane->scroll_row; r < row && slots - pane->scroll_sub <= cap;
             r = editor_view_next_drawn_row(editor, pane, buffer, r)) {
            slots += editor_view_row_slots(editor, pane, buffer, r, wrap_cols);
        }
    } else {
        // Admits `row` itself first, so a tall row above the view counts whole.
        for (int r = row; r < pane->scroll_row && -slots <= cap; r = editor_view_next_drawn_row(editor, pane, buffer, r)) {
            slots -= editor_view_row_slots(editor, pane, buffer, r, wrap_cols);
        }
    }
    return slots - pane->scroll_sub;
}

void editor_view_set_scroll_top(Pane *pane, int row, int sub) {
    pane->scroll_row = view_max(0, row);
    pane->scroll_sub = view_max(0, sub);
    pane->scroll_sub_row = pane->scroll_row;
}

bool editor_view_scroll_by_slots(const EditorState *editor, Pane *pane, const BufferCore *buffer, int slots,
                                 int wrap_cols) {
    const int last_row = view_max(0, line_count(buffer) - 1);
    const int steps = abs(slots);
    bool moved = false;
    for (int i = 0; i < steps; i++) {
        if (slots > 0) {
            // Still inside the top row's own slots (a tall figure): one more
            // goes above the pane; otherwise the next drawn row is the top.
            if (pane->scroll_sub + 1 < editor_view_row_slots(editor, pane, buffer, pane->scroll_row, wrap_cols)) {
                pane->scroll_sub++;
            } else {
                const int next = editor_view_next_drawn_row(editor, pane, buffer, pane->scroll_row);
                if (next > last_row) break;  // the last row is already at the top
                pane->scroll_row = next;
                pane->scroll_sub = 0;
            }
        } else {
            if (pane->scroll_sub > 0) {
                pane->scroll_sub--;
            } else {
                if (pane->scroll_row <= 0) break;  // already at the top of the buffer
                pane->scroll_row = editor_view_prev_drawn_row(editor, pane, buffer, pane->scroll_row);
                // Back into the previous row from its last slot, so a tall
                // figure above scrolls back a line at a time.
                pane->scroll_sub =
                    view_max(0, editor_view_row_slots(editor, pane, buffer, pane->scroll_row, wrap_cols) - 1);
            }
        }
        moved = true;
    }
    pane->scroll_sub_row = pane->scroll_row;
    return moved;
}

// j/k over a tall figure: the caret rides the middle of the pane, and the
// view slides a line per press until the figure's edge passes it.
bool editor_view_scroll_figure_step(EditorState *editor, bool down) {
    Pane *pane = editor_cur_pane(editor);
    const BufferCore *buffer = editor_cur_buffer(editor);
    const int fig_slots = editor_view_figure_slots(editor, pane, buffer, pane->cursor.row);
    if (fig_slots <= 1) return false;  // not on a figure taller than an ordinary row
    const int visible = view_max(1, pane->visible_lines);
    const int middle = visible / 2;
    const int top = editor_view_slot_offset_of_row(editor, pane, buffer, pane->cursor.row, pane->wrap_cols, 2 * visible + 2);
    if (down ? (top + fig_slots <= middle) : (top >= middle)) return false;
    return editor_view_scroll_by_slots(editor, pane, buffer, down ? 1 : -1, pane->wrap_cols);
}

// Ctrl-D/U/F/B and zz/zt/zb read last frame's visible_lines. Each lands on
// a whole row: a sub-row offset a figure traversal left behind is what the
// user just asked to move away from.
static void scroll_page(EditorState *editor, int delta) {
    Pane *p = editor_cur_pane(editor);
    editor_view_set_scroll_top(p, p->scroll_row, 0);
    const int max_row = line_count(editor_cur_buffer(editor)) - 1;
    p->cursor.row = view_max(0, view_min(p->cursor.row + delta, max_row));
    p->scroll_row = view_max(0, view_min(p->scroll_row + delta, max_row));
    editor_normal_clamp_cursor(editor);
}

void editor_view_scroll_half_page(EditorState *editor, bool down) {
    const Pane *p = editor_cur_pane(editor);
    scroll_page(editor, view_max(1, p->visible_lines / 2) * (down ? 1 : -1));
}

void editor_view_scroll_full_page(EditorState *editor, bool down) {
    const Pane *p = editor_cur_pane(editor);
    scroll_page(editor, p->visible_lines * (down ? 1 : -1));
}

void editor_view_scroll_cursor_to(EditorState *editor, char where) {
    Pane *p = editor_cur_pane(editor);
    editor_view_set_scroll_top(p, p->scroll_row, 0);
    if (where == 'z') {
        p->scroll_row = p->cursor.row - p->visible_lines / 2;
    } else if (where == 't') {
        p->scroll_row = p->cursor.row;
    } else if (where == 'b') {
        p->scroll_row = p->cursor.row - p->visible_lines + 1;
    }
    p->scroll_row = view_max(0, view_min(p->scroll_row, view_max(0, line_count(editor_cur_buffer(editor)) - 1)));
}

// --- The mouse wheel -----------------------------------------------------------
//
// Sign convention: "forward" (revealing later content) is -dy, GLFW's own
// (wheel down reports a negative yoffset). The terminal inverts it on
// purpose: its scroll_offset counts back from the live tail.

int editor_view_wheel_steps(float *accum, float delta, float units_per_notch) {
    *accum += delta * units_per_notch;
    const int steps = (int)*accum;  // truncates toward zero
    *accum -= (float)steps;
    return steps;
}

void editor_view_wheel_text(EditorState *editor, float dx, float dy) {
    if (dy != 0.0f) {
        int steps = editor_view_wheel_steps(&editor->wheel_accum_text_row_, -dy, EDITOR_WHEEL_LINES_PER_NOTCH);
        // A presented slide has no cursor to move: the wheel moves the view.
        if (steps != 0 && act(editor, VIEW_A_MEPML_PRESENT_SCROLL, steps, 0)) steps = 0;
        if (steps != 0) {
            const int dir = steps > 0 ? 1 : -1;
            for (int i = 0; i < abs(steps); i++) {
                // A tall figure scrolls the view a line instead of moving
                // the cursor (as j/k does), and a set of tabs steps through
                // them; each step sees where the one before left the cursor.
                if (editor_view_scroll_figure_step(editor, dir > 0)) continue;
                if (act(editor, VIEW_A_MEPML_TAB_STEP, dir > 0, 0)) continue;
                Pane *p = editor_cur_pane(editor);
                p->cursor.row = editor_fold_visible_step(editor_cur_buffer(editor), p->cursor.row, dir);
            }
            editor_normal_clamp_cursor(editor);
        }
    }
    if (dx != 0.0f) {
        const int steps = editor_view_wheel_steps(&editor->wheel_accum_text_col_, dx, EDITOR_WHEEL_COLS_PER_NOTCH);
        if (steps != 0) {
            Pane *p = editor_cur_pane(editor);
            p->cursor.col = view_max(0, p->cursor.col + steps);
            editor_normal_clamp_cursor(editor);
        }
    }
}

// Whether the window under the pointer may take the wheel instead of the
// focused one: not while a modal overlay owns input.
bool editor_view_wheel_retarget_allowed(const EditorState *editor) {
    switch (editor->mode_) {
        case EDITOR_MODE_COMMAND:
        case EDITOR_MODE_SEARCH_FORWARD:
        case EDITOR_MODE_SEARCH_BACKWARD:
        case EDITOR_MODE_PROMPT:
        case EDITOR_MODE_CONFIRM:
        case EDITOR_MODE_SELECT:
        case EDITOR_MODE_PREVIEW:
        case EDITOR_MODE_ORG_BLOCK_SETTINGS:
        case EDITOR_MODE_PICKER:
        case EDITOR_MODE_ROAM_GRAPH:
        case EDITOR_MODE_WHICH_KEY:
        case EDITOR_MODE_HINT_CHAR:
        case EDITOR_MODE_HINT_LABEL:
        case EDITOR_MODE_QUICK_JUMP:
        case EDITOR_MODE_HOVER_FOCUS: return false;
        default: return true;
    }
}

// Scroll follows the mouse: the wheel acts on the window under the pointer
// without focusing it, by making the hovered pane (and its buffer's mode)
// the active one for the dispatch only, then restoring both. Nothing can
// observe the swap: no rendering or input runs in between. Not for a float
// pane, a modal overlay, or a hover over the focused pane.
void editor_view_handle_wheel(EditorState *editor, float dx, float dy) {
    if (!editor_view_wheel_retarget_allowed(editor) || editor->float_node_ != NULL) {
        editor_view_dispatch_wheel(editor, dx, dy);
        return;
    }
    // A docked sidebar is its own hover target, scrolled without focusing.
    if (editor->wheel_hover_sidebar_id_ >= 0) {
        if (editor->mode_ == EDITOR_MODE_SIDEBAR && editor->focused_sidebar_id_ == editor->wheel_hover_sidebar_id_) {
            editor_view_dispatch_wheel(editor, dx, dy);  // already the focused window
        } else {
            editor_view_host_wheel_sidebar(editor, editor->wheel_hover_sidebar_id_, dy);
        }
        return;
    }
    Project *project = &editor->projects_.items[editor->active_project_];
    Workspace *ws = &project->workspaces.items[project->active_workspace];
    Tab *tab = &ws->tabs.items[ws->active_tab];
    const int hover = editor->wheel_hover_pane_id_;
    if (hover < 0 || hover == tab->active_pane_id || editor_split_find(tab->root, hover) == NULL) {
        editor_view_dispatch_wheel(editor, dx, dy);
        return;
    }
    const int saved_pane_id = tab->active_pane_id;
    const EditorMode saved_mode = editor->mode_;
    tab->active_pane_id = hover;
    editor->mode_ = editor_view_wheel_mode(editor, editor_cur_pane(editor)->buffer_id);
    editor_view_dispatch_wheel(editor, dx, dy);
    tab->active_pane_id = saved_pane_id;
    editor->mode_ = saved_mode;
}

// Once per frame, before the mode's own handler. Overlays and the Insert
// family do nothing: every scroll position is cursor-derived, and moving
// the insertion point under a typing user would surprise far more than a
// wheel that does nothing.
void editor_view_dispatch_wheel(EditorState *editor, float dx, float dy) {
    switch (editor->mode_) {
        case EDITOR_MODE_NORMAL:
        case EDITOR_MODE_VISUAL:
        case EDITOR_MODE_VISUAL_LINE:
        case EDITOR_MODE_VISUAL_BLOCK: editor_view_wheel_text(editor, dx, dy); break;
        default: view_mode_wheel(editor, dx, dy); break;
    }
}

// --- Row measurement (DrawPane's row loop's rule) -------------------------------

const OrgLatexRender *editor_view_render_containing(const EditorState *editor, const Pane *pane, const BufferCore *buffer,
                                                    int row, int *start) {
    const bool plain = editor_pane_org_plain(editor, pane);
    const IntMap *maps[2] = {&buffer->mepml_html_rows, &buffer->org_latex_rows};
    for (int m = 0; m < 2; m++) {
        if (m == 1 && !(editor->org_latex_visible_ && !plain)) break;
        for (size_t i = 0; i < maps[m]->core.len; i++) {
            const OrgLatexRowEntry *e = intmap_value_at(maps[m], i);
            if (row > e->row && row <= e->value.end_row) {
                const OrgLatexRender *r = editor_org_latex_render_for_row(editor, buffer, buffer->mepml_view, e->row,
                                                                          pane->cursor.row, plain);
                if (r) {
                    *start = e->row;
                    return r;
                }
            }
        }
    }
    return NULL;
}

// A closed fold's start row is drawn as one summary line; an inline image,
// a rendered fragment, a \toc block or a laid-out table row replaces the
// row's text with N slots; otherwise soft-wrap measures it, plus heading
// and headroom slots.
int editor_view_row_slots(const EditorState *editor, const Pane *pane, const BufferCore *buf, int row, int wrap_cols) {
    if (row < 0 || row >= line_count(buf)) return 1;
    const int text_cols = editor_row_cols(buf, row, pane->text_cols);
    if (wrap_cols > 0) wrap_cols = editor_row_cols(buf, row, wrap_cols);
    for (size_t i = 0; i < buf->folds.len; i++) {
        const FoldSpan *f = &buf->folds.items[i];
        if (f->closed && f->start_row == row) return 1 + editor_row_top_pad_slots(editor, buf, row, pane->text_cols);
    }
    // A notebook cell's output block hangs under its last row.
    const int trailing = editor_notebook_trailing_slots(editor, pane->buffer_id, row);
    const StrView ft = editor_filetype_of(str_view(&buf->filename));
    const bool org_buffer = sv_eq_cstr(ft, "org") || sv_eq_cstr(ft, "mepml");
    const bool plain = editor_pane_org_plain(editor, pane);
    const bool heading_buffer = org_buffer || editor_filetype_is_markdown(ft);
    int heading_extra = 0;
    if (editor->org_heading_scale_visible_ && heading_buffer && !plain) {
        float scale = 1.0f;
        int slots = 1;
        editor_row_heading_style(buf, row, &scale, &slots);
        heading_extra = slots - 1;
    }
    if (editor->org_images_visible_ && !plain) {
        const OrgImageRowEntry *img = editor_org_row_map_get(&buf->org_image_rows, row);
        if (img) {
            OrgImageLayout lay;
            editor_row_image_layout(editor, &img->value, text_cols, &lay);
            return lay.slots + trailing;
        }
    }
    const OrgLatexRender *latex =
        editor_org_latex_render_for_row(editor, buf, buf->mepml_view, row, pane->cursor.row, plain);
    if (latex) return latex->slots + trailing;
    const MepmlVirtualBlock *vb = editor_row_virtual_block(editor, buf, row);
    if (vb) return (int)vb->lines.len + trailing;
    if (org_buffer && !plain) {
        const OrgTableWrapRow *tw = editor_org_table_wrap_row_for(editor, buf, row);
        if (tw) return (int)tw->lines.len + trailing + editor_row_top_pad_slots(editor, buf, row, pane->text_cols);
    }
    if (wrap_cols > 0) {
        const int len = editor_row_wrap_len(editor, buf, row, pane->cursor.row);
        const int sublines = view_max(1, (len + wrap_cols - 1) / wrap_cols);
        return sublines + trailing + heading_extra + editor_row_top_pad_slots(editor, buf, row, pane->text_cols) +
               editor_row_math_extra_slots(editor, buf, row, sublines);
    }
    return 1 + trailing + heading_extra + editor_row_top_pad_slots(editor, buf, row, pane->text_cols) +
           editor_row_math_extra_slots(editor, buf, row, 1);
}

int editor_view_figure_slots(const EditorState *editor, const Pane *pane, const BufferCore *buf, int row) {
    // A \toc/\bibliography block scrolls like a figure.
    const MepmlVirtualBlock *vb = editor_row_virtual_block(editor, buf, row);
    if (vb) return (int)vb->lines.len;
    if (!editor->org_images_visible_ || editor_pane_org_plain(editor, pane)) return 0;
    const OrgImageRowEntry *img = editor_org_row_map_get(&buf->org_image_rows, row);
    if (!img) return 0;
    for (size_t i = 0; i < buf->folds.len; i++) {
        const FoldSpan *f = &buf->folds.items[i];
        if (f->closed && f->start_row <= row && f->end_row >= row) return 0;
    }
    OrgImageLayout lay;
    editor_row_image_layout(editor, &img->value, editor_row_cols(buf, row, pane->text_cols), &lay);
    return lay.slots;
}

int editor_view_slots_between(const EditorState *editor, const Pane *pane, const BufferCore *buf, int from, int to,
                              int wrap_cols) {
    int slots = 0;
    for (int r = from; r < to; r = editor_view_next_drawn_row(editor, pane, buf, r))
        slots += editor_view_row_slots(editor, pane, buf, r, wrap_cols);
    return slots;
}

// --- \toc lines ----------------------------------------------------------------

int editor_view_virtual_line_of(const Pane *pane, int lines) {
    if (lines <= 0 || pane->virt_row != pane->cursor.row) return 0;
    return view_max(0, view_min(pane->virt_line, lines - 1));
}

int editor_view_virtual_line_step(EditorState *editor, bool down) {
    Pane *pane = editor_cur_pane(editor);
    const BufferCore *buf = editor_cur_buffer(editor);
    const MepmlVirtualBlock *vb = editor_row_virtual_block(editor, buf, pane->cursor.row);
    if (!vb) {
        // k onto a block from below lands on its last line.
        if (!down && pane->cursor.row > 0) {
            const MepmlVirtualBlock *above = editor_row_virtual_block(editor, buf, pane->cursor.row - 1);
            if (above) {
                pane->virt_row = pane->cursor.row - 1;
                pane->virt_line = (int)above->lines.len - 1;
            }
        }
        return -1;
    }
    const int n = (int)vb->lines.len;
    const int next = editor_view_virtual_line_of(pane, n) + (down ? 1 : -1);
    if (next < 0 || next >= n) return 0;  // off the block's edge: an ordinary row step
    pane->virt_row = pane->cursor.row;
    pane->virt_line = next;
    // Keep the selected line on screen: the block can be taller than the pane.
    const int visible = view_max(1, pane->visible_lines);
    const int top = editor_view_slot_offset_of_row(editor, pane, buf, pane->cursor.row, pane->wrap_cols, 2 * visible + 2) + next;
    if (top >= visible) editor_view_scroll_by_slots(editor, pane, buf, top - visible + 1, pane->wrap_cols);
    else if (top < 0) editor_view_scroll_by_slots(editor, pane, buf, top, pane->wrap_cols);
    return 1;
}

bool editor_view_virtual_line_activate(EditorState *editor) {
    Pane *pane = editor_cur_pane(editor);
    const BufferCore *buf = editor_cur_buffer(editor);
    const MepmlVirtualBlock *vb = editor_row_virtual_block(editor, buf, pane->cursor.row);
    if (!vb || vb->lines.len == 0) return false;
    const int target = vb->lines.items[editor_view_virtual_line_of(pane, (int)vb->lines.len)].target_line;
    if (target < 0 || target >= line_count(buf)) return false;
    const CursorPos at = pane->cursor;
    editor_motion_push_jump(pane, &at, pane->buffer_id);
    pane->cursor.row = target;
    pane->cursor.col = 0;
    return true;
}

// --- Following the cursor -------------------------------------------------------

void editor_view_present_place_scroll(EditorState *editor, Pane *pane, const BufferCore *buf, int wrap_cols, int move) {
    // Where each drawn row sits on the slide, in visual lines from its top
    // (a \column( row steps back up: a negative top pad).
    ARRAY(EditorMepmlPlacedRow) rows = ARRAY_INIT;
    int at = 0, total = 0, top = -1;
    for (int r = 0; r < line_count(buf); r = editor_view_next_drawn_row(editor, pane, buf, r)) {
        const int slots = editor_view_row_slots(editor, pane, buf, r, wrap_cols);
        if (r <= pane->scroll_row) top = at + (r == pane->scroll_row ? pane->scroll_sub : slots);
        if (slots > 0) {
            const EditorMepmlPlacedRow p = {r, at, slots};
            array_push(&rows, p);
        }
        at += slots;
        total = view_max(total, at);
    }
    int row = 0, sub = 0;
    if (editor_mepml_present_place(editor, rows.items, rows.len, top, total, pane->visible_lines, move, &row, &sub) &&
        (pane->scroll_row != row || pane->scroll_sub != sub))
        editor_view_set_scroll_top(pane, row, sub);
    array_free(&rows);
}

static bool view_closed_fold_hides(const BufferCore *buf, int row, int *outermost_start) {
    int best = -1;
    for (size_t i = 0; i < buf->folds.len; i++) {
        const FoldSpan *f = &buf->folds.items[i];
        if (!f->closed || row <= f->start_row || row > f->end_row) continue;
        if (best < 0 || f->start_row < best) best = f->start_row;
    }
    *outermost_start = best;
    return best >= 0;
}

// Runs once per frame for each pane DrawPane draws, just ahead of its row
// loop; must agree with that loop and its cursor-Y lookup on every row's
// height (editor_view_row_slots).
void editor_view_update_scroll(EditorState *editor, int pane_id, int visible_lines, int wrap_cols) {
    SplitNode *node = editor_pane_node(editor, pane_id);
    if (!node) return;
    Pane *pane = &node->pane;
    visible_lines = view_max(1, visible_lines);
    pane->visible_lines = visible_lines;
    if (act(editor, VIEW_A_IS_SIDEBAR_PANE, pane->buffer_id, 0)) return;
    BufferCore *buf = editor_buffer_at(editor, pane->buffer_id);
    if (!buf) return;
    // A fold list left stale by an unannounced edit is repaired here,
    // before DrawPane walks it.
    editor_fold_normalize_if_stale(buf);
    pane->wrap_cols = wrap_cols;
    // scroll_sub is an offset into the top row: meaningless once something
    // else moved that row.
    if (pane->scroll_sub_row != pane->scroll_row) pane->scroll_sub = 0;
    if (pane->virt_row != pane->cursor.row) pane->virt_row = -1;  // the cursor left its \toc line
    {
        // A view left starting inside a render's skipped rows starts on it.
        int start = 0;
        if (editor_view_render_containing(editor, pane, buf, pane->scroll_row, &start)) {
            pane->scroll_row = start;
            pane->scroll_sub = 0;
            pane->scroll_sub_row = start;
        }
    }
    {
        // ... and one inside a closed fold's hidden interior on the fold.
        int outermost = -1;
        if (view_closed_fold_hides(buf, pane->scroll_row, &outermost)) {
            pane->scroll_row = outermost;
            pane->scroll_sub = 0;
            pane->scroll_sub_row = pane->scroll_row;
        }
    }
    pane->scroll_sub = view_max(0, view_min(pane->scroll_sub,
                                            view_max(0, editor_view_row_slots(editor, pane, buf, pane->scroll_row, wrap_cols) - 1)));
    pane->scroll_sub_row = pane->scroll_row;

    // A presented mepml slide has no cursor to follow.
    const EditorMepmlPresent *present = editor_mepml_present(editor);
    if (present->active && !present->caret && pane->id == present->pane_id && pane->buffer_id == present->view_buffer) {
        editor_view_present_place_scroll(editor, pane, buf, wrap_cols, 0);
        return;
    }

    // How far the cursor's row moved since the last call (the smoothing
    // cap); a pane that never ran this is "just arrived".
    const int cursor_delta = (pane->scroll_follow_last_cursor_row < 0)
                                 ? view_max(1, visible_lines)
                                 : abs(pane->cursor.row - pane->scroll_follow_last_cursor_row);
    pane->scroll_follow_last_cursor_row = pane->cursor.row;
    const int slot_cap = 2 * visible_lines + 2;

    // The cursor is on a tall figure: while any of it is on screen the
    // traversal owns the scroll; from off screen it comes in by one line.
    const int fig_slots = editor_view_figure_slots(editor, pane, buf, pane->cursor.row);
    if (fig_slots > 1) {
        const int top = editor_view_slot_offset_of_row(editor, pane, buf, pane->cursor.row, wrap_cols, slot_cap);
        const int bottom = top + fig_slots;
        if (bottom <= 0) {
            const int need = 1 - bottom;
            if (need > visible_lines) editor_view_set_scroll_top(pane, pane->cursor.row, 0);
            else editor_view_scroll_by_slots(editor, pane, buf, -need, wrap_cols);
        } else if (top >= visible_lines) {
            const int need = top - visible_lines + 1;
            if (need > visible_lines) editor_view_set_scroll_top(pane, pane->cursor.row, 0);
            else editor_view_scroll_by_slots(editor, pane, buf, need, wrap_cols);
        }
        if (pane->scroll_row < 0) pane->scroll_row = 0;
        return;
    }

    // A linewise selection ending under a long wrapped paragraph keeps
    // that paragraph's visible tail: scroll by slots.
    if (pane->id == editor_cur_pane(editor)->id && editor->mode_ == EDITOR_MODE_VISUAL_LINE && wrap_cols > 0) {
        const int cursor_slots = editor_view_row_slots(editor, pane, buf, pane->cursor.row, wrap_cols);
        const int top = editor_view_slot_offset_of_row(editor, pane, buf, pane->cursor.row, wrap_cols, slot_cap);
        const int move = top < 0 ? top : view_max(0, top + cursor_slots - visible_lines);
        if (cursor_slots <= visible_lines && abs(move) <= visible_lines) {
            if (move != 0) editor_view_scroll_by_slots(editor, pane, buf, move, wrap_cols);
            return;
        }
    }

    // The top row part-way scrolled off (after a figure traversal): move
    // by the fewest lines that bring the cursor's row back.
    if (pane->scroll_sub > 0) {
        const int top = editor_view_slot_offset_of_row(editor, pane, buf, pane->cursor.row, wrap_cols, slot_cap);
        const int bottom = top + editor_view_row_slots(editor, pane, buf, pane->cursor.row, wrap_cols);
        const int move = (bottom > visible_lines) ? bottom - visible_lines : view_min(0, top);
        if (abs(move) <= visible_lines) {
            if (move != 0) editor_view_scroll_by_slots(editor, pane, buf, move, wrap_cols);
            return;
        }
        editor_view_set_scroll_top(pane, pane->scroll_row, 0);
    }

    int target;
    if (pane->cursor.row < pane->scroll_row) {
        target = pane->cursor.row;
    } else {
        // Walk up from the cursor admitting rows (a closed fold or a
        // render's interior rewinds to its drawn row) while the cursor's
        // own row, with any output block under it, still fits.
        int slots = editor_view_row_slots(editor, pane, buf, pane->cursor.row, wrap_cols);
        int row = pane->cursor.row;
        while (row > 0) {
            int candidate = row - 1;
            int outermost = -1;
            if (view_closed_fold_hides(buf, candidate, &outermost)) candidate = outermost;
            int start = 0;
            if (editor_view_render_containing(editor, pane, buf, candidate, &start)) candidate = start;
            const int candidate_slots = editor_view_row_slots(editor, pane, buf, candidate, wrap_cols);
            if (slots + candidate_slots > visible_lines) break;
            slots += candidate_slots;
            row = candidate;
        }
        target = view_max(row, pane->scroll_row);
    }

    // A set of tabs' strip pinned over the top of the view hides the rows
    // under it: bring the view up until the cursor is clear of it.
    if (buf->mepml_tab_rows.core.len && !buf->mepml_raw) {
        EditorRowPairList pins = ARRAY_INIT;
        for (int guard = 0; guard < visible_lines && target > 0 && pane->cursor.row >= target; ++guard) {
            pins.len = 0;
            editor_mepml_tab_pins(buf, target, &pins);
            int pin = 0;
            for (size_t i = 0; i < pins.len; i++) {
                const int srow = pins.items[i].first;
                const MepmlTabRowEntry *tr = editor_org_row_map_get(&buf->mepml_tab_rows, srow);
                pin += editor_mepml_tab_strip_lines(&tr->value, editor_row_cols(buf, srow, pane->text_cols), NULL) + 1;
            }
            if (pin <= 0 || editor_view_slots_between(editor, pane, buf, target, pane->cursor.row, wrap_cols) >= pin) break;
            int up = target - 1;
            for (size_t i = 0; i < buf->folds.len; i++) {
                const FoldSpan *f = &buf->folds.items[i];
                if (f->closed && up > f->start_row && up <= f->end_row) up = view_min(up, f->start_row);
            }
            int start = 0;
            if (editor_view_render_containing(editor, pane, buf, up, &start)) up = start;
            target = up;
        }
        array_free(&pins);
    }

    // Catch-up: snap, unless a rendered LaTeX fragment is part of the
    // move -- that slide is paced by the caret's repeat rate over elapsed
    // time, so it runs at one speed on any refresh rate.
    const int jump = target - pane->scroll_row;
    const double catchup_now = gfx_get_time();
    const double catchup_dt = (pane->scroll_catchup_last_time < 0.0) ? 0.0 : catchup_now - pane->scroll_catchup_last_time;
    pane->scroll_catchup_last_time = catchup_now;
    // A gap wider than the pane is a replaced buffer, not a transition.
    bool slide = jump != 0 && abs(jump) <= visible_lines;
    if (slide) {
        const bool plain = editor_pane_org_plain(editor, pane);
        bool render_involved =
            editor_org_latex_render_for_row(editor, buf, buf->mepml_view, pane->cursor.row, pane->cursor.row, plain) != NULL;
        const int scan_hi = view_max(pane->scroll_row, target);
        for (int r = view_min(pane->scroll_row, target); !render_involved && r <= scan_hi; r++) {
            if (editor_org_latex_render_for_row(editor, buf, buf->mepml_view, r, pane->cursor.row, plain)) render_involved = true;
        }
        slide = render_involved;
    }
    if (slide) {
        double caret_delay_sec = 0.0, caret_interval_sec = 0.0;
        editor_normal_caret_repeat(editor, &caret_delay_sec, &caret_interval_sec);
        // Clamped to one interval: a stalled frame cannot bank credit.
        double dt = catchup_dt;
        if (dt < 0.0) dt = 0.0;
        if (caret_interval_sec < dt) dt = caret_interval_sec;
        pane->scroll_catchup_budget += dt / caret_interval_sec;
        const int cap = cursor_delta + (int)pane->scroll_catchup_budget;
        const int scroll_before = pane->scroll_row;
        if (jump > cap) pane->scroll_row += cap;
        else if (jump < -cap) pane->scroll_row -= cap;
        else pane->scroll_row = target;
        const double paid = (double)view_max(0, abs(pane->scroll_row - scroll_before) - cursor_delta);
        pane->scroll_catchup_budget -= pane->scroll_catchup_budget < paid ? pane->scroll_catchup_budget : paid;
    } else {
        pane->scroll_row = target;
    }
    if (pane->scroll_row == target) pane->scroll_catchup_budget = 0.0;
    {
        // Never stop inside a render's skipped rows: sliding down, step
        // past it; sliding up, stop on it.
        int start = 0;
        const OrgLatexRender *r = editor_view_render_containing(editor, pane, buf, pane->scroll_row, &start);
        if (r) pane->scroll_row = jump > 0 ? view_min(r->end_row + 1, view_max(target, start)) : start;
    }
    if (pane->scroll_row < 0) pane->scroll_row = 0;
}

// --- Per-mode dispatch ------------------------------------------------------------

// The mode a buffer's pane would be in (SyncModeToActivePaneBuffer's
// order, without its side effects): the wheel retargets by it.
EditorMode editor_view_wheel_mode(const EditorState *editor, int buffer_id) {
    if (editor_term_find(editor, buffer_id)) return EDITOR_MODE_TERMINAL;
    // Before the plain image test: an editor-active buffer is also an image buffer.
    const ImageEditorSession *ie = editor_imgedit_find(editor, buffer_id);
    if (ie && ie->active) return EDITOR_MODE_IMAGE_EDITOR;
    if (editor_image_find(editor, buffer_id)) return EDITOR_MODE_IMAGE;
    if (editor_model3d_find(editor, buffer_id)) return EDITOR_MODE_MODEL3_D;
    if (editor_cad_find(editor, buffer_id)) return EDITOR_MODE_CAD;
    if (editor_cad_sketch_find(editor, buffer_id)) return EDITOR_MODE_CAD_SKETCH;
    if (editor_cad_viewer_find(editor, buffer_id)) return EDITOR_MODE_VIEWER;
    if (editor_pdf_is_buffer(editor, buffer_id)) return EDITOR_MODE_PDF;
    if (editor_video_find(editor, buffer_id)) return EDITOR_MODE_VIDEO;
    if (editor_music_find(editor, buffer_id)) return EDITOR_MODE_MUSIC;
    if (editor_exec_find(editor, buffer_id)) return EDITOR_MODE_EXEC_APP;
    if (editor_youtube_find(editor, buffer_id)) return EDITOR_MODE_YOUTUBE;
    if (editor_html_find(editor, buffer_id)) return EDITOR_MODE_HTML;
    if (act((EditorState *)editor, VIEW_A_IS_SIDEBAR_PANE, buffer_id, 0)) return EDITOR_MODE_SIDEBAR_PANE;
    if (editor_office_find(editor, buffer_id)) return EDITOR_MODE_OFFICE_NORMAL;
    if (editor_sheet_find(editor, buffer_id)) return EDITOR_MODE_SHEET_NORMAL;
    if (editor_pres_find(editor, buffer_id)) return EDITOR_MODE_PRES_NORMAL;
    if (editor_orgview_mode(editor, buffer_id) == EDITOR_ORG_VIEW_KANBAN) return EDITOR_MODE_KANBAN_NORMAL;
    if (editor_orgview_mode(editor, buffer_id) == EDITOR_ORG_VIEW_GANTT) return EDITOR_MODE_GANTT_NORMAL;
    return EDITOR_MODE_NORMAL;
}

// Every mode's handler; those still C++ (or needing C++ hosts) go
// through editor_view_host_mode_input.
static void view_mode_input(EditorState *editor) {
    switch (editor->mode_) {
        case EDITOR_MODE_MODEL3_D: editor_model3d_handle_input(editor); break;
        case EDITOR_MODE_CAD_SKETCH: editor_cad_sketch_handle_input(editor); break;
        case EDITOR_MODE_CAD: editor_cad_handle_input(editor); break;
        case EDITOR_MODE_VIEWER: editor_cad_viewer_handle_input(editor); break;
        case EDITOR_MODE_PDF:
        case EDITOR_MODE_PDF_NAV:
        case EDITOR_MODE_PDF_ANNOTATE: editor_pdf_handle_input(editor); break;
        case EDITOR_MODE_HTML: editor_html_handle_input(editor); break;
        case EDITOR_MODE_OFFICE_NORMAL: editor_office_handle_normal_input(editor); break;
        case EDITOR_MODE_OFFICE_INSERT: editor_office_handle_insert_input(editor); break;
        case EDITOR_MODE_OFFICE_VISUAL: editor_office_handle_visual_input(editor); break;
        case EDITOR_MODE_PRES_NORMAL: editor_pres_handle_normal_input(editor); break;
        case EDITOR_MODE_PRES_INSERT: editor_pres_handle_insert_input(editor); break;
        default: editor_view_host_mode_input(editor, editor->mode_); break;
    }
}

static int view_clamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// The wheel for every mode but the text buffer's.
static void view_mode_wheel(EditorState *editor, float dx, float dy) {
    const int buffer_id = editor_cur_pane(editor)->buffer_id;
    switch (editor->mode_) {
        case EDITOR_MODE_OFFICE_NORMAL:
        case EDITOR_MODE_OFFICE_VISUAL: editor_office_wheel(editor, dx, dy); break;
        case EDITOR_MODE_SHEET_NORMAL:
        case EDITOR_MODE_SHEET_VISUAL:
            editor_sheet_wheel(editor_sheet_find(editor, buffer_id), dx, dy, &editor->wheel_accum_sheet_row_,
                               &editor->wheel_accum_sheet_col_, EDITOR_WHEEL_LINES_PER_NOTCH, EDITOR_WHEEL_COLS_PER_NOTCH,
                               &editor->status_message_);
            break;
        case EDITOR_MODE_PRES_NORMAL:
        case EDITOR_MODE_PRES_INSERT: editor_pres_wheel(editor, dy); break;
        case EDITOR_MODE_PDF:
        case EDITOR_MODE_PDF_NAV:
        case EDITOR_MODE_PDF_ANNOTATE: editor_pdf_wheel(editor, dx, dy); break;
        case EDITOR_MODE_IMAGE: editor_image_wheel(editor_image_find(editor, buffer_id), dx, dy); break;
        case EDITOR_MODE_IMAGE_EDITOR: {
            ImageEditorSession *session = editor_imgedit_find(editor, buffer_id);
            if (session) editor_imgedit_wheel(session, dx, dy);
            break;
        }
        case EDITOR_MODE_MODEL3_D: editor_model3d_wheel(editor, dx, dy); break;
        // The wheel zooms a 3D view (as in the modeller next door).
        case EDITOR_MODE_CAD: editor_cad_zoom(editor, buffer_id, dy > 0.0f ? 1.1f : (dy < 0.0f ? 1.0f / 1.1f : 1.0f)); break;
        case EDITOR_MODE_VIEWER:
            editor_cad_viewer_zoom(editor, buffer_id, dy > 0.0f ? 1.1f : (dy < 0.0f ? 1.0f / 1.1f : 1.0f));
            break;
        case EDITOR_MODE_CAD_SKETCH: {
            // Zoom about the view centre.
            CadSketchSession *sketch = editor_cad_sketch_find(editor, buffer_id);
            if (sketch) {
                const double factor = (dy > 0.0f) ? 1.1 : (dy < 0.0f ? 1.0 / 1.1 : 1.0);
                double ppu = sketch->pixels_per_unit * factor;
                if (ppu < 0.5) ppu = 0.5;
                if (ppu > 4000.0) ppu = 4000.0;
                sketch->pixels_per_unit = ppu;
            }
            break;
        }
        case EDITOR_MODE_HTML: editor_html_wheel_scroll(editor, dx, dy); break;
        case EDITOR_MODE_TERMINAL: {
            // A program with mouse tracking on gets xterm wheel buttons
            // (64 up / 65 down) at the pointer's cell, unless Shift asks for
            // mep's own scrollback; otherwise the wheel moves scroll_offset
            // (+dy: it counts back from the live tail).
            EditorTerminalSession *sess = editor_term_find(editor, buffer_id);
            const bool shift = gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT);
            if (sess && sess->vterm && sess->cell_w > 0 && sess->cell_h > 0 &&
                vt_mouse_tracking(sess->vterm) != VT_MOUSE_OFF && !shift && dy != 0.0f) {
                const GfxVector2 m = gfx_get_mouse_position();
                const int col = view_clamp((int)((m.x - sess->grid_x) / sess->cell_w), 0, sess->grid_cols - 1);
                const int row = view_clamp((int)((m.y - sess->grid_y) / sess->cell_h), 0, sess->grid_rows - 1);
                const int notches = view_max(1, (int)roundf(fabsf(dy)));
                const int btn = dy > 0.0f ? 64 : 65;
                for (int i = 0; i < notches; i++) editor_term_send_mouse(sess, btn, col, row, true, false);
            } else if (sess && sess->vterm) {
                editor_term_scroll(sess, editor_view_wheel_steps(&editor->wheel_accum_term_, dy, EDITOR_WHEEL_LINES_PER_NOTCH));
            }
            break;
        }
        case EDITOR_MODE_SIDEBAR: editor_view_host_wheel_sidebar(editor, editor->focused_sidebar_id_, dy); break;
        case EDITOR_MODE_SIDEBAR_PANE:
            editor_view_host_wheel_sidebar(editor, act(editor, VIEW_A_SIDEBAR_FOR_PANE, buffer_id, 0), dy);
            break;
        default: break;
    }
}
