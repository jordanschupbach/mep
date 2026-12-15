// The macOS implementor of gui_embed.h: another program's window, kept
// floating exactly over the block's area of mep's own window.
//
// macOS has no reparenting: a window belongs to the process that made it,
// and no other process can draw it inside one of its own. What it does
// allow -- with the Accessibility permission -- is moving and resizing
// another program's window, and ordering one's own window directly
// beneath any other window on the screen. So the program's window stays a
// top-level window of its own, and this backend:
//   1. Finds it (mac_adopt): among the windows on screen (CGWindowList),
//      the ordinary one owned by the program or one of its children -- the
//      largest, if it has several, and never a dialog. Its Accessibility
//      element is the app's window whose frame matches.
//   2. Places it (-placeFull:clip:): sets its position and size through
//      Accessibility to the part of the block on screen, in screen
//      coordinates. Nothing can clip another program's window, so where
//      the pane's edge would cut it off the window is *shrunk* to the
//      visible part instead. Its title bar stays: a program's window
//      keeps its frame here (there is no frameless client to pull out of
//      it, as on X11).
//   3. Keeps it over mep (-ensureAbove): mep's window is ordered directly
//      beneath it -- NSWindow's orderWindow:relativeTo: takes any window's
//      number, not only one's own. Activating mep brings mep's windows to
//      the front, over it, so the order is checked every frame and
//      mended. When other apps' windows have come between (the user was
//      in another app and came back), hiding and unhiding the program
//      first lifts its windows to just beneath mep's; ordering mep's
//      beneath the program's straight away would sink it under those
//      other windows too.
//   4. Hides it (-hide) by hiding its program, the one way to take another
//      app's window off the screen without minimising it to the Dock.
//   5. Focus: there is no shield, so the pointer always reaches the
//      program (pointer_through_only); a click into it makes its app the
//      active one, which is what "it has the keyboard" means on macOS.
//      focus(true) activates its app, focus(false) activates mep again.
//      While it has the keyboard a global key monitor (Accessibility
//      again) watches for Ctrl-\, the one key that still reaches mep.
//   6. Pictures (-capture:): ScreenCaptureKit, macOS 14 and later (older
//      ones leave no picture). Needs the Screen Recording permission,
//      asked for once; without it, too, the program leaves no picture
//      behind when it closes.
//
// Needs the Accessibility permission for mep -- or, for a mep started
// from a terminal, for that terminal: macOS attributes a command-line
// program's requests to the app that launched it (its "responsible"
// app, named in usable's message). mep.app is a signed launcher that
// keeps mep as its child for this reason (scripts/macos-app-launcher.c).
//
// Plain Objective-C (ARC) on gui_embed.h's C API (C_MIGRATION_PLAN.md D7):
// the backend and each window are NSObjects, held by the ops-table
// structs gui_embed.h hands out.

#include "gui_embed.h"

#if defined(MEP_GUI_EMBED_MACOS)

// activateIgnoringOtherApps: is deprecated but is the call that still
// takes the keyboard back from another app from a plain (non-bundled)
// program; yieldActivationToApplication: is used alongside where it
// exists.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#import <ApplicationServices/ApplicationServices.h>
#import <Cocoa/Cocoa.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <dlfcn.h>
#include <libproc.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "base/array.h"
#include "base/mem.h"
#include "gfx/native_window_handle.h"

static double mac_now(void) { return [[NSProcessInfo processInfo] systemUptime]; }

// MEP_GUI_EMBED_DEBUG=1 in the environment: what this backend does with a
// window, on stderr.
static bool mac_debug(void) {
    static int on = -1;
    if (on < 0) on = getenv("MEP_GUI_EMBED_DEBUG") != NULL;
    return on != 0;
}

static void mac_log(const char *what, CGWindowID wid, long a, long b) {
    if (mac_debug()) fprintf(stderr, "gui_embed[macos] window %u: %s %ld %ld\n", wid, what, a, b);
}

// --- CGWindowList ------------------------------------------------------------

typedef struct WindowInfo {
    CGWindowID id;
    pid_t pid;
    int layer;
    CGRect bounds;  // screen coordinates, origin top-left
} WindowInfo;

typedef ARRAY(WindowInfo) WindowInfos;

static bool dict_number_i64(CFDictionaryRef d, CFStringRef key, int64_t *out) {
    const CFNumberRef n = (CFNumberRef)CFDictionaryGetValue(d, key);
    return n != NULL && CFGetTypeID(n) == CFNumberGetTypeID() && CFNumberGetValue(n, kCFNumberSInt64Type, out);
}

// The windows `opts` selects, front to back, into `*out` (cleared first).
static void list_windows(CGWindowListOption opts, CGWindowID relative_to, WindowInfos *out) {
    array_clear(out);
    CFArrayRef list = CGWindowListCopyWindowInfo(opts, relative_to);
    if (!list) return;
    for (CFIndex k = 0; k < CFArrayGetCount(list); ++k) {
        const CFDictionaryRef d = (CFDictionaryRef)CFArrayGetValueAtIndex(list, k);
        WindowInfo w = {0, 0, 0, CGRectZero};
        int64_t id = 0, pid = 0, layer = 0;
        if (!dict_number_i64(d, kCGWindowNumber, &id) || !dict_number_i64(d, kCGWindowOwnerPID, &pid)) continue;
        dict_number_i64(d, kCGWindowLayer, &layer);
        const CFDictionaryRef bounds = (CFDictionaryRef)CFDictionaryGetValue(d, kCGWindowBounds);
        if (!bounds || !CGRectMakeWithDictionaryRepresentation(bounds, &w.bounds)) continue;
        w.id = (CGWindowID)id;
        w.pid = (pid_t)pid;
        w.layer = (int)layer;
        array_push(out, w);
    }
    CFRelease(list);
}

// Whether the window server still has the window (on screen or not).
static bool window_exists(CGWindowID id) {
    const void *ids[] = {(const void *)(uintptr_t)id};
    CFArrayRef arr = CFArrayCreate(NULL, ids, 1, NULL);
    if (!arr) return false;
    CFArrayRef desc = CGWindowListCreateDescriptionFromArray(arr);
    const bool exists = desc != NULL && CFArrayGetCount(desc) > 0;
    if (desc) CFRelease(desc);
    CFRelease(arr);
    return exists;
}

// --- Accessibility -----------------------------------------------------------

