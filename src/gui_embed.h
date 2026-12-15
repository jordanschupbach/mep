#ifndef MEP_GUI_EMBED_H
#define MEP_GUI_EMBED_H

// Embedding another program's GUI window inside mep's own window -- what a
// mepml ```{exec-gui} block (or results=exec-gui) shows in its results.
//
// Split along the bridge pattern, so that the part that knows what an
// embedded program *is* never learns which windowing system it lives on:
//
//   Abstraction   GuiEmbedApp -- one program: spawns it, waits for its
//                 window, keeps it placed where the document says, hands
//                 it the keyboard and takes it back, stops it, keeps a
//                 picture of its last frame. Platform-free.
//   Implementor   GuiEmbedBackend + GuiEmbedWindow -- the windowing
//                 system's side: find a process's window, adopt it into
//                 mep's window, move/clip/hide it, focus it, ask it to
//                 close, read its pixels.
//
// Implementors today:
//   - X11 (gui_embed_x11.c): reparents the program's top-level window
//     into mep's own X window. Works under XWayland too, as long as mep
//     itself runs there (its gfx backend is X11/GLX).
//   - macOS (gui_embed_macos.m): no reparenting there -- the program's
//     window stays its own, moved and sized over the block through the
//     Accessibility API and kept just above mep's window. Needs the
//     Accessibility permission (and Screen Recording for its pictures).
//   - Private X server (gui_embed_xvfb.c): each program gets an Xvfb of
//     its own; mep draws the server's screen as a texture and passes it
//     the pointer and keys (drawn_by_mep). No permission and no window
//     manager involved, but only X11 programs draw there. On macOS it is
//     layered over the Accessibility backend
//     (gui_embed_create_layered_backend): an X11 program lands in its
//     Xvfb, a Mac one in its own window as before.
//   - Unsupported (gui_embed.c): every other build/session; says why.
// Adding a platform (native Wayland, Windows) means writing one
// more backend/window pair and teaching gui_embed_create_backend to pick
// it; GuiEmbedApp and everything above it stay as they are. (Native
// Wayland has no reparenting: its backend will be a small nested
// compositor that the child connects to, drawing the child's buffers as a
// texture and forwarding input -- which is why GuiEmbedWindow speaks in
// terms of "place / focus / snapshot", not X-isms.)
//
// In C each interface is an ops table: an object starts with
// `const Gui<X>Ops *ops`, and every op takes that object as `self`. An op
// left NULL gets the behaviour the comment beside it gives (the old C++
// default); callers go through the gui_embed_window_* /
// gui_embed_backend_* functions, which supply those. C++ implementors
// (gui_embed_test.cpp's fakes) keep deriving from the classes in the
// shim at the bottom, and gui_embed_cxx.cpp joins the two.
//
// Xlib-free on purpose (see gfx/native_window_handle.h: Xlib's `Font`
// typedef collides with mep's own), so editor code can include it.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// A rectangle in mep's window, in pixels.
typedef struct GuiEmbedRect {
    int x, y, w, h;
} GuiEmbedRect;

bool gui_embed_rect_eq(GuiEmbedRect a, GuiEmbedRect b);
bool gui_embed_rect_empty(GuiEmbedRect r);

// An RGBA picture of a window (row-major, 4 bytes per pixel).
typedef struct GuiEmbedSnapshot {
    int width, height;
    // True when the pane's edge cut the window off, so this is a piece of
    // its picture and not the whole of it. Enough to show while nothing
    // better has been seen; never what an export should save.
    bool clipped;
    unsigned char *rgba;  // malloc'd, rgba_len bytes
    size_t rgba_len;
} GuiEmbedSnapshot;

#define GUI_EMBED_SNAPSHOT_INIT {0, 0, false, NULL, 0}

bool gui_embed_snapshot_empty(const GuiEmbedSnapshot *s);
void gui_embed_snapshot_free(GuiEmbedSnapshot *s);
/** @brief `*dst` (freed first) becomes a copy of `*src`. */
void gui_embed_snapshot_copy(GuiEmbedSnapshot *dst, const GuiEmbedSnapshot *src);
/** @brief `*dst` (freed first) takes `*src`'s pixels; `*src` is left empty. */
void gui_embed_snapshot_move(GuiEmbedSnapshot *dst, GuiEmbedSnapshot *src);

// gui_embed_window_key's modifiers.
enum {
    GUI_EMBED_MOD_SHIFT = 1,
    GUI_EMBED_MOD_CTRL = 2,
    GUI_EMBED_MOD_ALT = 4,
    GUI_EMBED_MOD_SUPER = 8,
};

// Which chords are mep's even while a program has the keyboard: `key` is
// "a".."z", "0".."9", "Tab" or "CR", `mods` GUI_EMBED_MOD_* bits.
typedef bool (*GuiEmbedChordFn)(void *ctx, const char *key, unsigned mods);

// Process ids (array.h's layout, so its macros work on it).
typedef struct GuiEmbedPids {
    int *items;
    size_t len, cap;
} GuiEmbedPids;

void gui_embed_pids_free(GuiEmbedPids *pids);

// --- Implementor ----------------------------------------------------------

typedef struct GuiEmbedWindow GuiEmbedWindow;

