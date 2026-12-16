// Emscripten/wasm-only implementation of the native context, platform and
// input backends, written directly against the browser through
// emscripten/html5.h (DOM keyboard/mouse/wheel/touch/focus/resize events) and
// emscripten_webgl_create_context (a WebGL 2 context on the page's
// #canvas). Native desktop builds use backend_native.c (X11/GLX),
// backend_native_macos.m (Cocoa) or backend_native_win32.c instead;
// CMakeLists.txt selects this file only `if(EMSCRIPTEN)`.
//
// This replaced backend_native_emscripten_glfw.cpp, which reached the
// same browser APIs through Emscripten's GLFW emulation (`-sUSE_GLFW=3`,
// DEPENDENCY_REMOVAL_PLAN.md Phase 8). Behaviour follows what that shim
// did, with these deliberate differences:
//
//  * The canvas' drawing buffer follows its CSS size (one buffer pixel per
//    CSS pixel -- devicePixelRatio is ignored, exactly as the GLFW shim
//    did without GLFW_SCALE_TO_MONITOR). The shim instead kept the buffer
//    at InitWindow's 1000x650 and let CSS stretch it over the page.
//  * Per-frame edge state (pressed/repeat/released, wheel, focus lost) is
//    cleared after every main-loop iteration. The GLFW file cleared it in
//    WindowShouldClose(), which the wasm main loop never calls, so a key
//    once pressed stayed "pressed" for good.
//  * Right-hand modifiers report as Right*, not Left* (the DOM tells them
//    apart by location); window blur releases held keys and reports
//    WindowFocusLostThisFrame(); only keys gfx::Key knows are queued for
//    GetKeyPressed (the shim queued unknown ones too, which came back as
//    Key::None and ended a caller's drain loop early).
//  * The mouse cursor shape and the clipboard work (the shim's were
//    no-ops); the clipboard shares the editor's window.__mepClipboardText
//    cache, since a browser can't read the clipboard synchronously.

#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>
#include <emscripten/html5_webgl.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "gfx/backend_native_internal.h"
#include "gfx/gl_loader.h"

static const char *const kCanvas = "#canvas";
enum {
    kKeyCount = (int)GFX_KEY_UP + 1,
    // Bounded so a mode that never drains GetKeyPressed/GetCharPressed can't
    // grow these without limit (same bound as the native backends).
    kMaxQueuedEvents = 32,
};
static const unsigned int kDomKeyLocationRight = 2;  // KeyboardEvent.location

// DOM KeyboardEvent.keyCode -> GfxKey. Covers every key the GLFW backend's
// MapKey/UnmapKey pair did, using the keyCodes Emscripten's GLFW shim
// (libglfw.js DOMToGLFWKeyCode) recognised for them, including Firefox's
// own codes for '-' (173) and '=' (61) and its Meta (224). Enter on the
// numpad stays Enter (location is ignored there), as with the shim, since
// most of mep checks Enter alone.
static GfxKey key_from_dom(unsigned int key_code, unsigned int location) {
    if (key_code >= 0x41 && key_code <= 0x5A) return (GfxKey)((int)GFX_KEY_A + (int)(key_code - 0x41));
    if (key_code >= 0x30 && key_code <= 0x39) return (GfxKey)((int)GFX_KEY_ZERO + (int)(key_code - 0x30));
    const bool right = location == kDomKeyLocationRight;
    switch (key_code) {
        case 0x08: return GFX_KEY_BACKSPACE;
        case 0x09: return GFX_KEY_TAB;
        case 0x0D: return GFX_KEY_ENTER;
        case 0x10: return right ? GFX_KEY_RIGHT_SHIFT : GFX_KEY_LEFT_SHIFT;
        case 0x11: return right ? GFX_KEY_RIGHT_CONTROL : GFX_KEY_LEFT_CONTROL;
        case 0x12: return right ? GFX_KEY_RIGHT_ALT : GFX_KEY_LEFT_ALT;
        case 0x1B: return GFX_KEY_ESCAPE;
        case 0x20: return GFX_KEY_SPACE;
        case 0x21: return GFX_KEY_PAGE_UP;
        case 0x22: return GFX_KEY_PAGE_DOWN;
        case 0x23: return GFX_KEY_END;
        case 0x24: return GFX_KEY_HOME;
        case 0x25: return GFX_KEY_LEFT;
        case 0x26: return GFX_KEY_UP;
        case 0x27: return GFX_KEY_RIGHT;
        case 0x28: return GFX_KEY_DOWN;
        case 0x2D: return GFX_KEY_INSERT;
        case 0x2E: return GFX_KEY_DELETE;
        case 0x3D: return GFX_KEY_EQUAL;  // Firefox
        case 0xBB: return GFX_KEY_EQUAL;
        case 0xAD: return GFX_KEY_MINUS;  // Firefox
        case 0xBD: return GFX_KEY_MINUS;
        case 0xDB: return GFX_KEY_LEFT_BRACKET;
        case 0xDC: return GFX_KEY_BACKSLASH;
        case 0xDD: return GFX_KEY_RIGHT_BRACKET;
        case 0x5B: return right ? GFX_KEY_RIGHT_SUPER : GFX_KEY_LEFT_SUPER;  // Win / left Cmd (Chrome)
        case 0x5C: return GFX_KEY_RIGHT_SUPER;                                // right Win
        case 0x5D: return right ? GFX_KEY_RIGHT_SUPER : GFX_KEY_NONE;        // right Cmd (Chrome); else the Menu key
        case 0xE0: return right ? GFX_KEY_RIGHT_SUPER : GFX_KEY_LEFT_SUPER;  // Meta (Firefox)
        default: return GFX_KEY_NONE;
    }
}

