// Programs whose own window is shown inside a mepml block's results
// (editor_mepml_runs.h, "GUI runs"): exec-gui blocks, results=exec-gui
// programs, and results=web pages and apps in mep's own web view. Each
// run's last picture (and what it printed) becomes the block's results
// when it ends.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/mem.h"
#include "editor_buffer_core.h"
#include "editor_exec_state.h"
#include "editor_mepml_runs.h"
#include "editor_state.h"
#include "gfx/input.h"
#include "gfx/platform.h"
#include "gui_embed.h"
#include "job.h"
#include "png_codec.h"

// --- The runs, by id (ascending: std::map's order) ------------------------------------

static EditorMepmlStyles *editor_mepml_guis_of(const EditorState *editor) {
    return ((EditorState *)(uintptr_t)editor)->mepml_styles_;
}

static void editor_mepml_gui_run_free(EditorMepmlGuiRun *run) {
    gui_embed_app_free(run->app);
    str_free(&run->code);
    str_free(&run->label);
    str_free(&run->snapshot_path);
    str_free(&run->snapshot_ref);
    strlist_free(&run->temp_files);
    str_free(&run->server_failure);
    strlist_free(&run->server_log);
    free(run);
}

void editor_mepml_guis_free(EditorState *editor) {
    EditorMepmlStyles *s = editor->mepml_styles_;
    if (!s) return;
    for (size_t i = 0; i < s->guis.len; i++) editor_mepml_gui_run_free(s->guis.items[i]);
    array_free(&s->guis);
}

EditorMepmlGuiRun *editor_mepml_gui_run(const EditorState *editor, int run_id) {
    const EditorMepmlStyles *s = editor_mepml_guis_of(editor);
    if (!s) return NULL;
    for (size_t i = 0; i < s->guis.len; i++)
        if (s->guis.items[i]->id == run_id) return s->guis.items[i];
    return NULL;
}

size_t editor_mepml_gui_count(const EditorState *editor) {
    const EditorMepmlStyles *s = editor_mepml_guis_of(editor);
    return s ? s->guis.len : 0;
}

EditorMepmlGuiRun *editor_mepml_gui_at(const EditorState *editor, size_t index) {
    return editor_mepml_guis_of(editor)->guis.items[index];
}

// Removes run `index` (its app already freed or about to be: the caller frees it).
static void editor_mepml_gui_erase_at(EditorMepmlStyles *s, size_t i) {
    editor_mepml_gui_run_free(s->guis.items[i]);
    memmove(&s->guis.items[i], &s->guis.items[i + 1], (s->guis.len - i - 1) * sizeof s->guis.items[0]);
    s->guis.len--;
}

// --- Helpers --------------------------------------------------------------------------

static bool editor_mepml_gui_lower_eq(StrView a, const char *b) {
    const size_t n = strlen(b);
    if (a.len != n) return false;
    for (size_t i = 0; i < n; i++) {
        char c = a.ptr[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != b[i]) return false;
    }
    return true;
}

// The block's option `name` (lowercase), as its string value, "" when absent (StrOption).
static StrView editor_mepml_gui_str_option(const MepmlBlock *b, const char *name) {
    for (size_t i = 0; i < b->options.len; i++)
        if (editor_mepml_gui_lower_eq(str_view(&b->options.items[i].name), name)) return str_view(&b->options.items[i].value.s);
    return SV_LIT("");
}

static void editor_mepml_gui_remove_files(const StrList *files) {
    for (size_t i = 0; i < files->len; i++) fs_remove(files->items[i].ptr);
}

static void editor_mepml_gui_status(EditorState *editor, StrView a, StrView b, StrView c) {
    str_clear(&editor->status_message_);
    str_append(&editor->status_message_, a);
    str_append(&editor->status_message_, b);
    str_append(&editor->status_message_, c);
}

static int editor_mepml_gui_clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// std::filesystem::path::parent_path of an absolute '/'-separated path.
static StrView editor_mepml_gui_parent(StrView p) {
    size_t slash = p.len;
    while (slash > 0 && p.ptr[slash - 1] != '/') slash--;
    if (slash == 0) return sv_make(p.ptr, 0);
    size_t end = slash - 1;
    while (end > 0 && p.ptr[end - 1] == '/') end--;
    return sv_make(p.ptr, end ? end : 1);
}

// std::filesystem::path::stem.
static StrView editor_mepml_gui_stem(StrView p) {
    size_t slash = p.len;
    while (slash > 0 && p.ptr[slash - 1] != '/') slash--;
    const StrView name = sv_make(p.ptr + slash, p.len - slash);
    if (sv_eq(name, SV_LIT(".")) || sv_eq(name, SV_LIT(".."))) return name;
    size_t dot = name.len;
    while (dot > 0 && name.ptr[dot - 1] != '.') dot--;
    if (dot <= 1) return name;  // no dot, or only a leading one
    return sv_make(name.ptr, dot - 1);
}

void editor_mepml_gui_code_hash(StrView code, char out[9]) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < code.len; i++) h = (h ^ (unsigned char)code.ptr[i]) * 16777619u;
    snprintf(out, 9, "%08x", (unsigned)h);
}