static bool ax_get_value(AXUIElementRef e, CFStringRef attr, AXValueType type, void *out) {
    CFTypeRef v = NULL;
    if (AXUIElementCopyAttributeValue(e, attr, &v) != kAXErrorSuccess || !v) return false;
    bool ok = false;
    if (CFGetTypeID(v) == AXValueGetTypeID()) {
        const AXValueRef value = (AXValueRef)v;
        ok = AXValueGetType(value) == type && AXValueGetValue(value, type, out);
    }
    CFRelease(v);
    return ok;
}

// `*out` is replaced only on success.
static bool ax_get_string(AXUIElementRef e, CFStringRef attr, Str *out) {
    CFTypeRef v = NULL;
    if (AXUIElementCopyAttributeValue(e, attr, &v) != kAXErrorSuccess || !v) return false;
    bool ok = false;
    if (CFGetTypeID(v) == CFStringGetTypeID()) {
        const CFStringRef s = (CFStringRef)v;
        const CFIndex max = CFStringGetMaximumSizeForEncoding(CFStringGetLength(s), kCFStringEncodingUTF8) + 1;
        char *buf = (char *)xcalloc((size_t)max, 1);
        if (CFStringGetCString(s, buf, max, kCFStringEncodingUTF8)) {
            str_set(out, sv_from_cstr(buf));
            ok = true;
        }
        free(buf);
    }
    CFRelease(v);
    return ok;
}

static bool ax_get_frame(AXUIElementRef win, CGRect *frame) {
    CGPoint p;
    CGSize s;
    if (!ax_get_value(win, kAXPositionAttribute, kAXValueTypeCGPoint, &p) || !ax_get_value(win, kAXSizeAttribute, kAXValueTypeCGSize, &s))
        return false;
    *frame = CGRectMake(p.x, p.y, s.width, s.height);
    return true;
}

static bool ax_set_frame(AXUIElementRef win, CGRect frame) {
    CGPoint p = frame.origin;
    CGSize s = frame.size;
    AXValueRef pv = AXValueCreate(kAXValueTypeCGPoint, &p);
    AXValueRef sv = AXValueCreate(kAXValueTypeCGSize, &s);
    bool ok = pv && sv;
    // Position first, then size, then the position again: a window near
    // the screen's edge is pushed back by a size it cannot have there,
    // and some programs anchor a resize at their bottom-left.
    if (ok) ok = AXUIElementSetAttributeValue(win, kAXPositionAttribute, pv) == kAXErrorSuccess;
    if (ok) ok = AXUIElementSetAttributeValue(win, kAXSizeAttribute, sv) == kAXErrorSuccess;
    if (ok) AXUIElementSetAttributeValue(win, kAXPositionAttribute, pv);
    if (pv) CFRelease(pv);
    if (sv) CFRelease(sv);
    return ok;
}

static bool same_rect(CGRect a, CGRect b, double tolerance) {
    return fabs(a.origin.x - b.origin.x) <= tolerance && fabs(a.origin.y - b.origin.y) <= tolerance &&
           fabs(a.size.width - b.size.width) <= tolerance && fabs(a.size.height - b.size.height) <= tolerance;
}

// A rectangle of mep's window (its content view's coordinates: pixels,
// origin top-left -- the GL surface is 1x, so a pixel is a point) in the
// screen coordinates Accessibility and CGWindowList use (points, origin
// at the top-left of the main screen).
static CGRect screen_rect_of(NSWindow *host, GuiEmbedRect r) {
    const NSRect in = NSMakeRect(r.x, r.y, r.w, r.h);
    NSView *view = host.contentView;
    const NSRect in_window = view ? [view convertRect:in toView:nil] : in;
    const NSRect on_screen = [host convertRectToScreen:in_window];
    const CGFloat main_height = [NSScreen screens].firstObject.frame.size.height;
    return CGRectMake(on_screen.origin.x, main_height - (on_screen.origin.y + on_screen.size.height), on_screen.size.width,
                      on_screen.size.height);
}

// RGBA pixels of a CGImage, at its own size, into `*out` (empty on entry;
// left empty when there are none).
static void snapshot_of(CGImageRef image, GuiEmbedSnapshot *out) {
    if (!image) return;
    const size_t w = CGImageGetWidth(image), h = CGImageGetHeight(image);
    if (w == 0 || h == 0) return;
    unsigned char *rgba = (unsigned char *)xcalloc(w * h * 4, 1);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(rgba, w, h, 8, w * 4, cs,
                                             (uint32_t)kCGImageAlphaPremultipliedLast | (uint32_t)kCGBitmapByteOrder32Big);
    if (ctx) {
        CGContextDrawImage(ctx, CGRectMake(0, 0, (CGFloat)w, (CGFloat)h), image);
        CGContextRelease(ctx);
        out->width = (int)w;
        out->height = (int)h;
        out->rgba = rgba;
        out->rgba_len = w * h * 4;
    } else {
        free(rgba);
    }
    CGColorSpaceRelease(cs);
}

// The app macOS checks this process's permissions against: the bundle
// (or terminal) that started it, appended to `out` -- nothing when
// unknown. Read through the responsibility SPI, looked up at run time
// since it is not public.
typedef pid_t (*ResponsibleFn)(pid_t);

static void responsible_app(Str *out) {
    static ResponsibleFn fn = NULL;
    static bool looked = false;
    if (!looked) {
        void *sym = dlsym(RTLD_DEFAULT, "responsibility_get_pid_responsible_for_pid");
        memcpy(&fn, &sym, sizeof fn);
        looked = true;
    }
    if (!fn) return;
    pid_t pid = fn(getpid());
    if (pid <= 0) return;
    char path[PROC_PIDPATHINFO_MAXSIZE] = {0};
    if (proc_pidpath(pid, path, sizeof path) <= 0) return;
    const StrView p = sv_from_cstr(path);
    // .../Name.app/Contents/MacOS/exe -> .../Name.app
    const StrView marker = SV_LIT(".app/Contents/MacOS/");
    size_t at = SV_NPOS;
    for (size_t from = 0;;) {
        const size_t k = sv_find(p, marker, from);
        if (k == SV_NPOS) break;
        at = k;
        from = k + 1;
    }
    str_append(out, at == SV_NPOS ? p : sv_sub(p, 0, at + 4));
}

