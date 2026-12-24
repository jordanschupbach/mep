// Programs running in a terminal inside a mepml block's results
// (editor_mepml.h, "Terminal runs"): `exec` blocks, results=exec programs
// and shell blocks with results=terminal. Each run's last screen becomes
// the block's results when it ends.

#include "editor_mepml_runs.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/mem.h"
#include "base/thread.h"
#include "editor_buffer_core.h"
#include "editor_state.h"
#include "editor_term.h"
#include "job.h"
#include "vterm.h"

double editor_mepml_run_clock(void) { return (double)time_monotonic_ns() / 1e9; }

// --- The runs, by id (ascending: std::map's order) ------------------------------------

static EditorMepmlStyles *editor_mepml_runs_of(const EditorState *editor) {
    return ((EditorState *)(uintptr_t)editor)->mepml_styles_;
}

static void editor_mepml_term_run_free(EditorMepmlTermRun *run) {
    editor_term_session_free(&run->sess);
    str_free(&run->code);
    strlist_free(&run->alt_snapshot);
    strlist_free(&run->temp_files);
    free(run);
}

void editor_mepml_terms_free(EditorMepmlStyles *s) {
    for (size_t i = 0; i < s->terms.len; i++) editor_mepml_term_run_free(s->terms.items[i]);
    array_free(&s->terms);
}

EditorMepmlTermRun *editor_mepml_term_run(const EditorState *editor, int run_id) {
    const EditorMepmlStyles *s = editor_mepml_runs_of(editor);
    if (!s) return NULL;
    for (size_t i = 0; i < s->terms.len; i++)
        if (s->terms.items[i]->id == run_id) return s->terms.items[i];
    return NULL;
}

size_t editor_mepml_term_count(const EditorState *editor) {
    const EditorMepmlStyles *s = editor_mepml_runs_of(editor);
    return s ? s->terms.len : 0;
}

EditorMepmlTermRun *editor_mepml_term_at(const EditorState *editor, size_t index) {
    return editor_mepml_runs_of(editor)->terms.items[index];
}

static void editor_mepml_term_erase(EditorState *editor, int run_id) {
    EditorMepmlStyles *s = editor->mepml_styles_;
    for (size_t i = 0; s && i < s->terms.len; i++) {
        if (s->terms.items[i]->id != run_id) continue;
        editor_mepml_term_run_free(s->terms.items[i]);
        memmove(&s->terms.items[i], &s->terms.items[i + 1], (s->terms.len - i - 1) * sizeof s->terms.items[0]);
        s->terms.len--;
        return;
    }
}

// --- Helpers --------------------------------------------------------------------------

static bool editor_mepml_lower_eq(StrView a, const char *b) {
    const size_t n = strlen(b);
    if (a.len != n) return false;
    for (size_t i = 0; i < n; i++) {
        char c = a.ptr[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != b[i]) return false;
    }
    return true;
}

bool editor_mepml_terminal_shell_for(const MepmlBlock *b, Str *shell) {
    if (b->kind != MEPML_BLOCK_CODE) return false;
    const StrView lang = str_view(&b->lang);
    if (editor_mepml_lower_eq(lang, "exec") || editor_mepml_lower_eq(lang, "executable")) {
        str_set(shell, SV_LIT("/bin/sh"));
        return true;
    }
    bool terminal = false;
    for (size_t i = 0; i < b->options.len; i++) {
        const MepmlOption *o = &b->options.items[i];
        terminal = terminal || ((editor_mepml_lower_eq(str_view(&o->name), "results") || editor_mepml_lower_eq(str_view(&o->name), "output")) &&
                                editor_mepml_lower_eq(str_view(&o->value.s), "terminal"));
    }
    if (!terminal) return false;
    if (editor_mepml_lower_eq(lang, "sh") || editor_mepml_lower_eq(lang, "shell")) {
        str_set(shell, SV_LIT("/bin/sh"));
        return true;
    }
    static const char *const shells[] = {"bash", "zsh", "fish", "dash"};
    for (size_t i = 0; i < sizeof shells / sizeof shells[0]; i++)
        if (editor_mepml_lower_eq(lang, shells[i])) {
            str_set(shell, sv_from_cstr(shells[i]));
            return true;
        }
    return false;
}