// mep's colours, for a web page and its address bar to take on.
typedef struct GuiEmbedRgb {
    unsigned char r, g, b;
} GuiEmbedRgb;

typedef struct GuiEmbedTheme {
    // False: the page in its own colours (only the address bar follows
    // mep's).
    bool recolor;
    bool dark;                         // what prefers-color-scheme says
    GuiEmbedRgb bg, fg;                // the paper and the ink
    GuiEmbedRgb dim;                   // secondary text (placeholders)
    GuiEmbedRgb selection, border, bar;  // a text selection, an edge, the address bar
    // The palette's hues: a coloured link, button or highlight on the
    // page becomes the nearest of these.
    GuiEmbedRgb red, green, yellow, blue, purple, cyan, orange;
} GuiEmbedTheme;

// A web page shown by mep itself, through the platform's WebKit (WKWebView
// on macOS, the mep-webview program on X11) -- what :Browser opens. Its
// window is a GuiEmbedWindow whose ops have `web` set: gui_embed_app_start_window
// takes it in place of a process's window, and the :exec pane machinery
// places it, hands it the keyboard and takes it back exactly as for a
// program.
typedef struct GuiEmbedWebViewOps {
    // Goes to `target`: a URL, an absolute path to a local file,
    // "localhost:8000", "example.com", or anything else as a web search.
    void (*load)(GuiEmbedWindow *self, StrView target);
    void (*back)(GuiEmbedWindow *self);
    void (*forward)(GuiEmbedWindow *self);
    // Loads the page again, or stops it while it is still loading.
    void (*reload)(GuiEmbedWindow *self);
    // Puts the keyboard in the address bar, its text selected.
    void (*edit_address)(GuiEmbedWindow *self);
    // The page's URL (appended to `out`), "" before anything has loaded.
    void (*url)(GuiEmbedWindow *self, Str *out);
    // Applies `theme` to the page shown now and to every page after it.
    void (*set_theme)(GuiEmbedWindow *self, const GuiEmbedTheme *theme);
} GuiEmbedWebViewOps;

// One adopted window of another program.
typedef struct GuiEmbedWindowOps {
    // Frees the object (and lets go of the window).
    void (*destroy)(GuiEmbedWindow *self);
    // False once the window is gone (its program closed it or exited).
    bool (*alive)(GuiEmbedWindow *self);
    // Shows the window at `full` (its whole size), clipped to `clip` (the
    // part of mep's window it may cover: its pane's text area). Cheap to
    // call every frame; only a change reaches the windowing system.
    void (*place)(GuiEmbedWindow *self, GuiEmbedRect full, GuiEmbedRect clip);
    // Takes it off screen (scrolled away, another buffer shown).
    void (*hide)(GuiEmbedWindow *self);
    // Gives it the keyboard (true) or gives the keyboard back to mep.
    void (*focus)(GuiEmbedWindow *self, bool on);
    // The pointer goes straight to the program, with no shield over it (a
    // web page: hovering and dragging have to just work). The keyboard
    // still stays with mep until the program takes it itself.
    void (*set_pointer_through)(GuiEmbedWindow *self, bool on);  // NULL: does nothing
    // True while it actually holds the keyboard (the user may have clicked
    // another window since focus(true)).
    bool (*has_focus)(GuiEmbedWindow *self);
    // True once, after the user asked (from inside the program) to give
    // the keyboard back to mep -- Ctrl-\ on X11.
    bool (*take_release_request)(GuiEmbedWindow *self);
    // True once, after one of mep's own chords (set_reserved_chords) was
    // pressed while the program had the keyboard: it was kept from the
    // program, the keyboard is being given back (take_release_request),
    // and the chord is mep's to act on. `key` (replaced) and `mods` as
    // GuiEmbedChordFn says.
    bool (*take_reserved_chord)(GuiEmbedWindow *self, Str *key, unsigned *mods);  // NULL: returns false
    // Asks it to close the way its window manager's close button would.
    // False when it does not take such requests (the caller signals it).
    bool (*request_close)(GuiEmbedWindow *self);
    // The pixels of the part of it on screen (all of it, unless clipped --
    // GuiEmbedSnapshot::clipped says which) into `out` (empty on entry),
    // left empty when they cannot be read.
    void (*capture)(GuiEmbedWindow *self, GuiEmbedSnapshot *out);
    // Its title, appended to `out` ("" if it has none).
    void (*title)(GuiEmbedWindow *self, Str *out);

    // --- A window no windowing system shows: mep draws it ---------------
    // True when mep itself draws the window (live_frame) and passes it the
    // pointer and the keys (pointer_*, key, text): it lives on a screen
    // nobody sees. Then has_focus is simply what focus last said, and the
    // keyboard never leaves mep -- mep's own chords stay mep's.
    bool (*drawn_by_mep)(GuiEmbedWindow *self);  // NULL: returns false
    // Its picture as it is now, the whole of it, or NULL when there is
    // none yet (owned by the window, valid until its next call).
    // `version` changes whenever the pixels do.
    const GuiEmbedSnapshot *(*live_frame)(GuiEmbedWindow *self, uint64_t *version);  // NULL: returns NULL
    // The pointer at (x, y), in the window's own pixels.
    void (*pointer_move)(GuiEmbedWindow *self, int x, int y);  // NULL: does nothing
    // A button pressed or let go: 1 left, 2 middle, 3 right, 4/5 wheel
    // up/down, 6/7 wheel left/right (X11's numbering).
    void (*pointer_button)(GuiEmbedWindow *self, int button, bool down);  // NULL: does nothing
    // A key pressed and let go: an X11 keysym (the one portable name for
    // keys there is), held down with `mods` (GUI_EMBED_MOD_* bits).
    void (*key)(GuiEmbedWindow *self, unsigned keysym, unsigned mods);  // NULL: does nothing
    // One character typed.
    void (*text)(GuiEmbedWindow *self, uint32_t cp);  // NULL: does nothing

    // Non-NULL for a web view (see GuiEmbedWebViewOps).
    const GuiEmbedWebViewOps *web;
} GuiEmbedWindowOps;

