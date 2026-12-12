#include "gui_embed.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__)
#include <dirent.h>  // gui_embed_process_tree's /proc walk, below -- Linux only
#endif
#if defined(__APPLE__)
#include <libproc.h>  // gui_embed_process_executable
#include <sys/sysctl.h>
#endif
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>  // gui_embed_process_tree's process-table snapshot
#endif
#if !defined(_WIN32)
#include <unistd.h>  // gui_embed_find_program's access()
#endif

#include "base/array.h"
#include "base/fs.h"
#include "base/mem.h"
#include "job.h"

// The platform-free half of gui_embed.h: the factory that picks an
// implementor, the implementor for platforms without one, the dispatchers
// that give a NULL op its default, and GuiEmbedApp, the abstraction
// everything else talks to.

// --- Small types -------------------------------------------------------------

bool gui_embed_rect_eq(GuiEmbedRect a, GuiEmbedRect b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; }
bool gui_embed_rect_empty(GuiEmbedRect r) { return r.w <= 0 || r.h <= 0; }

bool gui_embed_snapshot_empty(const GuiEmbedSnapshot *s) { return s->width <= 0 || s->height <= 0 || s->rgba_len == 0; }

void gui_embed_snapshot_free(GuiEmbedSnapshot *s) {
    free(s->rgba);
    s->rgba = NULL;
    s->rgba_len = 0;
    s->width = s->height = 0;
    s->clipped = false;
}

void gui_embed_snapshot_copy(GuiEmbedSnapshot *dst, const GuiEmbedSnapshot *src) {
    if (dst == src) return;
    gui_embed_snapshot_free(dst);
    dst->width = src->width;
    dst->height = src->height;
    dst->clipped = src->clipped;
    if (src->rgba_len) {
        dst->rgba = (unsigned char *)xmalloc(src->rgba_len);
        memcpy(dst->rgba, src->rgba, src->rgba_len);
        dst->rgba_len = src->rgba_len;
    }
}

void gui_embed_snapshot_move(GuiEmbedSnapshot *dst, GuiEmbedSnapshot *src) {
    if (dst == src) return;
    gui_embed_snapshot_free(dst);
    *dst = *src;
    src->rgba = NULL;
    src->rgba_len = 0;
    src->width = src->height = 0;
    src->clipped = false;
}

void gui_embed_pids_free(GuiEmbedPids *pids) { array_free(pids); }

static bool pids_contain(const GuiEmbedPids *pids, int pid) {
    for (size_t k = 0; k < pids->len; k++)
        if (pids->items[k] == pid) return true;
    return false;
}

static bool strlist_contains(const StrList *l, StrView v) {
    for (size_t k = 0; k < l->len; k++)
        if (sv_eq(str_view(&l->items[k]), v)) return true;
    return false;
}

// --- Dispatch: a NULL op is the default its comment gives ---------------------

void gui_embed_window_free(GuiEmbedWindow *w) {
    if (w) w->ops->destroy(w);
}
bool gui_embed_window_alive(GuiEmbedWindow *w) { return w->ops->alive(w); }
void gui_embed_window_place(GuiEmbedWindow *w, GuiEmbedRect full, GuiEmbedRect clip) { w->ops->place(w, full, clip); }
void gui_embed_window_hide(GuiEmbedWindow *w) { w->ops->hide(w); }
void gui_embed_window_focus(GuiEmbedWindow *w, bool on) { w->ops->focus(w, on); }
void gui_embed_window_set_pointer_through(GuiEmbedWindow *w, bool on) {
    if (w->ops->set_pointer_through) w->ops->set_pointer_through(w, on);
}
bool gui_embed_window_has_focus(GuiEmbedWindow *w) { return w->ops->has_focus(w); }
bool gui_embed_window_take_release_request(GuiEmbedWindow *w) { return w->ops->take_release_request(w); }
bool gui_embed_window_take_reserved_chord(GuiEmbedWindow *w, Str *key, unsigned *mods) {
    return w->ops->take_reserved_chord ? w->ops->take_reserved_chord(w, key, mods) : false;
}
bool gui_embed_window_request_close(GuiEmbedWindow *w) { return w->ops->request_close(w); }
void gui_embed_window_capture(GuiEmbedWindow *w, GuiEmbedSnapshot *out) {
    gui_embed_snapshot_free(out);
    w->ops->capture(w, out);
}
void gui_embed_window_title(GuiEmbedWindow *w, Str *out) {
    str_clear(out);
    w->ops->title(w, out);
}
bool gui_embed_window_drawn_by_mep(GuiEmbedWindow *w) { return w->ops->drawn_by_mep ? w->ops->drawn_by_mep(w) : false; }
const GuiEmbedSnapshot *gui_embed_window_live_frame(GuiEmbedWindow *w, uint64_t *version) {
    return w->ops->live_frame ? w->ops->live_frame(w, version) : NULL;
}
void gui_embed_window_pointer_move(GuiEmbedWindow *w, int x, int y) {
    if (w->ops->pointer_move) w->ops->pointer_move(w, x, y);
}
void gui_embed_window_pointer_button(GuiEmbedWindow *w, int button, bool down) {
    if (w->ops->pointer_button) w->ops->pointer_button(w, button, down);
}
void gui_embed_window_key(GuiEmbedWindow *w, unsigned keysym, unsigned mods) {
    if (w->ops->key) w->ops->key(w, keysym, mods);
}
void gui_embed_window_text(GuiEmbedWindow *w, uint32_t cp) {
    if (w->ops->text) w->ops->text(w, cp);
}

