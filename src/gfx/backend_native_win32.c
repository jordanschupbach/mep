// The Win32/WGL platform layer of the native backend: window, GL context,
// event pump, input and clipboard -- the Windows counterpart of
// backend_native.c's X11/GLX layer and backend_native_macos.m's Cocoa/
// NSOpenGL one. Everything else in the native backend set (the 2D/3D
// renderers, the text rasterizer, the model importers, audio) is
// platform-free and shared verbatim: backend_native_set.c builds the set
// from this file's gfx_native_context_new / gfx_native_platform_new /
// gfx_native_input_new, as it does on X11.
//
// Semantics are matched to backend_native.c deliberately, not
// approximated: the once-per-frame edge-state clear happens at the top of
// WindowShouldClose(), repeat is "a key-down for a key already down",
// focus loss releases every held key (so a WM shortcut cannot leave a
// modifier stuck), and GetCharPressed() never fires under a
// Ctrl/Alt/Super chord. The editor relies on all four of those on every
// platform, so a Windows-flavoured reading of any of them would show up
// as input bugs rather than as a missing feature.
//
// C (C_MIGRATION_PLAN.md Stage 7); the C++ original was
// backend_native_win32.cpp. Built here with zig cc (mingw headers) and
// run under wine against the C++ original (plan: Stage 7); not yet run on
// a real Windows machine or built with MSVC.

// windows.h comes first. (The C++ original also had to #undef LoadImage/
// DrawText/DrawTextEx/GetObject, which collided with C++ member function
// names in gfx/backend.h's shim; the C ops tables use lower-case names,
// so nothing here collides.)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "base/thread.h"
#include "gfx/backend_native_internal.h"
#include "gfx/gl_loader.h"
#include "gfx/native_window_handle.h"

// WGL_ARB_pixel_format / WGL_ARB_create_context / WGL_EXT_swap_control
// token values, hand-declared rather than pulled from a wglext.h (which
// is not part of the Windows SDK -- it ships with the GL registry, and
// this project vendors no system GL headers; see gl_loader.h's own top
// comment). Values are from the published ARB/EXT specs.
enum {
    WGL_DRAW_TO_WINDOW_ARB = 0x2001,
    WGL_ACCELERATION_ARB = 0x2003,
    WGL_SUPPORT_OPENGL_ARB = 0x2010,
    WGL_DOUBLE_BUFFER_ARB = 0x2011,
    WGL_PIXEL_TYPE_ARB = 0x2013,
    WGL_COLOR_BITS_ARB = 0x2014,
    WGL_ALPHA_BITS_ARB = 0x201B,
    WGL_DEPTH_BITS_ARB = 0x2022,
    WGL_STENCIL_BITS_ARB = 0x2023,
    WGL_FULL_ACCELERATION_ARB = 0x2027,
    WGL_TYPE_RGBA_ARB = 0x202B,

    WGL_CONTEXT_MAJOR_VERSION_ARB = 0x2091,
    WGL_CONTEXT_MINOR_VERSION_ARB = 0x2092,
    WGL_CONTEXT_PROFILE_MASK_ARB = 0x9126,
    WGL_CONTEXT_CORE_PROFILE_BIT_ARB = 0x00000001,
};

typedef BOOL(WINAPI *WglChoosePixelFormatArbFn)(HDC, const int *, const FLOAT *, UINT, int *, UINT *);
typedef HGLRC(WINAPI *WglCreateContextAttribsArbFn)(HDC, HGLRC, const int *);
typedef BOOL(WINAPI *WglSwapIntervalExtFn)(int);
typedef BOOL(WINAPI *SetProcessDpiAwarenessContextFn)(HANDLE);

static WglChoosePixelFormatArbFn g_wgl_choose_pixel_format = NULL;
static WglCreateContextAttribsArbFn g_wgl_create_context_attribs = NULL;
static WglSwapIntervalExtFn g_wgl_swap_interval = NULL;

static const wchar_t kWindowClassName[] = L"MepNativeWindow";

// The IDC_* standard-cursor names resolve to MAKEINTRESOURCEA (an LPSTR)
// unless the whole build defines UNICODE, which this one does not -- and
// every Win32 call in this file is explicitly the W variant, so they
// cannot be passed through as they come. Respelled here with the wide
// MAKEINTRESOURCE; the numbers are the IDC_* values from winuser.h.
enum {
    kCursorArrowId = 32512,   // IDC_ARROW
    kCursorHandId = 32649,    // IDC_HAND
    kCursorSizeWeId = 32644,  // IDC_SIZEWE
    kCursorSizeNsId = 32645,  // IDC_SIZENS
};

// A function pointer Win32 hands back (wglGetProcAddress/GetProcAddress
// return the generic PROC/FARPROC) stored into a typed one, or into the
// void * gl_loader.c takes. Copied rather than cast: ISO C has no
// conversion between function and object pointers, and the two
// function-pointer types differ in signature; both are one pointer wide
// on every Windows target.
static void store_proc(void *dst, size_t dst_size, FARPROC proc) {
    if (dst_size == sizeof proc) memcpy(dst, &proc, sizeof proc);
}

