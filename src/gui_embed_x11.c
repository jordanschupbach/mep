// The X11 implementor of gui_embed.h: another program's top-level window,
// reparented into mep's own X window.
//
// How a window is taken in (x11_adopt):
//   1. Found: among the screen's client windows (the ones a window manager
//      manages; with no window manager, root's own mapped children), the
//      one whose _NET_WM_PID is the program or one of its children --
//      the largest, if it has several, and never a transient dialog.
//   2. Withdrawn (XWithdrawWindow), so a window manager lets go of it and
//      takes its frame away, and made override-redirect so it never takes
//      it again (a program may map its window again on its own).
//   3. Reparented into a *container*: a plain child window of mep's that
//      this backend owns and sizes to the part of the block on screen, so
//      the program is clipped at the pane's edges instead of drawing over
//      the tab bar and status line.
//   4. Covered by a *shield*: an InputOnly window over the container.
//      Clicks and keys over it fall through to mep's own window (an
//      InputOnly window of ours selects nothing, so events propagate to
//      mep's), which is what keeps the document usable with the mouse
//      resting over the program. focus(true) takes the shield away and
//      gives the program the X input focus; a passive grab of Ctrl-\ on
//      the container is how the keyboard comes back (it is the one key
//      mep still sees while the program has focus). A pointer-through
//      window (set_pointer_through: a web page) has no shield: the pointer
//      reaches it directly, and it takes the keyboard when clicked.
//
// Everything goes through this backend's *own* connection to the X server
// (not the gfx backend's): a program's window can vanish between any two
// requests, and Xlib's default reaction to the BadWindow that follows is
// to exit the process. Errors on this connection are trapped and ignored;
// errors on any other are passed to whatever handler was there before.

#include "gui_embed.h"

#if defined(MEP_GUI_EMBED_X11)

#include <stdlib.h>
#include <string.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/thread.h"
#include "gfx/native_window_handle.h"

// Xlib's error handler is process-wide: this connection's errors are
// swallowed, every other connection's go to the handler found first.
static Display *g_trap_display = NULL;
static XErrorHandler g_prev_handler = NULL;
static int g_last_error = 0;

static int trap_errors(Display *d, XErrorEvent *e) {
    if (d == g_trap_display) {
        g_last_error = e->error_code;
        return 0;
    }
    return g_prev_handler ? g_prev_handler(d, e) : 0;
}

typedef struct X11Window X11Window;

typedef ARRAY(Window) WindowList;

// An X window of ours or the program's, and which adopted window it is.
typedef struct WindowOwner {
    Window w;
    X11Window *win;
} WindowOwner;
typedef ARRAY(WindowOwner) WindowOwners;

typedef struct X11Backend {
    GuiEmbedBackend base;
    Display *dpy;
    Window parent, root, own_top;
    Str display_name;
    Atom wm_state, net_wm_pid, net_wm_name, utf8, wm_protocols, wm_delete;
    Atom net_client_list;
    WindowList known;
    WindowOwners windows;  // the adopted window and its container -> which
} X11Backend;

struct X11Window {
    GuiEmbedWindow base;
    X11Backend *be;
    Window win, container, shield;
    GuiEmbedRect container_rect, inner_rect;
    bool shown, shield_up, focused, grabbed, pointer_through;
    bool dead, geometry_ok, release_requested;
    int retakes;
};

#define BE(self) ((X11Backend *)(self))
#define WIN(self) ((X11Window *)(self))

static bool window_list_has(const WindowList *l, Window w) {
    for (size_t k = 0; k < l->len; k++)
        if (l->items[k] == w) return true;
    return false;
}

static void be_register(X11Backend *be, Window w, X11Window *win) {
    for (size_t k = 0; k < be->windows.len; k++)
        if (be->windows.items[k].w == w) {
            be->windows.items[k].win = win;
            return;
        }
    const WindowOwner o = {w, win};
    array_push(&be->windows, o);
}