// The key a virtual key code is on a US layout, as set_reserved_chords
// names keys (NULL for the rest): mep's own chords are named by position,
// the way its Cocoa backend reads them.
static const char *key_name(int64_t code) {
    static const struct {
        int64_t code;
        const char *name;
    } kNames[] = {
        {0, "a"},  {11, "b"}, {8, "c"},  {2, "d"},  {14, "e"}, {3, "f"},  {5, "g"},  {4, "h"},  {34, "i"},
        {38, "j"}, {40, "k"}, {37, "l"}, {46, "m"}, {45, "n"}, {31, "o"}, {35, "p"}, {12, "q"}, {15, "r"},
        {1, "s"},  {17, "t"}, {32, "u"}, {9, "v"},  {13, "w"}, {7, "x"},  {16, "y"}, {6, "z"},  {29, "0"},
        {18, "1"}, {19, "2"}, {20, "3"}, {21, "4"}, {23, "5"}, {22, "6"}, {26, "7"}, {28, "8"}, {25, "9"},
        {48, "Tab"}, {36, "CR"}, {76, "CR"}};
    for (size_t k = 0; k < sizeof kNames / sizeof kNames[0]; k++)
        if (kNames[k].code == code) return kNames[k].name;
    return NULL;
}

// The application bundle a program lives in (".../Firefox.app"), empty for
// a program outside one.
static StrView bundle_of(StrView exe) {
    const size_t at = sv_find(exe, SV_LIT(".app/"), 0);
    return at == SV_NPOS ? sv_make("", 0) : sv_sub(exe, 0, at + 4);
}

// --- The backend and its windows ---------------------------------------------

@class MepMacEmbedWindow;

@interface MepMacEmbedBackend : NSObject {
  @public
    NSWindow *host;
    pid_t self_pid;
    NSMutableSet<NSNumber *> *known;  // CGWindowIDs on screen at note_existing_windows
    id key_monitor;
    CFMachPortRef tap;
    CFRunLoopSourceRef tap_source;
    NSMutableSet<NSNumber *> *swallowed;  // keys whose press was kept from the program: so is their release
    GuiEmbedChordFn reserved;
    void *reserved_ctx;
    __unsafe_unretained MepMacEmbedWindow *release_target;
    bool capture_asked;
    bool ax_asked;
    Str why_no_window;
}
- (instancetype)initWithHost:(NSWindow *)h;
- (bool)usable:(Str *)why;
- (void)watchReleaseKey:(MepMacEmbedWindow *)w;
- (void)forget:(MepMacEmbedWindow *)w;
- (bool)screenCaptureAllowed;
- (void)askForAccessibility;
- (bool)startTap;
- (MepMacEmbedWindow *)adoptWhere:(bool (^)(const WindowInfo *w))wanted shared:(bool)shared;
@end

// What a capture in flight writes into: shared with its completion block,
// so one that lands after the window is gone writes into nothing that
// matters. Guarded by @synchronized on itself.
@interface MepCaptureState : NSObject {
  @public
    GuiEmbedSnapshot latest;
    bool inflight;
    id sc_window;  // an SCWindow (typed loosely: the class is newer than some deployment targets)
    CGRect sc_frame;  // the frame sc_window was fetched for
}
@end

@implementation MepCaptureState
- (instancetype)init {
    self = [super init];
    if (self) {
        latest = (GuiEmbedSnapshot)GUI_EMBED_SNAPSHOT_INIT;
        sc_frame = CGRectZero;
    }
    return self;
}
- (void)dealloc {
    gui_embed_snapshot_free(&latest);
}
@end

// Where the program's window was relative to mep's (-ensureAbove).
typedef enum MacWhere { MAC_ABOVE, MAC_DIRECTLY_BENEATH, MAC_BENEATH, MAC_OFF_SCREEN } MacWhere;

@interface MepMacEmbedWindow : NSObject {
  @public
    __unsafe_unretained MepMacEmbedBackend *be;  // outlives its windows
    pid_t pid;
    CGWindowID wid;
    AXUIElementRef ax_app, ax_win;  // owned
    // The window belongs to a program that has other windows the user is
    // working in (a handed-off one, adopt_handoff), so nothing here may
    // hide or unhide the program as a whole -- hiding is putting mep's
    // window over this one instead.
    bool shared;
    NSRunningApplication *app;
    MepCaptureState *capture;
    CGRect frame;  // where it was last put (screen coordinates)
    double adopted_at, last_alive_check, last_frame_check, last_lift;
    int lifts;  // lifts tried since the window was last seen above mep's
    int last_where;
    bool shown, hidden, focused, focus_asked, clipped;
    bool dead, release_requested;
    Str chord_key;  // a reserved chord kept from the program (take_reserved_chord)
    unsigned chord_mods;
}
- (instancetype)initWithBackend:(MepMacEmbedBackend *)backend
                           info:(const WindowInfo *)info
                         axApp:(AXUIElementRef)axa
                          axWin:(AXUIElementRef)axw
                         shared:(bool)is_shared;
- (void)markReleaseRequest;
- (void)markChord:(const char *)key mods:(unsigned)mods;
- (bool)isFront;
- (void)hide;
- (void)startCapture API_AVAILABLE(macos(14.0));
@end

@implementation MepMacEmbedWindow

- (instancetype)initWithBackend:(MepMacEmbedBackend *)backend
                           info:(const WindowInfo *)info
                         axApp:(AXUIElementRef)axa
                          axWin:(AXUIElementRef)axw
                         shared:(bool)is_shared {
    self = [super init];
    if (!self) return nil;
    be = backend;
    pid = info->pid;
    wid = info->id;
    ax_app = axa;
    ax_win = axw;
    shared = is_shared;
    capture = [[MepCaptureState alloc] init];
    frame = CGRectZero;
    adopted_at = 0.0;
    last_alive_check = -1.0;
    last_frame_check = -1.0;
    last_lift = -1.0;
    lifts = 0;
    last_where = -1;
    str_init(&chord_key);
    chord_mods = 0;
    app = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
    adopted_at = mac_now();
    // A program that brought itself to the front on starting (Tk does)
    // is put back behind the document: adopted, the keyboard stays
    // with mep until asked for, as it does under the X11 shield.
    mac_log("adopted; its program is in front:", wid, [self isFront], 0);
    if ([self isFront]) [NSApp activateIgnoringOtherApps:YES];
    // Off the screen until the document places it (as a window just
    // reparented into X11's unmapped container is): wherever its
    // program first opened it is not where it belongs.
    if (shared) {
        [be->host orderWindow:NSWindowAbove relativeTo:(NSInteger)wid];
    } else if (app) {
        [app hide];
        hidden = true;
    }
    return self;
}

