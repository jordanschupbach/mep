// Pure-C core: src/editor_term.cpp translated (plans/PURE_C_SPRINT_PLAN.md S3,
// plans/pure_c_translation_brief.md) -- terminal panes (`:terminal`/`:term`,
// Part VI Phase 27+). The terminal itself is C (editor_term.c); these are the
// Editor-side forwards. Translated from the C++ as written; the C++ comments
// that explain behaviour are kept.

#include "editor.h"
#include "editor_internal.h"

#include <stdlib.h>

#include "agent_rpc.h"
#include "base/map.h"
#include "base/str.h"
#include "editor_mepml_runs.h"
#include "editor_register.h"
#include "editor_term.h"
#include "lua_bind_terminal.h"

// --- Terminal panes (`:terminal`/`:term`, Part VI Phase 27+) -------------

static int term_open_create_buffer(void *context) { return ed_create_empty_buffer((EditorState *)context); }

static void term_open_spawn(void *context, EditorTerminalSession *session, const char *const *argv, size_t argc) {
    ed_terminal_spawn((EditorState *)context, session, argv, argc);
}

const struct EditorTermOpenOps *ed_terminal_open_ops(void) {
    static const EditorTermOpenOps ops = {term_open_create_buffer, term_open_spawn};
    return &ops;
}

void ed_open_terminal_in_place(EditorState *e, StrView args) {
    editor_term_open_shell(e, args, ed_terminal_open_ops(), e);
}

void ed_open_terminal_in_place_argv(EditorState *e, const char *const *argv, size_t argc, StrView program,
                                    StrView title) {
    editor_term_open(e, argv, argc, program, title, ed_terminal_open_ops(), e);
}

void lua_terminal_open_shell(EditorState *editor, const char *command) {
    ed_open_terminal_in_place(editor, sv_from_cstr(command));
}

void lua_terminal_open_argv(EditorState *editor, const char *const *argv, size_t argc, StrView program,
                            const char *title) {
    ed_open_terminal_in_place_argv(editor, argv, argc, program, sv_from_cstr(title));
}

double lua_terminal_now(void) { return ed_internal_monotonic_seconds(); }

void ed_terminal_spawn(EditorState *e, EditorTerminalSession *sess, const char *const *argv, size_t argc) {
#if defined(__EMSCRIPTEN__)
    editor_term_spawn_remote(e, sess, argv, argc);
#else
    // mep::agent::SocketPath(): "" where the agent socket is not built
    // (agent_rpc.h's C++ shim: wasm and Windows).
    Str agent_socket = STR_INIT;
#if !defined(_WIN32)
    agent_rpc_socket_path(&agent_socket);
#endif
    editor_term_spawn_native(e, sess, argv, argc, str_view(&agent_socket));
    str_free(&agent_socket);
#endif
}

void ed_terminal_write(EditorState *e, const EditorTerminalSession *sess, StrView bytes) {
    (void)e;
    editor_term_write(sess, bytes);
}

void ed_poll_terminals(EditorState *e) { editor_term_poll(e, ed_internal_monotonic_seconds()); }

bool ed_terminal_run_timer_start(EditorState *e, int buffer_id, StrView label) {
    return editor_term_timer_start(ed_find_terminal(e, buffer_id), ed_internal_monotonic_seconds(), label);
}

void ed_terminal_run_timer_clear(EditorState *e, int buffer_id) { editor_term_timer_clear(ed_find_terminal(e, buffer_id)); }

Str ed_terminal_run_timer_text(EditorState *e, int buffer_id, bool *running) {
    Str text = STR_INIT;
    editor_term_timer_text(ed_get_terminal(e, buffer_id), ed_internal_monotonic_seconds(), &text, running);
    return text;
}

double ed_terminal_run_timer_elapsed(EditorState *e, int buffer_id) {
    return editor_term_timer_elapsed(ed_get_terminal(e, buffer_id), ed_internal_monotonic_seconds());
}

bool ed_terminal_run_timer_active(EditorState *e) { return editor_term_any_timer_active(e); }

static const BufferCore *reap_buffer_at(void *context, int buffer) {
    EditorState *editor = (EditorState *)context;
    if (buffer < 0 || (size_t)buffer >= editor->buffers_.len) return NULL;
    return ed_buffer_at(editor, (size_t)buffer);
}

static void reap_delete_buffer(void *context, int buffer) {
    ed_buffer_delete_by_id((EditorState *)context, buffer, /*force=*/true);
}