void editor_mepml_gui_snapshot_paths(const MepmlBlock *b, StrView doc_file, Str *ref, Str *path) {
    str_set(ref, editor_mepml_gui_str_option(b, "file"));
    if (ref->len == 0) {
        char hash[9];
        editor_mepml_gui_code_hash(str_view(&b->code), hash);
        str_append(ref, editor_mepml_gui_stem(doc_file));
        str_append_cstr(ref, "-gui-");
        str_append_cstr(ref, hash);
        str_append_cstr(ref, ".png");
    }
    if (path_is_absolute(str_view(ref))) {
        str_set(path, str_view(ref));
    } else {
        const StrView parent = editor_mepml_gui_parent(doc_file);
        str_set(path, parent);
        if (parent.len == 0) {
            str_set(path, str_view(ref));
        } else {
            if (path->ptr[path->len - 1] != '/') str_push(path, '/');
            str_append(path, str_view(ref));
        }
    }
    path_lexically_normal(path);
}

int editor_mepml_gui_png_height(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    unsigned char head[24];
    const size_t got = fread(head, 1, sizeof head, f);
    fclose(f);
    if (got != sizeof head) return 0;
    static const unsigned char kSig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    if (memcmp(head, kSig, sizeof kSig) != 0 || memcmp(head + 12, "IHDR", 4) != 0) return 0;
    const unsigned long h = ((unsigned long)head[20] << 24) | ((unsigned long)head[21] << 16) |
                            ((unsigned long)head[22] << 8) | (unsigned long)head[23];
    return h > 0x7fffffffUL ? 0 : (int)h;
}

bool editor_mepml_gui_keep_picture_on_disk(const GuiEmbedSnapshot *snap, const char *path) {
    return snap->clipped && editor_mepml_gui_png_height(path) > snap->height;
}

bool editor_mepml_gui_save_snapshot(const GuiEmbedSnapshot *snap, const char *path) {
    Str png = STR_INIT;
    png_encode(snap->width, snap->height, 4, snap->rgba, snap->width * 4, &png);
    // (An empty encoding is not written: std::ofstream had opened, and so
    // truncated, the file all the same.)
    FILE *f = fopen(path, "wb");
    bool ok = false;
    if (f) {
        ok = png.len > 0 && fwrite(png.ptr, 1, png.len, f) == png.len;
        ok = fclose(f) == 0 && ok;
    }
    str_free(&png);
    return ok;
}

// --- Start ------------------------------------------------------------------------------

#if !defined(__EMSCRIPTEN__)
typedef struct EditorMepmlGuiServerCtx {
    EditorState *editor;
    int id;
} EditorMepmlGuiServerCtx;

static void editor_mepml_gui_server_line(void *ctx, StrView line) {
    const EditorMepmlGuiServerCtx *c = ctx;
    editor_mepml_web_server_line(c->editor, c->id, line);
}

static void editor_mepml_gui_server_exit(void *ctx, int code) {
    const EditorMepmlGuiServerCtx *c = ctx;
    editor_mepml_web_server_exit(c->editor, c->id, code);
}
#endif

