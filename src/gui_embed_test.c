// Tests for gui_embed.h's abstraction, GuiEmbedApp, driven through a fake
// implementor -- the point of the bridge split: everything that decides
// *what* happens to an embedded program (when its window is adopted,
// shown, hidden, focused, released, how it is stopped, what it leaves
// behind) runs here with real child processes but no windowing system.
// The X11 implementor itself is exercised live (help/mepml.org's exec-gui
// section describes what to try).

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/str.h"
#include "base/thread.h"
#include "gui_embed.h"
#include "job.h"

static int g_failures = 0;
static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "gui_embed_test:%d: CHECK failed: %s\n", line, expression);
    ++g_failures;
}
#define CHECK(expr) check((bool)(expr), #expr, __LINE__)

static GuiEmbedRect rect(int x, int y, int w, int h) {
    const GuiEmbedRect r = {x, y, w, h};
    return r;
}

// What the fake window was told to do.
typedef struct {
    bool alive;
    bool shown;
    int places, hides;
    GuiEmbedRect full, clip;
    bool focused;
    bool has_focus;  // what the "windowing system" says
    bool release_request;
    bool takes_close;
    int close_requests;
    int captures;
    // What the next capture hands back: a whole window by default, a
    // piece of one (the pane's edge cut it off) when `capture_clipped`.
    bool capture_clipped;
    int capture_height;
} WindowLog;

static void window_log_init(WindowLog *log) {
    memset(log, 0, sizeof *log);
    log->alive = true;
    log->takes_close = true;
    log->capture_height = 1;
}

typedef struct {
    GuiEmbedWindow base;
    WindowLog *log;  // the backend's, which outlives the window
} FakeWindow;

static WindowLog *wlog(GuiEmbedWindow *self) { return ((FakeWindow *)self)->log; }

static void fake_window_destroy(GuiEmbedWindow *self) { free(self); }
static bool fake_window_alive(GuiEmbedWindow *self) { return wlog(self)->alive; }
static void fake_window_place(GuiEmbedWindow *self, GuiEmbedRect full, GuiEmbedRect clip) {
    WindowLog *log = wlog(self);
    ++log->places;
    log->shown = true;
    log->full = full;
    log->clip = clip;
}
static void fake_window_hide(GuiEmbedWindow *self) {
    ++wlog(self)->hides;
    wlog(self)->shown = false;
}
static void fake_window_focus(GuiEmbedWindow *self, bool on) {
    wlog(self)->focused = on;
    wlog(self)->has_focus = on;
}
static bool fake_window_has_focus(GuiEmbedWindow *self) { return wlog(self)->has_focus; }
static bool fake_window_take_release_request(GuiEmbedWindow *self) {
    const bool r = wlog(self)->release_request;
    wlog(self)->release_request = false;
    return r;
}
static bool fake_window_request_close(GuiEmbedWindow *self) {
    ++wlog(self)->close_requests;
    return wlog(self)->takes_close;
}
static void fake_window_capture(GuiEmbedWindow *self, GuiEmbedSnapshot *out) {
    WindowLog *log = wlog(self);
    ++log->captures;
    gui_embed_snapshot_free(out);
    out->width = 2;
    out->height = log->capture_height;
    out->clipped = log->capture_clipped;
    const size_t n = (size_t)out->width * (size_t)out->height * 4;
    if (n) {
        out->rgba = (unsigned char *)malloc(n);
        if (!out->rgba) abort();
        memset(out->rgba, 255, n);
        out->rgba_len = n;
    }
}
static void fake_window_title(GuiEmbedWindow *self, Str *out) {
    (void)self;
    str_append_cstr(out, "fake");
}

static const GuiEmbedWindowOps kFakeWindowOps = {
    fake_window_destroy,
    fake_window_alive,
    fake_window_place,
    fake_window_hide,
    fake_window_focus,
    NULL,  // set_pointer_through
    fake_window_has_focus,
    fake_window_take_release_request,
    NULL,  // take_reserved_chord
    fake_window_request_close,
    fake_window_capture,
    fake_window_title,
    NULL,  // drawn_by_mep
    NULL,  // live_frame
    NULL,  // pointer_move
    NULL,  // pointer_button
    NULL,  // key
    NULL,  // text
    NULL,  // web
};

