// gui_embed.h's web view on X11: the page lives in mep-webview
// (webview_gtk_main.c), a WebKitGTK program of its own, whose window the
// X11 backend adopts into the pane exactly as it adopts any program's
// (gui_embed_x11.c). What :Browser shows on Linux.
//
// Why a separate process, where macOS puts a WKWebView straight into mep's
// window: WebKitGTK is a GTK 4 widget, and GTK 4 brings its own main loop
// and its own GL renderer -- sharing mep's thread with its GLX drawing
// would mean pumping GLib every frame and taking the GL context back after
// each pump, and whatever WebKit's own rendering needs of its environment
// (software GL on some machines, the DMA-BUF renderer off) could not be
// set without setting it for mep too. A process costs an X window adoption
// instead, which the backend already does for every :exec pane.
//
// So this object is two things joined: the adopted X11 window (`inner`,
// which gets place, hide, focus, has_focus, the Ctrl-\ release) and a pipe
// to the program (load, back, the theme...). Until the window shows --
// the program takes a moment to start -- it is alive with nothing on
// screen, and what was asked of it (the keyboard, the address bar) is
// kept to be done once it has. The protocol is webview_gtk_main.c's
// header. mep polls the program's lines, and looks for its window, from
// alive(), which gui_embed_app_tick asks every frame.

#include "gui_embed.h"

#if defined(MEP_GUI_EMBED_X11)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <unistd.h>

#include "base/fs.h"
#include "base/mem.h"
#include "job.h"

#define HELPER_NAME "mep-webview"

// mep-webview beside the running mep ($MEP_WEBVIEW_HELPER first, a build
// or install always puts it there), else on PATH; "" when it is nowhere.
static void find_helper(Str *out) {
    str_clear(out);
    const char *env = getenv("MEP_WEBVIEW_HELPER");
    if (env && *env && fs_is_file(env)) {
        str_set(out, sv_from_cstr(env));
        return;
    }
    char buf[4096];
    const ssize_t len = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (len > 0) {
        Str sibling = path_join(path_dirname(sv_make(buf, (size_t)len)), SV_LIT(HELPER_NAME));
        const bool found = fs_is_file(str_cstr(&sibling)) && access(str_cstr(&sibling), X_OK) == 0;
        if (found) str_set(out, str_view(&sibling));
        str_free(&sibling);
        if (found) return;
    }
    gui_embed_find_program(SV_LIT(HELPER_NAME), out);
}

static void append_hex(Str *s, GuiEmbedRgb c) { str_appendf(s, "#%02x%02x%02x", c.r, c.g, c.b); }

// What the program says and whether it is still running: shared with the
// job's callbacks (counted), as in gui_embed.c.
typedef struct HelperState {
    int refs;
    bool exited;
    int exit_code;
    StrList lines;
} HelperState;

static void helper_state_unref(void *ctx) {
    HelperState *s = (HelperState *)ctx;
    if (!s || --s->refs > 0) return;
    strlist_free(&s->lines);
    free(s);
}
static void helper_on_stdout(void *ctx, StrView line) { strlist_push(&((HelperState *)ctx)->lines, line); }
static void helper_on_stderr(void *ctx, StrView line) {
    (void)ctx;
    fprintf(stderr, "%s: %.*s\n", HELPER_NAME, (int)line.len, line.ptr ? line.ptr : "");
}
static void helper_on_exit(void *ctx, int code) {
    HelperState *s = (HelperState *)ctx;
    s->exited = true;
    s->exit_code = code;
}

typedef struct HelperWebView {
    GuiEmbedWindow base;
    GuiEmbedBackend *be;
    HelperState *state;
    GuiEmbedWindow *inner;
    int job_id;
    int pid;
    bool pointer_through;
    bool focus_pending;
    Str url, title;
} HelperWebView;

#define HV(self) ((HelperWebView *)(self))

static void hv_send(HelperWebView *v, StrView line) {
    if (v->job_id <= 0 || v->state->exited) return;
    Str l = str_from(line);
    str_push(&l, '\n');
    job_manager_write_stdin(v->job_id, str_view(&l));
    str_free(&l);
}

// The program's lines since last time, and its window once it has one.
static void hv_poll(HelperWebView *v) {
    for (size_t k = 0; k < v->state->lines.len; k++) {
        const StrView line = str_view(&v->state->lines.items[k]);
        const size_t sp = sv_find_char(line, ' ', 0);
        const StrView kind = sv_sub(line, 0, sp);
        const StrView value = sp == SV_NPOS ? sv_make("", 0) : sv_tail(line, sp + 1);
        if (sv_eq(kind, SV_LIT("url"))) str_set(&v->url, value);
        else if (sv_eq(kind, SV_LIT("title"))) str_set(&v->title, value);
    }
    strlist_free(&v->state->lines);
    if (v->inner || v->state->exited || v->pid <= 0) return;
    GuiEmbedPids tree = {NULL, 0, 0};
    gui_embed_process_tree(v->pid, &tree);
    v->inner = gui_embed_backend_adopt(v->be, tree.items, tree.len, /*allow_unowned=*/false);
    gui_embed_pids_free(&tree);
    if (!v->inner) return;
    gui_embed_window_set_pointer_through(v->inner, v->pointer_through);
}