int editor_mepml_gui_start(EditorState *editor, int buffer_id, int fence_row, const StrList *argv, const StrList *temp_files,
                           const StrView *web_url, const StrList *server_argv, double started_at) {
    static const StrList kNone = STRLIST_INIT;
    if (!temp_files) temp_files = &kNone;
    if (started_at <= 0.0) started_at = editor_mepml_run_clock();
    const BufferCore *buf = editor_mepml_host_buffer_at(editor, buffer_id);
    if (!buf) {
        editor_mepml_gui_remove_files(temp_files);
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
    Str command = STR_INIT, cwd = STR_INIT, doc_file = STR_INIT, error = STR_INIT;
    GuiEmbedApp *app = NULL;
    GuiEmbedWindow *web_view = NULL;
    const StrView lang = blk ? str_view(&blk->lang) : SV_LIT("");
    const bool lang_gui = editor_mepml_gui_lower_eq(lang, "exec-gui") || editor_mepml_gui_lower_eq(lang, "gui");
    if (!blk || (!web_url && (argv ? argv->len == 0 : !lang_gui))) {
        editor_mepml_gui_status(editor, SV_LIT("Not a block whose program has a window (```exec-gui, or results=exec-gui)"),
                                SV_LIT(""), SV_LIT(""));
        editor_mepml_gui_remove_files(temp_files);
        goto done;
    }
    str_set(&command, str_view(&blk->code));
    while (command.len && (command.ptr[command.len - 1] == '\n' || command.ptr[command.len - 1] == ' '))
        str_truncate(&command, command.len - 1);
    if (!argv && !web_url) {
        bool blank = true;
        for (size_t i = 0; i < command.len && blank; i++)
            blank = command.ptr[i] == ' ' || command.ptr[i] == '\t' || command.ptr[i] == '\n';
        if (blank) {
            editor_mepml_gui_status(editor, SV_LIT("The block has nothing to run"), SV_LIT(""), SV_LIT(""));
            goto done;
        }
    }
    for (size_t i = 0; i < editor_mepml_gui_count(editor); i++) {
        const EditorMepmlGuiRun *r = editor_mepml_gui_at(editor, i);
        if (r->buffer_id == buffer_id && r->fence_row == fence_row) {
            editor_mepml_gui_status(editor, SV_LIT("Already running (C-c C-k stops it)"), SV_LIT(""), SV_LIT(""));
            editor_mepml_gui_remove_files(temp_files);
            goto done;
        }
    }
    GuiEmbedBackend *backend = editor_mepml_host_gui_backend(editor, true);

    editor_mepml_host_active_root(editor, &cwd);
    if (buf->filename.len) {
        editor_mepml_absolute_file(str_view(&buf->filename), &doc_file);
        const StrView parent = editor_mepml_gui_parent(str_view(&doc_file));
        if (parent.len) str_set(&cwd, parent);
    }
    app = gui_embed_app_new(backend);
    if (web_url) {
        // The page in mep's own web view -- what :Browser shows -- rather
        // than in a browser program of its own (plans/DEPENDENCY_REMOVAL_PLAN.md).
        // The program's own page, in its own colours.
        web_view = editor_mepml_host_create_web_view(editor, &error);
        if (!web_view) {
            editor_mepml_gui_status(editor, SV_LIT("E-web: "), str_view(&error), SV_LIT(""));
            editor_mepml_gui_remove_files(temp_files);
            goto done;
        }
        if (web_url->len) gui_embed_web_view_load(web_view, *web_url);
        gui_embed_app_start_window(app, web_view);
    } else {
        StrList cmd = STRLIST_INIT;
        if (argv) {
            for (size_t i = 0; i < argv->len; i++) strlist_push(&cmd, str_view(&argv->items[i]));
        } else {
            strlist_push(&cmd, SV_LIT("/bin/sh"));
            strlist_push(&cmd, SV_LIT("-c"));
            strlist_push(&cmd, str_view(&command));
        }
        const char **a = xmalloc(xmul(cmd.len + 1, sizeof *a));
        for (size_t i = 0; i < cmd.len; i++) a[i] = cmd.items[i].ptr;
        a[cmd.len] = NULL;
        const bool started = gui_embed_app_start(app, a, cmd.len, cwd.ptr ? cwd.ptr : "", &error);
        free(a);
        strlist_free(&cmd);
        if (!started) {
            editor_mepml_gui_status(editor, str_view(&error), SV_LIT(""), SV_LIT(""));
            editor_mepml_gui_remove_files(temp_files);
            goto done;
        }
    }
    id = editor->next_mepml_term_++;
    EditorMepmlGuiRun *run = xcalloc(1, sizeof *run);
    run->id = id;
    run->started_at = started_at;
    run->app = app;
    app = NULL;
    run->web_view = web_view;
    run->buffer_id = buffer_id;
    str_set(&run->code, str_view(&blk->code));
    run->fence_row = fence_row;
    run->rows = editor_mepml_gui_clampi(editor_mepml_int_option(blk, "rows", 20), 3, 200);
    // Its width: cols=, else the text width (or the pane's, when that is
    // narrower) -- the same as a terminal run, so it fits its card.
    {
        int cols = editor_text_width_effective(editor) - 2;
        int pane_cols = 0, buffer_cols = 0;
        editor_mepml_host_pane_cols(editor, &pane_cols, &buffer_cols);
        if (pane_cols > 8 && pane_cols - 4 < cols) cols = pane_cols - 4;
        run->cols = editor_mepml_gui_clampi(editor_mepml_int_option(blk, "cols", cols), 10, 400);
    }
    const StrView res = editor_mepml_gui_str_option(blk, "results");
    const bool res_web = editor_mepml_gui_lower_eq(res, "web") || editor_mepml_gui_lower_eq(res, "app");
    if (!argv) {
        const size_t nl = sv_find_char(str_view(&command), '\n', 0);
        str_set(&run->label, nl == SV_NPOS ? str_view(&command) : sv_sub(str_view(&command), 0, nl));
    } else if (res_web) {
        if (editor_mepml_gui_lower_eq(lang, "html")) {
            str_set(&run->label, SV_LIT("web page"));
        } else {
            str_set(&run->label, lang);
            str_append_cstr(&run->label, " web app");
        }
    } else {
        str_set(&run->label, lang);
        str_append_cstr(&run->label, " program");
    }
    run->web = web_url || res_web;
    run->pointer.x = run->pointer.y = -1;
    // A web page is part of what it shows: hovering and dragging reach it
    // without a click to hand it the keyboard first.
    if (run->web) gui_embed_app_set_pointer_through(run->app, true);
    for (size_t i = 0; i < temp_files->len; i++) strlist_push(&run->temp_files, str_view(&temp_files->items[i]));
    // Its last picture goes to file= (relative to the document), else
    // beside the document under a name its code decides; an unsaved
    // document keeps none.
    if (doc_file.len) editor_mepml_gui_snapshot_paths(blk, str_view(&doc_file), &run->snapshot_ref, &run->snapshot_path);
    array_push(&editor_mepml_styles(editor)->guis, run);
    {
        int first = 0, last = 0;
        mepml_results_replace_range(blk, &first, &last);
        if (first == last && first > (int)buf->lines.len) first = last = (int)buf->lines.len;
        StrList placeholder = STRLIST_INIT;
        strlist_push(&placeholder, SV_LIT("// result_begin: gui"));
        Str running = STR_INIT;
        str_append_cstr(&running, "// [running] ");
        str_append(&running, str_view(&run->label));
        strlist_push(&placeholder, str_view(&running));
        str_free(&running);
        strlist_push(&placeholder, SV_LIT("// result_end"));
        editor_mepml_host_replace_lines(editor, buffer_id, first, last, &placeholder);
        strlist_free(&placeholder);
        run = editor_mepml_gui_run(editor, id);
        run->results_end = first + 2;
    }
#if !defined(__EMSCRIPTEN__)
    if (web_url && web_url->len == 0 && server_argv && server_argv->len) {
        // The web app: started here, and its page loaded once it prints
        // where it listens (Shiny's "Listening on http://127.0.0.1:...").
        EditorMepmlGuiServerCtx *ctx = xmalloc(sizeof *ctx);
        ctx->editor = editor;
        ctx->id = id;
        JobCallbacks cb;
        memset(&cb, 0, sizeof cb);
        cb.on_stdout = editor_mepml_gui_server_line;
        cb.on_stderr = editor_mepml_gui_server_line;
        cb.on_exit = editor_mepml_gui_server_exit;
        cb.ctx = ctx;
        cb.ctx_free = free;
        const char **a = xmalloc(xmul(server_argv->len + 1, sizeof *a));
        for (size_t i = 0; i < server_argv->len; i++) a[i] = server_argv->items[i].ptr;
        a[server_argv->len] = NULL;
        const int job = job_manager_spawn(a, server_argv->len, cwd.ptr ? cwd.ptr : "", &cb, false, NULL, 0, false);
        free(a);
        run = editor_mepml_gui_run(editor, id);
        if (run) {
            run->server_job = job;
            if (job == 0) {
                str_set(&run->server_failure, SV_LIT("[could not start "));
                str_append(&run->server_failure, str_view(&server_argv->items[0]));
                str_push(&run->server_failure, ']');
                gui_embed_app_stop(run->app);
            }
        }
    }
#else
    (void)server_argv;
#endif
    run = editor_mepml_gui_run(editor, id);
    if (run)
        editor_mepml_gui_status(editor, SV_LIT("Running "), str_view(&run->label),
                                SV_LIT(" -- its window shows in the results; Enter or a click types into it, C-c C-k stops it"));
done:
    gui_embed_app_free(app);
    str_free(&command);
    str_free(&cwd);
    str_free(&doc_file);
    str_free(&error);
    mepml_document_free(&doc);
    return id;
}

int editor_mepml_web_start(EditorState *editor, int buffer_id, int fence_row, StrView url, const StrList *server_argv,
                           const StrList *temp_files, double started_at) {
    static const StrList kNone = STRLIST_INIT;
    if (!server_argv) server_argv = &kNone;
    if (url.len == 0 && server_argv->len == 0) {
        editor_mepml_gui_status(editor, SV_LIT("Nothing to show: no page and no web app"), SV_LIT(""), SV_LIT(""));
        if (temp_files) editor_mepml_gui_remove_files(temp_files);
        return -1;
    }
    return editor_mepml_gui_start(editor, buffer_id, fence_row, NULL, temp_files, &url, server_argv, started_at);
}

// --- What the draw needs ------------------------------------------------------------------

bool editor_mepml_gui_view_of(EditorState *editor, int run_id, int *cols, bool *shown, bool *focused, Str *status) {
    const EditorMepmlGuiRun *run = editor_mepml_gui_run(editor, run_id);
    if (!run) return false;
    const GuiEmbedAppState state = gui_embed_app_state(run->app);
    *cols = run->cols;
    *shown = state == GUI_EMBED_APP_SHOWN;
    *focused = editor->mepml_gui_focus_ == run_id;
    str_clear(status);
    switch (state) {
        case GUI_EMBED_APP_STARTING:
            str_append_cstr(status, "starting ");
            str_append(status, str_view(&run->label));
            str_append_cstr(status, " ...");
            break;
        case GUI_EMBED_APP_NO_WINDOW: {
            if (gui_embed_snapshot_empty(gui_embed_app_last_snapshot(run->app))) {
                Str why = STR_INIT;
                GuiEmbedBackend *backend = editor_mepml_host_gui_backend(editor, false);
                if (backend) gui_embed_backend_why_no_window(backend, &why);
                str_append(status, str_view(&run->label));
                str_append_cstr(status, " has not opened a window");
                if (why.len) {
                    str_append_cstr(status, " (");
                    str_append(status, str_view(&why));
                    str_append_cstr(status, ")");
                }
                str_append_cstr(status, " (C-c C-k stops it)");
                str_free(&why);
            } else {
                str_append_cstr(status, "its window is closed -- C-c C-k stops ");
                str_append(status, str_view(&run->label));
            }
            break;
        }
        case GUI_EMBED_APP_SHOWN: break;
        case GUI_EMBED_APP_EXITED:
            str_append(status, str_view(&run->label));
            str_append_cstr(status, " has ended");
            break;
    }
    return true;
}

void editor_mepml_gui_place(EditorState *editor, int run_id, GuiEmbedRect full, GuiEmbedRect clip) {
    EditorMepmlGuiRun *run = editor_mepml_gui_run(editor, run_id);
    if (!run) return;
    run->placed = full;
    run->pointer.clip = clip;
    run->pointer.placed_now = true;
    gui_embed_app_place(run->app, full, clip);
}

GuiEmbedApp *editor_mepml_gui_app_of(const EditorState *editor, int run_id) {
    const EditorMepmlGuiRun *run = editor_mepml_gui_run(editor, run_id);
    return run ? run->app : NULL;
}

void editor_mepml_guis_end_frame(EditorState *editor) {
    // A web page lets the pointer straight through, so mep keeps the
    // keyboard on a focus proxy while one is on screen (else the keys would
    // go to the page whenever the mouse rests over it).
    bool web_shown = false;
    for (size_t i = 0; i < editor_mepml_gui_count(editor); i++) {
        const EditorMepmlGuiRun *run = editor_mepml_gui_at(editor, i);
        if (run->web && gui_embed_app_state(run->app) == GUI_EMBED_APP_SHOWN) web_shown = true;
    }
    gfx_set_keyboard_focus_proxy(web_shown);
    for (size_t i = 0; i < editor_mepml_gui_count(editor); i++) {
        EditorMepmlGuiRun *run = editor_mepml_gui_at(editor, i);
        run->pointer.visible = run->pointer.placed_now;
        run->pointer.placed_now = false;
        gui_embed_app_end_frame(run->app);
        if (editor->mepml_gui_focus_ == run->id && gui_embed_app_take_focus_lost(run->app)) {
            editor->mepml_gui_focus_ = -1;
            editor_mepml_gui_status(editor, SV_LIT("Back in the document"), SV_LIT(""), SV_LIT(""));
        }
    }
    editor_exec_end_frame(editor);
    GuiEmbedBackend *backend = editor_mepml_host_gui_backend(editor, false);
    if (backend) gui_embed_backend_flush(backend);
}

// An ended run: its last picture, what it printed, and how it ended
// become the block's results.
static void editor_mepml_gui_finish(EditorState *editor, EditorMepmlGuiRun *run) {
    StrList lines = STRLIST_INIT;
    Str line = STR_INIT;
    const GuiEmbedSnapshot *snap = gui_embed_app_last_snapshot(run->app);
    if (!gui_embed_snapshot_empty(snap) && run->snapshot_path.len) {
        str_set(&line, SV_LIT("\\image("));
        str_append(&line, str_view(&run->snapshot_ref));
        str_push(&line, ')');
        // Only a piece of the window ever showed: keep the picture
        // already on disk when it holds more of the window than this.
        if (editor_mepml_gui_keep_picture_on_disk(snap, run->snapshot_path.ptr)) {
            strlist_push(&lines, str_view(&line));
        } else if (editor_mepml_gui_save_snapshot(snap, run->snapshot_path.ptr)) {
            editor_mepml_host_invalidate_image(str_view(&run->snapshot_path));
            strlist_push(&lines, str_view(&line));
        }
    }
    // (A web app's own output is only worth keeping when its page never showed.)
    static const StrList kNone = STRLIST_INIT;
    const StrList *out = !run->web_view ? gui_embed_app_stdout(run->app) : (run->server_failure.len == 0 ? &kNone : &run->server_log);
    for (size_t k = out->len > 40 ? out->len - 40 : 0; k < out->len; ++k) strlist_push(&lines, str_view(&out->items[k]));
    const int stops = gui_embed_app_stops(run->app);
    const int exit_code = gui_embed_app_exit_code(run->app);
    if (run->server_failure.len) {
        strlist_push(&lines, str_view(&run->server_failure));
    } else if (stops > 0) {
        // A web page or app runs until it is stopped: its picture says it all.
        if (!run->web || lines.len == 0) strlist_push(&lines, SV_LIT("[stopped]"));
    } else if (exit_code != 0) {
        const StrList *err = gui_embed_app_stderr(run->app);
        for (size_t k = err->len > 10 ? err->len - 10 : 0; k < err->len; ++k) strlist_push(&lines, str_view(&err->items[k]));
        str_clear(&line);
        str_appendf(&line, "[exit status %d]", exit_code);
        strlist_push(&lines, str_view(&line));
    }
    if (lines.len == 0) strlist_push(&lines, SV_LIT("[closed]"));
    Str text = STR_INIT;
    for (size_t k = 0; k < lines.len; ++k) {
        if (k) str_push(&text, '\n');
        str_append(&text, str_view(&lines.items[k]));
    }
    const BufferCore *buf = editor_mepml_host_buffer_at(editor, run->buffer_id);
    MepmlDocument doc;
    mepml_document_init(&doc);
    editor_mepml_parse_lines(str_view(&buf->filename), &buf->lines, &doc);
    const MepmlBlock *b = editor_mepml_block_for_run(&doc, str_view(&run->code), run->fence_row);
    if (b) {
        int first = 0, last = 0;
        mepml_results_replace_range(b, &first, &last);
        // Plain results: the \image line draws as a picture, like a figure's.
        StrList results = STRLIST_INIT;
        mepml_format_results(str_view(&text), SV_LIT(""), &results);
        editor_mepml_host_replace_lines(editor, run->buffer_id, first, last, &results);
        strlist_free(&results);
    }
    mepml_document_free(&doc);
    if (editor->mepml_gui_focus_ == run->id) editor->mepml_gui_focus_ = -1;
    if (run->server_job != 0) job_manager_kill(run->server_job);
    const bool failed = run->server_failure.len != 0 || (stops == 0 && exit_code != 0);
    if (run->started_at > 0.0) {
        Str msg = STR_INIT;
        editor_mepml_run_finished(run->fence_row, run->started_at,
                                  failed ? SV_LIT("failed") : stops > 0 ? SV_LIT("stopped") : SV_LIT("finished"), &msg);
        editor_mepml_host_notify(editor, str_view(&msg), failed);
        str_free(&msg);
    }
    gui_embed_app_free(run->app);
    run->app = NULL;
    editor_mepml_gui_remove_files(&run->temp_files);
    str_free(&text);
    str_free(&line);
    strlist_free(&lines);
}

void editor_mepml_guis_tick(EditorState *editor) {
    GuiEmbedBackend *backend = editor_mepml_host_gui_backend(editor, false);
    if ((editor_mepml_gui_count(editor) == 0 && !editor_exec_count(editor) && !editor_exec_closing_count(editor)) || !backend)
        return;
    gui_embed_backend_pump(backend);
    // A window that names no process is only taken as a program's own
    // while exactly one program is waiting for its window.
    int waiting = 0;
    for (size_t i = 0; i < editor_mepml_gui_count(editor); i++)
        waiting += gui_embed_app_state(editor_mepml_gui_at(editor, i)->app) == GUI_EMBED_APP_STARTING ? 1 : 0;
    waiting += editor_exec_waiting(editor);
    Str chord = STR_INIT;  // a chord of mep's own the program was kept from (run after the loop)
    unsigned chord_mods = 0;
    EditorMepmlStyles *s = editor->mepml_styles_;
    for (size_t i = 0; s && i < s->guis.len;) {
        EditorMepmlGuiRun *run = s->guis.items[i];
        if (!editor_mepml_host_buffer_at(editor, run->buffer_id)) {
            if (editor->mepml_gui_focus_ == run->id) editor->mepml_gui_focus_ = -1;
            if (run->server_job != 0) job_manager_kill(run->server_job);
            gui_embed_app_free(run->app);
            run->app = NULL;
            editor_mepml_gui_remove_files(&run->temp_files);
            editor_mepml_gui_erase_at(s, i);
            continue;
        }
        gui_embed_app_tick(run->app, editor->now_, waiting == 1);
        if (run->server_job != 0 && !run->server_url && run->server_failure.len == 0 && gui_embed_app_started_at(run->app) >= 0 &&
            editor->now_ - gui_embed_app_started_at(run->app) > 120.0) {
            str_set(&run->server_failure, SV_LIT("[no web address after two minutes]"));
            gui_embed_app_stop(run->app);
        }
        if (gui_embed_app_take_focus_gained(run->app)) {
            // A web page (or, on macOS, any program) clicked into: it has the keyboard now.
            editor->mepml_gui_focus_ = run->id;
            editor_mepml_gui_status(editor, SV_LIT("The program has the keyboard: Ctrl-\\ or a click outside its window comes back"),
                                    SV_LIT(""), SV_LIT(""));
        }
        if (editor->mepml_gui_focus_ == run->id) {
            bool lost = gui_embed_app_take_focus_lost(run->app) || !gui_embed_app_focused(run->app);
            // mep only sees a click while the program has the keyboard
            // when it lands outside the program's window: that click
            // takes the keyboard back.
            if (!lost && (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT) || gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_RIGHT) ||
                          gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_MIDDLE))) {
                const GfxVector2 m = gfx_get_mouse_position();
                const GuiEmbedRect r = run->placed;
                if (m.x < (float)r.x || m.y < (float)r.y || m.x >= (float)(r.x + r.w) || m.y >= (float)(r.y + r.h)) {
                    gui_embed_app_focus(run->app, false);
                    lost = true;
                }
            }
            if (lost) {
                editor->mepml_gui_focus_ = -1;
                editor_mepml_gui_status(editor, SV_LIT("Back in the document"), SV_LIT(""), SV_LIT(""));
                Str key = STR_INIT;
                unsigned mods = 0;
                if (gui_embed_app_take_reserved_chord(run->app, &key, &mods)) {
                    str_set(&chord, str_view(&key));
                    chord_mods = mods;
                }
                str_free(&key);
            }
        }
        if (gui_embed_app_state(run->app) != GUI_EMBED_APP_EXITED) {
            ++i;
            continue;
        }
        const int id = run->id;
        editor_mepml_gui_finish(editor, run);
        // (The results' replacement may have run hooks: find it again.)
        s = editor->mepml_styles_;
        for (size_t k = 0; s && k < s->guis.len; k++)
            if (s->guis.items[k]->id == id) {
                editor_mepml_gui_erase_at(s, k);
                break;
            }
    }
    if (chord.len) editor_mepml_host_run_reserved_chord(editor, str_view(&chord), chord_mods);
    str_free(&chord);
    // The :exec panes share the backend (one Pump, above) and the rule
    // about ownerless windows.
    editor_mepml_host_exec_apps_tick(editor, waiting == 1);
}