static bool is_modifier_key(GfxKey k) {
    switch (k) {
        case GFX_KEY_LEFT_SHIFT:
        case GFX_KEY_RIGHT_SHIFT:
        case GFX_KEY_LEFT_CONTROL:
        case GFX_KEY_RIGHT_CONTROL:
        case GFX_KEY_LEFT_ALT:
        case GFX_KEY_RIGHT_ALT:
        case GFX_KEY_LEFT_SUPER:
        case GFX_KEY_RIGHT_SUPER: return true;
        default: return false;
    }
}

static int mouse_button_index(GfxMouseButton b) {
    switch (b) {
        case GFX_MOUSE_BUTTON_LEFT: return 0;
        case GFX_MOUSE_BUTTON_RIGHT: return 1;
        case GFX_MOUSE_BUTTON_MIDDLE: return 2;
    }
    return 0;
}

// DOM MouseEvent.button -> mouse_button_index order; -1 for back/forward
// and anything else gfx has no button for.
static int mouse_index_from_dom(unsigned short button) {
    switch (button) {
        case 0: return 0;  // primary
        case 1: return 2;  // auxiliary (middle)
        case 2: return 1;  // secondary (right)
        default: return -1;
    }
}

// A FIFO of at most kMaxQueuedEvents values (std::deque before).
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

// -- Per-window input state ------------------------------------------------
//
// DOM events arrive between main-loop iterations (the browser runs them
// while mep is idle waiting for the next requestAnimationFrame), so the
// callbacks below write straight into this state, the frame that follows
// reads it, and mep_html5_end_frame() -- registered as an Emscripten
// post-main-loop hook -- clears the one-frame edges once that frame is
// done. That is the same "events since the last frame are visible for
// exactly one frame" contract the native backends get from polling at
// the top of a frame.
struct GfxNativeContext {
    bool ready;
    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE gl;
    int fb_w, fb_h;              // canvas drawing-buffer size
    int fallback_w, fallback_h;  // InitWindow's size, for a canvas with no CSS box
    double start_ms;
    bool should_close;
    GfxKey exit_key;
    int target_fps;
    void (*flush_2d)(void *user);  // gfx_native_context_flush_2d
    void *flush_2d_user;
    void (*flush_2d_free)(void *user);

    bool key_down[kKeyCount];
    bool key_pressed[kKeyCount];
    bool key_repeat[kKeyCount];
    bool key_released[kKeyCount];
    EventQueue key_queue;   // GfxKey ordinals, drained by GetKeyPressed
    EventQueue char_queue;  // Unicode codepoints, drained by GetCharPressed
    bool focus_lost;

    bool mouse_down[3];
    bool mouse_pressed[3];
    bool mouse_released[3];
    double mouse_x, mouse_y;
    double scroll_x, scroll_y;
    int primary_touch;  // DOM Touch.identifier driving the emulated left button
    int cursor;         // last GfxMouseCursor applied, -1 = never set
};

static GfxNativeContext *g_ctx = NULL;  // for the post-main-loop hook (one canvas per page)

