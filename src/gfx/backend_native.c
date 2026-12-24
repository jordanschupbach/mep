// The native X11 backend's window, input and context layer: a hand-written
// X11/GLX implementation of GfxPlatformBackend and GfxInputBackend (mep owns
// this dependency directly -- no GLFW, see GLFW_REMOVAL_PLAN.md), plus the
// GfxNativeContext the renderers draw through. The backend set that ties it
// to the renderers is backend_native_set.c.

#define _GNU_SOURCE 1  // setenv/unsetenv, select, dlopen under -std=c17

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/XKBlib.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>

// X11's headers #define a handful of short, common-word macros (None, Bool,
// True, False, Status, ...). Every intentional use of X11's `None`
// constant below uses the literal `0`/`0L` it expands to instead (XIDs,
// Atoms, and GLXContext are all integer/pointer types that accept a bare 0
// the same way), as the C++ version had to.
#undef None

#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"
#include "base/thread.h"
#include "gfx/backend_native_internal.h"
#include "gfx/gl_loader.h"
#include "gfx/native_window_handle.h"

// Deliberately NOT `#include <GL/glx.h>`: it unconditionally pulls in
// <GL/gl.h>, whose GL_* token #defines collide with gfx/gl_loader.h's own
// GL_* constants. The handful of GLX entry points/constants this file
// actually calls are hand-declared below instead, the same "no vendored
// system GL header" pattern gl_loader.h already established -- values
// cross-checked against the real GLX 1.4/GLX_ARB_create_context headers,
// not guessed.
typedef struct GLXContextOpaque *GLXContext;
typedef struct GLXFBConfigOpaque *GLXFBConfig;
typedef XID GLXDrawable;
typedef void (*GLXExtFuncPtr)(void);

// The GLX entry points, resolved with dlopen/dlsym at InitWindow rather
// than linked: a machine with no libGL at all still starts mep, which
// then draws on the CPU (the software renderer) instead.
static GLXFBConfig *(*glXChooseFBConfig)(Display *dpy, int screen, const int *attrib_list, int *nelements) = NULL;
static XVisualInfo *(*glXGetVisualFromFBConfig)(Display *dpy, GLXFBConfig config) = NULL;
static Bool (*glXMakeCurrent)(Display *dpy, GLXDrawable drawable, GLXContext ctx) = NULL;
static void (*glXSwapBuffers)(Display *dpy, GLXDrawable drawable) = NULL;
static void (*glXDestroyContext)(Display *dpy, GLXContext ctx) = NULL;
static GLXExtFuncPtr (*glXGetProcAddressARB)(const unsigned char *proc_name) = NULL;

// dlsym's void * into a function pointer variable (the conversion ISO C
// leaves to POSIX).
static bool sym(void *lib, void *fn_ptr_out, size_t size, const char *name) {
    void *p = dlsym(lib, name);
    memcpy(fn_ptr_out, &p, size);
    if (p == NULL) {
        fprintf(stderr, "gfx native: libGL has no %s\n", name);
        return false;
    }
    return true;
}

static bool load_glx(void) {
    static int loaded = -1;
    if (loaded >= 0) return loaded == 1;
    loaded = 0;
    // MEP_LIBGL_PATH (CMakeLists.txt): the libGL the build found, by
    // absolute path -- a Nix build's own runpath no longer lists it now
    // that it isn't linked. Then the usual sonames.
    const char *candidates[] = {
#ifdef MEP_LIBGL_PATH
        MEP_LIBGL_PATH,
#endif
        "libGL.so.1", "libGL.so", "libGLX.so.0"};
    void *lib = NULL;
    for (size_t i = 0; i < sizeof candidates / sizeof candidates[0]; i++) {
        lib = dlopen(candidates[i], RTLD_NOW | RTLD_GLOBAL);
        if (lib != NULL) break;
    }
    if (lib == NULL) {
        fprintf(stderr, "gfx native: no libGL (%s)\n", dlerror());
        return false;
    }
    bool ok = true;
    // Each sym() runs regardless (`&& ok` last), so every missing symbol is reported.
    ok = sym(lib, &glXChooseFBConfig, sizeof glXChooseFBConfig, "glXChooseFBConfig") && ok;
    ok = sym(lib, &glXGetVisualFromFBConfig, sizeof glXGetVisualFromFBConfig, "glXGetVisualFromFBConfig") && ok;
    ok = sym(lib, &glXMakeCurrent, sizeof glXMakeCurrent, "glXMakeCurrent") && ok;
    ok = sym(lib, &glXSwapBuffers, sizeof glXSwapBuffers, "glXSwapBuffers") && ok;
    ok = sym(lib, &glXDestroyContext, sizeof glXDestroyContext, "glXDestroyContext") && ok;
    ok = sym(lib, &glXGetProcAddressARB, sizeof glXGetProcAddressARB, "glXGetProcAddressARB") && ok;
    loaded = ok ? 1 : 0;
    return ok;
}

// GLX 1.3 FBConfig attribute names/values (glx.h).
enum {
    GLX_X_RENDERABLE = 0x8012,
    GLX_DRAWABLE_TYPE = 0x8010,
    GLX_WINDOW_BIT = 0x00000001,
    GLX_RENDER_TYPE = 0x8011,
    GLX_RGBA_BIT = 0x00000001,
    GLX_X_VISUAL_TYPE = 0x22,
    GLX_TRUE_COLOR = 0x8002,
    GLX_RED_SIZE = 8,
    GLX_GREEN_SIZE = 9,
    GLX_BLUE_SIZE = 10,
    GLX_ALPHA_SIZE = 11,
    GLX_DEPTH_SIZE = 12,
    GLX_DOUBLEBUFFER = 5,
    // GLX_ARB_create_context (glxext.h) -- used to request a GL 3.3 core
    // context via glXCreateContextAttribsARB, resolved at runtime through
    // glXGetProcAddressARB below rather than linked directly (an ARB
    // extension, not part of the guaranteed-exported GLX 1.x ABI).
    GLX_CONTEXT_MAJOR_VERSION_ARB = 0x2091,
    GLX_CONTEXT_MINOR_VERSION_ARB = 0x2092,
    GLX_CONTEXT_PROFILE_MASK_ARB = 0x9126,
    GLX_CONTEXT_CORE_PROFILE_BIT_ARB = 0x00000001,
};

// -- Key/button mapping (X11 KeySym-based) ---------------------------------
//
// GfxKey's A..Z and Zero..Nine runs are each contiguous in alphabetical/
// numeric order (see gfx/types.h's own comment on why), and so are X11's
// XK_a..XK_z / XK_0..XK_9 (which are literally the ASCII lowercase-letter
// and digit code points -- X11's own keysymdef.h says so) -- both ranges
// map by simple offset arithmetic instead of a 36-case switch.
//
// KeySyms here are always looked up at "group 0, level 0" (XLookupKeysym's
// index 0 / plain XKeycodeToKeysym-style unshifted lookup) -- the physical-
// key identity a US layout's unshifted key produces, matching what
// GLFW_KEY_* meant before this backend replaced GLFW: "the A key",
// independent of whether Shift is held, not "the character typed" (that's
// GetCharPressed()'s job, via Xutf8LookupString below).
//
// Only this one direction (X11 -> GfxKey) is needed: key/mouse state below
// is indexed directly by GfxKey's own ordinal (a small dense enum already),
// not by a backend-native code, so there's no reverse mapping to maintain.

static GfxKey unmap_key(KeySym sym) {
    if (sym >= XK_a && sym <= XK_z) return (GfxKey)((int)GFX_KEY_A + (int)(sym - XK_a));
    if (sym >= XK_0 && sym <= XK_9) return (GfxKey)((int)GFX_KEY_ZERO + (int)(sym - XK_0));
    switch (sym) {
        case XK_backslash: return GFX_KEY_BACKSLASH;
        case XK_BackSpace: return GFX_KEY_BACKSPACE;
        case XK_Delete: return GFX_KEY_DELETE;
        case XK_Down: return GFX_KEY_DOWN;
        case XK_End: return GFX_KEY_END;
        case XK_Return: return GFX_KEY_ENTER;
        case XK_equal: return GFX_KEY_EQUAL;
        case XK_Escape: return GFX_KEY_ESCAPE;
        case XK_Home: return GFX_KEY_HOME;
        case XK_Insert: return GFX_KEY_INSERT;
        case XK_KP_Enter: return GFX_KEY_KP_ENTER;
        case XK_Left: return GFX_KEY_LEFT;
        case XK_Alt_L: return GFX_KEY_LEFT_ALT;
        case XK_bracketleft: return GFX_KEY_LEFT_BRACKET;
        case XK_Control_L: return GFX_KEY_LEFT_CONTROL;
        case XK_Shift_L: return GFX_KEY_LEFT_SHIFT;
        case XK_Super_L: return GFX_KEY_LEFT_SUPER;
        case XK_minus: return GFX_KEY_MINUS;
        case XK_Page_Down: return GFX_KEY_PAGE_DOWN;
        case XK_Page_Up: return GFX_KEY_PAGE_UP;
        case XK_Right: return GFX_KEY_RIGHT;
        case XK_Alt_R: return GFX_KEY_RIGHT_ALT;
        case XK_bracketright: return GFX_KEY_RIGHT_BRACKET;
        case XK_Control_R: return GFX_KEY_RIGHT_CONTROL;
        case XK_Shift_R: return GFX_KEY_RIGHT_SHIFT;
        case XK_Super_R: return GFX_KEY_RIGHT_SUPER;
        case XK_space: return GFX_KEY_SPACE;
        case XK_Tab: return GFX_KEY_TAB;
        case XK_Up: return GFX_KEY_UP;
        default: return GFX_KEY_NONE;
    }
}

