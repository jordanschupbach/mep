// A gui_embed.h implementor that needs no windowing system's help: every
// program gets a private X server of its own (Xvfb, a server that draws
// into memory and shows nothing), and mep shows that server's screen.
//
//   1. child_env starts an Xvfb as big as any pane can be and hands the
//      program its DISPLAY; child_started ties the server to the program.
//   2. adopt takes the program's main window: on a server of its own, any
//      ordinary top-level window is the program's.
//   3. place sizes the server's screen (RandR) and the main window to the
//      block's area. The whole screen is the picture, so the program's
//      menus and dialogs show inside the block too (no window manager:
//      a dialog is wherever its program puts it on that small screen).
//   4. live_frame is the screen's pixels, read back where DAMAGE says they
//      changed; mep draws them as a texture (drawn_by_mep).
//   5. Pointer and keys are mep's: the editor passes them on (pointer_*,
//      key, text), and XTEST plays them to the server. mep keeps the
//      keyboard throughout -- its own chords never reach the program.
//
// Only X11 programs draw here (Tk built for X11, xterm, GTK/Qt built for
// X11 ...). On macOS that excludes every ordinary Mac app, which ignores
// DISPLAY and opens a window of its own: the layered backend
// (gui_embed_create_layered_backend) then adopts that one through
// Accessibility.
//
// Xlib and its extensions are loaded at run time (dlopen), so mep starts
// whether or not they are installed: on macOS they come with XQuartz
// (/opt/X11), as does Xvfb. MEP_XVFB names another Xvfb.

#include "gui_embed.h"

#if defined(MEP_GUI_EMBED_XVFB)

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xdamage.h>
#include <X11/extensions/Xrandr.h>

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/thread.h"
#include "frame_activity.h"

extern char **environ;

// The largest screen a program gets (RandR shrinks it to the block; it
// cannot grow past what the server started with).
#define MAX_SCREEN_W 3840
#define MAX_SCREEN_H 2400
// How long a new server has to come up.
#define SERVER_START_MS 5000

// --- Xlib, loaded at run time ------------------------------------------------

typedef struct Xlib {
    Display *(*XOpenDisplay)(_Xconst char *);
    int (*XCloseDisplay)(Display *);
    Window (*XDefaultRootWindow)(Display *);
    int (*XFlush)(Display *);
    int (*XSync)(Display *, Bool);
    int (*XPending)(Display *);
    int (*XNextEvent)(Display *, XEvent *);
    int (*XFree)(void *);
    Status (*XQueryTree)(Display *, Window, Window *, Window *, Window **, unsigned int *);
    Status (*XGetWindowAttributes)(Display *, Window, XWindowAttributes *);
    int (*XMoveResizeWindow)(Display *, Window, int, int, unsigned int, unsigned int);
    XImage *(*XGetImage)(Display *, Drawable, int, int, unsigned int, unsigned int, unsigned long, int);
    Atom (*XInternAtom)(Display *, _Xconst char *, Bool);
    int (*XGetWindowProperty)(Display *, Window, Atom, long, long, Bool, Atom, Atom *, int *, unsigned long *,
                              unsigned long *, unsigned char **);
    Status (*XSendEvent)(Display *, Window, Bool, long, XEvent *);
    int (*XSetInputFocus)(Display *, Window, int, Time);
    KeyCode (*XKeysymToKeycode)(Display *, KeySym);
    KeySym *(*XGetKeyboardMapping)(Display *, KeyCode, int, int *);
    int (*XChangeKeyboardMapping)(Display *, int, int, KeySym *, int);
    int (*XDisplayKeycodes)(Display *, int *, int *);
    int (*XSelectInput)(Display *, Window, long);
    XErrorHandler (*XSetErrorHandler)(XErrorHandler);
    XIOErrorHandler (*XSetIOErrorHandler)(XIOErrorHandler);
    void (*XSetIOErrorExitHandler)(Display *, XIOErrorExitHandler, void *);
    Status (*XFetchName)(Display *, Window, char **);
    Status (*XGetTransientForHint)(Display *, Window, Window *);
    Bool (*XTestQueryExtension)(Display *, int *, int *, int *, int *);
    int (*XTestFakeKeyEvent)(Display *, unsigned int, Bool, unsigned long);
    int (*XTestFakeButtonEvent)(Display *, unsigned int, Bool, unsigned long);
    int (*XTestFakeMotionEvent)(Display *, int, int, int, unsigned long);
    Bool (*XDamageQueryExtension)(Display *, int *, int *);
    Damage (*XDamageCreate)(Display *, Drawable, int);
    void (*XDamageSubtract)(Display *, Damage, XserverRegion, XserverRegion);
    void (*XRRSetScreenSize)(Display *, Window, int, int, int, int);
    bool ok;
    const char *why;
} Xlib;

