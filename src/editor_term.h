#ifndef MEP_EDITOR_TERM_H
#define MEP_EDITOR_TERM_H

#include "editor_theme.h"
#include "gfx/types.h"
#include "vterm.h"
#include "term_run_timer.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct EditorTerminalSession {
    int buffer_id;
    int job_id;
    Vt *vterm;
#ifdef __cplusplus
    mep_cxx::StrField title;
#else
    Str title;
#endif
    // Codex's prompt background is selected independently of the embedding
    // theme.  When enabled, DrawTerminalGrid leaves its ANSI backgrounds
    // transparent so the pane's theme background remains authoritative.
    bool ignore_ansi_backgrounds;
    // wasm build only: set by TerminalSpawn right after
    // mep_js_pty_connect_start() returns a slot id, cleared by
    // PollTerminals() once mep_js_pty_connect_status() reports ready or
    // failed. Writes/resizes sent while true are harmless no-ops (the
    // underlying WebSocket just isn't OPEN yet); output/exit polling is
    // skipped until it clears.
    bool connecting;
    bool exited;
    int exit_code;
    // Lines scrolled back from the live tail (0 = viewing the live
    // screen); Shift+PageUp/PageDown adjust this without leaving
    // Mode::Terminal or interrupting keystroke forwarding.
    int scroll_offset;
    int last_rows, last_cols;  // last size ResizePty/VTerm::Resize was called with

    // Live-grid pixel geometry, refreshed every frame by DrawPane on the
    // live-grid path. Lets HandleMouseWheel (editor.cpp) translate the
    // mouse position into a grid cell for wheel-forwarding without reaching
    // into main.cpp's per-frame globals; main.cpp's own mouse dispatch uses
    // its g_terminal_grid capture instead. cell_w/cell_h are the character
    // cell size; grid_x/grid_y the top-left pixel of cell (0,0).
    float grid_x, grid_y, cell_w, cell_h;
    int grid_cols, grid_rows;

    // Mouse text selection, in COMBINED-HISTORY coordinates: row indexes
    // the scrollback+live-grid continuum (the same space as
    // DrawTerminalGrid's combined_index), col is the grid column. Absolute
    // over history so the selection stays put as the view scrolls. anchor
    // is the fixed press point; head follows the drag. Inactive when
    // !sel_active.
    bool sel_active;
    int sel_anchor_row, sel_anchor_col;
    int sel_head_row, sel_head_col;

    // The elapsed-time readout for the last command mep ran here
    // (Editor::TerminalRunTimerStart): live while it runs, the total after.
    RunTimer run_timer;
} EditorTerminalSession;

EditorTerminalSession *editor_term_find(const struct EditorState *editor, int buffer_id);
EditorTerminalSession *editor_term_at(const struct EditorState *editor, size_t index);
size_t editor_term_count(const struct EditorState *editor);
void editor_term_store(struct EditorState *editor, EditorTerminalSession *session);
void editor_term_remove(struct EditorState *editor, int buffer_id);
void editor_term_free_all(struct EditorState *editor);

void editor_term_write(const EditorTerminalSession *session, StrView bytes);
int editor_term_paste(EditorTerminalSession *session, StrView text, bool clipboard);
void editor_term_resize(EditorTerminalSession *session, int rows, int cols);
void editor_term_scroll(EditorTerminalSession *session, int steps);
void editor_term_send_mouse(const EditorTerminalSession *session, int button, int col, int row, bool pressed, bool motion);
struct BufferCore;
typedef struct EditorTermReapOps {
    const struct BufferCore *(*buffer_at)(void *context, int buffer);
    void (*delete_buffer)(void *context, int buffer);
} EditorTermReapOps;
void editor_term_reap(struct EditorState *editor, const EditorTermReapOps *ops, void *context);
void editor_term_resize_backend(const EditorTerminalSession *session, int cols, int rows);
#ifdef __EMSCRIPTEN__
void editor_term_spawn_remote(struct EditorState *editor, EditorTerminalSession *session,
                              const char *const *argv, size_t argc);
void editor_term_poll_remote(struct EditorState *editor);
#else
void editor_term_spawn_native(struct EditorState *editor, EditorTerminalSession *session,
                              const char *const *argv, size_t argc, StrView agent_socket);
#endif

// Append the platform shell and command arguments to an empty list.
void editor_term_shell_argv(StrView command, StrList *argv);
typedef struct EditorTermOpenOps {
    int (*create_buffer)(void *context);
    void (*spawn)(void *context, EditorTerminalSession *session, const char *const *argv, size_t argc);
} EditorTermOpenOps;