- (void)dealloc {
    [be forget:self];
    if (!dead && !shared) {
        if (focused && [self isFront]) [NSApp activateIgnoringOtherApps:YES];
        // Still running, and hidden by this backend (its program is
        // being stopped, or has lost it): back on the screen, so a
        // program that ignores the stop is not left invisible.
        if (hidden && app) [app unhide];
    }
    CFRelease(ax_win);
    CFRelease(ax_app);
    str_free(&chord_key);
}

- (void)markReleaseRequest {
    release_requested = true;
}

- (void)markChord:(const char *)key mods:(unsigned)mods {
    str_set(&chord_key, sv_from_cstr(key));
    chord_mods = mods;
    release_requested = true;
}

// Whether its program is the active (frontmost) one.
- (bool)isFront {
    NSRunningApplication *front = [NSWorkspace sharedWorkspace].frontmostApplication;
    return front != nil && front.processIdentifier == pid;
}

- (bool)alive {
    if (dead) return false;
    const double t = mac_now();
    if (t - last_alive_check < 0.1) return true;
    last_alive_check = t;
    if ((app && app.terminated) || !window_exists(wid)) dead = true;
    return !dead;
}

// mep's window directly beneath the program's (see the top comment).
- (void)ensureAbove {
    NSWindow *h = be->host;
    const CGWindowID host_id = (CGWindowID)h.windowNumber;
    MacWhere where = MAC_OFF_SCREEN;
    WindowInfos list = ARRAY_INIT;
    list_windows(kCGWindowListOptionOnScreenAboveWindow, host_id, &list);
    for (size_t k = 0; k < list.len; k++)
        if (list.items[k].id == wid) where = MAC_ABOVE;
    if (where == MAC_OFF_SCREEN) {
        bool first = true;
        list_windows(kCGWindowListOptionOnScreenBelowWindow, host_id, &list);
        for (size_t k = 0; k < list.len; k++) {
            const WindowInfo *w = &list.items[k];
            // (Its program's other windows, and anything not an
            // ordinary window, do not count as being in between.)
            if (w->layer != 0 || (w->pid == pid && w->id != wid)) continue;
            if (w->id == wid) {
                where = first ? MAC_DIRECTLY_BENEATH : MAC_BENEATH;
                break;
            }
            first = false;
        }
    }
    array_free(&list);
    if ((int)where != last_where) {
        mac_log("stacking: 0 above, 1 directly beneath, 2 beneath, 3 off screen", wid, (long)where, lifts);
        last_where = (int)where;
    }
    switch (where) {
        case MAC_ABOVE: lifts = 0; return;
        // Just unhidden, not on the screen yet (unhiding is
        // asynchronous): ordering relative to it now would order
        // relative to nowhere. Next frame.
        case MAC_OFF_SCREEN: return;
        case MAC_DIRECTLY_BENEATH:
            [h orderWindow:NSWindowBelow relativeTo:(NSInteger)wid];
            lifts = 0;
            return;
        case MAC_BENEATH: break;
    }
    // Other apps' windows between (the user was in another app and
    // came back: mep's windows jumped over everything): ordering mep's
    // window beneath the program's now would sink it under those too.
    // The program's is lifted first -- hiding and unhiding it puts its
    // windows just beneath the active app's, with nothing visible
    // switching; should that not do, activating it and then mep again
    // does (a flash of its menu bar at most), but only while mep is
    // the active app, never to take the keyboard from another; and
    // failing all that, under those windows mep's window goes (a
    // click brings it back).
    const double t = mac_now();
    if (t - last_lift < 0.5) return;
    last_lift = t;
    mac_log("lift", wid, lifts, [NSApp isActive]);
    if (lifts < 2 && app && !shared) {
        [app hide];
        [app unhide];
    } else if (lifts < 4 && app && [NSApp isActive]) {
        if (@available(macOS 14.0, *)) [NSApp yieldActivationToApplication:app];
        [app activateWithOptions:0];
        [NSApp activateIgnoringOtherApps:YES];
    } else {
        [h orderWindow:NSWindowBelow relativeTo:(NSInteger)wid];
    }
    ++lifts;
}

- (void)placeFull:(GuiEmbedRect)full clip:(GuiEmbedRect)clip {
    if (dead) return;
    // The part of the window on screen: what it is shrunk to.
    GuiEmbedRect c;
    c.x = full.x > clip.x ? full.x : clip.x;
    c.y = full.y > clip.y ? full.y : clip.y;
    const int right = full.x + full.w < clip.x + clip.w ? full.x + full.w : clip.x + clip.w;
    const int bottom = full.y + full.h < clip.y + clip.h ? full.y + full.h : clip.y + clip.h;
    c.w = right - c.x;
    c.h = bottom - c.y;
    if (gui_embed_rect_empty(c)) {
        [self hide];
        return;
    }
    if (hidden && app) {
        mac_log("unhide to place", wid, 0, 0);
        [app unhide];
        hidden = false;
    }
    shown = true;
    clipped = !gui_embed_rect_eq(c, full);
    const CGRect want = screen_rect_of(be->host, c);
    const double t = mac_now();
    bool set = !same_rect(want, frame, 0.5);
    if (!set && t - last_frame_check >= 0.5) {
        // Moved or resized by the program itself (or dragged by its
        // title bar): put back.
        last_frame_check = t;
        CGRect now_frame;
        set = ax_get_frame(ax_win, &now_frame) && !same_rect(now_frame, want, 1.0);
    }
    if (set) {
        ax_set_frame(ax_win, want);
        frame = want;
        last_frame_check = t;
    }
    [self ensureAbove];
}

- (void)hide {
    if (!shown) return;
    shown = false;
    if (shared) {
        if (focused && [self isFront]) [NSApp activateIgnoringOtherApps:YES];
        [be->host orderWindow:NSWindowAbove relativeTo:(NSInteger)wid];
        return;
    }
    if (app && !hidden) {
        // Hiding the active app hands activation to whichever app is
        // next: mep takes it first, so it is mep.
        if (focused && [self isFront]) [NSApp activateIgnoringOtherApps:YES];
        [app hide];
        hidden = true;
    }
}

