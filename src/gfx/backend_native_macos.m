// The macOS platform layer of the native backend: Cocoa/NSOpenGL
// windowing/input/context, the platform counterpart of the X11/GLX
// implementation in gfx/backend_native.c (exactly one platform layer is
// compiled per platform, selected in CMakeLists.txt). The renderer2d/
// text/renderer3d/audio units are shared (backend_native_renderer2d.c
// etc.); they reach this file only through the gfx_native_context_*
// functions declared in gfx/backend_native_internal.h, so everything
// Cocoa stays confined here the same way everything Xlib stays confined
// to backend_native.c. backend_native_set.c builds the backend set from
// this file's gfx_native_context_new / gfx_native_platform_new /
// gfx_native_input_new.
//
// Plain Objective-C, manual reference counting (as the Objective-C++
// original was compiled: no -fobjc-arc) -- C_MIGRATION_PLAN.md D7.
// Syntax-checked against stub framework headers only: not compiled with
// the real SDK here and not run on macOS.
//
// Deliberate differences from the X11 backend, all macOS-shaped:
//   - Command maps to GFX_KEY_LEFT_SUPER/RIGHT_SUPER and Option to
//     LEFT_ALT/RIGHT_ALT, so mep's Super/Alt chords land on the keys a Mac
//     user expects to press.
//   - The GL surface is created at 1x (wantsBestResolutionOpenGLSurface
//     NO): mep lays its UI out in framebuffer pixels with no DPI scale
//     factor anywhere, so a Retina-resolution surface would render
//     everything at half size. 1x keeps sizes right (the window server
//     upscales); proper HiDPI support is future work.
//   - WaitEvents with an extra_fd (mep's wake pipe) blocks on the Cocoa
//     event queue alone: there is no selectable fd for that queue, so a
//     GCD read source watches the pipe on a background queue and, when it
//     becomes readable, posts an application-defined NSEvent that wakes
//     the wait. It used to wait in 10 ms slices, polling the pipe between
//     them -- 100 wake-ups a second for an editor doing nothing
//     (plans/PERFORMANCE_PLAN.md 3.3).
//   - OpenGL is deprecated on macOS but fully functional (GL 4.1 core
//     via NSOpenGLProfileVersion3_2Core, a superset of the 3.3 core
//     feature set the renderers use); GL_SILENCE_DEPRECATION below keeps
//     the SDK's deprecation warnings out of a -Werror build.

#define GL_SILENCE_DEPRECATION 1

// GL_SILENCE_DEPRECATION covers the OpenGL framework's own symbols but
// not AppKit's NSOpenGL-adjacent members (setView:, the
// wantsBestResolutionOpenGLSurface property) -- using NSOpenGL here is
// this backend's deliberate, documented choice (see the top comment), so
// the deprecation nags are silenced for this one file rather than fought
// call site by call site.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#import <Cocoa/Cocoa.h>
#include <dispatch/dispatch.h>

#include <dlfcn.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>

#include "base/mem.h"
#include "base/thread.h"
#include "gfx/backend_native_internal.h"
#include "gfx/gl_loader.h"
#include "gfx/native_window_handle.h"

@class MepGLView;
@class MepWindowDelegate;
@class MepAppDelegate;

enum { kKeyCount = (int)GFX_KEY_UP + 1 };

// Same role as backend_native.c's monotonic_seconds: its own epoch,
// only ever compared against itself (frame pacing below).
static double monotonic_seconds(void) {
    static int64_t start = -1;
    const int64_t now = time_monotonic_ns();
    if (start < 0) start = now;
    return (double)(now - start) / 1e9;
}