// -- Key mapping (Win32 virtual-key based) --------------------------------
//
// Same contract as the X11 backend's unmap_key: this is the *physical key
// identity* on a US layout ("the A key"), not the character the key would
// type -- WM_CHAR handles text separately below. Win32's A..Z and 0..9
// have no named VK constants because they are literally the ASCII codes
// for 'A'..'Z' and '0'..'9', and GfxKey's own A..Z / ZERO..NINE runs are
// contiguous too, so both ranges map by offset arithmetic.
static GfxKey unmap_key(UINT vk) {
    if (vk >= 'A' && vk <= 'Z') return (GfxKey)((int)GFX_KEY_A + (int)(vk - 'A'));
    if (vk >= '0' && vk <= '9') return (GfxKey)((int)GFX_KEY_ZERO + (int)(vk - '0'));
    switch (vk) {
        case VK_OEM_5: return GFX_KEY_BACKSLASH;  // '\|' on a US layout
        case VK_BACK: return GFX_KEY_BACKSPACE;
        case VK_DELETE: return GFX_KEY_DELETE;
        case VK_DOWN: return GFX_KEY_DOWN;
        case VK_END: return GFX_KEY_END;
        case VK_RETURN: return GFX_KEY_ENTER;
        case VK_OEM_PLUS: return GFX_KEY_EQUAL;
        case VK_ESCAPE: return GFX_KEY_ESCAPE;
        case VK_HOME: return GFX_KEY_HOME;
        case VK_INSERT: return GFX_KEY_INSERT;
        case VK_LEFT: return GFX_KEY_LEFT;
        case VK_LMENU: return GFX_KEY_LEFT_ALT;
        case VK_OEM_4: return GFX_KEY_LEFT_BRACKET;
        case VK_LCONTROL: return GFX_KEY_LEFT_CONTROL;
        case VK_LSHIFT: return GFX_KEY_LEFT_SHIFT;
        case VK_LWIN: return GFX_KEY_LEFT_SUPER;
        case VK_OEM_MINUS: return GFX_KEY_MINUS;
        case VK_NEXT: return GFX_KEY_PAGE_DOWN;
        case VK_PRIOR: return GFX_KEY_PAGE_UP;
        case VK_RIGHT: return GFX_KEY_RIGHT;
        case VK_RMENU: return GFX_KEY_RIGHT_ALT;
        case VK_OEM_6: return GFX_KEY_RIGHT_BRACKET;
        case VK_RCONTROL: return GFX_KEY_RIGHT_CONTROL;
        case VK_RSHIFT: return GFX_KEY_RIGHT_SHIFT;
        case VK_RWIN: return GFX_KEY_RIGHT_SUPER;
        case VK_SPACE: return GFX_KEY_SPACE;
        case VK_TAB: return GFX_KEY_TAB;
        case VK_UP: return GFX_KEY_UP;
        default: return GFX_KEY_NONE;
    }
}

enum { kKeyCount = (int)GFX_KEY_UP + 1 };

// Seconds since the first call -- see backend_native.c's identical
// helper for why this has its own epoch rather than sharing GetTime()'s.
static double monotonic_seconds(void) {
    static int64_t start = -1;
    const int64_t now = time_monotonic_ns();
    if (start < 0) start = now;
    return (double)(now - start) / 1e9;
}

// Bounded for the reason backend_native.c's kMaxQueuedEvents documents.
enum { kMaxQueuedEvents = 32 };

// A FIFO of at most kMaxQueuedEvents ints (std::deque before, with the
// same "drop when full" bound).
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

// -- Per-window input/platform state ---------------------------------------

struct GfxNativeContext {
    HWND hwnd;
    HDC hdc;
    HGLRC gl_context;
    HINSTANCE instance;

    // GetNativeWindowHandle(): `display` carries the HWND. The struct's
    // `window` field is an `unsigned long` (32-bit under LLP64) and so
    // cannot hold an HWND without truncation, hence the void* slot -- see
    // native_window_handle.h. No Windows code consumes it today
    // (agent_ui_input and gui_embed are both X11-only and compile to
    // stubs here), so this exists to keep the contract honest rather than
    // to serve a caller.
    GfxNativeWindowHandle window_handle;

    bool should_close;
    GfxKey exit_key;
    int target_fps;
    double frame_deadline;
    void (*flush_2d)(void *user);  // gfx_native_context_flush_2d
    void *flush_2d_user;
    void (*flush_2d_free)(void *user);
    bool events_this_frame;
    bool focus_lost;

    // SetWindowFullscreen: the pre-fullscreen placement/style to put back.
    bool fullscreen;
    bool titlebar_visible;
    WINDOWPLACEMENT saved_placement;
    LONG_PTR saved_style;
    LONG_PTR saved_ex_style;

    // WM_CHAR delivers UTF-16 code units; a non-BMP character arrives as
    // two messages (a high surrogate then a low one) that have to be
    // recombined into the single codepoint GetCharPressed() promises.
    wchar_t pending_high_surrogate;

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

    // Buttons currently held, so the implicit pointer grab (SetCapture on
    // the first press, ReleaseCapture when the last one goes up) matches
    // the one X11 performs automatically -- without it a drag that leaves
    // the window stops reporting motion, which breaks divider dragging.
    int capture_count;

    HCURSOR cursors[4];  // indexed by GfxMouseCursor
    GfxMouseCursor active_cursor;
};

GfxNativeContext *gfx_native_context_new(void) {
    GfxNativeContext *ctx = (GfxNativeContext *)xcalloc(1, sizeof *ctx);
    ctx->exit_key = GFX_KEY_NONE;
    ctx->frame_deadline = -1.0;
    ctx->events_this_frame = true;
    ctx->titlebar_visible = false;
    ctx->active_cursor = GFX_MOUSE_CURSOR_DEFAULT;
    return ctx;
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
    if (ctx->hwnd == NULL) {
        *w = *h = 0;
        return;
    }
    RECT rect = {0, 0, 0, 0};
    GetClientRect(ctx->hwnd, &rect);
    *w = (int)(rect.right - rect.left);
    *h = (int)(rect.bottom - rect.top);
}

// Sleeps until monotonic_seconds() reaches `deadline` -- what the C++
// original's std::this_thread::sleep_for(duration<double>) did: Win32
// sleeps in whole milliseconds, so the wait is rounded up and repeated
// until the deadline has really passed (as MSVC's sleep_for does).
static void sleep_until_seconds(double deadline) {
    for (;;) {
        const double left = deadline - monotonic_seconds();
        if (left <= 0.0) return;
        const double ms = ceil(left * 1000.0);
        thread_sleep_ms(ms >= 4.0e9 ? 4000000000u : (uint32_t)ms);
    }
}

