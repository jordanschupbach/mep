#ifndef MEP_PERSIST_H
#define MEP_PERSIST_H

// Small persistence helpers (NVIM_PARITY_PLAN.md Part I Phase 2): a
// per-user data directory convention (mirrors Neovim's `stdpath('data')`)
// plus JSON read/write for the small state files several later phases
// need (project list, activity-bar todos, flashcards SM-2 state, ...).
// Native-only -- the wasm/browser build has no real filesystem to persist
// to, matching how file I/O elsewhere in this codebase is already gated.

#include <stdbool.h>

#include "base/str.h"
#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

// Returns (creating if needed) mep's per-user data directory:
// `$XDG_DATA_HOME/mep` if set, else `$HOME/.local/share/mep` on Linux,
// `$HOME/Library/Application Support/mep` on macOS. Empty if no
// home directory can be determined, or on the wasm build. On Windows,
// USERPROFILE supplies the home directory when HOME is unset.
Str persist_data_dir(void);

// Per-user directory holding one Unix-domain-socket file per running
// native mep instance (see agent_rpc.h) -- a sibling of MepDataDir()
// itself rather than a whole separate directory-resolution convention.
// Empty string (nothing created) if MepDataDir() itself is empty.
Str persist_agent_socket_dir(void);

// Reads and parses a JSON file. Returns false (out untouched) if the file
// doesn't exist or doesn't parse -- callers should treat that as "no
// persisted state yet", not an error.
bool persist_read_json_file(const char *path, JsonValue *out);

// Writes `value` as JSON to `path`. Returns false on failure to open the
// file for writing.
bool persist_write_json_file(const char *path, const JsonValue *value);

// Writes `value` as JSON to `path` so that a reader can never observe a
// half-written file: serialize into `path` + ".tmp" alongside it, then
// rename over the target. fs_rename replaces an existing destination
// (it is rename(2) on POSIX, MoveFileEx(REPLACE_EXISTING) on Windows), so the swap is atomic -- the
// temp file is a sibling specifically so it lands on the same filesystem,
// which is what makes that true.
//
// persist_write_json_file above truncates and writes in place, which is fine for a
// file that is rewritten every few seconds and can be regenerated (the
// window geometry, a workspace layout): losing one is a shrug. It is NOT
// fine for a file that holds every preference the user has ever set, where
// a crash between the truncate and the write would empty the lot.
bool persist_write_json_file_atomic(const char *path, const JsonValue *value);

// --- Window state ----------------------------------------------------------

// The application window as persisted between runs (the file below): its
// size, whether it was maximized, and the interface zoom (the global font
// size everything is measured in -- Ctrl+Shift+=/- in a running mep).
//
// `width`/`height` are deliberately the last size the window had while *not*
// maximized: a maximized window's size is the screen's, and reopening a plain
// window that big -- or un-maximizing to it -- is not the size the user
// actually chose. So the pair means "the size to open at, and to fall back to
// when the window is un-maximized", which is what a window manager itself
// calls the restore geometry.
//
// One struct and one file for all three because they share a lifetime and a
// scope: they are the window's, not any project's, and mep has to settle all
// of them before it knows which project the window will end up showing.
typedef struct PersistWindowState {
    int width;
    int height;
    bool maximized;
    // 0 means "nothing saved, use the build's default" -- the caller's own
    // default font size, not a zoom level this file can name.
    float font_size;
} PersistWindowState;

// Sizes outside this range are not a window the user picked: a window
// manager reports 0x0 for a window it has not mapped yet, and anything past
// the upper bound is a corrupt or hand-edited file rather than a display.
// Restoring either would open mep at a size it could not be resized out of.
#define PERSIST_MIN_WINDOW_DIMENSION 240
#define PERSIST_MAX_WINDOW_DIMENSION 32000

/** @brief Whether a width/height pair is a plausible window size to save or restore (both within the range above). */
bool persist_valid_window_size(int width, int height);