static GuiEmbedWindow *new_fake_window(WindowLog *log) {
    FakeWindow *w = (FakeWindow *)calloc(1, sizeof *w);
    if (!w) abort();
    w->base.ops = &kFakeWindowOps;
    w->log = log;
    return &w->base;
}

typedef struct {
    GuiEmbedBackend base;
    WindowLog log;
    bool window_ready;
    bool handoff_ready;  // a copy already running opens the window instead
    int handoff_asks;
    StrList handoff_exes;
    GuiEmbedPids handoff_own;
    int noted;
    GuiEmbedPids last_pids;
    bool last_allow_unowned;
} FakeBackend;

static FakeBackend *fb(GuiEmbedBackend *self) { return (FakeBackend *)self; }

static void set_pids(GuiEmbedPids *dst, const int *pids, size_t n) {
    dst->len = 0;
    for (size_t i = 0; i < n; i++) {
        if (dst->len == dst->cap) {
            dst->cap = dst->cap ? dst->cap * 2 : 8;
            dst->items = (int *)realloc(dst->items, dst->cap * sizeof(int));
            if (!dst->items) abort();
        }
        dst->items[dst->len++] = pids[i];
    }
}

static void fake_backend_destroy(GuiEmbedBackend *self) { (void)self; }  // lives on the test's stack
static void fake_backend_name(GuiEmbedBackend *self, Str *out) {
    (void)self;
    str_append_cstr(out, "fake");
}
static bool fake_backend_usable(GuiEmbedBackend *self, Str *why) {
    (void)self;
    (void)why;
    return true;
}
static void fake_backend_child_env(GuiEmbedBackend *self, StrList *env) {
    (void)self;
    strlist_push_cstr(env, "MEP_GUI_EMBED_FAKE");
    strlist_push_cstr(env, "1");
}
static void fake_backend_note_existing_windows(GuiEmbedBackend *self) { ++fb(self)->noted; }
static GuiEmbedWindow *fake_backend_adopt(GuiEmbedBackend *self, const int *pids, size_t n_pids, bool allow_unowned) {
    FakeBackend *be = fb(self);
    set_pids(&be->last_pids, pids, n_pids);
    be->last_allow_unowned = allow_unowned;
    if (!be->window_ready) return NULL;
    be->window_ready = false;
    return new_fake_window(&be->log);
}
static GuiEmbedWindow *fake_backend_adopt_handoff(GuiEmbedBackend *self, const StrList *executables, const int *own_pids,
                                                  size_t n_own_pids) {
    FakeBackend *be = fb(self);
    ++be->handoff_asks;
    strlist_free(&be->handoff_exes);
    for (size_t i = 0; i < executables->len; i++) strlist_push(&be->handoff_exes, str_view(&executables->items[i]));
    set_pids(&be->handoff_own, own_pids, n_own_pids);
    if (!be->handoff_ready) return NULL;
    be->handoff_ready = false;
    return new_fake_window(&be->log);
}
static void fake_backend_nothing(GuiEmbedBackend *self) { (void)self; }

static const GuiEmbedBackendOps kFakeBackendOps = {
    fake_backend_destroy,
    fake_backend_name,
    fake_backend_usable,
    fake_backend_child_env,
    NULL,  // child_started
    NULL,  // child_ended
    NULL,  // why_no_window
    NULL,  // pointer_through_only
    fake_backend_note_existing_windows,
    fake_backend_adopt,
    fake_backend_adopt_handoff,
    NULL,  // resolve_application
    NULL,  // set_reserved_chords
    fake_backend_nothing,  // pump
    fake_backend_nothing,  // flush
};

static void fake_backend_init(FakeBackend *be) {
    memset(be, 0, sizeof *be);
    be->base.ops = &kFakeBackendOps;
    window_log_init(&be->log);
}
static void fake_backend_free(FakeBackend *be) {
    strlist_free(&be->handoff_exes);
    gui_embed_pids_free(&be->handoff_own);
    gui_embed_pids_free(&be->last_pids);
}