bool gui_embed_window_is_web_view(const GuiEmbedWindow *w) { return w && w->ops->web; }
void gui_embed_web_view_load(GuiEmbedWindow *w, StrView target) {
    if (w->ops->web) w->ops->web->load(w, target);
}
void gui_embed_web_view_back(GuiEmbedWindow *w) {
    if (w->ops->web) w->ops->web->back(w);
}
void gui_embed_web_view_forward(GuiEmbedWindow *w) {
    if (w->ops->web) w->ops->web->forward(w);
}
void gui_embed_web_view_reload(GuiEmbedWindow *w) {
    if (w->ops->web) w->ops->web->reload(w);
}
void gui_embed_web_view_edit_address(GuiEmbedWindow *w) {
    if (w->ops->web) w->ops->web->edit_address(w);
}
void gui_embed_web_view_url(GuiEmbedWindow *w, Str *out) {
    str_clear(out);
    if (w->ops->web) w->ops->web->url(w, out);
}
void gui_embed_web_view_set_theme(GuiEmbedWindow *w, const GuiEmbedTheme *theme) {
    if (w->ops->web) w->ops->web->set_theme(w, theme);
}

void gui_embed_backend_free(GuiEmbedBackend *b) {
    if (b) b->ops->destroy(b);
}
void gui_embed_backend_name(GuiEmbedBackend *b, Str *out) {
    str_clear(out);
    b->ops->name(b, out);
}
bool gui_embed_backend_usable(GuiEmbedBackend *b, Str *why) { return b->ops->usable(b, why); }
void gui_embed_backend_child_env(GuiEmbedBackend *b, StrList *env) {
    strlist_free(env);
    b->ops->child_env(b, env);
}
void gui_embed_backend_child_started(GuiEmbedBackend *b, int pid) {
    if (b->ops->child_started) b->ops->child_started(b, pid);
}
void gui_embed_backend_child_ended(GuiEmbedBackend *b, int pid) {
    if (b->ops->child_ended) b->ops->child_ended(b, pid);
}
void gui_embed_backend_why_no_window(GuiEmbedBackend *b, Str *out) {
    str_clear(out);
    if (b->ops->why_no_window) b->ops->why_no_window(b, out);
}
bool gui_embed_backend_pointer_through_only(GuiEmbedBackend *b) {
    return b->ops->pointer_through_only ? b->ops->pointer_through_only(b) : false;
}
void gui_embed_backend_note_existing_windows(GuiEmbedBackend *b) { b->ops->note_existing_windows(b); }
GuiEmbedWindow *gui_embed_backend_adopt(GuiEmbedBackend *b, const int *pids, size_t n_pids, bool allow_unowned) {
    return b->ops->adopt(b, pids, n_pids, allow_unowned);
}
GuiEmbedWindow *gui_embed_backend_adopt_handoff(GuiEmbedBackend *b, const StrList *executables, const int *own_pids,
                                                size_t n_own_pids) {
    return b->ops->adopt_handoff ? b->ops->adopt_handoff(b, executables, own_pids, n_own_pids) : NULL;
}
void gui_embed_backend_resolve_application(GuiEmbedBackend *b, StrView name, Str *out) {
    str_clear(out);
    if (b->ops->resolve_application) b->ops->resolve_application(b, name, out);
}
void gui_embed_backend_set_reserved_chords(GuiEmbedBackend *b, GuiEmbedChordFn reserved, void *ctx) {
    if (b->ops->set_reserved_chords) b->ops->set_reserved_chords(b, reserved, ctx);
}
void gui_embed_backend_pump(GuiEmbedBackend *b) { b->ops->pump(b); }
void gui_embed_backend_flush(GuiEmbedBackend *b) { b->ops->flush(b); }

// --- The implementor for everything that cannot embed yet -------------------

typedef struct UnsupportedBackend {
    GuiEmbedBackend base;
    Str why;
} UnsupportedBackend;

static void unsupported_destroy(GuiEmbedBackend *self) {
    UnsupportedBackend *b = (UnsupportedBackend *)self;
    str_free(&b->why);
    free(b);
}
static void unsupported_name(GuiEmbedBackend *self, Str *out) {
    (void)self;
    str_append_cstr(out, "unsupported");
}
static bool unsupported_usable(GuiEmbedBackend *self, Str *why) {
    if (why) str_set(why, str_view(&((UnsupportedBackend *)self)->why));
    return false;
}
static void unsupported_child_env(GuiEmbedBackend *self, StrList *env) {
    (void)self;
    (void)env;
}
static void unsupported_nothing(GuiEmbedBackend *self) { (void)self; }
static GuiEmbedWindow *unsupported_adopt(GuiEmbedBackend *self, const int *pids, size_t n_pids, bool allow_unowned) {
    (void)self;
    (void)pids;
    (void)n_pids;
    (void)allow_unowned;
    return NULL;
}

static const GuiEmbedBackendOps kUnsupportedOps = {
    .destroy = unsupported_destroy,
    .name = unsupported_name,
    .usable = unsupported_usable,
    .child_env = unsupported_child_env,
    .note_existing_windows = unsupported_nothing,
    .adopt = unsupported_adopt,
    .pump = unsupported_nothing,
    .flush = unsupported_nothing,
};

GuiEmbedBackend *gui_embed_create_unsupported_backend(StrView why) {
    UnsupportedBackend *b = (UnsupportedBackend *)xcalloc(1, sizeof *b);
    b->base.ops = &kUnsupportedOps;
    b->why = str_from(why);
    return &b->base;
}

// How long a program may take to open its window before the block says it
// has none (it keeps running; a late window is still adopted).
#define WINDOW_WAIT_SEC 20.0
// How often a shown program's picture is refreshed, for the results it
// leaves behind when it closes itself -- its window is gone by then, so
// the last picture taken is the one kept; often enough that it is the
// frame the user last saw.
#define SNAPSHOT_EVERY_SEC 0.25
// Lines of stdout/stderr kept.
#define KEEP_LINES 200

static void keep_line(StrList *lines, StrView line) {
    strlist_push(lines, line);
    if (lines->len > KEEP_LINES) {
        str_free(&lines->items[0]);
        memmove(lines->items, lines->items + 1, (lines->len - 1) * sizeof *lines->items);
        lines->len--;
    }
}

static void strlist_copy(StrList *dst, const StrList *src) {
    strlist_free(dst);
    for (size_t k = 0; k < src->len; k++) strlist_push(dst, str_view(&src->items[k]));
}

// --- Two backends as one -------------------------------------------------------

typedef struct LayeredBackend {
    GuiEmbedBackend base;
    GuiEmbedBackend *first, *second;
} LayeredBackend;