struct GuiEmbedWindow {
    const GuiEmbedWindowOps *ops;
};

void gui_embed_window_free(GuiEmbedWindow *w);  // NULL is fine
bool gui_embed_window_alive(GuiEmbedWindow *w);
void gui_embed_window_place(GuiEmbedWindow *w, GuiEmbedRect full, GuiEmbedRect clip);
void gui_embed_window_hide(GuiEmbedWindow *w);
void gui_embed_window_focus(GuiEmbedWindow *w, bool on);
void gui_embed_window_set_pointer_through(GuiEmbedWindow *w, bool on);
bool gui_embed_window_has_focus(GuiEmbedWindow *w);
bool gui_embed_window_take_release_request(GuiEmbedWindow *w);
bool gui_embed_window_take_reserved_chord(GuiEmbedWindow *w, Str *key, unsigned *mods);
bool gui_embed_window_request_close(GuiEmbedWindow *w);
/** @brief `*out` (freed first) becomes the window's picture, or empty. */
void gui_embed_window_capture(GuiEmbedWindow *w, GuiEmbedSnapshot *out);
/** @brief `*out` (cleared first) becomes the window's title. */
void gui_embed_window_title(GuiEmbedWindow *w, Str *out);
bool gui_embed_window_drawn_by_mep(GuiEmbedWindow *w);
const GuiEmbedSnapshot *gui_embed_window_live_frame(GuiEmbedWindow *w, uint64_t *version);
void gui_embed_window_pointer_move(GuiEmbedWindow *w, int x, int y);
void gui_embed_window_pointer_button(GuiEmbedWindow *w, int button, bool down);
void gui_embed_window_key(GuiEmbedWindow *w, unsigned keysym, unsigned mods);
void gui_embed_window_text(GuiEmbedWindow *w, uint32_t cp);

// The web view's half (all no-ops on a window that is not one).
bool gui_embed_window_is_web_view(const GuiEmbedWindow *w);
void gui_embed_web_view_load(GuiEmbedWindow *w, StrView target);
void gui_embed_web_view_back(GuiEmbedWindow *w);
void gui_embed_web_view_forward(GuiEmbedWindow *w);
void gui_embed_web_view_reload(GuiEmbedWindow *w);
void gui_embed_web_view_edit_address(GuiEmbedWindow *w);
/** @brief `*out` (cleared first) becomes the page's URL. */
void gui_embed_web_view_url(GuiEmbedWindow *w, Str *out);
void gui_embed_web_view_set_theme(GuiEmbedWindow *w, const GuiEmbedTheme *theme);

// The windowing system.
typedef struct GuiEmbedBackend GuiEmbedBackend;