static bool start(GuiEmbedApp *app, const char *const *argv, size_t argc, Str *error) {
    return gui_embed_app_start(app, argv, argc, ".", error);
}

typedef bool (*DoneFn)(GuiEmbedApp *app, FakeBackend *be);

// Runs frames (job polling + tick) until `done` or ~5 s.
static bool run_until(GuiEmbedApp *app, FakeBackend *be, double *now, DoneFn done) {
    for (int k = 0; k < 500; ++k) {
        job_manager_poll_all();
        *now += 0.01;
        gui_embed_app_tick(app, *now, false);
        if (done(app, be)) return true;
        thread_sleep_ms(10);
    }
    return false;
}

static bool asked_with_pids(GuiEmbedApp *app, FakeBackend *be) {
    (void)app;
    return be->last_pids.len != 0;
}
static bool is_shown(GuiEmbedApp *app, FakeBackend *be) {
    (void)be;
    return gui_embed_app_state(app) == GUI_EMBED_APP_SHOWN;
}
static bool is_exited(GuiEmbedApp *app, FakeBackend *be) {
    (void)be;
    return gui_embed_app_state(app) == GUI_EMBED_APP_EXITED;
}
static bool handoff_asked(GuiEmbedApp *app, FakeBackend *be) {
    (void)app;
    return be->handoff_asks > 0;
}

static bool snapshot_empty(const GuiEmbedApp *app) { return gui_embed_snapshot_empty(gui_embed_app_last_snapshot(app)); }
static const GuiEmbedSnapshot *last_snapshot(const GuiEmbedApp *app) { return gui_embed_app_last_snapshot(app); }

static void test_unsupported(void) {
    // No window at all (a headless run): the unsupported implementor, with a reason.
    GuiEmbedBackend *none = gui_embed_create_backend(NULL);
    Str why = STR_INIT;
    Str name = STR_INIT;
    gui_embed_backend_name(none, &name);
    CHECK(sv_eq_cstr(str_view(&name), "unsupported"));
    CHECK(!gui_embed_backend_usable(none, &why));
    CHECK(sv_find(str_view(&why), SV_LIT("headless"), 0) != SV_NPOS);
    GuiEmbedApp *app = gui_embed_app_new(none);
    Str error = STR_INIT;
    static const char *const kTrue[] = {"true"};
    CHECK(!start(app, kTrue, 1, &error));
    CHECK(sv_find(str_view(&error), SV_LIT("Cannot show"), 0) != SV_NPOS);
    gui_embed_app_free(app);
    gui_embed_backend_free(none);
    str_free(&error);
    str_free(&name);
    str_free(&why);
}