- (void)focus:(bool)on {
    if (dead) return;
    focused = on;
    if (on) {
        focus_asked = true;
        if (hidden && app) {
            [app unhide];
            hidden = false;
        }
        [be watchReleaseKey:self];
        if (app) {
            if (@available(macOS 14.0, *)) [NSApp yieldActivationToApplication:app];
            [app activateWithOptions:0];
        }
        AXUIElementPerformAction(ax_win, kAXRaiseAction);  // its app's key window
    } else {
        [be watchReleaseKey:nil];
        // Back to mep -- unless the user has already put the focus
        // somewhere else entirely.
        if ([self isFront]) [NSApp activateIgnoringOtherApps:YES];
    }
}

- (bool)hasFocus {
    if (dead || ![self isFront]) return false;
    // Its program came to the front by itself just after being
    // adopted (Tk does, on its first idle moment): not the user
    // clicking into it -- the document keeps the keyboard.
    if (!focus_asked && mac_now() - adopted_at < 1.5) {
        [NSApp activateIgnoringOtherApps:YES];
        return false;
    }
    return true;
}

- (bool)takeReleaseRequest {
    const bool r = release_requested;
    release_requested = false;
    return r;
}

- (bool)takeReservedChord:(Str *)key mods:(unsigned *)mods {
    if (chord_key.len == 0) return false;
    if (key) str_set(key, str_view(&chord_key));
    *mods = chord_mods;
    str_clear(&chord_key);
    return true;
}

- (bool)requestClose {
    if (dead) return false;
    CFTypeRef button = NULL;
    if (AXUIElementCopyAttributeValue(ax_win, kAXCloseButtonAttribute, &button) != kAXErrorSuccess || !button) return false;
    const bool ok = AXUIElementPerformAction((AXUIElementRef)button, kAXPressAction) == kAXErrorSuccess;
    CFRelease(button);
    return ok;
}

// `*out` is empty on entry.
- (void)capture:(GuiEmbedSnapshot *)out {
    if (dead || !shown || ![be screenCaptureAllowed]) return;
    // Asynchronous: what comes back is the picture the next call
    // returns (one is taken every quarter second anyway). Before
    // macOS 14 there is no picture: CGWindowListCreateImage is gone
    // from the SDK and ScreenCaptureKit cannot take a single shot.
    if (@available(macOS 14.0, *)) {
        [self startCapture];
        MepCaptureState *cap = capture;
        @synchronized(cap) {
            gui_embed_snapshot_copy(out, &cap->latest);
        }
    }
}

- (void)startCapture {
    MepCaptureState *cap = capture;
    @synchronized(cap) {
        if (cap->inflight) return;
        cap->inflight = true;
    }
    const CGRect shot_frame = frame;
    const bool shot_clipped = clipped;
    const CGWindowID shot_wid = wid;
    // The window as ScreenCaptureKit knows it, fetched again when its
    // frame has changed since (what it was fetched for is what the
    // picture is sized by).
    SCWindow *sc_window = nil;
    @synchronized(cap) {
        if (cap->sc_window && same_rect(cap->sc_frame, shot_frame, 0.5)) sc_window = (SCWindow *)cap->sc_window;
    }
    void (^shoot)(SCWindow *) = ^(SCWindow *window) {
      SCContentFilter *filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:window];
      SCStreamConfiguration *config = [[SCStreamConfiguration alloc] init];
      // At the size mep laid it out in (points): the picture a 1x
      // surface draws pixel for pixel.
      config.width = (size_t)fmax(1.0, shot_frame.size.width);
      config.height = (size_t)fmax(1.0, shot_frame.size.height);
      config.captureResolution = SCCaptureResolutionNominal;
      config.showsCursor = NO;
      config.ignoreShadowsSingleWindow = YES;
      [SCScreenshotManager captureImageWithFilter:filter
                                    configuration:config
                                completionHandler:^(CGImageRef image, NSError *error) {
                                  GuiEmbedSnapshot s = GUI_EMBED_SNAPSHOT_INIT;
                                  if (!error) snapshot_of(image, &s);
                                  s.clipped = shot_clipped;
                                  @synchronized(cap) {
                                      if (!gui_embed_snapshot_empty(&s)) gui_embed_snapshot_move(&cap->latest, &s);
                                      cap->inflight = false;
                                  }
                                  gui_embed_snapshot_free(&s);
                                }];
    };
    if (sc_window) {
        shoot(sc_window);
        return;
    }
    [SCShareableContent getShareableContentExcludingDesktopWindows:YES
                                               onScreenWindowsOnly:YES
                                                 completionHandler:^(SCShareableContent *content, NSError *error) {
                                                   SCWindow *found = nil;
                                                   if (!error)
                                                       for (SCWindow *w in content.windows)
                                                           if (w.windowID == shot_wid) found = w;
                                                   if (!found) {
                                                       @synchronized(cap) {
                                                           cap->inflight = false;
                                                       }
                                                       return;
                                                   }
                                                   @synchronized(cap) {
                                                       cap->sc_window = found;
                                                       cap->sc_frame = shot_frame;
                                                   }
                                                   shoot(found);
                                                 }];
}

- (void)title:(Str *)out {
    if (dead) return;
    Str title = STR_INIT;
    ax_get_string(ax_win, kAXTitleAttribute, &title);
    str_append(out, str_view(&title));
    str_free(&title);
}

@end