enum { kKeyCount = (int)GFX_KEY_UP + 1 };

// Seconds since the first call. Its own clock rather than
// gfx_get_time()'s: only deltas within a single caller are ever compared,
// so the two epochs never have to agree. Used by the frame limiter in
// gfx_native_context_swap_buffers and by GetKeyRepeatRate's cache.
static double monotonic_seconds(void) {
    static int64_t start = -1;
    const int64_t now = time_monotonic_ns();
    if (start < 0) start = now;
    return (double)(now - start) / 1e9;
}

// -- Per-window input/platform state ---------------------------------------
//
// One frame's worth of edge-triggered state (pressed/repeat/released) is
// cleared at the top of WindowShouldClose() -- the chosen once-per-frame
// poll point, mirroring raylib's (and this backend's own GLFW-era
// predecessor's) convention of polling OS events from inside
// WindowShouldClose -- then repopulated by process_event() as it drains
// whatever's pending on the X11 connection inside that same call.

// Bounded so a mode that never drains GetKeyPressed (nothing in the editor
// does today, but this is defensive) can't grow this without limit --
// raylib's own internal queue is a small fixed-size ring buffer, not an
// unbounded one, for the same reason.
enum { kMaxQueuedEvents = 32 };

// A FIFO of at most kMaxQueuedEvents ints (std::deque before).
typedef struct EventQueue {
    unsigned int items[kMaxQueuedEvents];
    size_t head, len;
} EventQueue;

static void queue_push(EventQueue *q, unsigned int v) {
    if (q->len >= kMaxQueuedEvents) return;
    q->items[(q->head + q->len) % kMaxQueuedEvents] = v;
    q->len++;
}

static bool queue_pop(EventQueue *q, unsigned int *out) {
    if (q->len == 0) return false;
    *out = q->items[q->head];
    q->head = (q->head + 1) % kMaxQueuedEvents;
    q->len--;
    return true;
}

struct GfxNativeContext {
    Display *display;
    int screen;
    Window window;
    // SetKeyboardFocusProxy: the 1x1 input-only child that holds the
    // keyboard while it is on (0 = off).
    Window focus_proxy;
    Colormap colormap;
    GLXContext glx_context;
    // No usable OpenGL: the window has the screen's default visual and
    // frames arrive as pixels (gfx_native_context_present_pixels).
    bool software;
    GC gc;
    Visual *visual;
    int depth;
    struct {
        uint32_t *items;
        size_t len, cap;
    } present_buf;  // RGBA converted to the visual's pixel layout
    // The last frame presented, as the renderer drew it, so the next one
    // sends X only the rows that changed (gfx_native_context_present_pixels).
    struct {
        uint32_t *items;
        size_t len, cap;
    } present_prev;
    int present_prev_w, present_prev_h;
    bool present_full;  // the window's contents were lost (Expose): send everything
    // InitWindow calls this once it has fallen back to the CPU renderer
    // (the backend set swaps its renderers in).
    void (*on_software)(void *user);
    void *on_software_user;
    XIM input_method;
    XIC input_context;

    Atom wm_delete_window;
    Atom net_wm_state;
    Atom net_wm_state_maximized_horz;
    Atom net_wm_state_maximized_vert;
    Atom net_wm_state_fullscreen;
    Atom clipboard_atom;
    Atom utf8_string_atom;
    Atom targets_atom;
    Atom clipboard_property_atom;

    GfxNativeWindowHandle window_handle;  // {display, window}, exposed via GetNativeWindowHandle()

    bool should_close;
    GfxKey exit_key;
    // SetTargetFPS's frame cap: frames per second, or 0 for "no cap", the
    // default -- pacing then comes from vsync alone (SetSwapInterval(1) at
    // Init), i.e. the display's refresh rate. `frame_deadline` is when the
    // frame currently being drawn is allowed to end, in monotonic_seconds;
    // negative means the limiter isn't running (no cap, or just enabled).
    int target_fps;
    double frame_deadline;
    void (*flush_2d)(void *user);  // gfx_native_context_flush_2d
    void *flush_2d_user;
    void (*flush_2d_free)(void *user);
    bool events_this_frame;  // EventsThisFrame
    Str clipboard_text;      // cached text we own the CLIPBOARD selection with

    // Set on FocusOut, cleared at the top of the next frame's poll --
    // see GfxInputBackendOps' window_focus_lost_this_frame for why a
    // caller needs to tell release_all_keys' synthetic releases from real ones.
    bool focus_lost;

    // Cached XkbGetAutoRepeatRate result, for GetKeyRepeatRate. Asking
    // the X server is a synchronous round-trip and the caller wants this
    // every frame, so it's cached and only re-asked every
    // kRepeatRateRequerySec -- often enough that an `xset r rate` run
    // mid-session is picked up, rarely enough to cost nothing. Negative
    // means "asked and the server had no usable answer".
    double repeat_delay_sec;
    double repeat_interval_sec;
    double repeat_rate_queried_at;

    bool key_down[kKeyCount];
    bool key_pressed[kKeyCount];
    bool key_repeat[kKeyCount];
    bool key_released[kKeyCount];
    EventQueue key_queue;   // GfxKey ordinals, drained by GetKeyPressed
    EventQueue char_queue;  // Unicode codepoints, drained by GetCharPressed

    bool mouse_down[3];
    bool mouse_pressed[3];
    bool mouse_released[3];
    double mouse_x, mouse_y;
    double scroll_x, scroll_y;

    Cursor cursors[4];  // indexed by GfxMouseCursor, X11 XIDs (0 = not yet created)
};

GfxNativeContext *gfx_native_context_new(void) {
    GfxNativeContext *ctx = (GfxNativeContext *)xcalloc(1, sizeof *ctx);
    ctx->exit_key = GFX_KEY_NONE;
    ctx->frame_deadline = -1.0;
    ctx->events_this_frame = true;
    ctx->repeat_delay_sec = -1.0;
    ctx->repeat_interval_sec = -1.0;
    ctx->repeat_rate_queried_at = -1.0;
    return ctx;
}

void gfx_native_context_set_on_software(GfxNativeContext *ctx, void (*fn)(void *user), void *user) {
    ctx->on_software = fn;
    ctx->on_software_user = user;
}

void gfx_native_context_flush_2d(GfxNativeContext *ctx) {
    if (ctx && ctx->flush_2d) ctx->flush_2d(ctx->flush_2d_user);
}

void gfx_native_context_set_flush_2d(GfxNativeContext *ctx, void (*fn)(void *user), void *user, void (*free_user)(void *user)) {
    if (ctx->flush_2d_free) ctx->flush_2d_free(ctx->flush_2d_user);
    ctx->flush_2d = fn;
    ctx->flush_2d_user = user;
    ctx->flush_2d_free = free_user;
}

void gfx_native_context_framebuffer_size(GfxNativeContext *ctx, int *w, int *h) {
    if (ctx->window == 0) {
        *w = *h = 0;
        return;
    }
    XWindowAttributes attrs;
    XGetWindowAttributes(ctx->display, ctx->window, &attrs);
    *w = attrs.width;
    *h = attrs.height;
}

