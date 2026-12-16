// Pure-C core: src/editor_notebook.cpp translated (plans/PURE_C_SPRINT_PLAN.md
// S3, plans/pure_c_translation_brief.md). Translated from the C++ as
// written; the C++ comments that explain behaviour are kept.
//
// --- Jupyter notebook panes (notebook_doc.h) ------------------------------
//
// A notebook buffer's lines ARE its cell sources (percent format); this
// section owns everything the text can't carry -- outputs, execution
// counts, the kernel process and its queue -- and the cell-structure
// edits (insert/delete/move/retype) that are just undoable line splices
// on Buf(), same shape as KanbanNewCard/KanbanMoveCardBefore above.
// Rendering (cell headers, left bars, output blocks) is DrawPane's, in
// ui_pane_3.c.
//
// NotebookHandleKernelLine / NotebookKernelExited / NotebookScriptOutput /
// NotebookScriptExited (editor_api.h's ed_notebook_handle_kernel_line,
// ed_notebook_kernel_exited, ed_notebook_script_output,
// ed_notebook_script_exited) were declared in the C++ editor.h but had no
// definition and no caller there: their behaviour lives in editor_notebook.c
// (its static kernel_line, on_kernel_exit, script_line and script_exited,
// which the job callbacks reach directly). So they get no definition here
// either.

#include "editor.h"
#include "editor_helpers.h"
#include "editor_internal.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/str.h"
#include "editor_notebook.h"
#include "image_doc.h"
#include "job.h"
#include "json.h"
#include "lua_env.h"
#include "notebook_doc.h"
#include "persist.h"
#include "platform_compat.h"

static int max_int(int a, int b) { return a > b ? a : b; }

bool ed_is_notebook_buffer(EditorState *e, int buffer_id) { return editor_notebook_find(e, buffer_id) != NULL; }

const NotebookSession *ed_get_notebook(EditorState *e, int buffer_id) { return editor_notebook_find(e, buffer_id); }

NotebookSession *ed_get_notebook_mutable(EditorState *e, int buffer_id) { return editor_notebook_find(e, buffer_id); }

// The lines as views (mepc::views), for the nb_* scanners; caller frees.
static StrView *line_views(const StrList *lines) {
    StrView *v = (StrView *)malloc((lines->len ? lines->len : 1) * sizeof *v);
    for (size_t i = 0; i < lines->len; i++) v[i] = str_view(&lines->items[i]);
    return v;
}

NbSpanArray ed_notebook_scan(EditorState *e, const NotebookSession *sess) {
    NbSpanArray spans = ARRAY_INIT;
    if (sess->buffer_id < 0 || sess->buffer_id >= (int)e->buffers_.len) return spans;
    const BufferCore *buf = ed_buffer_at(e, (size_t)sess->buffer_id);
    StrView *v = line_views(&buf->lines);
    if (sess->format == NB_FORMAT_RMD)
        nb_scan_rmd_chunks(v, buf->lines.len, &spans);
    else
        nb_scan_cells(v, buf->lines.len, &spans);
    free(v);
    return spans;
}

int ed_notebook_trailing_slots(EditorState *e, int buffer_id, int row) {
    return editor_notebook_trailing_slots(e, buffer_id, row);
}

void ed_open_notebook_in_place(EditorState *e, StrView path, StrView json_text) {
    int buffer_id = -1;
    for (size_t i = 0; i < e->buffers_.len; i++) {
        if (!ed_buffer_in_active_workspace(e, (int)i)) continue;
        const BufferCore *b = ed_buffer_at(e, i);
        if (b->filename.len != 0 && sv_eq(str_view(&b->filename), path) && ed_is_notebook_buffer(e, (int)i)) {
            buffer_id = (int)i;
            break;
        }
    }
    if (buffer_id < 0) {
        NbDoc doc;
        nb_doc_init(&doc);
        Str error = STR_INIT;
        if (!nb_parse(json_text, &doc, &error)) {
            nb_doc_free(&doc);
            // Not a notebook we can read: show the raw JSON as text so the
            // user can at least see (and fix) it, and say why.
            bool existed = false;
            int id = ed_find_or_create_buffer(e, path, &existed);
            if (id < 0) {
                str_free(&error);
                return;
            }
            ed_cur_pane(e)->buffer_id = id;
            ed_cur_pane(e)->cursor = (CursorPos){0, 0};
            ed_cur_pane(e)->scroll_row = 0;
            str_clear(&e->status_message_);
            str_append(&e->status_message_, SV_LIT("E-\""));
            str_append(&e->status_message_, path);
            str_append(&e->status_message_, SV_LIT("\" opened as text: "));
            str_append(&e->status_message_, str_view(&error));
            str_free(&error);
            return;
        }
        str_free(&error);
        buffer_id = ed_create_empty_buffer(e);
        BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
        str_set(&buf->filename, path);
        strlist_free(&buf->lines);
        nb_to_lines(&doc, &buf->lines);
        buf->modified = false;
        ed_notebook_sync_from_text(e, editor_notebook_create(e, buffer_id, NB_FORMAT_IPYNB, &doc));
        nb_doc_free(&doc);
        // Same reasoning as ConvertHtmlBufferToText's bump: the polling
        // mep.on_buffer_changed hooks (syntax highlighting) should see
        // this buffer's fresh content without waiting for an edit.
        e->change_epoch_++;
    }
    ed_cur_pane(e)->buffer_id = buffer_id;
    ed_cur_pane(e)->cursor = (CursorPos){0, 0};
    ed_cur_pane(e)->scroll_row = 0;
    e->pending_g_ = false;
    const NotebookSession *sess = ed_get_notebook(e, buffer_id);
    str_clear(&e->status_message_);
    str_append(&e->status_message_, SV_LIT("\""));
    str_append(&e->status_message_, path);
    str_appendf(&e->status_message_, "\" %zu cells loaded", sess->doc.cells.len);
}