// macOS virtual keycodes (Carbon's kVK_* values -- stable hardware
// positions, the same "physical key, not typed character" identity the
// X11 backend's XLookupKeysym(index 0) gives) -> GfxKey.
static GfxKey key_from_key_code(unsigned short code) {
    switch (code) {
        case 0x00: return GFX_KEY_A;
        case 0x0B: return GFX_KEY_B;
        case 0x08: return GFX_KEY_C;
        case 0x02: return GFX_KEY_D;
        case 0x0E: return GFX_KEY_E;
        case 0x03: return GFX_KEY_F;
        case 0x05: return GFX_KEY_G;
        case 0x04: return GFX_KEY_H;
        case 0x22: return GFX_KEY_I;
        case 0x26: return GFX_KEY_J;
        case 0x28: return GFX_KEY_K;
        case 0x25: return GFX_KEY_L;
        case 0x2E: return GFX_KEY_M;
        case 0x2D: return GFX_KEY_N;
        case 0x1F: return GFX_KEY_O;
        case 0x23: return GFX_KEY_P;
        case 0x0C: return GFX_KEY_Q;
        case 0x0F: return GFX_KEY_R;
        case 0x01: return GFX_KEY_S;
        case 0x11: return GFX_KEY_T;
        case 0x20: return GFX_KEY_U;
        case 0x09: return GFX_KEY_V;
        case 0x0D: return GFX_KEY_W;
        case 0x07: return GFX_KEY_X;
        case 0x10: return GFX_KEY_Y;
        case 0x06: return GFX_KEY_Z;
        case 0x1D: return GFX_KEY_ZERO;
        case 0x12: return GFX_KEY_ONE;
        case 0x13: return GFX_KEY_TWO;
        case 0x14: return GFX_KEY_THREE;
        case 0x15: return GFX_KEY_FOUR;
        case 0x17: return GFX_KEY_FIVE;
        case 0x16: return GFX_KEY_SIX;
        case 0x1A: return GFX_KEY_SEVEN;
        case 0x1C: return GFX_KEY_EIGHT;
        case 0x19: return GFX_KEY_NINE;
        case 0x2A: return GFX_KEY_BACKSLASH;
        case 0x33: return GFX_KEY_BACKSPACE;  // kVK_Delete: the Mac "delete" key is backspace
        case 0x75: return GFX_KEY_DELETE;     // kVK_ForwardDelete
        case 0x7D: return GFX_KEY_DOWN;
        case 0x77: return GFX_KEY_END;
        case 0x24: return GFX_KEY_ENTER;
        case 0x18: return GFX_KEY_EQUAL;
        case 0x35: return GFX_KEY_ESCAPE;
        case 0x73: return GFX_KEY_HOME;
        case 0x72: return GFX_KEY_INSERT;  // kVK_Help -- the closest thing a Mac keyboard has
        case 0x4C: return GFX_KEY_KP_ENTER;
        case 0x7B: return GFX_KEY_LEFT;
        case 0x3A: return GFX_KEY_LEFT_ALT;  // Option
        case 0x21: return GFX_KEY_LEFT_BRACKET;
        case 0x3B: return GFX_KEY_LEFT_CONTROL;
        case 0x38: return GFX_KEY_LEFT_SHIFT;
        case 0x37: return GFX_KEY_LEFT_SUPER;  // Command
        case 0x1B: return GFX_KEY_MINUS;
        case 0x79: return GFX_KEY_PAGE_DOWN;
        case 0x74: return GFX_KEY_PAGE_UP;
        case 0x7C: return GFX_KEY_RIGHT;
        case 0x3D: return GFX_KEY_RIGHT_ALT;
        case 0x1E: return GFX_KEY_RIGHT_BRACKET;
        case 0x3E: return GFX_KEY_RIGHT_CONTROL;
        case 0x3C: return GFX_KEY_RIGHT_SHIFT;
        case 0x36: return GFX_KEY_RIGHT_SUPER;
        case 0x31: return GFX_KEY_SPACE;
        case 0x30: return GFX_KEY_TAB;
        case 0x7E: return GFX_KEY_UP;
        default: return GFX_KEY_NONE;
    }
}

// Same bound and reason as backend_native.c's kMaxQueuedEvents.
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
//
// The Cocoa counterpart of backend_native.c's GfxNativeContext.
// Edge-triggered state (pressed/repeat/released) is cleared at the top of
// WindowShouldClose() and repopulated by the view/delegate callbacks that
// fire while that same call pumps the Cocoa event queue.
struct GfxNativeContext {
    NSWindow *window;
    MepGLView *view;
    NSOpenGLContext *gl_context;
    MepWindowDelegate *window_delegate;
    MepAppDelegate *app_delegate;

    GfxNativeWindowHandle window_handle;  // {NSWindow*, 0}, exposed via GetNativeWindowHandle()

    bool should_close;
    GfxKey exit_key;
    // SetTargetFPS's frame cap -- identical semantics to the X11
    // backend's (see gfx_native_context_swap_buffers there for the full
    // story).
    int target_fps;
    double frame_deadline;
    void (*flush_2d)(void *user);  // gfx_native_context_flush_2d
    void *flush_2d_user;
    void (*flush_2d_free)(void *user);
    bool events_this_frame;  // EventsThisFrame
    bool focus_lost;         // set on resign-key, cleared each poll
    // Whether the window has its title bar (traffic lights). Off by
    // default -- see apply_title_bar_style.
    bool titlebar_visible;

    bool key_down[kKeyCount];
    bool key_pressed[kKeyCount];
    bool key_repeat[kKeyCount];
    bool key_released[kKeyCount];
    EventQueue key_queue;   // GfxKey ordinals, drained by GetKeyPressed
    EventQueue char_queue;  // Unicode codepoints, drained by GetCharPressed

    bool mouse_down[3];
    // The left button went down with Control held: a Ctrl-click, the Mac's
    // right-click, so its release is the right button's too.
    bool ctrl_click;
    bool mouse_pressed[3];
    bool mouse_released[3];
    double mouse_x, mouse_y;
    double scroll_x, scroll_y;
};

// -- Cocoa glue object declarations ------------------------------------------
// Declared before the helpers below so those can message them (a forward
// @class alone can't receive messages).

// The content view: first responder for the window, translating NSEvents
// into context state. Flipped so its coordinate origin is the top-left
// like every other gfx coordinate.
@interface MepGLView : NSView {
  @public
    GfxNativeContext *ctx;
}
@end