int editor_mepml_int_option(const MepmlBlock *b, const char *name, int fallback) {
    int out = fallback;
    for (size_t i = 0; i < b->options.len; i++) {
        const MepmlOption *o = &b->options.items[i];
        if (editor_mepml_lower_eq(str_view(&o->name), name) && o->value.kind == MEPML_VALUE_INT) return (int)o->value.i;
    }
    return out;
}

const MepmlBlock *editor_mepml_block_for_run(const MepmlDocument *doc, StrView code, int fence_row) {
    const MepmlBlock *best = NULL;
    int best_d = 1 << 30;
    for (size_t i = 0; i < doc->blocks.len; i++) {
        const MepmlBlock *b = &doc->blocks.items[i];
        if (b->origin.len || b->kind != MEPML_BLOCK_CODE || !sv_eq(str_view(&b->code), code)) continue;
        const int d = abs(b->code_line_start - 1 - fence_row);
        if (d < best_d) {
            best_d = d;
            best = b;
        }
    }
    return best;
}

void editor_mepml_run_finished(int fence_row, double started_at, StrView outcome, Str *out) {
    double took = editor_mepml_run_clock() - started_at;
    if (!(took > 0.0)) took = 0.0;
    str_clear(out);
    str_appendf(out, "mepml: block at line %d ", fence_row + 1);
    str_append(out, outcome);
    str_appendf(out, " after %.3f s", took);
}

static void editor_mepml_remove_files(const StrList *files) {
    for (size_t i = 0; i < files->len; i++) fs_remove(files->items[i].ptr);
}

void editor_mepml_screen_text(const Vt *vt, StrList *out) {
    StrList screen = STRLIST_INIT;
    Str line = STR_INIT;
    for (int r = 0; r < vt_rows(vt); ++r) {
        str_clear(&line);
        for (int c = 0; c < vt_cols(vt); ++c) {
            const VTermCell *cell = vt_at(vt, r, c);
            if (cell->width == 0) continue;
            str_append_cstr(&line, cell->ch[0] ? cell->ch : " ");
        }
        while (line.len && line.ptr[line.len - 1] == ' ') str_truncate(&line, line.len - 1);
        strlist_push(&screen, str_view(&line));
    }
    str_free(&line);
    size_t first = 0, end = screen.len;
    while (end > 0 && screen.items[end - 1].len == 0) end--;
    while (first < end && screen.items[first].len == 0) first++;
    for (size_t i = first; i < end; i++) strlist_push(out, str_view(&screen.items[i]));
    strlist_free(&screen);
}

// --- Start ------------------------------------------------------------------------------

#if !defined(__EMSCRIPTEN__)
typedef struct EditorMepmlTermCtx {
    EditorState *editor;
    int id;
    Vt *vt;
} EditorMepmlTermCtx;

// Output goes straight into the screen (the block may be scrolled out of
// view, but it is small, and a TUI that blocks on a full pty would look
// hung the moment it came back).
static void editor_mepml_term_on_raw(void *ctx, StrView chunk) {
    const EditorMepmlTermCtx *c = ctx;
    EditorMepmlTermRun *run = editor_mepml_term_run(c->editor, c->id);
    if (!run || run->sess.vterm != c->vt) return;
    Str reply = STR_INIT;
    vt_feed(c->vt, chunk.ptr, chunk.len, &reply);
    if (reply.len) editor_term_write(&run->sess, str_view(&reply));
    str_free(&reply);
}

static void editor_mepml_term_on_exit(void *ctx, int code) {
    const EditorMepmlTermCtx *c = ctx;
    EditorMepmlTermRun *run = editor_mepml_term_run(c->editor, c->id);
    if (!run) return;
    run->sess.exited = true;
    run->sess.exit_code = code;
}
#endif