static void be_unregister(X11Backend *be, X11Window *win) {
    size_t out = 0;
    for (size_t k = 0; k < be->windows.len; k++)
        if (be->windows.items[k].win != win) be->windows.items[out++] = be->windows.items[k];
    be->windows.len = out;
}

static X11Window *be_owner(X11Backend *be, Window w) {
    for (size_t k = 0; k < be->windows.len; k++)
        if (be->windows.items[k].w == w) return be->windows.items[k].win;
    return NULL;
}

static bool be_is_inside(X11Backend *be, Window w, Window ancestor) {
    for (int depth = 0; w != 0 && depth < 32; ++depth) {
        if (w == ancestor) return true;
        Window root = 0, parent = 0, *kids = NULL;
        unsigned int n = 0;
        if (!XQueryTree(be->dpy, w, &root, &parent, &kids, &n)) return false;
        if (kids) XFree(kids);
        if (parent == root) return false;
        w = parent;
    }
    return false;
}

static bool be_has_property(X11Backend *be, Window w, Atom prop) {
    Atom type = 0;
    int format = 0;
    unsigned long n = 0, after = 0;
    unsigned char *data = NULL;
    const int ok = XGetWindowProperty(be->dpy, w, prop, 0, 0, False, AnyPropertyType, &type, &format, &n, &after, &data);
    if (data) XFree(data);
    return ok == Success && type != 0;
}

static int be_pid_of(X11Backend *be, Window w) {
    Atom type = 0;
    int format = 0;
    unsigned long n = 0, after = 0;
    unsigned char *data = NULL;
    int pid = -1;
    if (XGetWindowProperty(be->dpy, w, be->net_wm_pid, 0, 1, False, XA_CARDINAL, &type, &format, &n, &after, &data) == Success &&
        data && format == 32 && n == 1)
        pid = (int)*(unsigned long *)(void *)data;
    if (data) XFree(data);
    return pid;
}

static Window be_top_level_of(X11Backend *be, Window w) {
    for (int depth = 0; w != 0 && depth < 32; ++depth) {
        Window root = 0, parent = 0, *kids = NULL;
        unsigned int n = 0;
        if (!XQueryTree(be->dpy, w, &root, &parent, &kids, &n)) return w;
        if (kids) XFree(kids);
        if (parent == root || parent == 0) return w;
        w = parent;
    }
    return w;
}

// The client window inside a top-level: the one with WM_STATE (set by
// a window manager on each window it manages), else the top-level
// itself.
static Window be_client_in(X11Backend *be, Window top, int depth) {
    if (be_has_property(be, top, be->wm_state)) return top;
    if (depth < 3) {
        Window root = 0, parent = 0, *kids = NULL;
        unsigned int n = 0;
        if (XQueryTree(be->dpy, top, &root, &parent, &kids, &n) && kids) {
            Window found = 0;
            for (unsigned int k = n; k-- > 0 && !found;) found = be_client_in(be, kids[k], depth + 1);
            XFree(kids);
            if (found) return found;
        }
    }
    // No WM_STATE anywhere below: no window manager framed it, so the
    // top-level is the client itself (even one that sets no
    // properties at all -- a bare Xlib window).
    return depth == 0 ? top : 0;
}

