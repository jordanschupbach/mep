#ifndef MEP_VTERM_H
#define MEP_VTERM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/defaults.h"
#include "base/str.h"

// A cell's foreground/background color. Deliberately not raylib's Color --
// this header has no rendering dependency at all (usable/testable on its
// own) -- the embedding UI maps these to real colors at draw time. Default
// defers to whatever the UI treats as the terminal's own default fg/bg
// (mep's "Normal"/"NormalBg" highlight groups); Indexed is the classic
// 0-15 ANSI + 16-255 xterm 256-color palette; Rgb is 24-bit "true color"
// SGR (38/48;2;r;g;b).
#ifdef __cplusplus
enum class VTermColorKind : uint8_t { Default, Indexed, Rgb };
#define MEP_VTERM_ENUM(cxx) cxx
#else
#define MEP_VTERM_ENUM(cxx) uint8_t
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum { VTERM_COLOR_DEFAULT = 0, VTERM_COLOR_INDEXED = 1, VTERM_COLOR_RGB = 2 };

typedef struct VTermColor {
    MEP_VTERM_ENUM(VTermColorKind) kind MEP_DEFAULT(VTermColorKind::Default);  // VTERM_COLOR_*
    uint8_t index MEP_DEFAULT(0);
    uint8_t r MEP_DEFAULT(0), g MEP_DEFAULT(0), b MEP_DEFAULT(0);
} VTermColor;

bool vterm_color_eq(VTermColor a, VTermColor b);

typedef struct VTermCell {
    // UTF-8, NUL-terminated: one character (up to 4 bytes) -- " " for a
    // blank cell, "" for the continuation half of a wide glyph.
    char ch[5] MEP_DEFAULT(" ");
    VTermColor fg;
    VTermColor bg;
    bool bold MEP_DEFAULT(false);
    bool faint MEP_DEFAULT(false);
    bool italic MEP_DEFAULT(false);
    bool underline MEP_DEFAULT(false);
    bool reverse MEP_DEFAULT(false);
    // Display width of this cell: 1 for a normal cell, 2 for the lead cell
    // of a double-width (CJK/emoji) glyph, 0 for the continuation cell
    // occupying the second column of such a pair (ch is "" there; the lead
    // draws across both columns). Keeping the grid's column arithmetic in
    // step with the wcwidth arithmetic the child process does is what makes
    // prompts/TUIs that emit wide glyphs stay column-aligned.
    uint8_t width MEP_DEFAULT(1);
} VTermCell;

// Display width of a codepoint as a terminal grid column count: 0 for
// zero-width characters (variation selectors, ZWJ/ZWNJ, combining marks),
// 2 for wide glyphs (East Asian Wide/Fullwidth + emoji-presentation
// pictographs), 1 for everything else. Self-contained range tables rather
// than libc wcwidth(): glibc's is locale-dependent and predates emoji
// width conventions, and emscripten's differs again -- this must be
// deterministic across native and wasm builds, and unit-testable.
int vterm_char_width(uint32_t cp);

// Mouse-tracking level the child has requested via DECSET. Off is the
// default; the three active levels are the mutually-exclusive xterm modes
// 1000 (report press/release), 1002 (also report drag with a button held),
// 1003 (report all motion). Modeled as one enum rather than three bools
// because they're levels of a single tracking machine -- setting one and
// resetting any turns tracking off, matching real xterm. The wire
// *encoding* (SGR vs legacy X10) is a separate axis (see vt_mouse_sgr()).
typedef enum VtMouseTracking { VT_MOUSE_OFF, VT_MOUSE_NORMAL, VT_MOUSE_BUTTON_EVENT, VT_MOUSE_ANY_MOTION } VtMouseTracking;

// A minimal-but-broadly-compatible VT100/ANSI/xterm terminal emulator:
// parses a raw child-process output byte stream into a cursor-addressable
// grid of VTermCells, unlike kBuiltinRun's mep_ansi_render (main.cpp) --
// which only understands newlines and SGR colors, discarding cursor
// motion/erase entirely -- so this is what makes a real shell prompt or a
// full-screen program (vim, htop, less) render correctly instead of as
// garbled scrolling text.
//
// Covers: cursor motion (CUU/CUD/CUF/CUB/CNL/CPL/CHA/CUP/VPA), erase
// (ED/EL/ECH), insert/delete line/char (IL/DL/ICH/DCH), scroll regions
// (DECSTBM) and scrolling (SU/SD, and implicit scroll-at-margin on LF),
// SGR colors/attributes (16/256-indexed/24-bit, bold/faint/italic/
// underline/reverse), the alternate screen buffer (so full-screen programs
// swap in and out without trashing scrollback), cursor save/restore (both
// ESC 7/8 and CSI s/u), and UTF-8 text.
//
// Tracks (but does not itself act on) the xterm mouse-reporting modes
// (DECSET 1000/1002/1003 tracking level, 1006 SGR encoding) and
// bracketed-paste mode (2004): the embedding UI reads vt_mouse_tracking()/
// vt_mouse_sgr()/vt_bracketed_paste() to decide whether to encode and
// forward mouse events / wrap pasted text -- this has no input side of its
// own. Deliberately not attempted: sixel/image protocols, DEC
// special-graphics character sets (ESC ( / ESC ) -- the following byte is
// consumed and ignored rather than switching glyph sets). It replies to the
// common DSR, device-attributes, and OSC default-color queries that modern
// TUIs use at startup; all other unrecognized CSI/ESC/OSC/DCS sequences
// are parsed structurally (so their bytes never leak into the visible grid
// as stray text) and then silently discarded.
typedef struct Vt Vt;