// Ends the frame: presents it, then sleeps out whatever is left of this
// frame's budget if SetTargetFPS asked for a cap. Identical pacing policy
// to backend_native.c's -- see that function's comment for why the cap
// composes with vsync and why an overrun resyncs instead of banking debt.
void gfx_native_context_swap_buffers(GfxNativeContext *ctx) {
    if (ctx->hdc != NULL) SwapBuffers(ctx->hdc);
    if (ctx->target_fps <= 0) {
        ctx->frame_deadline = -1.0;
        return;
    }
    const double now = monotonic_seconds();
    if (ctx->frame_deadline < 0.0) ctx->frame_deadline = now;
    ctx->frame_deadline += 1.0 / (double)ctx->target_fps;
    if (ctx->frame_deadline <= now) {
        ctx->frame_deadline = now;
        return;
    }
    sleep_until_seconds(ctx->frame_deadline);
}

// Releases every held key, reporting each as released this frame. Called
// on WM_KILLFOCUS, for the reason backend_native.c's twin documents: a
// key let go while another window holds the keyboard (alt-tab, a global
// hotkey, the Start menu) never sends its key-up here, and a modifier
// stuck down silently turns every later chord into its Shift/Ctrl variant.
static void release_all_keys(GfxNativeContext *ctx) {
    for (int i = 0; i < kKeyCount; i++) {
        if (ctx->key_down[i]) ctx->key_released[i] = true;
        ctx->key_down[i] = false;
    }
}

// WM_KEYDOWN/WM_KEYUP report the *unsided* VK_SHIFT/VK_CONTROL/VK_MENU for
// both the left and right keys; mep binds the two sides separately
// (GFX_KEY_LEFT_CONTROL vs RIGHT_CONTROL), so they are resolved here from
// the message's own scancode and extended-key bit the way the Win32 docs
// prescribe.
static UINT resolve_sided_virtual_key(UINT vk, LPARAM lparam) {
    const UINT scancode = (UINT)((lparam >> 16) & 0xFF);
    const bool extended = ((lparam >> 24) & 1) != 0;
    switch (vk) {
        case VK_SHIFT:
            // MAPVK_VSC_TO_VK_EX is what turns a scancode into the sided
            // VK_LSHIFT/VK_RSHIFT (plain MAPVK_VSC_TO_VK would hand back
            // the unsided VK_SHIFT again).
            return MapVirtualKeyW(scancode, MAPVK_VSC_TO_VK_EX);
        case VK_CONTROL: return extended ? VK_RCONTROL : VK_LCONTROL;
        case VK_MENU: return extended ? VK_RMENU : VK_LMENU;
        default: return vk;
    }
}

// Numpad Enter shares VK_RETURN with the main Enter key and is told apart
// only by the extended-key bit.
static GfxKey key_from_message(UINT vk, LPARAM lparam) {
    const UINT sided = resolve_sided_virtual_key(vk, lparam);
    if (sided == VK_RETURN && ((lparam >> 24) & 1) != 0) return GFX_KEY_KP_ENTER;
    return unmap_key(sided);
}

static void handle_key_down(GfxNativeContext *ctx, UINT vk, LPARAM lparam) {
    const GfxKey k = key_from_message(vk, lparam);
    if (k == GFX_KEY_NONE) return;
    const int idx = (int)k;
    if (!ctx->key_down[idx]) {
        ctx->key_down[idx] = true;
        ctx->key_pressed[idx] = true;
        queue_push(&ctx->key_queue, (unsigned int)idx);
        if (ctx->exit_key != GFX_KEY_NONE && k == ctx->exit_key) ctx->should_close = true;
    } else {
        // Auto-repeat: Windows sends repeated WM_KEYDOWNs with no
        // intervening WM_KEYUP (lParam bit 30 flags it too), which is the
        // same signal the X11 backend gets once detectable autorepeat is
        // on -- so "a key-down for a key already down" means repeat here
        // exactly as it does there.
        ctx->key_repeat[idx] = true;
    }
}

static void handle_key_up(GfxNativeContext *ctx, UINT vk, LPARAM lparam) {
    const GfxKey k = key_from_message(vk, lparam);
    if (k == GFX_KEY_NONE) return;
    const int idx = (int)k;
    ctx->key_down[idx] = false;
    ctx->key_released[idx] = true;
}

// A typed character, from WM_CHAR's UTF-16 code unit.
//
// Suppressed entirely while Control, Alt or Super is held, enforcing the
// invariant every GetCharPressed() consumer in the editor relies on ("no
// char event fires under a recognized modifier chord"). Windows does not
// provide that on its own -- a Ctrl-chord produces a WM_CHAR carrying the
// corresponding ASCII control code -- so, exactly as the X11 backend does
// with its own kModifierMask check, it is imposed here rather than at each
// of the call sites that assume it.
static void handle_char(GfxNativeContext *ctx, wchar_t unit) {
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
    const bool super = ((GetKeyState(VK_LWIN) & 0x8000) != 0) || ((GetKeyState(VK_RWIN) & 0x8000) != 0);
    if (ctrl || alt || super) {
        ctx->pending_high_surrogate = 0;
        return;
    }

    unsigned int cp = 0;
    if (unit >= 0xD800 && unit <= 0xDBFF) {
        ctx->pending_high_surrogate = unit;  // wait for the low half
        return;
    }
    if (unit >= 0xDC00 && unit <= 0xDFFF) {
        if (ctx->pending_high_surrogate == 0) return;  // unpaired low surrogate
        cp = 0x10000u + (((unsigned int)ctx->pending_high_surrogate - 0xD800u) << 10) + ((unsigned int)unit - 0xDC00u);
        ctx->pending_high_surrogate = 0;
    } else {
        ctx->pending_high_surrogate = 0;
        cp = (unsigned int)unit;
    }

    // The same control bytes the X11 backend drops: Backspace/Enter/
    // Escape/Delete each already reach the editor as a named GfxKey via
    // the queue above, and letting the legacy ASCII control code through
    // here too would double-handle one physical keypress. Tab (0x09) is
    // deliberately left in, matching that backend exactly -- see its
    // comment for the audit that decision rests on.
    const unsigned int kBackspace = 0x08, kLineFeed = 0x0A, kCarriageReturn = 0x0D, kEscape = 0x1B, kDelete = 0x7F;
    if (cp == kBackspace || cp == kLineFeed || cp == kCarriageReturn || cp == kEscape || cp == kDelete) return;
    queue_push(&ctx->char_queue, cp);
}