// --- JS glue ------------------------------------------------------------

EM_JS_DEPS(mep_gfx_html5, "$registerPostMainLoop,$stringToNewUTF8,$UTF8ToString");

EM_JS(void, mep_html5_install_frame_hook, (void), {
    registerPostMainLoop(function() { _mep_html5_end_frame(); });
});

// Canvas position in the viewport (CSS px). The canvas normally fills the
// page from (0, 0), but a host page may place it anywhere.
EM_JS(double, mep_html5_canvas_left, (void), {
    var c = document.querySelector("#canvas");
    return c ? c.getBoundingClientRect().left : 0;
});
EM_JS(double, mep_html5_canvas_top, (void), {
    var c = document.querySelector("#canvas");
    return c ? c.getBoundingClientRect().top : 0;
});

EM_JS(void, mep_html5_set_cursor, (const char *name), {
    var c = document.querySelector("#canvas");
    if (c) c.style.cursor = UTF8ToString(name);
});

// Same cache the editor's mep_js_clipboard_* bridge keeps (see the comment
// in src/pure_c/editor_impl_1.c): writes go to the cache and to navigator.clipboard; reads return
// the cache and kick off a readText() whose result serves the next read.
EM_JS(void, mep_html5_clipboard_write, (const char *text_ptr), {
    var text = UTF8ToString(text_ptr);
    window.__mepClipboardText = text;
    try {
        if (navigator.clipboard && navigator.clipboard.writeText) navigator.clipboard.writeText(text).catch(function() {});
    } catch (e) {}
});
EM_JS(char *, mep_html5_clipboard_read, (void), {
    try {
        if (navigator.clipboard && navigator.clipboard.readText) {
            navigator.clipboard.readText().then(function(t) { if (t) window.__mepClipboardText = t; }, function() {});
        }
    } catch (e) {}
    return stringToNewUTF8(window.__mepClipboardText || "");
});

// --- Canvas sizing --------------------------------------------------------

// Sizes the drawing buffer to the canvas' CSS box (1:1, see the top
// comment), or to InitWindow's size when the canvas has no box yet.
static void sync_canvas_size(GfxNativeContext *ctx) {
    double css_w = 0.0, css_h = 0.0;
    emscripten_get_element_css_size(kCanvas, &css_w, &css_h);
    int w = (int)floor(css_w);
    int h = (int)floor(css_h);
    if (w <= 0 || h <= 0) {
        w = ctx->fallback_w;
        h = ctx->fallback_h;
    }
    int cur_w = 0, cur_h = 0;
    emscripten_get_canvas_element_size(kCanvas, &cur_w, &cur_h);
    if (cur_w != w || cur_h != h) emscripten_set_canvas_element_size(kCanvas, w, h);
    ctx->fb_w = w;
    ctx->fb_h = h;
}

// Viewport (client) coordinates -> drawing-buffer pixels.
static void set_mouse_from_client(GfxNativeContext *ctx, double client_x, double client_y) {
    double css_w = 0.0, css_h = 0.0;
    emscripten_get_element_css_size(kCanvas, &css_w, &css_h);
    const double sx = css_w > 0.0 ? (double)ctx->fb_w / css_w : 1.0;
    const double sy = css_h > 0.0 ? (double)ctx->fb_h / css_h : 1.0;
    ctx->mouse_x = (client_x - mep_html5_canvas_left()) * sx;
    ctx->mouse_y = (client_y - mep_html5_canvas_top()) * sy;
}

// --- Keyboard -------------------------------------------------------------

static void release_all_keys(GfxNativeContext *ctx) {
    for (int i = 0; i < kKeyCount; i++) {
        if (ctx->key_down[i]) ctx->key_released[i] = true;
        ctx->key_down[i] = false;
    }
}

