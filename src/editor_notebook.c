// Notebook panes' session store, kernel table, run queue and the
// per-frame cell/slot cache (editor_notebook.h). Kernel processes, cell
// runs and the cell-structure edits are the editor's
// (src/pure_c/editor_notebook_impl.c).

#include "editor_notebook.h"

#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "editor_state.h"

// --- Sessions -----------------------------------------------------------------------

NotebookSession *editor_notebook_find(const EditorState *editor, int buffer_id) {
    NotebookSession **slot = intmap_get(&editor->notebooks_, (uint64_t)buffer_id);
    return slot ? *slot : NULL;
}

size_t editor_notebook_count(const EditorState *editor) { return intmap_len(&editor->notebooks_); }

NotebookSession *editor_notebook_at(const EditorState *editor, size_t index) {
    NotebookSession **slot = intmap_value_at(&editor->notebooks_, index);
    return slot ? *slot : NULL;
}

static void kernel_proc_free(NotebookKernelProc *k) {
    str_free(&k->status);
    str_free(&k->version);
    str_free(&k->last_error);
    str_free(&k->spawn_path);
}

void editor_notebook_kernels_clear(NotebookSession *sess) {
    for (size_t i = 0; i < sess->kernels.len; i++) {
        str_free(&sess->kernels.items[i].name);
        kernel_proc_free(&sess->kernels.items[i].proc);
    }
    sess->kernels.len = 0;
}

static void free_session(NotebookSession *s) {
    nb_doc_free(&s->doc);
    nb_spans_free(&s->spans);
    intmap_free(&s->trailing_slots);
    editor_notebook_kernels_clear(s);
    free(s->kernels.items);
    array_free(&s->run_queue);
    str_free(&s->running_kernel);
    free(s);
}

NotebookSession *editor_notebook_create(EditorState *editor, int buffer_id, NbFormat format, NbDoc *doc) {
    NotebookSession *s = (NotebookSession *)xmalloc(sizeof *s);
    memset(s, 0, sizeof *s);
    s->buffer_id = buffer_id;
    s->format = format;
    s->doc = *doc;
    nb_doc_init(doc);
    intmap_init(&s->trailing_slots, sizeof(int));
    s->next_uid = 1;
    s->next_request_id = 1;
    s->next_execution_count = 1;
    IntMap *map = &editor->notebooks_;
    if (!map->core.value_size) intmap_init(map, sizeof(NotebookSession *));
    bool added;
    NotebookSession **slot = intmap_put(map, (uint64_t)buffer_id, &added);
    if (!added) free_session(*slot);
    *slot = s;
    return s;
}

void editor_notebook_remove(EditorState *editor, int buffer_id) {
    NotebookSession *s = NULL;
    if (intmap_remove(&editor->notebooks_, (uint64_t)buffer_id, &s)) free_session(s);
}

void editor_notebook_free_all(EditorState *editor) {
    IntMap *map = &editor->notebooks_;
    for (size_t i = 0; i < intmap_len(map); i++) free_session(*(NotebookSession **)intmap_value_at(map, i));
    intmap_free(map);
    strmap_free(&editor->notebook_exported_figures_);
}

// --- Kernel table and run queue -------------------------------------------------------