static void handle_mouse_button(GfxNativeContext *ctx, int idx, bool down) {
    if (idx < 0 || idx > 2) return;
    if (down) {
        ctx->mouse_down[idx] = true;
        ctx->mouse_pressed[idx] = true;
        if (ctx->capture_count++ == 0) SetCapture(ctx->hwnd);
    } else {
        ctx->mouse_down[idx] = false;
        ctx->mouse_released[idx] = true;
        if (ctx->capture_count > 0 && --ctx->capture_count == 0) ReleaseCapture();
    }
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    // The context pointer is attached in WM_NCCREATE (the first message a
    // window ever gets), so every later message can reach it; the few that
    // arrive before it -- WM_GETMINMAXINFO does -- fall through to
    // DefWindowProc.
    if (msg == WM_NCCREATE) {
        const CREATESTRUCTW *cs = (const CREATESTRUCTW *)lparam;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    GfxNativeContext *ctx = (GfxNativeContext *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (ctx == NULL) return DefWindowProcW(hwnd, msg, wparam, lparam);

    switch (msg) {
        case WM_NCCALCSIZE:
            if (!ctx->titlebar_visible) {
                // Clearing WS_CAPTION alone leaves the themed top resize
                // frame visible. Keep the native side/bottom borders, but
                // let the renderer own the top edge. Maximized windows need
                // the default inset there: their resize frame is offscreen.
                RECT *rect = wparam ? &((NCCALCSIZE_PARAMS *)lparam)->rgrc[0] : (RECT *)lparam;
                const RECT window = *rect;
                DefWindowProcW(hwnd, msg, wparam, lparam);
                rect->top = window.top + (IsZoomed(hwnd) ? rect->left - window.left : 0);
                return 0;
            }
            break;
        case WM_NCHITTEST:
            if (!ctx->titlebar_visible && !ctx->fullscreen && !IsZoomed(hwnd)) {
                const LRESULT hit = DefWindowProcW(hwnd, msg, wparam, lparam);
                if (hit != HTCLIENT) return hit;
                RECT window = {0, 0, 0, 0};
                GetWindowRect(hwnd, &window);
                // The side frame still has its native width. Use that for
                // the top resize target, including the two corner targets.
                RECT client = {0, 0, 0, 0};
                GetClientRect(hwnd, &client);
                POINT origin = {0, 0};
                ClientToScreen(hwnd, &origin);
                const LONG border = origin.x - window.left;
                const LONG x = GET_X_LPARAM(lparam), y = GET_Y_LPARAM(lparam);
                if (y < window.top + border) {
                    if (x < origin.x + border) return HTTOPLEFT;
                    if (x >= origin.x + client.right - border) return HTTOPRIGHT;
                    return HTTOP;
                }
                return hit;
            }
            break;
        case WM_CLOSE: ctx->should_close = true; return 0;
        case WM_ERASEBKGND:
            // GL owns every pixel of the client area; letting GDI clear it
            // first only adds a flash on resize.
            return 1;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            handle_key_down(ctx, (UINT)wparam, lparam);
            // WM_SYSKEYDOWN still goes on to DefWindowProc so Alt+F4 and
            // the other system chords keep working; WM_KEYDOWN is fully
            // handled here.
            if (msg == WM_SYSKEYDOWN) break;
            return 0;
        case WM_KEYUP:
        case WM_SYSKEYUP:
            handle_key_up(ctx, (UINT)wparam, lparam);
            if (msg == WM_SYSKEYUP) break;
            return 0;
        case WM_CHAR: handle_char(ctx, (wchar_t)wparam); return 0;
        case WM_SYSCHAR:
            // An Alt-chord's character. Swallowed rather than queued (the
            // chord is a shortcut, not text) and kept away from
            // DefWindowProc, which would otherwise ring the menu bell for
            // every Alt combination mep binds.
            return 0;
        case WM_SYSCOMMAND:
            // Tapping Alt alone opens the (nonexistent) window menu and
            // beeps; mep uses bare Alt as a modifier, so that is dropped.
            if ((wparam & 0xFFF0) == SC_KEYMENU && lparam != VK_SPACE) return 0;
            break;
        case WM_KILLFOCUS:
            release_all_keys(ctx);
            ctx->focus_lost = true;
            // A capture is lost along with the focus; keep our own count
            // in step so the next press re-captures.
            ctx->capture_count = 0;
            return 0;
        case WM_CAPTURECHANGED: ctx->capture_count = 0; return 0;
        case WM_LBUTTONDOWN: handle_mouse_button(ctx, 0, true); return 0;
        case WM_LBUTTONUP: handle_mouse_button(ctx, 0, false); return 0;
        case WM_RBUTTONDOWN: handle_mouse_button(ctx, 1, true); return 0;
        case WM_RBUTTONUP: handle_mouse_button(ctx, 1, false); return 0;
        case WM_MBUTTONDOWN: handle_mouse_button(ctx, 2, true); return 0;
        case WM_MBUTTONUP: handle_mouse_button(ctx, 2, false); return 0;
        case WM_MOUSEMOVE:
            ctx->mouse_x = GET_X_LPARAM(lparam);
            ctx->mouse_y = GET_Y_LPARAM(lparam);
            return 0;
        case WM_MOUSEWHEEL: ctx->scroll_y += (double)GET_WHEEL_DELTA_WPARAM(wparam) / WHEEL_DELTA; return 0;
        case WM_MOUSEHWHEEL: ctx->scroll_x += (double)GET_WHEEL_DELTA_WPARAM(wparam) / WHEEL_DELTA; return 0;
        case WM_SETCURSOR:
            // Windows resets the cursor to the window class's every time
            // the pointer moves over the client area, so whichever one
            // SetMouseCursor last chose is reapplied here; the non-client
            // area (borders, title bar) keeps its own resize arrows.
            if (LOWORD(lparam) == HTCLIENT) {
                const int index = (int)ctx->active_cursor;
                if (ctx->cursors[index] != NULL) {
                    SetCursor(ctx->cursors[index]);
                    return TRUE;
                }
            }
            break;
        default: break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

// UTF-8 -> UTF-16 for the clipboard and the window title, which are
// UTF-16 on Windows while every gfx string is UTF-8. A malloc'd,
// NUL-terminated buffer of *out_len code units (an empty one when the
// text is empty or does not convert).
static wchar_t *utf8_to_wide(const char *text, size_t text_len, size_t *out_len) {
    *out_len = 0;
    if (text_len == 0) return (wchar_t *)xcalloc(1, sizeof(wchar_t));
    const int needed = MultiByteToWideChar(CP_UTF8, 0, text, (int)text_len, NULL, 0);
    if (needed <= 0) return (wchar_t *)xcalloc(1, sizeof(wchar_t));
    wchar_t *out = (wchar_t *)xcalloc((size_t)needed + 1, sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, text, (int)text_len, out, needed);
    *out_len = (size_t)needed;
    return out;
}

// Resolves a GL entry point.
//
// The Windows-specific trap this exists for: wglGetProcAddress returns
// null for everything in OpenGL 1.1, because those symbols are exported
// directly from opengl32.dll instead. gl_loader.c asks for plenty of
// them (glClear, glViewport, glTexImage2D, glDrawArrays, ...), so a loader
// that only called wglGetProcAddress would fail at startup on every
// machine. Try the extension mechanism first, fall back to the DLL export
// table.
static void *load_proc_address_win32(const char *name) {
    void *p = NULL;
    store_proc(&p, sizeof p, (FARPROC)wglGetProcAddress(name));
    if (p != NULL) {
        // Some drivers historically returned these sentinel values rather
        // than null for an unsupported entry point.
        const INT_PTR raw = (INT_PTR)p;
        if (raw != 0 && raw != 1 && raw != 2 && raw != 3 && raw != -1) return p;
    }
    // Loaded once, on the first call that gets here (the C++ original's
    // function-local static).
    static bool opengl32_loaded = false;
    static HMODULE opengl32 = NULL;
    if (!opengl32_loaded) {
        opengl32 = LoadLibraryW(L"opengl32.dll");
        opengl32_loaded = true;
    }
    if (opengl32 == NULL) return NULL;
    p = NULL;
    store_proc(&p, sizeof p, GetProcAddress(opengl32, name));
    return p;
}

// A GL 3.3 core context needs wglCreateContextAttribsARB, and choosing a
// pixel format properly needs wglChoosePixelFormatARB -- both of which are
// themselves WGL extensions, so they can only be resolved through a
// context that already exists. The standard way out is this throwaway
// window: give it a legacy ChoosePixelFormat pixel format, make a legacy
// context on it, read the function pointers, then destroy the lot before
// the real window is created (a window's pixel format can be set only
// once, which is why the dummy cannot simply be reused).
static void load_wgl_extensions(void) {
    if (g_wgl_create_context_attribs != NULL) return;

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"MepWglBootstrap";
    RegisterClassExW(&wc);

    HWND dummy = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1, 1, NULL, NULL,
                                 wc.hInstance, NULL);
    if (dummy != NULL) {
        HDC dc = GetDC(dummy);
        PIXELFORMATDESCRIPTOR pfd;
        memset(&pfd, 0, sizeof pfd);
        pfd.nSize = sizeof pfd;
        pfd.nVersion = 1;
        pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        pfd.iPixelType = PFD_TYPE_RGBA;
        pfd.cColorBits = 32;
        pfd.cDepthBits = 24;
        const int format = ChoosePixelFormat(dc, &pfd);
        if (format != 0 && SetPixelFormat(dc, format, &pfd)) {
            HGLRC rc = wglCreateContext(dc);
            if (rc != NULL && wglMakeCurrent(dc, rc)) {
                store_proc(&g_wgl_choose_pixel_format, sizeof g_wgl_choose_pixel_format,
                           (FARPROC)wglGetProcAddress("wglChoosePixelFormatARB"));
                store_proc(&g_wgl_create_context_attribs, sizeof g_wgl_create_context_attribs,
                           (FARPROC)wglGetProcAddress("wglCreateContextAttribsARB"));
                store_proc(&g_wgl_swap_interval, sizeof g_wgl_swap_interval, (FARPROC)wglGetProcAddress("wglSwapIntervalEXT"));
                wglMakeCurrent(NULL, NULL);
            }
            if (rc != NULL) wglDeleteContext(rc);
        }
        ReleaseDC(dummy, dc);
        DestroyWindow(dummy);
    }
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
}

// Per-monitor DPI awareness, resolved at run time rather than declared in
// a manifest (there is no manifest in this build). Without it Windows
// scales the window's backing store for us and everything mep renders --
// which is every pixel, since it rasterizes its own glyphs -- comes out
// blurred on any display above 100% scaling.
static void enable_dpi_awareness(void) {
    HMODULE user32 = LoadLibraryW(L"user32.dll");
    if (user32 == NULL) return;
    SetProcessDpiAwarenessContextFn set_awareness = NULL;
    store_proc(&set_awareness, sizeof set_awareness, GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
    if (set_awareness != NULL) {
        // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 == (HANDLE)-4
        set_awareness((HANDLE)(INT_PTR)-4);
    }
    FreeLibrary(user32);
}

// -- Platform ---------------------------------------------------------------

typedef struct NativePlatform {
    GfxPlatformBackend base;
    GfxNativeContext *ctx;
    double last_frame_time;
} NativePlatform;

static NativePlatform *platform_of(GfxPlatformBackend *b) { return (NativePlatform *)(void *)b; }

static void set_up_pixel_format(GfxNativeContext *ctx) {
    int format = 0;
    UINT num_formats = 0;
    if (g_wgl_choose_pixel_format != NULL) {
        const int attribs[] = {WGL_DRAW_TO_WINDOW_ARB,
                               TRUE,
                               WGL_SUPPORT_OPENGL_ARB,
                               TRUE,
                               WGL_DOUBLE_BUFFER_ARB,
                               TRUE,
                               WGL_ACCELERATION_ARB,
                               WGL_FULL_ACCELERATION_ARB,
                               WGL_PIXEL_TYPE_ARB,
                               WGL_TYPE_RGBA_ARB,
                               WGL_COLOR_BITS_ARB,
                               32,
                               WGL_ALPHA_BITS_ARB,
                               8,
                               WGL_DEPTH_BITS_ARB,
                               24,
                               WGL_STENCIL_BITS_ARB,
                               8,
                               0};
        if (!g_wgl_choose_pixel_format(ctx->hdc, attribs, NULL, 1, &format, &num_formats) || num_formats == 0) format = 0;
    }

    PIXELFORMATDESCRIPTOR pfd;
    memset(&pfd, 0, sizeof pfd);
    pfd.nSize = sizeof pfd;
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cAlphaBits = 8;
    pfd.cDepthBits = 24;
    pfd.cStencilBits = 8;
    if (format == 0) format = ChoosePixelFormat(ctx->hdc, &pfd);
    if (format == 0) {
        fprintf(stderr, "gfx native: no suitable pixel format\n");
        abort();
    }
    // DescribePixelFormat before SetPixelFormat: required when the
    // format index came from wglChoosePixelFormatARB, which the PFD
    // above does not describe.
    DescribePixelFormat(ctx->hdc, format, sizeof pfd, &pfd);
    if (!SetPixelFormat(ctx->hdc, format, &pfd)) {
        fprintf(stderr, "gfx native: SetPixelFormat failed (%lu)\n", GetLastError());
        abort();
    }
}

static void create_gl_context(GfxNativeContext *ctx) {
    if (g_wgl_create_context_attribs == NULL) {
        fprintf(stderr, "gfx native: no wglCreateContextAttribsARB (OpenGL 3.3 core unavailable)\n");
        abort();
    }
    const int attribs[] = {WGL_CONTEXT_MAJOR_VERSION_ARB,
                           3,
                           WGL_CONTEXT_MINOR_VERSION_ARB,
                           3,
                           WGL_CONTEXT_PROFILE_MASK_ARB,
                           WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
                           0};
    ctx->gl_context = g_wgl_create_context_attribs(ctx->hdc, NULL, attribs);
    if (ctx->gl_context == NULL) {
        fprintf(stderr, "gfx native: wglCreateContextAttribsARB failed (%lu)\n", GetLastError());
        abort();
    }
    if (!wglMakeCurrent(ctx->hdc, ctx->gl_context)) {
        fprintf(stderr, "gfx native: wglMakeCurrent failed (%lu)\n", GetLastError());
        abort();
    }
}

static void np_init_window(GfxPlatformBackend *self, int width, int height, const char *title) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    enable_dpi_awareness();
    ctx->instance = GetModuleHandleW(NULL);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    // CS_OWNDC: the window keeps one private device context for its
    // lifetime, which is what lets the GL context stay bound to the
    // single HDC cached in the context instead of being re-fetched and
    // re-bound every frame.
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = window_proc;
    wc.hInstance = ctx->instance;
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(kCursorArrowId));
    wc.lpszClassName = kWindowClassName;
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        fprintf(stderr, "gfx native: RegisterClassExW failed (%lu)\n", GetLastError());
        abort();
    }

    load_wgl_extensions();

    // `width`/`height` are the client area mep wants to draw into, so
    // the frame is added on top rather than eaten out of it.
    RECT rect = {0, 0, (LONG)width, (LONG)height};
    // Keep the native resize frame and system commands, but omit the
    // caption (including its buttons) by default.
    const DWORD style = ctx->titlebar_visible ? (DWORD)WS_OVERLAPPEDWINDOW : (DWORD)(WS_OVERLAPPEDWINDOW & ~WS_CAPTION);
    AdjustWindowRectEx(&rect, style, FALSE, 0);
    if (!ctx->titlebar_visible) rect.top = 0;  // matches WM_NCCALCSIZE

    const char *utf8_title = title != NULL ? title : "";
    size_t wide_len = 0;
    wchar_t *wide_title = utf8_to_wide(utf8_title, strlen(utf8_title), &wide_len);
    ctx->hwnd = CreateWindowExW(0, kWindowClassName, wide_title, style, CW_USEDEFAULT, CW_USEDEFAULT, rect.right - rect.left,
                                rect.bottom - rect.top, NULL, NULL, ctx->instance, ctx);
    free(wide_title);
    if (ctx->hwnd == NULL) {
        fprintf(stderr, "gfx native: CreateWindowExW failed (%lu)\n", GetLastError());
        abort();
    }
    ctx->hdc = GetDC(ctx->hwnd);

    set_up_pixel_format(ctx);
    create_gl_context(ctx);

    if (!gfxgl_load_functions(load_proc_address_win32)) {
        fprintf(stderr, "gfx native: LoadGLFunctions failed\n");
        abort();
    }
    if (g_wgl_swap_interval != NULL) g_wgl_swap_interval(1);

    ctx->window_handle.display = ctx->hwnd;
    ctx->window_handle.window = 0;

    ShowWindow(ctx->hwnd, SW_SHOW);
    UpdateWindow(ctx->hwnd);
    SetForegroundWindow(ctx->hwnd);
    SetFocus(ctx->hwnd);
}

static void np_close_window(GfxPlatformBackend *self) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    if (ctx->gl_context != NULL) {
        wglMakeCurrent(NULL, NULL);
        wglDeleteContext(ctx->gl_context);
        ctx->gl_context = NULL;
    }
    if (ctx->hdc != NULL && ctx->hwnd != NULL) {
        ReleaseDC(ctx->hwnd, ctx->hdc);
        ctx->hdc = NULL;
    }
    if (ctx->hwnd != NULL) {
        DestroyWindow(ctx->hwnd);
        ctx->hwnd = NULL;
    }
    UnregisterClassW(kWindowClassName, ctx->instance);
    // The cursors are LoadCursorW handles on the system's own shared
    // images, which must not be destroyed.
}