// A window that can take the keyboard without a title bar: AppKit only
// lets a titled window become key/main unless the subclass says
// otherwise, and mep's window is borderless whenever its title bar is
// hidden (the default -- apply_title_bar_style).
@interface MepWindow : NSWindow {
  @public
    // Set around a programmatic resize (MaximizeWindow) to skip AppKit's
    // resize animation: restoring a maximized window at startup animated
    // the zoom for ~260 ms before mep could draw its first frame
    // (plans/PERFORMANCE_PLAN.md 3.5). The title bar's own zoom button
    // still animates as usual.
    BOOL noResizeAnimation;
}
@end

@interface MepWindowDelegate : NSObject <NSWindowDelegate> {
  @public
    GfxNativeContext *ctx;
}
@end

@interface MepAppDelegate : NSObject <NSApplicationDelegate> {
  @public
    GfxNativeContext *ctx;
}
@end

GfxNativeContext *gfx_native_context_new(void) {
    GfxNativeContext *ctx = (GfxNativeContext *)xcalloc(1, sizeof *ctx);
    ctx->exit_key = GFX_KEY_NONE;
    ctx->frame_deadline = -1.0;
    ctx->events_this_frame = true;
    ctx->titlebar_visible = false;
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

// Puts the window's style mask in line with ctx->titlebar_visible. Hidden
// means borderless-but-resizable (no title bar, no traffic lights), the
// way iTerm2's "No Title Bar" window style does it; the frame is kept, so
// the content view grows into the strip the title bar gave up (or gives
// it back) and the next frame simply sees a new screen size. Left alone
// while full screen: AppKit's full screen needs a titled window, so
// SetWindowFullscreen restores the title bar going in and
// windowDidExitFullScreen calls this again coming out.
static void apply_title_bar_style(GfxNativeContext *ctx) {
    if (ctx->window == nil) return;
    if (([ctx->window styleMask] & NSWindowStyleMaskFullScreen) != 0) return;
    NSUInteger style = NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
    if (ctx->titlebar_visible) style |= NSWindowStyleMaskTitled;
    if ([ctx->window styleMask] == style) return;
    // setStyleMask keeps the content size and moves the frame edge; keep
    // the frame instead, so the window stays put and its content takes
    // over (or gives back) the title bar's strip.
    const NSRect frame = [ctx->window frame];
    [ctx->window setStyleMask:style];
    [ctx->window setFrame:frame display:YES];
    [ctx->window setHasShadow:YES];
    [ctx->window makeFirstResponder:ctx->view];
    [ctx->gl_context update];
    ctx->events_this_frame = true;
}

void gfx_native_context_framebuffer_size(GfxNativeContext *ctx, int *w, int *h) {
    if (ctx->view == nil) {
        *w = *h = 0;
        return;
    }
    // 1x surface (wantsBestResolutionOpenGLSurface NO): the GL drawable
    // is exactly the view's bounds in points, so no backing conversion.
    NSRect bounds = [ctx->view bounds];
    *w = (int)bounds.size.width;
    *h = (int)bounds.size.height;
}

// Ends the frame: presents it, then applies SetTargetFPS's pacing cap.
// Same structure and semantics as the X11 backend's (see the long
// comment there); only the present call itself differs.
void gfx_native_context_swap_buffers(GfxNativeContext *ctx) {
    [ctx->gl_context flushBuffer];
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
    // std::this_thread::sleep_for(duration<double>) before: libc++ sleeps
    // with nanosleep, resumed after a signal.
    const double secs = ctx->frame_deadline - now;
    struct timespec ts;
    ts.tv_sec = (time_t)secs;
    ts.tv_nsec = (long)((secs - (double)ts.tv_sec) * 1e9);
    while (nanosleep(&ts, &ts) != 0) {
    }
}

// Releases every held key, reporting each as released this frame -- same
// stuck-modifier insurance as the X11 backend's release_all_keys (Cmd-Tab
// is macOS's alt-tab: mep sees Cmd go down, the system takes Tab, and
// the resign-key that follows is the only release signal mep gets).
static void release_all_keys(GfxNativeContext *ctx) {
    for (int i = 0; i < kKeyCount; i++) {
        if (ctx->key_down[i]) ctx->key_released[i] = true;
        ctx->key_down[i] = false;
    }
}

static void handle_key_change(GfxNativeContext *ctx, GfxKey k, bool down, bool is_repeat) {
    if (k == GFX_KEY_NONE) return;
    const int idx = (int)k;
    if (down) {
        if (!ctx->key_down[idx]) {
            ctx->key_down[idx] = true;
            ctx->key_pressed[idx] = true;
            queue_push(&ctx->key_queue, (unsigned int)idx);
            if (ctx->exit_key != GFX_KEY_NONE && k == ctx->exit_key) ctx->should_close = true;
        } else if (is_repeat) {
            ctx->key_repeat[idx] = true;
        }
    } else {
        ctx->key_down[idx] = false;
        ctx->key_released[idx] = true;
    }
}

// Text input for one keyDown: the typed characters, with the same
// "no char events under a shortcut modifier" invariant the X11 backend
// enforces for its GetCharPressed consumers (Command/Control/Option all
// count -- Option because mep uses Alt as a chord modifier, so Option
// deliberately does not compose international characters here, matching
// X11's Mod1 suppression). Cocoa reports named keys (arrows, F-keys,
// Home/End, ...) as codepoints in the function-key private-use range
// 0xF700-0xF8FF, and Backspace/Enter/Escape/Delete as the same legacy
// ASCII control codes X11 does -- both filtered for the same
// double-handling reason documented at length in backend_native.c.
static void handle_typed_characters(GfxNativeContext *ctx, NSEvent *event) {
    const NSEventModifierFlags mods = [event modifierFlags];
    if ((mods & (NSEventModifierFlagCommand | NSEventModifierFlagControl | NSEventModifierFlagOption)) != 0) return;
    NSString *chars = [event characters];
    const NSUInteger len = [chars length];
    for (NSUInteger i = 0; i < len; i++) {
        unsigned int cp = [chars characterAtIndex:i];
        // Combine UTF-16 surrogate pairs into one codepoint.
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < len) {
            const unsigned int low = [chars characterAtIndex:i + 1];
            if (low >= 0xDC00 && low <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                i++;
            }
        }
        if (cp >= 0xF700 && cp <= 0xF8FF) continue;  // function-key range (arrows, F-keys, ...)
        const unsigned int kBackspace = 0x08, kLineFeed = 0x0A, kCarriageReturn = 0x0D, kEscape = 0x1B, kDelete = 0x7F;
        if (cp == kBackspace || cp == kLineFeed || cp == kCarriageReturn || cp == kEscape || cp == kDelete) continue;
        queue_push(&ctx->char_queue, cp);
    }
}