#define LAYERED(self) ((LayeredBackend *)(self))

static void layered_destroy(GuiEmbedBackend *self) {
    gui_embed_backend_free(LAYERED(self)->first);
    gui_embed_backend_free(LAYERED(self)->second);
    free(self);
}
static void layered_name(GuiEmbedBackend *self, Str *out) {
    Str n = STR_INIT;
    gui_embed_backend_name(LAYERED(self)->first, &n);
    str_append(out, str_view(&n));
    str_push(out, '+');
    gui_embed_backend_name(LAYERED(self)->second, &n);
    str_append(out, str_view(&n));
    str_free(&n);
}
static bool layered_usable(GuiEmbedBackend *self, Str *why) {
    Str why1 = STR_INIT, why2 = STR_INIT;
    bool ok = gui_embed_backend_usable(LAYERED(self)->first, &why1) || gui_embed_backend_usable(LAYERED(self)->second, &why2);
    if (!ok && why) {
        str_set(why, str_view(&why2));
        str_append_cstr(why, "; and X11 programs cannot run on a private display either: ");
        str_append(why, str_view(&why1));
    }
    str_free(&why1);
    str_free(&why2);
    return ok;
}
static void layered_child_env(GuiEmbedBackend *self, StrList *env) {
    LAYERED(self)->first->ops->child_env(LAYERED(self)->first, env);
    LAYERED(self)->second->ops->child_env(LAYERED(self)->second, env);
}
static void layered_child_started(GuiEmbedBackend *self, int pid) {
    gui_embed_backend_child_started(LAYERED(self)->first, pid);
    gui_embed_backend_child_started(LAYERED(self)->second, pid);
}
static void layered_child_ended(GuiEmbedBackend *self, int pid) {
    gui_embed_backend_child_ended(LAYERED(self)->first, pid);
    gui_embed_backend_child_ended(LAYERED(self)->second, pid);
}
static void layered_why_no_window(GuiEmbedBackend *self, Str *out) {
    Str w = STR_INIT;
    gui_embed_backend_why_no_window(LAYERED(self)->second, &w);
    if (w.len == 0) gui_embed_backend_why_no_window(LAYERED(self)->first, &w);
    str_append(out, str_view(&w));
    str_free(&w);
}
static bool layered_pointer_through_only(GuiEmbedBackend *self) {
    return gui_embed_backend_pointer_through_only(LAYERED(self)->second);
}
static void layered_note_existing_windows(GuiEmbedBackend *self) {
    gui_embed_backend_note_existing_windows(LAYERED(self)->first);
    gui_embed_backend_note_existing_windows(LAYERED(self)->second);
}
static GuiEmbedWindow *layered_adopt(GuiEmbedBackend *self, const int *pids, size_t n_pids, bool allow_unowned) {
    LayeredBackend *b = LAYERED(self);
    Str why = STR_INIT;
    const bool first_usable = gui_embed_backend_usable(b->first, &why);
    str_free(&why);
    if (first_usable) {
        GuiEmbedWindow *w = gui_embed_backend_adopt(b->first, pids, n_pids, allow_unowned);
        if (w) return w;
    }
    // (Asked even when it is not usable yet: it can say why a window
    // it sees cannot be shown -- why_no_window.)
    GuiEmbedWindow *w = gui_embed_backend_adopt(b->second, pids, n_pids, allow_unowned);
    // Its window is the second's: what the first set up for it is idle.
    if (w && n_pids > 0) gui_embed_backend_child_ended(b->first, pids[0]);
    return w;
}
static GuiEmbedWindow *layered_adopt_handoff(GuiEmbedBackend *self, const StrList *executables, const int *own_pids,
                                             size_t n_own_pids) {
    return gui_embed_backend_adopt_handoff(LAYERED(self)->second, executables, own_pids, n_own_pids);
}
static void layered_resolve_application(GuiEmbedBackend *self, StrView name, Str *out) {
    Str r = STR_INIT;
    gui_embed_backend_resolve_application(LAYERED(self)->second, name, &r);
    str_append(out, str_view(&r));
    str_free(&r);
}
static void layered_set_reserved_chords(GuiEmbedBackend *self, GuiEmbedChordFn reserved, void *ctx) {
    gui_embed_backend_set_reserved_chords(LAYERED(self)->first, reserved, ctx);
    gui_embed_backend_set_reserved_chords(LAYERED(self)->second, reserved, ctx);
}
static void layered_pump(GuiEmbedBackend *self) {
    gui_embed_backend_pump(LAYERED(self)->first);
    gui_embed_backend_pump(LAYERED(self)->second);
}
static void layered_flush(GuiEmbedBackend *self) {
    gui_embed_backend_flush(LAYERED(self)->first);
    gui_embed_backend_flush(LAYERED(self)->second);
}

static const GuiEmbedBackendOps kLayeredOps = {
    .destroy = layered_destroy,
    .name = layered_name,
    .usable = layered_usable,
    .child_env = layered_child_env,
    .child_started = layered_child_started,
    .child_ended = layered_child_ended,
    .why_no_window = layered_why_no_window,
    .pointer_through_only = layered_pointer_through_only,
    .note_existing_windows = layered_note_existing_windows,
    .adopt = layered_adopt,
    .adopt_handoff = layered_adopt_handoff,
    .resolve_application = layered_resolve_application,
    .set_reserved_chords = layered_set_reserved_chords,
    .pump = layered_pump,
    .flush = layered_flush,
};

GuiEmbedBackend *gui_embed_create_layered_backend(GuiEmbedBackend *first, GuiEmbedBackend *second) {
    LayeredBackend *b = (LayeredBackend *)xcalloc(1, sizeof *b);
    b->base.ops = &kLayeredOps;
    b->first = first;
    b->second = second;
    return &b->base;
}

static GuiEmbedBackend *unsupported_because(const Str *why) { return gui_embed_create_unsupported_backend(str_view(why)); }