// --- A web app's server ---------------------------------------------------------------------

bool editor_mepml_web_address(StrView line, StrView *url) {
    size_t at = sv_find(line, SV_LIT("http://"), 0);
    const size_t https = sv_find(line, SV_LIT("https://"), 0);
    if (https != SV_NPOS && (at == SV_NPOS || https < at)) at = https;
    if (at == SV_NPOS) return false;
    size_t end = at;
    // (strchr finds the terminating NUL too: a NUL byte ends the address, as before.)
    while (end < line.len && !strchr(" \t\"'<>", line.ptr[end])) ++end;
    *url = sv_make(line.ptr + at, end - at);
    while (url->len && strchr(".,;)]", url->ptr[url->len - 1])) url->len--;
    return true;
}

void editor_mepml_web_server_line(EditorState *editor, int run_id, StrView line) {
    EditorMepmlGuiRun *run = editor_mepml_gui_run(editor, run_id);
    if (!run) return;
    strlist_push(&run->server_log, line);
    if (run->server_log.len > 200) {
        str_free(&run->server_log.items[0]);
        memmove(&run->server_log.items[0], &run->server_log.items[1], (run->server_log.len - 1) * sizeof run->server_log.items[0]);
        run->server_log.len--;
    }
    if (run->server_url || !run->web_view) return;
    StrView url;
    if (!editor_mepml_web_address(line, &url)) return;
    run->server_url = true;
    gui_embed_web_view_load(run->web_view, url);
}