// Ends the frame: presents it, then -- if SetTargetFPS asked for a cap --
// sleeps out whatever is left of this frame's budget.
//
// This is where the cap belongs rather than in EndDrawing (which is one of
// several callers) because it is the single point every rendered frame
// passes through on its way out.
//
// Two things worth knowing about the cap:
//
//   - It composes cleanly with vsync, and the rate it delivers is the rate
//     asked for. Swap interval 1 (SetSwapInterval at Init) means "never
//     swap more than once per vblank", not "block until the next vblank",
//     so once this sleep has run past a vblank the following swap returns
//     without blocking and the sleep alone sets the period. Vsync is still
//     doing its job -- each frame is presented on a vblank, so nothing
//     tears -- which only quantizes *when* a frame appears, not how many
//     appear per second. Measured on a 165Hz panel: 60 -> 59.5, 30 ->
//     29.6, 120 -> 119.0. (An earlier version of this comment claimed the
//     rate collapsed onto refresh-rate divisors, 60 -> 55. It does not.)
//
//   - It is a *pacing* cap, not a budget to catch up on. If a frame
//     overruns (a slow redraw, or a target this machine simply cannot
//     hold), the deadline resyncs to now instead of banking the debt and
//     paying it back as a burst of unpaced frames.
static void pace_frame(GfxNativeContext *ctx) {
    // No vsync on the CPU path, so an uncapped mep would redraw as fast
    // as it can whenever it is animating: cap it at 60 there.
    const int fps = ctx->target_fps > 0 ? ctx->target_fps : (ctx->software ? 60 : 0);
    if (fps <= 0) {
        ctx->frame_deadline = -1.0;
        return;
    }
    const double now = monotonic_seconds();
    if (ctx->frame_deadline < 0.0) ctx->frame_deadline = now;
    ctx->frame_deadline += 1.0 / (double)fps;
    if (ctx->frame_deadline <= now) {
        ctx->frame_deadline = now;
        return;
    }
    // std::this_thread::sleep_for(duration<double>): nanosecond resolution.
    const double secs = ctx->frame_deadline - now;
    struct timespec ts;
    ts.tv_sec = (time_t)secs;
    ts.tv_nsec = (long)((secs - (double)ts.tv_sec) * 1e9);
    while (nanosleep(&ts, &ts) != 0) {
    }
}

static int mask_shift(unsigned long mask) {
    int shift = 0;
    while (mask != 0 && (mask & 1UL) == 0) {
        mask >>= 1;
        shift++;
    }
    return shift;
}

static int mask_bits(unsigned long mask) {
    int bits = 0;
    for (; mask != 0; mask >>= 1) bits += (int)(mask & 1UL);
    return bits;
}

void gfx_native_context_swap_buffers(GfxNativeContext *ctx) {
    glXSwapBuffers(ctx->display, ctx->window);
    pace_frame(ctx);
}

// Rows [y0, y1) of `rgba` converted into present_buf's same rows.
static void convert_rows(GfxNativeContext *ctx, const uint32_t *rgba, int w, int y0, int y1) {
    Visual *v = ctx->visual;
    const int rs = mask_shift(v->red_mask), gs = mask_shift(v->green_mask), bs = mask_shift(v->blue_mask);
    const int rl = 8 - mask_bits(v->red_mask), gl = 8 - mask_bits(v->green_mask), bl = 8 - mask_bits(v->blue_mask);
    const size_t from = (size_t)y0 * (size_t)w, to = (size_t)y1 * (size_t)w;
    uint32_t *out = ctx->present_buf.items;
    if (rs == 16 && gs == 8 && bs == 0 && rl == 0 && gl == 0 && bl == 0) {
        // The usual 0x00RRGGBB visual.
        for (size_t i = from; i < to; i++) {
            const uint32_t p = rgba[i];
            out[i] = ((p & 0xFFu) << 16) | (p & 0xFF00u) | ((p >> 16) & 0xFFu);
        }
    } else {
        for (size_t i = from; i < to; i++) {
            const uint32_t p = rgba[i];
            out[i] = (((p & 0xFFu) >> rl) << rs) | ((((p >> 8) & 0xFFu) >> gl) << gs) | ((((p >> 16) & 0xFFu) >> bl) << bs);
        }
    }
}

// Rows closer together than this go out as one request rather than two.
enum { kPresentRowGap = 16 };

// Sends the frame to the window. Only the rows that differ from the last
// frame are converted and sent -- a 4K frame is 32 MB, and converting and
// pushing all of it through the X socket every frame was most of what a
// frame cost on the CPU path, while a keystroke usually changes a few
// lines of it. The whole frame goes out when the size changed or the
// window lost its contents (Expose).
void gfx_native_context_present_pixels(GfxNativeContext *ctx, const uint32_t *rgba, int w, int h) {
    if (ctx->display == NULL || ctx->window == 0 || w <= 0 || h <= 0) return;
    const size_t n = (size_t)w * (size_t)h;
    const size_t row_bytes = (size_t)w * sizeof *rgba;
    const bool full = ctx->present_full || ctx->present_prev_w != w || ctx->present_prev_h != h || ctx->present_prev.len != n;
    ctx->present_full = false;
    array_resize(&ctx->present_buf, n);
    array_resize(&ctx->present_prev, n);
    XImage *img = XCreateImage(ctx->display, ctx->visual, (unsigned int)ctx->depth, ZPixmap, 0,
                               (char *)ctx->present_buf.items, (unsigned int)w, (unsigned int)h, 32, 0);
    if (img != NULL) {
        // The pixels are host-order uint32s; Xlib swaps them if the server
        // wants the other byte order.
        const uint32_t probe = 1;
        unsigned char first;
        memcpy(&first, &probe, 1);
        img->byte_order = first == 1 ? LSBFirst : MSBFirst;
    }
    uint32_t *prev = ctx->present_prev.items;
    int y = 0;
    while (y < h) {
        // The next run of changed rows, gaps shorter than kPresentRowGap included.
        if (!full && memcmp(rgba + (size_t)y * (size_t)w, prev + (size_t)y * (size_t)w, row_bytes) == 0) {
            y++;
            continue;
        }
        const int y0 = y;
        int last = y;
        for (y++; y < h; y++) {
            if (!full && memcmp(rgba + (size_t)y * (size_t)w, prev + (size_t)y * (size_t)w, row_bytes) == 0) {
                if (y - last > kPresentRowGap) break;
            } else {
                last = y;
            }
        }
        const int y1 = last + 1;
        convert_rows(ctx, rgba, w, y0, y1);
        memcpy(prev + (size_t)y0 * (size_t)w, rgba + (size_t)y0 * (size_t)w, (size_t)(y1 - y0) * row_bytes);
        if (img != NULL)
            XPutImage(ctx->display, ctx->window, ctx->gc, img, 0, y0, 0, y0, (unsigned int)w, (unsigned int)(y1 - y0));
        y = y1;
    }
    ctx->present_prev_w = w;
    ctx->present_prev_h = h;
    if (img != NULL) {
        img->data = NULL;  // ours (present_buf), not Xlib's to free
        XDestroyImage(img);
    }
    XFlush(ctx->display);
    pace_frame(ctx);
}

static int mouse_button_index(unsigned int x11_button) {
    if (x11_button == Button1) return 0;
    if (x11_button == Button3) return 1;
    if (x11_button == Button2) return 2;
    return -1;
}

// Releases every held key, reporting each as released this frame.
// Called on FocusOut: a key released while another window has focus (a WM
// shortcut, alt-tab, a screenshot tool grabbing the keyboard) never sends
// mep its KeyRelease, and a modifier left "stuck" down that way silently
// turns every later chord into its Shift/Ctrl variant (mod1+h resizing
// via S-h instead of focusing, say) until that key is pressed again.
static void release_all_keys(GfxNativeContext *ctx) {
    for (int i = 0; i < kKeyCount; i++) {
        if (ctx->key_down[i]) ctx->key_released[i] = true;
        ctx->key_down[i] = false;
    }
}

static void sync_modifier(GfxNativeContext *ctx, const XKeyEvent *xkey, GfxKey event_key, unsigned int mask, GfxKey left,
                          GfxKey right) {
    if ((xkey->state & mask) != 0) return;
    const GfxKey keys[2] = {left, right};
    for (int i = 0; i < 2; i++) {
        const GfxKey k = keys[i];
        const int idx = (int)k;
        if (k == event_key || !ctx->key_down[idx]) continue;
        ctx->key_down[idx] = false;
        ctx->key_released[idx] = true;
    }
}

// Belt-and-braces for the same stuck-modifier problem within a focused
// window: every key event's `state` carries the X server's own view of
// which modifiers were held just before it, so a Shift/Control we still
// think is down but the server says isn't gets released here. Only the
// core Shift/Control masks are trusted -- which ModN Alt and Super land on
// is layout-dependent, so those rely on release_all_keys alone.
static void sync_modifiers_from_state(GfxNativeContext *ctx, const XKeyEvent *xkey, GfxKey event_key) {
    sync_modifier(ctx, xkey, event_key, ShiftMask, GFX_KEY_LEFT_SHIFT, GFX_KEY_RIGHT_SHIFT);
    sync_modifier(ctx, xkey, event_key, ControlMask, GFX_KEY_LEFT_CONTROL, GFX_KEY_RIGHT_CONTROL);
}