GuiEmbedBackend *gui_embed_create_backend(void *native_window_handle) {
    if (native_window_handle == NULL)
        return gui_embed_create_unsupported_backend(SV_LIT("there is no window to embed a program into (a headless run)"));
#if defined(MEP_GUI_EMBED_X11)
    Str why = STR_INIT;
    GuiEmbedBackend *x11 = gui_embed_create_x11_backend(native_window_handle, &why);
    if (!x11) x11 = unsupported_because(&why);
    str_free(&why);
    return x11;
#elif defined(MEP_GUI_EMBED_MACOS)
    Str why = STR_INIT;
    GuiEmbedBackend *mac = gui_embed_create_macos_backend(native_window_handle, &why);
    if (!mac) mac = unsupported_because(&why);
#if defined(MEP_GUI_EMBED_XVFB)
    // X11 programs on a private display of their own (no permission
    // needed); Mac programs as their own windows, as before.
    GuiEmbedBackend *xvfb = gui_embed_create_xvfb_backend(&why);
    if (xvfb) {
        str_free(&why);
        return gui_embed_create_layered_backend(xvfb, mac);
    }
#endif
    str_free(&why);
    return mac;
#elif defined(__EMSCRIPTEN__)
    (void)unsupported_because;
    return gui_embed_create_unsupported_backend(SV_LIT("a browser tab cannot hold another program's window"));
#else
    (void)unsupported_because;
    return gui_embed_create_unsupported_backend(
        SV_LIT("embedding a program's window is not implemented on this platform yet (only X11 and macOS are)"));
#endif
}

#if !defined(MEP_GUI_EMBED_MACOS) && !defined(MEP_GUI_EMBED_X11)
GuiEmbedWindow *gui_embed_create_web_view(GuiEmbedBackend *backend, void *native_window_handle, GuiEmbedChordFn reserved,
                                          void *ctx, Str *why) {
    (void)backend;
    (void)native_window_handle;
    (void)reserved;
    (void)ctx;
    if (why) str_set(why, SV_LIT("a WebKit view inside mep's window is only implemented on macOS and X11 so far"));
    return NULL;
}
#endif

// --- Command lines and programs ------------------------------------------------

// `c` is one of `set`'s characters (never the NUL that ends it).
static bool in_set(char c, const char *set) { return c != '\0' && strchr(set, c) != NULL; }

bool gui_embed_split_command_line(StrView line, StrList *words) {
    strlist_free(words);
    Str word = STR_INIT;
    bool in_word = false;
    char quote = 0;
    bool ok = true;
    for (size_t i = 0; i < line.len && ok; ++i) {
        const char c = line.ptr[i];
        if (quote == '\'') {
            if (c == '\'') quote = 0;
            else str_push(&word, c);
            continue;
        }
        if (quote == '"') {
            if (c == '"') {
                quote = 0;
            } else if (c == '$' || c == '`') {
                ok = false;
            } else if (c == '\\' && i + 1 < line.len && in_set(line.ptr[i + 1], "\"\\$`")) {
                str_push(&word, line.ptr[++i]);
            } else {
                str_push(&word, c);
            }
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\n') {
            if (in_word) strlist_push(words, str_view(&word));
            str_clear(&word);
            in_word = false;
            continue;
        }
        if (in_set(c, "|&;<>()$`*?[]{}!#") || (c == '~' && !in_word)) {
            ok = false;
            continue;
        }
        in_word = true;
        if (c == '\'' || c == '"') {
            quote = c;
        } else if (c == '\\' && i + 1 < line.len) {
            str_push(&word, line.ptr[++i]);
        } else {
            str_push(&word, c);
        }
    }
    if (ok && quote) ok = false;
    if (ok && in_word) strlist_push(words, str_view(&word));
    str_free(&word);
    // The shell's: /bin/sh runs it.
    if (!ok) strlist_free(words);
    return ok && words->len > 0;
}

// `path` made canonical into `*out` (cleared first); "" when it cannot be.
static void canonical_path(const char *path, Str *out) {
    str_clear(out);
    if (!fs_realpath(path, out)) str_clear(out);
}

static bool is_executable_file(const char *path) {
#if defined(_WIN32)
    return fs_is_file(path);
#else
    return fs_is_file(path) && access(path, X_OK) == 0;
#endif
}

void gui_embed_find_program(StrView name, Str *out) {
    str_clear(out);
    if (name.len == 0) return;
    Str n = str_from(name);
    if (sv_find_char(name, '/', 0) != SV_NPOS) {
        canonical_path(str_cstr(&n), out);
        str_free(&n);
        return;
    }
    const char *path = getenv("PATH");
    if (!path) {
        str_free(&n);
        return;
    }
    StrView rest = sv_from_cstr(path), dir;
    // (One field per ':', empty ones included -- and skipped.)
    for (;;) {
        const size_t colon = sv_find_char(rest, ':', 0);
        const bool last = colon == SV_NPOS;
        dir = last ? rest : sv_sub(rest, 0, colon);
        if (dir.len > 0) {
            Str candidate = path_join(dir, str_view(&n));
            const bool found = is_executable_file(str_cstr(&candidate));
            if (found) canonical_path(str_cstr(&candidate), out);
            str_free(&candidate);
            if (found) break;
        }
        if (last) break;
        rest = sv_tail(rest, colon + 1);
    }
    str_free(&n);
}

static bool is_space(char c) { return isspace((unsigned char)c) != 0; }

void gui_embed_launcher_targets(StrView path, StrList *out) {
    strlist_free(out);
    Str p = str_from(path);
    FILE *f = fopen(str_cstr(&p), "rb");
    str_free(&p);
    if (!f) return;
    char head[2] = {0, 0};
    char buf[4096];
    size_t n = 0;
    const bool script = fread(head, 1, 2, f) == 2 && head[0] == '#' && head[1] == '!';
    if (script) n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    if (!script) return;
    const StrView text = sv_make(buf, n);
    for (size_t at = sv_find(text, SV_LIT("exec"), 0); at != SV_NPOS; at = sv_find(text, SV_LIT("exec"), at + 4)) {
        // A word of its own, followed by its program.
        if (at > 0 && !is_space(buf[at - 1]) && buf[at - 1] != ';') continue;
        size_t q = at + 4;
        if (q >= n || (buf[q] != ' ' && buf[q] != '\t')) continue;
        while (q < n && (buf[q] == ' ' || buf[q] == '\t')) ++q;
        char quote = 0;
        if (q < n && (buf[q] == '\'' || buf[q] == '"')) quote = buf[q++];
        if (q >= n || buf[q] != '/') continue;
        size_t end = q;
        while (end < n && buf[end] != '\n' && (quote ? buf[end] != quote : !is_space(buf[end]) && buf[end] != ';')) ++end;
        Str target = str_from(sv_make(buf + q, end - q));
        if (is_executable_file(str_cstr(&target))) {
            Str canon = STR_INIT;
            canonical_path(str_cstr(&target), &canon);
            if (!strlist_contains(out, str_view(&canon))) strlist_push(out, str_view(&canon));
            str_free(&canon);
        }
        str_free(&target);
    }
}