// While a program has the keyboard: an event tap that keeps mep's own
// chords (Ctrl-\, the reserved ones) from it. A tap that may change
// events needs the Accessibility permission -- which a window shown this
// way has. Without one, a monitor that only watches for Ctrl-\.
static CGEventRef mac_on_key(CGEventTapProxy proxy, CGEventType type, CGEventRef event, void *self_ptr) {
    (void)proxy;
    MepMacEmbedBackend *self = (__bridge MepMacEmbedBackend *)self_ptr;
    // Too slow once (mep was busy): the system switched the tap off.
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        if (self->release_target) CGEventTapEnable(self->tap, true);
        return event;
    }
    const int64_t code = CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode);
    if (type == kCGEventKeyUp) {
        NSNumber *n = @(code);
        if ([self->swallowed containsObject:n]) {
            [self->swallowed removeObject:n];
            return NULL;
        }
        return event;
    }
    if (type != kCGEventKeyDown || !self->release_target) return event;
    const CGEventFlags f = CGEventGetFlags(event);
    const unsigned mods = ((f & kCGEventFlagMaskShift) ? (unsigned)GUI_EMBED_MOD_SHIFT : 0u) |
                          ((f & kCGEventFlagMaskControl) ? (unsigned)GUI_EMBED_MOD_CTRL : 0u) |
                          ((f & kCGEventFlagMaskAlternate) ? (unsigned)GUI_EMBED_MOD_ALT : 0u) |
                          ((f & kCGEventFlagMaskCommand) ? (unsigned)GUI_EMBED_MOD_SUPER : 0u);
    if ((mods & GUI_EMBED_MOD_CTRL) && code == 42) {  // Ctrl-\ (kVK_ANSI_Backslash)
        [self->swallowed addObject:@(code)];
        [self->release_target markReleaseRequest];
        return NULL;
    }
    const char *key = key_name(code);
    if (!key || !self->reserved || !self->reserved(self->reserved_ctx, key, mods)) return event;
    [self->swallowed addObject:@(code)];
    [self->release_target markChord:key mods:mods];
    mac_log("kept a chord from the program:", (CGWindowID)code, (long)mods, 0);
    return NULL;
}

@implementation MepMacEmbedBackend

- (instancetype)initWithHost:(NSWindow *)h {
    self = [super init];
    if (!self) return nil;
    host = h;
    self_pid = getpid();
    known = [NSMutableSet set];
    swallowed = [NSMutableSet set];
    str_init(&why_no_window);
    return self;
}

- (void)dealloc {
    if (key_monitor) [NSEvent removeMonitor:key_monitor];
    if (tap) {
        CGEventTapEnable(tap, false);
        CFRunLoopRemoveSource(CFRunLoopGetMain(), tap_source, kCFRunLoopCommonModes);
        CFRelease(tap_source);
        CFRelease(tap);
    }
    str_free(&why_no_window);
}

// The system's own prompt for the Accessibility permission, once -- only
// when a Mac program's window is actually to be shown (an X11 program on
// a private display needs none: gui_embed_create_layered_backend).
- (void)askForAccessibility {
    if (ax_asked) return;
    ax_asked = true;
    NSDictionary *opts = @{(__bridge NSString *)kAXTrustedCheckOptionPrompt : @YES};
    AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)opts);
}

- (bool)usable:(Str *)why {
    if (AXIsProcessTrusted()) return true;
    [self askForAccessibility];
    if (why) {
        Str app = STR_INIT;
        responsible_app(&app);
        str_clear(why);
        str_append_cstr(why, "macOS lets mep move another program's window only once it may control the computer: allow ");
        if (app.len == 0) str_append_cstr(why, "mep, or the terminal it was started from,");
        else str_append(why, str_view(&app));
        str_append_cstr(why,
                        " under System Settings > Privacy & Security > Accessibility, then start mep again. If it is "
                        "already switched on there, the entry is for an older build: remove it with \"-\" and add it again");
        str_free(&app);
    }
    return false;
}

- (void)forget:(MepMacEmbedWindow *)w {
    if (release_target == w) [self watchReleaseKey:nil];
}

// Whether windows' pictures may be taken: the Screen Recording
// permission, asked for (the system's prompt) the first time it is
// missing. Granted, it takes effect when mep is next started.
- (bool)screenCaptureAllowed {
    if (CGPreflightScreenCaptureAccess()) return true;
    if (!capture_asked) {
        capture_asked = true;
        CGRequestScreenCaptureAccess();
    }
    return false;
}

- (bool)startTap {
    if (tap) return true;
    tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault,
                           CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp), mac_on_key, (__bridge void *)self);
    if (!tap) return false;
    tap_source = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, tap, 0);
    CFRunLoopAddSource(CFRunLoopGetMain(), tap_source, kCFRunLoopCommonModes);
    return true;
}

// The window that is to hear Ctrl-\ pressed while its program has the
// keyboard (nil: none has it). A global key monitor sees keys other apps
// get -- the Accessibility permission again.
- (void)watchReleaseKey:(MepMacEmbedWindow *)w {
    release_target = w;
    if (w) [swallowed removeAllObjects];
    if ([self startTap]) {
        // Only on while a program has the keyboard: every key typed
        // anywhere passes through it.
        CGEventTapEnable(tap, w != nil);
        return;
    }
    if (w && !key_monitor) {
        __unsafe_unretained MepMacEmbedBackend *me = self;
        key_monitor = [NSEvent addGlobalMonitorForEventsMatchingMask:NSEventMaskKeyDown
                                                             handler:^(NSEvent *e) {
                                                               if (!(e.modifierFlags & NSEventModifierFlagControl)) return;
                                                               // kVK_ANSI_Backslash, or "\" wherever the layout has it.
                                                               const bool backslash =
                                                                   e.keyCode == 42 || [e.charactersIgnoringModifiers isEqualToString:@"\\"];
                                                               if (backslash && me->release_target) [me->release_target markReleaseRequest];
                                                             }];
    } else if (!w && key_monitor) {
        [NSEvent removeMonitor:key_monitor];
        key_monitor = nil;
    }
}

- (void)noteExistingWindows {
    [known removeAllObjects];
    WindowInfos list = ARRAY_INIT;
    list_windows(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID, &list);
    for (size_t k = 0; k < list.len; k++) [known addObject:@(list.items[k].id)];
    array_free(&list);
}