static bool on_key_down(int type, const EmscriptenKeyboardEvent *e, void *user) {
    (void)type;
    GfxNativeContext *ctx = (GfxNativeContext *)user;
    const GfxKey k = key_from_dom(e->keyCode, e->location);
    if (k != GFX_KEY_NONE) {
        const int idx = (int)k;
        if (ctx->key_down[idx]) {
            ctx->key_repeat[idx] = true;  // auto-repeat: still held from an earlier keydown
        } else {
            ctx->key_down[idx] = true;
            ctx->key_pressed[idx] = true;
            queue_push(&ctx->key_queue, (unsigned int)idx);
            if (ctx->exit_key != GFX_KEY_NONE && k == ctx->exit_key) ctx->should_close = true;
        }
    }
    // Returning true calls preventDefault(), which also suppresses the
    // keypress that would carry this key's character -- so only for keys
    // whose browser default would get in the way and that type nothing:
    // Backspace (history back in some browsers) and Tab (focus moves off
    // the canvas) as the GLFW shim did, the scrolling keys, and
    // Ctrl/Cmd/Alt chords, which mep binds itself (web/shell.html's
    // capture listener does the same for hosts that load this page).
    switch (k) {
        case GFX_KEY_BACKSPACE:
        case GFX_KEY_TAB:
        case GFX_KEY_UP:
        case GFX_KEY_DOWN:
        case GFX_KEY_LEFT:
        case GFX_KEY_RIGHT:
        case GFX_KEY_PAGE_UP:
        case GFX_KEY_PAGE_DOWN:
        case GFX_KEY_HOME:
        case GFX_KEY_END: return true;
        default: break;
    }
    if ((e->ctrlKey || e->metaKey || e->altKey) && !is_modifier_key(k) && strcmp(e->key, "Shift") != 0 && strcmp(e->key, "Control") != 0 &&
        strcmp(e->key, "Meta") != 0 && strcmp(e->key, "Alt") != 0) {
        return true;
    }
    return false;
}

static bool on_key_up(int type, const EmscriptenKeyboardEvent *e, void *user) {
    (void)type;
    GfxNativeContext *ctx = (GfxNativeContext *)user;
    const GfxKey k = key_from_dom(e->keyCode, e->location);
    if (k == GFX_KEY_NONE) return false;
    const int idx = (int)k;
    ctx->key_down[idx] = false;
    ctx->key_released[idx] = true;
    return false;
}

// Text input. keypress is the one DOM event carrying the typed character
// as a code point (what the GLFW shim used too), with the same filters:
// nothing under Ctrl/Cmd (those are commands) and no control characters
// (Enter/Backspace/Escape/Tab arrive through the key state instead).
// Consumed characters get preventDefault so the browser doesn't also act
// on them -- Firefox's '/' and '\'' quick-find bar, Space scrolling.
static bool on_key_press(int type, const EmscriptenKeyboardEvent *e, void *user) {
    (void)type;
    GfxNativeContext *ctx = (GfxNativeContext *)user;
    if (e->ctrlKey || e->metaKey) return false;
    const unsigned int cp = e->charCode;
    if (cp < 0x20) return false;
    queue_push(&ctx->char_queue, cp);
    return true;
}

static bool on_blur(int type, const EmscriptenFocusEvent *e, void *user) {
    (void)type;
    (void)e;
    GfxNativeContext *ctx = (GfxNativeContext *)user;
    // The window lost the keyboard: no keyup will arrive for anything held
    // (Cmd/Alt-Tab is the usual case), so release it all now, as the GLFW
    // shim's onBlur did, and say so for WindowFocusLostThisFrame.
    release_all_keys(ctx);
    ctx->focus_lost = true;
    return false;
}

// --- Mouse / wheel / touch --------------------------------------------------

static bool on_mouse_down(int type, const EmscriptenMouseEvent *e, void *user) {
    (void)type;
    GfxNativeContext *ctx = (GfxNativeContext *)user;
    set_mouse_from_client(ctx, (double)e->clientX, (double)e->clientY);
    const int idx = mouse_index_from_dom(e->button);
    if (idx < 0) return false;
    ctx->mouse_down[idx] = true;
    ctx->mouse_pressed[idx] = true;
    // Middle-button default is autoscroll (Windows/Linux browsers), which
    // would fight mep's own middle-drag panning.
    return idx == 2;
}

// Registered on the window rather than the canvas, so a drag that leaves
// the canvas still tracks and still sees its release.
static bool on_mouse_up(int type, const EmscriptenMouseEvent *e, void *user) {
    (void)type;
    GfxNativeContext *ctx = (GfxNativeContext *)user;
    set_mouse_from_client(ctx, (double)e->clientX, (double)e->clientY);
    const int idx = mouse_index_from_dom(e->button);
    if (idx < 0 || !ctx->mouse_down[idx]) return false;
    ctx->mouse_down[idx] = false;
    ctx->mouse_released[idx] = true;
    return false;
}