static void editor_mepml_status(EditorState *editor, StrView a, StrView b, StrView c) {
    str_clear(&editor->status_message_);
    str_append(&editor->status_message_, a);
    str_append(&editor->status_message_, b);
    str_append(&editor->status_message_, c);
}

static int editor_mepml_clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

int editor_mepml_terminal_start(EditorState *editor, int buffer_id, int fence_row, const StrList *argv,
                                const StrList *temp_files, double started_at) {
    static const StrList kNone = STRLIST_INIT;
    if (!temp_files) temp_files = &kNone;
    const BufferCore *buf = editor_mepml_host_buffer_at(editor, buffer_id);
    if (!buf) {
        editor_mepml_remove_files(temp_files);
        return -1;
    }
    MepmlDocument doc;
    mepml_document_init(&doc);
    editor_mepml_parse_lines(str_view(&buf->filename), &buf->lines, &doc);
    const MepmlBlock *blk = NULL;
    for (size_t i = 0; i < doc.blocks.len; i++) {
        const MepmlBlock *b = &doc.blocks.items[i];
        if (b->origin.len == 0 && b->kind == MEPML_BLOCK_CODE && b->code_line_start - 1 == fence_row) blk = b;
    }
    int id = -1;
    Str shell = STR_INIT, command = STR_INIT, label = STR_INIT, cwd = STR_INIT;
    if (!blk || (argv ? argv->len == 0 : !editor_mepml_terminal_shell_for(blk, &shell))) {
        editor_mepml_status(editor,
                            SV_LIT("Not a block that runs in a terminal (```exec, results=exec, or a shell block with "
                                   "results=terminal)"),
                            SV_LIT(""), SV_LIT(""));
        editor_mepml_remove_files(temp_files);
        goto done;
    }
    str_set(&command, str_view(&blk->code));
    while (command.len && (command.ptr[command.len - 1] == '\n' || command.ptr[command.len - 1] == ' '))
        str_truncate(&command, command.len - 1);
    if (!argv) {
        bool blank = true;
        for (size_t i = 0; i < command.len && blank; i++)
            blank = command.ptr[i] == ' ' || command.ptr[i] == '\t' || command.ptr[i] == '\n';
        if (blank) {
            editor_mepml_status(editor, SV_LIT("The block has nothing to run"), SV_LIT(""), SV_LIT(""));
            goto done;
        }
    }
    for (size_t i = 0; i < editor_mepml_term_count(editor); i++) {
        const EditorMepmlTermRun *r = editor_mepml_term_at(editor, i);
        if (r->buffer_id == buffer_id && r->fence_row == fence_row && !r->sess.exited) {
            editor_mepml_status(editor, SV_LIT("Already running (C-c C-k stops it)"), SV_LIT(""), SV_LIT(""));
            editor_mepml_remove_files(temp_files);
            goto done;
        }
    }
    // The terminal's size: rows=/cols= options, else 16 rows by the text
    // width (or the pane's, when that is narrower).
    int cols = editor_text_width_effective(editor) - 2;
    int pane_cols = 0, buffer_cols = 0;
    editor_mepml_host_pane_cols(editor, &pane_cols, &buffer_cols);
    if (pane_cols > 8 && pane_cols - 4 < cols) cols = pane_cols - 4;
    const int rows = editor_mepml_clampi(editor_mepml_int_option(blk, "rows", 16), 3, 100);
    cols = editor_mepml_clampi(editor_mepml_int_option(blk, "cols", cols), 20, 400);

    id = editor->next_mepml_term_++;
    EditorMepmlTermRun *run = xcalloc(1, sizeof *run);
    run->id = id;
    editor_term_session_init(&run->sess);
    run->started_at = started_at > 0.0 ? started_at : editor_mepml_run_clock();
    run->buffer_id = buffer_id;
    str_set(&run->code, str_view(&blk->code));
    run->fence_row = fence_row;
    run->results_end = -1;
    run->rows = rows;
    run->cols = cols;
    run->sess.buffer_id = buffer_id;
    run->sess.vterm = vt_new(rows, cols);
    run->sess.last_rows = rows;
    run->sess.last_cols = cols;
    {
        unsigned char fg[3] = {0, 0, 0}, bg[3] = {0, 0, 0};
        editor_mepml_host_highlight_rgb(editor, "Normal", fg);
        editor_mepml_host_highlight_rgb(editor, "NormalBg", bg);
        const VTermColor f = {VTERM_COLOR_RGB, 0, fg[0], fg[1], fg[2]};
        const VTermColor b = {VTERM_COLOR_RGB, 0, bg[0], bg[1], bg[2]};
        vt_set_osc_default_colors(run->sess.vterm, f, b);
    }
    array_push(&editor_mepml_styles(editor)->terms, run);
#if defined(__EMSCRIPTEN__)
    editor_mepml_term_erase(editor, id);
    editor_mepml_remove_files(temp_files);
    editor_mepml_status(editor, SV_LIT("Running a program in a terminal needs the desktop build"), SV_LIT(""), SV_LIT(""));
    id = -1;
    goto done;
#else
    {
        EditorMepmlTermCtx *ctx = xmalloc(sizeof *ctx);
        ctx->editor = editor;
        ctx->id = id;
        ctx->vt = run->sess.vterm;
        JobCallbacks cb;
        memset(&cb, 0, sizeof cb);
        cb.on_stdout_raw = editor_mepml_term_on_raw;
        cb.on_exit = editor_mepml_term_on_exit;
        cb.ctx = ctx;
        cb.ctx_free = free;
        char lines_s[32], cols_s[32];
        snprintf(lines_s, sizeof lines_s, "%d", rows);
        snprintf(cols_s, sizeof cols_s, "%d", cols);
        const StrView env[] = {SV_LIT("TERM"),  SV_LIT("xterm-256color"), SV_LIT("COLORTERM"), SV_LIT("truecolor"),
                               SV_LIT("LINES"), sv_from_cstr(lines_s),     SV_LIT("COLUMNS"),   sv_from_cstr(cols_s)};
        editor_mepml_host_active_root(editor, &cwd);
        if (buf->filename.len) {
            Str abs = STR_INIT;
            editor_mepml_absolute_file(str_view(&buf->filename), &abs);
            // std::filesystem::path::parent_path.
            size_t slash = abs.len;
            while (slash > 0 && abs.ptr[slash - 1] != '/') slash--;
            if (slash > 0) {
                size_t end = slash - 1;
                while (end > 0 && abs.ptr[end - 1] == '/') end--;
                str_set(&cwd, sv_make(abs.ptr, end ? end : 1));
            }
            str_free(&abs);
        }
        StrList spawn = STRLIST_INIT;
        if (argv) {
            for (size_t i = 0; i < argv->len; i++) strlist_push(&spawn, str_view(&argv->items[i]));
        } else {
            strlist_push(&spawn, str_view(&shell));
            strlist_push(&spawn, SV_LIT("-c"));
            strlist_push(&spawn, str_view(&command));
        }
        const char **a = xmalloc(xmul(spawn.len, sizeof *a));
        for (size_t i = 0; i < spawn.len; i++) a[i] = spawn.items[i].ptr;
        run->sess.job_id = job_manager_spawn(a, spawn.len, cwd.ptr ? cwd.ptr : "", &cb, true, env, 4, false);
        free(a);
        if (run->sess.job_id == 0) {
            editor_mepml_status(editor, SV_LIT("Could not start "), str_view(&spawn.items[0]), SV_LIT(""));
            strlist_free(&spawn);
            editor_mepml_term_erase(editor, id);
            editor_mepml_remove_files(temp_files);
            id = -1;
            goto done;
        }
        strlist_free(&spawn);
        for (size_t i = 0; i < temp_files->len; i++) strlist_push(&run->temp_files, str_view(&temp_files->items[i]));
        job_manager_resize_pty(run->sess.job_id, cols, rows);
    }
#endif
    {
        // Its results: a placeholder the terminal is drawn over while it runs.
        int first = 0, last = 0;
        mepml_results_replace_range(blk, &first, &last);
        if (first == last && first > (int)buf->lines.len) first = last = (int)buf->lines.len;
        // (A results=exec block's body is a program, not a command: named by
        // its language instead.)
        if (argv) {
            str_set(&label, str_view(&blk->lang));
            str_append_cstr(&label, " program");
        } else {
            const size_t nl = sv_find_char(str_view(&command), '\n', 0);
            str_set(&label, nl == SV_NPOS ? str_view(&command) : sv_sub(str_view(&command), 0, nl));
        }
        StrList placeholder = STRLIST_INIT;
        strlist_push(&placeholder, SV_LIT("// result_begin: terminal"));
        Str running = STR_INIT;
        str_append_cstr(&running, "// [running] ");
        str_append(&running, str_view(&label));
        strlist_push(&placeholder, str_view(&running));
        str_free(&running);
        strlist_push(&placeholder, SV_LIT("// result_end"));
        editor_mepml_host_replace_lines(editor, buffer_id, first, last, &placeholder);
        strlist_free(&placeholder);
        // Its extent until the next MepmlScan: the stop key works on any of it.
        EditorMepmlTermRun *started = editor_mepml_term_run(editor, id);
        if (started) started->results_end = first + 2;
        editor_mepml_status(editor, SV_LIT("Running "), str_view(&label), SV_LIT(" -- Enter to type into it, C-c C-k to stop it"));
    }
done:
    str_free(&shell);
    str_free(&command);
    str_free(&label);
    str_free(&cwd);
    mepml_document_free(&doc);
    return id;
}