static void handle_mouse_button(GfxNativeContext *ctx, int idx, bool down) {
    if (idx < 0 || idx > 2) return;
    if (down) {
        ctx->mouse_down[idx] = true;
        ctx->mouse_pressed[idx] = true;
    } else {
        ctx->mouse_down[idx] = false;
        ctx->mouse_released[idx] = true;
    }
}

static void handle_mouse_move(GfxNativeContext *ctx, NSEvent *event) {
    // The view is flipped (see MepGLView), so converted coordinates are
    // already top-left-origin, matching what every gfx caller expects.
    const NSPoint p = [ctx->view convertPoint:[event locationInWindow] fromView:nil];
    ctx->mouse_x = p.x;
    ctx->mouse_y = p.y;
}

// -- Cocoa glue object implementations ----------------------------------------

@implementation MepGLView
- (BOOL)isFlipped {
    return YES;
}
- (BOOL)acceptsFirstResponder {
    return YES;
}
- (BOOL)canBecomeKeyView {
    return YES;
}
- (void)keyDown:(NSEvent *)event {
    // Deliberately no [super keyDown:]: an unhandled keyDown reaching
    // NSView's default implementation beeps.
    handle_key_change(ctx, key_from_key_code([event keyCode]), true, [event isARepeat]);
    handle_typed_characters(ctx, event);
}
- (BOOL)performKeyEquivalent:(NSEvent *)event {
    // Ctrl-Tab / Ctrl-Shift-Tab never reach keyDown: -- AppKit treats
    // them as key equivalents and spends them on key-view-loop focus
    // cycling (Ctrl-Tab is the "tab out of a text view" chord). mep has
    // no other key views, and binds them to next / previous tab, so
    // claim them here and feed them through the ordinary keyDown path.
    if ([event type] == NSEventTypeKeyDown && [event keyCode] == 0x30 && ([event modifierFlags] & NSEventModifierFlagControl) != 0) {
        [self keyDown:event];
        return YES;
    }
    return [super performKeyEquivalent:event];
}
- (void)keyUp:(NSEvent *)event {
    handle_key_change(ctx, key_from_key_code([event keyCode]), false, false);
}
- (void)flagsChanged:(NSEvent *)event {
    // One flagsChanged fires per modifier press and per release; which of
    // the two it was is read from the device-dependent modifier bit for
    // that specific key (the shared NSEventModifierFlagShift-style masks
    // can't distinguish releasing one of two held Shifts).
    const unsigned short code = [event keyCode];
    const GfxKey k = key_from_key_code(code);
    if (k == GFX_KEY_NONE) return;
    NSUInteger device_bit = 0;
    switch (code) {
        case 0x38: device_bit = 0x0002; break;  // NX_DEVICELSHIFTKEYMASK
        case 0x3C: device_bit = 0x0004; break;  // NX_DEVICERSHIFTKEYMASK
        case 0x3B: device_bit = 0x0001; break;  // NX_DEVICELCTLKEYMASK
        case 0x3E: device_bit = 0x2000; break;  // NX_DEVICERCTLKEYMASK
        case 0x3A: device_bit = 0x0020; break;  // NX_DEVICELALTKEYMASK
        case 0x3D: device_bit = 0x0040; break;  // NX_DEVICERALTKEYMASK
        case 0x37: device_bit = 0x0008; break;  // NX_DEVICELCMDKEYMASK
        case 0x36: device_bit = 0x0010; break;  // NX_DEVICERCMDKEYMASK
        default: return;
    }
    const bool down = ([event modifierFlags] & device_bit) != 0;
    handle_key_change(ctx, k, down, false);
}
- (void)mouseDown:(NSEvent *)event {
    // Ctrl+Cmd+drag anywhere moves the window -- with the title bar
    // hidden (the default) there is nothing else to grab it by. The click
    // never reaches mep.
    const NSEventModifierFlags move_mods = NSEventModifierFlagControl | NSEventModifierFlagCommand;
    if (([event modifierFlags] & move_mods) == move_mods) {
        [[self window] performWindowDragWithEvent:event];
        return;
    }
    handle_mouse_move(ctx, event);
    // Ctrl-click is a right-click, as everywhere on the Mac (a trackpad
    // has no right button unless its secondary click is set up).
    ctx->ctrl_click = ([event modifierFlags] & NSEventModifierFlagControl) != 0;
    handle_mouse_button(ctx, ctx->ctrl_click ? 1 : 0, true);
}
- (void)mouseUp:(NSEvent *)event {
    handle_mouse_move(ctx, event);
    handle_mouse_button(ctx, ctx->ctrl_click ? 1 : 0, false);
    ctx->ctrl_click = false;
}
- (void)rightMouseDown:(NSEvent *)event {
    handle_mouse_move(ctx, event);
    handle_mouse_button(ctx, 1, true);
}
- (void)rightMouseUp:(NSEvent *)event {
    handle_mouse_move(ctx, event);
    handle_mouse_button(ctx, 1, false);
}
- (void)otherMouseDown:(NSEvent *)event {
    handle_mouse_move(ctx, event);
    if ([event buttonNumber] == 2) handle_mouse_button(ctx, 2, true);
}
- (void)otherMouseUp:(NSEvent *)event {
    handle_mouse_move(ctx, event);
    if ([event buttonNumber] == 2) handle_mouse_button(ctx, 2, false);
}
- (void)mouseMoved:(NSEvent *)event {
    handle_mouse_move(ctx, event);
}
- (void)mouseDragged:(NSEvent *)event {
    handle_mouse_move(ctx, event);
}
- (void)rightMouseDragged:(NSEvent *)event {
    handle_mouse_move(ctx, event);
}
- (void)otherMouseDragged:(NSEvent *)event {
    handle_mouse_move(ctx, event);
}
- (void)scrollWheel:(NSEvent *)event {
    double dx = [event scrollingDeltaX];
    double dy = [event scrollingDeltaY];
    if ([event hasPreciseScrollingDeltas]) {
        // Trackpad/Magic Mouse deltas are in pixels; a conventional
        // wheel "line" is ~12px, and gfx callers consume wheel units.
        dx /= 12.0;
        dy /= 12.0;
    }
    ctx->scroll_x += dx;
    ctx->scroll_y += dy;
}
@end