// Every viewable, ordinary client window on the screen, top of the
// stack first, into `out` (empty on entry).
static void be_client_windows(X11Backend *be, WindowList *out) {
    // The window manager's own list of the windows it manages
    // (_NET_CLIENT_LIST): the frames it puts them in may be
    // override-redirect themselves (awesome's are), which the walk
    // below has to skip, so without this no program's window was ever
    // found under such a window manager.
    {
        Atom type = 0;
        int format = 0;
        unsigned long n = 0, after = 0;
        unsigned char *data = NULL;
        if (XGetWindowProperty(be->dpy, be->root, be->net_client_list, 0, 4096, False, XA_WINDOW, &type, &format, &n, &after,
                               &data) == Success &&
            data && format == 32) {
            const unsigned long *wins = (const unsigned long *)(const void *)data;
            for (unsigned long k = 0; k < n; ++k) {
                const Window w = (Window)wins[k];
                if (w == be->parent || w == be->own_top) continue;
                XWindowAttributes a;
                if (XGetWindowAttributes(be->dpy, w, &a) && a.map_state == IsViewable) array_push(out, w);
            }
        }
        if (data) XFree(data);
    }
    // With no window manager (or one that keeps no such list): root's
    // own mapped children, and the client inside each frame.
    Window root = 0, parent = 0, *kids = NULL;
    unsigned int n = 0;
    if (!XQueryTree(be->dpy, be->root, &root, &parent, &kids, &n) || !kids) return;
    for (unsigned int k = n; k-- > 0;) {
        const Window top = kids[k];
        if (top == be->own_top) continue;
        XWindowAttributes a;
        if (!XGetWindowAttributes(be->dpy, top, &a) || a.override_redirect || a.map_state != IsViewable || a.class == InputOnly)
            continue;
        const Window client = be_client_in(be, top, 0);
        if (client && client != be->parent && !window_list_has(out, client)) array_push(out, client);
    }
    XFree(kids);
}

// --- One adopted window ----------------------------------------------------------

// The window's parent now, 0 if it is gone.
static Window win_parent_of(X11Window *x, Window w) {
    Window root = 0, parent = 0, *kids = NULL;
    unsigned int n = 0;
    if (!XQueryTree(x->be->dpy, w, &root, &parent, &kids, &n)) return 0;
    if (kids) XFree(kids);
    return parent;
}

static void win_set_override_redirect(X11Window *x, bool on) {
    XSetWindowAttributes a;
    memset(&a, 0, sizeof a);
    a.override_redirect = on ? True : False;
    XChangeWindowAttributes(x->be->dpy, x->win, CWOverrideRedirect, &a);
}

// Ctrl-\ (with or without Caps Lock / Num Lock) while the program has
// the keyboard: reported to this backend's connection, on the container.
static void win_grab(X11Window *x, bool on) {
    Display *d = x->be->dpy;
    const KeyCode kc = XKeysymToKeycode(d, XK_backslash);
    if (kc == 0) return;
    const unsigned int locks[] = {0, LockMask, Mod2Mask, LockMask | Mod2Mask};
    for (size_t k = 0; k < sizeof locks / sizeof locks[0]; k++) {
        if (on) XGrabKey(d, kc, ControlMask | locks[k], x->container, False, GrabModeAsync, GrabModeAsync);
        else XUngrabKey(d, kc, ControlMask | locks[k], x->container);
    }
    x->grabbed = on;
}

// A ReparentNotify for the window. Only where it is *now* counts (the
// event may be stale): in the container, fine; back at the root --
// a window manager finishing the withdraw after we had already taken
// it -- taken in again; anywhere else, someone else has it.
static void win_reparented(X11Window *x) {
    if (x->dead) return;
    const Window now = win_parent_of(x, x->win);
    if (now == x->container) return;
    // Back on the root (a window manager letting go late), or into a
    // window manager's frame (it took the window again before it was
    // ours): taken back in.
    if (now != 0 && x->retakes < 5) {
        ++x->retakes;
        Display *d = x->be->dpy;
        win_set_override_redirect(x, true);
        XReparentWindow(d, x->win, x->container, x->inner_rect.x, x->inner_rect.y);
        XMapWindow(d, x->win);
        x->geometry_ok = false;
        return;
    }
    x->dead = true;
}

static void win_destroy(GuiEmbedWindow *self) {
    X11Window *x = WIN(self);
    Display *d = x->be->dpy;
    be_unregister(x->be, x);
    if (x->grabbed) win_grab(x, false);
    // Never destroyed along with the container: a window still in it
    // is handed back to the screen (its program is being stopped, or
    // has already lost it).
    if (win_parent_of(x, x->win) == x->container) {
        XUnmapWindow(d, x->win);
        win_set_override_redirect(x, false);  // a window manager's again
        XReparentWindow(d, x->win, x->be->root, 0, 0);
    }
    if (x->focused && !x->dead) XSetInputFocus(d, x->be->parent, RevertToParent, CurrentTime);
    XDestroyWindow(d, x->shield);
    XDestroyWindow(d, x->container);
    XSync(d, False);
    free(x);
}