void gui_embed_process_executable(int pid, Str *out) {
    str_clear(out);
    if (pid <= 0) return;
    Str path = STR_INIT;
#if defined(__linux__)
    char link[64];
    snprintf(link, sizeof link, "/proc/%d/exe", pid);
    size_t cap = 256;
    for (;;) {
        char *buf = (char *)xmalloc(cap);
        const ssize_t len = readlink(link, buf, cap);
        if (len < 0) {
            free(buf);
            return;
        }
        if ((size_t)len < cap) {
            str_append_n(&path, buf, (size_t)len);
            free(buf);
            break;
        }
        free(buf);
        cap *= 2;
    }
#elif defined(__APPLE__)
    char buf[PROC_PIDPATHINFO_MAXSIZE];
    if (proc_pidpath(pid, buf, sizeof buf) <= 0) return;
    str_append_cstr(&path, buf);
#else
    str_free(&path);
    return;
#endif
#if defined(__linux__) || defined(__APPLE__)
    if (!fs_realpath(str_cstr(&path), out)) str_set(out, str_view(&path));
    str_free(&path);
#endif
}

// parent -> child, in the order the process table listed them.
typedef struct ParentChild {
    int parent, child;
} ParentChild;
typedef ARRAY(ParentChild) ParentChildren;

// Breadth first from `out`'s first entry: every child of each process in
// `out`, in table order, not yet there.
static void add_descendants(GuiEmbedPids *out, const ParentChildren *links, bool positive_only) {
    for (size_t k = 0; k < out->len; ++k) {
        const int parent = out->items[k];
        for (size_t i = 0; i < links->len; ++i) {
            const int child = links->items[i].child;
            if (links->items[i].parent != parent || (positive_only && child <= 0)) continue;
            if (!pids_contain(out, child)) array_push(out, child);
        }
    }
}

void gui_embed_process_tree(int pid, GuiEmbedPids *out) {
    array_clear(out);
    if (pid <= 0) return;
    array_push(out, pid);
#if defined(__linux__)
    // parent -> children, from every /proc/<pid>/stat.
    ParentChildren links = ARRAY_INIT;
    DIR *d = opendir("/proc");
    if (d) {
        const struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            const int p = atoi(e->d_name);
            if (p <= 0) continue;
            char path[300];
            snprintf(path, sizeof path, "/proc/%s/stat", e->d_name);
            FILE *f = fopen(path, "r");
            if (!f) continue;
            Str stat = STR_INIT;
            int c;
            while ((c = fgetc(f)) != EOF && c != '\n') str_push(&stat, (char)c);
            const bool got = c != EOF || stat.len > 0;
            fclose(f);
            // "pid (comm) state ppid ...": comm may hold spaces and parens.
            const size_t close = got ? sv_rfind_char(str_view(&stat), ')') : SV_NPOS;
            if (close != SV_NPOS) {
                // The state (a word), then the parent's pid.
                const char *s = stat.ptr + close + 1;
                while (*s && isspace((unsigned char)*s)) ++s;
                const bool has_state = *s != '\0';
                while (*s && !isspace((unsigned char)*s)) ++s;
                char *end = NULL;
                const long ppid = has_state ? strtol(s, &end, 10) : 0;
                if (has_state && end != s && ppid >= -2147483647L - 1 && ppid <= 2147483647L) {
                    const ParentChild link = {(int)ppid, p};
                    array_push(&links, link);
                }
            }
            str_free(&stat);
        }
        closedir(d);
    }
    add_descendants(out, &links, false);
    array_free(&links);
#elif defined(__APPLE__)
    // parent -> children, from the kernel's process table (sysctl; libproc's
    // proc_listchildpids is not used: what it returns, a count or a byte
    // size, differs between macOS versions).
    ParentChildren links = ARRAY_INIT;
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
    size_t len = 0;
    if (sysctl(mib, 4, NULL, &len, NULL, 0) == 0 && len > 0) {
        len += 64 * sizeof(struct kinfo_proc);  // room for processes started meanwhile
        char *buf = (char *)xmalloc(len);
        if (sysctl(mib, 4, buf, &len, NULL, 0) == 0) {
            const struct kinfo_proc *procs = (const struct kinfo_proc *)(void *)buf;
            for (size_t k = 0; k < len / sizeof(struct kinfo_proc); ++k) {
                const ParentChild link = {(int)procs[k].kp_eproc.e_ppid, (int)procs[k].kp_proc.p_pid};
                array_push(&links, link);
            }
        }
        free(buf);
    }
    add_descendants(out, &links, true);
    array_free(&links);
#elif defined(_WIN32)
    // parent -> children, from a Toolhelp snapshot of the process table --
    // the same shape as the two branches above, just a different source.
    //
    // Worth knowing: a Windows parent PID is not reclaimed-safe. The field
    // keeps pointing at whatever PID created the process even after that
    // process exits, and PIDs are reused, so an unrelated new process can
    // appear to be a child of one of ours. The walk below is only ever
    // used to clean up a tree mep itself started moments earlier, which
    // makes the window for that narrow -- but it is not zero, and this is
    // the reason the result should not be treated as authoritative.
    ParentChildren links = ARRAY_INIT;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W entry;
        memset(&entry, 0, sizeof entry);
        entry.dwSize = sizeof(entry);
        if (Process32FirstW(snapshot, &entry)) {
            do {
                const ParentChild link = {(int)entry.th32ParentProcessID, (int)entry.th32ProcessID};
                array_push(&links, link);
            } while (Process32NextW(snapshot, &entry));
        }
        CloseHandle(snapshot);
    }
    add_descendants(out, &links, true);
    array_free(&links);