static bool on_mouse_move(int type, const EmscriptenMouseEvent *e, void *user) {
    (void)type;
    set_mouse_from_client((GfxNativeContext *)user, (double)e->clientX, (double)e->clientY);
    return false;
}

// Wheel units match the GLFW shim's: a DOM_DELTA_PIXEL event is 100 px per
// step, a DOM_DELTA_LINE one 3 lines per step, a page 80 steps; any
// non-zero movement counts as at least one step; y is negated so wheel-down
// is negative (GLFW's convention, which the editor's wheel code assumes).
// x keeps the DOM sign (positive = right, as the X11 backend reports it)
// but now in the same steps -- the shim passed raw pixels for x.
static double wheel_steps(double delta, unsigned int mode) {
    switch (mode) {
        case DOM_DELTA_PIXEL: delta /= 100.0; break;
        case DOM_DELTA_LINE: delta /= 3.0; break;
        case DOM_DELTA_PAGE: delta *= 80.0; break;
        default: break;
    }
    if (delta == 0.0) return 0.0;
    return delta > 0.0 ? fmax(delta, 1.0) : fmin(delta, -1.0);
}

static bool on_wheel(int type, const EmscriptenWheelEvent *e, void *user) {
    (void)type;
    GfxNativeContext *ctx = (GfxNativeContext *)user;
    ctx->scroll_y += -wheel_steps(e->deltaY, e->deltaMode);
    ctx->scroll_x += wheel_steps(e->deltaX, e->deltaMode);
    return true;  // the page itself must not scroll
}

// One touch at a time drives the left button, as in the GLFW shim; the
// browser's own touch gestures (and the mouse events it would synthesise
// from them) are suppressed.
static bool on_touch(int type, const EmscriptenTouchEvent *e, void *user) {
    GfxNativeContext *ctx = (GfxNativeContext *)user;
    for (int i = 0; i < e->numTouches; i++) {
        const EmscriptenTouchPoint *t = &e->touches[i];
        if (!t->isChanged) continue;
        if (type == EMSCRIPTEN_EVENT_TOUCHSTART) {
            if (ctx->primary_touch >= 0 || !t->onTarget) continue;
            ctx->primary_touch = t->identifier;
            set_mouse_from_client(ctx, (double)t->clientX, (double)t->clientY);
            ctx->mouse_down[0] = true;
            ctx->mouse_pressed[0] = true;
        } else if (t->identifier == ctx->primary_touch) {
            set_mouse_from_client(ctx, (double)t->clientX, (double)t->clientY);
            if (type == EMSCRIPTEN_EVENT_TOUCHEND || type == EMSCRIPTEN_EVENT_TOUCHCANCEL) {
                ctx->primary_touch = -1;
                ctx->mouse_down[0] = false;
                ctx->mouse_released[0] = true;
            }
        }
    }
    return true;
}

static bool on_resize(int type, const EmscriptenUiEvent *e, void *user) {
    (void)type;
    (void)e;
    sync_canvas_size((GfxNativeContext *)user);
    return false;
}

// Runs after every main-loop iteration (see GfxNativeContext's comment).
EMSCRIPTEN_KEEPALIVE void mep_html5_end_frame(void) {
    GfxNativeContext *ctx = g_ctx;
    if (ctx == NULL || !ctx->ready) return;
    memset(ctx->key_pressed, 0, sizeof ctx->key_pressed);
    memset(ctx->key_repeat, 0, sizeof ctx->key_repeat);
    memset(ctx->key_released, 0, sizeof ctx->key_released);
    memset(ctx->mouse_pressed, 0, sizeof ctx->mouse_pressed);
    memset(ctx->mouse_released, 0, sizeof ctx->mouse_released);
    ctx->scroll_x = 0.0;
    ctx->scroll_y = 0.0;
    ctx->focus_lost = false;
    // Catches canvas CSS size changes that come without a window resize
    // (a host page re-laying itself out).
    sync_canvas_size(ctx);
}

GfxNativeContext *gfx_native_context_new(void) {
    GfxNativeContext *ctx = (GfxNativeContext *)xcalloc(1, sizeof *ctx);
    ctx->exit_key = GFX_KEY_NONE;
    ctx->primary_touch = -1;
    ctx->cursor = -1;
    return ctx;
}