static bool win_alive(GuiEmbedWindow *self) { return !WIN(self)->dead; }

static void win_hide(GuiEmbedWindow *self) {
    X11Window *x = WIN(self);
    if (!x->shown) return;
    Display *d = x->be->dpy;
    XUnmapWindow(d, x->shield);
    XUnmapWindow(d, x->container);
    x->shown = x->shield_up = false;
}

static int imax(int a, int b) { return a > b ? a : b; }
static int imin(int a, int b) { return a < b ? a : b; }

static void win_place(GuiEmbedWindow *self, GuiEmbedRect full, GuiEmbedRect clip) {
    X11Window *x = WIN(self);
    if (x->dead) return;
    // The part of the window on screen: the container's geometry.
    GuiEmbedRect c;
    c.x = imax(full.x, clip.x);
    c.y = imax(full.y, clip.y);
    c.w = imin(full.x + full.w, clip.x + clip.w) - c.x;
    c.h = imin(full.y + full.h, clip.y + clip.h) - c.y;
    if (gui_embed_rect_empty(c)) {
        win_hide(self);
        return;
    }
    Display *d = x->be->dpy;
    if (!gui_embed_rect_eq(c, x->container_rect)) {
        XMoveResizeWindow(d, x->container, c.x, c.y, (unsigned)c.w, (unsigned)c.h);
        XMoveResizeWindow(d, x->shield, c.x, c.y, (unsigned)c.w, (unsigned)c.h);
        x->container_rect = c;
    }
    const GuiEmbedRect inner = {full.x - c.x, full.y - c.y, full.w, full.h};
    if (!gui_embed_rect_eq(inner, x->inner_rect) || !x->geometry_ok) {
        XMoveResizeWindow(d, x->win, inner.x, inner.y, (unsigned)full.w, (unsigned)full.h);
        x->inner_rect = inner;
        x->geometry_ok = true;
    }
    if (!x->shown) {
        XMapWindow(d, x->container);
        x->shown = true;
    }
    const bool shield = !x->focused && !x->pointer_through;
    if (shield != x->shield_up) {
        if (shield) {
            XMapRaised(d, x->shield);
        } else {
            XUnmapWindow(d, x->shield);
        }
        x->shield_up = shield;
    }
}

static void win_focus(GuiEmbedWindow *self, bool on) {
    X11Window *x = WIN(self);
    if (x->dead) return;
    Display *d = x->be->dpy;
    x->focused = on;
    if (on) {
        if (x->shield_up) {
            XUnmapWindow(d, x->shield);
            x->shield_up = false;
        }
        XSetInputFocus(d, x->win, RevertToParent, CurrentTime);
        win_grab(x, true);
    } else {
        win_grab(x, false);
        if (x->shown && !x->shield_up && !x->pointer_through) {
            XMapRaised(d, x->shield);
            x->shield_up = true;
        }
        // Back to mep -- unless the user has already put the focus
        // somewhere else entirely.
        Window f = 0;
        int revert = 0;
        XGetInputFocus(d, &f, &revert);
        if (f == x->win || f == x->container || be_is_inside(x->be, f, x->win))
            XSetInputFocus(d, x->be->parent, RevertToParent, CurrentTime);
    }
    XFlush(d);
}

static void win_set_pointer_through(GuiEmbedWindow *self, bool on) {
    X11Window *x = WIN(self);
    x->pointer_through = on;
    if (x->dead || !x->shown) return;
    Display *d = x->be->dpy;
    const bool shield = !x->focused && !x->pointer_through;
    if (shield != x->shield_up) {
        if (shield) XMapRaised(d, x->shield);
        else XUnmapWindow(d, x->shield);
        x->shield_up = shield;
        XFlush(d);
    }
}