#endif
}

// --- GuiEmbedApp --------------------------------------------------------------

// What the job's callbacks write into: shared with them (counted), so one
// that fires after the app is gone writes into nothing that matters.
typedef struct JobState {
    int refs;
    bool exited;
    int exit_code;
    StrList out, err;
    uint64_t serial;  // bumped on every line
} JobState;

static void job_state_unref(void *ctx) {
    JobState *s = (JobState *)ctx;
    if (!s || --s->refs > 0) return;
    strlist_free(&s->out);
    strlist_free(&s->err);
    free(s);
}
static void job_state_on_stdout(void *ctx, StrView line) {
    JobState *s = (JobState *)ctx;
    keep_line(&s->out, line);
    s->serial++;
}
static void job_state_on_stderr(void *ctx, StrView line) {
    JobState *s = (JobState *)ctx;
    keep_line(&s->err, line);
    s->serial++;
}
static void job_state_on_exit(void *ctx, int code) {
    JobState *s = (JobState *)ctx;
    s->exited = true;
    s->exit_code = code;
}

struct GuiEmbedApp {
    GuiEmbedBackend *backend;
    JobState *job_state;
    uint64_t job_serial_seen;
    GuiEmbedWindow *window;
    uint64_t window_serial;
    int job_id;
    int pid;
    GuiEmbedAppState state;
    int exit_code;
    bool exited;
    int stops;
    double started_at;
    double last_snapshot;
    bool placed;  // placed during the frame being drawn
    bool pointer_through;
    bool focus_gained;
    bool shown;  // placed during the last frame drawn
    bool focused;
    bool focus_lost;
    bool snapshots;
    StrList handoff_exes;  // set_handoff, plus what its processes ran while it waited
    bool handed_off;       // its window is a handed-off one
    bool in_process;       // its window is mep's own (start_window)
    double exited_at;      // when the process ended (a hand-off is looked for a while after)
    Str title;
    GuiEmbedSnapshot snapshot;
    uint64_t snapshot_serial;
    StrList out, err;
    uint64_t output_serial;
};

static void set_window(GuiEmbedApp *app, GuiEmbedWindow *w) {
    if (app->window == w) return;
    gui_embed_window_free(app->window);
    app->window = w;
    app->window_serial++;
}

static void retitle(GuiEmbedApp *app) {
    Str t = STR_INIT;
    gui_embed_window_title(app->window, &t);
    str_free(&app->title);
    app->title = t;
}

GuiEmbedApp *gui_embed_app_new(GuiEmbedBackend *backend) {
    GuiEmbedApp *app = (GuiEmbedApp *)xcalloc(1, sizeof *app);
    app->backend = backend;
    app->pid = -1;
    app->state = GUI_EMBED_APP_STARTING;
    app->started_at = -1.0;
    app->last_snapshot = -1.0;
    app->snapshots = true;
    app->exited_at = -1.0;
    return app;
}

void gui_embed_app_free(GuiEmbedApp *app) {
    if (!app) return;
    set_window(app, NULL);
    if (app->job_id > 0 && !app->exited) job_manager_kill_hard(app->job_id);
    if (app->pid > 0) gui_embed_backend_child_ended(app->backend, app->pid);
    job_state_unref(app->job_state);
    strlist_free(&app->handoff_exes);
    str_free(&app->title);
    gui_embed_snapshot_free(&app->snapshot);
    strlist_free(&app->out);
    strlist_free(&app->err);
    free(app);
}

void gui_embed_app_set_handoff(GuiEmbedApp *app, StrView executable) {
    strlist_free(&app->handoff_exes);
    strlist_push(&app->handoff_exes, executable);
    StrList targets = STRLIST_INIT;
    gui_embed_launcher_targets(executable, &targets);
    for (size_t k = 0; k < targets.len; k++)
        if (!strlist_contains(&app->handoff_exes, str_view(&targets.items[k])))
            strlist_push(&app->handoff_exes, str_view(&targets.items[k]));
    strlist_free(&targets);
}

bool gui_embed_app_start(GuiEmbedApp *app, const char *const *argv, size_t argc, const char *cwd, Str *error) {
    Str why = STR_INIT;
    if (!gui_embed_backend_usable(app->backend, &why)) {
        if (error) {
            str_set(error, SV_LIT("Cannot show a program's window here: "));
            str_append(error, str_view(&why));
        }
        str_free(&why);
        return false;
    }
    str_free(&why);
    if (argc == 0) {
        if (error) str_set(error, SV_LIT("Nothing to run"));
        return false;
    }
#if defined(__EMSCRIPTEN__)
    (void)argv;
    (void)cwd;
    (void)job_state_on_stdout;
    (void)job_state_on_stderr;
    (void)job_state_on_exit;
    if (error) str_set(error, SV_LIT("Running a program needs the desktop build"));
    return false;
#else
    JobState *state = (JobState *)xcalloc(1, sizeof *state);
    state->refs = 2;  // the app's, and the job's (its ctx_free)
    job_state_unref(app->job_state);
    app->job_state = state;
    app->job_serial_seen = UINT64_MAX;  // (the first tick takes its output, empty or not)
    JobCallbacks cb;
    memset(&cb, 0, sizeof cb);
    cb.on_stdout = job_state_on_stdout;
    cb.on_stderr = job_state_on_stderr;
    cb.on_exit = job_state_on_exit;
    cb.ctx = state;
    cb.ctx_free = job_state_unref;
    gui_embed_backend_note_existing_windows(app->backend);
    StrList env = STRLIST_INIT;
    gui_embed_backend_child_env(app->backend, &env);
    StrView *env_views = (StrView *)xmalloc(xmul(env.len + 1, sizeof *env_views));
    for (size_t k = 0; k < env.len; k++) env_views[k] = str_view(&env.items[k]);
    // (No pty to hang up when mep goes: the program is tied to mep instead.)
    app->job_id = job_manager_spawn(argv, argc, cwd, &cb, /*use_pty=*/false, env_views, env.len / 2,
                                    /*die_with_parent=*/true);
    free(env_views);
    strlist_free(&env);
    if (app->job_id == 0) {
        if (error) {
            str_set(error, SV_LIT("Could not start "));
            str_append_cstr(error, argv[0]);
        }
        job_state_unref(app->job_state);
        app->job_state = NULL;
        return false;
    }
    app->pid = job_manager_pid(app->job_id);
    gui_embed_backend_child_started(app->backend, app->pid);
    app->state = GUI_EMBED_APP_STARTING;
    return true;
#endif
}