// A terminal with the given grid size (each clamped to at least 1), blank
// primary and alternate screens.
Vt *vt_new(int rows, int cols);
void vt_free(Vt *t);

// Feeds a raw chunk of the child process's output. Chunks may split a
// UTF-8 sequence or an escape sequence at an arbitrary byte boundary
// (PTY reads aren't message-framed) -- partial parser state carries over
// to the next call. `*replies` (replaced) is what the terminal answers the
// child with (DSR/DA/OSC query replies), to write back to it.
void vt_feed(Vt *t, const char *data, size_t len, Str *replies);

// The RGB defaults reported to applications through OSC 10/11 queries
// (only their RGB channels are used).
void vt_set_osc_default_colors(Vt *t, VTermColor foreground, VTermColor background);
// Whether the application has queried both OSC 10 and OSC 11.
bool vt_queries_osc_default_colors(const Vt *t);

// Resizes the visible grid, preserving as much of the primary screen's
// content as fits and reallocating the alt screen blank.
void vt_resize(Vt *t, int rows, int cols);
int vt_rows(const Vt *t);
int vt_cols(const Vt *t);
// The cell on the active (primary or alt) visible screen; a shared blank
// cell out of bounds.
const VTermCell *vt_at(const Vt *t, int row, int col);
int vt_cursor_row(const Vt *t);
int vt_cursor_col(const Vt *t);
bool vt_cursor_visible(const Vt *t);  // DECTCEM
bool vt_alt_screen_active(const Vt *t);
bool vt_application_cursor_keys(const Vt *t);  // DECCKM
VtMouseTracking vt_mouse_tracking(const Vt *t);
bool vt_mouse_sgr(const Vt *t);         // DECSET 1006
bool vt_bracketed_paste(const Vt *t);  // DECSET 2004
// Lines scrolled off the top of the primary screen, oldest first (up to
// 5000 kept), and their cells (a blank cell out of bounds).
int vt_scrollback_lines(const Vt *t);
const VTermCell *vt_scrollback_at(const Vt *t, int row, int col);
// The OSC 0/1/2 window title.
StrView vt_title(const Vt *t);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>

inline bool operator==(const VTermColor &a, const VTermColor &b) { return vterm_color_eq(a, b); }
inline bool operator!=(const VTermColor &a, const VTermColor &b) { return !vterm_color_eq(a, b); }

inline int VTermCharWidth(uint32_t cp) { return vterm_char_width(cp); }

enum class VTermMouseTracking : uint8_t { Off, Normal, ButtonEvent, AnyMotion };

class VTerm {
public:
    VTerm(int rows, int cols) : t_(vt_new(rows, cols)) {}
    ~VTerm() { vt_free(t_); }
    VTerm(const VTerm &) = delete;
    VTerm &operator=(const VTerm &) = delete;

    std::string Feed(const std::string &data) {
        Str replies = STR_INIT;
        vt_feed(t_, data.data(), data.size(), &replies);
        std::string out(replies.ptr ? replies.ptr : "", replies.len);
        str_free(&replies);
        return out;
    }
    void SetOscDefaultColors(VTermColor foreground, VTermColor background) { vt_set_osc_default_colors(t_, foreground, background); }
    bool QueriesOscDefaultColors() const { return vt_queries_osc_default_colors(t_); }
    void Resize(int rows, int cols) { vt_resize(t_, rows, cols); }
    int Rows() const { return vt_rows(t_); }
    int Cols() const { return vt_cols(t_); }
    const VTermCell &At(int row, int col) const { return *vt_at(t_, row, col); }
    int CursorRow() const { return vt_cursor_row(t_); }
    int CursorCol() const { return vt_cursor_col(t_); }
    bool CursorVisible() const { return vt_cursor_visible(t_); }
    bool AltScreenActive() const { return vt_alt_screen_active(t_); }
    bool ApplicationCursorKeys() const { return vt_application_cursor_keys(t_); }
    VTermMouseTracking MouseTracking() const { return static_cast<VTermMouseTracking>(vt_mouse_tracking(t_)); }
    bool MouseSgr() const { return vt_mouse_sgr(t_); }
    bool BracketedPaste() const { return vt_bracketed_paste(t_); }
    int ScrollbackLines() const { return vt_scrollback_lines(t_); }
    const VTermCell &ScrollbackAt(int row, int col) const { return *vt_scrollback_at(t_, row, col); }
    const std::string &Title() const {
        const StrView v = vt_title(t_);
        title_.assign(v.ptr ? v.ptr : "", v.len);
        return title_;
    }

private:
    Vt *t_;
    mutable std::string title_;
};
#endif
#undef MEP_VTERM_ENUM

#endif  // MEP_VTERM_H