// The browser has no CPU fallback renderer to switch to (WebGL 2 or nothing).
void gfx_native_context_set_on_software(GfxNativeContext *ctx, void (*fn)(void *user), void *user) {
    (void)ctx;
    (void)fn;
    (void)user;
}

void gfx_native_context_framebuffer_size(GfxNativeContext *ctx, int *w, int *h) {
    *w = ctx->fb_w;
    *h = ctx->fb_h;
}

// The browser presents the WebGL drawing buffer by itself when the frame's
// callback returns; there is nothing to swap.
void gfx_native_context_swap_buffers(GfxNativeContext *ctx) { (void)ctx; }

void gfx_native_context_flush_2d(GfxNativeContext *ctx) {
    if (ctx && ctx->flush_2d) ctx->flush_2d(ctx->flush_2d_user);
}

void gfx_native_context_set_flush_2d(GfxNativeContext *ctx, void (*fn)(void *user), void *user, void (*free_user)(void *user)) {
    if (ctx->flush_2d_free) ctx->flush_2d_free(ctx->flush_2d_user);
    ctx->flush_2d = fn;
    ctx->flush_2d_user = user;
    ctx->flush_2d_free = free_user;
}

// -- Platform ---------------------------------------------------------------

typedef struct NativePlatform {
    GfxPlatformBackend base;
    GfxNativeContext *ctx;
    double last_frame_time;
} NativePlatform;

static NativePlatform *platform_of(GfxPlatformBackend *b) { return (NativePlatform *)(void *)b; }

static void *get_proc_address(const char *name) { return emscripten_webgl_get_proc_address(name); }

static void np_init_window(GfxPlatformBackend *self, int width, int height, const char *title) {
    (void)title;
    GfxNativeContext *ctx = platform_of(self)->ctx;
    ctx->fallback_w = width;
    ctx->fallback_h = height;
    sync_canvas_size(ctx);

    // WebGL 2 (GLES 3.0) -- what the GLFW backend's "3.3 core" hint got
    // with -sMAX_WEBGL_VERSION=2, and what gl_shader.c's "#version 300 es"
    // shaders need. Attributes match the GLFW shim's defaults: 8-bit
    // alpha, 24-bit depth, 8-bit stencil, no MSAA.
    EmscriptenWebGLContextAttributes attrs;
    emscripten_webgl_init_context_attributes(&attrs);
    attrs.majorVersion = 2;
    attrs.minorVersion = 0;
    attrs.alpha = true;
    attrs.depth = true;
    attrs.stencil = true;
    attrs.antialias = false;
    attrs.premultipliedAlpha = true;
    attrs.preserveDrawingBuffer = false;
    attrs.enableExtensionsByDefault = true;
    ctx->gl = emscripten_webgl_create_context(kCanvas, &attrs);
    if (ctx->gl <= 0) {
        fprintf(stderr, "gfx native: emscripten_webgl_create_context (WebGL 2) failed: %d\n", (int)ctx->gl);
        abort();
    }
    emscripten_webgl_make_context_current(ctx->gl);
    if (!gfxgl_load_functions(get_proc_address)) {
        fprintf(stderr, "gfx native: LoadGLFunctions failed\n");
        abort();
    }

    // Keyboard on the window in the capture phase, like the GLFW shim:
    // the canvas never holds DOM focus in a way that matters.
    const char *win = EMSCRIPTEN_EVENT_TARGET_WINDOW;
    emscripten_set_keydown_callback(win, ctx, true, on_key_down);
    emscripten_set_keyup_callback(win, ctx, true, on_key_up);
    emscripten_set_keypress_callback(win, ctx, true, on_key_press);
    emscripten_set_blur_callback(win, ctx, true, on_blur);
    emscripten_set_mousedown_callback(kCanvas, ctx, true, on_mouse_down);
    emscripten_set_mouseup_callback(win, ctx, true, on_mouse_up);
    emscripten_set_mousemove_callback(win, ctx, true, on_mouse_move);
    emscripten_set_wheel_callback(kCanvas, ctx, true, on_wheel);
    emscripten_set_touchstart_callback(kCanvas, ctx, true, on_touch);
    emscripten_set_touchmove_callback(kCanvas, ctx, true, on_touch);
    emscripten_set_touchend_callback(kCanvas, ctx, true, on_touch);
    emscripten_set_touchcancel_callback(kCanvas, ctx, true, on_touch);
    emscripten_set_resize_callback(win, ctx, false, on_resize);

    g_ctx = ctx;
    mep_html5_install_frame_hook();
    ctx->ready = true;
}