typedef struct GuiEmbedBackendOps {
    void (*destroy)(GuiEmbedBackend *self);
    // "x11", "unsupported", ... (appended to `out`).
    void (*name)(GuiEmbedBackend *self, Str *out);
    // Whether programs can be embedded at all; `why` (may be NULL;
    // replaced when set) says why not.
    bool (*usable)(GuiEmbedBackend *self, Str *why);
    // Environment a child needs so it opens its window where this backend
    // can adopt it (DISPLAY, and toolkit hints like GDK_BACKEND=x11),
    // appended to `env` as name, value, name, value ... Called once for
    // every program, right before it is started (a backend may set up a
    // display for it here: child_started says whose).
    void (*child_env)(GuiEmbedBackend *self, StrList *env);
    // The program child_env was last called for has started as `pid` (or
    // failed to: never called).
    void (*child_started)(GuiEmbedBackend *self, int pid);  // NULL: does nothing
    // The program `pid` has ended, or no longer needs what child_env set
    // up for it.
    void (*child_ended)(GuiEmbedBackend *self, int pid);  // NULL: does nothing
    // Why a program that is running shows no window, when the backend
    // knows (appended to `out`; nothing otherwise) -- a Mac program, say,
    // while mep may not move windows.
    void (*why_no_window)(GuiEmbedBackend *self, Str *out);  // NULL: ""
    // True when this windowing system cannot put a shield over a program
    // (macOS): the pointer always reaches it, so a click into it takes the
    // keyboard, as set_pointer_through(true) arranges elsewhere.
    bool (*pointer_through_only)(GuiEmbedBackend *self);  // NULL: returns false
    // Called at spawn time: remembers which windows already exist, so a
    // window that cannot be traced to a process can still be recognised
    // as new.
    void (*note_existing_windows)(GuiEmbedBackend *self);
    // Adopts the main window of one of `pids` (the program and its
    // children), or returns NULL when none of them has one yet.
    // `allow_unowned`: also accept a new window that names no process at
    // all (old toolkits set no _NET_WM_PID) -- only safe while a single
    // program is waiting for its window. The caller owns the result.
    GuiEmbedWindow *(*adopt)(GuiEmbedBackend *self, const int *pids, size_t n_pids, bool allow_unowned);
    // Adopts a window a program *handed off*: most browsers, editors and
    // office suites, started while a copy is already running, ask that copy
    // for a new window and exit. A window that was not there when
    // note_existing_windows ran, owned by a process (none of `own_pids`)
    // running one of `executables` (absolute, canonical paths: what was
    // started, and what it ran -- a launcher script's real program). That
    // process is not mep's: the window must be hidden and closed on its
    // own, never by anything that touches the rest of the program (its
    // other windows are the user's). NULL when there is none (yet), or the
    // backend cannot.
    GuiEmbedWindow *(*adopt_handoff)(GuiEmbedBackend *self, const StrList *executables, const int *own_pids,
                                     size_t n_own_pids);  // NULL: returns NULL
    // The program to run for an application known by name rather than as a
    // command on PATH -- "firefox" or "Visual Studio Code" on macOS, whose
    // applications are bundles: the bundle's executable (appended to
    // `out`). Nothing when there is no such application (or the platform
    // has none of that kind).
    void (*resolve_application)(GuiEmbedBackend *self, StrView name, Str *out);  // NULL: ""
    // Which chords are mep's even while a program has the keyboard (its
    // mod1 pane moves). Where the windowing system hands the program the
    // keys itself, the backend keeps these from it (take_reserved_chord)
    // if it can; where mep draws the window it never needs to. `ctx` must
    // outlive the backend (or the next call).
    void (*set_reserved_chords)(GuiEmbedBackend *self, GuiEmbedChordFn reserved, void *ctx);  // NULL: does nothing
    // Once per frame: drains the windowing system's events.
    void (*pump)(GuiEmbedBackend *self);
    // Once per frame, after every place/hide: pushes the changes out.
    void (*flush)(GuiEmbedBackend *self);
} GuiEmbedBackendOps;

struct GuiEmbedBackend {
    const GuiEmbedBackendOps *ops;
};

void gui_embed_backend_free(GuiEmbedBackend *b);  // NULL is fine
/** @brief `*out` (cleared first) becomes the backend's name. */
void gui_embed_backend_name(GuiEmbedBackend *b, Str *out);
bool gui_embed_backend_usable(GuiEmbedBackend *b, Str *why);
/** @brief `*env` (cleared first) becomes name, value, ... pairs. */
void gui_embed_backend_child_env(GuiEmbedBackend *b, StrList *env);
void gui_embed_backend_child_started(GuiEmbedBackend *b, int pid);
void gui_embed_backend_child_ended(GuiEmbedBackend *b, int pid);
/** @brief `*out` (cleared first). */
void gui_embed_backend_why_no_window(GuiEmbedBackend *b, Str *out);
bool gui_embed_backend_pointer_through_only(GuiEmbedBackend *b);
void gui_embed_backend_note_existing_windows(GuiEmbedBackend *b);
GuiEmbedWindow *gui_embed_backend_adopt(GuiEmbedBackend *b, const int *pids, size_t n_pids, bool allow_unowned);
GuiEmbedWindow *gui_embed_backend_adopt_handoff(GuiEmbedBackend *b, const StrList *executables, const int *own_pids,
                                                size_t n_own_pids);
/** @brief `*out` (cleared first). */
void gui_embed_backend_resolve_application(GuiEmbedBackend *b, StrView name, Str *out);
void gui_embed_backend_set_reserved_chords(GuiEmbedBackend *b, GuiEmbedChordFn reserved, void *ctx);
void gui_embed_backend_pump(GuiEmbedBackend *b);
void gui_embed_backend_flush(GuiEmbedBackend *b);

/**
 * @brief A new web view in mep's window (hidden until placed), or NULL where there is no WebKit to show one with.
 * @param backend The windowing system (outlives the view): on X11 the view is a program of its own, mep-webview, whose
 * window the backend adopts (gui_embed_webview_x11.c); on macOS it is a WKWebView of mep's own and needs nothing of it.
 * @param native_window_handle gfx::GetNativeWindowHandle()'s value.
 * @param reserved Which chords stay mep's while the page has the keyboard (set_reserved_chords's terms); `ctx` must
 * outlive the view.
 * @param why Set to the reason when NULL is returned (may be NULL).
 */
GuiEmbedWindow *gui_embed_create_web_view(GuiEmbedBackend *backend, void *native_window_handle, GuiEmbedChordFn reserved,
                                          void *ctx, Str *why);

/**
 * @brief Picks the backend for the window mep is running in.
 * @param native_window_handle gfx::GetNativeWindowHandle()'s value (NULL when there is no window: headless runs, tests).
 * @return A backend -- the unsupported one when nothing better fits, never NULL.
 */
GuiEmbedBackend *gui_embed_create_backend(void *native_window_handle);