bool ed_is_rmd_notebook(EditorState *e, int buffer_id) {
    const NotebookSession *sess = ed_get_notebook(e, buffer_id);
    return sess && sess->format == NB_FORMAT_RMD;
}

void ed_open_rmd_session(EditorState *e, int buffer_id) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len || ed_is_notebook_buffer(e, buffer_id)) return;
    NbDoc doc;
    nb_doc_init(&doc);
    json_set_object(&doc.metadata);
    NotebookSession *live = editor_notebook_create(e, buffer_id, NB_FORMAT_RMD, &doc);
    nb_doc_free(&doc);
    ed_notebook_sync_from_text(e, live);
#if !defined(__EMSCRIPTEN__)
    Str cache = ed_notebook_output_cache_path(e, buffer_id);
    if (cache.len != 0) {
        Str text = STR_INIT;
        if (fs_read_file(str_cstr(&cache), &text)) {
            if (nb_apply_output_cache(&live->doc, str_view(&text)) > 0) {
                // In[N] carries on after the highest restored count, so a
                // fresh run never repeats a number already on screen.
                for (size_t i = 0; i < live->doc.cells.len; i++) {
                    const NbCell *c = &live->doc.cells.items[i];
                    live->next_execution_count = max_int(live->next_execution_count, c->execution_count + 1);
                }
            }
        }
        str_free(&text);
    }
    str_free(&cache);
#endif
    ed_notebook_rebuild_slot_cache(e, live);
}

// NotebookContentKey: nb_content_key's 16 hex digits, appended to `out`.
static void append_content_key(Str *out, StrView data) {
    char key[17];
    nb_content_key(data, key);
    str_append_cstr(out, key);
}

Str ed_notebook_output_cache_path(EditorState *e, int buffer_id) {
    Str result = STR_INIT;
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return result;
    const BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    if (buf->filename.len == 0) return result;
    Str data = persist_data_dir();
    if (data.len == 0) {
        str_free(&data);
        return result;
    }
    // Keyed by the document's absolute path: outputs follow the file, not
    // whichever project or cwd it was opened from.
    Str full = ed_resolve_buffer_path(e, buf, str_view(&buf->filename));
    Str abs = STR_INIT;
    if (fs_weakly_canonical(str_cstr(&full), &abs)) str_set(&full, str_view(&abs));
    str_free(&abs);
    str_append(&result, str_view(&data));
    str_append(&result, SV_LIT("/notebook-cache/"));
    append_content_key(&result, str_view(&full));
    str_append(&result, SV_LIT(".json"));
    str_free(&full);
    str_free(&data);
    return result;
}

// std::filesystem::path(p).parent_path() for a '/'-separated path: everything
// before the last separator ("/" for a root child, "" when there is none).
static void parent_path(StrView p, Str *out) {
    str_clear(out);
    size_t slash = sv_rfind_char(p, '/');
    if (slash == SV_NPOS) return;
    // Redundant separators before the file name belong to neither part.
    while (slash > 0 && p.ptr[slash - 1] == '/') slash--;
    if (slash == 0) {
        str_append(out, SV_LIT("/"));
        return;
    }
    str_append(out, sv_make(p.ptr, slash));
}

// Writes `bytes` to `path` unless it already holds exactly them (a re-run
// that drew the same plot leaves the file, and its mtime, alone).
static bool write_file_if_changed(const char *path, StrView bytes) {
    uint64_t size = 0;
    if (fs_file_size(path, &size) && size == bytes.len) {
        Str old = STR_INIT;
        const bool read = fs_read_file(path, &old);
        const bool same = read && old.len == bytes.len && (bytes.len == 0 || memcmp(old.ptr, bytes.ptr, bytes.len) == 0);
        str_free(&old);
        if (same) return true;
    }
    Str dir = STR_INIT;
    parent_path(sv_from_cstr(path), &dir);
    if (dir.len != 0) fs_mkdir_p(str_cstr(&dir));  // (errors ignored, as create_directories' ec was)
    str_free(&dir);
    return fs_write_file(path, bytes);
}