static void test_lifecycle(void) {
    FakeBackend be;
    fake_backend_init(&be);
    GuiEmbedApp *app = gui_embed_app_new(&be.base);
    Str error = STR_INIT;
    // A program that runs until told to stop, printing a line first.
    static const char *const kArgv[] = {"/bin/sh", "-c", "echo hello; echo oops >&2; exec sleep 30"};
    CHECK(start(app, kArgv, 3, &error));
    CHECK(be.noted == 1);
    double now = 0.0;
    // No window yet: it keeps asking, with the program's pid among those it asks about.
    run_until(app, &be, &now, asked_with_pids);
    CHECK(gui_embed_app_state(app) == GUI_EMBED_APP_STARTING);
    CHECK(be.last_pids.len != 0);
    CHECK(!gui_embed_app_focus(app, true));  // nothing to focus

    // The window appears: adopted.
    be.window_ready = true;
    run_until(app, &be, &now, is_shown);
    CHECK(gui_embed_app_state(app) == GUI_EMBED_APP_SHOWN);
    CHECK(sv_eq_cstr(str_view(gui_embed_app_title(app)), "fake"));

    // Placed while drawn; hidden the frame it is not.
    gui_embed_app_place(app, rect(10, 20, 300, 200), rect(0, 0, 800, 600));
    gui_embed_app_end_frame(app);
    CHECK(be.log.shown && gui_embed_rect_eq(be.log.full, rect(10, 20, 300, 200)));
    gui_embed_app_end_frame(app);  // a frame that did not draw it
    CHECK(!be.log.shown && be.log.hides == 1);

    // Photographed while on screen (clipped or not), never while hidden,
    // and at most four times a second.
    const int before = be.log.captures;
    now += 5.0;
    gui_embed_app_tick(app, now, false);  // hidden last frame
    CHECK(be.log.captures == before);
    gui_embed_app_place(app, rect(10, 20, 300, 200), rect(0, 100, 800, 600));  // top clipped
    gui_embed_app_end_frame(app);
    now += 5.0;
    gui_embed_app_tick(app, now, false);
    CHECK(be.log.captures == before + 1);
    gui_embed_app_place(app, rect(10, 20, 300, 200), rect(0, 0, 800, 600));
    gui_embed_app_end_frame(app);
    now += 0.1;
    gui_embed_app_tick(app, now, false);
    CHECK(be.log.captures == before + 1);
    CHECK(!snapshot_empty(app));

    // The keyboard: given, then handed back from inside the program.
    CHECK(gui_embed_app_focus(app, true) && gui_embed_app_focused(app) && be.log.focused);
    be.log.release_request = true;
    gui_embed_app_tick(app, now, false);
    CHECK(!gui_embed_app_focused(app) && !be.log.focused && gui_embed_app_take_focus_lost(app));
    CHECK(!gui_embed_app_take_focus_lost(app));  // reported once
    // ... and lost when the user puts the focus elsewhere.
    gui_embed_app_focus(app, true);
    be.log.has_focus = false;
    gui_embed_app_tick(app, now, false);
    CHECK(!gui_embed_app_focused(app) && gui_embed_app_take_focus_lost(app));
    // ... and when it goes off screen while focused.
    gui_embed_app_place(app, rect(10, 20, 300, 200), rect(0, 0, 800, 600));
    gui_embed_app_end_frame(app);
    gui_embed_app_focus(app, true);
    gui_embed_app_end_frame(app);  // not placed this frame
    CHECK(!gui_embed_app_focused(app) && gui_embed_app_take_focus_lost(app));

    // Stopping: a close request first. This fake window accepts it but its
    // program ignores it (sleep has no window), so a second stop signals.
    gui_embed_app_stop(app);
    CHECK(be.log.close_requests == 1 && gui_embed_app_stops(app) == 1);
    CHECK(gui_embed_app_state(app) != GUI_EMBED_APP_EXITED);
    gui_embed_app_stop(app);
    run_until(app, &be, &now, is_exited);
    CHECK(gui_embed_app_state(app) == GUI_EMBED_APP_EXITED);
    CHECK(gui_embed_app_stops(app) == 2);
    const StrList *out = gui_embed_app_stdout(app), *err = gui_embed_app_stderr(app);
    CHECK(out->len != 0 && sv_eq_cstr(str_view(&out->items[0]), "hello"));
    CHECK(err->len != 0 && sv_eq_cstr(str_view(&err->items[0]), "oops"));
    CHECK(!snapshot_empty(app));  // kept after the window is gone
    gui_embed_app_free(app);
    fake_backend_free(&be);
    str_free(&error);
}

static void test_window_closes_first(void) {
    FakeBackend be;
    fake_backend_init(&be);
    be.window_ready = true;
    GuiEmbedApp *app = gui_embed_app_new(&be.base);
    Str error = STR_INIT;
    static const char *const kArgv[] = {"/bin/sh", "-c", "exec sleep 30"};
    CHECK(start(app, kArgv, 3, &error));
    double now = 0.0;
    run_until(app, &be, &now, is_shown);
    // The program closes its window but keeps running.
    be.log.alive = false;
    gui_embed_app_tick(app, now, false);
    CHECK(gui_embed_app_state(app) == GUI_EMBED_APP_NO_WINDOW);
    // A window that takes no close requests: the first stop signals at once.
    gui_embed_app_stop(app);
    run_until(app, &be, &now, is_exited);
    CHECK(gui_embed_app_state(app) == GUI_EMBED_APP_EXITED);
    gui_embed_app_free(app);
    fake_backend_free(&be);
    str_free(&error);
}