static void handle_key_press(GfxNativeContext *ctx, XKeyEvent *xkey) {
    const KeySym sym = XLookupKeysym(xkey, 0);
    const GfxKey k = unmap_key(sym);
    sync_modifiers_from_state(ctx, xkey, k);
    if (k != GFX_KEY_NONE) {
        const int idx = (int)k;
        if (!ctx->key_down[idx]) {
            ctx->key_down[idx] = true;
            ctx->key_pressed[idx] = true;
            queue_push(&ctx->key_queue, (unsigned int)idx);
            if (ctx->exit_key != GFX_KEY_NONE && k == ctx->exit_key) ctx->should_close = true;
        } else {
            // X11 autorepeat: XkbSetDetectableAutoRepeat (enabled at Init)
            // suppresses the synthetic KeyRelease normally interleaved
            // between repeated KeyPress events, so consecutive KeyPress
            // events with no KeyRelease between them *are* the repeat
            // signal -- no release-then-press-at-same-timestamp heuristic
            // needed, unlike a non-detectable-autorepeat X server.
            ctx->key_repeat[idx] = true;
        }
    }

    // Text input, independent of the physical-key identity mapping above:
    // Xutf8LookupString applies the active keyboard layout/Shift/dead-key
    // composition and hands back a UTF-8 string (falls back to plain
    // XLookupString, Latin-1 only, if no input context is available --
    // still functional, just without full Unicode composition).
    //
    // Suppressed entirely when Control, Alt, or Super is held: mep's own
    // GetCharPressed() consumers (the editor) rely on the invariant that
    // no char event fires under a recognized modifier chord (documented
    // in many of those call sites as "GLFW/raylib doesn't emit a char
    // event while Ctrl is held") -- X11's XLookupString/Xutf8LookupString
    // don't share that behavior on their own (Ctrl-chords decode to
    // ASCII control codes, not silence), so it's enforced explicitly here
    // to preserve every consumer's existing assumption without touching
    // each one, and extended to Alt/Super since mep uses both as
    // shortcut modifiers (mod1 pane commands, ModKey::Super) that must
    // not also leak stray characters into a text buffer.
    const unsigned int kModifierMask = ControlMask | Mod1Mask | Mod4Mask;
    if ((xkey->state & kModifierMask) != 0) return;
    char buf[32];
    KeySym ignored;
    int len;
    if (ctx->input_context != NULL) {
        Status status = 0;
        len = Xutf8LookupString(ctx->input_context, xkey, buf, (int)(sizeof(buf) - 1), &ignored, &status);
        if (status != XLookupChars && status != XLookupBoth) len = 0;
    } else {
        len = XLookupString(xkey, buf, (int)(sizeof(buf) - 1), &ignored, NULL);
    }
    if (len <= 0) return;
    buf[len] = '\0';
    // Decode the UTF-8 bytes into codepoints (Xutf8LookupString can
    // return more than one, e.g. a composed sequence).
    int i = 0;
    while (i < len) {
        const unsigned char c0 = (unsigned char)buf[i];
        unsigned int cp = 0;
        int extra = 0;
        if (c0 < 0x80) {
            cp = c0;
        } else if ((c0 & 0xE0) == 0xC0) {
            cp = c0 & 0x1F;
            extra = 1;
        } else if ((c0 & 0xF0) == 0xE0) {
            cp = c0 & 0x0F;
            extra = 2;
        } else if ((c0 & 0xF8) == 0xF0) {
            cp = c0 & 0x07;
            extra = 3;
        } else {
            i++;
            continue;  // invalid leading byte, skip
        }
        if (i + extra >= len + 1 && i + 1 + extra > len) break;
        bool valid = true;
        for (int e = 1; e <= extra; e++) {
            if (i + e >= len || ((unsigned char)buf[i + e] & 0xC0) != 0x80) {
                valid = false;
                break;
            }
            cp = (cp << 6) | ((unsigned char)buf[i + e] & 0x3F);
        }
        i += 1 + extra;
        if (!valid) continue;
        // Backspace/Enter/Escape/Delete's own keysyms carry a legacy ASCII
        // control-code translation here (BS/CR-or-LF/ESC/DEL) alongside the
        // proper GfxKey already queued above -- every editor consumer of
        // GetCharPressed() treats its queue as genuine typed/pasted text and
        // reacts to these named keys separately (via GetKeyPressed()/
        // IsKeyPressed()), so letting the control byte through too
        // double-handles a single physical keypress. Confirmed concretely
        // for Backspace in a terminal pane (HandleTerminalInput forwards it
        // once via the proper key path, and used to forward this queue's
        // raw 0x08 there too -- a single physical Backspace press deleted 3
        // characters before this filter). Text-buffer editing
        // (ed_insert_char) happens to already discard any codepoint
        // below 32 on its own, so this filter is a no-op there rather than
        // a second fix for the same symptom.
        // Tab (0x09) is deliberately left unfiltered: it is NOT similarly
        // guarded downstream, so removing it here without auditing every
        // GetCharPressed() consumer risks silently breaking a legitimate
        // use this filter isn't chasing. Terminal mode's own Tab forwarding
        // filters this one byte itself instead (HandleTerminalInput).
        const unsigned int kBackspace = 0x08, kLineFeed = 0x0A, kCarriageReturn = 0x0D, kEscape = 0x1B, kDelete = 0x7F;
        if (cp == kBackspace || cp == kLineFeed || cp == kCarriageReturn || cp == kEscape || cp == kDelete) continue;
        queue_push(&ctx->char_queue, cp);
    }
}

static void handle_key_release(GfxNativeContext *ctx, XKeyEvent *xkey) {
    const KeySym sym = XLookupKeysym(xkey, 0);
    const GfxKey k = unmap_key(sym);
    sync_modifiers_from_state(ctx, xkey, k);
    if (k == GFX_KEY_NONE) return;
    const int idx = (int)k;
    ctx->key_down[idx] = false;
    ctx->key_released[idx] = true;
}

static void handle_selection_request(GfxNativeContext *ctx, XSelectionRequestEvent *req) {
    XSelectionEvent resp;
    memset(&resp, 0, sizeof resp);
    resp.type = SelectionNotify;
    resp.display = req->display;
    resp.requestor = req->requestor;
    resp.selection = req->selection;
    resp.target = req->target;
    resp.time = req->time;
    resp.property = 0;  // None

    if (req->selection == ctx->clipboard_atom && req->property != 0) {  // 0 == None
        if (req->target == ctx->targets_atom) {
            Atom targets[2] = {ctx->targets_atom, ctx->utf8_string_atom};
            XChangeProperty(ctx->display, req->requestor, req->property, XA_ATOM, 32, PropModeReplace, (unsigned char *)targets, 2);
            resp.property = req->property;
        } else if (req->target == ctx->utf8_string_atom || req->target == XA_STRING) {
            XChangeProperty(ctx->display, req->requestor, req->property, req->target, 8, PropModeReplace,
                            (const unsigned char *)(ctx->clipboard_text.ptr ? ctx->clipboard_text.ptr : ""),
                            (int)ctx->clipboard_text.len);
            resp.property = req->property;
        }
    }
    XEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.xselection = resp;
    XSendEvent(ctx->display, req->requestor, False, 0, &ev);
}

// mep's own X connection: a protocol error is logged and survived. Xlib's
// default handler prints it and exits the process, which turned any
// harmless race -- a focus request for a window a window manager unmapped
// a moment before, say -- into mep vanishing with no core dump. (Other
// connections' handlers chain in front of this one: gui_embed_x11.c.)
static int log_x_error(Display *display, XErrorEvent *e) {
    char text[256] = {0};
    XGetErrorText(display, e->error_code, text, (int)sizeof(text));
    fprintf(stderr, "mep: X error %s (request %d.%d, resource 0x%lx) -- ignored\n", text, e->request_code, e->minor_code,
            e->resourceid);
    return 0;
}

