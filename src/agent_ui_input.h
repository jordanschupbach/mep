#ifndef MEP_AGENT_UI_INPUT_H
#define MEP_AGENT_UI_INPUT_H

#include <stdbool.h>

#include "base/str.h"

// Synthetic mouse/keyboard input for the agent-control socket's "ui.*"
// RPC methods (main.cpp registers them via agent_rpc's RegisterUiMethod)
// -- lets an external agent (an MCP client driving this MCP__mep-agent
// server) click/drag/type into mep's own real window the same way
// Playwright drives a browser, by injecting real X11 events via the
// XTest extension at the window's actual screen position.
//
// Deliberately its own translation unit, NOT included from main.cpp
// alongside raylib.h: X11's Xlib.h typedefs `Font` (as `XID`), which
// collided with raylib's own `Font` struct typedef the moment both
// headers landed in one translation unit (raylib itself is gone now,
// but gfx::types.h's own Font-shaped state means the same risk exists
// for any future header that lands in main.cpp). Keeping every
// Xlib-native include inside agent_ui_input.c (and out of this header)
// means main.cpp only ever sees the plain, X11-free declarations below.
//
// Linux/X11 only (guarded by the same NOT EMSCRIPTEN/NOT WIN32/NOT APPLE
// condition as CMakeLists.txt's link step) -- agent_ui_available() reports false
// everywhere else, and every function below is then a safe no-op.
#ifdef __cplusplus
extern "C" {
#endif

// Call once, after InitWindow() (so the backend has a live window) and
// before registering any "ui.*" RPC method -- `native_window_handle` is
// gfx::Platform::GetNativeWindowHandle()'s return value (a
// GfxNativeWindowHandle*, passed as void* so this header stays
// Xlib-free -- see gfx/native_window_handle.h). Resolves and caches the
// window's X11 Display/Window and confirms the XTest extension is
// present; agent_ui_available() reflects whether that succeeded.
void agent_ui_init(void *native_window_handle);

// True once agent_ui_init() has resolved a usable X11 Display/Window and XTest is
// present. Every function below is a no-op (mouse/key: return false)
// when this is false, so callers need no #ifdef/availability check of
// their own beyond surfacing that to the RPC caller as an error.
bool agent_ui_available(void);

// Moves the pointer to (x, y) in mep's own window-client coordinates --
// the same space raylib's GetMousePosition()/RegisterClickRegion
// rectangles use -- by translating to absolute screen coordinates via
// the window's current on-screen origin (re-read every call, so this
// tracks the window if it's been moved).
void agent_ui_mouse_move(int x, int y);

// Presses or releases a mouse button at (x, y) (moves the pointer there
// first). `button` is an X11 button number: 1=left, 2=middle, 3=right.
void agent_ui_mouse_button(int x, int y, int button, bool down);

// Scrolls at (x, y): `ticks` wheel clicks, positive = up, negative =
// down, injected as legacy X11 button-4/5 click pairs (what GLFW's X11
// backend already listens for -- see this module's .c for why that's
// the reliable choice over XInput2 smooth-scroll here).
void agent_ui_scroll(int x, int y, int ticks);

// Presses or releases one key by name: a single ASCII character ("a",
// "A", "5", "!" -- resolved via a small punctuation-name table plus
// XStringToKeysym) or an X11 keysym name for anything else ("Escape",
// "Return", "Tab", "BackSpace", "Left"/"Right"/"Up"/"Down", "Control_L",
// "Shift_L", "Alt_L", "Super_L", "F1".."F12", ...). Returns false (no
// event sent) if the name doesn't resolve to a keysym with a keycode on
// the current keyboard mapping, or if agent_ui_available() is false.
bool agent_ui_key_event(StrView key, bool down);

// Types one character as a complete keystroke (down then up), holding
// Shift around it first if the character needs it on a US keyboard
// layout (the layout this sandbox's X server is assumed to use -- see
// this module's .c). Returns false if the character has no ASCII
// keysym mapping (only printable ASCII, 0x20-0x7e, is supported) or if
// agent_ui_available() is false.
bool agent_ui_type_char(char c);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>

#include "base/cxx_shim.h"

namespace mep::agent_ui {
inline void Init(void *native_window_handle) { agent_ui_init(native_window_handle); }
inline bool Available() { return agent_ui_available(); }
inline void MouseMove(int x, int y) { agent_ui_mouse_move(x, y); }
inline void MouseButton(int x, int y, int button, bool down) { agent_ui_mouse_button(x, y, button, down); }
inline void Scroll(int x, int y, int ticks) { agent_ui_scroll(x, y, ticks); }
inline bool KeyEvent(const std::string &key, bool down) { return agent_ui_key_event(mepc::sv(key), down); }
inline bool TypeChar(char c) { return agent_ui_type_char(c); }
}  // namespace mep::agent_ui
#endif

#endif  // MEP_AGENT_UI_INPUT_H