void gui_embed_app_start_window(GuiEmbedApp *app, GuiEmbedWindow *window) {
    set_window(app, window);
    app->in_process = true;
    gui_embed_window_set_pointer_through(app->window, app->pointer_through);
    app->state = GUI_EMBED_APP_SHOWN;
    retitle(app);
}

bool gui_embed_app_in_process(const GuiEmbedApp *app) { return app->in_process; }
GuiEmbedWindow *gui_embed_app_window(const GuiEmbedApp *app) { return app->window; }
uint64_t gui_embed_app_window_serial(const GuiEmbedApp *app) { return app->window_serial; }

static void take_snapshot(GuiEmbedApp *app) {
    if (!app->window || !app->snapshots) return;
    GuiEmbedSnapshot s = GUI_EMBED_SNAPSHOT_INIT;
    gui_embed_window_capture(app->window, &s);
    // A window the pane's edge cuts off captures as a piece of itself. That
    // piece may be all there is to show, but it must not replace a whole
    // picture already taken: an export saves whatever is kept here, and a
    // scroll just before it would otherwise leave a sliver of the window.
    const bool worse = s.clipped && !gui_embed_snapshot_empty(&app->snapshot) && !app->snapshot.clipped;
    if (!gui_embed_snapshot_empty(&s) && !worse) {
        gui_embed_snapshot_move(&app->snapshot, &s);
        app->snapshot_serial++;
    }
    gui_embed_snapshot_free(&s);
    Str t = STR_INIT;
    gui_embed_window_title(app->window, &t);
    if (t.len > 0) {
        str_free(&app->title);
        app->title = t;
    } else {
        str_free(&t);
    }
}

// The window just adopted: shown, with its title.
static void adopted(GuiEmbedApp *app) {
    gui_embed_window_set_pointer_through(app->window, app->pointer_through);
    app->state = GUI_EMBED_APP_SHOWN;
    retitle(app);
    app->last_snapshot = -1.0;
}

void gui_embed_app_tick(GuiEmbedApp *app, double now, bool allow_unowned) {
    if (app->started_at < 0) app->started_at = now;
    JobState *js = app->job_state;
    if (js) {
        if (js->serial != app->job_serial_seen) {
            app->job_serial_seen = js->serial;
            strlist_copy(&app->out, &js->out);
            strlist_copy(&app->err, &js->err);
            app->output_serial++;
        }
        if (js->exited && !app->exited) {
            app->exited = true;
            app->exit_code = js->exit_code;
            // (A handed-off window is not on anything set up for it.)
            if (app->pid > 0 && !app->handed_off) gui_embed_backend_child_ended(app->backend, app->pid);
        }
    }
    if (app->exited && !app->handed_off) {
        if (app->exited_at < 0) app->exited_at = now;
        // Started while a copy of it was already running, it asked that
        // copy for a window and exited: the window is looked for a while
        // yet, among the copy's (set_handoff).
        if (app->handoff_exes.len > 0 && !app->window && now - app->exited_at < WINDOW_WAIT_SEC) {
            const int own[1] = {app->pid};
            set_window(app, gui_embed_backend_adopt_handoff(app->backend, &app->handoff_exes, own, 1));
            if (app->window) {
                app->handed_off = true;
                adopted(app);
            } else {
                app->state = GUI_EMBED_APP_STARTING;
            }
            return;
        }
        set_window(app, NULL);
        app->focused = false;
        app->state = GUI_EMBED_APP_EXITED;
        return;
    }
    // A handed-off window is the program: once it is gone (closed, or let
    // go of by stop), so is the program. So is a window of mep's own.
    if ((app->handed_off || app->in_process) && (!app->window || !gui_embed_window_alive(app->window))) {
        set_window(app, NULL);
        app->focused = false;
        app->state = GUI_EMBED_APP_EXITED;
        return;
    }
    if (!app->window) {
        GuiEmbedPids tree = {NULL, 0, 0};
        gui_embed_process_tree(app->pid, &tree);
        if (app->pid > 0) set_window(app, gui_embed_backend_adopt(app->backend, tree.items, tree.len, allow_unowned));
        // What its processes run, for a hand-off once it exits: a launcher
        // script's real program is what an already-running copy runs too.
        if (!app->window && app->handoff_exes.len > 0) {
            Str exe = STR_INIT;
            for (size_t k = 0; k < tree.len; k++) {
                gui_embed_process_executable(tree.items[k], &exe);
                if (exe.len > 0 && !strlist_contains(&app->handoff_exes, str_view(&exe)))
                    strlist_push(&app->handoff_exes, str_view(&exe));
            }
            str_free(&exe);
        }
        gui_embed_pids_free(&tree);
        if (app->window) {
            adopted(app);
        } else if (now - app->started_at > WINDOW_WAIT_SEC) {
            app->state = GUI_EMBED_APP_NO_WINDOW;
        }
        return;
    }
    // (A page's title changes as it is browsed.)
    if (app->in_process) retitle(app);
    if (!gui_embed_window_alive(app->window)) {
        // Closed its window but still running (or about to exit): the
        // picture it last showed is what the results keep.
        set_window(app, NULL);
        app->focused = false;
        app->state = GUI_EMBED_APP_NO_WINDOW;
        return;
    }
    if (app->focused) {
        if (gui_embed_window_take_release_request(app->window) || !gui_embed_window_has_focus(app->window)) {
            gui_embed_window_focus(app->window, false);
            app->focused = false;
            app->focus_lost = true;
        }
    } else if ((app->pointer_through ||
                (gui_embed_backend_pointer_through_only(app->backend) && !gui_embed_window_drawn_by_mep(app->window))) &&
               app->shown && gui_embed_window_has_focus(app->window)) {
        // Clicked into (the pointer reaches it directly): it has taken the
        // keyboard, so it is focused -- Ctrl-\ or a click outside gives it back.
        gui_embed_window_focus(app->window, true);
        app->focused = true;
        app->focus_gained = true;
    }
    // (What was on screen -- a window clipped by the pane's edge captures
    // as the part that showed, which take_snapshot keeps only while it has
    // nothing whole.)
    if (app->snapshots && app->shown && (app->last_snapshot < 0 || now - app->last_snapshot >= SNAPSHOT_EVERY_SEC)) {
        take_snapshot(app);
        app->last_snapshot = now;
    }
}