// --- The window ------------------------------------------------------------------

static void hv_destroy(GuiEmbedWindow *self) {
    HelperWebView *v = HV(self);
    gui_embed_window_free(v->inner);
    v->inner = NULL;
    if (v->job_id > 0 && !v->state->exited) {
        hv_send(v, SV_LIT("close"));
        job_manager_close_stdin(v->job_id);
        // (It quits on its own on `close` or a closed pipe; this is for
        // one that is stuck.)
        job_manager_kill(v->job_id);
    }
    if (v->pid > 0) gui_embed_backend_child_ended(v->be, v->pid);
    helper_state_unref(v->state);
    str_free(&v->url);
    str_free(&v->title);
    free(v);
}

static bool hv_alive(GuiEmbedWindow *self) {
    HelperWebView *v = HV(self);
    hv_poll(v);
    return !v->state->exited && (!v->inner || gui_embed_window_alive(v->inner));
}

static void hv_place(GuiEmbedWindow *self, GuiEmbedRect full, GuiEmbedRect clip) {
    HelperWebView *v = HV(self);
    if (!v->inner) return;
    gui_embed_window_place(v->inner, full, clip);
    // The X input focus can only go to a window that is on screen:
    // what focus asked for is done here, once it is.
    if (v->focus_pending) {
        v->focus_pending = false;
        gui_embed_window_focus(v->inner, true);
    }
}

static void hv_hide(GuiEmbedWindow *self) {
    if (HV(self)->inner) gui_embed_window_hide(HV(self)->inner);
}

static void hv_focus(GuiEmbedWindow *self, bool on) {
    HelperWebView *v = HV(self);
    if (on) {
        v->focus_pending = true;
    } else {
        v->focus_pending = false;
        if (v->inner) gui_embed_window_focus(v->inner, false);
    }
}

static void hv_set_pointer_through(GuiEmbedWindow *self, bool on) {
    HelperWebView *v = HV(self);
    v->pointer_through = on;
    if (v->inner) gui_embed_window_set_pointer_through(v->inner, on);
}

// (While a focus(true) waits for the window to be on screen, it counts
// as held: the keyboard is not lost before the window could take it.)
static bool hv_has_focus(GuiEmbedWindow *self) {
    HelperWebView *v = HV(self);
    return v->focus_pending || (v->inner && gui_embed_window_has_focus(v->inner));
}

static bool hv_take_release_request(GuiEmbedWindow *self) {
    HelperWebView *v = HV(self);
    return v->inner && gui_embed_window_take_release_request(v->inner);
}

static bool hv_request_close(GuiEmbedWindow *self) {
    HelperWebView *v = HV(self);
    if (v->state->exited) return false;
    hv_send(v, SV_LIT("close"));
    return true;
}

// The adopted mep-webview window's picture, for a mepml results=web
// run (an :exec pane keeps none, so is never asked).
static void hv_capture(GuiEmbedWindow *self, GuiEmbedSnapshot *out) {
    if (HV(self)->inner) gui_embed_window_capture(HV(self)->inner, out);
}

static void hv_title(GuiEmbedWindow *self, Str *out) { str_append(out, str_view(&HV(self)->title)); }

// --- The web view ------------------------------------------------------------------

static void hv_load(GuiEmbedWindow *self, StrView target) {
    // (Nothing mep-webview is sent may hold a line break.)
    Str line = str_from(SV_LIT("load "));
    for (size_t k = 0; k < target.len; k++)
        if (target.ptr[k] != '\n' && target.ptr[k] != '\r') str_push(&line, target.ptr[k]);
    hv_send(HV(self), str_view(&line));
    str_free(&line);
}
static void hv_back(GuiEmbedWindow *self) { hv_send(HV(self), SV_LIT("back")); }
static void hv_forward(GuiEmbedWindow *self) { hv_send(HV(self), SV_LIT("forward")); }
static void hv_reload(GuiEmbedWindow *self) { hv_send(HV(self), SV_LIT("reload")); }
// The address bar takes the keyboard -- which, the bar being the
// program's, means the program does (as on macOS, where the field
// becoming first responder is the page holding the keyboard).
static void hv_edit_address(GuiEmbedWindow *self) {
    hv_send(HV(self), SV_LIT("address"));
    HV(self)->focus_pending = true;
}
static void hv_url(GuiEmbedWindow *self, Str *out) { str_append(out, str_view(&HV(self)->url)); }

