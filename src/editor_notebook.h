#ifndef MEP_EDITOR_NOTEBOOK_H
#define MEP_EDITOR_NOTEBOOK_H

// One open notebook's side model (.ipynb or .Rmd), keyed by buffer id and
// boxed in EditorState::notebooks_ (an IntMap of NotebookSession *).
// Unlike a sheet this is NOT the document's storage: the buffer's own
// lines are the cell sources (percent format for .ipynb; the file itself
// for .Rmd), so ordinary text editing, undo and search apply. This holds
// what the text can't -- outputs, execution counts, ids, metadata
// (NbDoc) -- plus the kernels and their run queue. `spans` and
// `trailing_slots` are a per-frame cache rebuilt from the text
// (editor_notebook_refresh, called before the pane draws) so the row
// loop, its cursor lookup and scroll-follow all read one agreed "output
// block height after row R" answer -- the invariant org inline images are
// under, table-driven.
//
// Shared with C++ as one struct (C_MIGRATION_PLAN.md, pattern 2).

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"
#include "editor_buffer_core.h"
#include "notebook_doc.h"

#ifdef __cplusplus
enum class NotebookFormat : int { Ipynb, Rmd };
#define MEP_NB_SESSION_FIELD(cxx, c) cxx
#else
#define MEP_NB_SESSION_FIELD(cxx, c) c
#endif

// One kernel process of a session (Python, protocol, R or per-cell script).
typedef struct NotebookKernelProc {
    int job;  // JobManager id; 0 = none
    int generation;
    bool ready;
    MEP_NB_SESSION_FIELD(mep_cxx::StrField, Str) status;      // "not started" until spawned
    MEP_NB_SESSION_FIELD(mep_cxx::StrField, Str) version;     // the interpreter's own version, from its "ready" message
    MEP_NB_SESSION_FIELD(mep_cxx::StrField, Str) last_error;  // last kernel-level stderr line / spawn failure, for the status line
    MEP_NB_SESSION_FIELD(mep_cxx::StrField, Str) spawn_path;  // $PATH it was started under
} NotebookKernelProc;

typedef struct NotebookKernelEntry {
    MEP_NB_SESSION_FIELD(mep_cxx::StrField, Str) name;
    NotebookKernelProc proc;
} NotebookKernelEntry;

// Kernels by name, kept sorted (the order std::map gave).
typedef struct NotebookKernelTable {
    NotebookKernelEntry *items;
    size_t len, cap;
#ifdef __cplusplus
    size_t size() const { return len; }
    bool empty() const { return len == 0; }
    const NotebookKernelEntry *begin() const { return items; }
    const NotebookKernelEntry *end() const { return items + len; }
    NotebookKernelEntry *begin() { return items; }
    NotebookKernelEntry *end() { return items + len; }
#endif
} NotebookKernelTable;

typedef ARRAY(int) NotebookRunQueue;

typedef struct NotebookSession {
    int buffer_id;
    // Ipynb: the buffer is percent-format text standing in for the JSON
    // file. Rmd: the buffer IS the file (saved verbatim); cells are its
    // knitr chunks, and outputs persist only to a cache outside it.
    MEP_NB_SESSION_FIELD(NotebookFormat, NbFormat) format;
    NbDoc doc;
    MEP_NB_SESSION_FIELD(mep_cxx::ListField<NbCellSpan>, NbSpanArray) spans;
    IntMap trailing_slots;  // row -> output slots hanging under it (int values)
    int next_uid;
    NotebookKernelTable kernels;
    int spawn_generation;
    MEP_NB_SESSION_FIELD(mep_cxx::ListField<int>, NotebookRunQueue) run_queue;  // cell uids waiting to run
    int running_uid;                                                     // cell whose reply is in flight, 0 = idle
    MEP_NB_SESSION_FIELD(mep_cxx::StrField, Str) running_kernel;         // its kernel's name
    int running_request_id;
    int running_job;  // Script mode: the per-cell process; 0 for a protocol kernel's request
    int next_request_id;
    int next_execution_count;
#ifdef __cplusplus
    using KernelProc = NotebookKernelProc;
    // Created and freed by editor_notebook_* only (boxed in EditorState).
    NotebookSession() = delete;
    NotebookSession(const NotebookSession &) = delete;
    NotebookSession &operator=(const NotebookSession &) = delete;
    ~NotebookSession() = delete;
#endif
} NotebookSession;