// Handles one already-retrieved X11 event, updating `ctx` -- shared by
// WindowShouldClose()'s main poll loop and GetClipboardText()'s own
// nested wait-for-SelectionNotify loop, so events that arrive while
// blocked waiting on a paste (a real keypress, or a SelectionRequest
// asking us to serve our own copied text to another app at that same
// moment) are still handled instead of silently dropped.
static void process_event(GfxNativeContext *ctx, XEvent *event) {
    switch (event->type) {
        case KeyPress: handle_key_press(ctx, &event->xkey); break;
        // Part of the window was uncovered and its pixels are gone: the CPU
        // path only sends changed rows, so the next frame must go out whole.
        case Expose: ctx->present_full = true; break;
        case KeyRelease: handle_key_release(ctx, &event->xkey); break;
        case FocusOut:
            // Only the main window's own events count: the proxy's mirror
            // them, and focus moving within mep (to the proxy, to a program
            // embedded in mep's window) is not mep losing it -- though keys
            // held across that are let go, as on any focus change.
            if (event->xfocus.window != ctx->window || event->xfocus.detail == NotifyPointer) break;
            release_all_keys(ctx);
            if (event->xfocus.detail != NotifyInferior) ctx->focus_lost = true;
            break;
        case FocusIn:
            // The keyboard came to the main window (the window manager, or a
            // program embedded in it giving it back): on to the proxy.
            if (ctx->focus_proxy != 0 && event->xfocus.window == ctx->window && event->xfocus.detail != NotifyPointer)
                XSetInputFocus(ctx->display, ctx->focus_proxy, RevertToParent, CurrentTime);
            break;
        case ButtonPress: {
            const unsigned int b = event->xbutton.button;
            const int idx = mouse_button_index(b);
            if (idx >= 0) {
                ctx->mouse_down[idx] = true;
                ctx->mouse_pressed[idx] = true;
            } else if (b == Button4) {
                ctx->scroll_y += 1.0;
            } else if (b == Button5) {
                ctx->scroll_y -= 1.0;
            } else if (b == 6) {
                ctx->scroll_x -= 1.0;
            } else if (b == 7) {
                ctx->scroll_x += 1.0;
            }
            break;
        }
        case ButtonRelease: {
            const int idx = mouse_button_index(event->xbutton.button);
            if (idx >= 0) {
                ctx->mouse_down[idx] = false;
                ctx->mouse_released[idx] = true;
            }
            break;
        }
        case MotionNotify:
            ctx->mouse_x = event->xmotion.x;
            ctx->mouse_y = event->xmotion.y;
            break;
        case ClientMessage:
            if ((Atom)event->xclient.data.l[0] == ctx->wm_delete_window) ctx->should_close = true;
            break;
        case SelectionRequest: handle_selection_request(ctx, &event->xselectionrequest); break;
        case SelectionClear:
            // Lost CLIPBOARD ownership -- nothing to clean up; clipboard_text
            // stays cached for reference but is no longer authoritative.
            break;
        default: break;
    }
}

// -- GL driver fallback (CMakeLists.txt's MEP_MESA_DIR) ---------------------
//
// libGL here is libglvnd, which holds no driver of its own: it asks the X
// server which vendor drives the screen and dlopen()s libGLX_<vendor>.so.0.
// A Nix-built libglvnd only searches /run/opengl-driver/lib, which exists
// on NixOS alone, so everywhere else that load fails and glXChooseFBConfig
// comes back empty. Loading the build's own Mesa by absolute path first
// makes glvnd's later dlopen("libGLX_mesa.so.0") resolve to it (glibc
// matches an already-loaded library by its soname) without touching
// LD_LIBRARY_PATH, which every program mep starts would inherit.
#ifdef MEP_MESA_DIR
static bool preload_fallback_mesa(void) {
    if (dlopen(MEP_MESA_DIR "/lib/libGLX_mesa.so.0", RTLD_NOW | RTLD_GLOBAL) == NULL) {
        fprintf(stderr, "gfx native: couldn't load fallback Mesa: %s\n", dlerror());
        return false;
    }
    return true;
}
#else
static bool preload_fallback_mesa(void) { return false; }
#endif

static GLXFBConfig choose_fb_config(Display *display, int screen) {
    const int visual_attribs[] = {GLX_X_RENDERABLE, True,           GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT, GLX_RENDER_TYPE,
                                  GLX_RGBA_BIT,     GLX_X_VISUAL_TYPE, GLX_TRUE_COLOR, GLX_RED_SIZE,   8,
                                  GLX_GREEN_SIZE,   8,              GLX_BLUE_SIZE,     8,              GLX_ALPHA_SIZE,
                                  8,                GLX_DEPTH_SIZE, 24,                GLX_DOUBLEBUFFER, True,
                                  0};  // None (attrib-list terminator)
    int fbcount = 0;
    GLXFBConfig *fbc = glXChooseFBConfig(display, screen, visual_attribs, &fbcount);
    if (fbc == NULL || fbcount == 0) return NULL;
    GLXFBConfig best = fbc[0];
    XFree(fbc);
    return best;
}

// -- Platform ---------------------------------------------------------------

typedef struct NativePlatform {
    GfxPlatformBackend base;
    GfxNativeContext *ctx;
    double last_frame_time;
} NativePlatform;

static NativePlatform *platform_of(GfxPlatformBackend *b) { return (NativePlatform *)(void *)b; }

static void *load_proc_address(const char *name) {
    GLXExtFuncPtr fn = glXGetProcAddressARB((const unsigned char *)name);
    void *p;
    memcpy(&p, &fn, sizeof p);
    return p;
}

// A GLX extension entry point by name, into a function pointer variable.
static bool glx_ext(void *fn_ptr_out, size_t size, const char *name) {
    GLXExtFuncPtr fn = glXGetProcAddressARB((const unsigned char *)name);
    memcpy(fn_ptr_out, &fn, size);
    return fn != NULL;
}

static void set_swap_interval(GfxNativeContext *ctx, int interval) {
    void (*swap_interval_ext)(Display *, GLXDrawable, int) = NULL;
    if (glx_ext(&swap_interval_ext, sizeof swap_interval_ext, "glXSwapIntervalEXT")) {
        swap_interval_ext(ctx->display, ctx->window, interval);
        return;
    }
    int (*swap_interval_mesa)(int) = NULL;
    if (glx_ext(&swap_interval_mesa, sizeof swap_interval_mesa, "glXSwapIntervalMESA")) {
        swap_interval_mesa(interval);
        return;
    }
    int (*swap_interval_sgi)(int) = NULL;
    if (glx_ext(&swap_interval_sgi, sizeof swap_interval_sgi, "glXSwapIntervalSGI")) swap_interval_sgi(interval);
    // Else: no swap-control extension available -- runs unthrottled
    // (matches what any of these would do if the driver lacked vsync
    // support entirely; not worth aborting over).
}