static void test_exit_status(void) {
    FakeBackend be;
    fake_backend_init(&be);
    GuiEmbedApp *app = gui_embed_app_new(&be.base);
    Str error = STR_INIT;
    static const char *const kArgv[] = {"/bin/sh", "-c", "exit 3"};
    CHECK(start(app, kArgv, 3, &error));
    double now = 0.0;
    run_until(app, &be, &now, is_exited);
    CHECK(gui_embed_app_state(app) == GUI_EMBED_APP_EXITED && gui_embed_app_exit_code(app) == 3 &&
          gui_embed_app_stops(app) == 0);
    gui_embed_app_free(app);
    fake_backend_free(&be);
    str_free(&error);
}

// A window taller than the pane captures as the part that showed. That
// piece must not replace a whole picture already taken: an export saves
// whatever the last snapshot holds, and a scroll just before it would
// otherwise leave a sliver of the window in the document.
static void test_clipped_snapshot_keeps_whole_picture(void) {
    FakeBackend be;
    fake_backend_init(&be);
    be.window_ready = true;
    GuiEmbedApp *app = gui_embed_app_new(&be.base);
    Str error = STR_INIT;
    static const char *const kArgv[] = {"/bin/sh", "-c", "exec sleep 30"};
    CHECK(start(app, kArgv, 3, &error));
    double now = 0.0;
    run_until(app, &be, &now, is_shown);

    // Fully on screen: the whole window, 40 rows of it.
    be.log.capture_clipped = false;
    be.log.capture_height = 40;
    gui_embed_app_place(app, rect(0, 0, 2, 40), rect(0, 0, 800, 600));
    gui_embed_app_end_frame(app);
    now += 5.0;
    gui_embed_app_tick(app, now, false);
    CHECK(last_snapshot(app)->height == 40 && !last_snapshot(app)->clipped);

    // Scrolled so only its top shows: the sliver does not take its place.
    be.log.capture_clipped = true;
    be.log.capture_height = 3;
    gui_embed_app_place(app, rect(0, 0, 2, 40), rect(0, 0, 800, 3));
    gui_embed_app_end_frame(app);
    now += 5.0;
    gui_embed_app_tick(app, now, false);
    CHECK(last_snapshot(app)->height == 40 && !last_snapshot(app)->clipped);

    // A fresh whole picture still does.
    be.log.capture_clipped = false;
    be.log.capture_height = 41;
    gui_embed_app_place(app, rect(0, 0, 2, 41), rect(0, 0, 800, 600));
    gui_embed_app_end_frame(app);
    now += 5.0;
    gui_embed_app_tick(app, now, false);
    CHECK(last_snapshot(app)->height == 41);

    gui_embed_app_stop(app);
    gui_embed_app_stop(app);
    run_until(app, &be, &now, is_exited);
    gui_embed_app_free(app);
    fake_backend_free(&be);
    str_free(&error);
}

// A window that never fit keeps the best piece seen: something to show
// beats nothing.
static void test_clipped_snapshot_when_nothing_whole_seen(void) {
    FakeBackend be;
    fake_backend_init(&be);
    be.window_ready = true;
    GuiEmbedApp *app = gui_embed_app_new(&be.base);
    Str error = STR_INIT;
    static const char *const kArgv[] = {"/bin/sh", "-c", "exec sleep 30"};
    CHECK(start(app, kArgv, 3, &error));
    double now = 0.0;
    run_until(app, &be, &now, is_shown);

    be.log.capture_clipped = true;
    be.log.capture_height = 3;
    gui_embed_app_place(app, rect(0, 0, 2, 40), rect(0, 0, 800, 3));
    gui_embed_app_end_frame(app);
    now += 5.0;
    gui_embed_app_tick(app, now, false);
    CHECK(last_snapshot(app)->height == 3 && last_snapshot(app)->clipped);

    // More of it showed: that is the better piece.
    be.log.capture_height = 20;
    gui_embed_app_place(app, rect(0, 0, 2, 40), rect(0, 0, 800, 20));
    gui_embed_app_end_frame(app);
    now += 5.0;
    gui_embed_app_tick(app, now, false);
    CHECK(last_snapshot(app)->height == 20 && last_snapshot(app)->clipped);

    gui_embed_app_stop(app);
    gui_embed_app_stop(app);
    run_until(app, &be, &now, is_exited);
    gui_embed_app_free(app);
    fake_backend_free(&be);
    str_free(&error);
}