#undef MEP_NB_SESSION_FIELD

struct EditorState;

#ifdef __cplusplus
extern "C" {
#endif

// -- Sessions --
NotebookSession *editor_notebook_find(const struct EditorState *editor, int buffer_id);
/** @brief A new session for `buffer_id` holding `doc` (taken; left initialised and empty). */
NotebookSession *editor_notebook_create(struct EditorState *editor, int buffer_id, NbFormat format, NbDoc *doc);
void editor_notebook_remove(struct EditorState *editor, int buffer_id);
void editor_notebook_free_all(struct EditorState *editor);
size_t editor_notebook_count(const struct EditorState *editor);
NotebookSession *editor_notebook_at(const struct EditorState *editor, size_t index);

// -- Kernel table and run queue --
NotebookKernelProc *editor_notebook_kernel_find(NotebookSession *sess, StrView name);
/** @brief The kernel `name`, added ("not started") when absent. */
NotebookKernelProc *editor_notebook_kernel_ensure(NotebookSession *sess, StrView name);
void editor_notebook_kernels_clear(NotebookSession *sess);
void editor_notebook_queue_pop(NotebookSession *sess);

// -- The per-frame cache --
/** @brief Re-scans the cell spans from `lines` (percent markers, or knitr chunks for .Rmd). */
void editor_notebook_scan(NotebookSession *sess, const StrList *lines);
/**
 * @brief Re-reads cell sources and types from `lines` into the model
 * (the full sync run and save need).
 */
void editor_notebook_sync(NotebookSession *sess, const StrList *lines);
/**
 * @brief The cheap per-frame refresh: spans, a full sync only when the cell
 * count changed, else just cell-type changes (a cell leaving Code drops
 * its outputs).
 */
void editor_notebook_refresh_cells(NotebookSession *sess, const StrList *lines);
/** @brief Rebuilds trailing_slots: each code cell's output block under its last non-blank body row (or .Rmd closing fence). */
void editor_notebook_rebuild_slots(NotebookSession *sess, const StrList *lines, double char_aspect);
int editor_notebook_trailing_slots(const struct EditorState *editor, int buffer_id, int row);

// -- Kernels and runs (each as the editor's Notebook* method of the same name) --
typedef ARRAY(NbKernelSpec) NbKernelSpecArray;
void editor_notebook_specs_free(NbKernelSpecArray *specs);
/** @brief Full re-attach from the buffer text: spans, sources/types, .Rmd kernels, slot cache. */
void editor_notebook_sync_text(struct EditorState *editor, NotebookSession *sess);
void editor_notebook_apply_rmd_kernels(struct EditorState *editor, NotebookSession *sess);
void editor_notebook_rebuild_slot_cache(struct EditorState *editor, NotebookSession *sess);
NotebookSession *editor_notebook_refresh(struct EditorState *editor, int buffer_id);
NotebookKernelProc *editor_notebook_ensure_kernel(struct EditorState *editor, NotebookSession *sess, StrView kernel_name);
void editor_notebook_pump(struct EditorState *editor, NotebookSession *sess);
void editor_notebook_fail_running_cell(NbCell *cell, StrView reason);
void editor_notebook_fail_running(NotebookSession *sess, StrView reason);
void editor_notebook_finish_running(struct EditorState *editor, NotebookSession *sess, NbCell *cell);
bool editor_notebook_run_cell(struct EditorState *editor, int buffer_id, int cell_index);
void editor_notebook_run_all(struct EditorState *editor, int buffer_id);
void editor_notebook_interrupt(struct EditorState *editor, int buffer_id);
void editor_notebook_restart_kernel(struct EditorState *editor, int buffer_id);
void editor_notebook_kill_kernels(NotebookSession *sess);
void editor_notebook_clear_outputs(struct EditorState *editor, int buffer_id, int cell_index);
void editor_notebook_close_session(struct EditorState *editor, int buffer_id);
/** @brief The kernel a cell runs on: its own, else the notebook default (appended to `out`). */
void editor_notebook_cell_kernel_name(struct EditorState *editor, const NotebookSession *sess, const NbCell *cell, Str *out);

// -- Files --
/** @brief Writes an .Rmd's output cache (or removes it when there is nothing to keep). */
void editor_notebook_write_cache(struct EditorState *editor, int buffer_id);
/** @brief Writes an .Rmd chunk's plots where knitr would (fig.path), dropping ones a previous run drew and this one did not. */
void editor_notebook_export_figures(struct EditorState *editor, NotebookSession *sess, const NbCell *cell);
/** @brief Serialises an .ipynb to `path` (native builds); false with *error set. */
bool editor_notebook_save(struct EditorState *editor, int buffer_id, const char *path, Str *error);

// -- Cell structure edits, all on the current pane's buffer (undoable line splices) --
int editor_notebook_insert_cell(struct EditorState *editor, int cell_index, bool below, NbCellType type);
int editor_notebook_insert_rmd_chunk(struct EditorState *editor, int cell_index, bool below);
void editor_notebook_delete_cell(struct EditorState *editor, int cell_index);
void editor_notebook_set_cell_type(struct EditorState *editor, int cell_index, NbCellType type);
void editor_notebook_move_cell(struct EditorState *editor, int cell_index, int delta);
bool editor_notebook_goto_cell(struct EditorState *editor, int cell_index);

// -- Host (the C++ editor, in editor_notebook.cpp until it is C) --
int editor_notebook_host_current_buffer(const struct EditorState *editor);
/** @brief Replaces rows [start,end) of the current buffer with `lines` (one undoable edit). */
void editor_notebook_host_replace_lines(struct EditorState *editor, int start, int end, const StrList *lines);
void editor_notebook_host_cursor(const struct EditorState *editor, int *row, int *col);
/** @brief Moves the current pane's cursor; `clamp` then clamps it to the buffer as ClampCursor does. */
void editor_notebook_host_set_cursor(struct EditorState *editor, int row, int col, bool clamp);
/** @brief The runnable (or, `configured`, every configured) kernel spec, as C copies the caller frees. */
void editor_notebook_host_kernels(const struct EditorState *editor, bool configured, NbKernelSpecArray *out);
const char *editor_notebook_host_python(const struct EditorState *editor);
/** @brief The kernel's working directory: the notebook's own, else the workspace root (appended). */
void editor_notebook_host_cwd(struct EditorState *editor, int buffer_id, Str *out);
/** @brief The buffer's lines, NULL for no such buffer. */
const StrList *editor_notebook_host_lines(struct EditorState *editor, int buffer_id);
double editor_notebook_host_char_aspect(const struct EditorState *editor);
/** @brief An .Rmd chunk's figure path prefix (knitr's fig.path + label + "-"), appended; nothing when figures are off. */
void editor_notebook_host_figure_base(struct EditorState *editor, int buffer_id, int cell_index, Str *out);
/** @brief Where an .Rmd's outputs are cached (by its absolute path), appended; nothing for an unnamed buffer. */
void editor_notebook_host_cache_path(const struct EditorState *editor, int buffer_id, Str *out);
void editor_notebook_host_mark_modified(struct EditorState *editor, int buffer_id);

#ifdef __cplusplus
}
#endif

#endif  // MEP_EDITOR_NOTEBOOK_H