void editor_mepml_web_server_exit(EditorState *editor, int run_id, int code) {
    EditorMepmlGuiRun *run = editor_mepml_gui_run(editor, run_id);
    if (!run) return;
    run->server_job = 0;
    if (run->server_url) {
        // The page stays, as a browser's would, but its program has ended.
        // Report that now, and don't report its runtime again on page close.
        const int stops = gui_embed_app_stops(run->app);
        const bool failed = code != 0 && stops == 0;
        Str outcome = STR_INIT, msg = STR_INIT;
        if (stops > 0) str_append_cstr(&outcome, "stopped");
        else if (failed) str_appendf(&outcome, "failed (exit status %d)", code);
        else str_append_cstr(&outcome, "finished");
        editor_mepml_run_finished(run->fence_row, run->started_at, str_view(&outcome), &msg);
        editor_mepml_host_notify(editor, str_view(&msg), failed);
        str_free(&outcome);
        str_free(&msg);
        run->started_at = 0.0;
        return;
    }
    str_set(&run->server_failure, code == 127 ? SV_LIT("[the program could not be started]")
                                              : SV_LIT("[the program ended without printing a web address]"));
    gui_embed_app_stop(run->app);
}

int editor_mepml_run_at_fence(const EditorState *editor, int buffer_id, int fence_row, StrView code) {
    int run_id = editor_mepml_terminal_at_fence(editor, buffer_id, fence_row, code);
    for (size_t i = 0; i < editor_mepml_gui_count(editor); i++) {
        const EditorMepmlGuiRun *run = editor_mepml_gui_at(editor, i);
        if (run->buffer_id == buffer_id && run->fence_row == fence_row && sv_eq(str_view(&run->code), code)) run_id = run->id;
    }
    return run_id;
}