// --- Stop, focus, find ------------------------------------------------------------------

bool editor_mepml_terminal_stop(EditorState *editor, int run_id) {
    EditorMepmlTermRun *run = editor_mepml_term_run(editor, run_id);
    if (!run) return false;
    if (run->sess.exited || run->sess.job_id <= 0) return true;
    // Politely first (SIGTERM to its process group); a program that
    // ignores that is killed outright the second time.
    if (run->stops++ == 0) {
        job_manager_kill(run->sess.job_id);
        editor_mepml_status(editor, SV_LIT("Stopping... (again to kill it)"), SV_LIT(""), SV_LIT(""));
    } else {
        job_manager_kill_hard(run->sess.job_id);
        editor_mepml_status(editor, SV_LIT("Killed"), SV_LIT(""), SV_LIT(""));
    }
    return true;
}

int editor_mepml_terminal_run_at(const EditorState *editor, int buffer_id, int row) {
    for (size_t i = 0; i < editor_mepml_term_count(editor); i++) {
        const EditorMepmlTermRun *run = editor_mepml_term_at(editor, i);
        if (run->buffer_id != buffer_id || run->sess.exited) continue;
        const int end = run->fence_row + 1 > run->results_end ? run->fence_row + 1 : run->results_end;
        if (row >= run->fence_row && row <= end) return run->id;
    }
    return -1;
}