static bool list_contains(const StrList *l, const Str *s) {
    for (size_t i = 0; i < l->len; i++)
        if (sv_eq(str_view(&l->items[i]), str_view(s))) return true;
    return false;
}

// A program that hands its window to a copy of itself already running and
// exits (a browser): that window is looked for after the exit, and is then
// the program -- it ends when the window closes, and stopping it only ever
// asks the window to close.
static void test_handoff(void) {
    Str sh = STR_INIT;
    gui_embed_find_program(SV_LIT("sh"), &sh);
    CHECK(sh.len != 0);
    {
        FakeBackend be;
        fake_backend_init(&be);
        GuiEmbedApp *app = gui_embed_app_new(&be.base);
        gui_embed_app_set_snapshots(app, false);
        gui_embed_app_set_handoff(app, str_view(&sh));
        Str error = STR_INIT;
        // While it runs, what its children run joins what a hand-off may run.
        static const char *const kArgv[] = {"/bin/sh", "-c", "sleep 0.3; exit 0"};
        CHECK(start(app, kArgv, 3, &error));
        double now = 0.0;
        run_until(app, &be, &now, handoff_asked);
        CHECK(be.handoff_asks > 0);
        CHECK(gui_embed_app_state(app) == GUI_EMBED_APP_STARTING);  // exited, still waiting
        CHECK(be.handoff_exes.len != 0 && sv_eq(str_view(&be.handoff_exes.items[0]), str_view(&sh)));
        Str sleep_path = STR_INIT;
        gui_embed_find_program(SV_LIT("sleep"), &sleep_path);
        CHECK(list_contains(&be.handoff_exes, &sleep_path));
        str_free(&sleep_path);
        CHECK(be.handoff_own.len != 0);
        be.handoff_ready = true;
        run_until(app, &be, &now, is_shown);
        CHECK(gui_embed_app_state(app) == GUI_EMBED_APP_SHOWN);
        CHECK(gui_embed_app_handed_off(app));
        // Shown, but no pictures: they were turned off.
        gui_embed_app_place(app, rect(0, 0, 100, 100), rect(0, 0, 100, 100));
        gui_embed_app_end_frame(app);
        now += 5.0;
        gui_embed_app_tick(app, now, false);
        CHECK(be.log.captures == 0);
        // Stopping asks the window to close, and the process is not ours to signal.
        gui_embed_app_stop(app);
        CHECK(be.log.close_requests == 1);
        CHECK(gui_embed_app_state(app) == GUI_EMBED_APP_SHOWN);
        be.log.alive = false;  // the user's program closed it
        gui_embed_app_tick(app, now, false);
        CHECK(gui_embed_app_state(app) == GUI_EMBED_APP_EXITED);
        gui_embed_app_free(app);
        fake_backend_free(&be);
        str_free(&error);
    }
    {
        // A handed-off window that will not close is let go of on the second stop.
        FakeBackend be;
        fake_backend_init(&be);
        be.handoff_ready = true;
        be.log.takes_close = false;
        GuiEmbedApp *app = gui_embed_app_new(&be.base);
        gui_embed_app_set_handoff(app, str_view(&sh));
        Str error = STR_INIT;
        static const char *const kArgv[] = {"/bin/sh", "-c", "exit 0"};
        CHECK(start(app, kArgv, 3, &error));
        double now = 0.0;
        run_until(app, &be, &now, is_shown);
        CHECK(gui_embed_app_handed_off(app));
        gui_embed_app_stop(app);  // refused: let go of at once
        gui_embed_app_tick(app, now, false);
        CHECK(gui_embed_app_state(app) == GUI_EMBED_APP_EXITED);
        CHECK(be.log.close_requests == 1);
        gui_embed_app_free(app);
        fake_backend_free(&be);
        str_free(&error);
    }
    {
        // No hand-off ever comes: given up on, and the program has ended.
        FakeBackend be;
        fake_backend_init(&be);
        GuiEmbedApp *app = gui_embed_app_new(&be.base);
        gui_embed_app_set_handoff(app, str_view(&sh));
        Str error = STR_INIT;
        static const char *const kArgv[] = {"/bin/sh", "-c", "exit 3"};
        CHECK(start(app, kArgv, 3, &error));
        double now = 0.0;
        run_until(app, &be, &now, handoff_asked);
        CHECK(gui_embed_app_state(app) == GUI_EMBED_APP_STARTING);
        now += 60.0;
        gui_embed_app_tick(app, now, false);
        CHECK(gui_embed_app_state(app) == GUI_EMBED_APP_EXITED);
        CHECK(gui_embed_app_exit_code(app) == 3);
        gui_embed_app_free(app);
        fake_backend_free(&be);
        str_free(&error);
    }
    {
        // Without a hand-off set, an exit is the end at once.
        FakeBackend be;
        fake_backend_init(&be);
        be.handoff_ready = true;
        GuiEmbedApp *app = gui_embed_app_new(&be.base);
        Str error = STR_INIT;
        static const char *const kArgv[] = {"/bin/sh", "-c", "exit 0"};
        CHECK(start(app, kArgv, 3, &error));
        double now = 0.0;
        run_until(app, &be, &now, is_exited);
        CHECK(gui_embed_app_state(app) == GUI_EMBED_APP_EXITED);
        CHECK(be.handoff_asks == 0 && !gui_embed_app_handed_off(app));
        gui_embed_app_free(app);
        fake_backend_free(&be);
        str_free(&error);
    }
    str_free(&sh);
}