@implementation MepWindow
- (NSTimeInterval)animationResizeTime:(NSRect)newFrame {
    return noResizeAnimation ? 0.0 : [super animationResizeTime:newFrame];
}
- (BOOL)canBecomeKeyWindow {
    return YES;
}
- (BOOL)canBecomeMainWindow {
    return YES;
}
@end

@implementation MepWindowDelegate
- (BOOL)windowShouldClose:(NSWindow *)sender {
    (void)sender;
    // mep decides when to actually close (unsaved-changes prompts, session
    // save) -- report the request and keep the window, same as the X11
    // backend's WM_DELETE_WINDOW handling.
    ctx->should_close = true;
    return NO;
}
- (void)windowDidResize:(NSNotification *)notification {
    (void)notification;
    [ctx->gl_context update];
}
- (void)windowDidMove:(NSNotification *)notification {
    (void)notification;
    [ctx->gl_context update];
}
- (void)windowDidExitFullScreen:(NSNotification *)notification {
    (void)notification;
    apply_title_bar_style(ctx);
}
- (void)windowDidResignKey:(NSNotification *)notification {
    (void)notification;
    release_all_keys(ctx);
    ctx->focus_lost = true;
}
@end

@implementation MepAppDelegate
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender {
    (void)sender;
    // Dock "Quit" / Cmd-Q route here: convert to mep's own close request
    // instead of letting Cocoa kill the process out from under it.
    ctx->should_close = true;
    return NSTerminateCancel;
}
@end

// -- Wake pipe -> Cocoa event queue ------------------------------------------

// The NSEvent subtype WaitEvents' pipe watcher posts. The event pump drops
// these unsent and does not count them as input (they would otherwise hold
// mep at full frame rate as if someone were typing).
enum { kWakeEventSubtype = 0x6d65 };  // "me"

// Watches `fd` (the main loop's wake pipe) and posts one wake event the
// next time it becomes readable after arm_wake_watcher. The source
// suspends itself after firing (the pipe stays readable until the main
// loop drains it, and a level-triggered source would otherwise post an
// event per run).
typedef struct WakeWatcher {
    dispatch_source_t source;
    int fd;
    atomic_bool armed;
} WakeWatcher;