static void create_window(GfxNativeContext *ctx, Visual *visual, int depth, int width, int height, const char *title) {
    ctx->colormap = XCreateColormap(ctx->display, RootWindow(ctx->display, ctx->screen), visual, AllocNone);
    XSetWindowAttributes swa;
    memset(&swa, 0, sizeof swa);
    swa.colormap = ctx->colormap;
    swa.event_mask = StructureNotifyMask | ExposureMask | KeyPressMask | KeyReleaseMask | ButtonPressMask |
                     ButtonReleaseMask | PointerMotionMask | FocusChangeMask;
    // Black, not the default 0-border/garbage, behind the first frame.
    swa.border_pixel = 0;
    swa.background_pixel = 0;
    ctx->window = XCreateWindow(ctx->display, RootWindow(ctx->display, ctx->screen), 0, 0, (unsigned int)width,
                                (unsigned int)height, 0, depth, InputOutput, visual,
                                CWColormap | CWEventMask | CWBorderPixel | CWBackPixel, &swa);
    if (ctx->window == 0) {
        fprintf(stderr, "gfx native: XCreateWindow failed\n");
        abort();
    }
    XStoreName(ctx->display, ctx->window, title);
    const Atom net_wm_name = XInternAtom(ctx->display, "_NET_WM_NAME", False);
    const Atom utf8 = XInternAtom(ctx->display, "UTF8_STRING", False);
    XChangeProperty(ctx->display, ctx->window, net_wm_name, utf8, 8, PropModeReplace, (const unsigned char *)title,
                    (int)strlen(title));

    ctx->wm_delete_window = XInternAtom(ctx->display, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(ctx->display, ctx->window, &ctx->wm_delete_window, 1);
    ctx->net_wm_state = XInternAtom(ctx->display, "_NET_WM_STATE", False);
    ctx->net_wm_state_maximized_horz = XInternAtom(ctx->display, "_NET_WM_STATE_MAXIMIZED_HORZ", False);
    ctx->net_wm_state_maximized_vert = XInternAtom(ctx->display, "_NET_WM_STATE_MAXIMIZED_VERT", False);
    ctx->net_wm_state_fullscreen = XInternAtom(ctx->display, "_NET_WM_STATE_FULLSCREEN", False);
    ctx->clipboard_atom = XInternAtom(ctx->display, "CLIPBOARD", False);
    ctx->utf8_string_atom = utf8;
    ctx->targets_atom = XInternAtom(ctx->display, "TARGETS", False);
    ctx->clipboard_property_atom = XInternAtom(ctx->display, "MEP_SELECTION_DATA", False);

    XMapWindow(ctx->display, ctx->window);

    // Detectable autorepeat: without this, a physically-held key
    // generates KeyRelease immediately followed by KeyPress (same
    // keycode, same timestamp) for every repeat, and telling that
    // apart from a real release-then-press requires peeking ahead in
    // the event queue. With it enabled, autorepeat instead sends
    // consecutive KeyPress events with no KeyRelease between them --
    // handle_key_press's "already key_down" check above already detects
    // exactly that as the repeat signal.
    Bool supported = False;
    XkbSetDetectableAutoRepeat(ctx->display, True, &supported);

    ctx->window_handle.display = ctx->display;
    ctx->window_handle.window = ctx->window;
}

// Undoes create_window, for init_gl giving up after it.
static void destroy_window(GfxNativeContext *ctx) {
    XDestroyWindow(ctx->display, ctx->window);
    XFreeColormap(ctx->display, ctx->colormap);
    ctx->window = 0;
    ctx->colormap = 0;
    ctx->window_handle.display = NULL;
    ctx->window_handle.window = 0;
    XSync(ctx->display, True);  // drop the dead window's queued events
}

// The window with an OpenGL 3.3 core context on it, or false (with
// nothing left behind) when this machine can't give mep one.
static bool init_gl(GfxNativeContext *ctx, int width, int height, const char *title) {
    if (!load_glx()) return false;
    // Prefer the host's driver, including on hybrid GPU systems. A driver
    // directory can exist even when the packaged libGL cannot use it.
    const bool fallback_mesa = access("/run/opengl-driver/lib", F_OK) != 0 && preload_fallback_mesa();
    GLXFBConfig best_fbc = choose_fb_config(ctx->display, ctx->screen);
    if (best_fbc == NULL && (fallback_mesa || preload_fallback_mesa())) {
        // The server named a vendor the host doesn't have a Nix-loadable
        // driver for -- typically NVIDIA's own, whose libGLX_nvidia
        // must match its kernel module and so can't come from the
        // build. Fall back to Mesa (software rendering on such a GPU).
        // glvnd settles a display's vendor once, on first use, so the
        // retry needs a fresh connection; the override is dropped again
        // straight after so programs mep starts don't inherit it.
        fprintf(stderr, "gfx native: no host GL driver usable; falling back to Mesa\n");
        XCloseDisplay(ctx->display);
        setenv("__GLX_VENDOR_LIBRARY_NAME", "mesa", 1);
        ctx->display = XOpenDisplay(NULL);
        unsetenv("__GLX_VENDOR_LIBRARY_NAME");
        if (ctx->display == NULL) {
            fprintf(stderr, "gfx native: XOpenDisplay failed\n");
            abort();
        }
        ctx->screen = DefaultScreen(ctx->display);
        best_fbc = choose_fb_config(ctx->display, ctx->screen);
    }
    if (best_fbc == NULL) {
        fprintf(stderr, "gfx native: glXChooseFBConfig failed (no usable OpenGL driver for this display)\n");
        return false;
    }

    XVisualInfo *vi = glXGetVisualFromFBConfig(ctx->display, best_fbc);
    if (vi == NULL) {
        fprintf(stderr, "gfx native: glXGetVisualFromFBConfig failed\n");
        return false;
    }
    create_window(ctx, vi->visual, vi->depth, width, height, title);
    XFree(vi);

    GLXContext (*create_context_attribs)(Display *, GLXFBConfig, GLXContext, Bool, const int *) = NULL;
    if (!glx_ext(&create_context_attribs, sizeof create_context_attribs, "glXCreateContextAttribsARB")) {
        fprintf(stderr, "gfx native: no glXCreateContextAttribsARB\n");
        destroy_window(ctx);
        return false;
    }
    const int context_attribs[] = {GLX_CONTEXT_MAJOR_VERSION_ARB, 3, GLX_CONTEXT_MINOR_VERSION_ARB, 3,
                                   GLX_CONTEXT_PROFILE_MASK_ARB,  GLX_CONTEXT_CORE_PROFILE_BIT_ARB,
                                   0};  // None (attrib-list terminator)
    ctx->glx_context = create_context_attribs(ctx->display, best_fbc, NULL, True, context_attribs);
    XSync(ctx->display, False);
    if (ctx->glx_context == NULL) {
        fprintf(stderr, "gfx native: glXCreateContextAttribsARB failed (no OpenGL 3.3 core)\n");
        destroy_window(ctx);
        return false;
    }
    glXMakeCurrent(ctx->display, ctx->window, ctx->glx_context);

    if (!gfxgl_load_functions(load_proc_address)) {
        fprintf(stderr, "gfx native: LoadGLFunctions failed\n");
        glXMakeCurrent(ctx->display, 0, NULL);
        glXDestroyContext(ctx->display, ctx->glx_context);
        ctx->glx_context = NULL;
        destroy_window(ctx);
        return false;
    }

    set_swap_interval(ctx, 1);
    return true;
}

// A plain X11 window for the CPU renderer: the screen's own TrueColor
// visual, frames put into it with XPutImage.
static void init_software(GfxNativeContext *ctx, int width, int height, const char *title) {
    Display *d = ctx->display;
    Visual *visual = DefaultVisual(d, ctx->screen);
    int depth = DefaultDepth(d, ctx->screen);
    if (visual->class != TrueColor || (depth != 24 && depth != 32)) {
        XVisualInfo vi;
        memset(&vi, 0, sizeof vi);
        if (XMatchVisualInfo(d, ctx->screen, 24, TrueColor, &vi) == 0) {
            fprintf(stderr, "gfx native: no 24-bit TrueColor visual for the CPU renderer\n");
            abort();
        }
        visual = vi.visual;
        depth = 24;
    }
    create_window(ctx, visual, depth, width, height, title);
    ctx->gc = XCreateGC(d, ctx->window, 0, NULL);
    ctx->software = true;
    ctx->visual = visual;
    ctx->depth = depth;
    if (ctx->on_software) ctx->on_software(ctx->on_software_user);
}

static void np_init_window(GfxPlatformBackend *self, int width, int height, const char *title) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    ctx->display = XOpenDisplay(NULL);
    if (ctx->display == NULL) {
        fprintf(stderr, "gfx native: XOpenDisplay failed\n");
        abort();
    }
    XSetErrorHandler(log_x_error);
    ctx->screen = DefaultScreen(ctx->display);

    // MEP_RENDERER=software skips OpenGL outright (to try the CPU path,
    // or to get around a driver that misbehaves without failing).
#ifdef MEP_FAST
    const bool force_software = true;
#else
    const char *renderer = getenv("MEP_RENDERER");
    const bool force_software = renderer != NULL && strcmp(renderer, "software") == 0;
#endif
    if (force_software || !init_gl(ctx, width, height, title)) {
        if (!force_software) fprintf(stderr, "gfx native: no usable OpenGL; drawing on the CPU instead\n");
        init_software(ctx, width, height, title);
    }

    ctx->input_method = XOpenIM(ctx->display, NULL, NULL, NULL);
    if (ctx->input_method != NULL) {
        ctx->input_context = XCreateIC(ctx->input_method, XNInputStyle, XIMPreeditNothing | XIMStatusNothing, XNClientWindow,
                                       ctx->window, XNFocusWindow, ctx->window, (void *)NULL);
    }
}

static void np_close_window(GfxPlatformBackend *self) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    for (int i = 0; i < 4; i++) {
        if (ctx->cursors[i] != 0) XFreeCursor(ctx->display, ctx->cursors[i]);
    }
    if (ctx->input_context != NULL) XDestroyIC(ctx->input_context);
    if (ctx->input_method != NULL) XCloseIM(ctx->input_method);
    if (ctx->glx_context != NULL) {
        glXMakeCurrent(ctx->display, 0, NULL);  // 0 == None (no drawable)
        glXDestroyContext(ctx->display, ctx->glx_context);
    }
    if (ctx->gc != NULL) XFreeGC(ctx->display, ctx->gc);
    if (ctx->window != 0) XDestroyWindow(ctx->display, ctx->window);
    if (ctx->colormap != 0) XFreeColormap(ctx->display, ctx->colormap);
    if (ctx->display != NULL) XCloseDisplay(ctx->display);
}

static bool np_is_window_ready(GfxPlatformBackend *self) { return platform_of(self)->ctx->window != 0; }

static bool np_events_this_frame(GfxPlatformBackend *self) { return platform_of(self)->ctx->events_this_frame; }

// Sleeps on the X connection itself, so any event wakes it at once.
static void np_wait_events(GfxPlatformBackend *self, double timeout_sec, int extra_fd) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    if (ctx->display == NULL || timeout_sec <= 0.0) return;
    if (XPending(ctx->display) > 0) return;
    const int fd = ConnectionNumber(ctx->display);
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(fd, &fds);
    if (extra_fd >= 0) FD_SET(extra_fd, &fds);
    struct timeval tv;
    tv.tv_sec = (long)timeout_sec;
    tv.tv_usec = (long)((timeout_sec - (double)tv.tv_sec) * 1e6);
    select((fd > extra_fd ? fd : extra_fd) + 1, &fds, NULL, NULL, &tv);
}