void ed_reap_exited_terminals(EditorState *e) {
    static const EditorTermReapOps ops = {reap_buffer_at, reap_delete_buffer};
    editor_term_reap(e, &ops, e);
}

EditorTerminalSession *ed_find_terminal(EditorState *e, int buffer_id) { return editor_term_find(e, buffer_id); }

bool ed_is_terminal_buffer(EditorState *e, int buffer_id) { return editor_term_find(e, buffer_id) != NULL; }

const EditorTerminalSession *ed_get_terminal(EditorState *e, int buffer_id) { return editor_term_find(e, buffer_id); }

bool ed_write_to_terminal_buffer(EditorState *e, int buffer_id, StrView text) {
    const EditorTerminalSession *sess = ed_find_terminal(e, buffer_id);
    if (!sess || sess->exited) return false;
    ed_terminal_write(e, sess, text);
    return true;
}

int ed_paste_to_terminal_buffer(EditorState *e, int buffer_id, StrView text) {
    return editor_term_paste(ed_find_terminal(e, buffer_id), text, false);
}

void ed_resize_terminal(EditorState *e, int buffer_id, int rows, int cols) {
    editor_term_resize(ed_find_terminal(e, buffer_id), rows, cols);
}

static EditorTerminalSession *term_input_embedded(void *context, int id) {
    EditorMepmlTermRun *run = editor_mepml_term_run((EditorState *)context, id);
    return run ? &run->sess : NULL;
}

static void term_input_dispatch(void *context, EditorTerminalSession *session, EditorTermInput action) {
    EditorState *editor = (EditorState *)context;
    switch (action) {
        case EDITOR_TERM_NORMAL: ed_enter_terminal_normal_mode(editor, session); break;
        case EDITOR_TERM_PASTE: ed_terminal_paste(editor, session); break;
        case EDITOR_TERM_YANK: ed_terminal_copy_selection(editor, session->buffer_id); break;
        default: break;
    }
}

void ed_handle_terminal_input(EditorState *e) { editor_term_handle_input(e, term_input_embedded, term_input_dispatch, e); }

// Default defers to mep's own active theme so a terminal pane still
// matches whatever colorscheme is active; Indexed covers both the classic
// 16-color ANSI palette (fixed, standard-ish xterm values) and the
// 16-255 6x6x6 color cube + grayscale ramp most modern CLI tools (ls
// --color, git, npm, ripgrep, ...) actually use; Rgb is 24-bit true color.
ThemeColor ed_resolve_v_term_color(EditorState *e, const VTermColor *c, bool is_fg) {
    return editor_term_resolve_color(e, c, is_fg);
}

// A *snapshot*, not a live view: VTerm's scrollback+grid is copied into
// CurPane()'s buffer once, here, rather than re-synced every frame while
// browsing. A live view would need to keep the user's cursor position
// meaningful across re-syncs as new output arrives and old scrollback
// rotates out from under it (VTerm caps scrollback at 5000 lines --
// vterm.h's kMaxScrollback) -- real surgery for comparatively little
// payoff here, and out of step with this codebase's explicit "does not
// attempt full Vim parity" scope (editor.h's own class comment). Ctrl-\ Ctrl-N
// again always re-snapshots, so "stale" is at most one chord away
// from "current".
//
// This is also what makes every other Normal-mode facility (hjkl/word
// motions, gg/G, Ctrl-W pane commands, Visual-mode selection + yank,
// search, marks, macros, `:` commands) work here for free: they all
// operate on Buffer::lines already, and after this call, CurPane()'s
// buffer genuinely contains the terminal's text as ordinary lines. See
// DrawPane (main.cpp) for the other half -- it renders this buffer
// normally instead of the live VTerm grid exactly while this state
// applies, and switches back to the live grid the instant it doesn't
// (mode_ != Mode::Normal, or focus moves to a different pane).
void ed_enter_terminal_normal_mode(EditorState *e, EditorTerminalSession *sess) {
    const int color_ns = ed_create_namespace(e, SV_LIT("terminal_normal_colors"));
    editor_term_enter_normal(e, sess, ed_buf(e), ed_cur_pane(e), color_ns);
}

void ed_send_terminal_mouse(EditorState *e, const EditorTerminalSession *sess, int button, int col, int row, bool pressed,
                            bool motion) {
    (void)e;
    editor_term_send_mouse(sess, button, col, row, pressed, motion);
}