static bool win_has_focus(GuiEmbedWindow *self) {
    X11Window *x = WIN(self);
    if (x->dead) return false;
    Window f = 0;
    int revert = 0;
    XGetInputFocus(x->be->dpy, &f, &revert);
    return f == x->win || be_is_inside(x->be, f, x->win);
}

static bool win_take_release_request(GuiEmbedWindow *self) {
    X11Window *x = WIN(self);
    const bool r = x->release_requested;
    x->release_requested = false;
    return r;
}

static bool win_request_close(GuiEmbedWindow *self) {
    X11Window *x = WIN(self);
    if (x->dead) return false;
    Display *d = x->be->dpy;
    Atom *protocols = NULL;
    int n = 0;
    bool takes_delete = false;
    if (XGetWMProtocols(d, x->win, &protocols, &n)) {
        for (int k = 0; k < n; ++k) takes_delete = takes_delete || protocols[k] == x->be->wm_delete;
        XFree(protocols);
    }
    if (!takes_delete) return false;
    XEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.xclient.type = ClientMessage;
    ev.xclient.window = x->win;
    ev.xclient.message_type = x->be->wm_protocols;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = (long)x->be->wm_delete;
    ev.xclient.data.l[1] = CurrentTime;
    XSendEvent(d, x->win, False, NoEventMask, &ev);
    XFlush(d);
    return true;
}

static int shift_of(unsigned long m) {
    int sh = 0;
    while (m && !(m & 1)) {
        m >>= 1;
        ++sh;
    }
    return sh;
}

// `v` already shifted down; `m` the shifted mask.
static unsigned char scale(unsigned long v, unsigned long m) {
    if (!m) return 0;
    return (unsigned char)((v * 255) / m);
}

static void win_capture(GuiEmbedWindow *self, GuiEmbedSnapshot *s) {
    X11Window *x = WIN(self);
    if (x->dead || !x->shown) return;
    Display *d = x->be->dpy;
    XWindowAttributes a;
    if (!XGetWindowAttributes(d, x->win, &a) || a.map_state != IsViewable || a.width <= 0 || a.height <= 0) return;
    // Only the part inside the container is on screen (the rest has no
    // defined pixels): in the window's own coordinates.
    const int vx = imax(0, -x->inner_rect.x), vy = imax(0, -x->inner_rect.y);
    const int vw = imin(a.width, x->container_rect.w - x->inner_rect.x) - vx;
    const int vh = imin(a.height, x->container_rect.h - x->inner_rect.y) - vy;
    if (vw <= 0 || vh <= 0) return;
    s->clipped = vw < a.width || vh < a.height;
    a.width = vw;
    a.height = vh;
    g_last_error = 0;
    XImage *img = XGetImage(d, x->win, vx, vy, (unsigned)vw, (unsigned)vh, AllPlanes, ZPixmap);
    XSync(d, False);
    if (!img || g_last_error != 0) {
        if (img) XDestroyImage(img);
        return;
    }
    s->width = a.width;
    s->height = a.height;
    s->rgba_len = (size_t)a.width * (size_t)a.height * 4;
    s->rgba = (unsigned char *)xcalloc(s->rgba_len, 1);
    const unsigned long rm = img->red_mask, gm = img->green_mask, bm = img->blue_mask;
    const int rs = shift_of(rm), gs = shift_of(gm), bs = shift_of(bm);
    const bool fast = img->bits_per_pixel == 32 && rm == 0xff0000 && gm == 0xff00 && bm == 0xff && img->byte_order == LSBFirst;
    for (int y = 0; y < a.height; ++y) {
        unsigned char *out = s->rgba + (size_t)y * (size_t)a.width * 4;
        if (fast) {
            const unsigned char *row = (const unsigned char *)img->data + (size_t)y * (size_t)img->bytes_per_line;
            for (int px = 0; px < a.width; ++px) {
                out[px * 4 + 0] = row[px * 4 + 2];
                out[px * 4 + 1] = row[px * 4 + 1];
                out[px * 4 + 2] = row[px * 4 + 0];
                out[px * 4 + 3] = 255;
            }
            continue;
        }
        for (int px = 0; px < a.width; ++px) {
            const unsigned long p = XGetPixel(img, px, y);
            out[px * 4 + 0] = scale((p & rm) >> rs, rm >> rs);
            out[px * 4 + 1] = scale((p & gm) >> gs, gm >> gs);
            out[px * 4 + 2] = scale((p & bm) >> bs, bm >> bs);
            out[px * 4 + 3] = 255;
        }
    }
    XDestroyImage(img);
}