static bool np_window_should_close(GfxPlatformBackend *self) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    memset(ctx->key_pressed, 0, sizeof ctx->key_pressed);
    memset(ctx->key_repeat, 0, sizeof ctx->key_repeat);
    memset(ctx->key_released, 0, sizeof ctx->key_released);
    memset(ctx->mouse_pressed, 0, sizeof ctx->mouse_pressed);
    memset(ctx->mouse_released, 0, sizeof ctx->mouse_released);
    ctx->focus_lost = false;
    ctx->scroll_x = 0.0;
    ctx->scroll_y = 0.0;
    ctx->events_this_frame = false;
    while (XPending(ctx->display) > 0) {
        XEvent event;
        XNextEvent(ctx->display, &event);
        ctx->events_this_frame = true;
        if (ctx->input_context == NULL || XFilterEvent(&event, 0) == False) {  // 0 == None (no target window filter)
            process_event(ctx, &event);
        }
    }
    return ctx->should_close;
}

static void np_set_window_resizable(GfxPlatformBackend *self) {
    (void)self;
    // X11 windows are resizable by default (no equivalent of GLFW's
    // "create as fixed-size" hint is ever requested -- mep always
    // wants a resizable window) -- nothing to configure.
}

// One EWMH _NET_WM_STATE change request (ADD/REMOVE of up to two states).
static void send_wm_state(GfxNativeContext *ctx, long action, Atom a, Atom b) {
    XEvent event;
    memset(&event, 0, sizeof event);
    event.type = ClientMessage;
    event.xclient.window = ctx->window;
    event.xclient.message_type = ctx->net_wm_state;
    event.xclient.format = 32;
    event.xclient.data.l[0] = action;  // _NET_WM_STATE_ADD (1) / _REMOVE (0)
    event.xclient.data.l[1] = (long)a;
    event.xclient.data.l[2] = (long)b;
    event.xclient.data.l[3] = 1;  // source indication: normal application
    XSendEvent(ctx->display, RootWindow(ctx->display, ctx->screen), False, SubstructureRedirectMask | SubstructureNotifyMask,
               &event);
    XFlush(ctx->display);
}

static void np_maximize_window(GfxPlatformBackend *self) {
    // EWMH's _NET_WM_STATE change protocol: for an already-mapped
    // window, a state like "maximized" is requested via a
    // ClientMessage to the root window, not a direct property write
    // (see EWMH spec section on _NET_WM_STATE) -- the window manager
    // is what actually resizes/repositions the window in response.
    GfxNativeContext *ctx = platform_of(self)->ctx;
    send_wm_state(ctx, 1, ctx->net_wm_state_maximized_horz, ctx->net_wm_state_maximized_vert);
}

static void np_set_keyboard_focus_proxy(GfxPlatformBackend *self, bool on) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    if (ctx->display == NULL || ctx->window == 0 || on == (ctx->focus_proxy != 0)) return;
    Display *d = ctx->display;
    Window focus = 0;
    int revert = 0;
    XGetInputFocus(d, &focus, &revert);
    if (on) {
        // Off to the side of the window, so the pointer is never in it.
        XSetWindowAttributes a;
        memset(&a, 0, sizeof a);
        a.event_mask = KeyPressMask | KeyReleaseMask | FocusChangeMask;
        ctx->focus_proxy = XCreateWindow(d, ctx->window, -10, -10, 1, 1, 0, 0, InputOnly, CopyFromParent, CWEventMask, &a);
        XMapWindow(d, ctx->focus_proxy);
        if (focus == ctx->window) XSetInputFocus(d, ctx->focus_proxy, RevertToParent, CurrentTime);
    } else {
        if (focus == ctx->focus_proxy) XSetInputFocus(d, ctx->window, RevertToParent, CurrentTime);
        XDestroyWindow(d, ctx->focus_proxy);
        ctx->focus_proxy = 0;
    }
    XFlush(d);
}

static void np_set_window_fullscreen(GfxPlatformBackend *self, bool on) {
    // The same EWMH _NET_WM_STATE request as MaximizeWindow, for the
    // fullscreen state.
    GfxNativeContext *ctx = platform_of(self)->ctx;
    if (ctx->display == NULL || ctx->window == 0 || ctx->net_wm_state_fullscreen == 0) return;
    send_wm_state(ctx, on ? 1 : 0, ctx->net_wm_state_fullscreen, 0);
}

static bool np_is_window_maximized(GfxPlatformBackend *self) {
    // The read side of MaximizeWindow's EWMH protocol: the window
    // manager publishes the states it has actually applied as a list of
    // atoms in _NET_WM_STATE on the window itself, so this is a property
    // read rather than anything mep tracks -- the user maximizing with a
    // WM keybinding or a titlebar button never goes through
    // MaximizeWindow() at all.
    GfxNativeContext *ctx = platform_of(self)->ctx;
    if (ctx->display == NULL || ctx->window == 0 || ctx->net_wm_state == 0) return false;
    Atom actual_type = 0;
    int actual_format = 0;
    unsigned long count = 0, bytes_after = 0;
    unsigned char *data = NULL;
    if (XGetWindowProperty(ctx->display, ctx->window, ctx->net_wm_state, 0, 32, False, XA_ATOM, &actual_type, &actual_format,
                           &count, &bytes_after, &data) != Success) {
        return false;
    }
    bool horz = false, vert = false;
    if (data != NULL && actual_type == XA_ATOM && actual_format == 32) {
        const Atom *states = (const Atom *)(const void *)data;
        for (unsigned long i = 0; i < count; i++) {
            if (states[i] == ctx->net_wm_state_maximized_horz) horz = true;
            if (states[i] == ctx->net_wm_state_maximized_vert) vert = true;
        }
    }
    if (data != NULL) XFree(data);
    // Both axes: a window maximized on one axis only (some WMs offer
    // that) is a size the user chose, not the "maximized" state whose
    // size must not be persisted as a restore size.
    return horz && vert;
}

static void np_set_target_fps(GfxPlatformBackend *self, int fps) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    const int capped = fps > 0 ? fps : 0;
    if (capped != ctx->target_fps) ctx->frame_deadline = -1.0;  // restart pacing, don't inherit a stale deadline
    ctx->target_fps = capped;
}

static int np_get_screen_width(GfxPlatformBackend *self) {
    int w = 0, h = 0;
    gfx_native_context_framebuffer_size(platform_of(self)->ctx, &w, &h);
    return w;
}

static int np_get_screen_height(GfxPlatformBackend *self) {
    int w = 0, h = 0;
    gfx_native_context_framebuffer_size(platform_of(self)->ctx, &w, &h);
    return h;
}

static double np_get_time(GfxPlatformBackend *self) {
    (void)self;
    static int64_t start = -1;
    const int64_t now = time_monotonic_ns();
    if (start < 0) start = now;
    return (double)(now - start) / 1e9;
}

static float np_get_frame_time(GfxPlatformBackend *self) {
    NativePlatform *p = platform_of(self);
    const double now = np_get_time(self);
    const float dt = (float)(now - p->last_frame_time);
    p->last_frame_time = now;
    return dt;
}

static void np_set_exit_key(GfxPlatformBackend *self, GfxKey key) { platform_of(self)->ctx->exit_key = key; }

static char *np_get_clipboard_text(GfxPlatformBackend *self, size_t *out_len) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    Display *display = ctx->display;
    const Window window = ctx->window;
    *out_len = 0;
    XDeleteProperty(display, window, ctx->clipboard_property_atom);
    XConvertSelection(display, ctx->clipboard_atom, ctx->utf8_string_atom, ctx->clipboard_property_atom, window, CurrentTime);
    XFlush(display);

    const int fd = ConnectionNumber(display);
    const int64_t deadline = time_monotonic_ns() + 1000 * (int64_t)1000000;
    while (time_monotonic_ns() < deadline) {
        while (XPending(display) > 0) {
            XEvent event;
            XNextEvent(display, &event);
            if (event.type == SelectionNotify && event.xselection.requestor == window &&
                event.xselection.selection == ctx->clipboard_atom) {
                if (event.xselection.property == 0) return xstrndup("", 0);  // 0 == None: owner refused/no owner
                Atom actual_type;
                int actual_format;
                unsigned long nitems, bytes_after;
                unsigned char *data = NULL;
                XGetWindowProperty(display, window, ctx->clipboard_property_atom, 0, 1L << 24, False, AnyPropertyType,
                                   &actual_type, &actual_format, &nitems, &bytes_after, &data);
                char *result;
                if (data != NULL) {
                    result = xstrndup((const char *)data, nitems);
                    *out_len = nitems;
                    XFree(data);
                } else {
                    result = xstrndup("", 0);
                }
                XDeleteProperty(display, window, ctx->clipboard_property_atom);
                return result;
            }
            process_event(ctx, &event);
        }
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(fd, &fds);
        struct timeval tv = {0, 20000};
        select(fd + 1, &fds, NULL, NULL, &tv);
    }
    return xstrndup("", 0);  // timed out -- no CLIPBOARD owner responded
}