static void np_close_window(GfxPlatformBackend *self) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    emscripten_html5_remove_all_event_listeners();
    if (ctx->gl > 0) emscripten_webgl_destroy_context(ctx->gl);
    ctx->gl = 0;
    ctx->ready = false;
    g_ctx = NULL;
}

static bool np_is_window_ready(GfxPlatformBackend *self) { return platform_of(self)->ctx->ready; }

// Not a poll point here (see GfxNativeContext): events land between
// frames on their own and mep_html5_end_frame clears the edges.
static bool np_window_should_close(GfxPlatformBackend *self) { return platform_of(self)->ctx->should_close; }

// A canvas has no window-manager state: always "resizable" (it follows
// its CSS box), never maximized.
static void np_set_window_resizable(GfxPlatformBackend *self) { (void)self; }
static void np_maximize_window(GfxPlatformBackend *self) { (void)self; }
static bool np_is_window_maximized(GfxPlatformBackend *self) {
    (void)self;
    return false;
}

// Stored only: the browser paces the main loop with
// requestAnimationFrame (main.c's emscripten_set_main_loop(..., 0, 0)).
static void np_set_target_fps(GfxPlatformBackend *self, int fps) { platform_of(self)->ctx->target_fps = fps; }
static int np_get_screen_width(GfxPlatformBackend *self) { return platform_of(self)->ctx->fb_w; }
static int np_get_screen_height(GfxPlatformBackend *self) { return platform_of(self)->ctx->fb_h; }
static double np_get_time(GfxPlatformBackend *self) { return (emscripten_get_now() - platform_of(self)->ctx->start_ms) / 1000.0; }

static float np_get_frame_time(GfxPlatformBackend *self) {
    NativePlatform *p = platform_of(self);
    const double now = np_get_time(self);
    const float dt = (float)(now - p->last_frame_time);
    p->last_frame_time = now;
    return dt;
}

static void np_set_exit_key(GfxPlatformBackend *self, GfxKey key) { platform_of(self)->ctx->exit_key = key; }

static char *np_get_clipboard_text(GfxPlatformBackend *self, size_t *out_len) {
    (void)self;
    char *raw = mep_html5_clipboard_read();
    char *text = xstrdup(raw != NULL ? raw : "");
    free(raw);
    *out_len = strlen(text);
    return text;
}

static void np_set_clipboard_text(GfxPlatformBackend *self, const char *text, size_t text_len) {
    (void)self;
    // (std::string::c_str(): the text up to its first NUL, as JS reads it.)
    char *z = xstrndup(text, text_len);
    mep_html5_clipboard_write(z);
    free(z);
}

static void np_set_mouse_cursor(GfxPlatformBackend *self, GfxMouseCursor cursor) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    const int index = (int)cursor;
    if (index == ctx->cursor) return;
    ctx->cursor = index;
    const char *css = "default";
    switch (cursor) {
        case GFX_MOUSE_CURSOR_DEFAULT: css = "default"; break;
        case GFX_MOUSE_CURSOR_POINTING_HAND: css = "pointer"; break;
        case GFX_MOUSE_CURSOR_RESIZE_EW: css = "ew-resize"; break;
        case GFX_MOUSE_CURSOR_RESIZE_NS: css = "ns-resize"; break;
    }
    mep_html5_set_cursor(css);
}

// Nothing under Emscripten consumes this (agent_ui_input.c and GUI
// embedding are native-only); non-null once the canvas has a context.
static void *np_get_native_window_handle(GfxPlatformBackend *self) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    return ctx->ready ? ctx : NULL;
}

static void np_set_trace_log_callback(GfxPlatformBackend *self, GfxTraceLogCallback callback) {
    (void)self;
    (void)callback;
    // No internal diagnostic stream to redirect (see the native backends).
}