// --- Stop, find, focus (terminal and GUI runs alike) ----------------------------------------

bool editor_mepml_run_stop(EditorState *editor, int run_id) {
    EditorMepmlGuiRun *run = editor_mepml_gui_run(editor, run_id);
    if (!run) return editor_mepml_terminal_stop(editor, run_id);
    gui_embed_app_stop(run->app);
    const int stops = gui_embed_app_stops(run->app);
    editor_mepml_gui_status(editor,
                            stops == 1   ? SV_LIT("Asked it to close (again to stop it)")
                            : stops == 2 ? SV_LIT("Stopping... (again to kill it)")
                                         : SV_LIT("Killed"),
                            SV_LIT(""), SV_LIT(""));
    return true;
}

int editor_mepml_run_at_row(const EditorState *editor, int buffer_id, int row) {
    const int term = editor_mepml_terminal_run_at(editor, buffer_id, row);
    if (term >= 0) return term;
    for (size_t i = 0; i < editor_mepml_gui_count(editor); i++) {
        const EditorMepmlGuiRun *run = editor_mepml_gui_at(editor, i);
        if (run->buffer_id != buffer_id) continue;
        const int end = run->fence_row + 1 > run->results_end ? run->fence_row + 1 : run->results_end;
        if (row >= run->fence_row && row <= end) return run->id;
    }
    return -1;
}