// `w` holds exactly the `n` words `want`.
static bool words_are(const StrList *w, const char *const *want, size_t n) {
    if (w->len != n) return false;
    for (size_t i = 0; i < n; i++)
        if (!sv_eq_cstr(str_view(&w->items[i]), want[i])) return false;
    return true;
}

static bool split(const char *line, StrList *w) { return gui_embed_split_command_line(sv_from_cstr(line), w); }

static void test_split_command_line(void) {
    StrList w = STRLIST_INIT;
    static const char *const kOne[] = {"firefox"};
    CHECK(split("firefox", &w) && words_are(&w, kOne, 1));
    static const char *const kThree[] = {"firefox", "--private-window", "https://x.org/a"};
    CHECK(split("  firefox   --private-window  https://x.org/a  ", &w) && words_are(&w, kThree, 3));
    static const char *const kQuoted[] = {"open", "two words", "and \"three\"", "a b", ""};
    CHECK(split("open 'two words' \"and \\\"three\\\"\" a\\ b ''", &w) && words_are(&w, kQuoted, 5));
    CHECK(split("Visual Studio Code", &w) && w.len == 3);
    // The shell's: run by /bin/sh instead.
    static const char *const kShell[] = {"a | b", "a > out", "a; b",   "a && b", "echo $HOME", "echo \"$HOME\"", "ls *.txt",
                                         "cd ~",  "a `b`",   "unterminated 'quote"};
    for (size_t i = 0; i < sizeof kShell / sizeof kShell[0]; i++) {
        CHECK(!split(kShell[i], &w));
        CHECK(w.len == 0);
    }
    static const char *const kTilde[] = {"a~b"};
    CHECK(split("a~b", &w) && words_are(&w, kTilde, 1));  // ~ only expands at a word's start
    CHECK(!split("   ", &w));
    strlist_free(&w);
}