bool editor_mepml_terminal_focus(EditorState *editor, int run_id) {
    EditorMepmlTermRun *run = editor_mepml_term_run(editor, run_id);
    if (!run || run->sess.exited) return false;
    editor->mepml_term_focus_ = run_id;
    editor->terminal_pending_ctrl_bs_ = false;
    editor->mode_ = EDITOR_MODE_TERMINAL;
    editor_mepml_status(editor, SV_LIT("Typing into the program -- Ctrl-\\ Ctrl-N returns to the document"), SV_LIT(""), SV_LIT(""));
    return true;
}

int editor_mepml_terminal_at_fence(const EditorState *editor, int buffer_id, int fence_row, StrView code) {
    int run_id = -1;
    for (size_t i = 0; i < editor_mepml_term_count(editor); i++) {
        const EditorMepmlTermRun *run = editor_mepml_term_at(editor, i);
        if (run->buffer_id == buffer_id && run->fence_row == fence_row && sv_eq(str_view(&run->code), code)) run_id = run->id;
    }
    return run_id;
}

// --- The frame's tick ----------------------------------------------------------------------

void editor_mepml_terminals_tick(EditorState *editor) {
    EditorMepmlStyles *s = editor->mepml_styles_;
    for (size_t i = 0; s && i < s->terms.len;) {
        EditorMepmlTermRun *run = s->terms.items[i];
        const BufferCore *buf = editor_mepml_host_buffer_at(editor, run->buffer_id);
        if (!buf) {
            if (!run->sess.exited && run->sess.job_id > 0) job_manager_kill_hard(run->sess.job_id);
            editor_mepml_remove_files(&run->temp_files);
            editor_mepml_term_erase(editor, run->id);
            continue;
        }
        if (!run->sess.exited) {
            if (vt_alt_screen_active(run->sess.vterm)) {
                StrList snap = STRLIST_INIT;
                editor_mepml_screen_text(run->sess.vterm, &snap);
                strlist_free(&run->alt_snapshot);
                run->alt_snapshot = snap;
            }
            ++i;
            continue;
        }
        // Finished: its last screen becomes the block's results, as text --
        // a full-screen program's last frame when it left nothing behind.
        StrList screen = STRLIST_INIT;
        editor_mepml_screen_text(run->sess.vterm, &screen);
        if (!screen.len)
            for (size_t k = 0; k < run->alt_snapshot.len; k++) strlist_push(&screen, str_view(&run->alt_snapshot.items[k]));
        Str text = STR_INIT, note = STR_INIT;
        if (run->stops > 0) {
            strlist_push(&screen, SV_LIT("[stopped]"));
        } else if (run->sess.exit_code != 0) {
            str_appendf(&note, "[exit status %d]", run->sess.exit_code);
            strlist_push(&screen, str_view(&note));
        }
        for (size_t k = 0; k < screen.len; k++) {
            if (k) str_push(&text, '\n');
            str_append(&text, str_view(&screen.items[k]));
        }
        MepmlDocument doc;
        mepml_document_init(&doc);
        editor_mepml_parse_lines(str_view(&buf->filename), &buf->lines, &doc);
        const MepmlBlock *b = editor_mepml_block_for_run(&doc, str_view(&run->code), run->fence_row);
        if (b) {
            int first = 0, last = 0;
            mepml_results_replace_range(b, &first, &last);
            StrList results = STRLIST_INIT;
            mepml_format_results(str_view(&text), SV_LIT("terminal"), &results);
            editor_mepml_host_replace_lines(editor, run->buffer_id, first, last, &results);
            strlist_free(&results);
        }
        mepml_document_free(&doc);
        if (editor->mepml_term_focus_ == run->id) {
            editor->mepml_term_focus_ = -1;
            if (editor->mode_ == EDITOR_MODE_TERMINAL) editor->mode_ = EDITOR_MODE_NORMAL;
        }
        const bool failed = run->stops == 0 && run->sess.exit_code != 0;
        str_clear(&note);
        if (run->stops > 0) str_append_cstr(&note, "stopped");
        else if (failed) str_appendf(&note, "failed (exit status %d)", run->sess.exit_code);
        else str_append_cstr(&note, "finished");
        Str msg = STR_INIT;
        editor_mepml_run_finished(run->fence_row, run->started_at, str_view(&note), &msg);
        editor_mepml_host_notify(editor, str_view(&msg), failed);
        str_free(&msg);
        str_free(&note);
        str_free(&text);
        strlist_free(&screen);
        editor_mepml_remove_files(&run->temp_files);
        editor_mepml_term_erase(editor, run->id);
    }
}