/**
 * @brief A backend that is two (owning both): every program is started for both (both child_envs), and its window is
 * looked for in `first`, then in `second` -- where it shows up depends on the program (an X11 one on `first`'s private
 * server, a Mac one as its own window). Hand-offs and named applications are `second`'s.
 */
GuiEmbedBackend *gui_embed_create_layered_backend(GuiEmbedBackend *first, GuiEmbedBackend *second);

#if defined(MEP_GUI_EMBED_XVFB)
/**
 * @brief The private X server backend (gui_embed_xvfb.c), or NULL when there is no Xvfb or Xlib to run it with.
 * @param why Set to the reason when NULL is returned (may be NULL).
 */
GuiEmbedBackend *gui_embed_create_xvfb_backend(Str *why);
#endif

/**
 * @brief The backend for platforms with no embedding yet.
 * @param why What to tell the user.
 */
GuiEmbedBackend *gui_embed_create_unsupported_backend(StrView why);

#if defined(MEP_GUI_EMBED_X11)
/**
 * @brief The X11 backend (gui_embed_x11.c), or NULL when X cannot be reached.
 * @param native_window_handle A gfx::NativeWindowHandle* for mep's own window.
 * @param why Set to the reason when NULL is returned (may be NULL).
 */
GuiEmbedBackend *gui_embed_create_x11_backend(void *native_window_handle, Str *why);
#endif

#if defined(MEP_GUI_EMBED_MACOS)
/**
 * @brief The macOS backend (gui_embed_macos.m), or NULL when mep has no Cocoa window.
 * @param native_window_handle A gfx::NativeWindowHandle* for mep's own window.
 * @param why Set to the reason when NULL is returned (may be NULL).
 */
GuiEmbedBackend *gui_embed_create_macos_backend(void *native_window_handle, Str *why);
#endif

/**
 * @brief The process and every descendant of it (Linux: from /proc; macOS: sysctl; Windows: Toolhelp), the process
 * first, into `*out` (cleared first).
 * @param pid The root process.
 */
void gui_embed_process_tree(int pid, GuiEmbedPids *out);

/**
 * @brief Splits a plain command line into words the way the shell would ('...' and "..." quoting, backslash escapes).
 * @param line The command line.
 * @param words Set to its words (cleared first).
 * @return False (words empty) when the line uses more of the shell than that -- pipes, redirections, variables, globs, ~ -- and so is /bin/sh's to run.
 */
bool gui_embed_split_command_line(StrView line, StrList *words);

/**
 * @brief The program a command names, as a canonical path: `name` itself when it has a '/', else the first match on
 * PATH; "" when there is none. `*out` is cleared first.
 * @param name The command's first word.
 */
void gui_embed_find_program(StrView name, Str *out);

/**
 * @brief The canonical path of the program a process runs (Linux: /proc/<pid>/exe; macOS: proc_pidpath), "" when
 * unknown. `*out` is cleared first.
 * @param pid The process.
 */
void gui_embed_process_executable(int pid, Str *out);

/**
 * @brief The programs a launcher script hands over to: for a file starting with `#!`, the canonical path of every
 * existing executable it names with an absolute path after `exec` (Homebrew's `firefox` is a bash script doing
 * `exec '/Applications/Firefox.app/Contents/MacOS/firefox' "$@"`); empty for anything else. `*out` is cleared first.
 * @param path The program as gui_embed_find_program resolved it.
 */
void gui_embed_launcher_targets(StrView path, StrList *out);

// --- Abstraction ------------------------------------------------------------

typedef enum GuiEmbedAppState {
    GUI_EMBED_APP_STARTING,   // spawned, no window yet
    GUI_EMBED_APP_SHOWN,      // its window is adopted
    GUI_EMBED_APP_NO_WINDOW,  // it is running but never opened a window we could find
    GUI_EMBED_APP_EXITED,     // the program has ended
} GuiEmbedAppState;

// One program shown inside the document.
typedef struct GuiEmbedApp GuiEmbedApp;

/**
 * @param backend The windowing system (outlives the app).
 */
GuiEmbedApp *gui_embed_app_new(GuiEmbedBackend *backend);
/** @brief Lets go of its window, kills a program still running (for good), and frees it. NULL is fine. */
void gui_embed_app_free(GuiEmbedApp *app);

/**
 * @brief Starts the program.
 * @param argv Its command line.
 * @param cwd Its working directory.
 * @param error Set to why it could not start (may be NULL).
 * @return Whether it started.
 */
bool gui_embed_app_start(GuiEmbedApp *app, const char *const *argv, size_t argc, const char *cwd, Str *error);

/**
 * @brief Shows a window mep made itself (a web view) instead of starting a program: there is no process, the window
 * is the program -- it has ended once the window is gone, and stopping it asks the window to close. Takes ownership.
 */
void gui_embed_app_start_window(GuiEmbedApp *app, GuiEmbedWindow *window);
bool gui_embed_app_in_process(const GuiEmbedApp *app);
// The window shown, NULL while there is none (owned by the app).
GuiEmbedWindow *gui_embed_app_window(const GuiEmbedApp *app);
// Changes whenever the app's window does (a new one adopted, or let go of).
uint64_t gui_embed_app_window_serial(const GuiEmbedApp *app);