bool editor_mepml_run_focus(EditorState *editor, int run_id) {
    EditorMepmlGuiRun *run = editor_mepml_gui_run(editor, run_id);
    if (!run) return editor_mepml_terminal_focus(editor, run_id);
    // (Still true when there is nothing to focus yet: the key or click
    // was meant for the program, not for the document.)
    if (gui_embed_app_state(run->app) != GUI_EMBED_APP_SHOWN || !gui_embed_app_focus(run->app, true)) {
        editor_mepml_gui_status(editor, SV_LIT("Its window is not showing yet"), SV_LIT(""), SV_LIT(""));
        return true;
    }
    editor->mepml_gui_focus_ = run_id;
    const Str *title = gui_embed_app_title(run->app);
    editor_mepml_gui_status(editor, SV_LIT("Typing into "), title->len ? str_view(title) : str_view(&run->label),
                            SV_LIT(" -- Ctrl-\\ (or a click outside it) returns to the document"));
    return true;
}

// --- Export ------------------------------------------------------------------------------------

static StrView *editor_mepml_gui_views(const StrList *l) {
    StrView *v = xmalloc(xmul(l->len + 1, sizeof *v));
    for (size_t i = 0; i < l->len; i++) v[i] = str_view(&l->items[i]);
    return v;
}