static Str find_program(const char *name) {
    Str out = STR_INIT;
    gui_embed_find_program(sv_from_cstr(name), &out);
    return out;
}

static void test_find_program(void) {
    Str sh = find_program("sh");
    CHECK(sh.len != 0 && sh.ptr[0] == '/');
    Str bin_sh = find_program("/bin/sh");
    CHECK(sv_eq(str_view(&bin_sh), str_view(&sh)) || bin_sh.len != 0);
    str_free(&bin_sh);
    Str none = find_program("mep-no-such-program-anywhere");
    CHECK(none.len == 0);
    str_free(&none);
    Str empty = find_program("");
    CHECK(empty.len == 0);
    str_free(&empty);
    Str exe = STR_INIT;
    gui_embed_process_executable(-1, &exe);
    CHECK(exe.len == 0);
    str_free(&exe);
    str_free(&sh);
}

static void test_launcher_targets(void) {
    // Homebrew's cask wrappers: `exec '<the app's program>' "$@"`.
    Str sh = find_program("sh");
    Str dir = STR_INIT;
    fs_temp_dir(&dir);
    Str script = str_printf("%s/mep-gui-embed-launcher-test.sh", str_cstr(&dir));
    Str body = str_printf("#!/bin/bash\n# exec /not/this/one\nexec '%s' \"$@\"\nnotexec /bin/ls\nexec /no/such/program\n",
                          str_cstr(&sh));
    fs_write_file(str_cstr(&script), str_view(&body));
    str_free(&body);
    StrList targets = STRLIST_INIT;
    gui_embed_launcher_targets(str_view(&script), &targets);
    CHECK(targets.len == 1 && sv_eq(str_view(&targets.items[0]), str_view(&sh)));
    body = str_printf("#!/bin/sh\nfoo && exec %s -c true\n", str_cstr(&sh));
    fs_write_file(str_cstr(&script), str_view(&body));
    str_free(&body);
    gui_embed_launcher_targets(str_view(&script), &targets);
    CHECK(targets.len == 1 && sv_eq(str_view(&targets.items[0]), str_view(&sh)));
    gui_embed_launcher_targets(str_view(&sh), &targets);
    CHECK(targets.len == 0);  // a program, not a script
    Str missing = str_printf("%s/mep-no-such-launcher", str_cstr(&dir));
    gui_embed_launcher_targets(str_view(&missing), &targets);
    CHECK(targets.len == 0);
    str_free(&missing);
    remove(str_cstr(&script));
    strlist_free(&targets);
    str_free(&script);
    str_free(&dir);
    str_free(&sh);
}

static void test_process_tree(void) {
    // A shell with a child: both are in the tree, the shell first.
    static const char *const kArgv[] = {"/bin/sh", "-c", "sleep 30 & wait"};
    JobCallbacks callbacks;
    memset(&callbacks, 0, sizeof callbacks);
    const int id = job_manager_spawn(kArgv, 3, ".", &callbacks, false, NULL, 0, false);
    const int pid = job_manager_pid(id);
    CHECK(pid > 0);
    GuiEmbedPids tree = {NULL, 0, 0};
    for (int k = 0; k < 200 && tree.len < 2; ++k) {
        gui_embed_process_tree(pid, &tree);
        thread_sleep_ms(10);
    }
    CHECK(tree.len >= 2 && tree.items[0] == pid);
    job_manager_kill_hard(id);
    gui_embed_process_tree(-1, &tree);
    CHECK(tree.len == 0);
    gui_embed_pids_free(&tree);
}

int main(void) {
    test_unsupported();
    test_lifecycle();
    test_window_closes_first();
    test_exit_status();
    test_clipped_snapshot_keeps_whole_picture();
    test_clipped_snapshot_when_nothing_whole_seen();
    test_handoff();
    test_split_command_line();
    test_find_program();
    test_launcher_targets();
    test_process_tree();
    job_manager_shutdown_all(200);
    if (g_failures) {
        fprintf(stderr, "gui_embed_test: %d check(s) failed\n", g_failures);
        return 1;
    }
    printf("gui_embed_test: all checks passed\n");
    return 0;
}