static WakeWatcher g_wake_watcher = {NULL, -1, false};

static void arm_wake_watcher(int fd) {
    WakeWatcher *w = &g_wake_watcher;
    if (w->fd != fd) {
        if (w->source) return;  // (one pipe per process; never a different fd)
        w->fd = fd;
        w->source = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)fd, 0,
                                           dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0));
        if (!w->source) return;
        dispatch_source_t src = w->source;
        dispatch_source_set_event_handler(src, ^{
          if (!atomic_exchange(&g_wake_watcher.armed, false)) return;
          dispatch_suspend(src);
          NSEvent *wake = [NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                             location:NSZeroPoint
                                        modifierFlags:0
                                            timestamp:0
                                         windowNumber:0
                                              context:nil
                                              subtype:kWakeEventSubtype
                                                data1:0
                                                data2:0];
          [NSApp postEvent:wake atStart:NO];
        });
        atomic_store(&w->armed, true);
        dispatch_resume(src);  // (a new source starts suspended)
        return;
    }
    if (w->source && !atomic_exchange(&w->armed, true)) dispatch_resume(w->source);
}

static bool is_wake_event(NSEvent *event) {
    return [event type] == NSEventTypeApplicationDefined && [event subtype] == kWakeEventSubtype;
}

// -- Platform ---------------------------------------------------------------

typedef struct NativePlatform {
    GfxPlatformBackend base;
    GfxNativeContext *ctx;
    double last_frame_time;
} NativePlatform;

static NativePlatform *platform_of(GfxPlatformBackend *b) { return (NativePlatform *)(void *)b; }

static void *load_proc_address(const char *name) {
    // The OpenGL framework is linked in, so its symbols -- including
    // every post-1.1 entry point -- resolve from the process image.
    return dlsym(RTLD_DEFAULT, name);
}

static void np_init_window(GfxPlatformBackend *self, int width, int height, const char *title) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        // tools/bench_live.py (plans/PERFORMANCE_PLAN.md): a benchmark
        // window sits unfocused behind the terminal, where App Nap and
        // background QoS would move it to efficiency cores and coalesce
        // its timers -- 20-500% swings between identical runs. Opted
        // out for the life of the process, only when asked to (once:
        // the C++ original's function-local static).
        if (getenv("MEP_BENCH_NO_THROTTLE")) {
            static const void *bench_activity = NULL;
            if (bench_activity == NULL) {
                bench_activity = CFBridgingRetain([[NSProcessInfo processInfo]
                    beginActivityWithOptions:(NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical)
                                      reason:@"mep benchmark run"]);
            }
            (void)bench_activity;
        }
        // Not a bundle's own process (started from a terminal, or as
        // the child of mep.app's launcher): no icon of its own, so the
        // Dock tile takes the installed logo.
        if ([[NSBundle mainBundle] bundleIdentifier] == nil) {
            NSString *exe = [[NSBundle mainBundle] executablePath];
            NSString *logo = [[[[exe stringByResolvingSymlinksInPath] stringByDeletingLastPathComponent]
                stringByDeletingLastPathComponent] stringByAppendingPathComponent:@"share/mep/assets/mep-light.png"];
            NSImage *icon = [[NSImage alloc] initWithContentsOfFile:logo];
            if (icon) [NSApp setApplicationIconImage:icon];
        }

        ctx->app_delegate = [[MepAppDelegate alloc] init];
        ctx->app_delegate->ctx = ctx;
        [NSApp setDelegate:ctx->app_delegate];

        // Minimal menu bar: just the application menu with Quit, so
        // Cmd-Q works and the app looks normal in the menu bar.
        NSMenu *menubar = [[NSMenu alloc] init];
        NSMenuItem *app_item = [[NSMenuItem alloc] init];
        [menubar addItem:app_item];
        NSMenu *app_menu = [[NSMenu alloc] init];
        NSMenuItem *quit_item = [[NSMenuItem alloc] initWithTitle:@"Quit mep" action:@selector(terminate:) keyEquivalent:@"q"];
        [app_menu addItem:quit_item];
        [app_item setSubmenu:app_menu];
        [NSApp setMainMenu:menubar];

        [NSApp finishLaunching];

        // No title bar to start with (ctx->titlebar_visible's default);
        // apply_title_bar_style and SetWindowTitleBarVisible add it back
        // on request.
        const NSUInteger style = NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable |
                                 (ctx->titlebar_visible ? NSWindowStyleMaskTitled : 0);
        ctx->window = [[MepWindow alloc] initWithContentRect:NSMakeRect(0, 0, (CGFloat)width, (CGFloat)height)
                                                   styleMask:style
                                                     backing:NSBackingStoreBuffered
                                                       defer:NO];
        if (ctx->window == nil) {
            fprintf(stderr, "gfx native: NSWindow creation failed\n");
            abort();
        }
        [ctx->window setTitle:[NSString stringWithUTF8String:title]];
        [ctx->window setAcceptsMouseMovedEvents:YES];
        [ctx->window setReleasedWhenClosed:NO];
        [ctx->window setHasShadow:YES];
        // Fullscreen is a first-class window state mep requests
        // (SetWindowFullscreen), not just a user gesture.
        [ctx->window setCollectionBehavior:[ctx->window collectionBehavior] | NSWindowCollectionBehaviorFullScreenPrimary];

        ctx->view = [[MepGLView alloc] initWithFrame:NSMakeRect(0, 0, (CGFloat)width, (CGFloat)height)];
        ctx->view->ctx = ctx;
        // 1x GL surface -- see this file's top comment on Retina.
        [ctx->view setWantsBestResolutionOpenGLSurface:NO];
        [ctx->window setContentView:ctx->view];
        [ctx->window makeFirstResponder:ctx->view];

        ctx->window_delegate = [[MepWindowDelegate alloc] init];
        ctx->window_delegate->ctx = ctx;
        [ctx->window setDelegate:ctx->window_delegate];

        const NSOpenGLPixelFormatAttribute attrs[] = {
            NSOpenGLPFAOpenGLProfile,
            NSOpenGLProfileVersion3_2Core,  // 3.2+ core: GL 4.1 in practice
            NSOpenGLPFAColorSize,
            24,
            NSOpenGLPFAAlphaSize,
            8,
            NSOpenGLPFADepthSize,
            24,
            NSOpenGLPFADoubleBuffer,
            NSOpenGLPFAAccelerated,
            0,
        };
        NSOpenGLPixelFormat *pixel_format = [[NSOpenGLPixelFormat alloc] initWithAttributes:attrs];
        if (pixel_format == nil) {
            fprintf(stderr, "gfx native: NSOpenGLPixelFormat creation failed\n");
            abort();
        }
        ctx->gl_context = [[NSOpenGLContext alloc] initWithFormat:pixel_format shareContext:nil];
        if (ctx->gl_context == nil) {
            fprintf(stderr, "gfx native: NSOpenGLContext creation failed\n");
            abort();
        }

        [ctx->window center];
        [ctx->window makeKeyAndOrderFront:nil];

        [ctx->gl_context setView:ctx->view];
        [ctx->gl_context makeCurrentContext];
        [ctx->gl_context update];

        if (!gfxgl_load_functions(load_proc_address)) {
            fprintf(stderr, "gfx native: LoadGLFunctions failed\n");
            abort();
        }

        GLint swap_interval = 1;
        [ctx->gl_context setValues:&swap_interval forParameter:NSOpenGLContextParameterSwapInterval];

        ctx->window_handle.display = (void *)ctx->window;
        ctx->window_handle.window = 0;

        [NSApp activateIgnoringOtherApps:YES];
    }
}