// A deliberately wide sanity range rather than a second copy of the real zoom
// limits: main.cpp owns those (kMinFontSize/kMaxFontSize) and ApplyFontSize
// clamps every size to them anyway, including one restored from this file.
// What this rejects is a value that isn't a font size at all -- absent, zero,
// negative, or a NaN/inf that would survive the clamp and poison every
// measurement made from it.
#define PERSIST_MAX_FONT_SIZE 1000.0f

/** @brief Whether a persisted zoom value is a usable font size at all: finite and within (0, PERSIST_MAX_FONT_SIZE]. */
bool persist_valid_font_size(float font_size);

// `<data_dir>/window.json`. One file for the whole application, not one per
// project: the window is the application's, and mep has no way to know which
// project a window will end up showing before it has to open that window.
Str persist_window_state_path(StrView data_dir);

/**
 * @brief Reads the persisted window state from `data_dir` (empty reads nothing). True only when the file
 * existed, parsed, and held a plausible size -- callers treat false as "nothing saved, use the defaults".
 * `out` is untouched on false; on true `font_size` comes back 0 when the file holds no usable zoom,
 * leaving the caller's own default in place.
 */
bool persist_read_window_state(StrView data_dir, PersistWindowState *out);
/**
 * @brief Writes the window state for the next run. An implausible size is not written rather than being
 * written and ignored on the way back in, and an implausible zoom is omitted rather than blocking the size.
 */
bool persist_write_window_state(StrView data_dir, const PersistWindowState *state);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The C++ persist.h included all of these, and includers use them through
// it (editor.cpp's mkdir, for one).
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#if !defined(__EMSCRIPTEN__)
#include <sys/stat.h>
#endif

#include "base/cxx_shim.h"

inline std::string MepDataDir() {
    Str s = persist_data_dir();
    return mepc::take_std(s);
}
inline std::string MepAgentSocketDir() {
    Str s = persist_agent_socket_dir();
    return mepc::take_std(s);
}
inline bool ReadJsonFile(const std::string &path, Json *out) {
    JsonValue v;
    json_init(&v);
    const bool ok = persist_read_json_file(path.c_str(), &v);
    if (ok) *out = Json::FromC(v);
    json_free(&v);
    return ok;
}
inline bool WriteJsonFile(const std::string &path, const Json &value) {
    JsonValue v = value.ToC();
    const bool ok = persist_write_json_file(path.c_str(), &v);
    json_free(&v);
    return ok;
}
inline bool WriteJsonFileAtomic(const std::string &path, const Json &value) {
    JsonValue v = value.ToC();
    const bool ok = persist_write_json_file_atomic(path.c_str(), &v);
    json_free(&v);
    return ok;
}

struct WindowState {
    int width = 0;
    int height = 0;
    bool maximized = false;
    float font_size = 0.0f;
};
constexpr int kMinWindowDimension = PERSIST_MIN_WINDOW_DIMENSION;
constexpr int kMaxWindowDimension = PERSIST_MAX_WINDOW_DIMENSION;
constexpr float kMaxPersistedFontSize = PERSIST_MAX_FONT_SIZE;
inline bool ValidWindowSize(int width, int height) { return persist_valid_window_size(width, height); }
inline bool ValidPersistedFontSize(float font_size) { return persist_valid_font_size(font_size); }
inline std::string WindowStatePath(const std::string &data_dir) {
    Str s = persist_window_state_path(mepc::sv(data_dir));
    return mepc::take_std(s);
}
inline bool ReadWindowState(const std::string &data_dir, WindowState *out) {
    if (out == nullptr) return false;
    PersistWindowState c = {out->width, out->height, out->maximized, out->font_size};
    if (!persist_read_window_state(mepc::sv(data_dir), &c)) return false;
    out->width = c.width;
    out->height = c.height;
    out->maximized = c.maximized;
    out->font_size = c.font_size;
    return true;
}
inline bool WriteWindowState(const std::string &data_dir, const WindowState &state) {
    const PersistWindowState c = {state.width, state.height, state.maximized, state.font_size};
    return persist_write_window_state(mepc::sv(data_dir), &c);
}
#endif

#endif  // MEP_PERSIST_H