void editor_mepml_parse_for_export(EditorState *editor, const StrList *tags, MepmlDocument *out) {
    const BufferCore *buf = editor_mepml_host_current_core(editor);
    const MepmlReader reader = {editor_mepml_read_file_lines, NULL};
    StrView *tag_views = editor_mepml_gui_views(tags);
    Str file = STR_INIT;
    editor_mepml_absolute_file(str_view(&buf->filename), &file);
    StrList rewritten = STRLIST_INIT;
    bool have_rewritten = false;
    if (file.len) {
        // A program still running in its window (a web app, a GUI) has only
        // "[running]" for results: an export shows a picture of it instead --
        // taken now while it runs, else the last one kept on disk.
        StrView *lines = editor_mepml_gui_views(&buf->lines);
        MepmlDocument doc;
        mepml_document_init(&doc);
        mepml_parse(lines, buf->lines.len, false, &doc);
        free(lines);
        const int current = editor_mepml_host_current_buffer(editor);
        Str ref = STR_INIT, path = STR_INIT;
        for (size_t bi = doc.blocks.len; bi-- > 0;) {
            const MepmlBlock *b = &doc.blocks.items[bi];
            if (b->origin.len || b->kind != MEPML_BLOCK_CODE || !sv_eq(str_view(&b->result_format), SV_LIT("gui"))) continue;
            editor_mepml_gui_snapshot_paths(b, str_view(&file), &ref, &path);
            for (size_t i = 0; i < editor_mepml_gui_count(editor); i++) {
                const EditorMepmlGuiRun *run = editor_mepml_gui_at(editor, i);
                if (run->buffer_id != current || !run->app ||
                    editor_mepml_block_for_run(&doc, str_view(&run->code), run->fence_row) != b)
                    continue;
                const GuiEmbedSnapshot *snap = gui_embed_app_last_snapshot(run->app);
                if (gui_embed_snapshot_empty(snap) || run->snapshot_path.len == 0) break;
                // Only a piece of the window ever showed (it sits past the
                // pane's edge): a picture already on disk that holds more of
                // it beats the sliver this would save.
                if (editor_mepml_gui_keep_picture_on_disk(snap, run->snapshot_path.ptr) ||
                    editor_mepml_gui_save_snapshot(snap, run->snapshot_path.ptr)) {
                    str_set(&ref, str_view(&run->snapshot_ref));
                    str_set(&path, str_view(&run->snapshot_path));
                }
                break;
            }
            if (!fs_exists(path.ptr)) continue;
            int first = 0, last = 0;
            mepml_results_replace_range(b, &first, &last);
            Str image = STR_INIT;
            str_append_cstr(&image, "\\image(");
            str_append(&image, str_view(&ref));
            str_push(&image, ')');
            StrList res = STRLIST_INIT;
            mepml_format_results(str_view(&image), SV_LIT(""), &res);
            str_free(&image);
            if (!have_rewritten) {
                for (size_t i = 0; i < buf->lines.len; i++) strlist_push(&rewritten, str_view(&buf->lines.items[i]));
                have_rewritten = true;
            }
            // (A range past the end -- results to be appended -- is taken as the end: HEAD erased from past it.)
            const size_t n = rewritten.len;
            size_t f = first < 0 ? 0 : (size_t)first, l = last < 0 ? 0 : (size_t)last;
            if (l > n) l = n;
            if (f > l) f = l;
            StrList next = STRLIST_INIT;
            for (size_t i = 0; i < f; i++) strlist_push(&next, str_view(&rewritten.items[i]));
            for (size_t i = 0; i < res.len; i++) strlist_push(&next, str_view(&res.items[i]));
            for (size_t i = l; i < n; i++) strlist_push(&next, str_view(&rewritten.items[i]));
            strlist_free(&rewritten);
            rewritten = next;
            strlist_free(&res);
        }
        str_free(&ref);
        str_free(&path);
        mepml_document_free(&doc);
    }
    const StrList *src = have_rewritten ? &rewritten : &buf->lines;
    StrView *lines = editor_mepml_gui_views(src);
    mepml_parse_for_export(str_view(&file), lines, src->len, &reader, tag_views, tags->len, out);
    free(lines);
    free(tag_views);
    strlist_free(&rewritten);
    str_free(&file);
}

// --- The scan's view of the runs ----------------------------------------------------------------

static void editor_mepml_run_ref_add(EditorMepmlRunRefs *out, int id, bool gui, int buffer_id, StrView code, int fence_row,
                                     int rows) {
    EditorMepmlRunRef r;
    r.id = id;
    r.gui = gui;
    r.buffer_id = buffer_id;
    r.code = str_from(code);
    r.fence_row = fence_row;
    r.rows = rows;
    array_push(out, r);
}

void editor_mepml_run_refs(const EditorState *editor, EditorMepmlRunRefs *out) {
    editor_mepml_run_refs_free(out);
    for (size_t i = 0; i < editor_mepml_term_count(editor); i++) {
        const EditorMepmlTermRun *t = editor_mepml_term_at(editor, i);
        editor_mepml_run_ref_add(out, t->id, false, t->buffer_id, str_view(&t->code), t->fence_row, t->rows);
    }
    for (size_t i = 0; i < editor_mepml_gui_count(editor); i++) {
        const EditorMepmlGuiRun *g = editor_mepml_gui_at(editor, i);
        editor_mepml_run_ref_add(out, g->id, true, g->buffer_id, str_view(&g->code), g->fence_row, g->rows);
    }
}

void editor_mepml_run_follow(EditorState *editor, int id, bool gui, int fence_row, int results_end) {
    if (gui) {
        EditorMepmlGuiRun *g = editor_mepml_gui_run(editor, id);
        if (!g) return;
        g->fence_row = fence_row;
        g->results_end = results_end;
    } else {
        EditorMepmlTermRun *t = editor_mepml_term_run(editor, id);
        if (!t) return;
        t->fence_row = fence_row;
        t->results_end = results_end;
    }
}