void gui_embed_app_place(GuiEmbedApp *app, GuiEmbedRect full, GuiEmbedRect clip) {
    if (!app->window) return;
    app->placed = true;
    gui_embed_window_place(app->window, full, clip);
}

void gui_embed_app_end_frame(GuiEmbedApp *app) {
    app->shown = app->placed;
    if (!app->window) {
        app->placed = false;
        return;
    }
    if (!app->placed) {
        gui_embed_window_hide(app->window);
        if (app->focused) {
            // Off screen: nothing to type into.
            gui_embed_window_focus(app->window, false);
            app->focused = false;
            app->focus_lost = true;
        }
    }
    app->placed = false;
}

bool gui_embed_app_focus(GuiEmbedApp *app, bool on) {
    if (!app->window) return false;
    if (on == app->focused) return true;
    gui_embed_window_focus(app->window, on);
    app->focused = on;
    return true;
}

bool gui_embed_app_focused(const GuiEmbedApp *app) { return app->focused; }

void gui_embed_app_set_pointer_through(GuiEmbedApp *app, bool on) {
    app->pointer_through = on;
    if (app->window) gui_embed_window_set_pointer_through(app->window, on);
}

bool gui_embed_app_take_focus_gained(GuiEmbedApp *app) {
    const bool gained = app->focus_gained;
    app->focus_gained = false;
    return gained;
}

bool gui_embed_app_take_focus_lost(GuiEmbedApp *app) {
    const bool lost = app->focus_lost;
    app->focus_lost = false;
    return lost;
}

bool gui_embed_app_handed_off(const GuiEmbedApp *app) { return app->handed_off; }
void gui_embed_app_set_snapshots(GuiEmbedApp *app, bool on) { app->snapshots = on; }

bool gui_embed_app_drawn_by_mep(const GuiEmbedApp *app) { return app->window && gui_embed_window_drawn_by_mep(app->window); }
const GuiEmbedSnapshot *gui_embed_app_live_frame(GuiEmbedApp *app, uint64_t *version) {
    return app->window ? gui_embed_window_live_frame(app->window, version) : NULL;
}
void gui_embed_app_pointer_move(GuiEmbedApp *app, int x, int y) {
    if (app->window) gui_embed_window_pointer_move(app->window, x, y);
}
void gui_embed_app_pointer_button(GuiEmbedApp *app, int button, bool down) {
    if (app->window) gui_embed_window_pointer_button(app->window, button, down);
}
void gui_embed_app_key(GuiEmbedApp *app, unsigned keysym, unsigned mods) {
    if (app->window) gui_embed_window_key(app->window, keysym, mods);
}
void gui_embed_app_text(GuiEmbedApp *app, uint32_t cp) {
    if (app->window) gui_embed_window_text(app->window, cp);
}
bool gui_embed_app_take_reserved_chord(GuiEmbedApp *app, Str *key, unsigned *mods) {
    return app->window && gui_embed_window_take_reserved_chord(app->window, key, mods);
}

void gui_embed_app_stop(GuiEmbedApp *app) {
    if (app->handed_off || app->in_process) {
        // Not mep's process (the user's own copy of the program): its window
        // is asked to close, and only let go of -- left as it is -- when it
        // will not, or on a second stop. Nothing is ever signalled.
        if (app->stops == 0) take_snapshot(app);
        ++app->stops;
        if (app->window && (app->stops > 1 || !gui_embed_window_request_close(app->window))) {
            if (app->focused) gui_embed_window_focus(app->window, false);
            set_window(app, NULL);
        }
        return;
    }
    // Still waiting for a handed-off window: stop waiting.
    strlist_free(&app->handoff_exes);
    if (app->exited || app->job_id <= 0) return;
    if (app->stops++ == 0) {
        // Its picture as it was when stopped, then a close request (the
        // program may ask about unsaved work), else SIGTERM.
        take_snapshot(app);
        if (!app->window || !gui_embed_window_request_close(app->window)) job_manager_kill(app->job_id);
    } else if (app->stops == 2) {
        job_manager_kill(app->job_id);
    } else {
        job_manager_kill_hard(app->job_id);
    }
}

int gui_embed_app_stops(const GuiEmbedApp *app) { return app->stops; }
double gui_embed_app_started_at(const GuiEmbedApp *app) { return app->started_at; }
GuiEmbedAppState gui_embed_app_state(const GuiEmbedApp *app) { return app->state; }
int gui_embed_app_exit_code(const GuiEmbedApp *app) { return app->exit_code; }
const Str *gui_embed_app_title(const GuiEmbedApp *app) { return &app->title; }
const GuiEmbedSnapshot *gui_embed_app_last_snapshot(const GuiEmbedApp *app) { return &app->snapshot; }
uint64_t gui_embed_app_snapshot_serial(const GuiEmbedApp *app) { return app->snapshot_serial; }
const StrList *gui_embed_app_stdout(const GuiEmbedApp *app) { return &app->out; }
const StrList *gui_embed_app_stderr(const GuiEmbedApp *app) { return &app->err; }
uint64_t gui_embed_app_output_serial(const GuiEmbedApp *app) { return app->output_serial; }