static void hv_set_theme(GuiEmbedWindow *self, const GuiEmbedTheme *t) {
    Str line = STR_INIT;
    str_appendf(&line, "theme recolor=%s dark=%s", t->recolor ? "1" : "0", t->dark ? "1" : "0");
    const struct {
        const char *name;
        GuiEmbedRgb c;
    } colors[] = {{"bg", t->bg},         {"fg", t->fg},         {"dim", t->dim},       {"selection", t->selection},
                  {"border", t->border}, {"bar", t->bar},       {"red", t->red},       {"green", t->green},
                  {"yellow", t->yellow}, {"blue", t->blue},     {"purple", t->purple}, {"cyan", t->cyan},
                  {"orange", t->orange}};
    for (size_t k = 0; k < sizeof colors / sizeof colors[0]; k++) {
        str_appendf(&line, " %s=", colors[k].name);
        append_hex(&line, colors[k].c);
    }
    hv_send(HV(self), str_view(&line));
    str_free(&line);
}

static const GuiEmbedWebViewOps kHelperWebOps = {
    .load = hv_load,
    .back = hv_back,
    .forward = hv_forward,
    .reload = hv_reload,
    .edit_address = hv_edit_address,
    .url = hv_url,
    .set_theme = hv_set_theme,
};

static const GuiEmbedWindowOps kHelperWindowOps = {
    .destroy = hv_destroy,
    .alive = hv_alive,
    .place = hv_place,
    .hide = hv_hide,
    .focus = hv_focus,
    .set_pointer_through = hv_set_pointer_through,
    .has_focus = hv_has_focus,
    .take_release_request = hv_take_release_request,
    .request_close = hv_request_close,
    .capture = hv_capture,
    .title = hv_title,
    .web = &kHelperWebOps,
};

static bool hv_start(HelperWebView *v, const Str *helper, Str *why) {
    Str reason = STR_INIT;
    if (!gui_embed_backend_usable(v->be, &reason)) {
        if (why) {
            str_set(why, SV_LIT("cannot show a web page here: "));
            str_append(why, str_view(&reason));
        }
        str_free(&reason);
        return false;
    }
    str_free(&reason);
    JobCallbacks cb;
    memset(&cb, 0, sizeof cb);
    cb.on_stdout = helper_on_stdout;
    cb.on_stderr = helper_on_stderr;
    cb.on_exit = helper_on_exit;
    cb.ctx = v->state;
    cb.ctx_free = helper_state_unref;
    v->state->refs++;  // the job's
    gui_embed_backend_note_existing_windows(v->be);
    Str dir = STR_INIT;
    if (!fs_cwd(&dir)) str_set(&dir, SV_LIT("."));
    StrList env = STRLIST_INIT;
    gui_embed_backend_child_env(v->be, &env);
    StrView *env_views = (StrView *)xmalloc(xmul(env.len + 1, sizeof *env_views));
    for (size_t k = 0; k < env.len; k++) env_views[k] = str_view(&env.items[k]);
    const char *argv[1] = {str_cstr(helper)};
    v->job_id = job_manager_spawn(argv, 1, str_cstr(&dir), &cb, /*use_pty=*/false, env_views, env.len / 2,
                                  /*die_with_parent=*/true);
    free(env_views);
    strlist_free(&env);
    str_free(&dir);
    if (v->job_id == 0 || v->state->exited) {
        if (why) {
            str_set(why, SV_LIT("could not start "));
            str_append(why, str_view(helper));
        }
        return false;
    }
    v->pid = job_manager_pid(v->job_id);
    gui_embed_backend_child_started(v->be, v->pid);
    return true;
}

GuiEmbedWindow *gui_embed_create_web_view(GuiEmbedBackend *backend, void *native_window_handle, GuiEmbedChordFn reserved,
                                          void *ctx, Str *why) {
    // (The reserved chords: X11 keeps none from a program -- the backend
    // has no way to -- so none are kept from the page either.)
    (void)native_window_handle;
    (void)reserved;
    (void)ctx;
    Str helper = STR_INIT;
    find_helper(&helper);
    if (helper.len == 0) {
        if (why)
            str_set(why, SV_LIT(HELPER_NAME " was not found beside mep or on PATH: it is built with mep when webkitgtk-6.0 "
                                            "and gtk4 are installed"));
        str_free(&helper);
        return NULL;
    }
    HelperWebView *v = (HelperWebView *)xcalloc(1, sizeof *v);
    v->base.ops = &kHelperWindowOps;
    v->be = backend;
    v->state = (HelperState *)xcalloc(1, sizeof *v->state);
    v->state->refs = 1;  // the view's
    v->pid = -1;
    const bool ok = hv_start(v, &helper, why);
    str_free(&helper);
    if (!ok) {
        hv_destroy(&v->base);
        return NULL;
    }
    return &v->base;
}

#else

// (ISO C wants something in every translation unit.)
typedef int GuiEmbedWebViewX11Unused;

#endif  // MEP_GUI_EMBED_X11