bool ed_terminal_child_wants_mouse(EditorState *e, int buffer_id) {
    return editor_term_mouse_tracking(ed_find_terminal(e, buffer_id)) != VT_MOUSE_OFF;
}

bool ed_terminal_child_any_motion(EditorState *e, int buffer_id) {
    const VtMouseTracking tracking = editor_term_mouse_tracking(ed_find_terminal(e, buffer_id));
    return tracking == VT_MOUSE_BUTTON_EVENT || tracking == VT_MOUSE_ANY_MOTION;
}

void ed_send_terminal_mouse_at(EditorState *e, int buffer_id, int button, int col, int row, bool pressed, bool motion) {
    EditorTerminalSession *sess = ed_find_terminal(e, buffer_id);
    if (sess && !sess->exited) ed_send_terminal_mouse(e, sess, button, col, row, pressed, motion);
}

void ed_set_terminal_grid_geometry(EditorState *e, int buffer_id, float grid_x, float grid_y, float cell_w, float cell_h,
                                   int cols, int rows) {
    EditorTerminalSession *sess = ed_find_terminal(e, buffer_id);
    if (!sess) return;
    editor_term_set_grid(sess, grid_x, grid_y, cell_w, cell_h, cols, rows);
}

void ed_terminal_scroll_to_live(EditorState *e, int buffer_id) {
    EditorTerminalSession *sess = ed_find_terminal(e, buffer_id);
    if (sess) sess->scroll_offset = 0;
}

void ed_terminal_selection_press(EditorState *e, int buffer_id, int grid_col, int grid_row) {
    EditorTerminalSession *sess = ed_find_terminal(e, buffer_id);
    if (sess) editor_term_selection_press(sess, grid_col, grid_row);
}

void ed_terminal_selection_drag(EditorState *e, int buffer_id, int grid_col, int grid_row) {
    EditorTerminalSession *sess = ed_find_terminal(e, buffer_id);
    if (sess) editor_term_selection_drag(sess, grid_col, grid_row);
}

bool ed_terminal_selection_release(EditorState *e, int buffer_id) {
    EditorTerminalSession *sess = ed_find_terminal(e, buffer_id);
    if (!sess || !editor_term_selection_release(sess)) return false;
    ed_terminal_copy_selection(e, buffer_id);
    return true;
}

// `registers_[name]`: the register, created (empty) when missing.
static Register *register_slot(EditorState *e, char name) {
    bool added = false;
    Register **slot = (Register **)intmap_put(&e->registers_, (uint64_t)(unsigned char)name, &added);
    if (added) {
        *slot = (Register *)calloc(1, sizeof **slot);
        editor_register_init(*slot);
    }
    return *slot;
}

void ed_terminal_copy_selection(EditorState *e, int buffer_id) {
    Str selected = STR_INIT;
    if (!editor_term_selection_text(ed_find_terminal(e, buffer_id), &selected)) {
        str_free(&selected);
        return;
    }
    Register *unnamed = register_slot(e, '"');
    str_set(&unnamed->text, str_view(&selected));
    unnamed->linewise = false;
    unnamed->blockwise = false;
    str_free(&selected);
    ed_sync_unnamed_to_system_clipboard(e);
}

void ed_terminal_paste(EditorState *e, EditorTerminalSession *sess) {
    Str text = ed_register_text_for_paste(e, '"');
    editor_term_paste(sess, str_view(&text), true);
    str_free(&text);
}

void ed_terminal_paste_by_id(EditorState *e, int buffer_id) {
    EditorTerminalSession *sess = ed_find_terminal(e, buffer_id);
    if (sess) ed_terminal_paste(e, sess);
}

void ed_wheel_scroll_terminal(EditorState *e, float dy) {
    EditorTerminalSession *sess = ed_find_terminal(e, ed_cur_pane(e)->buffer_id);
    if (!sess || !sess->vterm) return;
    // scroll_offset counts lines *back* from the live tail (0 = live), the
    // opposite sense of every other content type's forward-increasing
    // scroll position above -- so unlike them, this uses +dy directly:
    // scrolling up increases scroll_offset (further into history),
    // scrolling down decreases it (back toward the live tail). Mirrors
    // Shift+PageUp/PageDown's own direction (HandleTerminalInput).
    int steps = ed_wheel_steps(e, &e->wheel_accum_term_, dy, ED_INTERNAL_WHEEL_LINES_PER_NOTCH);
    editor_term_scroll(sess, steps);
}