// The first entry whose name is not less than `name` (byte order, as std::map<std::string>).
static size_t kernel_lower_bound(const NotebookSession *sess, StrView name) {
    size_t lo = 0, hi = sess->kernels.len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (sv_cmp(str_view(&sess->kernels.items[mid].name), name) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

NotebookKernelProc *editor_notebook_kernel_find(NotebookSession *sess, StrView name) {
    const size_t i = kernel_lower_bound(sess, name);
    if (i < sess->kernels.len && sv_eq(str_view(&sess->kernels.items[i].name), name)) return &sess->kernels.items[i].proc;
    return NULL;
}

NotebookKernelProc *editor_notebook_kernel_ensure(NotebookSession *sess, StrView name) {
    const size_t i = kernel_lower_bound(sess, name);
    if (i < sess->kernels.len && sv_eq(str_view(&sess->kernels.items[i].name), name)) return &sess->kernels.items[i].proc;
    NotebookKernelEntry e;
    memset(&e, 0, sizeof e);
    e.name = str_from(name);
    e.proc.status = str_from(sv_from_cstr("not started"));
    array_insert(&sess->kernels, i, e);
    return &sess->kernels.items[i].proc;
}

void editor_notebook_queue_pop(NotebookSession *sess) {
    if (sess->run_queue.len) array_remove(&sess->run_queue, 0);
}

// --- The per-frame cache ---------------------------------------------------------------

static StrView *line_views(const StrList *lines) {
    StrView *v = (StrView *)xmalloc((lines->len ? lines->len : 1) * sizeof *v);
    for (size_t i = 0; i < lines->len; i++) v[i] = str_view(&lines->items[i]);
    return v;
}

void editor_notebook_scan(NotebookSession *sess, const StrList *lines) {
    StrView *v = line_views(lines);
    nb_spans_free(&sess->spans);
    if (sess->format == NB_FORMAT_RMD) nb_scan_rmd_chunks(v, lines->len, &sess->spans);
    else nb_scan_cells(v, lines->len, &sess->spans);
    free(v);
}

void editor_notebook_sync(NotebookSession *sess, const StrList *lines) {
    editor_notebook_scan(sess, lines);
    StrView *v = line_views(lines);
    nb_sync_from_lines(&sess->doc, v, lines->len, sess->spans.items, sess->spans.len, &sess->next_uid);
    free(v);
}

void editor_notebook_refresh_cells(NotebookSession *sess, const StrList *lines) {
    editor_notebook_scan(sess, lines);
    if (sess->spans.len != sess->doc.cells.len) {
        StrView *v = line_views(lines);
        nb_sync_from_lines(&sess->doc, v, lines->len, sess->spans.items, sess->spans.len, &sess->next_uid);
        free(v);
        return;
    }
    // Same cell count: sources are only re-read on run/save (joining every
    // body each frame is needless), but a marker edit that changed a
    // cell's *type* has to land now -- it decides whether the cell has an
    // output block at all, and a cell leaving Code drops its outputs
    // exactly as a full sync would.
    for (size_t i = 0; i < sess->spans.len; i++) {
        NbCell *cell = &sess->doc.cells.items[i];
        if (cell->type == sess->spans.items[i].type) continue;
        cell->type = sess->spans.items[i].type;
        if (cell->type != NB_CELL_CODE) {
            for (size_t k = 0; k < cell->outputs.len; k++) nb_output_free(&cell->outputs.items[k]);
            cell->outputs.len = 0;
            cell->execution_count = -1;
        }
    }
}

static void add_slots(IntMap *map, int row, int slots) {
    bool added;
    int *v = intmap_put(map, (uint64_t)(int64_t)row, &added);
    if (added) *v = 0;
    *v += slots;
}

static bool blank_line(const Str *line) {
    for (size_t i = 0; i < line->len; i++)
        if (line->ptr[i] != ' ' && line->ptr[i] != '\t' && line->ptr[i] != '\r') return false;
    return true;
}

void editor_notebook_rebuild_slots(NotebookSession *sess, const StrList *lines, double char_aspect) {
    intmap_clear(&sess->trailing_slots);
    const int line_count = (int)lines->len;
    const size_t n = sess->spans.len < sess->doc.cells.len ? sess->spans.len : sess->doc.cells.len;
    for (size_t i = 0; i < n; i++) {
        const int slots = nb_cell_output_slots(&sess->doc.cells.items[i], char_aspect);
        if (slots <= 0) continue;
        const NbCellSpan *span = &sess->spans.items[i];
        // An .Rmd chunk's block hangs under its closing fence, so the chunk
        // reads as code, fence, then what it printed.
        if (span->close_row >= 0) {
            if (span->close_row < line_count) add_slots(&sess->trailing_slots, span->close_row, slots);
            continue;
        }
        // Under the cell's last non-blank body row, so the blank separator
        // line between cells stays *below* the outputs.
        int row = span->end_row - 1;
        while (row >= span->first_row && blank_line(&lines->items[row])) row--;
        if (row < span->first_row) row = span->marker_row >= 0 ? span->marker_row : span->first_row;
        if (row < 0 || row >= line_count) continue;
        add_slots(&sess->trailing_slots, row, slots);
    }
}

int editor_notebook_trailing_slots(const EditorState *editor, int buffer_id, int row) {
    const NotebookSession *sess = editor_notebook_find(editor, buffer_id);
    if (!sess) return 0;
    const int *v = intmap_get(&sess->trailing_slots, (uint64_t)(int64_t)row);
    return v ? *v : 0;
}

// --- Kernels and runs ---------------------------------------------------------------

#include <ctype.h>
#include <stdio.h>

#include "job.h"

void editor_notebook_specs_free(NbKernelSpecArray *specs) {
    for (size_t i = 0; i < specs->len; i++) {
        NbKernelSpec *s = &specs->items[i];
        str_free(&s->name);
        str_free(&s->display_name);
        str_free(&s->language);
        strlist_free(&s->command);
    }
    array_free(specs);
}

static void set_status(EditorState *editor, StrView msg) { str_set(&editor->status_message_, msg); }

void editor_notebook_rebuild_slot_cache(EditorState *editor, NotebookSession *sess) {
    const StrList *lines = editor_notebook_host_lines(editor, sess->buffer_id);
    if (!lines) {
        intmap_clear(&sess->trailing_slots);
        return;
    }
    editor_notebook_rebuild_slots(sess, lines, editor_notebook_host_char_aspect(editor));
}

static void lower_ascii(Str *s) {
    for (size_t i = 0; i < s->len; i++) s->ptr[i] = (char)tolower((unsigned char)s->ptr[i]);
}

// A chunk's engine picks its kernel: the first configured one whose
// language is that engine (`r` -> ir, `python` -> python3). An engine with
// none keeps its own name, which running then reports as "no kernel named
// ...". Re-derived on every sync, so the header is the only way to choose
// -- as in knitr itself. Mapped against every configured kernel, runnable
// yet or not: an `r` chunk is the R kernel's even before the project
// environment that provides Rscript has loaded.
void editor_notebook_apply_rmd_kernels(EditorState *editor, NotebookSession *sess) {
    if (sess->format != NB_FORMAT_RMD) return;
    NbKernelSpecArray specs = {0};
    editor_notebook_host_kernels(editor, true, &specs);
    if (specs.len == 0) editor_notebook_host_kernels(editor, false, &specs);
    const size_t n = sess->spans.len < sess->doc.cells.len ? sess->spans.len : sess->doc.cells.len;
    Str engine = STR_INIT, lang = STR_INIT;
    for (size_t i = 0; i < n; i++) {
        if (sess->spans.items[i].type != NB_CELL_CODE) continue;
        str_set(&engine, str_view(&sess->spans.items[i].engine));
        lower_ascii(&engine);
        StrView kernel = str_view(&engine);
        for (size_t k = 0; k < specs.len; k++) {
            str_set(&lang, nb_kernel_language_name(&specs.items[k]));
            lower_ascii(&lang);
            if (sv_eq(str_view(&lang), str_view(&engine))) {
                kernel = str_view(&specs.items[k].name);
                break;
            }
        }
        if (!sv_eq(nb_cell_kernel(&sess->doc.cells.items[i]), kernel)) nb_set_cell_kernel(&sess->doc.cells.items[i], kernel);
    }
    str_free(&engine);
    str_free(&lang);
    editor_notebook_specs_free(&specs);
}

void editor_notebook_sync_text(EditorState *editor, NotebookSession *sess) {
    const StrList *lines = editor_notebook_host_lines(editor, sess->buffer_id);
    if (!lines) return;
    editor_notebook_sync(sess, lines);
    editor_notebook_apply_rmd_kernels(editor, sess);
    editor_notebook_rebuild_slot_cache(editor, sess);
}

NotebookSession *editor_notebook_refresh(EditorState *editor, int buffer_id) {
    NotebookSession *sess = editor_notebook_find(editor, buffer_id);
    if (!sess) return NULL;
    editor_notebook_refresh_cells(sess, editor_notebook_host_lines(editor, buffer_id));
    editor_notebook_apply_rmd_kernels(editor, sess);
    editor_notebook_rebuild_slot_cache(editor, sess);
    return sess;
}

static NbCell *cell_by_uid(NotebookSession *sess, int uid) {
    for (size_t i = 0; i < sess->doc.cells.len; i++)
        if (sess->doc.cells.items[i].uid == uid) return &sess->doc.cells.items[i];
    return NULL;
}

void editor_notebook_cell_kernel_name(EditorState *editor, const NotebookSession *sess, const NbCell *cell, Str *out) {
    StrView own = nb_cell_kernel(cell);
    if (own.len) {
        str_append(out, own);
        return;
    }
    NbKernelSpecArray specs = {0};
    editor_notebook_host_kernels(editor, false, &specs);
    Str d = nb_default_kernel(&sess->doc.metadata, specs.items, specs.len);
    str_append(out, str_view(&d));
    str_free(&d);
    editor_notebook_specs_free(&specs);
}

static void append_error(NbCell *cell, StrView evalue, StrView text) {
    NbOutput err;
    nb_output_init(&err);
    err.kind = NB_OUT_ERROR;
    str_set(&err.ename, sv_from_cstr("KernelError"));
    str_set(&err.evalue, evalue);
    str_set(&err.text, text);
    nb_append_output(cell, &err);
    nb_output_free(&err);
}

void editor_notebook_fail_running_cell(NbCell *cell, StrView reason) {
    Str text = str_from(sv_from_cstr("KernelError: "));
    str_append(&text, reason);
    append_error(cell, reason, str_view(&text));
    str_free(&text);
    cell->run_state = NB_RUN_IDLE;
}

static void clear_running(NotebookSession *sess) {
    sess->running_uid = 0;
    str_clear(&sess->running_kernel);
    sess->running_request_id = 0;
    sess->running_job = 0;
}

void editor_notebook_fail_running(NotebookSession *sess, StrView reason) {
    if (sess->running_uid != 0) {
        for (size_t i = 0; i < sess->doc.cells.len; i++)
            if (sess->doc.cells.items[i].uid == sess->running_uid) editor_notebook_fail_running_cell(&sess->doc.cells.items[i], reason);
    }
    clear_running(sess);
    for (size_t q = 0; q < sess->run_queue.len; q++)
        for (size_t i = 0; i < sess->doc.cells.len; i++)
            if (sess->doc.cells.items[i].uid == sess->run_queue.items[q]) sess->doc.cells.items[i].run_state = NB_RUN_IDLE;
    sess->run_queue.len = 0;
}

// A finished run (protocol "done" or a script process exit): stamp the
// notebook's shared In[N] counter, drop back to idle, and pump the next.
void editor_notebook_finish_running(EditorState *editor, NotebookSession *sess, NbCell *cell) {
    cell->execution_count = sess->next_execution_count++;
    cell->run_state = NB_RUN_IDLE;
    for (size_t i = 0; i < cell->outputs.len; i++) {
        NbOutput *o = &cell->outputs.items[i];
        if (o->kind == NB_OUT_EXECUTE_RESULT && o->raw.type == JSON_NULL) o->execution_count = cell->execution_count;
    }
    if (sess->running_kernel.len) {
        NotebookKernelProc *k = editor_notebook_kernel_find(sess, str_view(&sess->running_kernel));
        if (k && k->job != 0) str_set(&k->status, sv_from_cstr("idle"));
    }
    clear_running(sess);
    editor_notebook_export_figures(editor, sess, cell);
    editor_notebook_pump(editor, sess);
    // An .Rmd's outputs live only in its cache: write it once a run (or a
    // Run All) has drained, rather than after every cell of it.
    if (sess->format == NB_FORMAT_RMD && sess->running_uid == 0 && sess->run_queue.len == 0)
        editor_notebook_write_cache(editor, sess->buffer_id);
}

// -- Job callbacks --

typedef struct KernelCtx {
    EditorState *editor;
    int buffer_id;
    Str name;
    int generation;
} KernelCtx;

typedef struct ScriptCtx {
    EditorState *editor;
    int buffer_id, uid, request_id;
} ScriptCtx;

static void kernel_ctx_free(void *ctx) {
    KernelCtx *k = (KernelCtx *)ctx;
    str_free(&k->name);
    free(k);
}

static void kernel_line(EditorState *editor, int buffer_id, StrView name, int generation, StrView line) {
    NotebookSession *sess = editor_notebook_find(editor, buffer_id);
    if (!sess) return;
    NotebookKernelProc *kp = editor_notebook_kernel_find(sess, name);
    if (!kp || kp->generation != generation) return;
    // The running cell -- only when this reply is from the kernel that is
    // actually in flight (a stray line from an idle kernel has no cell).
    NbCell *cell = NULL;
    if (sess->running_uid != 0 && sv_eq(str_view(&sess->running_kernel), name)) cell = cell_by_uid(sess, sess->running_uid);
    NbKernelMessage m;
    nb_kernel_message_init(&m);
    NbOutput out;
    nb_output_init(&out);
    if (!nb_parse_kernel_message(line, &m)) {
        // Not protocol -- something wrote straight to fd 1 (a C extension's
        // printf). Show it as stdout of the running cell rather than lose it.
        if (cell) {
            str_set(&out.name, sv_from_cstr("stdout"));
            str_set(&out.text, line);
            str_push(&out.text, '\n');
            nb_append_output(cell, &out);
        }
    } else if (sv_eq_cstr(str_view(&m.type), "ready")) {
        kp->ready = true;
        str_set(&kp->status, sv_from_cstr("idle"));
        str_set(&kp->version, str_view(&m.python));
        editor_notebook_pump(editor, sess);
    } else if (!cell || m.id != sess->running_request_id) {
        // stale reply from a cancelled request
    } else if (sv_eq_cstr(str_view(&m.type), "stream")) {
        str_set(&out.name, m.name.len ? str_view(&m.name) : sv_from_cstr("stdout"));
        str_set(&out.text, str_view(&m.text));
        nb_append_output(cell, &out);
    } else if (sv_eq_cstr(str_view(&m.type), "execute_result") || sv_eq_cstr(str_view(&m.type), "display_data")) {
        out.kind = sv_eq_cstr(str_view(&m.type), "execute_result") ? NB_OUT_EXECUTE_RESULT : NB_OUT_DISPLAY_DATA;
        str_set(&out.text, str_view(&m.text));
        if (m.png.len) {
            str_set(&out.image_png, str_view(&m.png));
            char key[17];
            nb_content_key(str_view(&m.png), key);
            str_set(&out.image_key, sv_from_cstr(key));
            nb_png_dimensions_from_base64(str_view(&m.png), &out.image_width, &out.image_height);
        }
        nb_append_output(cell, &out);
    } else if (sv_eq_cstr(str_view(&m.type), "error")) {
        out.kind = NB_OUT_ERROR;
        str_set(&out.ename, str_view(&m.ename));
        str_set(&out.evalue, str_view(&m.evalue));
        for (size_t i = 0; i < m.traceback.len; i++) {
            if (i > 0) str_push(&out.text, '\n');
            str_append(&out.text, str_view(&m.traceback.items[i]));
        }
        if (out.text.len == 0) {
            str_set(&out.text, str_view(&m.ename));
            str_append_cstr(&out.text, ": ");
            str_append(&out.text, str_view(&m.evalue));
        }
        nb_append_output(cell, &out);
    } else if (sv_eq_cstr(str_view(&m.type), "done")) {
        editor_notebook_finish_running(editor, sess, cell);
    }
    nb_output_free(&out);
    nb_kernel_message_free(&m);
}

static void on_kernel_stdout(void *ctx, StrView line) {
    KernelCtx *k = (KernelCtx *)ctx;
    kernel_line(k->editor, k->buffer_id, str_view(&k->name), k->generation, line);
}

static void on_kernel_stderr(void *ctx, StrView line) {
    KernelCtx *k = (KernelCtx *)ctx;
    NotebookSession *s = editor_notebook_find(k->editor, k->buffer_id);
    if (!s || line.len == 0) return;
    NotebookKernelProc *kp = editor_notebook_kernel_find(s, str_view(&k->name));
    if (kp && kp->generation == k->generation) str_set(&kp->last_error, line);
}

static void on_kernel_exit(void *ctx, int code) {
    KernelCtx *k = (KernelCtx *)ctx;
    EditorState *editor = k->editor;
    NotebookSession *sess = editor_notebook_find(editor, k->buffer_id);
    if (!sess) return;
    StrView name = str_view(&k->name);
    NotebookKernelProc *kp = editor_notebook_kernel_find(sess, name);
    if (!kp || kp->generation != k->generation) return;  // a restarted kernel's old process
    NbKernelSpecArray specs = {0};
    editor_notebook_host_kernels(editor, false, &specs);
    const int si = nb_find_kernel(specs.items, specs.len, name);
    Str interp = str_from(name);
    if (si >= 0 && specs.items[si].command.len) str_set(&interp, str_view(&specs.items[si].command.items[0]));
    else if (si >= 0 && specs.items[si].mode == NB_KERNEL_PYTHON) str_set(&interp, sv_from_cstr(editor_notebook_host_python(editor)));
    editor_notebook_specs_free(&specs);
    Str reason = str_from(sv_from_cstr("kernel '"));
    str_append(&reason, name);
    str_append_cstr(&reason, "' exited");
    if (code == -1) {
        if (kp->last_error.len) {
            str_set(&reason, str_view(&kp->last_error));
        } else {
            str_set(&reason, sv_from_cstr("kernel '"));
            str_append(&reason, name);
            str_append_cstr(&reason, "' could not be started (");
            str_append(&reason, str_view(&interp));
            str_append_cstr(&reason, ")");
        }
    } else if (code != 0) {
        char num[32];
        snprintf(num, sizeof num, " with status %d", code);
        str_append_cstr(&reason, num);
        if (kp->last_error.len) {
            str_append_cstr(&reason, ": ");
            str_append(&reason, str_view(&kp->last_error));
        }
    }
    str_free(&interp);
    // Only fail the run if it was this kernel's cell in flight.
    if (sess->running_uid != 0 && sv_eq(str_view(&sess->running_kernel), name)) editor_notebook_fail_running(sess, str_view(&reason));
    kp = editor_notebook_kernel_find(sess, name);
    kp->job = 0;
    kp->ready = false;
    str_set(&kp->status, sv_from_cstr("dead"));
    if (code != 0) {
        str_set(&editor->status_message_, sv_from_cstr("Notebook: "));
        str_append(&editor->status_message_, str_view(&reason));
    }
    str_free(&reason);
}

static void script_line(void *ctx, const char *stream, StrView line) {
    ScriptCtx *c = (ScriptCtx *)ctx;
    NotebookSession *sess = editor_notebook_find(c->editor, c->buffer_id);
    if (!sess || sess->running_uid != c->uid || sess->running_request_id != c->request_id) return;
    NbCell *cell = cell_by_uid(sess, c->uid);
    if (!cell) return;
    NbOutput out;
    nb_output_init(&out);
    str_set(&out.name, sv_from_cstr(stream));
    str_set(&out.text, line);
    str_push(&out.text, '\n');
    nb_append_output(cell, &out);
    nb_output_free(&out);
}

static void on_script_stdout(void *ctx, StrView line) { script_line(ctx, "stdout", line); }
static void on_script_stderr(void *ctx, StrView line) { script_line(ctx, "stderr", line); }

static void script_exited(EditorState *editor, int buffer_id, int uid, int request_id, int code) {
    NotebookSession *sess = editor_notebook_find(editor, buffer_id);
    if (!sess || sess->running_uid != uid || sess->running_request_id != request_id) return;
    NbKernelSpecArray specs = {0};
    editor_notebook_host_kernels(editor, false, &specs);
    const int si = nb_find_kernel(specs.items, specs.len, str_view(&sess->running_kernel));
    Str command = STR_INIT;
    if (si >= 0 && specs.items[si].command.len) str_set(&command, str_view(&specs.items[si].command.items[0]));
    if (command.len == 0) str_set(&command, str_view(&sess->running_kernel));
    editor_notebook_specs_free(&specs);
    NbCell *cell = cell_by_uid(sess, uid);
    if (cell) {
        nb_append_script_exit(cell, code, str_view(&command));
        editor_notebook_finish_running(editor, sess, cell);
    } else {
        // Cell vanished mid-run: still clear the in-flight state.
        clear_running(sess);
        editor_notebook_pump(editor, sess);
    }
    str_free(&command);
}

static void on_script_exit(void *ctx, int code) {
    ScriptCtx *c = (ScriptCtx *)ctx;
    script_exited(c->editor, c->buffer_id, c->uid, c->request_id, code);
}

// Starts (if not already running) the resident process for a Python-,
// R- or Protocol-mode kernel and returns its state. NULL when
// `kernel_name` isn't such a registered kernel -- a Script kernel has no
// resident process (each run spawns its own), and an unknown name has
// nothing to start. Not from mep's own PATH while the project's is still
// loading: the process would outlive the load and never see the
// project's packages.
NotebookKernelProc *editor_notebook_ensure_kernel(EditorState *editor, NotebookSession *sess, StrView kernel_name) {
    if (editor->direnv_pending_) return NULL;
    NbKernelSpecArray specs = {0};
    editor_notebook_host_kernels(editor, false, &specs);
    const int si = nb_find_kernel(specs.items, specs.len, kernel_name);
    if (si < 0 || specs.items[si].mode == NB_KERNEL_SCRIPT) {
        editor_notebook_specs_free(&specs);
        return NULL;
    }
    const NbKernelSpec *spec = &specs.items[si];
    NotebookKernelProc *kp = editor_notebook_kernel_ensure(sess, kernel_name);
    if (kp->job != 0 && job_manager_is_running(kp->job)) {
        editor_notebook_specs_free(&specs);
        return kp;
    }
    kp->job = 0;
    kp->ready = false;
    str_clear(&kp->last_error);
    const int generation = ++sess->spawn_generation;
    kp->generation = generation;
    const char *argv_buf[8];
    const char *const *argv = argv_buf;
    size_t argc = 0;
    if (spec->mode == NB_KERNEL_PYTHON) {
        // The built-in python3 kernel carries no command of its own; it
        // runs mep.opt.notebook_python so that option keeps steering the
        // default interpreter.
        argv_buf[argc++] = spec->command.len ? str_cstr(&spec->command.items[0]) : editor_notebook_host_python(editor);
        argv_buf[argc++] = "-u";
        argv_buf[argc++] = "-c";
        argv_buf[argc++] = nb_kernel_script();
    } else if (spec->mode == NB_KERNEL_R) {
        argv_buf[argc++] = spec->command.len ? str_cstr(&spec->command.items[0]) : "Rscript";
        argv_buf[argc++] = "--no-save";
        argv_buf[argc++] = "--no-restore";
        argv_buf[argc++] = "-e";
        argv_buf[argc++] = nb_r_kernel_script();
    }
    const char **cmd = NULL;
    if (spec->mode == NB_KERNEL_PROTOCOL) {  // a user driver speaking the JSON-line protocol
        cmd = (const char **)xmalloc((spec->command.len ? spec->command.len : 1) * sizeof *cmd);
        for (size_t i = 0; i < spec->command.len; i++) cmd[i] = str_cstr(&spec->command.items[i]);
        argv = cmd;
        argc = spec->command.len;
    }
    KernelCtx *ctx = (KernelCtx *)xmalloc(sizeof *ctx);
    ctx->editor = editor;
    ctx->buffer_id = sess->buffer_id;
    ctx->name = str_from(kernel_name);
    ctx->generation = generation;
    JobCallbacks cb;
    memset(&cb, 0, sizeof cb);
    cb.on_stdout = on_kernel_stdout;
    cb.on_stderr = on_kernel_stderr;
    cb.on_exit = on_kernel_exit;
    cb.ctx = ctx;
    cb.ctx_free = kernel_ctx_free;
    const StrView env[2] = {SV_LIT("PYTHONUNBUFFERED"), SV_LIT("1")};
    Str cwd = STR_INIT;
    editor_notebook_host_cwd(editor, sess->buffer_id, &cwd);
    kp->job = job_manager_spawn(argv, argc, str_cstr(&cwd), &cb, false, env, 1, false);
    str_free(&cwd);
    const char *path_now = getenv("PATH");
    str_set(&kp->spawn_path, sv_from_cstr(path_now ? path_now : ""));
    str_set(&kp->status, sv_from_cstr(kp->job != 0 ? "starting" : "dead"));
    if (kp->job == 0) {
        str_set(&kp->last_error, sv_from_cstr("could not start "));
        str_append(&kp->last_error, argc ? sv_from_cstr(argv[0]) : kernel_name);
    }
    free(cmd);
    editor_notebook_specs_free(&specs);
    return kp;
}

static void start_running(NotebookSession *sess, NbCell *cell, StrView kernel_name) {
    editor_notebook_queue_pop(sess);
    cell->run_state = NB_RUN_RUNNING;
    sess->running_uid = cell->uid;
    str_set(&sess->running_kernel, kernel_name);
    sess->running_request_id = sess->next_request_id++;
}

void editor_notebook_pump(EditorState *editor, NotebookSession *sess) {
    if (editor->direnv_pending_ && sess->running_uid == 0 && sess->run_queue.len) {
        // Pumped again once the environment is in.
        set_status(editor, sv_from_cstr("Notebook: waiting for the project environment (direnv) to load"));
        return;
    }
    NbKernelSpecArray specs = {0}, configured = {0};
    editor_notebook_host_kernels(editor, false, &specs);
    Str kernel_name = STR_INIT;
    while (sess->running_uid == 0 && sess->run_queue.len) {
        const int uid = sess->run_queue.items[0];
        NbCell *cell = cell_by_uid(sess, uid);
        if (!cell) {  // deleted while queued
            editor_notebook_queue_pop(sess);
            continue;
        }
        str_clear(&kernel_name);
        editor_notebook_cell_kernel_name(editor, sess, cell, &kernel_name);
        const int si = nb_find_kernel(specs.items, specs.len, str_view(&kernel_name));
        if (si < 0) {
            editor_notebook_queue_pop(sess);
            Str evalue = str_from(sv_from_cstr("no kernel named '"));
            str_append(&evalue, str_view(&kernel_name));
            str_append_cstr(&evalue, "' is available");
            if (!configured.items) editor_notebook_host_kernels(editor, true, &configured);
            const int wi = nb_find_kernel(configured.items, configured.len, str_view(&kernel_name));
            if (wi >= 0) {
                // Configured, just not runnable: say what is missing.
                const NbKernelSpec *want = &configured.items[wi];
                str_set(&evalue, str_view(&want->display_name));
                str_append_cstr(&evalue, " is not available here: ");
                str_append(&evalue, want->command.len ? str_view(&want->command.items[0])
                                                     : sv_from_cstr(want->mode == NB_KERNEL_R ? "Rscript" : ""));
                str_append_cstr(&evalue, " is not on PATH. Add it to this project's flake.nix (or install it), "
                                         "then reload the environment with :MepDirenvReload.");
            }
            Str text = str_from(sv_from_cstr("KernelError: "));
            str_append(&text, str_view(&evalue));
            append_error(cell, str_view(&evalue), str_view(&text));
            str_free(&text);
            str_free(&evalue);
            cell->run_state = NB_RUN_IDLE;
            continue;
        }
        const NbKernelSpec *spec = &specs.items[si];
        if (spec->mode == NB_KERNEL_SCRIPT) {
            start_running(sess, cell, str_view(&kernel_name));
            ScriptCtx *ctx = (ScriptCtx *)xmalloc(sizeof *ctx);
            *ctx = (ScriptCtx){editor, sess->buffer_id, uid, sess->running_request_id};
            JobCallbacks cb;
            memset(&cb, 0, sizeof cb);
            cb.on_stdout = on_script_stdout;
            cb.on_stderr = on_script_stderr;
            cb.on_exit = on_script_exit;
            cb.ctx = ctx;
            cb.ctx_free = free;
            const char **argv = (const char **)xmalloc((spec->command.len ? spec->command.len : 1) * sizeof *argv);
            for (size_t i = 0; i < spec->command.len; i++) argv[i] = str_cstr(&spec->command.items[i]);
            Str code = str_from(str_view(&cell->source));
            Str cwd = STR_INIT;
            editor_notebook_host_cwd(editor, sess->buffer_id, &cwd);
            const int buffer_id = sess->buffer_id, req = sess->running_request_id;
            sess->running_job = job_manager_spawn(argv, spec->command.len, str_cstr(&cwd), &cb, false, NULL, 0, false);
            free(argv);
            str_free(&cwd);
            if (sess->running_job == 0) {
                script_exited(editor, buffer_id, uid, req, -1);
            } else {
                job_manager_write_stdin(sess->running_job, str_view(&code));
                job_manager_close_stdin(sess->running_job);
            }
            str_free(&code);
            continue;  // running_uid set; the loop condition ends the loop
        }
        // Python/R/Protocol: needs its resident process ready before we send.
        NotebookKernelProc *kp = editor_notebook_ensure_kernel(editor, sess, str_view(&kernel_name));
        if (!kp) {
            editor_notebook_queue_pop(sess);
            Str reason = str_from(sv_from_cstr("could not start kernel '"));
            str_append(&reason, str_view(&kernel_name));
            str_append_cstr(&reason, "'");
            editor_notebook_fail_running_cell(cell, str_view(&reason));
            str_free(&reason);
            continue;
        }
        if (!kp->ready) break;  // wait for its "ready"; the cell stays at the front of the queue
        start_running(sess, cell, str_view(&kernel_name));
        sess->running_job = 0;
        str_set(&kp->status, sv_from_cstr("busy"));
        Str req = STR_INIT;
        nb_kernel_execute_request(sess->running_request_id, str_view(&cell->source), &req);
        if (!job_manager_write_stdin(kp->job, str_view(&req))) {
            editor_notebook_fail_running(sess, sv_from_cstr("could not send the cell to the kernel"));
            kp->ready = false;
            str_set(&kp->status, sv_from_cstr("dead"));
        }
        str_free(&req);
    }
    str_free(&kernel_name);
    editor_notebook_specs_free(&specs);
    editor_notebook_specs_free(&configured);
}

bool editor_notebook_run_cell(EditorState *editor, int buffer_id, int cell_index) {
    NotebookSession *sess = editor_notebook_find(editor, buffer_id);
    if (!sess) return false;
    editor_notebook_sync_text(editor, sess);
    if (cell_index < 0 || cell_index >= (int)sess->doc.cells.len) return false;
    NbCell *cell = &sess->doc.cells.items[cell_index];
    if (cell->type != NB_CELL_CODE) return false;
    if (cell->run_state != NB_RUN_IDLE) return true;
    if (sess->format == NB_FORMAT_RMD && cell_index < (int)sess->spans.len && !sess->spans.items[cell_index].eval) {
        // knitr would skip it too; say so rather than silently not running.
        set_status(editor, sv_from_cstr("Notebook: chunk has eval=FALSE, not run"));
        return false;
    }
    for (size_t i = 0; i < cell->outputs.len; i++) nb_output_free(&cell->outputs.items[i]);
    cell->outputs.len = 0;
    cell->execution_count = -1;
    cell->run_state = NB_RUN_QUEUED;
    array_push(&sess->run_queue, cell->uid);
    // Warm up this cell's kernel now (a no-op for a Script kernel and for
    // one already running) so it can be ready by the time the queue
    // reaches the cell rather than only starting then.
    Str kernel_name = STR_INIT;
    editor_notebook_cell_kernel_name(editor, sess, cell, &kernel_name);
    editor_notebook_ensure_kernel(editor, sess, str_view(&kernel_name));
    str_free(&kernel_name);
    editor_notebook_pump(editor, sess);
    editor_notebook_rebuild_slot_cache(editor, sess);
    return true;
}

void editor_notebook_run_all(EditorState *editor, int buffer_id) {
    NotebookSession *sess = editor_notebook_find(editor, buffer_id);
    if (!sess) return;
    editor_notebook_sync_text(editor, sess);
    const int n = (int)sess->doc.cells.len;
    // Skipping eval=FALSE chunks is what Run All is meant to do (knitr
    // does too): run_cell's "not run" note is for running one.
    Str before = str_from(str_view(&editor->status_message_));
    for (int i = 0; i < n; i++) editor_notebook_run_cell(editor, buffer_id, i);
    if (sv_eq_cstr(str_view(&editor->status_message_), "Notebook: chunk has eval=FALSE, not run"))
        str_set(&editor->status_message_, str_view(&before));
    str_free(&before);
}

void editor_notebook_interrupt(EditorState *editor, int buffer_id) {
    NotebookSession *sess = editor_notebook_find(editor, buffer_id);
    if (!sess) return;
    for (size_t q = 0; q < sess->run_queue.len; q++)
        for (size_t i = 0; i < sess->doc.cells.len; i++)
            if (sess->doc.cells.items[i].uid == sess->run_queue.items[q]) sess->doc.cells.items[i].run_state = NB_RUN_IDLE;
    sess->run_queue.len = 0;
    if (sess->running_uid != 0) {
        if (sess->running_job != 0) {
            // A stateless Script kernel: SIGTERM the per-cell process.
            job_manager_kill(sess->running_job);
        } else {
            NotebookKernelProc *k = editor_notebook_kernel_find(sess, str_view(&sess->running_kernel));
            if (k && k->job != 0) job_manager_interrupt(k->job);
        }
        set_status(editor, sv_from_cstr("Notebook: interrupt sent to kernel"));
    } else {
        set_status(editor, sv_from_cstr("Notebook: kernel is idle"));
    }
}

// Shuts down and kills every resident kernel plus any in-flight Script
// process; leaves the table entries in place (a restart clears them).
void editor_notebook_kill_kernels(NotebookSession *sess) {
    if (sess->running_job != 0) {
        job_manager_kill(sess->running_job);
        sess->running_job = 0;
    }
    for (size_t i = 0; i < sess->kernels.len; i++) {
        NotebookKernelProc *k = &sess->kernels.items[i].proc;
        if (k->job != 0) {
            job_manager_write_stdin(k->job, sv_from_cstr(nb_kernel_shutdown_request()));
            job_manager_kill(k->job);
            k->job = 0;
        }
        k->ready = false;
        str_set(&k->status, sv_from_cstr("not started"));
    }
}

void editor_notebook_restart_kernel(EditorState *editor, int buffer_id) {
    NotebookSession *sess = editor_notebook_find(editor, buffer_id);
    if (!sess) return;
    editor_notebook_fail_running(sess, sv_from_cstr("kernel restarted"));
    editor_notebook_kill_kernels(sess);
    editor_notebook_kernels_clear(sess);
    // In[N] restarts from 1, matching a fresh kernel session.
    sess->next_execution_count = 1;
    set_status(editor, sv_from_cstr("Notebook: kernels restarted"));
}

static void clear_cell(NbCell *c) {
    for (size_t i = 0; i < c->outputs.len; i++) nb_output_free(&c->outputs.items[i]);
    c->outputs.len = 0;
    c->execution_count = -1;
}

void editor_notebook_clear_outputs(EditorState *editor, int buffer_id, int cell_index) {
    NotebookSession *sess = editor_notebook_find(editor, buffer_id);
    if (!sess) return;
    editor_notebook_sync_text(editor, sess);
    if (cell_index < 0) {
        for (size_t i = 0; i < sess->doc.cells.len; i++) clear_cell(&sess->doc.cells.items[i]);
    } else if (cell_index < (int)sess->doc.cells.len) {
        clear_cell(&sess->doc.cells.items[cell_index]);
    }
    editor_notebook_rebuild_slot_cache(editor, sess);
    if (sess->format == NB_FORMAT_RMD) {
        // Outputs aren't part of an .Rmd: the text is untouched, only the cache changes.
        editor_notebook_write_cache(editor, buffer_id);
        return;
    }
    // Cleared outputs are a document change the file doesn't have yet.
    editor_notebook_host_mark_modified(editor, buffer_id);
}

void editor_notebook_close_session(EditorState *editor, int buffer_id) {
    NotebookSession *sess = editor_notebook_find(editor, buffer_id);
    if (!sess) return;
    if (sess->format == NB_FORMAT_RMD) editor_notebook_write_cache(editor, buffer_id);
    editor_notebook_kill_kernels(sess);
    editor_notebook_remove(editor, buffer_id);
}

// --- Cell structure edits ---------------------------------------------------------

static bool line_blank_sv(StrView l) {
    for (size_t i = 0; i < l.len; i++)
        if (l.ptr[i] != ' ' && l.ptr[i] != '\t' && l.ptr[i] != '\r') return false;
    return true;
}

static int cursor_row(const EditorState *editor) {
    int row = 0, col = 0;
    editor_notebook_host_cursor(editor, &row, &col);
    return row;
}

static int cur_line_count(EditorState *editor) {
    const StrList *l = editor_notebook_host_lines(editor, editor_notebook_host_current_buffer(editor));
    return l ? (int)l->len : 0;
}

static bool cur_line_blank(EditorState *editor, int row) {
    const StrList *l = editor_notebook_host_lines(editor, editor_notebook_host_current_buffer(editor));
    return line_blank_sv(str_view(&l->items[row]));
}

static int min_i(int a, int b) { return a < b ? a : b; }
static int max_i(int a, int b) { return a > b ? a : b; }

// The current pane's notebook, refreshed; NULL when it is not one.
static NotebookSession *current_session(EditorState *editor, int *buffer_id) {
    *buffer_id = editor_notebook_host_current_buffer(editor);
    return editor_notebook_refresh(editor, *buffer_id);
}

int editor_notebook_insert_cell(EditorState *editor, int cell_index, bool below, NbCellType type) {
    int buffer_id;
    NotebookSession *sess = current_session(editor, &buffer_id);
    if (!sess) return -1;
    if (sess->format == NB_FORMAT_RMD) return editor_notebook_insert_rmd_chunk(editor, cell_index, below);
    const char *marker = nb_cell_marker(type);
    const int line_count = cur_line_count(editor);
    int at = 0, new_index = 0;
    StrList lines = STRLIST_INIT;
    if (sess->spans.len == 0) {
        at = line_count;
        const bool tail_blank = at == 0 || cur_line_blank(editor, at - 1);
        if (!tail_blank) strlist_push_cstr(&lines, "");
        strlist_push_cstr(&lines, marker);
        strlist_push_cstr(&lines, "");
        new_index = 0;
    } else {
        if (cell_index < 0) cell_index = nb_span_at_row(sess->spans.items, sess->spans.len, cursor_row(editor));
        if (cell_index < 0) cell_index = 0;
        cell_index = min_i(cell_index, (int)sess->spans.len - 1);
        const NbCellSpan *span = &sess->spans.items[cell_index];
        if (below) {
            at = span->end_row;
            // One blank separator between the previous body and the new
            // marker, an empty body line for the cursor, and a blank
            // separator before whatever follows (unless this is the end).
            const bool prev_blank = at > 0 && cur_line_blank(editor, at - 1);
            if (!prev_blank) strlist_push_cstr(&lines, "");
            strlist_push_cstr(&lines, marker);
            strlist_push_cstr(&lines, "");
            if (at < line_count) strlist_push_cstr(&lines, "");
            new_index = cell_index + 1;
        } else {
            at = span->marker_row >= 0 ? span->marker_row : span->first_row;
            strlist_push_cstr(&lines, marker);
            strlist_push_cstr(&lines, "");
            strlist_push_cstr(&lines, "");
            new_index = cell_index;
        }
    }
    editor_notebook_host_replace_lines(editor, at, at, &lines);
    // Cursor onto the new cell's empty body line.
    const StrList *buf = editor_notebook_host_lines(editor, buffer_id);
    int body_row = at + (int)lines.len - 1;
    for (int r = at; r < at + (int)lines.len; r++) {
        if (sv_eq_cstr(str_view(&buf->items[r]), marker)) {
            body_row = min_i(r + 1, (int)buf->len - 1);
            break;
        }
    }
    strlist_free(&lines);
    editor_notebook_host_set_cursor(editor, body_row, 0, false);
    editor_notebook_refresh(editor, buffer_id);
    return new_index;
}

int editor_notebook_insert_rmd_chunk(EditorState *editor, int cell_index, bool below) {
    int buffer_id;
    NotebookSession *sess = current_session(editor, &buffer_id);
    if (!sess) return -1;
    const int row_now = cursor_row(editor);
    if (cell_index < 0) cell_index = nb_span_at_row(sess->spans.items, sess->spans.len, row_now);
    // The new chunk uses the engine of the chunk it's next to (or r).
    Str engine = str_from(sv_from_cstr("r"));
    const int line_count = cur_line_count(editor);
    int at = line_count;
    int new_index = (int)sess->spans.len;
    if (cell_index >= 0 && cell_index < (int)sess->spans.len) {
        const NbCellSpan *span = &sess->spans.items[cell_index];
        if (span->type == NB_CELL_CODE && span->engine.len) str_set(&engine, str_view(&span->engine));
        at = below ? nb_span_last_row(span) + 1 : (span->marker_row >= 0 ? span->marker_row : span->first_row);
        new_index = below ? cell_index + 1 : cell_index;
    } else if (cell_index < 0 && sess->spans.len && row_now < sess->spans.items[0].first_row) {
        at = row_now;
        new_index = 0;
    }
    StrList lines = STRLIST_INIT;
    if (at > 0 && !cur_line_blank(editor, at - 1)) strlist_push_cstr(&lines, "");
    const int header = (int)lines.len;
    Str open = str_from(sv_from_cstr("```{"));
    str_append(&open, str_view(&engine));
    str_push(&open, '}');
    strlist_push(&lines, str_view(&open));
    strlist_push_cstr(&lines, "");
    strlist_push_cstr(&lines, "```");
    if (at < line_count && !cur_line_blank(editor, at)) strlist_push_cstr(&lines, "");
    editor_notebook_host_replace_lines(editor, at, at, &lines);
    editor_notebook_host_set_cursor(editor, at + header + 1, 0, false);
    strlist_free(&lines);
    str_free(&open);
    str_free(&engine);
    editor_notebook_refresh(editor, buffer_id);
    return new_index;
}

void editor_notebook_delete_cell(EditorState *editor, int cell_index) {
    int buffer_id;
    NotebookSession *sess = current_session(editor, &buffer_id);
    if (!sess || sess->spans.len == 0) return;
    if (cell_index < 0) cell_index = nb_span_at_row(sess->spans.items, sess->spans.len, cursor_row(editor));
    if (cell_index < 0 || cell_index >= (int)sess->spans.len) return;
    const NbCellSpan span = sess->spans.items[cell_index];  // rows only are read after the edit
    StrList none = STRLIST_INIT;
    if (sess->format == NB_FORMAT_RMD) {
        // Only a chunk is a "cell" to delete; prose is edited as text.
        if (span.type != NB_CELL_CODE) {
            set_status(editor, sv_from_cstr("Notebook: not inside a chunk"));
            return;
        }
        const int start = span.marker_row;
        int end = nb_span_last_row(&span) + 1;
        // Take one blank line after the chunk along with it, so deleting
        // doesn't leave a double gap behind.
        if (end < cur_line_count(editor) && cur_line_blank(editor, end)) end++;
        editor_notebook_host_replace_lines(editor, start, end, &none);
        editor_notebook_host_set_cursor(editor, min_i(start, max_i(0, cur_line_count(editor) - 1)), 0, false);
        editor_notebook_refresh(editor, buffer_id);
        return;
    }
    const int start = span.marker_row >= 0 ? span.marker_row : span.first_row;
    const int end = span.end_row;
    StrList replacement = STRLIST_INIT;
    if (sess->spans.len == 1) {
        strlist_push_cstr(&replacement, nb_cell_marker(NB_CELL_CODE));
        strlist_push_cstr(&replacement, "");
    }
    editor_notebook_host_replace_lines(editor, start, end, &replacement);
    strlist_free(&replacement);
    editor_notebook_host_set_cursor(editor, min_i(start, max_i(0, cur_line_count(editor) - 1)), 0, false);
    // Land on the next cell's body if there is one (its marker now sits at `start`).
    NotebookSession *after = editor_notebook_refresh(editor, buffer_id);
    if (after) {
        const int idx = nb_span_at_row(after->spans.items, after->spans.len, cursor_row(editor));
        if (idx >= 0) editor_notebook_goto_cell(editor, idx);
    }
}

void editor_notebook_set_cell_type(EditorState *editor, int cell_index, NbCellType type) {
    int buffer_id;
    NotebookSession *sess = current_session(editor, &buffer_id);
    if (!sess || sess->spans.len == 0) return;
    if (cell_index < 0) cell_index = nb_span_at_row(sess->spans.items, sess->spans.len, cursor_row(editor));
    if (cell_index < 0 || cell_index >= (int)sess->spans.len) return;
    const NbCellSpan span = sess->spans.items[cell_index];  // rows and type only
    if (sess->format == NB_FORMAT_RMD) {
        set_status(editor, sv_from_cstr("Notebook: an R Markdown cell's type is its text (prose, or a ```{r} chunk)"));
        return;
    }
    if (span.type == type) return;
    int keep_row = 0, keep_col = 0;
    editor_notebook_host_cursor(editor, &keep_row, &keep_col);
    StrList marker = STRLIST_INIT;
    strlist_push_cstr(&marker, nb_cell_marker(type));
    if (span.marker_row >= 0) {
        editor_notebook_host_replace_lines(editor, span.marker_row, span.marker_row + 1, &marker);
    } else {
        editor_notebook_host_replace_lines(editor, span.first_row, span.first_row, &marker);
        keep_row += 1;
    }
    strlist_free(&marker);
    editor_notebook_host_set_cursor(editor, keep_row, keep_col, true);
    editor_notebook_refresh(editor, buffer_id);
}

// Copies rows [from,to) of the current buffer onto `out`.
static void copy_rows(EditorState *editor, int from, int to, StrList *out) {
    const StrList *l = editor_notebook_host_lines(editor, editor_notebook_host_current_buffer(editor));
    for (int r = from; r < to; r++) strlist_push(out, str_view(&l->items[r]));
}

void editor_notebook_move_cell(EditorState *editor, int cell_index, int delta) {
    int buffer_id;
    NotebookSession *sess = current_session(editor, &buffer_id);
    if (!sess || sess->spans.len < 2 || delta == 0) return;
    int cur_row = 0, cur_col = 0;
    editor_notebook_host_cursor(editor, &cur_row, &cur_col);
    if (cell_index < 0) cell_index = nb_span_at_row(sess->spans.items, sess->spans.len, cur_row);
    if (cell_index < 0 || cell_index >= (int)sess->spans.len) return;
    const int other = cell_index + (delta < 0 ? -1 : 1);
    if (other < 0 || other >= (int)sess->spans.len) return;
    const int a_idx = min_i(cell_index, other), b_idx = max_i(cell_index, other);
    const NbCellSpan a = sess->spans.items[a_idx];  // rows and type only
    const NbCellSpan b = sess->spans.items[b_idx];
    StrList merged = STRLIST_INIT;
    int a_start, new_start, b_end;
    if (sess->format == NB_FORMAT_RMD) {
        // Swap the two spans' row ranges (header to closing fence for a
        // chunk), leaving whatever blank lines sat between them in place.
        a_start = a.marker_row >= 0 ? a.marker_row : a.first_row;
        const int a_end = nb_span_last_row(&a) + 1;
        const int b_start = b.marker_row >= 0 ? b.marker_row : b.first_row;
        b_end = nb_span_last_row(&b) + 1;
        const int cursor_offset = cur_row - (cell_index == a_idx ? a_start : b_start);
        copy_rows(editor, b_start, b_end, &merged);
        copy_rows(editor, a_end, b_start, &merged);
        copy_rows(editor, a_start, a_end, &merged);
        new_start = cell_index == a_idx ? a_start + (b_end - b_start) + (b_start - a_end) : a_start;
        editor_notebook_host_replace_lines(editor, a_start, b_end, &merged);
        strlist_free(&merged);
        editor_notebook_host_cursor(editor, &cur_row, &cur_col);  // the column as the edit left it
        editor_notebook_host_set_cursor(editor, max_i(0, new_start + max_i(0, cursor_offset)), cur_col, true);
        editor_notebook_refresh(editor, buffer_id);
        return;
    }
    // The implicit leading cell has no marker line to move with it; give it one first.
    if (a.marker_row < 0) {
        editor_notebook_set_cell_type(editor, a_idx, a.type == NB_CELL_CODE ? NB_CELL_MARKDOWN : NB_CELL_CODE);
        editor_notebook_set_cell_type(editor, a_idx, a.type);
        editor_notebook_move_cell(editor, cell_index, delta);
        return;
    }
    a_start = a.marker_row;
    const int a_end = a.end_row;
    const int b_start = b.marker_row;
    b_end = b.end_row;
    copy_rows(editor, b_start, b_end, &merged);
    // Each block keeps its own trailing separator; make sure the one that
    // ends up first has one so the two markers never touch.
    if (merged.len == 0 || !line_blank_sv(str_view(&merged.items[merged.len - 1]))) strlist_push_cstr(&merged, "");
    const int block_b = (int)merged.len;
    const int cursor_offset = cur_row - (cell_index == a_idx ? a_start : b_start);
    copy_rows(editor, a_start, a_end, &merged);
    editor_notebook_host_replace_lines(editor, a_start, b_end, &merged);
    strlist_free(&merged);
    new_start = cell_index == a_idx ? a_start + block_b : a_start;
    editor_notebook_host_cursor(editor, &cur_row, &cur_col);  // the column as the edit left it
    editor_notebook_host_set_cursor(editor, max_i(0, new_start + max_i(0, cursor_offset)), cur_col, true);
    editor_notebook_refresh(editor, buffer_id);
}

bool editor_notebook_goto_cell(EditorState *editor, int cell_index) {
    int buffer_id;
    NotebookSession *sess = current_session(editor, &buffer_id);
    if (!sess || sess->spans.len == 0) return false;
    cell_index = max_i(0, min_i(cell_index, (int)sess->spans.len - 1));
    const NbCellSpan *span = &sess->spans.items[cell_index];
    const int row = span->end_row > span->first_row ? span->first_row : (span->marker_row >= 0 ? span->marker_row : span->first_row);
    editor_notebook_host_set_cursor(editor, max_i(0, min_i(row, cur_line_count(editor) - 1)), 0, false);
    return true;
}

// --- Files --------------------------------------------------------------------------

#include "base/fs.h"
#include "image_doc.h"

// The directory part of `path` (up to its last '/'), appended.
static void parent_dir(StrView path, Str *out) {
    size_t i = path.len;
    while (i > 0 && path.ptr[i - 1] != '/') i--;
    if (i > 1) str_append(out, sv_make(path.ptr, i - 1));
}

// Writes `bytes` to `path` unless it already holds exactly them (a re-run
// that drew the same plot leaves the file, and its mtime, alone).
static bool write_file_if_changed(const char *path, StrView bytes) {
    uint64_t size = 0;
    if (fs_file_size(path, &size) && size == bytes.len) {
        Str old = STR_INIT;
        const bool same = fs_read_file(path, &old) && sv_eq(str_view(&old), bytes);
        str_free(&old);
        if (same) return true;
    }
    Str dir = STR_INIT;
    parent_dir(sv_from_cstr(path), &dir);
    if (dir.len) fs_mkdir_p(str_cstr(&dir));
    str_free(&dir);
    return fs_write_file(path, bytes);
}

void editor_notebook_export_figures(EditorState *editor, NotebookSession *sess, const NbCell *cell) {
#if defined(__EMSCRIPTEN__)
    (void)editor;
    (void)sess;
    (void)cell;
#else
    if (sess->format != NB_FORMAT_RMD) return;
    int ci = -1;
    for (size_t i = 0; i < sess->doc.cells.len; i++)
        if (&sess->doc.cells.items[i] == cell) ci = (int)i;
    Str base = STR_INIT;
    editor_notebook_host_figure_base(editor, sess->buffer_id, ci, &base);
    if (base.len == 0) return;
    StrMap *exported = &editor->notebook_exported_figures_;
    if (!exported->core.value_size) strmap_init(exported, sizeof(char));
    Str path = STR_INIT, png = STR_INIT;
    char num[32];
    int n = 0;
    for (size_t i = 0; i < cell->outputs.len; i++) {
        const NbOutput *out = &cell->outputs.items[i];
        if (out->image_png.len == 0) continue;
        str_set(&path, str_view(&base));
        snprintf(num, sizeof num, "%d.png", ++n);
        str_append_cstr(&path, num);
        str_clear(&png);
        image_base64_decode(str_view(&out->image_png), &png);
        if (!write_file_if_changed(str_cstr(&path), str_view(&png))) {
            str_set(&editor->status_message_, sv_from_cstr("Notebook: could not write "));
            str_append(&editor->status_message_, str_view(&path));
            str_free(&path);
            str_free(&png);
            str_free(&base);
            return;
        }
        bool added;
        *(char *)strmap_put(exported, str_view(&path), &added) = 1;
    }
    // Plots an earlier run of this chunk drew and this one didn't -- only
    // ever files mep wrote itself, never one that merely shares the name.
    for (int k = n + 1;; k++) {
        str_set(&path, str_view(&base));
        snprintf(num, sizeof num, "%d.png", k);
        str_append_cstr(&path, num);
        if (!strmap_remove(exported, str_view(&path), NULL)) break;
        fs_remove(str_cstr(&path));
    }
    if (n > 0) {
        snprintf(num, sizeof num, "%d", n);
        str_set(&editor->status_message_, sv_from_cstr("Notebook: "));
        str_append_cstr(&editor->status_message_, num);
        str_append_cstr(&editor->status_message_, n == 1 ? " plot" : " plots");
        str_append_cstr(&editor->status_message_, " saved as ");
        str_append(&editor->status_message_, str_view(&base));
        str_append_cstr(&editor->status_message_, "*.png");
    }
    str_free(&path);
    str_free(&png);
    str_free(&base);
#endif
}

void editor_notebook_write_cache(EditorState *editor, int buffer_id) {
#if defined(__EMSCRIPTEN__)
    (void)editor;
    (void)buffer_id;
#else
    NotebookSession *sess = editor_notebook_find(editor, buffer_id);
    if (!sess || sess->format != NB_FORMAT_RMD) return;
    Str path = STR_INIT;
    editor_notebook_host_cache_path(editor, buffer_id, &path);
    if (path.len == 0) return;
    editor_notebook_sync_text(editor, sess);
    bool any = false;
    for (size_t i = 0; i < sess->doc.cells.len; i++)
        any = any || sess->doc.cells.items[i].outputs.len || sess->doc.cells.items[i].execution_count >= 0;
    if (!any) {
        fs_remove(str_cstr(&path));
        str_free(&path);
        return;
    }
    Str dir = STR_INIT;
    parent_dir(str_view(&path), &dir);
    if (dir.len) fs_mkdir_p(str_cstr(&dir));
    str_free(&dir);
    // Written beside and renamed over, so a crash mid-write can't leave a
    // half file that silently drops every cached output next time.
    Str tmp = str_from(str_view(&path));
    str_append_cstr(&tmp, ".tmp");
    Str text = STR_INIT;
    nb_serialize_output_cache(&sess->doc, sess->spans.items, sess->spans.len, &text);
    if (fs_write_file(str_cstr(&tmp), str_view(&text))) fs_rename(str_cstr(&tmp), str_cstr(&path));
    str_free(&text);
    str_free(&tmp);
    str_free(&path);
#endif
}

bool editor_notebook_save(EditorState *editor, int buffer_id, const char *path, Str *error) {
    NotebookSession *sess = editor_notebook_find(editor, buffer_id);
    if (!sess) {
        if (error) str_set(error, sv_from_cstr("not a notebook buffer"));
        return false;
    }
    editor_notebook_sync_text(editor, sess);
    Str text = STR_INIT;
    nb_serialize(&sess->doc, &text);
    const bool ok = fs_write_file(path, str_view(&text));
    str_free(&text);
    if (!ok && error) str_set(error, sv_from_cstr("can't open file for writing"));
    return ok;
}