// The largest ordinary on-screen window `wanted` accepts that is not a
// dialog, as an Accessibility element. `shared`: see MepMacEmbedWindow.
- (MepMacEmbedWindow *)adoptWhere:(bool (^)(const WindowInfo *w))wanted shared:(bool)is_shared {
    WindowInfos all = ARRAY_INIT, candidates = ARRAY_INIT;
    list_windows(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID, &all);
    for (size_t k = 0; k < all.len; k++) {
        const WindowInfo *w = &all.items[k];
        if (w->layer != 0 || w->pid == self_pid || w->bounds.size.width < 2 || w->bounds.size.height < 2) continue;
        if (!wanted(w)) continue;
        array_push(&candidates, *w);
    }
    array_free(&all);
    // A Mac program's window (CGWindowList needs no permission to see it),
    // which mep may not move: asked for the permission now, and the block
    // says why it stays empty.
    if (candidates.len > 0 && !AXIsProcessTrusted()) {
        [self askForAccessibility];
        str_set(&why_no_window, SV_LIT("a Mac program: mep can show its window only with the Accessibility permission "
                                       "(System Settings > Privacy & Security > Accessibility); X11 programs need none"));
        array_free(&candidates);
        return nil;
    }
    // Largest first; a stable sort (insertion), as std::stable_sort was.
    for (size_t i = 1; i < candidates.len; i++) {
        const WindowInfo v = candidates.items[i];
        const CGFloat area = v.bounds.size.width * v.bounds.size.height;
        size_t j = i;
        while (j > 0 && area > candidates.items[j - 1].bounds.size.width * candidates.items[j - 1].bounds.size.height) {
            candidates.items[j] = candidates.items[j - 1];
            j--;
        }
        candidates.items[j] = v;
    }
    MepMacEmbedWindow *result = nil;
    for (size_t c = 0; c < candidates.len && !result; c++) {
        const WindowInfo *cand = &candidates.items[c];
        // Its Accessibility element: the app's window with the same frame
        // -- and not a dialog, which is never a program's main window.
        AXUIElementRef ax_app = AXUIElementCreateApplication(cand->pid);
        if (!ax_app) continue;
        // A program busy (or hung) must not hold mep: every request to it
        // gives up quickly.
        AXUIElementSetMessagingTimeout(ax_app, 0.5f);
        CFTypeRef windows = NULL;
        AXUIElementRef found = NULL;
        if (AXUIElementCopyAttributeValue(ax_app, kAXWindowsAttribute, &windows) == kAXErrorSuccess && windows &&
            CFGetTypeID(windows) == CFArrayGetTypeID()) {
            const CFArrayRef arr = (CFArrayRef)windows;
            for (CFIndex k = 0; k < CFArrayGetCount(arr) && !found; ++k) {
                const AXUIElementRef win = (AXUIElementRef)CFArrayGetValueAtIndex(arr, k);
                CGRect f;
                if (!ax_get_frame(win, &f) || !same_rect(f, cand->bounds, 2.0)) continue;
                Str subrole = STR_INIT;
                ax_get_string(win, kAXSubroleAttribute, &subrole);
                const bool dialog = sv_eq_cstr(str_view(&subrole), "AXDialog") || sv_eq_cstr(str_view(&subrole), "AXSystemDialog");
                str_free(&subrole);
                if (dialog) continue;
                found = (AXUIElementRef)CFRetain(win);
            }
        }
        if (windows) CFRelease(windows);
        if (found) {
            AXUIElementSetMessagingTimeout(found, 0.5f);
            result = [[MepMacEmbedWindow alloc] initWithBackend:self info:cand axApp:ax_app axWin:found shared:is_shared];
            break;
        }
        CFRelease(ax_app);
    }
    array_free(&candidates);
    return result;
}

@end

// --- The C side: ops tables over the objects ---------------------------------

typedef struct MacWindowC {
    GuiEmbedWindow base;
    void *obj;  // a retained MepMacEmbedWindow
} MacWindowC;

typedef struct MacBackendC {
    GuiEmbedBackend base;
    void *obj;  // a retained MepMacEmbedBackend
} MacBackendC;

static MepMacEmbedWindow *win_of(GuiEmbedWindow *self) { return (__bridge MepMacEmbedWindow *)((MacWindowC *)self)->obj; }
static MepMacEmbedBackend *be_of(GuiEmbedBackend *self) { return (__bridge MepMacEmbedBackend *)((MacBackendC *)self)->obj; }

static void mw_destroy(GuiEmbedWindow *self) {
    MacWindowC *w = (MacWindowC *)self;
    @autoreleasepool {
        (void)CFBridgingRelease(w->obj);
    }
    free(w);
}
static bool mw_alive(GuiEmbedWindow *self) { return [win_of(self) alive]; }
static void mw_place(GuiEmbedWindow *self, GuiEmbedRect full, GuiEmbedRect clip) { [win_of(self) placeFull:full clip:clip]; }
static void mw_hide(GuiEmbedWindow *self) { [win_of(self) hide]; }
static void mw_focus(GuiEmbedWindow *self, bool on) { [win_of(self) focus:on]; }
static bool mw_has_focus(GuiEmbedWindow *self) { return [win_of(self) hasFocus]; }
static bool mw_take_release_request(GuiEmbedWindow *self) { return [win_of(self) takeReleaseRequest]; }
static bool mw_take_reserved_chord(GuiEmbedWindow *self, Str *key, unsigned *mods) {
    return [win_of(self) takeReservedChord:key mods:mods];
}
static bool mw_request_close(GuiEmbedWindow *self) { return [win_of(self) requestClose]; }
static void mw_capture(GuiEmbedWindow *self, GuiEmbedSnapshot *out) { [win_of(self) capture:out]; }
static void mw_title(GuiEmbedWindow *self, Str *out) { [win_of(self) title:out]; }

static const GuiEmbedWindowOps kMacWindowOps = {
    .destroy = mw_destroy,
    .alive = mw_alive,
    .place = mw_place,
    .hide = mw_hide,
    .focus = mw_focus,
    .set_pointer_through = NULL,
    .has_focus = mw_has_focus,
    .take_release_request = mw_take_release_request,
    .take_reserved_chord = mw_take_reserved_chord,
    .request_close = mw_request_close,
    .capture = mw_capture,
    .title = mw_title,
    .drawn_by_mep = NULL,
    .live_frame = NULL,
    .pointer_move = NULL,
    .pointer_button = NULL,
    .key = NULL,
    .text = NULL,
    .web = NULL,
};

static GuiEmbedWindow *wrap_window(MepMacEmbedWindow *w) {
    if (!w) return NULL;
    MacWindowC *c = (MacWindowC *)xcalloc(1, sizeof *c);
    c->base.ops = &kMacWindowOps;
    c->obj = (void *)CFBridgingRetain(w);
    return &c->base;
}

static void mb_destroy(GuiEmbedBackend *self) {
    MacBackendC *b = (MacBackendC *)self;
    @autoreleasepool {
        (void)CFBridgingRelease(b->obj);
    }
    free(b);
}
static void mb_name(GuiEmbedBackend *self, Str *out) {
    (void)self;
    str_append_cstr(out, "macos");
}
static bool mb_usable(GuiEmbedBackend *self, Str *why) { return [be_of(self) usable:why]; }
static void mb_child_env(GuiEmbedBackend *self, StrList *env) {
    (void)self;
    (void)env;
}
static void mb_why_no_window(GuiEmbedBackend *self, Str *out) { str_append(out, str_view(&be_of(self)->why_no_window)); }
static bool mb_pointer_through_only(GuiEmbedBackend *self) {
    (void)self;
    return true;
}
static void mb_note_existing_windows(GuiEmbedBackend *self) { [be_of(self) noteExistingWindows]; }

