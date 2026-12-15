#ifndef MEP_EDITOR_MEPML_RUNS_H
#define MEP_EDITOR_MEPML_RUNS_H

// Programs running in a terminal inside a mepml block's results
// (editor_mepml_runs.c): `exec` blocks, results=exec programs and shell
// blocks with results=terminal. They belong to a block, not to a buffer of
// their own, so nothing that treats a terminal buffer specially
// (IsTerminalBuffer, ReapExitedTerminals) sees them. The runs live in
// EditorMepmlStyles (`terms`, boxed, by ascending id); run ids share
// EditorState::next_mepml_term_ with the GUI runs (still C++).

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "editor_mepml.h"
#include "editor_exec_state.h"
#include "editor_term.h"
#include "gui_embed.h"
#include "mepml_doc.h"

#ifdef __cplusplus
extern "C" {
#endif

struct EditorState;

typedef struct EditorMepmlTermRun {
    int id;
    EditorTerminalSession sess;
    double started_at;  // editor_mepml_run_clock seconds, including babel preparation when supplied
    int buffer_id;
    Str code;            // the block's command: finds the block again after edits
    int fence_row;       // last known (the scan keeps it current)
    int results_end;
    int rows, cols;
    int stops;           // stop requests so far (the second one kills outright)
    // A full-screen program's last frame (its alternate screen, which is
    // gone once it exits): the results if its main screen is empty.
    StrList alt_snapshot;
    StrList temp_files;  // results=exec: the program's source/binary
} EditorMepmlTermRun;

// A monotonic clock in seconds (std::chrono::steady_clock's).
double editor_mepml_run_clock(void);
// The runs: by id (NULL when there is none), and in id order.
EditorMepmlTermRun *editor_mepml_term_run(const struct EditorState *editor, int run_id);
size_t editor_mepml_term_count(const struct EditorState *editor);
EditorMepmlTermRun *editor_mepml_term_at(const struct EditorState *editor, size_t index);
// Frees them (with the style state; the processes are left alone).
void editor_mepml_terms_free(EditorMepmlStyles *s);

// Which blocks run in a terminal, and with what: `exec` (the body is a
// command line), or a shell block with results=terminal (its body is the
// script) -- both handed to that shell with -c. *shell replaced.
bool editor_mepml_terminal_shell_for(const MepmlBlock *b, Str *shell);
// The block's integer option `name` (lowercase; matched without case), or `fallback`.
int editor_mepml_int_option(const MepmlBlock *b, const char *name, int fallback);
// The code block a run belongs to: the one with its command whose fence is
// nearest where the run last saw it (edits above move it). NULL: none.
const MepmlBlock *editor_mepml_block_for_run(const MepmlDocument *doc, StrView code, int fence_row);
// "mepml: block at line N <outcome> after S s" (replacing *out).
void editor_mepml_run_finished(int fence_row, double started_at, StrView outcome, Str *out);
// A terminal's screen as lines of text, leading and trailing blank lines dropped (appended).
void editor_mepml_screen_text(const Vt *vt, StrList *out);

// Runs block `fence_row` of buffer `buffer_id` in a terminal inside its
// results (Editor::MepmlTerminalStart): `argv` the prepared program (NULL:
// the block's own command in its shell); `temp_files` removed once it has
// run (or now, when it does not start); `started_at` <= 0: now. The run's
// id, or -1 (the status line says why).
int editor_mepml_terminal_start(struct EditorState *editor, int buffer_id, int fence_row, const StrList *argv,
                                const StrList *temp_files, double started_at);
// Stops terminal run `run_id` (politely, then outright); false when there is no such run.
bool editor_mepml_terminal_stop(struct EditorState *editor, int run_id);
// The live terminal run of buffer `buffer_id` whose block or results hold `row`, or -1.
int editor_mepml_terminal_run_at(const struct EditorState *editor, int buffer_id, int row);
// The keyboard goes to run `run_id` (Mode::Terminal); false when it is not running.
bool editor_mepml_terminal_focus(struct EditorState *editor, int run_id);
// The terminal run of buffer `buffer_id`'s block at `fence_row` running `code`, or -1.
int editor_mepml_terminal_at_fence(const struct EditorState *editor, int buffer_id, int fence_row, StrView code);
// Once a frame: a finished run's screen becomes its block's results.
void editor_mepml_terminals_tick(struct EditorState *editor);

// --- GUI runs (editor_mepml_guis.c) ---
// A program whose own window is shown inside a block's results (exec-gui
// blocks, results=exec-gui programs), or a results=web page / web app in
// mep's own web view. Run ids share EditorState::next_mepml_term_ with
// the terminal runs; EditorState::mepml_gui_focus_ is the run holding the
// keyboard.
typedef struct EditorMepmlGuiRun {
    int id;
    GuiEmbedApp *app;    // owned
    double started_at;   // 0 once its end was reported (a web app's server)
    int buffer_id;
    Str code;            // finds the block again after edits
    int fence_row;
    int results_end;
    int rows, cols;
    Str label;           // the command, for "starting ..."
    bool web;            // results=web: stopping is how it normally ends
    Str snapshot_path;   // where its last picture is saved (absolute), "" = nowhere
    Str snapshot_ref;    // ... and how the results name it
    StrList temp_files;
    GuiEmbedRect placed;            // this frame's area (a click outside it takes the keyboard back)
    EditorEmbeddedPointer pointer;  // (a window mep draws itself)
    // results=web shown in mep's own web view: the view (owned by `app`),
    // and the server whose address it waits for.
    GuiEmbedWindow *web_view;
    int server_job;       // job id, 0 = none (or ended)
    bool server_url;      // the view was pointed at the address it printed
    Str server_failure;   // why the page never showed ("" = it did, or still might)
    StrList server_log;   // what the server printed (the last 200 lines)
} EditorMepmlGuiRun;

// The runs: by id (NULL when there is none), and in id order.
EditorMepmlGuiRun *editor_mepml_gui_run(const struct EditorState *editor, int run_id);
size_t editor_mepml_gui_count(const struct EditorState *editor);
EditorMepmlGuiRun *editor_mepml_gui_at(const struct EditorState *editor, size_t index);
// Frees every run (their windows let go, programs killed). Called from
// ~Editor, before the backend goes.
void editor_mepml_guis_free(struct EditorState *editor);

// The block's picture name: its code hashed (FNV-1a), as 8 hex digits.
void editor_mepml_gui_code_hash(StrView code, char out[9]);
// Where a program window's picture is kept: file= (relative to the
// document), else beside the document under a name its code decides.
// `*ref` is how the results name it, `*path` where it is (absolute,
// lexically normal). `doc_file` is absolute.
void editor_mepml_gui_snapshot_paths(const MepmlBlock *b, StrView doc_file, Str *ref, Str *path);
// The height of the PNG at `path` from its IHDR, 0 when there is no readable one.
int editor_mepml_gui_png_height(const char *path);
// Whether the picture already at `path` shows more of the window than a
// clipped `snap` does (only a clipped one can lose that way).
bool editor_mepml_gui_keep_picture_on_disk(const GuiEmbedSnapshot *snap, const char *path);
// Writes `snap` as a PNG to `path`; false when it could not be encoded or written.
bool editor_mepml_gui_save_snapshot(const GuiEmbedSnapshot *snap, const char *path);

// Starts block `fence_row` of buffer `buffer_id` with its window inside its
// results (Editor::MepmlGuiStart / MepmlWebStart): `argv` the prepared
// program (NULL: the block's own command, with /bin/sh -c); `web_url`
// non-NULL shows a web view instead (loading *web_url, or the first
// address `server_argv` prints). The run's id, or -1 (the status line
// says why).
int editor_mepml_gui_start(struct EditorState *editor, int buffer_id, int fence_row, const StrList *argv,
                           const StrList *temp_files, const StrView *web_url, const StrList *server_argv, double started_at);
int editor_mepml_web_start(struct EditorState *editor, int buffer_id, int fence_row, StrView url, const StrList *server_argv,
                           const StrList *temp_files, double started_at);
// What the draw needs (Editor::MepmlGuiViewOf); false when there is no such run. *status replaced.
bool editor_mepml_gui_view_of(struct EditorState *editor, int run_id, int *cols, bool *shown, bool *focused, Str *status);
void editor_mepml_gui_place(struct EditorState *editor, int run_id, GuiEmbedRect full, GuiEmbedRect clip);
GuiEmbedApp *editor_mepml_gui_app_of(const struct EditorState *editor, int run_id);
// Once a frame, after drawing / before it (Editor::MepmlGuisEndFrame / MepmlGuisTick).
void editor_mepml_guis_end_frame(struct EditorState *editor);
void editor_mepml_guis_tick(struct EditorState *editor);
// The web address a server's output line names: its first http:// or
// https:// address, up to a blank, quote or angle bracket, trailing
// punctuation (. , ; ) ]) dropped. False when it names none.
bool editor_mepml_web_address(StrView line, StrView *url);
// A web run's server printed `line` / ended.
void editor_mepml_web_server_line(struct EditorState *editor, int run_id, StrView line);
void editor_mepml_web_server_exit(struct EditorState *editor, int run_id, int code);
// Stops run `run_id`, a GUI one (asked to close, then stopped, then
// killed) or a terminal one; false when there is no such run.
bool editor_mepml_run_stop(struct EditorState *editor, int run_id);
// The live run (terminal first, then GUI) of buffer `buffer_id` whose block or results hold `row`, or -1.
int editor_mepml_run_at_row(const struct EditorState *editor, int buffer_id, int row);
// The keyboard goes to run `run_id` (a GUI run's window, or a terminal).
bool editor_mepml_run_focus(struct EditorState *editor, int run_id);
// The run (terminal or GUI) of buffer `buffer_id`'s block at `fence_row` running `code`, or -1.
int editor_mepml_run_at_fence(const struct EditorState *editor, int buffer_id, int fence_row, StrView code);

// The current buffer's document as an export tagged `tags` sees it
// (Editor::MepmlParseForExport): a GUI block whose program still runs has
// a picture of its window for results (taken now, else the one on disk).
void editor_mepml_parse_for_export(struct EditorState *editor, const StrList *tags, MepmlDocument *out);

// --- Host (editor_mepml.cpp) ---
// The windowing backend (created first when `create`; NULL when it does not exist and !create).
GuiEmbedBackend *editor_mepml_host_gui_backend(struct EditorState *editor, bool create);
// A new web view themed like :Browser's own page (NULL with *why set when there is none).
GuiEmbedWindow *editor_mepml_host_create_web_view(struct EditorState *editor, Str *why);
// Editor::ExecAppsTick.
void editor_mepml_host_exec_apps_tick(struct EditorState *editor, bool allow_unowned);
// Editor::RunReservedChord.
void editor_mepml_host_run_reserved_chord(struct EditorState *editor, StrView key, unsigned mods);
// The inline-image cache's copy of `path` is stale (InvalidateOrgInlineImageTexture).
void editor_mepml_host_invalidate_image(StrView path);
// The theme's colour of highlight group `name` (Editor::ResolveHighlight), as rgb.
void editor_mepml_host_highlight_rgb(const struct EditorState *editor, const char *name, unsigned char rgb[3]);
// The active workspace's root (replacing *out).
void editor_mepml_host_active_root(const struct EditorState *editor, Str *out);
// Editor::Notify (`warn`: NotifyLevel::Warn, else Info).
void editor_mepml_host_notify(struct EditorState *editor, StrView text, bool warn);

#ifdef __cplusplus
}
#endif

#endif