void editor_term_open(struct EditorState *editor, const char *const *argv, size_t argc, StrView program, StrView title,
                      const EditorTermOpenOps *ops, void *context);
void editor_term_open_shell(struct EditorState *editor, StrView command, const EditorTermOpenOps *ops, void *context);
void editor_term_prepare(struct EditorState *editor, EditorTerminalSession *session,
                         int buffer_id, StrView program, StrView title);
void editor_term_activate(struct EditorState *editor, EditorTerminalSession *session);
void editor_term_session_init(EditorTerminalSession *session);
void editor_term_session_free(EditorTerminalSession *session);
void editor_term_session_move(EditorTerminalSession *target, EditorTerminalSession *source);
StrView editor_term_session_title(const EditorTerminalSession *session);
void editor_term_set_grid(EditorTerminalSession *session, float x, float y, float w, float h, int cols, int rows);
void editor_term_selection_press(EditorTerminalSession *session, int col, int row);
void editor_term_selection_drag(EditorTerminalSession *session, int col, int row);
bool editor_term_selection_release(EditorTerminalSession *session);
bool editor_term_selection_text(const EditorTerminalSession *session, Str *out);
VtMouseTracking editor_term_mouse_tracking(const EditorTerminalSession *session);
bool editor_term_timer_start(EditorTerminalSession *session, double now, StrView label);
void editor_term_timer_clear(EditorTerminalSession *session);
double editor_term_timer_elapsed(const EditorTerminalSession *session, double now);
bool editor_term_any_timer_active(const struct EditorState *editor);
void editor_term_timer_update(struct EditorState *editor, EditorTerminalSession *session, double now, int busy);
void editor_term_timer_text(const EditorTerminalSession *session, double now, Str *out, bool *running);

typedef enum EditorTermInput {
    EDITOR_TERM_IGNORE, EDITOR_TERM_SEND, EDITOR_TERM_NORMAL, EDITOR_TERM_PASTE, EDITOR_TERM_YANK
} EditorTermInput;

typedef void (*EditorTermActionFn)(void *context, EditorTerminalSession *session, EditorTermInput action);
typedef EditorTerminalSession *(*EditorTermEmbeddedFn)(void *context, int id);
void editor_term_handle_input(struct EditorState *editor, EditorTermEmbeddedFn embedded_session,
                              EditorTermActionFn dispatch, void *context);
void editor_term_input_frame(struct EditorState *editor, EditorTerminalSession *session, bool embedded,
                             EditorTermActionFn dispatch, void *context);
void editor_term_poll(struct EditorState *editor, double now);

EditorTermInput editor_term_key_input(struct EditorState *editor, EditorTerminalSession *session,
                                     GfxKey key, bool ctrl, bool shift, bool *flush_chord);
EditorTermInput editor_term_text_input(EditorTerminalSession *session, int codepoint, bool embedded);

typedef struct EditorTermColorRun {
    int row, begin, end;
    ThemeColor foreground;
} EditorTermColorRun;

typedef struct EditorTermSnapshot {
    StrList lines;
    struct { EditorTermColorRun *items; size_t len, cap; } colors;
    int cursor_row, cursor_col, scroll_row;
} EditorTermSnapshot;

// Build into a zero-initialized snapshot. Release it with editor_term_snapshot_free.
void editor_term_snapshot(const struct EditorState *editor, const EditorTerminalSession *session,
                          EditorTermSnapshot *out);
struct Pane;
void editor_term_enter_normal(struct EditorState *editor, EditorTerminalSession *session,
                              struct BufferCore *buffer, struct Pane *pane, int color_ns);
void editor_term_snapshot_free(EditorTermSnapshot *snapshot);

// Append terminal input to a caller-owned byte string.
void editor_term_encode_key(Str *out, GfxKey key, int codepoint, bool ctrl, bool shift, bool app_mode);
void editor_term_encode_mouse(Str *out, int button, int col, int row, bool pressed, bool motion, bool sgr);
void editor_term_encode_paste(Str *out, StrView text, bool bracketed);
void editor_term_copy_selection(Str *out, const Vt *terminal, int start_row, int start_col, int end_row, int end_col);

MEP_BEGIN_C_STRUCT_RETURNS
ThemeColor editor_term_resolve_color(const struct EditorState *editor, const VTermColor *color, bool foreground);
MEP_END_C_STRUCT_RETURNS

#ifdef __cplusplus
}
#endif

#endif