static GuiEmbedWindow *mb_adopt(GuiEmbedBackend *self, const int *pids, size_t n_pids, bool allow_unowned) {
    // (Every macOS window names its process: allow_unowned has nothing to
    // allow.)
    (void)allow_unowned;
    MepMacEmbedWindow *w = [be_of(self) adoptWhere:^bool(const WindowInfo *info) {
      for (size_t k = 0; k < n_pids; k++)
          if (pids[k] == (int)info->pid) return true;
      return false;
    }
                                            shared:false];
    return wrap_window(w);
}

static GuiEmbedWindow *mb_adopt_handoff(GuiEmbedBackend *self, const StrList *executables, const int *own_pids, size_t n_own_pids) {
    if (executables->len == 0) return NULL;
    MepMacEmbedBackend *be = be_of(self);
    // An app's windows can belong to any program in its bundle (a helper,
    // a renamed main executable), so the bundle is what has to match.
    StrList bundles = STRLIST_INIT;
    for (size_t k = 0; k < executables->len; k++) {
        const StrView b = bundle_of(str_view(&executables->items[k]));
        if (b.len == 0) continue;
        bool have = false;
        for (size_t j = 0; j < bundles.len && !have; j++) have = sv_eq(str_view(&bundles.items[j]), b);
        if (!have) strlist_push(&bundles, b);
    }
    // (Looked up once per process per call: a handful of windows.)
    NSMutableDictionary<NSNumber *, NSNumber *> *runs_it = [NSMutableDictionary dictionary];
    NSMutableSet<NSNumber *> *known = be->known;
    MepMacEmbedWindow *w = [be adoptWhere:^bool(const WindowInfo *info) {
      if ([known containsObject:@(info->id)]) return false;
      for (size_t k = 0; k < n_own_pids; k++)
          if (own_pids[k] == (int)info->pid) return false;
      NSNumber *cached = runs_it[@(info->pid)];
      if (cached == nil) {
          Str exe = STR_INIT;
          gui_embed_process_executable((int)info->pid, &exe);
          bool match = false;
          for (size_t k = 0; k < executables->len && !match; k++) match = sv_eq(str_view(&executables->items[k]), str_view(&exe));
          const StrView b = bundle_of(str_view(&exe));
          if (!match && b.len != 0)
              for (size_t k = 0; k < bundles.len && !match; k++) match = sv_eq(str_view(&bundles.items[k]), b);
          str_free(&exe);
          cached = @(match);
          runs_it[@(info->pid)] = cached;
      }
      return cached.boolValue;
    }
                                  shared:true];
    strlist_free(&bundles);
    return wrap_window(w);
}

static void mb_resolve_application(GuiEmbedBackend *self, StrView name, Str *out) {
    (void)self;
    if (name.len == 0 || sv_find_char(name, '/', 0) != SV_NPOS) return;
    @autoreleasepool {
        Str name_z = str_from(name);
        NSString *want = [[NSString stringWithUTF8String:str_cstr(&name_z)] lowercaseString];
        str_free(&name_z);
        if (![want hasSuffix:@".app"]) want = [want stringByAppendingString:@".app"];
        NSMutableArray<NSString *> *dirs = [NSMutableArray arrayWithArray:@[
            @"/Applications", @"/Applications/Utilities", @"/System/Applications", @"/System/Applications/Utilities",
            @"/Applications/Nix Apps"
        ]];
        [dirs addObject:[NSHomeDirectory() stringByAppendingPathComponent:@"Applications"]];
        [dirs addObject:[NSHomeDirectory() stringByAppendingPathComponent:@"Applications/Home Manager Apps"]];
        NSFileManager *fm = [NSFileManager defaultManager];
        for (NSString *dir in dirs) {
            for (NSString *entry in [fm contentsOfDirectoryAtPath:dir error:nil]) {
                if (![[entry lowercaseString] isEqualToString:want]) continue;
                NSBundle *bundle = [NSBundle bundleWithPath:[dir stringByAppendingPathComponent:entry]];
                NSString *exe = bundle.executablePath;
                if (exe.length) {
                    const char *path = [[exe stringByResolvingSymlinksInPath] UTF8String];
                    if (path) str_append_cstr(out, path);
                    return;
                }
            }
        }
    }
}

static void mb_set_reserved_chords(GuiEmbedBackend *self, GuiEmbedChordFn reserved, void *ctx) {
    MepMacEmbedBackend *be = be_of(self);
    be->reserved = reserved;
    be->reserved_ctx = ctx;
}

static void mb_pump(GuiEmbedBackend *self) { (void)self; }
static void mb_flush(GuiEmbedBackend *self) { (void)self; }

static const GuiEmbedBackendOps kMacBackendOps = {
    .destroy = mb_destroy,
    .name = mb_name,
    .usable = mb_usable,
    .child_env = mb_child_env,
    .child_started = NULL,
    .child_ended = NULL,
    .why_no_window = mb_why_no_window,
    .pointer_through_only = mb_pointer_through_only,
    .note_existing_windows = mb_note_existing_windows,
    .adopt = mb_adopt,
    .adopt_handoff = mb_adopt_handoff,
    .resolve_application = mb_resolve_application,
    .set_reserved_chords = mb_set_reserved_chords,
    .pump = mb_pump,
    .flush = mb_flush,
};

GuiEmbedBackend *gui_embed_create_macos_backend(void *native_window_handle, Str *why) {
    const GfxNativeWindowHandle *handle = (const GfxNativeWindowHandle *)native_window_handle;
    NSWindow *host = handle ? (__bridge NSWindow *)handle->display : nil;
    if (!host) {
        if (why) str_set(why, SV_LIT("mep's window is not a Cocoa window"));
        return NULL;
    }
    MacBackendC *b = (MacBackendC *)xcalloc(1, sizeof *b);
    b->base.ops = &kMacBackendOps;
    b->obj = (void *)CFBridgingRetain([[MepMacEmbedBackend alloc] initWithHost:host]);
    return &b->base;
}

#endif  // MEP_GUI_EMBED_MACOS