static bool np_is_window_ready(GfxPlatformBackend *self) { return platform_of(self)->ctx->hwnd != NULL; }

static bool np_events_this_frame(GfxPlatformBackend *self) { return platform_of(self)->ctx->events_this_frame; }

// Sleeps until a message arrives or the timeout expires.
//
// `extra_fd` is ignored: it is a POSIX file descriptor, and the one
// caller that passes a real one (the agent RPC socket in main.cpp) is
// compiled out on Windows along with the rest of the socket layer. The
// timeout still bounds the wait, so a future Windows RPC path would
// see at most one timeout's worth of latency rather than a hang -- but
// this needs revisiting (MsgWaitForMultipleObjects over a
// WSAEventSelect handle) if that layer is ever enabled here.
static void np_wait_events(GfxPlatformBackend *self, double timeout_sec, int extra_fd) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    (void)extra_fd;
    if (ctx->hwnd == NULL || timeout_sec <= 0.0) return;
    MSG msg;
    if (PeekMessageW(&msg, NULL, 0, 0, PM_NOREMOVE)) return;
    // std::min(timeout_sec * 1000.0, 4.0e9), as the C++ original had it.
    const double want = timeout_sec * 1000.0;
    const double ms = 4.0e9 < want ? 4.0e9 : want;
    MsgWaitForMultipleObjects(0, NULL, FALSE, (DWORD)ms, QS_ALLINPUT);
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

    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        ctx->events_this_frame = true;
        if (msg.message == WM_QUIT) {
            ctx->should_close = true;
            break;
        }
        TranslateMessage(&msg);  // turns WM_KEYDOWN into the WM_CHAR text events
        DispatchMessageW(&msg);
    }
    return ctx->should_close;
}