// A chunk label as a file name: knitr keeps letters, digits, `-`, `_`, `.`.
static void figure_file_stem(StrView label, Str *out) {
    for (size_t i = 0; i < label.len; i++) {
        const char c = label.ptr[i];
        str_push(out, (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.') ? c : '_');
    }
}

Str ed_notebook_figure_base(EditorState *e, int buffer_id, int cell_index) {
    Str result = STR_INIT;
    NotebookSession *sess = ed_get_notebook_mutable(e, buffer_id);
    if (!sess || sess->format != NB_FORMAT_RMD || cell_index < 0) return result;
    const size_t ci = (size_t)cell_index;
    if (ci >= sess->doc.cells.len || ci >= sess->spans.len) return result;
    const BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    if (buf->filename.len == 0) return result;
    // The chunk's own fig.path= wins over the document-wide prefix.
    Str prefix = str_from(str_view(&e->notebook_fig_path_));
    const NbCellSpan *span = &sess->spans.items[ci];
    NbRmdChunkHeader h;
    nb_rmd_header_init(&h);
    if (span->marker_row >= 0 && span->marker_row < (int)buf->lines.len &&
        nb_parse_rmd_chunk_header(str_view(&buf->lines.items[(size_t)span->marker_row]), &h, NULL)) {
        for (size_t i = 0; i < h.options.len; i++) {
            const StrView key = str_view(&h.options.items[i].key);
            const StrView value = str_view(&h.options.items[i].value);
            if (!sv_eq_cstr(key, "fig.path") || value.len < 2) continue;
            const char q = value.ptr[0];
            if ((q == '"' || q == '\'') && value.ptr[value.len - 1] == q) str_set(&prefix, sv_make(value.ptr + 1, value.len - 2));
        }
    }
    nb_rmd_header_free(&h);
    if (prefix.len == 0) {
        str_free(&prefix);
        return result;
    }
    // An unlabeled chunk is knitr's unnamed-chunk-<i>, counting every
    // unlabeled chunk from the top.
    Str label = str_from(str_view(&span->label));
    if (label.len == 0) {
        int unnamed = 0;
        for (size_t i = 0; i <= ci; i++) {
            if (sess->spans.items[i].type == NB_CELL_CODE && sess->spans.items[i].label.len == 0) unnamed++;
        }
        str_appendf(&label, "unnamed-chunk-%d", unnamed);
    }
    Str resolved = ed_resolve_buffer_path(e, buf, str_view(&buf->filename));
    Str dir = STR_INIT;
    parent_path(str_view(&resolved), &dir);
    str_free(&resolved);
    // dir / (prefix + stem + "-"): an absolute right-hand side replaces dir.
    Str rhs = str_from(str_view(&prefix));
    figure_file_stem(str_view(&label), &rhs);
    str_push(&rhs, '-');
    if (dir.len != 0 && rhs.ptr[0] != '/') {
        str_append(&result, str_view(&dir));
        if (dir.ptr[dir.len - 1] != '/') str_push(&result, '/');
    }
    str_append(&result, str_view(&rhs));
    path_lexically_normal(&result);
    str_free(&rhs);
    str_free(&dir);
    str_free(&label);
    str_free(&prefix);
    return result;
}

Str ed_notebook_figure_path(EditorState *e, int buffer_id, int cell_index, int out_index) {
    Str base = ed_notebook_figure_base(e, buffer_id, cell_index);
    if (base.len == 0) return base;
    const NbCell *cell = &ed_get_notebook_mutable(e, buffer_id)->doc.cells.items[(size_t)cell_index];
    if (out_index < 0 || out_index >= (int)cell->outputs.len || cell->outputs.items[(size_t)out_index].image_png.len == 0) {
        str_free(&base);
        return base;
    }
    // knitr numbers a chunk's plots from 1, in the order drawn.
    int nth = 0;
    for (int k = 0; k <= out_index; k++) nth += cell->outputs.items[(size_t)k].image_png.len == 0 ? 0 : 1;
    str_appendf(&base, "%d.png", nth);
    return base;
}

void ed_notebook_open_figure(EditorState *e, int buffer_id, int cell_index, int out_index) {
    NotebookSession *sess = ed_get_notebook_mutable(e, buffer_id);
    if (!sess || cell_index < 0 || cell_index >= (int)sess->doc.cells.len) return;
    const NbCell *cell = &sess->doc.cells.items[(size_t)cell_index];
    if (out_index < 0 || out_index >= (int)cell->outputs.len) return;
    const NbOutput *out = &cell->outputs.items[(size_t)out_index];
    if (out->image_png.len == 0) return;
    Str path = ed_notebook_figure_path(e, buffer_id, cell_index, out_index);
    // An .ipynb's plots (or an .Rmd's with export off) go to a scratch file.
    if (path.len == 0) {
        Str data = persist_data_dir();
        str_append(&path, str_view(&data));
        str_free(&data);
        str_append(&path, SV_LIT("/notebook-figures/"));
        append_content_key(&path, str_view(&out->image_png));
        str_append(&path, SV_LIT(".png"));
    }
    Str bytes = STR_INIT;
    image_base64_decode(str_view(&out->image_png), &bytes);
    const bool wrote = write_file_if_changed(str_cstr(&path), str_view(&bytes));
    str_free(&bytes);
    if (!wrote) {
        str_clear(&e->status_message_);
        str_append(&e->status_message_, SV_LIT("Notebook: could not write "));
        str_append(&e->status_message_, str_view(&path));
        str_free(&path);
        return;
    }
    // Reopening a path re-decodes it (OpenImageInPlace), so a re-run's
    // plot replaces the one shown.
    if (e->notebook_figure_pane_id_ >= 0 && e->notebook_figure_pane_id_ != ed_active_pane_id(e) &&
        ed_focus_pane_by_id_for_lua(e, e->notebook_figure_pane_id_)) {
        ed_load_file(e, str_view(&path), false);
    } else {
        ed_split_pane_right(e, str_view(&path));
        e->notebook_figure_pane_id_ = ed_active_pane_id(e);
    }
    str_clear(&e->status_message_);
    str_append(&e->status_message_, SV_LIT("Notebook: "));
    str_append(&e->status_message_, str_view(&path));
    str_free(&path);
}

int ed_notebook_rmd_chunk_at_cursor(EditorState *e) {
    const int buffer_id = ed_cur_pane(e)->buffer_id;
    if (!ed_is_rmd_notebook(e, buffer_id)) return -1;
    const NotebookSession *sess = ed_notebook_refresh(e, buffer_id);
    if (!sess) return -1;
    int idx = nb_span_at_row(sess->spans.items, sess->spans.len, ed_cur_pane(e)->cursor.row);
    if (idx < 0 || sess->spans.items[(size_t)idx].type != NB_CELL_CODE) return -1;
    return idx;
}

int ed_notebook_cell_at_cursor(EditorState *e) {
    const NotebookSession *sess = ed_notebook_refresh(e, ed_cur_pane(e)->buffer_id);
    if (!sess) return -1;
    return nb_span_at_row(sess->spans.items, sess->spans.len, ed_cur_pane(e)->cursor.row);
}

// --- Kernel -----------------------------------------------------------------

Str ed_notebook_kernel_cwd(EditorState *e, int buffer_id) {
    // The kernel's cwd is the notebook's own directory (relative paths in
    // cells resolve the way they do under `jupyter notebook`), falling
    // back to the workspace root for an unsaved one.
    Str cwd = STR_INIT;
    if (buffer_id >= 0 && buffer_id < (int)e->buffers_.len) {
        const BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
        if (buf->filename.len != 0) {
            Str full = ed_resolve_buffer_path(e, buf, str_view(&buf->filename));
            size_t slash = sv_rfind_char(str_view(&full), '/');
            if (slash != SV_NPOS && slash > 0) str_set(&cwd, sv_make(full.ptr, slash));
            str_free(&full);
        }
    }
    if (cwd.len == 0) {
        str_free(&cwd);
        cwd = ed_active_root(e);
    }
    return cwd;
}

void ed_notebook_run_cell_at_cursor(EditorState *e, bool advance, bool insert_below) {
    int buffer_id = ed_cur_pane(e)->buffer_id;
    int idx = ed_notebook_cell_at_cursor(e);
    if (idx < 0) return;
    ed_notebook_run_cell(e, buffer_id, idx);
    if (insert_below) {
        ed_notebook_insert_cell(e, idx, /*below=*/true, NB_CELL_CODE);
        return;
    }
    if (!advance) return;
    const NotebookSession *sess = ed_notebook_refresh(e, buffer_id);
    if (!sess) return;
    if (idx + 1 < (int)sess->spans.len) {
        ed_notebook_goto_cell(e, idx + 1);
    } else {
        ed_notebook_insert_cell(e, idx, /*below=*/true, NB_CELL_CODE);
    }
}

// --- Per-cell kernels -------------------------------------------------------

// Whether the first word of `command` names an executable found on PATH
// (or is itself an absolute/relative path to one). Used to drop kernels
// whose interpreter isn't installed here from the dropdown.
static bool notebook_command_available(const Str *program) {
    if (program->len == 0) return false;
    // A name carrying a path separator is a path, not something to look
    // up -- checked directly. '\\' counts too on Windows, where it is the
    // usual one.
    const bool is_path = sv_find_char(str_view(program), '/', 0) != SV_NPOS
#if defined(_WIN32)
                         || sv_find_char(str_view(program), '\\', 0) != SV_NPOS
#endif
        ;
    if (is_path) return platform_is_executable_file(str_view(program));
    // The PATH walk itself differs per platform (separator, executable
    // extensions, how "executable" is even defined) -- see
    // platform_compat.h.
    return platform_program_on_path(str_cstr(program));
}

void ed_set_notebook_kernels(EditorState *e, const NbKernelSpecArray *specs_in) {
    // (By value in C++: a copy, so `specs_in` may be one of the fields set here.)
    NbKernelSpecArray specs = ARRAY_INIT;
    nb_kernel_spec_list_copy(&specs, specs_in);
    for (size_t i = 0; i < specs.len; i++) {
        NbKernelSpec *spec = &specs.items[i];
        if (spec->display_name.len == 0) str_set(&spec->display_name, str_view(&spec->name));
    }
    nb_kernel_spec_list_copy(&e->notebook_kernels_configured_, &specs);
    NbKernelSpecArray kept = ARRAY_INIT;
    for (size_t i = 0; i < specs.len; i++) {
        NbKernelSpec *spec = &specs.items[i];
        if (spec->name.len == 0) continue;
        // The built-in python3 kernel with no command of its own is
        // steered by notebook_python_; keep it regardless (a missing
        // interpreter surfaces as a run error, same as before). Every
        // other kernel is dropped when its program isn't on PATH so the
        // dropdown never offers a kernel that can't run.
        bool builtin_python = spec->mode == NB_KERNEL_PYTHON && spec->command.len == 0;
        Str program = spec->command.len == 0 ? (Str)STR_INIT : str_from(str_view(&spec->command.items[0]));
        if (spec->mode == NB_KERNEL_R && program.len == 0) str_set(&program, SV_LIT("Rscript"));
        const bool available = builtin_python || notebook_command_available(&program);
        str_free(&program);
        if (!available) continue;
        if (spec->mode == NB_KERNEL_R && spec->command.len == 0) strlist_push(&spec->command, SV_LIT("Rscript"));
        array_push(&kept, *spec);  // moved: the source slot is emptied
        memset(spec, 0, sizeof *spec);
    }
    if (kept.len == 0) {
        NbKernelSpec python;
        memset(&python, 0, sizeof python);
        python.name = str_from(SV_LIT("python3"));
        python.display_name = str_from(SV_LIT("Python 3"));
        python.language = str_from(SV_LIT("py"));
        python.mode = NB_KERNEL_PYTHON;
        array_push(&kept, python);
    }
    editor_notebook_specs_free(&specs);
    editor_notebook_specs_free(&e->notebook_kernels_);
    e->notebook_kernels_ = kept;
    // A kernel that just became runnable (its project's environment
    // arrived) starts whatever was queued for it.
    for (size_t i = 0; i < editor_notebook_count(e); ++i) ed_notebook_pump_queue(e, editor_notebook_at(e, i));
}

void ed_set_direnv_pending(EditorState *e, bool pending) {
    if (pending == e->direnv_pending_) return;
    e->direnv_pending_ = pending;
    if (pending) return;
    // The environment is in (or failed to load): which kernels exist may
    // have changed with $PATH, and anything queued meanwhile runs now.
    ed_set_notebook_kernels(e, &e->notebook_kernels_configured_);
    // A kernel already running was started from the old $PATH -- an R
    // whose library lacks what the flake just added, say. Restarting is
    // the user's call (it drops the session's state), so only say so.
    const char *path_now = getenv("PATH");
    const StrView now = path_now ? sv_from_cstr(path_now) : SV_LIT("");
    for (size_t i = 0; i < editor_notebook_count(e); ++i) {
        const NotebookSession *sess = editor_notebook_at(e, i);
        for (size_t k = 0; k < sess->kernels.len; k++) {
            const NotebookKernelProc *kp = &sess->kernels.items[k].proc;
            if (kp->job != 0 && job_manager_is_running(kp->job) && !sv_eq(str_view(&kp->spawn_path), now)) {
                str_set(&e->status_message_, SV_LIT("Notebook: the project environment changed; restart the kernel (<leader>j0) "
                                                    "to use it"));
                return;
            }
        }
    }
}

Str ed_notebook_default_kernel_name(EditorState *e, int buffer_id) {
    const NotebookSession *sess = ed_get_notebook(e, buffer_id);
    if (!sess) return (Str)STR_INIT;
    return nb_default_kernel(&sess->doc.metadata, e->notebook_kernels_.items, e->notebook_kernels_.len);
}

Str ed_notebook_cell_kernel_name(EditorState *e, int buffer_id, int cell_index) {
    const NotebookSession *sess = ed_notebook_refresh(e, buffer_id);
    if (!sess) return (Str)STR_INIT;
    if (cell_index < 0) cell_index = nb_span_at_row(sess->spans.items, sess->spans.len, ed_cur_pane(e)->cursor.row);
    if (cell_index < 0 || cell_index >= (int)sess->doc.cells.len) return (Str)STR_INIT;
    Str name = str_from(nb_cell_kernel(&sess->doc.cells.items[(size_t)cell_index]));
    if (name.len == 0) {
        str_free(&name);
        name = nb_default_kernel(&sess->doc.metadata, e->notebook_kernels_.items, e->notebook_kernels_.len);
    }
    return name;
}

bool ed_notebook_set_cell_kernel(EditorState *e, int buffer_id, int cell_index, StrView name) {
    NotebookSession *sess = ed_get_notebook_mutable(e, buffer_id);
    if (!sess) return false;
    if (sess->format == NB_FORMAT_RMD) {
        str_set(&e->status_message_, SV_LIT("Notebook: an R Markdown chunk's engine ({r}, {python}, ...) picks its kernel"));
        return false;
    }
    ed_notebook_sync_from_text(e, sess);
    if (cell_index < 0) cell_index = nb_span_at_row(sess->spans.items, sess->spans.len, ed_cur_pane(e)->cursor.row);
    if (cell_index < 0 || cell_index >= (int)sess->doc.cells.len) return false;
    NbCell *cell = &sess->doc.cells.items[(size_t)cell_index];
    // Store "" (follow the notebook default) as an absent key rather than
    // an explicit empty one, so a cell on the default kernel writes no
    // extra metadata to the file.
    Str effective_default = nb_default_kernel(&sess->doc.metadata, e->notebook_kernels_.items, e->notebook_kernels_.len);
    if (name.len == 0 || sv_eq(name, str_view(&effective_default))) {
        nb_set_cell_kernel(cell, SV_LIT(""));
    } else {
        nb_set_cell_kernel(cell, name);
    }
    str_free(&effective_default);
    if (buffer_id >= 0 && buffer_id < (int)e->buffers_.len) ed_buffer_at(e, (size_t)buffer_id)->modified = true;
    // The cell body is highlighted with its kernel's language, so a kernel
    // change re-colors it -- ask the Lua syntax layer to re-run.
    if (e->lua_) lua_env_do_string(e->lua_, "if mep.syntax_auto then mep.syntax_highlight() end");
    return true;
}

const NotebookKernelProc *ed_notebook_kernel_state(EditorState *e, int buffer_id, StrView name) {
    NotebookSession *sess = editor_notebook_find(e, buffer_id);
    return sess ? editor_notebook_kernel_find(sess, name) : NULL;
}

Str ed_notebook_cell_language_at_row(EditorState *e, int buffer_id, int row) {
    const NotebookSession *sess = ed_notebook_refresh(e, buffer_id);
    if (!sess) return (Str)STR_INIT;
    int idx = nb_span_at_row(sess->spans.items, sess->spans.len, row);
    if (idx < 0 || idx >= (int)sess->spans.len) return (Str)STR_INIT;
    const NbCellSpan *span = &sess->spans.items[(size_t)idx];
    if (span->type == NB_CELL_MARKDOWN) return str_from(SV_LIT("md"));
    if (span->type != NB_CELL_CODE) return (Str)STR_INIT;
    Str name = idx < (int)sess->doc.cells.len ? str_from(nb_cell_kernel(&sess->doc.cells.items[(size_t)idx])) : (Str)STR_INIT;
    if (name.len == 0) {
        str_free(&name);
        name = nb_default_kernel(&sess->doc.metadata, e->notebook_kernels_.items, e->notebook_kernels_.len);
    }
    const int spec = nb_find_kernel(e->notebook_kernels_.items, e->notebook_kernels_.len, str_view(&name));
    str_free(&name);
    return spec >= 0 ? str_from(str_view(&e->notebook_kernels_.items[(size_t)spec].language)) : str_from(SV_LIT("py"));
}

bool ed_notebook_cell_lsp_context(EditorState *e, int buffer_id, int row, int *first_row, int *end_row, Str *language) {
    const NotebookSession *sess = ed_notebook_refresh(e, buffer_id);
    if (!sess) return false;
    int idx = nb_span_at_row(sess->spans.items, sess->spans.len, row);
    if (idx < 0 || idx >= (int)sess->spans.len) return false;
    const NbCellSpan *span = &sess->spans.items[(size_t)idx];
    // A marker selects the cell in the UI, but isn't source text the kernel
    // (or an LSP) can parse.
    if (span->type != NB_CELL_CODE || row < span->first_row || row >= span->end_row) return false;
    // Copied first: NotebookCellLanguageAtRow refreshes the session, which
    // can reallocate `spans` under the reference (it read freed memory).
    const int span_first = span->first_row, span_end = span->end_row;
    Str lang = ed_notebook_cell_language_at_row(e, buffer_id, row);
    if (lang.len == 0) {
        str_free(&lang);
        return false;
    }
    if (first_row) *first_row = span_first;
    if (end_row) *end_row = span_end;
    if (language) {
        str_free(language);
        *language = lang;
    } else {
        str_free(&lang);
    }
    return true;
}

// --- Forwarders to editor_notebook.c -----------------------------------------------

void ed_notebook_sync_from_text(EditorState *e, NotebookSession *sess) { editor_notebook_sync_text(e, sess); }
void ed_notebook_apply_rmd_kernels(EditorState *e, NotebookSession *sess) { editor_notebook_apply_rmd_kernels(e, sess); }
void ed_notebook_rebuild_slot_cache(EditorState *e, NotebookSession *sess) { editor_notebook_rebuild_slot_cache(e, sess); }
const NotebookSession *ed_notebook_refresh(EditorState *e, int buffer_id) { return editor_notebook_refresh(e, buffer_id); }
NotebookKernelProc *ed_notebook_ensure_kernel(EditorState *e, NotebookSession *sess, StrView kernel_name) {
    return editor_notebook_ensure_kernel(e, sess, kernel_name);
}
void ed_notebook_pump_queue(EditorState *e, NotebookSession *sess) { editor_notebook_pump(e, sess); }
void ed_notebook_fail_running_cell(EditorState *e, NbCell *cell, StrView reason) {
    (void)e;
    editor_notebook_fail_running_cell(cell, reason);
}
void ed_notebook_fail_running(EditorState *e, NotebookSession *sess, StrView reason) {
    (void)e;
    editor_notebook_fail_running(sess, reason);
}
void ed_notebook_finish_running(EditorState *e, NotebookSession *sess, NbCell *cell) {
    editor_notebook_finish_running(e, sess, cell);
}
bool ed_notebook_run_cell(EditorState *e, int buffer_id, int cell_index) {
    if (cell_index < 0) {
        if (buffer_id != ed_cur_pane(e)->buffer_id) return false;
        cell_index = ed_notebook_cell_at_cursor(e);
        if (cell_index < 0) return false;
    }
    return editor_notebook_run_cell(e, buffer_id, cell_index);
}
void ed_notebook_run_all(EditorState *e, int buffer_id) { editor_notebook_run_all(e, buffer_id); }
void ed_notebook_interrupt(EditorState *e, int buffer_id) { editor_notebook_interrupt(e, buffer_id); }
void ed_notebook_restart_kernel(EditorState *e, int buffer_id) { editor_notebook_restart_kernel(e, buffer_id); }
void ed_notebook_kill_kernels(EditorState *e, NotebookSession *sess) {
    (void)e;
    editor_notebook_kill_kernels(sess);
}
void ed_notebook_clear_outputs(EditorState *e, int buffer_id, int cell_index) {
    editor_notebook_clear_outputs(e, buffer_id, cell_index);
}
void ed_notebook_close_session(EditorState *e, int buffer_id) { editor_notebook_close_session(e, buffer_id); }

// --- Host functions for editor_notebook.c ------------------------------------------

// SpecsToC: appends C copies of `specs` to `out`.
static void specs_to_c(const NbKernelSpecArray *specs, NbKernelSpecArray *out) {
    for (size_t i = 0; i < specs->len; i++) {
        NbKernelSpec c;
        memset(&c, 0, sizeof c);
        nb_kernel_spec_copy(&c, &specs->items[i]);
        array_push(out, c);
    }
}

void ed_notebook_host_kernels(EditorState *e, bool configured, NbKernelSpecArray *out) {
    specs_to_c(configured ? &e->notebook_kernels_configured_ : &e->notebook_kernels_, out);
}
const char *ed_notebook_host_python(EditorState *e) { return str_cstr(&e->notebook_python_); }

void editor_notebook_host_kernels(const EditorState *editor, bool configured, NbKernelSpecArray *out) {
    ed_notebook_host_kernels((EditorState *)editor, configured, out);
}
const char *editor_notebook_host_python(const EditorState *editor) { return ed_notebook_host_python((EditorState *)editor); }
void editor_notebook_host_cwd(EditorState *editor, int buffer_id, Str *out) {
    Str cwd = ed_notebook_host_cwd(editor, buffer_id);
    str_append(out, str_view(&cwd));
    str_free(&cwd);
}
const StrList *editor_notebook_host_lines(EditorState *editor, int buffer_id) {
    if (buffer_id < 0 || buffer_id >= ed_buffer_count_for_lua(editor)) return NULL;
    return &ed_get_buffer(editor, buffer_id)->lines;
}
double editor_notebook_host_char_aspect(const EditorState *editor) { return ed_render_char_aspect((EditorState *)editor); }
void editor_notebook_host_figure_base(EditorState *editor, int buffer_id, int cell_index, Str *out) {
    Str base = ed_notebook_host_figure_base(editor, buffer_id, cell_index);
    str_append(out, str_view(&base));
    str_free(&base);
}
void editor_notebook_host_cache_path(const EditorState *editor, int buffer_id, Str *out) {
    Str path = ed_notebook_host_cache_path((EditorState *)editor, buffer_id);
    str_append(out, str_view(&path));
    str_free(&path);
}
void editor_notebook_host_mark_modified(EditorState *editor, int buffer_id) {
    if (buffer_id >= 0 && buffer_id < ed_buffer_count_for_lua(editor))
        ((BufferCore *)ed_get_buffer(editor, buffer_id))->modified = true;
}

void ed_notebook_export_figures(EditorState *e, NotebookSession *sess, const NbCell *cell) {
    editor_notebook_export_figures(e, sess, cell);
}
void ed_notebook_write_output_cache(EditorState *e, int buffer_id) { editor_notebook_write_cache(e, buffer_id); }

bool ed_save_notebook(EditorState *e, int buffer_id, StrView io_path, Str *error) {
#if defined(__EMSCRIPTEN__)
    NotebookSession *sess = ed_get_notebook_mutable(e, buffer_id);
    if (!sess) {
        if (error) str_set(error, SV_LIT("not a notebook buffer"));
        return false;
    }
    ed_notebook_sync_from_text(e, sess);
    Str text = STR_INIT;
    nb_serialize(&sess->doc, &text);
    Str path = str_from(io_path);
    char *result = mep_js_write_file(str_cstr(&path), str_cstr(&text));
    str_free(&path);
    str_free(&text);
    Str res = str_from(sv_from_cstr(result));
    free(result);
    if (!sv_eq_cstr(str_view(&res), "OK")) {
        if (error) {
            str_set(error, SV_LIT("can't open file for writing"));
            if (sv_starts_with(str_view(&res), SV_LIT("ERR\n"))) {
                str_append(error, SV_LIT(" ("));
                str_append(error, sv_tail(str_view(&res), 4));
                str_append(error, SV_LIT(")"));
            }
        }
        str_free(&res);
        return false;
    }
    str_free(&res);
    return true;
#else
    Str err = STR_INIT;
    Str path = str_from(io_path);
    const bool ok = editor_notebook_save(e, buffer_id, str_cstr(&path), &err);
    str_free(&path);
    if (!ok && error) str_set(error, str_view(&err));
    str_free(&err);
    return ok;
#endif
}

int ed_notebook_insert_cell(EditorState *e, int cell_index, bool below, NbCellType type) {
    return editor_notebook_insert_cell(e, cell_index, below, type);
}
int ed_notebook_insert_rmd_chunk(EditorState *e, int cell_index, bool below) {
    return editor_notebook_insert_rmd_chunk(e, cell_index, below);
}
void ed_notebook_delete_cell(EditorState *e, int cell_index) { editor_notebook_delete_cell(e, cell_index); }
void ed_notebook_set_cell_type(EditorState *e, int cell_index, NbCellType type) {
    editor_notebook_set_cell_type(e, cell_index, type);
}
void ed_notebook_move_cell(EditorState *e, int cell_index, int delta) { editor_notebook_move_cell(e, cell_index, delta); }
bool ed_notebook_goto_cell(EditorState *e, int cell_index) { return editor_notebook_goto_cell(e, cell_index); }

void ed_notebook_host_replace_lines(EditorState *e, int start, int end, const StrList *lines) {
    ed_replace_lines_for_lua(e, start, end, lines);
}
void ed_notebook_host_set_cursor(EditorState *e, int row, int col, bool clamp) {
    ed_cur_pane(e)->cursor = (CursorPos){row, col};
    if (clamp) ed_clamp_cursor(e);
}

int editor_notebook_host_current_buffer(const EditorState *editor) {
    return ed_notebook_host_current_buffer((EditorState *)editor);
}
void editor_notebook_host_replace_lines(EditorState *editor, int start, int end, const StrList *lines) {
    ed_notebook_host_replace_lines(editor, start, end, lines);
}
void editor_notebook_host_cursor(const EditorState *editor, int *row, int *col) {
    const CursorPos c = ed_notebook_host_cursor((EditorState *)editor);
    *row = c.row;
    *col = c.col;
}
void editor_notebook_host_set_cursor(EditorState *editor, int row, int col, bool clamp) {
    ed_notebook_host_set_cursor(editor, row, col, clamp);
}