static const GfxPlatformBackendOps kPlatformOps = {
    .init_window = np_init_window,
    .close_window = np_close_window,
    .is_window_ready = np_is_window_ready,
    .window_should_close = np_window_should_close,
    .set_window_resizable = np_set_window_resizable,
    .maximize_window = np_maximize_window,
    .is_window_maximized = np_is_window_maximized,
    .set_target_fps = np_set_target_fps,
    .get_screen_width = np_get_screen_width,
    .get_screen_height = np_get_screen_height,
    .get_time = np_get_time,
    .get_frame_time = np_get_frame_time,
    .set_exit_key = np_set_exit_key,
    .get_clipboard_text = np_get_clipboard_text,
    .set_clipboard_text = np_set_clipboard_text,
    .set_mouse_cursor = np_set_mouse_cursor,
    .get_native_window_handle = np_get_native_window_handle,
    .set_trace_log_callback = np_set_trace_log_callback,
    // (Fullscreen, the title bar, the focus proxy, EventsThisFrame and
    // WaitEvents keep the interface defaults.)
};

GfxPlatformBackend *gfx_native_platform_new(GfxNativeContext *ctx) {
    NativePlatform *p = (NativePlatform *)xcalloc(1, sizeof *p);
    p->base.ops = &kPlatformOps;
    p->ctx = ctx;
    ctx->start_ms = emscripten_get_now();
    return &p->base;
}

// -- Input --------------------------------------------------------------

typedef struct NativeInput {
    GfxInputBackend base;
    GfxNativeContext *ctx;
} NativeInput;

static GfxNativeContext *input_ctx(GfxInputBackend *b) { return ((NativeInput *)(void *)b)->ctx; }

static bool in_range(GfxKey key) { return key != GFX_KEY_NONE && (int)key > 0 && (int)key < kKeyCount; }

static bool ni_is_key_pressed(GfxInputBackend *self, GfxKey key) { return in_range(key) && input_ctx(self)->key_pressed[(int)key]; }

static bool ni_is_key_pressed_repeat(GfxInputBackend *self, GfxKey key) {
    GfxNativeContext *ctx = input_ctx(self);
    return in_range(key) && (ctx->key_pressed[(int)key] || ctx->key_repeat[(int)key]);
}

static bool ni_is_key_down(GfxInputBackend *self, GfxKey key) { return in_range(key) && input_ctx(self)->key_down[(int)key]; }

static bool ni_is_key_released(GfxInputBackend *self, GfxKey key) { return in_range(key) && input_ctx(self)->key_released[(int)key]; }

static bool ni_window_focus_lost_this_frame(GfxInputBackend *self) { return input_ctx(self)->focus_lost; }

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

static bool ni_is_mouse_button_pressed(GfxInputBackend *self, GfxMouseButton b) {
    return input_ctx(self)->mouse_pressed[mouse_button_index(b)];
}

static bool ni_is_mouse_button_down(GfxInputBackend *self, GfxMouseButton b) { return input_ctx(self)->mouse_down[mouse_button_index(b)]; }

static bool ni_is_mouse_button_released(GfxInputBackend *self, GfxMouseButton b) {
    return input_ctx(self)->mouse_released[mouse_button_index(b)];
}

static GfxVector2 ni_get_mouse_position(GfxInputBackend *self) {
    const GfxVector2 v = {(float)input_ctx(self)->mouse_x, (float)input_ctx(self)->mouse_y};
    return v;
}

static GfxVector2 ni_get_mouse_wheel_move_v(GfxInputBackend *self) {
    const GfxVector2 v = {(float)input_ctx(self)->scroll_x, (float)input_ctx(self)->scroll_y};
    return v;
}

static const GfxInputBackendOps kInputOps = {
    .is_key_pressed = ni_is_key_pressed,
    .is_key_pressed_repeat = ni_is_key_pressed_repeat,
    // get_key_repeat_rate: NULL, the browser doesn't say (the default).
    .is_key_down = ni_is_key_down,
    .is_key_released = ni_is_key_released,
    .get_key_pressed = ni_get_key_pressed,
    .get_char_pressed = ni_get_char_pressed,
    .window_focus_lost_this_frame = ni_window_focus_lost_this_frame,
    .is_mouse_button_pressed = ni_is_mouse_button_pressed,
    .is_mouse_button_down = ni_is_mouse_button_down,
    .is_mouse_button_released = ni_is_mouse_button_released,
    .get_mouse_position = ni_get_mouse_position,
    .get_mouse_wheel_move_v = ni_get_mouse_wheel_move_v,
};

GfxInputBackend *gfx_native_input_new(GfxNativeContext *ctx) {
    NativeInput *in = (NativeInput *)xcalloc(1, sizeof *in);
    in->base.ops = &kInputOps;
    in->ctx = ctx;
    return &in->base;
}