static void np_set_clipboard_text(GfxPlatformBackend *self, const char *text, size_t text_len) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    StrView v = {text, text_len};
    str_set(&ctx->clipboard_text, v);
    XSetSelectionOwner(ctx->display, ctx->clipboard_atom, ctx->window, CurrentTime);
}

static void np_set_mouse_cursor(GfxPlatformBackend *self, GfxMouseCursor cursor) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    const int index = (int)cursor;
    if (ctx->cursors[index] == 0) {
        unsigned int shape = XC_left_ptr;
        switch (cursor) {
            case GFX_MOUSE_CURSOR_DEFAULT: shape = XC_left_ptr; break;
            case GFX_MOUSE_CURSOR_POINTING_HAND: shape = XC_hand2; break;
            case GFX_MOUSE_CURSOR_RESIZE_EW: shape = XC_sb_h_double_arrow; break;
            case GFX_MOUSE_CURSOR_RESIZE_NS: shape = XC_sb_v_double_arrow; break;
        }
        ctx->cursors[index] = XCreateFontCursor(ctx->display, shape);
    }
    XDefineCursor(ctx->display, ctx->window, ctx->cursors[index]);
}

static void *np_get_native_window_handle(GfxPlatformBackend *self) { return &platform_of(self)->ctx->window_handle; }

static void np_set_trace_log_callback(GfxPlatformBackend *self, GfxTraceLogCallback callback) {
    (void)self;
    (void)callback;
    // No built-in internal-diagnostic log stream to redirect here
    // (same as the GLFW-era backend this replaced) -- main.c's
    // trace log file is still opened; it just stays
    // empty under this backend, which is accurate.
}

static const GfxPlatformBackendOps kPlatformOps = {
    np_init_window,
    np_close_window,
    np_is_window_ready,
    np_window_should_close,
    np_set_window_resizable,
    np_maximize_window,
    np_is_window_maximized,
    np_set_window_fullscreen,
    NULL,  // supports_window_title_bar_toggle: no
    NULL,  // is_window_title_bar_visible: yes
    NULL,  // set_window_title_bar_visible: no-op
    np_set_keyboard_focus_proxy,
    np_set_target_fps,
    np_events_this_frame,
    np_wait_events,
    np_get_screen_width,
    np_get_screen_height,
    np_get_time,
    np_get_frame_time,
    np_set_exit_key,
    np_get_clipboard_text,
    np_set_clipboard_text,
    np_set_mouse_cursor,
    np_get_native_window_handle,
    np_set_trace_log_callback,
};

GfxPlatformBackend *gfx_native_platform_new(GfxNativeContext *ctx) {
    NativePlatform *p = (NativePlatform *)xcalloc(1, sizeof *p);
    p->base.ops = &kPlatformOps;
    p->ctx = ctx;
    return &p->base;
}

// -- Input --------------------------------------------------------------

typedef struct NativeInput {
    GfxInputBackend base;
    GfxNativeContext *ctx;
} NativeInput;

static GfxNativeContext *input_ctx(GfxInputBackend *b) { return ((NativeInput *)(void *)b)->ctx; }

static bool in_range(GfxKey key) { return key > GFX_KEY_NONE && key <= GFX_KEY_UP; }

static int mouse_index(GfxMouseButton b) {
    switch (b) {
        case GFX_MOUSE_BUTTON_LEFT: return 0;
        case GFX_MOUSE_BUTTON_RIGHT: return 1;
        case GFX_MOUSE_BUTTON_MIDDLE: return 2;
    }
    return 0;
}

static bool ni_is_key_pressed(GfxInputBackend *self, GfxKey key) { return in_range(key) && input_ctx(self)->key_pressed[(int)key]; }

static bool ni_is_key_pressed_repeat(GfxInputBackend *self, GfxKey key) {
    GfxNativeContext *ctx = input_ctx(self);
    return in_range(key) && (ctx->key_pressed[(int)key] || ctx->key_repeat[(int)key]);
}

static bool ni_get_key_repeat_rate(GfxInputBackend *self, double *delay_sec, double *interval_sec) {
    GfxNativeContext *ctx = input_ctx(self);
    const double kRepeatRateRequerySec = 1.0;
    const double now = monotonic_seconds();
    if (ctx->display != NULL && (ctx->repeat_rate_queried_at < 0.0 || (now - ctx->repeat_rate_queried_at) >= kRepeatRateRequerySec)) {
        ctx->repeat_rate_queried_at = now;
        unsigned int delay_ms = 0;
        unsigned int interval_ms = 0;
        // Same values `xset r rate <delay> <rate>` sets and `xset q`
        // prints back as "auto repeat delay"/"repeat rate" -- note
        // the second one X reports here is a per-repeat *interval* in
        // ms, not the repeats-per-second figure xset takes.
        if (XkbGetAutoRepeatRate(ctx->display, XkbUseCoreKbd, &delay_ms, &interval_ms) == True && delay_ms > 0 &&
            interval_ms > 0) {
            ctx->repeat_delay_sec = (double)delay_ms / 1000.0;
            ctx->repeat_interval_sec = (double)interval_ms / 1000.0;
        } else {
            ctx->repeat_delay_sec = -1.0;
            ctx->repeat_interval_sec = -1.0;
        }
    }
    if (ctx->repeat_delay_sec <= 0.0 || ctx->repeat_interval_sec <= 0.0) return false;
    if (delay_sec != NULL) *delay_sec = ctx->repeat_delay_sec;
    if (interval_sec != NULL) *interval_sec = ctx->repeat_interval_sec;
    return true;
}

static bool ni_is_key_down(GfxInputBackend *self, GfxKey key) { return in_range(key) && input_ctx(self)->key_down[(int)key]; }

static bool ni_is_key_released(GfxInputBackend *self, GfxKey key) {
    return in_range(key) && input_ctx(self)->key_released[(int)key];
}

static GfxKey ni_get_key_pressed(GfxInputBackend *self) {
    unsigned int idx;
    if (!queue_pop(&input_ctx(self)->key_queue, &idx)) return GFX_KEY_NONE;
    return (GfxKey)idx;
}

static int ni_get_char_pressed(GfxInputBackend *self) {
    unsigned int cp;
    if (!queue_pop(&input_ctx(self)->char_queue, &cp)) return 0;
    return (int)cp;
}

static bool ni_window_focus_lost_this_frame(GfxInputBackend *self) { return input_ctx(self)->focus_lost; }

static bool ni_is_mouse_button_pressed(GfxInputBackend *self, GfxMouseButton b) {
    return input_ctx(self)->mouse_pressed[mouse_index(b)];
}

static bool ni_is_mouse_button_down(GfxInputBackend *self, GfxMouseButton b) { return input_ctx(self)->mouse_down[mouse_index(b)]; }

static bool ni_is_mouse_button_released(GfxInputBackend *self, GfxMouseButton b) {
    return input_ctx(self)->mouse_released[mouse_index(b)];
}

static GfxVector2 ni_get_mouse_position(GfxInputBackend *self) {
    GfxVector2 v = {(float)input_ctx(self)->mouse_x, (float)input_ctx(self)->mouse_y};
    return v;
}

static GfxVector2 ni_get_mouse_wheel_move_v(GfxInputBackend *self) {
    GfxVector2 v = {(float)input_ctx(self)->scroll_x, (float)input_ctx(self)->scroll_y};
    return v;
}

static const GfxInputBackendOps kInputOps = {
    ni_is_key_pressed,
    ni_is_key_pressed_repeat,
    ni_get_key_repeat_rate,
    ni_is_key_down,
    ni_is_key_released,
    ni_get_key_pressed,
    ni_get_char_pressed,
    ni_window_focus_lost_this_frame,
    ni_is_mouse_button_pressed,
    ni_is_mouse_button_down,
    ni_is_mouse_button_released,
    ni_get_mouse_position,
    ni_get_mouse_wheel_move_v,
};

GfxInputBackend *gfx_native_input_new(GfxNativeContext *ctx) {
    NativeInput *in = (NativeInput *)xcalloc(1, sizeof *in);
    in->base.ops = &kInputOps;
    in->ctx = ctx;
    return &in->base;
}