static void np_set_window_resizable(GfxPlatformBackend *self) {
    (void)self;
    // Created WS_OVERLAPPEDWINDOW, which already includes
    // WS_THICKFRAME -- mep always wants a resizable window and never
    // asks for the opposite, same as on X11.
}

static void np_maximize_window(GfxPlatformBackend *self) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    if (ctx->hwnd != NULL) ShowWindow(ctx->hwnd, SW_MAXIMIZE);
}

static bool np_is_window_maximized(GfxPlatformBackend *self) {
    // Asks the window itself rather than tracking it: the user
    // maximizing by double-clicking the title bar or pressing Win+Up
    // never goes through MaximizeWindow().
    GfxNativeContext *ctx = platform_of(self)->ctx;
    return ctx->hwnd != NULL && IsZoomed(ctx->hwnd) != 0;
}

static bool np_supports_window_title_bar_toggle(GfxPlatformBackend *self) {
    (void)self;
    return true;
}

static bool np_is_window_title_bar_visible(GfxPlatformBackend *self) { return platform_of(self)->ctx->titlebar_visible; }

static LONG_PTR with_caption(LONG_PTR style, bool visible) {
    return visible ? style | (LONG_PTR)WS_CAPTION : style & ~(LONG_PTR)WS_CAPTION;
}