static void win_title(GuiEmbedWindow *self, Str *out) {
    X11Window *x = WIN(self);
    if (x->dead) return;
    Display *d = x->be->dpy;
    Atom type = 0;
    int format = 0;
    unsigned long n = 0, after = 0;
    unsigned char *data = NULL;
    Str title = STR_INIT;
    if (XGetWindowProperty(d, x->win, x->be->net_wm_name, 0, 256, False, x->be->utf8, &type, &format, &n, &after, &data) == Success &&
        data && format == 8)
        str_append_n(&title, (const char *)data, n);
    if (data) XFree(data);
    if (title.len == 0) {
        char *name = NULL;
        if (XFetchName(d, x->win, &name) && name) {
            str_append_cstr(&title, name);
            XFree(name);
        }
    }
    str_append(out, str_view(&title));
    str_free(&title);
}

static const GuiEmbedWindowOps kX11WindowOps = {
    .destroy = win_destroy,
    .alive = win_alive,
    .place = win_place,
    .hide = win_hide,
    .focus = win_focus,
    .set_pointer_through = win_set_pointer_through,
    .has_focus = win_has_focus,
    .take_release_request = win_take_release_request,
    .request_close = win_request_close,
    .capture = win_capture,
    .title = win_title,
};

static GuiEmbedWindow *win_new(X11Backend *be, Window win) {
    X11Window *x = (X11Window *)xcalloc(1, sizeof *x);
    x->base.ops = &kX11WindowOps;
    x->be = be;
    x->win = win;
    Display *d = be->dpy;
    XSetWindowAttributes sa;
    memset(&sa, 0, sizeof sa);
    sa.background_pixel = BlackPixel(d, DefaultScreen(d));
    sa.event_mask = KeyPressMask;  // the Ctrl-\ grab reports here
    x->container = XCreateWindow(d, be->parent, 0, 0, 1, 1, 0, CopyFromParent, InputOutput, CopyFromParent,
                                 CWBackPixel | CWEventMask, &sa);
    XSetWindowAttributes ia;
    memset(&ia, 0, sizeof ia);
    x->shield = XCreateWindow(d, be->parent, 0, 0, 1, 1, 0, 0, InputOnly, CopyFromParent, 0, &ia);
    // Its own structure events: destroyed (the program closed it or
    // exited), resized or moved by the program itself.
    XSelectInput(d, x->win, StructureNotifyMask | PropertyChangeMask);
    be_register(be, x->win, x);
    be_register(be, x->container, x);
    // Let go by any window manager, then taken in.
    XWithdrawWindow(d, x->win, DefaultScreen(d));
    XSync(d, False);
    // (A window manager takes its frame away asynchronously; a late
    // one is handled by win_reparented.)
    for (int k = 0; k < 100 && win_parent_of(x, x->win) != be->root && win_parent_of(x, x->win) != 0; ++k) thread_sleep_ms(5);
    // Out of the window manager's hands for good: some programs map
    // their window again when someone else unmaps it (Chromium does),
    // and a window manager seeing that from a window still on the root
    // frames it again (awesome does) -- an override-redirect window it
    // never manages.
    win_set_override_redirect(x, true);
    XReparentWindow(d, x->win, x->container, 0, 0);
    XMapWindow(d, x->win);
    XSync(d, False);
    return &x->base;
}

// --- The backend -------------------------------------------------------------------

static void x11_destroy(GuiEmbedBackend *self) {
    X11Backend *be = BE(self);
    XSync(be->dpy, False);
    XCloseDisplay(be->dpy);
    if (g_trap_display == be->dpy) g_trap_display = NULL;
    str_free(&be->display_name);
    array_free(&be->known);
    array_free(&be->windows);
    free(be);
}