/**
 * @brief Once per frame: finds its window, notices the program ending and the window closing, keeps its last picture.
 * @param now Seconds (any monotonic clock).
 * @param allow_unowned Whether an ownerless new window may be taken as its own (gui_embed_backend_adopt).
 */
void gui_embed_app_tick(GuiEmbedApp *app, double now, bool allow_unowned);

// Where the document shows it this frame (see GuiEmbedWindowOps::place).
void gui_embed_app_place(GuiEmbedApp *app, GuiEmbedRect full, GuiEmbedRect clip);
// Called after the frame is drawn: hides it if nothing placed it.
void gui_embed_app_end_frame(GuiEmbedApp *app);

bool gui_embed_app_focus(GuiEmbedApp *app, bool on);
bool gui_embed_app_focused(const GuiEmbedApp *app);
// True once when the user gave the keyboard back from inside the
// program, or clicked away from it.
bool gui_embed_app_take_focus_lost(GuiEmbedApp *app);
// See GuiEmbedWindowOps::set_pointer_through; kept for a window adopted later.
void gui_embed_app_set_pointer_through(GuiEmbedApp *app, bool on);
// Before start: the canonical path of the program being started, so a
// window it hands off to an already-running copy of itself is adopted
// instead (adopt_handoff). From then on the window *is* the program: it
// ends when the window closes, and stopping it only ever asks the window
// to close -- the process belongs to the user. A launcher script's
// targets (gui_embed_launcher_targets) count as the program too: the copy
// already running is the real program, never the script, and the script's
// own process may be gone before it is seen running it.
void gui_embed_app_set_handoff(GuiEmbedApp *app, StrView executable);
bool gui_embed_app_handed_off(const GuiEmbedApp *app);
// Whether to keep pictures of it (last_snapshot) -- a document's block
// keeps its last frame; a pane showing the program itself needs none.
void gui_embed_app_set_snapshots(GuiEmbedApp *app, bool on);
// True once each time the program took the keyboard by itself (a click
// into a pointer-through window): the editor then treats it as focused.
bool gui_embed_app_take_focus_gained(GuiEmbedApp *app);

// A window mep draws and feeds itself (drawn_by_mep): its picture, and
// the pointer and keys, in the window's own pixels.
bool gui_embed_app_drawn_by_mep(const GuiEmbedApp *app);
const GuiEmbedSnapshot *gui_embed_app_live_frame(GuiEmbedApp *app, uint64_t *version);
void gui_embed_app_pointer_move(GuiEmbedApp *app, int x, int y);
void gui_embed_app_pointer_button(GuiEmbedApp *app, int button, bool down);
void gui_embed_app_key(GuiEmbedApp *app, unsigned keysym, unsigned mods);
void gui_embed_app_text(GuiEmbedApp *app, uint32_t cp);
// See GuiEmbedWindowOps::take_reserved_chord.
bool gui_embed_app_take_reserved_chord(GuiEmbedApp *app, Str *key, unsigned *mods);

// Stops it: first politely (a close request, else SIGTERM), then for good.
void gui_embed_app_stop(GuiEmbedApp *app);
int gui_embed_app_stops(const GuiEmbedApp *app);
// When it was started (the first tick's `now`), -1 before that.
double gui_embed_app_started_at(const GuiEmbedApp *app);

GuiEmbedAppState gui_embed_app_state(const GuiEmbedApp *app);
int gui_embed_app_exit_code(const GuiEmbedApp *app);
const Str *gui_embed_app_title(const GuiEmbedApp *app);
// Its last picture (taken while it was shown, and again right before
// a stop), empty if it never showed anything.
const GuiEmbedSnapshot *gui_embed_app_last_snapshot(const GuiEmbedApp *app);
// Changes whenever last_snapshot does.
uint64_t gui_embed_app_snapshot_serial(const GuiEmbedApp *app);
// What it printed on stdout / stderr (the last lines of each), as of the
// last tick.
const StrList *gui_embed_app_stdout(const GuiEmbedApp *app);
const StrList *gui_embed_app_stderr(const GuiEmbedApp *app);
// Changes whenever stdout or stderr does.
uint64_t gui_embed_app_output_serial(const GuiEmbedApp *app);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The old classes, for the C++ callers (editor, main.cpp) and C++
// implementors (gui_embed_test.cpp's fakes).
// A C object reaches C++ wrapped in a class deriving from these, and a C++
// one reaches C wrapped in an ops table (gui_embed_cxx.cpp); handing a
// wrapper back across unwraps it.
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace mep::gui_embed {

// A rectangle in mep's window, in pixels.
struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
    bool operator==(const Rect &o) const { return x == o.x && y == o.y && w == o.w && h == o.h; }
    bool operator!=(const Rect &o) const { return !(*this == o); }
    bool Empty() const { return w <= 0 || h <= 0; }
};

// An RGBA picture of a window (row-major, 4 bytes per pixel).
struct Snapshot {
    int width = 0, height = 0;
    // True when the pane's edge cut the window off (see GuiEmbedSnapshot).
    bool clipped = false;
    std::vector<unsigned char> rgba;
    bool Empty() const { return width <= 0 || height <= 0 || rgba.empty(); }
};