static void *open_library(const char *const *names, size_t n) {
    for (size_t k = 0; k < n; k++) {
        void *h = dlopen(names[k], RTLD_NOW | RTLD_LOCAL);
        if (h) return h;
    }
    return NULL;
}

// dlsym's void * into a function pointer field (the conversion ISO C
// leaves to POSIX).
static void load_sym(void *lib, const char *name, void *fn_out, size_t size, bool *all) {
    void *p = dlsym(lib, name);
    memcpy(fn_out, &p, size);
    if (!p) *all = false;
}

static int ignore_error(Display *d, XErrorEvent *e) {
    (void)d;
    (void)e;
    return 0;
}
static int ignore_io_error(Display *d) {
    (void)d;
    return 0;
}

static const Xlib *X(void) {
    static Xlib l;
    static bool loaded = false;
    if (loaded) return &l;
    loaded = true;
#define N(a) (sizeof(a) / sizeof((a)[0]))
#if defined(__APPLE__)
    static const char *const kX11[] = {"/opt/X11/lib/libX11.6.dylib", "libX11.6.dylib"};
    static const char *const kXtst[] = {"/opt/X11/lib/libXtst.6.dylib", "libXtst.6.dylib"};
    static const char *const kXdamage[] = {"/opt/X11/lib/libXdamage.1.dylib", "libXdamage.1.dylib"};
    static const char *const kXrandr[] = {"/opt/X11/lib/libXrandr.2.dylib", "libXrandr.2.dylib"};
#else
    static const char *const kX11[] = {"libX11.so.6"};
    static const char *const kXtst[] = {"libXtst.so.6"};
    static const char *const kXdamage[] = {"libXdamage.so.1"};
    static const char *const kXrandr[] = {"libXrandr.so.2"};
#endif
    void *x11 = open_library(kX11, N(kX11));
    void *xtst = open_library(kXtst, N(kXtst));
    void *xdamage = open_library(kXdamage, N(kXdamage));
    void *xrandr = open_library(kXrandr, N(kXrandr));
#undef N
    if (!x11 || !xtst || !xdamage || !xrandr) {
        l.why = "Xlib is not installed (on macOS: install XQuartz, https://www.xquartz.org)";
        return &l;
    }
    bool all = true;
    // (The sizeof checks each field's type against Xlib's own prototype,
    // without referring to the function.)
#define MEP_X(lib, name) \
    (void)sizeof(l.name = name); \
    load_sym(lib, #name, &l.name, sizeof l.name, &all);
    MEP_X(x11, XOpenDisplay)
    MEP_X(x11, XCloseDisplay)
    MEP_X(x11, XDefaultRootWindow)
    MEP_X(x11, XFlush)
    MEP_X(x11, XSync)
    MEP_X(x11, XPending)
    MEP_X(x11, XNextEvent)
    MEP_X(x11, XFree)
    MEP_X(x11, XQueryTree)
    MEP_X(x11, XGetWindowAttributes)
    MEP_X(x11, XMoveResizeWindow)
    MEP_X(x11, XGetImage)
    MEP_X(x11, XInternAtom)
    MEP_X(x11, XGetWindowProperty)
    MEP_X(x11, XSendEvent)
    MEP_X(x11, XSetInputFocus)
    MEP_X(x11, XKeysymToKeycode)
    MEP_X(x11, XGetKeyboardMapping)
    MEP_X(x11, XChangeKeyboardMapping)
    MEP_X(x11, XDisplayKeycodes)
    MEP_X(x11, XSelectInput)
    MEP_X(x11, XSetErrorHandler)
    MEP_X(x11, XSetIOErrorHandler)
    MEP_X(x11, XSetIOErrorExitHandler)
    MEP_X(x11, XFetchName)
    MEP_X(x11, XGetTransientForHint)
    MEP_X(xtst, XTestQueryExtension)
    MEP_X(xtst, XTestFakeKeyEvent)
    MEP_X(xtst, XTestFakeButtonEvent)
    MEP_X(xtst, XTestFakeMotionEvent)
    MEP_X(xdamage, XDamageQueryExtension)
    MEP_X(xdamage, XDamageCreate)
    MEP_X(xdamage, XDamageSubtract)
    MEP_X(xrandr, XRRSetScreenSize)
#undef MEP_X
    // (XSetIOErrorExitHandler is libX11 1.7+: without it a server
    // that dies would take mep with it.)
    if (!all) {
        l.why = "the installed Xlib is too old (libX11 1.7 or newer is needed)";
        return &l;
    }
    // Requests about windows that have just gone are expected here
    // (a program closing while it is being looked at): ignored.
    l.XSetErrorHandler(ignore_error);
    l.XSetIOErrorHandler(ignore_io_error);
    l.ok = true;
    return &l;
}

static void find_xvfb(Str *out) {
    str_clear(out);
    const char *env = getenv("MEP_XVFB");
    if (env && *env) {
        str_set(out, sv_from_cstr(env));
        return;
    }
    gui_embed_find_program(SV_LIT("Xvfb"), out);
    if (out->len) return;
#if defined(__APPLE__)
    if (access("/opt/X11/bin/Xvfb", X_OK) == 0) str_set(out, SV_LIT("/opt/X11/bin/Xvfb"));
#endif
}

// Servers stopped but not yet reaped (pump reaps them).
static ARRAY(pid_t) g_stopped = ARRAY_INIT;

// --- One program's server ----------------------------------------------------

typedef ARRAY(XRectangle) RectList;
typedef ARRAY(Window) WindowList;

typedef struct Session {
    int refs;  // the backend's and each window's
    pid_t server;
    Str number;  // its display number
    Display *dpy;
    Window root;
    int damage_event;
    Damage damage;
    bool dead;  // the connection is gone: never touched again
    int width, height;
    // The screen's pixels, and what has changed since they were read.
    GuiEmbedSnapshot frame;
    uint64_t version;
    bool all_dirty;
    RectList dirty;
    WindowList mapped;  // top-level windows mapped since last asked
    Atom wm_protocols, wm_delete, net_wm_name, utf8;
    // Characters with no key of their own are typed on spare keycodes,
    // each kept for its character while it is the most recent ones'.
    ARRAY(KeyCode) spare;
    ARRAY(KeySym) spare_sym;
    size_t spare_next;

    // Wakes mep's main loop whenever the server has something to say (a
    // change to the picture, mostly): an idle mep sleeps between frames,
    // and a program that changes by itself (a clock, an animation) would
    // otherwise only show it at the idle frame rate. Re-armed by drain, so
    // that unread data does not wake it again and again.
    Thread watcher;
    bool watching;
    int fd;
    AtomicInt stop, armed;
} Session;

static void watch_loop(void *ctx) {
    Session *s = (Session *)ctx;
    while (!atomic_int_load(&s->stop)) {
        if (!atomic_int_load(&s->armed)) {
            thread_sleep_ms(4);
            continue;
        }
        struct pollfd p = {s->fd, POLLIN, 0};
        if (poll(&p, 1, 100) > 0 && !atomic_int_load(&s->stop)) {
            atomic_int_store(&s->armed, 0);
            activity_note();
            activity_wake_main_loop();
        }
    }
}

static void session_watch(Session *s) {
    s->fd = ConnectionNumber(s->dpy);
    s->watching = thread_start(&s->watcher, watch_loop, s);
}

static Session *session_new(void) {
    Session *s = (Session *)xcalloc(1, sizeof *s);
    s->refs = 1;
    s->server = -1;
    s->all_dirty = true;
    atomic_int_store(&s->stop, 0);
    atomic_int_store(&s->armed, 1);
    return s;
}

static void session_unref(Session *s) {
    if (!s || --s->refs > 0) return;
    atomic_int_store(&s->stop, 1);
    if (s->watching) thread_join(&s->watcher);
    if (s->dpy && !s->dead) X()->XCloseDisplay(s->dpy);
    if (s->server > 0) {
        kill(s->server, SIGTERM);
        array_push(&g_stopped, s->server);
    }
    str_free(&s->number);
    gui_embed_snapshot_free(&s->frame);
    array_free(&s->dirty);
    array_free(&s->mapped);
    array_free(&s->spare);
    array_free(&s->spare_sym);
    free(s);
}

static void session_drain(Session *s) {
    if (s->dead) return;
    const Xlib *x = X();
    while (!s->dead && x->XPending(s->dpy) > 0) {
        XEvent ev;
        x->XNextEvent(s->dpy, &ev);
        if (ev.type == s->damage_event + XDamageNotify) {
            const XDamageNotifyEvent *d = (const XDamageNotifyEvent *)(const void *)&ev;
            const XRectangle r = {d->area.x, d->area.y, d->area.width, d->area.height};
            array_push(&s->dirty, r);
            if (s->dirty.len > 32) s->all_dirty = true;
        } else if (ev.type == MapNotify && !ev.xmap.override_redirect) {
            array_push(&s->mapped, ev.xmap.window);
        }
    }
    atomic_int_store(&s->armed, 1);
}

static int imax(int a, int b) { return a > b ? a : b; }
static int imin(int a, int b) { return a < b ? a : b; }

// Reads back what changed: true when the picture did.
static bool session_refresh(Session *s) {
    if (s->dead || s->width <= 0 || s->height <= 0) return false;
    const Xlib *x = X();
    if (s->damage) x->XDamageSubtract(s->dpy, s->damage, 0, 0);
    if (s->frame.width != s->width || s->frame.height != s->height) {
        gui_embed_snapshot_free(&s->frame);
        s->frame.width = s->width;
        s->frame.height = s->height;
        s->frame.rgba_len = (size_t)s->width * (size_t)s->height * 4;
        s->frame.rgba = (unsigned char *)xcalloc(s->frame.rgba_len, 1);
        s->all_dirty = true;
    }
    if (!s->all_dirty && s->dirty.len == 0) return false;
    RectList rects = ARRAY_INIT;
    if (s->all_dirty) {
        const XRectangle all = {0, 0, (unsigned short)s->width, (unsigned short)s->height};
        array_push(&rects, all);
    } else {
        rects = s->dirty;
        s->dirty.items = NULL;
        s->dirty.cap = 0;
    }
    s->all_dirty = false;
    s->dirty.len = 0;
    bool changed = false;
    for (size_t k = 0; k < rects.len; k++) {
        const XRectangle r = rects.items[k];
        const int x0 = imax(0, (int)r.x), y0 = imax(0, (int)r.y);
        const int x1 = imin(s->width, r.x + (int)r.width), y1 = imin(s->height, r.y + (int)r.height);
        if (x1 <= x0 || y1 <= y0) continue;
        XImage *img = x->XGetImage(s->dpy, s->root, x0, y0, (unsigned)(x1 - x0), (unsigned)(y1 - y0), ~0UL /* AllPlanes */,
                                   ZPixmap);
        if (!img) continue;
        if (img->bits_per_pixel == 32) {
            const bool lsb = img->byte_order == LSBFirst;
            for (int row = 0; row < y1 - y0; ++row) {
                const unsigned char *src = (const unsigned char *)img->data + (size_t)row * (size_t)img->bytes_per_line;
                unsigned char *dst = s->frame.rgba + ((size_t)(y0 + row) * (size_t)s->width + (size_t)x0) * 4;
                for (int col = 0; col < x1 - x0; ++col, src += 4, dst += 4) {
                    // 0x00RRGGBB in the server's byte order.
                    dst[0] = lsb ? src[2] : src[1];
                    dst[1] = lsb ? src[1] : src[2];
                    dst[2] = lsb ? src[0] : src[3];
                    dst[3] = 255;
                }
            }
            changed = true;
        }
        // (XDestroyImage is a macro over the image's own function.)
        img->f.destroy_image(img);
    }
    array_free(&rects);
    if (changed) ++s->version;
    return changed;
}

// The keycode that types `sym`, and whether Shift must be held for it.
static KeyCode session_code_for(Session *s, KeySym sym, bool *shift) {
    const Xlib *x = X();
    *shift = false;
    KeyCode code = x->XKeysymToKeycode(s->dpy, sym);
    if (code) {
        int per = 0;
        KeySym *syms = x->XGetKeyboardMapping(s->dpy, code, 1, &per);
        if (syms) {
            if (per > 1 && syms[0] != sym && syms[1] == sym) *shift = true;
            x->XFree(syms);
        }
        return code;
    }
    // No key has it: a spare keycode is given it.
    if (s->spare.len == 0) {
        int lo = 0, hi = 0;
        x->XDisplayKeycodes(s->dpy, &lo, &hi);
        int per = 0;
        KeySym *syms = x->XGetKeyboardMapping(s->dpy, (KeyCode)lo, hi - lo + 1, &per);
        if (!syms) return 0;
        for (int c = hi; c >= lo && s->spare.len < 8; --c) {
            bool empty = true;
            for (int k = 0; k < per; ++k)
                if (syms[(c - lo) * per + k] != NoSymbol) empty = false;
            if (empty) array_push(&s->spare, (KeyCode)c);
        }
        x->XFree(syms);
        array_clear(&s->spare_sym);
        for (size_t k = 0; k < s->spare.len; k++) array_push(&s->spare_sym, (KeySym)NoSymbol);
        if (s->spare.len == 0) return 0;
    }
    for (size_t k = 0; k < s->spare.len; ++k)
        if (s->spare_sym.items[k] == sym) return s->spare.items[k];
    const size_t k = s->spare_next++ % s->spare.len;
    KeySym both[2] = {sym, sym};
    x->XChangeKeyboardMapping(s->dpy, s->spare.items[k], 2, both, 1);
    x->XSync(s->dpy, False);
    s->spare_sym.items[k] = sym;
    return s->spare.items[k];
}

static void on_connection_lost(Display *d, void *data) {
    (void)d;
    ((Session *)data)->dead = true;
}

// Starts a server; NULL (and `why`) when it would not come up.
static Session *start_server(const Str *xvfb, Str *why) {
    int fds[2];
    if (pipe(fds) != 0) {
        str_set(why, sv_from_cstr(strerror(errno)));
        return NULL;
    }
    // -displayfd: the server picks a free display and writes its number
    // once it takes connections. -terminate: it goes when its last client
    // does (mep's own connection included -- no server outlives mep).
    char screen[32];
    snprintf(screen, sizeof screen, "%dx%dx24", MAX_SCREEN_W, MAX_SCREEN_H);
    char *argv[] = {(char *)str_cstr(xvfb), "-displayfd", "3", "-screen", "0", screen, "-nolisten", "tcp", "-br", "-terminate",
                    "-dpi", "96", NULL};
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    // (In this order: the read end may itself be fd 3.)
    posix_spawn_file_actions_addclose(&fa, fds[0]);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 3);
    if (fds[1] != 3) posix_spawn_file_actions_addclose(&fa, fds[1]);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    pid_t pid = -1;
    const int rc = posix_spawn(&pid, str_cstr(xvfb), &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (rc != 0) {
        close(fds[0]);
        str_set(why, SV_LIT("could not start "));
        str_append(why, str_view(xvfb));
        str_appendf(why, ": %s", strerror(rc));
        return NULL;
    }
    Session *s = session_new();
    s->server = pid;
    Str number = STR_INIT;
    struct pollfd p = {fds[0], POLLIN, 0};
    while (sv_find_char(str_view(&number), '\n', 0) == SV_NPOS && poll(&p, 1, SERVER_START_MS) > 0) {
        char buf[16];
        const ssize_t n = read(fds[0], buf, sizeof buf);
        if (n <= 0) break;
        str_append_n(&number, buf, (size_t)n);
    }
    close(fds[0]);
    while (number.len > 0 && (number.ptr[number.len - 1] == '\n' || number.ptr[number.len - 1] == ' ')) str_truncate(&number, number.len - 1);
    if (number.len == 0) {
        str_set(why, str_view(xvfb));
        str_append_cstr(why, " did not start");
        str_free(&number);
        session_unref(s);  // (stops it)
        return NULL;
    }
    const Xlib *x = X();
    Str display = str_from(SV_LIT(":"));
    str_append(&display, str_view(&number));
    s->dpy = x->XOpenDisplay(str_cstr(&display));
    if (!s->dpy) {
        str_set(why, SV_LIT("could not connect to "));
        str_append(why, str_view(xvfb));
        str_append_cstr(why, " on ");
        str_append(why, str_view(&display));
        str_free(&display);
        str_free(&number);
        session_unref(s);
        return NULL;
    }
    str_free(&display);
    x->XSetIOErrorExitHandler(s->dpy, on_connection_lost, s);
    int ev = 0, err = 0, major = 0, minor = 0;
    if (!x->XTestQueryExtension(s->dpy, &ev, &err, &major, &minor) || !x->XDamageQueryExtension(s->dpy, &s->damage_event, &err)) {
        str_set(why, str_view(xvfb));
        str_append_cstr(why, " lacks the XTEST or DAMAGE extension");
        str_free(&number);
        session_unref(s);
        return NULL;
    }
    s->root = x->XDefaultRootWindow(s->dpy);
    s->damage = x->XDamageCreate(s->dpy, s->root, XDamageReportRawRectangles);
    x->XSelectInput(s->dpy, s->root, SubstructureNotifyMask);
    s->wm_protocols = x->XInternAtom(s->dpy, "WM_PROTOCOLS", False);
    s->wm_delete = x->XInternAtom(s->dpy, "WM_DELETE_WINDOW", False);
    s->net_wm_name = x->XInternAtom(s->dpy, "_NET_WM_NAME", False);
    s->utf8 = x->XInternAtom(s->dpy, "UTF8_STRING", False);
    s->width = MAX_SCREEN_W;
    s->height = MAX_SCREEN_H;
    x->XSync(s->dpy, False);
    s->number = number;
    session_watch(s);
    return s;
}

// --- The program's window ------------------------------------------------------

typedef struct XvfbWindow {
    GuiEmbedWindow base;
    Session *s;
    Window win;
    int placed_w, placed_h;
    bool focused;
} XvfbWindow;

#define XW(self) ((XvfbWindow *)(self))

static void xw_destroy(GuiEmbedWindow *self) {
    session_unref(XW(self)->s);
    free(self);
}

static bool xw_drawn_by_mep(GuiEmbedWindow *self) {
    (void)self;
    return true;
}

static bool xw_alive(GuiEmbedWindow *self) {
    XvfbWindow *w = XW(self);
    if (w->s->dead) return false;
    XWindowAttributes a;
    return X()->XGetWindowAttributes(w->s->dpy, w->win, &a) != 0;
}

static void xw_place(GuiEmbedWindow *self, GuiEmbedRect full, GuiEmbedRect clip) {
    (void)clip;  // (mep draws only the part of the picture inside it)
    XvfbWindow *w = XW(self);
    Session *s = w->s;
    if (s->dead || gui_embed_rect_empty(full)) return;
    const int pw = imin(full.w, MAX_SCREEN_W), ph = imin(full.h, MAX_SCREEN_H);
    if (pw == w->placed_w && ph == w->placed_h) return;
    w->placed_w = pw;
    w->placed_h = ph;
    const Xlib *x = X();
    // The screen is the block: what the program puts anywhere on it
    // (a menu, a dialog) shows there.
    x->XRRSetScreenSize(s->dpy, s->root, pw, ph, pw * 254 / 960, ph * 254 / 960);
    x->XMoveResizeWindow(s->dpy, w->win, 0, 0, (unsigned)pw, (unsigned)ph);
    x->XFlush(s->dpy);
    s->width = pw;
    s->height = ph;
    s->all_dirty = true;
}

static void xw_hide(GuiEmbedWindow *self) { (void)self; }

// The newest ordinary mapped top-level window: a dialog over the main
// window takes the keys before it.
static Window xw_focus_target(XvfbWindow *w) {
    const Xlib *x = X();
    Session *s = w->s;
    Window root = 0, parent = 0, *kids = NULL, target = w->win;
    unsigned n = 0;
    if (x->XQueryTree(s->dpy, s->root, &root, &parent, &kids, &n) && kids) {
        for (unsigned k = 0; k < n; ++k) {  // bottom to top
            XWindowAttributes a;
            if (x->XGetWindowAttributes(s->dpy, kids[k], &a) && a.map_state == IsViewable && !a.override_redirect &&
                a.class == InputOutput)
                target = kids[k];
        }
        x->XFree(kids);
    }
    return target;
}

static void xw_focus(GuiEmbedWindow *self, bool on) {
    XvfbWindow *w = XW(self);
    w->focused = on;
    if (on && !w->s->dead) {
        X()->XSetInputFocus(w->s->dpy, xw_focus_target(w), PointerRoot /* RevertToPointerRoot */, CurrentTime);
        X()->XFlush(w->s->dpy);
    }
}

static bool xw_has_focus(GuiEmbedWindow *self) { return XW(self)->focused && !XW(self)->s->dead; }

static bool xw_take_release_request(GuiEmbedWindow *self) {
    (void)self;
    return false;
}

static bool xw_request_close(GuiEmbedWindow *self) {
    XvfbWindow *w = XW(self);
    Session *s = w->s;
    if (s->dead) return false;
    const Xlib *x = X();
    bool takes_delete = false;
    Atom type = 0;
    int format = 0;
    unsigned long n = 0, after = 0;
    unsigned char *data = NULL;
    if (x->XGetWindowProperty(s->dpy, w->win, s->wm_protocols, 0, 64, False, 4 /* XA_ATOM */, &type, &format, &n, &after, &data) ==
            Success &&
        data) {
        const Atom *protocols = (const Atom *)(const void *)data;
        for (unsigned long k = 0; k < n; ++k)
            if (protocols[k] == s->wm_delete) takes_delete = true;
        x->XFree(data);
    }
    if (!takes_delete) return false;
    XEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.xclient.type = ClientMessage;
    ev.xclient.window = w->win;
    ev.xclient.message_type = s->wm_protocols;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = (long)s->wm_delete;
    ev.xclient.data.l[1] = CurrentTime;
    x->XSendEvent(s->dpy, w->win, False, NoEventMask, &ev);
    x->XFlush(s->dpy);
    return true;
}

static const GuiEmbedSnapshot *xw_live_frame(GuiEmbedWindow *self, uint64_t *version) {
    XvfbWindow *w = XW(self);
    Session *s = w->s;
    session_drain(s);
    // A dialog (any new ordinary window) that opened while the program
    // has the keyboard is where the keys go next.
    if (s->mapped.len > 0) {
        if (w->focused) xw_focus(self, true);
        array_clear(&s->mapped);
    }
    session_refresh(s);
    if (version) *version = s->version;
    return gui_embed_snapshot_empty(&s->frame) ? NULL : &s->frame;
}

static void xw_capture(GuiEmbedWindow *self, GuiEmbedSnapshot *out) {
    uint64_t v = 0;
    const GuiEmbedSnapshot *f = xw_live_frame(self, &v);
    if (f) gui_embed_snapshot_copy(out, f);
}

static void xw_title(GuiEmbedWindow *self, Str *out) {
    XvfbWindow *w = XW(self);
    Session *s = w->s;
    if (s->dead) return;
    const Xlib *x = X();
    Str title = STR_INIT;
    Atom type = 0;
    int format = 0;
    unsigned long n = 0, after = 0;
    unsigned char *data = NULL;
    if (x->XGetWindowProperty(s->dpy, w->win, s->net_wm_name, 0, 256, False, s->utf8, &type, &format, &n, &after, &data) ==
            Success &&
        data) {
        str_append_n(&title, (const char *)data, n);
        x->XFree(data);
    }
    if (title.len == 0) {
        char *name = NULL;
        if (x->XFetchName(s->dpy, w->win, &name) && name) {
            str_append_cstr(&title, name);
            x->XFree(name);
        }
    }
    str_append(out, str_view(&title));
    str_free(&title);
}

static void xw_pointer_move(GuiEmbedWindow *self, int px, int py) {
    Session *s = XW(self)->s;
    if (s->dead) return;
    X()->XTestFakeMotionEvent(s->dpy, 0, px, py, CurrentTime);
    X()->XFlush(s->dpy);
}

static void xw_pointer_button(GuiEmbedWindow *self, int button, bool down) {
    Session *s = XW(self)->s;
    if (s->dead || button < 1) return;
    X()->XTestFakeButtonEvent(s->dpy, (unsigned)button, down ? True : False, CurrentTime);
    X()->XFlush(s->dpy);
}

static void xw_key(GuiEmbedWindow *self, unsigned keysym, unsigned mods) {
    Session *s = XW(self)->s;
    if (s->dead) return;
    const Xlib *x = X();
    bool shift = false;
    const KeyCode code = session_code_for(s, keysym, &shift);
    if (!code) return;
    if (shift) mods |= GUI_EMBED_MOD_SHIFT;
    KeyCode held[4];
    size_t n_held = 0;
    static const struct {
        unsigned bit;
        KeySym sym;
    } kMods[] = {{GUI_EMBED_MOD_SHIFT, XK_Shift_L}, {GUI_EMBED_MOD_CTRL, XK_Control_L}, {GUI_EMBED_MOD_ALT, XK_Alt_L},
                 {GUI_EMBED_MOD_SUPER, XK_Super_L}};
    for (size_t k = 0; k < 4; k++) {
        if (!(mods & kMods[k].bit)) continue;
        bool unused = false;
        const KeyCode c = session_code_for(s, kMods[k].sym, &unused);
        if (c) {
            x->XTestFakeKeyEvent(s->dpy, c, True, CurrentTime);
            held[n_held++] = c;
        }
    }
    x->XTestFakeKeyEvent(s->dpy, code, True, CurrentTime);
    x->XTestFakeKeyEvent(s->dpy, code, False, CurrentTime);
    while (n_held > 0) x->XTestFakeKeyEvent(s->dpy, held[--n_held], False, CurrentTime);
    x->XFlush(s->dpy);
}

static void xw_text(GuiEmbedWindow *self, uint32_t cp) {
    if (cp == '\r' || cp == '\n') {
        xw_key(self, XK_Return, 0);
        return;
    }
    if (cp == '\t') {
        xw_key(self, XK_Tab, 0);
        return;
    }
    if (cp < 0x20 || cp == 0x7f) return;
    // Latin-1 characters are their own keysyms; the rest are 0x01000000 + the code point.
    xw_key(self, cp < 0x100 ? (unsigned)cp : 0x01000000u + (unsigned)cp, 0);
}

static const GuiEmbedWindowOps kXvfbWindowOps = {
    .destroy = xw_destroy,
    .alive = xw_alive,
    .place = xw_place,
    .hide = xw_hide,
    .focus = xw_focus,
    .has_focus = xw_has_focus,
    .take_release_request = xw_take_release_request,
    .request_close = xw_request_close,
    .capture = xw_capture,
    .title = xw_title,
    .drawn_by_mep = xw_drawn_by_mep,
    .live_frame = xw_live_frame,
    .pointer_move = xw_pointer_move,
    .pointer_button = xw_pointer_button,
    .key = xw_key,
    .text = xw_text,
};

// --- The backend -----------------------------------------------------------------

typedef struct PidSession {
    int pid;
    Session *s;
} PidSession;

typedef struct XvfbBackend {
    GuiEmbedBackend base;
    Str xvfb;
    Session *pending;
    ARRAY(PidSession) sessions;
    Str why;
} XvfbBackend;

#define XB(self) ((XvfbBackend *)(self))

static size_t xb_find(XvfbBackend *b, int pid) {
    for (size_t k = 0; k < b->sessions.len; k++)
        if (b->sessions.items[k].pid == pid) return k;
    return SIZE_MAX;
}

static void xb_destroy(GuiEmbedBackend *self) {
    XvfbBackend *b = XB(self);
    str_free(&b->why);
    for (size_t k = 0; k < b->sessions.len; k++) session_unref(b->sessions.items[k].s);
    array_free(&b->sessions);
    session_unref(b->pending);
    str_free(&b->xvfb);
    free(b);
}

static void xb_name(GuiEmbedBackend *self, Str *out) {
    (void)self;
    str_append_cstr(out, "xvfb");
}

static bool xb_usable(GuiEmbedBackend *self, Str *why) {
    (void)self;
    (void)why;
    return true;
}

static void xb_child_env(GuiEmbedBackend *self, StrList *env) {
    XvfbBackend *b = XB(self);
    Str why = STR_INIT;
    session_unref(b->pending);
    b->pending = start_server(&b->xvfb, &why);
    if (!b->pending) {
        str_free(&b->why);
        b->why = why;
        return;
    }
    str_free(&why);
    // A program with a choice (GTK, Qt, SDL) is told to draw on X11.
    Str display = str_from(SV_LIT(":"));
    str_append(&display, str_view(&b->pending->number));
    strlist_push_cstr(env, "DISPLAY");
    strlist_push(env, str_view(&display));
    str_free(&display);
    static const char *const kHints[] = {"GDK_BACKEND", "x11", "QT_QPA_PLATFORM", "xcb", "SDL_VIDEODRIVER", "x11"};
    for (size_t k = 0; k < sizeof kHints / sizeof kHints[0]; k++) strlist_push_cstr(env, kHints[k]);
}

static void xb_child_started(GuiEmbedBackend *self, int pid) {
    XvfbBackend *b = XB(self);
    if (b->pending) {
        const size_t at = xb_find(b, pid);
        if (at != SIZE_MAX) {
            session_unref(b->sessions.items[at].s);
            b->sessions.items[at].s = b->pending;
        } else {
            const PidSession ps = {pid, b->pending};
            array_push(&b->sessions, ps);
        }
    }
    b->pending = NULL;
}

static void xb_child_ended(GuiEmbedBackend *self, int pid) {
    XvfbBackend *b = XB(self);
    const size_t at = xb_find(b, pid);
    if (at == SIZE_MAX) return;
    Session *s = b->sessions.items[at].s;
    array_remove(&b->sessions, at);
    session_unref(s);
}

static void xb_why_no_window(GuiEmbedBackend *self, Str *out) { str_append(out, str_view(&XB(self)->why)); }

static void xb_note_existing_windows(GuiEmbedBackend *self) { (void)self; }

static GuiEmbedWindow *xb_adopt(GuiEmbedBackend *self, const int *pids, size_t n_pids, bool allow_unowned) {
    (void)allow_unowned;  // (everything on its server is the program's)
    XvfbBackend *b = XB(self);
    if (n_pids == 0) return NULL;
    const size_t at = xb_find(b, pids[0]);
    if (at == SIZE_MAX || b->sessions.items[at].s->dead) return NULL;
    Session *s = b->sessions.items[at].s;
    session_drain(s);
    const Xlib *x = X();
    // Its largest ordinary top-level window that is no dialog.
    Window root = 0, parent = 0, *kids = NULL, best = 0;
    unsigned n = 0;
    long best_area = 0;
    if (x->XQueryTree(s->dpy, s->root, &root, &parent, &kids, &n) && kids) {
        for (unsigned k = 0; k < n; ++k) {
            XWindowAttributes a;
            if (!x->XGetWindowAttributes(s->dpy, kids[k], &a) || a.map_state != IsViewable || a.override_redirect ||
                a.class != InputOutput || a.width < 2 || a.height < 2)
                continue;
            Window owner = 0;
            if (x->XGetTransientForHint(s->dpy, kids[k], &owner) && owner) continue;
            const long area = (long)a.width * a.height;
            if (area > best_area) {
                best_area = area;
                best = kids[k];
            }
        }
        x->XFree(kids);
    }
    if (!best) return NULL;
    XvfbWindow *w = (XvfbWindow *)xcalloc(1, sizeof *w);
    w->base.ops = &kXvfbWindowOps;
    w->s = s;
    s->refs++;
    w->win = best;
    return &w->base;
}

static void xb_pump(GuiEmbedBackend *self) {
    XvfbBackend *b = XB(self);
    // (Shown or not: what the servers say is read every frame.)
    for (size_t k = 0; k < b->sessions.len; k++) session_drain(b->sessions.items[k].s);
    size_t out = 0;
    for (size_t k = 0; k < g_stopped.len; k++)
        if (waitpid(g_stopped.items[k], NULL, WNOHANG) == 0) g_stopped.items[out++] = g_stopped.items[k];
    g_stopped.len = out;
}

static void xb_flush(GuiEmbedBackend *self) { (void)self; }

static const GuiEmbedBackendOps kXvfbBackendOps = {
    .destroy = xb_destroy,
    .name = xb_name,
    .usable = xb_usable,
    .child_env = xb_child_env,
    .child_started = xb_child_started,
    .child_ended = xb_child_ended,
    .why_no_window = xb_why_no_window,
    .note_existing_windows = xb_note_existing_windows,
    .adopt = xb_adopt,
    .pump = xb_pump,
    .flush = xb_flush,
};

GuiEmbedBackend *gui_embed_create_xvfb_backend(Str *why) {
    const Xlib *x = X();
    if (!x->ok) {
        if (why) str_set(why, sv_from_cstr(x->why));
        return NULL;
    }
    Str xvfb = STR_INIT;
    find_xvfb(&xvfb);
    if (xvfb.len == 0) {
        if (why) str_set(why, SV_LIT("there is no Xvfb (on macOS it comes with XQuartz, https://www.xquartz.org)"));
        str_free(&xvfb);
        return NULL;
    }
    XvfbBackend *b = (XvfbBackend *)xcalloc(1, sizeof *b);
    b->base.ops = &kXvfbBackendOps;
    b->xvfb = xvfb;
    return &b->base;
}

#else

// (ISO C wants something in every translation unit.)
typedef int GuiEmbedXvfbUnused;

#endif  // MEP_GUI_EMBED_XVFB