static void np_close_window(GfxPlatformBackend *self) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    @autoreleasepool {
        if (ctx->gl_context != nil) {
            [NSOpenGLContext clearCurrentContext];
            [ctx->gl_context clearDrawable];
            ctx->gl_context = nil;
        }
        if (ctx->window != nil) {
            [ctx->window setDelegate:nil];
            [ctx->window close];
            ctx->window = nil;
        }
        ctx->view = nil;
        ctx->window_delegate = nil;
    }
}

static bool np_is_window_ready(GfxPlatformBackend *self) { return platform_of(self)->ctx->window != nil; }

static bool np_events_this_frame(GfxPlatformBackend *self) { return platform_of(self)->ctx->events_this_frame; }

static void np_wait_events(GfxPlatformBackend *self, double timeout_sec, int extra_fd) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    if (ctx->window == nil || timeout_sec <= 0.0) return;
    @autoreleasepool {
        if (extra_fd < 0) {
            // Block on the event queue alone (dequeue:NO -- the next
            // WindowShouldClose poll is what consumes it).
            [NSApp nextEventMatchingMask:NSEventMaskAny
                               untilDate:[NSDate dateWithTimeIntervalSinceNow:timeout_sec]
                                  inMode:NSDefaultRunLoopMode
                                 dequeue:NO];
            return;
        }
        // Already readable: nothing to wait for.
        {
            fd_set fds;
            FD_ZERO(&fds);
            FD_SET(extra_fd, &fds);
            struct timeval tv = {0, 0};
            if (select(extra_fd + 1, &fds, NULL, NULL, &tv) > 0) return;
        }
        // One blocking wait on the event queue; the pipe's watcher posts
        // a wake event into it when the pipe becomes readable (see this
        // file's top comment).
        arm_wake_watcher(extra_fd);
        [NSApp nextEventMatchingMask:NSEventMaskAny
                           untilDate:[NSDate dateWithTimeIntervalSinceNow:timeout_sec]
                              inMode:NSDefaultRunLoopMode
                             dequeue:NO];
    }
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
    @autoreleasepool {
        for (;;) {
            NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                untilDate:[NSDate distantPast]
                                                   inMode:NSDefaultRunLoopMode
                                                  dequeue:YES];
            if (event == nil) break;
            if (is_wake_event(event)) continue;  // (only ever meant to end a wait)
            ctx->events_this_frame = true;
            // sendEvent routes to MepGLView's responder methods (keys,
            // mouse) and to the window/system for everything else.
            [NSApp sendEvent:event];
        }
    }
    return ctx->should_close;
}