static void x11_name(GuiEmbedBackend *self, Str *out) {
    (void)self;
    str_append_cstr(out, "x11");
}

static bool x11_usable(GuiEmbedBackend *self, Str *why) {
    (void)self;
    (void)why;
    return true;
}

static void x11_child_env(GuiEmbedBackend *self, StrList *env) {
    // The program's window has to be an X window: toolkits that would
    // pick Wayland when it is there are told not to.
    strlist_push_cstr(env, "DISPLAY");
    strlist_push(env, str_view(&BE(self)->display_name));
    static const char *const kHints[] = {"GDK_BACKEND",        "x11", "QT_QPA_PLATFORM",
                                         "xcb",                "SDL_VIDEODRIVER", "x11",
                                         "MOZ_ENABLE_WAYLAND", "0",   "ELECTRON_OZONE_PLATFORM_HINT",
                                         "x11",                "WINIT_UNIX_BACKEND", "x11"};
    for (size_t k = 0; k < sizeof kHints / sizeof kHints[0]; k++) strlist_push_cstr(env, kHints[k]);
}

static void x11_note_existing_windows(GuiEmbedBackend *self) {
    X11Backend *be = BE(self);
    array_clear(&be->known);
    WindowList all = ARRAY_INIT;
    be_client_windows(be, &all);
    for (size_t k = 0; k < all.len; k++)
        if (!window_list_has(&be->known, all.items[k])) array_push(&be->known, all.items[k]);
    array_free(&all);
}

static bool pid_in(const int *pids, size_t n, int pid) {
    for (size_t k = 0; k < n; k++)
        if (pids[k] == pid) return true;
    return false;
}

// Whether `w` is a main window (no dialog) bigger than the best so far.
static bool bigger_main_window(X11Backend *be, Window w, long *best_area) {
    Window transient_for = 0;
    if (XGetTransientForHint(be->dpy, w, &transient_for) && transient_for != 0) return false;  // a dialog, not its main window
    XWindowAttributes a;
    if (!XGetWindowAttributes(be->dpy, w, &a) || a.width <= 1 || a.height <= 1) return false;
    const long area = (long)a.width * a.height;
    if (area <= *best_area) return false;
    *best_area = area;
    return true;
}

static GuiEmbedWindow *x11_adopt(GuiEmbedBackend *self, const int *pids, size_t n_pids, bool allow_unowned) {
    X11Backend *be = BE(self);
    Window best = 0;
    long best_area = -1;
    WindowList all = ARRAY_INIT;
    be_client_windows(be, &all);
    for (size_t k = 0; k < all.len; k++) {
        const Window w = all.items[k];
        const int pid = be_pid_of(be, w);
        const bool mine = pid > 0 ? pid_in(pids, n_pids, pid) : allow_unowned && !window_list_has(&be->known, w);
        if (!mine) continue;
        if (bigger_main_window(be, w, &best_area)) best = w;
    }
    array_free(&all);
    if (!best) return NULL;
    return win_new(be, best);
}

// (Reparenting and unmapping act on the one window, so a handed-off
// window is held exactly like a program's own.)
static GuiEmbedWindow *x11_adopt_handoff(GuiEmbedBackend *self, const StrList *executables, const int *own_pids,
                                         size_t n_own_pids) {
    X11Backend *be = BE(self);
    if (executables->len == 0) return NULL;
    Window best = 0;
    long best_area = -1;
    // pid -> runs one of `executables`
    typedef struct RunsIt {
        int pid;
        bool runs;
    } RunsIt;
    ARRAY(RunsIt) runs_it = ARRAY_INIT;
    WindowList all = ARRAY_INIT;
    be_client_windows(be, &all);
    Str exe = STR_INIT;
    for (size_t k = 0; k < all.len; k++) {
        const Window w = all.items[k];
        if (window_list_has(&be->known, w)) continue;
        const int pid = be_pid_of(be, w);
        if (pid <= 0 || pid_in(own_pids, n_own_pids, pid)) continue;
        size_t i = 0;
        while (i < runs_it.len && runs_it.items[i].pid != pid) ++i;
        if (i == runs_it.len) {
            gui_embed_process_executable(pid, &exe);
            bool runs = false;
            for (size_t e = 0; e < executables->len && !runs; e++) runs = sv_eq(str_view(&executables->items[e]), str_view(&exe));
            const RunsIt r = {pid, runs};
            array_push(&runs_it, r);
        }
        if (!runs_it.items[i].runs) continue;
        if (bigger_main_window(be, w, &best_area)) best = w;
    }
    str_free(&exe);
    array_free(&all);
    array_free(&runs_it);
    if (!best) return NULL;
    return win_new(be, best);
}