inline GuiEmbedRect ToC(const Rect &r) { return GuiEmbedRect{r.x, r.y, r.w, r.h}; }
inline Rect FromC(GuiEmbedRect r) {
    Rect o;
    o.x = r.x;
    o.y = r.y;
    o.w = r.w;
    o.h = r.h;
    return o;
}
Snapshot FromC(const GuiEmbedSnapshot &s);
// `*out` (freed first) becomes a copy of `s`.
void ToC(const Snapshot &s, GuiEmbedSnapshot *out);

// --- Implementor ----------------------------------------------------------

// One adopted window of another program (GuiEmbedWindowOps says what each
// does).
class EmbeddedWindow {
public:
    virtual ~EmbeddedWindow() = default;
    virtual bool Alive() = 0;
    virtual void Place(const Rect &full, const Rect &clip) = 0;
    virtual void Hide() = 0;
    virtual void Focus(bool on) = 0;
    virtual void SetPointerThrough(bool on) { (void)on; }
    virtual bool HasFocus() = 0;
    virtual bool TakeReleaseRequest() = 0;
    virtual bool TakeReservedChord(std::string *key, unsigned *mods) {
        (void)key;
        (void)mods;
        return false;
    }
    virtual bool RequestClose() = 0;
    virtual Snapshot Capture() = 0;
    virtual std::string Title() = 0;

    // --- A window no windowing system shows: mep draws it ---------------
    virtual bool DrawnByMep() const { return false; }
    virtual const Snapshot *LiveFrame(uint64_t *version) {
        (void)version;
        return nullptr;
    }
    virtual void PointerMove(int x, int y) {
        (void)x;
        (void)y;
    }
    virtual void PointerButton(int button, bool down) {
        (void)button;
        (void)down;
    }
    virtual void Key(unsigned keysym, unsigned mods) {
        (void)keysym;
        (void)mods;
    }
    virtual void Text(char32_t cp) { (void)cp; }
};

// EmbeddedWindow::Key's modifiers.
enum KeyMod : unsigned {
    kModShift = GUI_EMBED_MOD_SHIFT,
    kModCtrl = GUI_EMBED_MOD_CTRL,
    kModAlt = GUI_EMBED_MOD_ALT,
    kModSuper = GUI_EMBED_MOD_SUPER
};

class Backend;

// A web page shown by mep itself (GuiEmbedWebViewOps).
class WebView : public EmbeddedWindow {
public:
    virtual void Load(const std::string &target) = 0;
    virtual void Back() = 0;
    virtual void Forward() = 0;
    virtual void Reload() = 0;
    virtual void EditAddress() = 0;
    virtual std::string Url() = 0;

    // mep's colours, for the page and the address bar to take on.
    struct Rgb {
        unsigned char r = 0, g = 0, b = 0;
    };
    struct Theme {
        bool recolor = true;
        bool dark = false;
        Rgb bg, fg;
        Rgb dim;
        Rgb selection, border, bar;
        Rgb red, green, yellow, blue, purple, cyan, orange;
    };
    virtual void SetTheme(const Theme &theme) = 0;
};

GuiEmbedTheme ToC(const WebView::Theme &t);
WebView::Theme FromC(const GuiEmbedTheme &t);

using ReservedChords = std::function<bool(const std::string &key, unsigned mods)>;

// See gui_embed_create_web_view.
std::unique_ptr<WebView> CreateWebView(Backend &backend, void *native_window_handle, ReservedChords reserved, std::string *why);

// The windowing system (GuiEmbedBackendOps says what each does).
class Backend {
public:
    virtual ~Backend() = default;
    virtual std::string Name() const = 0;
    virtual bool Usable(std::string *why) const = 0;
    virtual std::vector<std::pair<std::string, std::string>> ChildEnv() = 0;
    virtual void ChildStarted(int pid) { (void)pid; }
    virtual void ChildEnded(int pid) { (void)pid; }
    virtual std::string WhyNoWindow() const { return ""; }
    virtual bool PointerThroughOnly() const { return false; }
    virtual void NoteExistingWindows() = 0;
    virtual std::unique_ptr<EmbeddedWindow> Adopt(const std::vector<int> &pids, bool allow_unowned) = 0;
    virtual std::unique_ptr<EmbeddedWindow> AdoptHandoff(const std::vector<std::string> &executables, const std::vector<int> &own_pids) {
        (void)executables;
        (void)own_pids;
        return nullptr;
    }
    virtual std::string ResolveApplication(const std::string &name) const {
        (void)name;
        return "";
    }
    virtual void SetReservedChords(ReservedChords reserved) { (void)reserved; }
    virtual void Pump() = 0;
    virtual void Flush() = 0;
};

// --- Crossing between the two ---------------------------------------------

// C to C++: the object itself when `w`/`b` wraps a C++ one, else a wrapper
// that owns it (a WebView when `w` is a web view).
std::unique_ptr<EmbeddedWindow> FromC(GuiEmbedWindow *w);
std::unique_ptr<Backend> FromC(GuiEmbedBackend *b);
// C++ to C: the C object itself when `w`/`b` wraps one, else an ops table
// that owns it.
GuiEmbedWindow *ToC(std::unique_ptr<EmbeddedWindow> w);
GuiEmbedBackend *ToC(std::unique_ptr<Backend> b);
// The C object for `b` without taking it: the one it wraps, else null (a
// C++ backend; see BackendRef).
GuiEmbedBackend *UnwrapC(Backend &b);