static void np_set_window_resizable(GfxPlatformBackend *self) {
    (void)self;
    // The window is created with NSWindowStyleMaskResizable --
    // nothing to configure, same as the X11 backend.
}

static void np_maximize_window(GfxPlatformBackend *self) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    if (ctx->window == nil || [ctx->window isZoomed]) return;
    MepWindow *w = [ctx->window isKindOfClass:[MepWindow class]] ? (MepWindow *)ctx->window : nil;
    if (w) w->noResizeAnimation = YES;
    [ctx->window zoom:nil];
    if (w) w->noResizeAnimation = NO;
}

static bool np_is_window_maximized(GfxPlatformBackend *self) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    if (ctx->window == nil) return false;
    if (([ctx->window styleMask] & NSWindowStyleMaskFullScreen) != 0) return false;
    return [ctx->window isZoomed];
}

static void np_set_window_fullscreen(GfxPlatformBackend *self, bool on) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    if (ctx->window == nil) return;
    const bool is_fullscreen = ([ctx->window styleMask] & NSWindowStyleMaskFullScreen) != 0;
    if (is_fullscreen == on) return;
    // A borderless window can't enter AppKit full screen; give it its
    // title bar back for the trip (windowDidExitFullScreen re-applies
    // ctx->titlebar_visible on the way out).
    if (on && ([ctx->window styleMask] & NSWindowStyleMaskTitled) == 0) {
        [ctx->window setStyleMask:[ctx->window styleMask] | NSWindowStyleMaskTitled];
    }
    [ctx->window toggleFullScreen:nil];
}

static bool np_supports_window_title_bar_toggle(GfxPlatformBackend *self) {
    (void)self;
    return true;
}

static bool np_is_window_title_bar_visible(GfxPlatformBackend *self) { return platform_of(self)->ctx->titlebar_visible; }

static void np_set_window_title_bar_visible(GfxPlatformBackend *self, bool visible) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    ctx->titlebar_visible = visible;
    @autoreleasepool {
        apply_title_bar_style(ctx);
    }
}

static void np_set_target_fps(GfxPlatformBackend *self, int fps) {
    GfxNativeContext *ctx = platform_of(self)->ctx;
    const int capped = fps > 0 ? fps : 0;
    if (capped != ctx->target_fps) ctx->frame_deadline = -1.0;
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
    (void)self;
    *out_len = 0;
    @autoreleasepool {
        NSString *text = [[NSPasteboard generalPasteboard] stringForType:NSPasteboardTypeString];
        if (text == nil) return xstrndup("", 0);
        const char *utf8 = [text UTF8String];
        if (utf8 == NULL) return xstrndup("", 0);
        *out_len = strlen(utf8);
        return xstrndup(utf8, *out_len);
    }
}

static void np_set_clipboard_text(GfxPlatformBackend *self, const char *text, size_t text_len) {
    (void)self;
    // NUL-terminated, as the C++ original's std::string::c_str() was (so
    // the text ends at an embedded NUL there too).
    char *copy = xstrndup(text, text_len);
    @autoreleasepool {
        NSPasteboard *pasteboard = [NSPasteboard generalPasteboard];
        [pasteboard clearContents];
        [pasteboard setString:[NSString stringWithUTF8String:copy] forType:NSPasteboardTypeString];
    }
    free(copy);
}

static void np_set_mouse_cursor(GfxPlatformBackend *self, GfxMouseCursor cursor) {
    (void)self;
    @autoreleasepool {
        NSCursor *ns_cursor = nil;
        switch (cursor) {
            case GFX_MOUSE_CURSOR_DEFAULT: ns_cursor = [NSCursor arrowCursor]; break;
            case GFX_MOUSE_CURSOR_POINTING_HAND: ns_cursor = [NSCursor pointingHandCursor]; break;
            case GFX_MOUSE_CURSOR_RESIZE_EW: ns_cursor = [NSCursor resizeLeftRightCursor]; break;
            case GFX_MOUSE_CURSOR_RESIZE_NS: ns_cursor = [NSCursor resizeUpDownCursor]; break;
        }
        if (ns_cursor != nil) [ns_cursor set];
    }
}

static void *np_get_native_window_handle(GfxPlatformBackend *self) { return &platform_of(self)->ctx->window_handle; }

static void np_set_trace_log_callback(GfxPlatformBackend *self, GfxTraceLogCallback callback) {
    // No internal diagnostic log stream to redirect, same as the X11
    // backend (see its comment).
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
    NULL,  // set_keyboard_focus_proxy: a no-op (an X11 problem; the C++ original left the default)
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
    // The user's System Settings values, directly -- no caching
    // needed (no server round-trip, unlike XkbGetAutoRepeatRate).
    const double delay = (double)[NSEvent keyRepeatDelay];
    const double interval = (double)[NSEvent keyRepeatInterval];
    if (delay <= 0.0 || interval <= 0.0) return false;
    if (delay_sec != NULL) *delay_sec = delay;
    if (interval_sec != NULL) *interval_sec = interval;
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
