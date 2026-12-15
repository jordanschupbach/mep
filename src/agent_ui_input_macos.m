// agent_ui_input.h on macOS: the agent socket's mouse methods
// ("ui.mouse_*"), as NSEvents posted to mep's own event queue. Unlike
// XTest -- or CGEventPost, its Quartz counterpart -- this needs no
// permission: the events never leave mep, and the event pump
// (backend_native_macos.m's window_should_close) hands them to MepGLView's
// mouse methods like any real click. Keys and the wheel are not done
// here: a key event mep would read correctly needs the keyboard layout's
// key codes, and :normal already covers typing from the socket.
// Objective-C, not Objective-C++: the header is C (C_MIGRATION_PLAN.md D7).

#include "agent_ui_input.h"

#if defined(__APPLE__)

#import <Cocoa/Cocoa.h>

#include <stdlib.h>

#include "gfx/native_window_handle.h"

static NSWindow *g_window = nil;
static int g_buttons_down = 0;  // bitmask by mep button number (1 left, 2 middle, 3 right)

// mep's coordinates (MepGLView's: flipped, in points) as the window's.
static NSPoint window_point(int x, int y) {
    NSView *view = g_window.contentView;
    return [view convertPoint:NSMakePoint(x, y) toView:nil];
}

static void post(NSEventType type, int x, int y, int button_number) {
    NSEvent *e = [NSEvent mouseEventWithType:type
                                    location:window_point(x, y)
                               modifierFlags:0
                                   timestamp:[NSProcessInfo processInfo].systemUptime
                                windowNumber:g_window.windowNumber
                                     context:nil
                                 eventNumber:0
                                  clickCount:1
                                    pressure:1.0];
    if (button_number > 0) {
        // mouseEventWithType has no button number of its own: a CGEvent
        // copy carries it (only otherMouse* reads it).
        CGEventRef cg = CGEventCreateCopy(e.CGEvent);
        CGEventSetIntegerValueField(cg, kCGMouseEventButtonNumber, button_number);
        e = [NSEvent eventWithCGEvent:cg];
        CFRelease(cg);
    }
    [NSApp postEvent:e atStart:NO];
}

void agent_ui_init(void *native_window_handle) {
    const GfxNativeWindowHandle *handle = (const GfxNativeWindowHandle *)native_window_handle;
    g_window = handle ? (__bridge NSWindow *)handle->display : nil;
}

bool agent_ui_available(void) { return g_window != nil; }

void agent_ui_mouse_move(int x, int y) {
    if (!g_window) return;
    NSEventType type = NSEventTypeMouseMoved;
    if (g_buttons_down & 1) type = NSEventTypeLeftMouseDragged;
    else if (g_buttons_down & 4) type = NSEventTypeRightMouseDragged;
    else if (g_buttons_down & 2) type = NSEventTypeOtherMouseDragged;
    post(type, x, y, 0);
}

// `button`: X11's numbering, which the socket's methods speak (1 left,
// 2 middle, 3 right).
void agent_ui_mouse_button(int x, int y, int button, bool down) {
    if (!g_window) return;
    agent_ui_mouse_move(x, y);
    NSEventType type;
    switch (button) {
        case 1: type = down ? NSEventTypeLeftMouseDown : NSEventTypeLeftMouseUp; break;
        case 2: type = down ? NSEventTypeOtherMouseDown : NSEventTypeOtherMouseUp; break;
        case 3: type = down ? NSEventTypeRightMouseDown : NSEventTypeRightMouseUp; break;
        default: return;
    }
    const int bit = 1 << (button - 1);
    g_buttons_down = down ? (g_buttons_down | bit) : (g_buttons_down & ~bit);
    post(type, x, y, button == 2 ? 2 : 0);
}

void agent_ui_scroll(int x, int y, int ticks) {
    (void)x;
    (void)y;
    (void)ticks;
}
bool agent_ui_key_event(StrView key, bool down) {
    (void)key;
    (void)down;
    return false;
}
bool agent_ui_type_char(char c) {
    (void)c;
    return false;
}

#endif  // __APPLE__
