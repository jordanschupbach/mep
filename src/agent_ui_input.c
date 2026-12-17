#include "agent_ui_input.h"

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32) && !defined(__APPLE__) && !defined(MEP_FAST)
#define MEP_AGENT_UI_X11 1
#endif

#if defined(MEP_AGENT_UI_X11)

#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "gfx/native_window_handle.h"

static Display *g_display = NULL;
static Window g_window = 0;
static bool g_available = false;

// X11 keysym *names* (XStringToKeysym) for printable-ASCII punctuation
// that isn't its own name -- letters/digits ARE their own keysym name
// ("a", "A", "5"), so this table only needs the rest of 0x20-0x7e.
// Doubles as agent_ui_type_char's "does this need Shift" answer: every entry here
// that's the shifted glyph of a base key (e.g. '!' over '1') is listed
// with shift_needed=true; unshifted punctuation (e.g. '-', '.', '/')
// isn't, matching a standard US QWERTY layout -- see this file's own
// top-of-function comment on agent_ui_type_char for the layout-assumption caveat.
typedef struct KeyEntry {
    char c;
    const char *name;
    bool shift_needed;
} KeyEntry;

static const KeyEntry kPunctuation[] = {
    {' ', "space", false},        {'!', "exclam", true},        {'"', "quotedbl", true},
    {'#', "numbersign", true},    {'$', "dollar", true},        {'%', "percent", true},
    {'&', "ampersand", true},     {'\'', "apostrophe", false},  {'(', "parenleft", true},
    {')', "parenright", true},    {'*', "asterisk", true},      {'+', "plus", true},
    {',', "comma", false},        {'-', "minus", false},        {'.', "period", false},
    {'/', "slash", false},        {':', "colon", true},         {';', "semicolon", false},
    {'<', "less", true},          {'=', "equal", false},        {'>', "greater", true},
    {'?', "question", true},      {'@', "at", true},            {'[', "bracketleft", false},
    {'\\', "backslash", false},   {']', "bracketright", false}, {'^', "asciicircum", true},
    {'_', "underscore", true},    {'`', "grave", false},        {'{', "braceleft", true},
    {'|', "bar", true},           {'}', "braceright", true},    {'~', "asciitilde", true},
};

static const KeyEntry *find_punctuation(char c) {
    for (size_t i = 0; i < sizeof kPunctuation / sizeof kPunctuation[0]; i++)
        if (kPunctuation[i].c == c) return &kPunctuation[i];
    return NULL;
}

static void window_origin(int *out_x, int *out_y) {
    Window child = 0;
    XTranslateCoordinates(g_display, g_window, DefaultRootWindow(g_display), 0, 0, out_x, out_y, &child);
}

void agent_ui_init(void *native_window_handle) {
    const GfxNativeWindowHandle *handle = (const GfxNativeWindowHandle *)native_window_handle;
    if (!handle) return;
    g_display = (Display *)handle->display;
    g_window = (Window)handle->window;
    if (!g_display || !g_window) return;
    int major = 0, minor = 0;
    g_available = XTestQueryExtension(g_display, &major, &minor, &major, &minor);
}

bool agent_ui_available(void) { return g_available; }

void agent_ui_mouse_move(int x, int y) {
    if (!g_available) return;
    int ox = 0, oy = 0;
    window_origin(&ox, &oy);
    // Wrapping sum (not signed overflow) for an absurd x/y from the socket.
    XTestFakeMotionEvent(g_display, -1, (int)((unsigned)ox + (unsigned)x), (int)((unsigned)oy + (unsigned)y),
                         CurrentTime);
    XFlush(g_display);
}

void agent_ui_mouse_button(int x, int y, int button, bool down) {
    if (!g_available) return;
    agent_ui_mouse_move(x, y);
    XTestFakeButtonEvent(g_display, (unsigned int)button, down, CurrentTime);
    XFlush(g_display);
}

void agent_ui_scroll(int x, int y, int ticks) {
    if (!g_available || ticks == 0) return;
    agent_ui_mouse_move(x, y);
    const unsigned int button = ticks > 0 ? 4 : 5;  // X11 legacy wheel buttons: 4=up, 5=down
    // abs(INT_MIN) is undefined; INT_MIN gives what x86 did (no clicks).
    const int count = ticks == INT_MIN ? INT_MIN : abs(ticks);
    for (int i = 0; i < count; i++) {
        XTestFakeButtonEvent(g_display, button, True, CurrentTime);
        XTestFakeButtonEvent(g_display, button, False, CurrentTime);
    }
    XFlush(g_display);
}

bool agent_ui_key_event(StrView key, bool down) {
    if (!g_available || key.len == 0) return false;
    // XStringToKeysym takes a C string (so, as before, it reads `key` up to
    // its first NUL).
    Str name = STR_INIT;
    str_set(&name, key);
    KeySym sym = NoSymbol;
    if (key.len == 1) {
        unsigned char c = (unsigned char)key.ptr[0];
        if (isalnum(c)) {
            sym = XStringToKeysym(str_cstr(&name));
        } else {
            const KeyEntry *e = find_punctuation(key.ptr[0]);
            if (e) sym = XStringToKeysym(e->name);
        }
    } else {
        sym = XStringToKeysym(str_cstr(&name));  // named key: "Escape", "Return", "Control_L", "F5", ...
    }
    str_free(&name);
    if (sym == NoSymbol) return false;
    KeyCode code = XKeysymToKeycode(g_display, sym);
    if (code == 0) return false;
    XTestFakeKeyEvent(g_display, code, down, CurrentTime);
    XFlush(g_display);
    return true;
}

bool agent_ui_type_char(char c) {
    if (c < 0x20 || c > 0x7e) return false;  // printable ASCII only -- see header comment
    bool shift_needed = false;
    if (isupper((unsigned char)c)) {
        shift_needed = true;
    } else if (!isalnum((unsigned char)c)) {
        const KeyEntry *e = find_punctuation(c);
        if (!e) return false;
        shift_needed = e->shift_needed;
    }
    const StrView key = sv_make(&c, 1);
    if (shift_needed) agent_ui_key_event(sv_from_cstr("Shift_L"), true);
    bool ok = agent_ui_key_event(key, true) && agent_ui_key_event(key, false);
    if (shift_needed) agent_ui_key_event(sv_from_cstr("Shift_L"), false);
    return ok;
}

#elif !defined(__APPLE__)  // (macOS: agent_ui_input_macos.m)

void agent_ui_init(void *native_window_handle) { (void)native_window_handle; }
bool agent_ui_available(void) { return false; }
void agent_ui_mouse_move(int x, int y) { (void)x; (void)y; }
void agent_ui_mouse_button(int x, int y, int button, bool down) {
    (void)x;
    (void)y;
    (void)button;
    (void)down;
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

#endif  // MEP_AGENT_UI_X11