// A C view of a backend kept by its owner: the one it wraps, or a
// non-owning ops table over a C++ one (alive as long as this is).
class BackendRef {
public:
    explicit BackendRef(Backend &b);
    ~BackendRef();
    BackendRef(const BackendRef &) = delete;
    BackendRef &operator=(const BackendRef &) = delete;
    GuiEmbedBackend *get() const { return c_; }

private:
    GuiEmbedBackend *c_ = nullptr;
    bool owned_ = false;
};

std::unique_ptr<Backend> CreateBackend(void *native_window_handle);
std::unique_ptr<Backend> CreateLayeredBackend(std::unique_ptr<Backend> first, std::unique_ptr<Backend> second);
std::unique_ptr<Backend> CreateUnsupportedBackend(std::string why);

std::vector<int> ProcessTree(int pid);
bool SplitCommandLine(const std::string &line, std::vector<std::string> *words);
std::string FindProgram(const std::string &name);
std::string ProcessExecutable(int pid);
std::vector<std::string> LauncherTargets(const std::string &path);

// --- Abstraction ------------------------------------------------------------

// One program shown inside the document (GuiEmbedApp).
class EmbeddedApp {
public:
    enum class State {
        Starting = GUI_EMBED_APP_STARTING,
        Shown = GUI_EMBED_APP_SHOWN,
        NoWindow = GUI_EMBED_APP_NO_WINDOW,
        Exited = GUI_EMBED_APP_EXITED,
    };

    explicit EmbeddedApp(Backend &backend);
    ~EmbeddedApp();
    EmbeddedApp(const EmbeddedApp &) = delete;
    EmbeddedApp &operator=(const EmbeddedApp &) = delete;

    bool Start(const std::vector<std::string> &argv, const std::string &cwd, std::string *error);
    void StartWindow(std::unique_ptr<EmbeddedWindow> window);
    GuiEmbedApp *NativeHandle() const { return app_; }
    bool InProcess() const { return gui_embed_app_in_process(app_); }
    // The window shown, null while there is none.
    EmbeddedWindow *Window() const;

    void Tick(double now, bool allow_unowned) { gui_embed_app_tick(app_, now, allow_unowned); }
    void Place(const Rect &full, const Rect &clip) { gui_embed_app_place(app_, ToC(full), ToC(clip)); }
    void EndFrame() { gui_embed_app_end_frame(app_); }

    bool Focus(bool on) { return gui_embed_app_focus(app_, on); }
    bool Focused() const { return gui_embed_app_focused(app_); }
    bool TakeFocusLost() { return gui_embed_app_take_focus_lost(app_); }
    void SetPointerThrough(bool on) { gui_embed_app_set_pointer_through(app_, on); }
    void SetHandoff(const std::string &executable);
    bool HandedOff() const { return gui_embed_app_handed_off(app_); }
    void SetSnapshots(bool on) { gui_embed_app_set_snapshots(app_, on); }
    bool TakeFocusGained() { return gui_embed_app_take_focus_gained(app_); }

    bool DrawnByMep() const { return gui_embed_app_drawn_by_mep(app_); }
    const Snapshot *LiveFrame(uint64_t *version);
    void PointerMove(int x, int y) { gui_embed_app_pointer_move(app_, x, y); }
    void PointerButton(int button, bool down) { gui_embed_app_pointer_button(app_, button, down); }
    void Key(unsigned keysym, unsigned mods) { gui_embed_app_key(app_, keysym, mods); }
    void Text(char32_t cp) { gui_embed_app_text(app_, static_cast<uint32_t>(cp)); }
    bool TakeReservedChord(std::string *key, unsigned *mods);

    void Stop() { gui_embed_app_stop(app_); }
    int Stops() const { return gui_embed_app_stops(app_); }
    double StartedAt() const { return gui_embed_app_started_at(app_); }

    State GetState() const { return static_cast<State>(gui_embed_app_state(app_)); }
    int ExitCode() const { return gui_embed_app_exit_code(app_); }
    const std::string &Title() const;
    const Snapshot &LastSnapshot() const;
    const std::vector<std::string> &Stdout() const;
    const std::vector<std::string> &Stderr() const;

private:
    void SyncOutput() const;

    BackendRef backend_;
    GuiEmbedApp *app_ = nullptr;
    // C++ views of the C object's state, refreshed when its serials say.
    mutable std::unique_ptr<EmbeddedWindow> view_;
    mutable GuiEmbedWindow *view_of_ = nullptr;
    mutable uint64_t view_serial_ = ~uint64_t{0};
    mutable std::string title_;
    mutable Snapshot snapshot_;
    mutable uint64_t snapshot_serial_ = ~uint64_t{0};
    mutable std::vector<std::string> out_, err_;
    mutable uint64_t output_serial_ = ~uint64_t{0};
    Snapshot live_;
    const GuiEmbedSnapshot *live_of_ = nullptr;
    uint64_t live_version_ = 0, live_serial_ = ~uint64_t{0};
};

}  // namespace mep::gui_embed
#endif

#endif  // MEP_GUI_EMBED_H