static void x11_pump(GuiEmbedBackend *self) {
    X11Backend *be = BE(self);
    while (XPending(be->dpy) > 0) {
        XEvent ev;
        XNextEvent(be->dpy, &ev);
        X11Window *w = be_owner(be, ev.xany.window);
        if (!w) continue;
        switch (ev.type) {
            case DestroyNotify:
                if (ev.xdestroywindow.window == w->win) w->dead = true;
                break;
            case ConfigureNotify:
                // The program moved or resized itself: put it back next frame.
                if (ev.xconfigure.window == w->win) w->geometry_ok = false;
                break;
            case ReparentNotify:
                if (ev.xreparent.window == w->win) win_reparented(w);
                break;
            case KeyPress: w->release_requested = true; break;
            default: break;
        }
    }
}

static void x11_flush(GuiEmbedBackend *self) { XFlush(BE(self)->dpy); }

static const GuiEmbedBackendOps kX11BackendOps = {
    .destroy = x11_destroy,
    .name = x11_name,
    .usable = x11_usable,
    .child_env = x11_child_env,
    .note_existing_windows = x11_note_existing_windows,
    .adopt = x11_adopt,
    .adopt_handoff = x11_adopt_handoff,
    .pump = x11_pump,
    .flush = x11_flush,
};

GuiEmbedBackend *gui_embed_create_x11_backend(void *native_window_handle, Str *why) {
    const GfxNativeWindowHandle *handle = (const GfxNativeWindowHandle *)native_window_handle;
    if (!handle || !handle->display || !handle->window) {
        if (why) str_set(why, SV_LIT("mep's window is not an X11 window"));
        return NULL;
    }
    const char *name = DisplayString((Display *)handle->display);
    Display *dpy = XOpenDisplay(name);
    if (!dpy) {
        if (why) {
            str_set(why, SV_LIT("cannot connect to the X server "));
            str_append_cstr(why, name ? name : "");
        }
        return NULL;
    }
    X11Backend *be = (X11Backend *)xcalloc(1, sizeof *be);
    be->base.ops = &kX11BackendOps;
    be->dpy = dpy;
    be->parent = (Window)handle->window;
    be->root = DefaultRootWindow(dpy);
    be->display_name = str_from_cstr(name ? name : "");
    be->wm_state = XInternAtom(dpy, "WM_STATE", False);
    be->net_wm_pid = XInternAtom(dpy, "_NET_WM_PID", False);
    be->net_client_list = XInternAtom(dpy, "_NET_CLIENT_LIST", False);
    be->net_wm_name = XInternAtom(dpy, "_NET_WM_NAME", False);
    be->utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    be->wm_protocols = XInternAtom(dpy, "WM_PROTOCOLS", False);
    be->wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    g_trap_display = dpy;
    g_prev_handler = XSetErrorHandler(trap_errors);
    if (g_prev_handler == trap_errors) g_prev_handler = NULL;
    // mep's own top-level (its window manager frame, if any): never a candidate.
    be->own_top = be_top_level_of(be, be->parent);
    return &be->base;
}

#else

// (ISO C wants something in every translation unit.)
typedef int GuiEmbedX11Unused;

#endif  // MEP_GUI_EMBED_X11