static void np_set_window_title_bar_visible(GfxPlatformBackend *self, bool visible) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    if (visible == ctx->titlebar_visible) return;
    ctx->titlebar_visible = visible;
    if (ctx->hwnd == NULL) return;
    // A setting changed in fullscreen applies when returning to the
    // saved window, without adding a caption to fullscreen itself.
    if (ctx->fullscreen) {
        ctx->saved_style = with_caption(ctx->saved_style, visible);
        return;
    }
    SetWindowLongPtrW(ctx->hwnd, GWL_STYLE, with_caption(GetWindowLongPtrW(ctx->hwnd, GWL_STYLE), visible));
    SetWindowPos(ctx->hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

static void np_set_window_fullscreen(GfxPlatformBackend *self, bool on) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    if (ctx->hwnd == NULL || on == ctx->fullscreen) return;
    if (on) {
        // Borderless-on-the-monitor fullscreen: remember the framed
        // geometry and style, strip the frame, then size to the
        // monitor the window is currently on (not the primary one).
        ctx->saved_placement.length = sizeof ctx->saved_placement;
        GetWindowPlacement(ctx->hwnd, &ctx->saved_placement);
        ctx->saved_style = GetWindowLongPtrW(ctx->hwnd, GWL_STYLE);
        ctx->saved_ex_style = GetWindowLongPtrW(ctx->hwnd, GWL_EXSTYLE);

        MONITORINFO mi;
        memset(&mi, 0, sizeof mi);
        mi.cbSize = sizeof mi;
        if (!GetMonitorInfoW(MonitorFromWindow(ctx->hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;

        SetWindowLongPtrW(ctx->hwnd, GWL_STYLE, (ctx->saved_style & ~(LONG_PTR)WS_OVERLAPPEDWINDOW) | (LONG_PTR)WS_POPUP);
        SetWindowLongPtrW(ctx->hwnd, GWL_EXSTYLE, ctx->saved_ex_style & ~(LONG_PTR)(WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE));
        SetWindowPos(ctx->hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        SetWindowLongPtrW(ctx->hwnd, GWL_STYLE, ctx->saved_style);
        SetWindowLongPtrW(ctx->hwnd, GWL_EXSTYLE, ctx->saved_ex_style);
        SetWindowPos(ctx->hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        SetWindowPlacement(ctx->hwnd, &ctx->saved_placement);
    }
    ctx->fullscreen = on;
}

static void np_set_keyboard_focus_proxy(GfxPlatformBackend *self, bool on) {
    // An X11-specific problem with no Windows equivalent: keyboard
    // focus here follows the focused window, not the pointer, so an
    // embedded child window cannot steal mep's keys just by sitting
    // under the cursor. (gui_embed is X11-only and stubs out here
    // anyway.)
    (void)self;
    (void)on;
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
    *out_len = 0;
    if (!OpenClipboard(ctx->hwnd)) return xstrndup("", 0);
    char *result = NULL;
    size_t len = 0;
    HANDLE handle = GetClipboardData(CF_UNICODETEXT);
    if (handle != NULL) {
        const wchar_t *text = (const wchar_t *)GlobalLock(handle);
        if (text != NULL) {
            // A -1 length counts the terminating NUL too; dropped below
            // so the length is the text's.
            const int needed = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
            if (needed > 0) {
                result = (char *)xcalloc((size_t)needed + 1, 1);
                WideCharToMultiByte(CP_UTF8, 0, text, -1, result, needed, NULL, NULL);
                len = (size_t)needed;
                if (len > 0 && result[len - 1] == '\0') len--;
            }
            GlobalUnlock(handle);
        }
    }
    CloseClipboard();
    if (result == NULL) return xstrndup("", 0);
    result[len] = '\0';
    *out_len = len;
    return result;
}

static void np_set_clipboard_text(GfxPlatformBackend *self, const char *text, size_t text_len) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    if (!OpenClipboard(ctx->hwnd)) return;
    EmptyClipboard();
    size_t wide_len = 0;
    wchar_t *wide = utf8_to_wide(text, text_len, &wide_len);
    const size_t bytes = (wide_len + 1) * sizeof(wchar_t);
    // Ownership of the block passes to the clipboard on a successful
    // SetClipboardData, so it is freed here only when that fails.
    HGLOBAL handle = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (handle != NULL) {
        wchar_t *dest = (wchar_t *)GlobalLock(handle);
        if (dest != NULL) {
            memcpy(dest, wide, bytes);
            GlobalUnlock(handle);
            if (SetClipboardData(CF_UNICODETEXT, handle) == NULL) GlobalFree(handle);
        } else {
            GlobalFree(handle);
        }
    }
    free(wide);
    CloseClipboard();
}

static void np_set_mouse_cursor(GfxPlatformBackend *self, GfxMouseCursor cursor) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    const int index = (int)cursor;
    if (ctx->cursors[index] == NULL) {
        int shape = kCursorArrowId;
        switch (cursor) {
            case GFX_MOUSE_CURSOR_DEFAULT: shape = kCursorArrowId; break;
            case GFX_MOUSE_CURSOR_POINTING_HAND: shape = kCursorHandId; break;
            case GFX_MOUSE_CURSOR_RESIZE_EW: shape = kCursorSizeWeId; break;
            case GFX_MOUSE_CURSOR_RESIZE_NS: shape = kCursorSizeNsId; break;
        }
        ctx->cursors[index] = LoadCursorW(NULL, MAKEINTRESOURCEW(shape));
    }
    // Remembered as well as set, because WM_SETCURSOR has to reapply
    // it on every pointer move over the client area.
    ctx->active_cursor = cursor;
    if (ctx->cursors[index] != NULL) SetCursor(ctx->cursors[index]);
}

static void *np_get_native_window_handle(GfxPlatformBackend *self) { return &platform_of(self)->ctx->window_handle; }

static void np_set_trace_log_callback(GfxPlatformBackend *self, GfxTraceLogCallback callback) {
    // No internal diagnostic log stream of its own to redirect, same
    // as the X11 and Cocoa backends.
    (void)self;
    (void)callback;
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
    np_supports_window_title_bar_toggle,
    np_is_window_title_bar_visible,
    np_set_window_title_bar_visible,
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
    (void)self;
    // SystemParametersInfo reports both as small opaque indices rather
    // than times: the delay is 0..3 meaning 250ms..1000ms in 250ms
    // steps, and the speed is 0..31 meaning roughly 2.5..30 repeats
    // per second, linearly. Both conversions are the ones the Win32
    // docs give for SPI_GETKEYBOARDDELAY/SPI_GETKEYBOARDSPEED.
    DWORD delay_index = 0;
    DWORD speed_index = 0;
    if (!SystemParametersInfoW(SPI_GETKEYBOARDDELAY, 0, &delay_index, 0)) return false;
    if (!SystemParametersInfoW(SPI_GETKEYBOARDSPEED, 0, &speed_index, 0)) return false;
    const double delay = 0.25 * (double)(delay_index + 1);
    const double repeats_per_sec = 2.5 + (27.5 * (double)speed_index / 31.0);
    if (repeats_per_sec <= 0.0) return false;
    if (delay_sec != NULL) *delay_sec = delay;
    if (interval_sec != NULL) *interval_sec = 1.0 / repeats_per_sec;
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
