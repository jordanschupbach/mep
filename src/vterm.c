#include "vterm.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"

typedef struct VtRange {
    uint32_t first, last;
} VtRange;

// Zero-width codepoints: format controls, variation selectors, and the
// combining-mark ranges a terminal realistically sees. A pragmatic subset
// of Unicode's full Mn/Me/Cf categories (~350 ranges) -- the long tail is
// scripts whose base letters mep can't shape anyway; an unlisted combining
// mark degrades to a spurious 1-column cell, same as before this table
// existed. Sorted by first codepoint (binary-searched below).
static const VtRange kZeroWidthRanges[] = {
    {0x0300, 0x036F},    // combining diacritical marks
    {0x0483, 0x0489},    // Cyrillic combining
    {0x0591, 0x05BD},    // Hebrew points
    {0x05BF, 0x05BF},
    {0x05C1, 0x05C2},
    {0x0610, 0x061A},    // Arabic marks
    {0x064B, 0x065F},
    {0x0670, 0x0670},
    {0x06D6, 0x06DC},
    {0x0E31, 0x0E31},    // Thai vowel/tone marks
    {0x0E34, 0x0E3A},
    {0x0E47, 0x0E4E},
    {0x1AB0, 0x1AFF},    // combining diacritical marks extended
    {0x1DC0, 0x1DFF},    // combining diacritical marks supplement
    {0x200B, 0x200F},    // ZWSP/ZWNJ/ZWJ/LRM/RLM
    {0x20D0, 0x20FF},    // combining marks for symbols
    {0xFE00, 0xFE0F},    // variation selectors (VS1-16 -- emoji/text presentation)
    {0xFE20, 0xFE2F},    // combining half marks
    {0xFEFF, 0xFEFF},    // zero-width no-break space / BOM
    {0xE0100, 0xE01EF},  // variation selectors supplement
};

// Wide (2-column) codepoints: the standard compact East Asian Wide/
// Fullwidth set plus the emoji-presentation pictograph blocks -- the same
// widths starship/TUI libraries (unicode-width et al.) assume when they
// compute prompt layout, which is the whole point: the grid's column
// arithmetic has to agree with the child process's. Sorted by first
// codepoint (binary-searched below).
static const VtRange kWideRanges[] = {
    {0x1100, 0x115F},    // Hangul Jamo leading consonants
    {0x231A, 0x231B},    // watch/hourglass
    {0x2329, 0x232A},    // angle brackets
    {0x23E9, 0x23EC},    // black double arrows
    {0x23F0, 0x23F0},
    {0x23F3, 0x23F3},
    {0x25FD, 0x25FE},    // small squares
    {0x2614, 0x2615},    // umbrella/hot beverage
    {0x2648, 0x2653},    // zodiac
    {0x267F, 0x267F},
    {0x2693, 0x2693},
    {0x26A1, 0x26A1},
    {0x26AA, 0x26AB},
    {0x26BD, 0x26BE},
    {0x26C4, 0x26C5},
    {0x26CE, 0x26CE},
    {0x26D4, 0x26D4},
    {0x26EA, 0x26EA},
    {0x26F2, 0x26F3},
    {0x26F5, 0x26F5},
    {0x26FA, 0x26FA},
    {0x26FD, 0x26FD},
    {0x2705, 0x2705},
    {0x270A, 0x270B},
    {0x2728, 0x2728},
    {0x274C, 0x274C},
    {0x274E, 0x274E},
    {0x2753, 0x2755},
    {0x2757, 0x2757},
    {0x2795, 0x2797},
    {0x27B0, 0x27B0},
    {0x27BF, 0x27BF},
    {0x2B1B, 0x2B1C},
    {0x2B50, 0x2B50},
    {0x2B55, 0x2B55},
    {0x2E80, 0x303E},    // CJK radicals .. CJK symbols/punctuation
    {0x3041, 0x33FF},    // Hiragana .. CJK compatibility
    {0x3400, 0x4DBF},    // CJK ext A
    {0x4E00, 0x9FFF},    // CJK unified
    {0xA000, 0xA4CF},    // Yi
    {0xA960, 0xA97F},    // Hangul Jamo extended-A
    {0xAC00, 0xD7A3},    // Hangul syllables
    {0xF900, 0xFAFF},    // CJK compatibility ideographs
    {0xFE10, 0xFE19},    // vertical forms
    {0xFE30, 0xFE6B},    // CJK compatibility forms + small forms
    {0xFF00, 0xFF60},    // fullwidth forms
    {0xFFE0, 0xFFE6},    // fullwidth signs
    {0x1F004, 0x1F004},  // mahjong red dragon
    {0x1F0CF, 0x1F0CF},  // playing card joker
    {0x1F18E, 0x1F18E},
    {0x1F191, 0x1F19A},
    {0x1F200, 0x1F2FF},  // enclosed ideographic supplement
    {0x1F300, 0x1F64F},  // pictographs + emoticons
    {0x1F680, 0x1F6FF},  // transport pictographs
    {0x1F900, 0x1F9FF},  // supplemental pictographs
    {0x1FA70, 0x1FAFF},  // symbols and pictographs extended-A
    {0x20000, 0x3FFFD},  // CJK ext B..H
};

// Binary-searches a sorted, non-overlapping codepoint range table for
// membership of cp.
static bool in_range_table(const VtRange *ranges, size_t count, uint32_t cp) {
    // First range whose start is > cp; the candidate is the one before it.
    size_t lo = 0, hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (cp < ranges[mid].first) hi = mid;
        else lo = mid + 1;
    }
    return lo != 0 && cp <= ranges[lo - 1].last;
}

// The first codepoint of a (well-formed, put_byte-assembled) UTF-8
// string; empty or malformed input decodes as U+FFFD.
static uint32_t decode_utf8_first(const char *s, size_t n) {
    if (n == 0) return 0xFFFD;
    unsigned char b0 = (unsigned char)s[0];
    if (b0 < 0x80) return b0;
    int len = (b0 & 0xE0) == 0xC0 ? 2 : (b0 & 0xF0) == 0xE0 ? 3 : (b0 & 0xF8) == 0xF0 ? 4 : 0;
    if (len == 0 || (int)n < len) return 0xFFFD;
    uint32_t cp = b0 & (0xFFu >> (len + 1));
    for (int i = 1; i < len; i++) cp = (cp << 6) | ((unsigned char)s[i] & 0x3F);
    return cp;
}

#define VT_COUNT(a) (sizeof(a) / sizeof((a)[0]))

int vterm_char_width(uint32_t cp) {
    if (in_range_table(kZeroWidthRanges, VT_COUNT(kZeroWidthRanges), cp)) return 0;
    if (in_range_table(kWideRanges, VT_COUNT(kWideRanges), cp)) return 2;
    return 1;
}

bool vterm_color_eq(VTermColor a, VTermColor b) {
    return a.kind == b.kind && a.index == b.index && a.r == b.r && a.g == b.g && a.b == b.b;
}

// --- State ---------------------------------------------------------------

enum { VT_MAX_SCROLLBACK = 5000, VT_CSI_CAP = 256, VT_OSC_CAP = 1024 };

typedef enum VtParseState {
    VT_GROUND,
    VT_ESCAPE,
    VT_CSI_ENTRY,
    VT_STRING_TERM,
    VT_STRING_TERM_ESC,
    VT_CHARSET_DESIGNATE,
    VT_UTF8_CONT
} VtParseState;

// One row of cells. Screen rows are always `cols` long; a scrollback line
// keeps the width the screen had when it scrolled off.
typedef struct VtLine {
    VTermCell *cells;
    int len, cap;
} VtLine;

struct Vt {
    int rows, cols;
    // Each screen's rows are addressed through a row map (logical row ->
    // storage row), so scrolling a region rotates indices, not cells.
    VtLine *primary_rows, *alt_rows;
    size_t *primary_map, *alt_map;
    bool alt_active;
    bool app_cursor_keys;
    VtMouseTracking mouse_tracking;
    bool mouse_sgr;        // DECSET 1006 (SGR extended coordinates)
    bool mouse_urxvt;      // DECSET 1015 (urxvt encoding -- tracked, not emitted)
    bool bracketed_paste;  // DECSET 2004
    // Ring of up to VT_MAX_SCROLLBACK lines, oldest at sb_head.
    VtLine *scrollback;
    int sb_head, sb_count;

    int cursor_row, cursor_col;
    bool cursor_visible;
    bool pending_wrap;
    int saved_cursor_row, saved_cursor_col;
    int top_margin, bottom_margin;  // inclusive, 0-indexed scroll region

    VTermColor pen_fg, pen_bg;
    bool pen_bold, pen_faint, pen_italic, pen_underline, pen_reverse;

    Str title;
    VTermColor osc_default_fg, osc_default_bg;
    bool queried_osc_default_fg;
    bool queried_osc_default_bg;
    Str replies;

    VtParseState state;
    char csi_buf[VT_CSI_CAP];  // accumulated bytes since CSI (ESC [) until a final byte
    int csi_len;
    Str osc_buf;  // accumulated bytes since OSC (ESC ]) until BEL/ST
    bool is_osc;  // StringTerm payload is OSC (title-relevant) vs. DCS/PM/APC (fully discarded)
    char utf8_pending[4];  // partial multi-byte UTF-8 sequence
    int utf8_len;
    int utf8_remaining;
};

static const VTermCell kBlankCell = {.ch = " ", .width = 1};
static const VTermColor kDefaultColor = {0};

static void put_byte(Vt *t, unsigned char c);
static void new_line_at_cursor(Vt *t);
static void scroll_region_up(Vt *t, int n, bool push_scrollback);
static void scroll_region_down(Vt *t, int n);
static void clamp_cursor(Vt *t);

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }
static long long llmin(long long a, long long b) { return a < b ? a : b; }
static long long llmax(long long a, long long b) { return a > b ? a : b; }
// Cursor arithmetic on CSI parameters runs in long long and lands back in
// int saturated -- clamp_cursor() then brings it on-screen. (A parameter
// near INT_MAX overflowed int arithmetic before.)
static int sat(long long v) { return v > INT_MAX ? INT_MAX : v < INT_MIN ? INT_MIN : (int)v; }

static void line_blank(VtLine *line, int cols) {
    if (line->cap < cols) {
        line->cells = (VTermCell *)xrealloc(line->cells, (size_t)cols * sizeof(VTermCell));
        line->cap = cols;
    }
    line->len = cols;
    for (int i = 0; i < cols; i++) line->cells[i] = kBlankCell;
}

static void line_free(VtLine *line) {
    free(line->cells);
    line->cells = NULL;
    line->len = line->cap = 0;
}

static VtLine *lines_new(int rows, int cols) {
    VtLine *lines = (VtLine *)xcalloc((size_t)rows, sizeof(VtLine));
    for (int r = 0; r < rows; r++) line_blank(&lines[r], cols);
    return lines;
}

static void lines_free(VtLine *lines, int rows) {
    for (int r = 0; r < rows; r++) line_free(&lines[r]);
    free(lines);
}

static size_t *map_new(int rows) {
    size_t *map = (size_t *)xmalloc((size_t)rows * sizeof(size_t));
    for (int i = 0; i < rows; i++) map[i] = (size_t)i;
    return map;
}

static VtLine *grid(const Vt *t) { return t->alt_active ? t->alt_rows : t->primary_rows; }
static size_t *row_map(const Vt *t) { return t->alt_active ? t->alt_map : t->primary_map; }
static VtLine *row_at(const Vt *t, int row) { return &grid(t)[row_map(t)[row]]; }
static VTermCell *cell_at(Vt *t, int row, int col) { return &row_at(t, row)->cells[col]; }

Vt *vt_new(int rows, int cols) {
    Vt *t = (Vt *)xcalloc(1, sizeof(Vt));
    t->rows = imax(1, rows);
    t->cols = imax(1, cols);
    t->primary_rows = lines_new(t->rows, t->cols);
    t->alt_rows = lines_new(t->rows, t->cols);
    t->primary_map = map_new(t->rows);
    t->alt_map = map_new(t->rows);
    t->mouse_tracking = VT_MOUSE_OFF;
    t->cursor_visible = true;
    t->bottom_margin = t->rows - 1;
    t->osc_default_fg = (VTermColor){.kind = VTERM_COLOR_RGB, .r = 255, .g = 255, .b = 255};
    t->osc_default_bg = (VTermColor){.kind = VTERM_COLOR_RGB};
    t->state = VT_GROUND;
    return t;
}

void vt_free(Vt *t) {
    if (!t) return;
    lines_free(t->primary_rows, t->rows);
    lines_free(t->alt_rows, t->rows);
    free(t->primary_map);
    free(t->alt_map);
    if (t->scrollback) {
        for (int i = 0; i < VT_MAX_SCROLLBACK; i++) line_free(&t->scrollback[i]);
        free(t->scrollback);
    }
    str_free(&t->title);
    str_free(&t->replies);
    str_free(&t->osc_buf);
    free(t);
}

static void blank_all_rows(Vt *t) {
    for (int r = 0; r < t->rows; r++) {
        line_blank(&t->primary_rows[r], t->cols);
        line_blank(&t->alt_rows[r], t->cols);
        t->primary_map[r] = (size_t)r;
        t->alt_map[r] = (size_t)r;
    }
}

void vt_feed(Vt *t, const char *data, size_t len, Str *replies) {
    str_clear(&t->replies);
    for (size_t i = 0; i < len; i++) put_byte(t, (unsigned char)data[i]);
    if (replies) {
        Str out = t->replies;
        t->replies = *replies;
        *replies = out;
    }
    str_clear(&t->replies);
}

void vt_set_osc_default_colors(Vt *t, VTermColor foreground, VTermColor background) {
    t->osc_default_fg = foreground;
    t->osc_default_bg = background;
}

bool vt_queries_osc_default_colors(const Vt *t) { return t->queried_osc_default_fg && t->queried_osc_default_bg; }

void vt_resize(Vt *t, int rows, int cols) {
    rows = imax(1, rows);
    cols = imax(1, cols);
    if (rows == t->rows && cols == t->cols) return;
    // Primary screen preserves as much existing content as fits,
    // top-left anchored; the alt screen is just reallocated blank (a
    // full-screen program redraws on SIGWINCH anyway). Read through the
    // old row map (the screen's logical order), write out in the new
    // one's identity order.
    VtLine *new_primary = lines_new(rows, cols);
    for (int r = 0; r < imin(rows, t->rows); r++) {
        const VtLine *old_row = &t->primary_rows[t->primary_map[r]];
        for (int c = 0; c < imin(cols, t->cols); c++) new_primary[r].cells[c] = old_row->cells[c];
    }
    // A wide pair cut at the new right edge leaves a lead with no room
    // for its continuation -- blank it rather than let it draw into the
    // (now nonexistent) next column.
    for (int r = 0; r < rows; r++) {
        VTermCell *last = &new_primary[r].cells[cols - 1];
        if (last->width == 2) *last = kBlankCell;
    }
    lines_free(t->primary_rows, t->rows);
    lines_free(t->alt_rows, t->rows);
    t->primary_rows = new_primary;
    t->alt_rows = lines_new(rows, cols);
    free(t->primary_map);
    free(t->alt_map);
    t->primary_map = map_new(rows);
    t->alt_map = map_new(rows);
    t->rows = rows;
    t->cols = cols;
    t->top_margin = 0;
    t->bottom_margin = t->rows - 1;
    t->cursor_row = imin(t->cursor_row, t->rows - 1);
    t->cursor_col = imin(t->cursor_col, t->cols - 1);
    t->pending_wrap = false;
}

int vt_rows(const Vt *t) { return t->rows; }
int vt_cols(const Vt *t) { return t->cols; }

const VTermCell *vt_at(const Vt *t, int row, int col) {
    if (row < 0 || row >= t->rows || col < 0 || col >= t->cols) return &kBlankCell;
    return &row_at(t, row)->cells[col];
}

int vt_cursor_row(const Vt *t) { return t->cursor_row; }
int vt_cursor_col(const Vt *t) { return t->cursor_col; }
bool vt_cursor_visible(const Vt *t) { return t->cursor_visible; }
bool vt_alt_screen_active(const Vt *t) { return t->alt_active; }
bool vt_application_cursor_keys(const Vt *t) { return t->app_cursor_keys; }
VtMouseTracking vt_mouse_tracking(const Vt *t) { return t->mouse_tracking; }
bool vt_mouse_sgr(const Vt *t) { return t->mouse_sgr; }
bool vt_bracketed_paste(const Vt *t) { return t->bracketed_paste; }
int vt_scrollback_lines(const Vt *t) { return t->sb_count; }

const VTermCell *vt_scrollback_at(const Vt *t, int row, int col) {
    if (row < 0 || row >= t->sb_count) return &kBlankCell;
    const VtLine *line = &t->scrollback[(t->sb_head + row) % VT_MAX_SCROLLBACK];
    if (col < 0 || col >= line->len) return &kBlankCell;
    return &line->cells[col];
}

StrView vt_title(const Vt *t) { return str_view(&t->title); }

// --- Byte-level parsing ------------------------------------------------

static void clear_wide_overwrite(Vt *t, int row, int col) {
    if (row < 0 || row >= t->rows || col < 0 || col >= t->cols) return;
    VTermCell *cell = cell_at(t, row, col);
    if (cell->width == 0 && col > 0) {
        VTermCell *lead = cell_at(t, row, col - 1);
        if (lead->width == 2) *lead = kBlankCell;
    } else if (cell->width == 2 && col + 1 < t->cols) {
        VTermCell *cont = cell_at(t, row, col + 1);
        if (cont->width == 0) *cont = kBlankCell;
    }
}

static void put_char(Vt *t, const char *utf8_char, size_t n) {
    uint32_t cp = decode_utf8_first(utf8_char, n);
    int width = vterm_char_width(cp);
    // Zero-width characters (variation selectors, ZWJ, combining marks)
    // are DROPPED, not merged into the previous cell's string: the
    // renderer draws every codepoint in a cell's ch through the font's
    // cmap with no shaping, so a merged U+FE0F would draw as the
    // missing-glyph '?' *after* the base glyph -- strictly worse than
    // dropping. (If a color-emoji/shaping tier ever lands, the upgrade
    // path is merging here plus a renderer that consumes only the first
    // codepoint.) Cost of dropping: a decomposed accent (e + U+0301)
    // degrades to the bare base letter.
    if (width == 0) return;
    if (t->pending_wrap) {
        t->cursor_col = 0;
        new_line_at_cursor(t);
        t->pending_wrap = false;
    }
    if (width == 2 && t->cols < 2) width = 1;  // degenerate 1-column grid: clamp rather than wrap forever
    if (width == 2 && t->cursor_col == t->cols - 1) {
        // A wide glyph doesn't fit in the last column: xterm blanks the
        // orphan column (with the pen's background) and writes the glyph
        // at the start of the next line.
        clear_wide_overwrite(t, t->cursor_row, t->cursor_col);
        VTermCell *orphan = cell_at(t, t->cursor_row, t->cursor_col);
        *orphan = kBlankCell;
        orphan->bg = t->pen_bg;
        t->cursor_col = 0;
        new_line_at_cursor(t);
    }
    clear_wide_overwrite(t, t->cursor_row, t->cursor_col);
    if (width == 2) clear_wide_overwrite(t, t->cursor_row, t->cursor_col + 1);
    VTermCell *cell = cell_at(t, t->cursor_row, t->cursor_col);
    memcpy(cell->ch, utf8_char, n);  // n <= 4: one character
    cell->ch[n] = '\0';
    cell->fg = t->pen_fg;
    cell->bg = t->pen_bg;
    cell->bold = t->pen_bold;
    cell->faint = t->pen_faint;
    cell->italic = t->pen_italic;
    cell->underline = t->pen_underline;
    cell->reverse = t->pen_reverse;
    cell->width = (uint8_t)width;
    if (width == 2) {
        // Continuation cell: empty ch, width 0, same pen attrs as the
        // lead so background/underline stay consistent if drawn, and so
        // a plain-text snapshot (EnterTerminalNormalMode) degrades it to
        // a space that keeps columns aligned.
        VTermCell *cont = cell_at(t, t->cursor_row, t->cursor_col + 1);
        *cont = *cell;
        cont->ch[0] = '\0';
        cont->width = 0;
    }
    if (t->cursor_col + width < t->cols) {
        t->cursor_col += width;
    } else {
        t->cursor_col = t->cols - 1;
        t->pending_wrap = true;
    }
}

static void handle_control(Vt *t, unsigned char c) {
    switch (c) {
        case 0x07:  // BEL
            break;
        case 0x08:  // BS
            t->cursor_col = imax(0, t->cursor_col - 1);
            t->pending_wrap = false;
            break;
        case 0x09: {  // TAB
            int next = (t->cursor_col / 8 + 1) * 8;
            t->cursor_col = imin(t->cols - 1, next);
            break;
        }
        case 0x0A:
        case 0x0B:
        case 0x0C:  // LF/VT/FF
            new_line_at_cursor(t);
            t->pending_wrap = false;
            break;
        case 0x0D:  // CR
            t->cursor_col = 0;
            t->pending_wrap = false;
            break;
        default:
            break;  // other C0 controls (SO/SI, ...) ignored
    }
}

static void reply(Vt *t, const char *bytes) { str_append_cstr(&t->replies, bytes); }

// OSC 10/11 represents each 8-bit channel as a four-hex-digit value.  A
// byte replicated into both octets preserves its exact intensity.
static void reply_osc_color(Vt *t, const char *num, VTermColor c) {
    str_appendf(&t->replies, "\x1b]%s;rgb:%02x%02x/%02x%02x/%02x%02x\x1b\\", num, c.r, c.r, c.g, c.g, c.b, c.b);
}

static bool view_is(const char *p, size_t n, const char *lit) { return n == strlen(lit) && memcmp(p, lit, n) == 0; }

static void parse_osc_title(Vt *t) {
    const char *buf = t->osc_buf.ptr;
    const char *semi = buf ? (const char *)memchr(buf, ';', t->osc_buf.len) : NULL;
    if (!semi) return;
    size_t num_len = (size_t)(semi - buf);
    const char *value = semi + 1;
    size_t value_len = t->osc_buf.len - num_len - 1;
    if (view_is(buf, num_len, "0") || view_is(buf, num_len, "1") || view_is(buf, num_len, "2")) {
        str_set(&t->title, (StrView){value, value_len});
    } else if (view_is(value, value_len, "?") && view_is(buf, num_len, "10")) {
        // OSC 10/11 color queries are used by modern TUIs (including
        // Codex) during startup to choose a legible prompt treatment.
        // Report the embedding terminal's configured defaults, not a
        // hard-coded dark-terminal pair.
        t->queried_osc_default_fg = true;
        reply_osc_color(t, "10", t->osc_default_fg);
    } else if (view_is(value, value_len, "?") && view_is(buf, num_len, "11")) {
        t->queried_osc_default_bg = true;
        reply_osc_color(t, "11", t->osc_default_bg);
    }
}

static void execute_esc_final(Vt *t, unsigned char c);
static void execute_csi(Vt *t, char final_byte);

static void handle_escape_byte(Vt *t, unsigned char c) {
    if (c == '[') {
        t->state = VT_CSI_ENTRY;
        t->csi_len = 0;
        return;
    }
    if (c == ']') {
        t->state = VT_STRING_TERM;
        t->is_osc = true;
        str_clear(&t->osc_buf);
        return;
    }
    if (c == 'P' || c == 'X' || c == '^' || c == '_') {  // DCS/SOS/PM/APC -- fully discarded
        t->state = VT_STRING_TERM;
        t->is_osc = false;
        return;
    }
    if (c == '(' || c == ')' || c == '*' || c == '+') {  // charset designation, next byte ignored
        t->state = VT_CHARSET_DESIGNATE;
        return;
    }
    execute_esc_final(t, c);
    t->state = VT_GROUND;
}

static void handle_csi_byte(Vt *t, unsigned char c) {
    if (c >= 0x40 && c <= 0x7E) {
        execute_csi(t, (char)c);
        t->state = VT_GROUND;
        return;
    }
    if (t->csi_len < VT_CSI_CAP) t->csi_buf[t->csi_len++] = (char)c;  // safety cap against runaway input
}

static void handle_osc_byte(Vt *t, unsigned char c) {
    if (c == 0x07) {
        if (t->is_osc) parse_osc_title(t);
        t->state = VT_GROUND;
        return;
    }
    if (c == 0x1B) {
        t->state = VT_STRING_TERM_ESC;
        return;
    }
    if (t->is_osc && t->osc_buf.len < VT_OSC_CAP) str_push(&t->osc_buf, (char)c);
}

static void start_utf8(Vt *t, unsigned char c, int remaining) {
    t->utf8_pending[0] = (char)c;
    t->utf8_len = 1;
    t->utf8_remaining = remaining;
    t->state = VT_UTF8_CONT;
}

static void put_byte(Vt *t, unsigned char c) {
    if (t->state == VT_UTF8_CONT) {
        if ((c & 0xC0) == 0x80) {
            t->utf8_pending[t->utf8_len++] = (char)c;
            if (--t->utf8_remaining == 0) {
                put_char(t, t->utf8_pending, (size_t)t->utf8_len);
                t->utf8_len = 0;
                t->state = VT_GROUND;
            }
            return;
        }
        // Malformed continuation -- abandon the partial sequence and
        // reprocess this byte fresh rather than losing it.
        t->state = VT_GROUND;
        t->utf8_len = 0;
    }

    switch (t->state) {
        case VT_GROUND: {
            if (c == 0x1B) {
                t->state = VT_ESCAPE;
                return;
            }
            if (c < 0x20 || c == 0x7F) {
                handle_control(t, c);
                return;
            }
            const char one = (char)c;
            if (c < 0x80) {
                put_char(t, &one, 1);
                return;
            }
            if ((c & 0xE0) == 0xC0) {
                start_utf8(t, c, 1);
                return;
            }
            if ((c & 0xF0) == 0xE0) {
                start_utf8(t, c, 2);
                return;
            }
            if ((c & 0xF8) == 0xF0) {
                start_utf8(t, c, 3);
                return;
            }
            // Invalid lead byte -- print it verbatim, best effort.
            put_char(t, &one, 1);
            return;
        }
        case VT_ESCAPE:
            handle_escape_byte(t, c);
            return;
        case VT_CSI_ENTRY:
            handle_csi_byte(t, c);
            return;
        case VT_STRING_TERM:
            handle_osc_byte(t, c);
            return;
        case VT_STRING_TERM_ESC:
            if (c == '\\') {
                if (t->is_osc) parse_osc_title(t);
                t->state = VT_GROUND;
            } else {
                // Not a real ST -- bail out defensively and reprocess this
                // byte fresh (single level of recursion: Ground can't
                // re-enter this branch from within itself).
                t->state = VT_GROUND;
                put_byte(t, c);
            }
            return;
        case VT_CHARSET_DESIGNATE:
            t->state = VT_GROUND;  // designator byte consumed and ignored
            return;
        case VT_UTF8_CONT:
            return;  // unreachable (handled above)
    }
}

// --- CSI / SGR dispatch --------------------------------------------------

// At most one parameter per body byte, plus one.
enum { VT_MAX_PARAMS = VT_CSI_CAP + 1 };

// Splits a CSI body at ';' into numbers (an empty or digitless field is 0;
// an empty body is one 0). Returns the count, always >= 1.
static size_t parse_csi_params(const char *body, size_t n, int *out) {
    size_t count = 0;
    size_t i = 0;
    for (;;) {
        const char *semi_p = (const char *)memchr(body + i, ';', n - i);
        size_t end = semi_p ? (size_t)(semi_p - body) : n;
        // Wraps like the int arithmetic it replaces on absurdly long
        // digit runs, without the overflow.
        unsigned val = 0;
        bool any_digit = false;
        for (size_t k = i; k < end; k++) {
            char ch = body[k];
            if (ch >= '0' && ch <= '9') {
                val = val * 10u + (unsigned)(ch - '0');
                any_digit = true;
            } else {
                break;  // stray intermediate byte mixed into a param field -- stop reading digits
            }
        }
        out[count++] = any_digit ? (int)val : 0;
        if (!semi_p) break;
        i = end + 1;
    }
    return count;
}

// 0/absent means "use default" for most ops (VT convention) -- ops where
// 0 is itself meaningful (ED/EL mode, SGR codes) read p[i] directly
// instead of through this.
static int param_or(const int *p, size_t np, size_t i, int def) { return (i < np && p[i] != 0) ? p[i] : def; }

static void erase_in_line(Vt *t, int mode) {
    int c0 = 0, c1 = t->cols - 1;
    if (mode == 0) c0 = t->cursor_col;
    else if (mode == 1) c1 = t->cursor_col;
    // Interior of the range resets widths wholesale; only the edges can
    // cut a wide pair in half and orphan the half outside the range.
    clear_wide_overwrite(t, t->cursor_row, c0);
    clear_wide_overwrite(t, t->cursor_row, c1);
    for (int c = c0; c <= c1; c++) *cell_at(t, t->cursor_row, c) = kBlankCell;
}

static void erase_in_display(Vt *t, int mode) {
    if (mode == 0) {
        erase_in_line(t, 0);
        for (int r = t->cursor_row + 1; r < t->rows; r++)
            for (int c = 0; c < t->cols; c++) *cell_at(t, r, c) = kBlankCell;
    } else if (mode == 1) {
        erase_in_line(t, 1);
        for (int r = 0; r < t->cursor_row; r++)
            for (int c = 0; c < t->cols; c++) *cell_at(t, r, c) = kBlankCell;
    } else {
        for (int r = 0; r < t->rows; r++)
            for (int c = 0; c < t->cols; c++) *cell_at(t, r, c) = kBlankCell;
    }
}

static void insert_chars(Vt *t, int n) {
    n = imax(0, n);
    const int row = t->cursor_row;
    const long long end = (long long)t->cursor_col + n;
    // A pair straddling the cursor loses its shifted half -- blank the
    // stranded lead before shifting. (A pair torn mid-row by the shift
    // itself can't happen: both halves move together.)
    clear_wide_overwrite(t, row, t->cursor_col);
    for (int c = t->cols - 1; c >= end; c--) *cell_at(t, row, c) = *cell_at(t, row, c - n);
    for (int c = t->cursor_col; c < llmin(t->cols, end); c++) *cell_at(t, row, c) = kBlankCell;
    // Post-shift edges: a continuation shifted to the seam whose lead was
    // torn off above, or a lead pushed into the last column whose
    // continuation fell off the row end.
    if (end < t->cols && cell_at(t, row, (int)end)->width == 0) *cell_at(t, row, (int)end) = kBlankCell;
    if (cell_at(t, row, t->cols - 1)->width == 2) *cell_at(t, row, t->cols - 1) = kBlankCell;
}

static void delete_chars(Vt *t, int n) {
    n = imax(0, n);
    const int row = t->cursor_row;
    // As in insert_chars: fix the pair straddling the cursor before the
    // shift, and afterwards a continuation pulled to the cursor position
    // whose lead was inside the deleted range.
    clear_wide_overwrite(t, row, t->cursor_col);
    for (int c = t->cursor_col; c < t->cols - n; c++) *cell_at(t, row, c) = *cell_at(t, row, c + n);
    for (int c = imax(t->cursor_col, t->cols - n); c < t->cols; c++) *cell_at(t, row, c) = kBlankCell;
    if (cell_at(t, row, t->cursor_col)->width == 0) *cell_at(t, row, t->cursor_col) = kBlankCell;
}

static void erase_chars(Vt *t, int n) {
    long long c1 = llmin(t->cols, (long long)t->cursor_col + n) - 1;
    if (c1 < t->cursor_col) return;
    clear_wide_overwrite(t, t->cursor_row, t->cursor_col);
    clear_wide_overwrite(t, t->cursor_row, (int)c1);
    for (int c = t->cursor_col; c <= c1; c++) *cell_at(t, t->cursor_row, c) = kBlankCell;
}

static void enter_alt_screen(Vt *t) {
    if (t->alt_active) return;
    t->alt_active = true;
    for (int r = 0; r < t->rows; r++) {
        line_blank(&t->alt_rows[r], t->cols);
        t->alt_map[r] = (size_t)r;
    }
    t->cursor_row = 0;
    t->cursor_col = 0;
    t->pending_wrap = false;
}

static void leave_alt_screen(Vt *t) {
    if (!t->alt_active) return;
    t->alt_active = false;
    clamp_cursor(t);
    t->pending_wrap = false;
}

static void reset_pen(Vt *t) {
    t->pen_fg = kDefaultColor;
    t->pen_bg = kDefaultColor;
    t->pen_bold = t->pen_faint = t->pen_italic = t->pen_underline = t->pen_reverse = false;
}

static VTermColor indexed_color(int index) { return (VTermColor){.kind = VTERM_COLOR_INDEXED, .index = (uint8_t)index}; }

static VTermColor rgb_color(int r, int g, int b) {
    return (VTermColor){.kind = VTERM_COLOR_RGB, .r = (uint8_t)r, .g = (uint8_t)g, .b = (uint8_t)b};
}

static void execute_sgr(Vt *t, const int *params, size_t np) {
    if (np == 0) {
        reset_pen(t);
        return;
    }
    for (size_t i = 0; i < np; i++) {
        int p = params[i];
        if (p == 0) {
            reset_pen(t);
        } else if (p == 1) {
            t->pen_bold = true;
        } else if (p == 2) {
            t->pen_faint = true;
        } else if (p == 3) {
            t->pen_italic = true;
        } else if (p == 4) {
            t->pen_underline = true;
        } else if (p == 7) {
            t->pen_reverse = true;
        } else if (p == 22) {
            t->pen_bold = false;
            t->pen_faint = false;
        } else if (p == 23) {
            t->pen_italic = false;
        } else if (p == 24) {
            t->pen_underline = false;
        } else if (p == 27) {
            t->pen_reverse = false;
        } else if (p >= 30 && p <= 37) {
            t->pen_fg = indexed_color(p - 30);
        } else if (p == 38) {
            if (i + 2 < np && params[i + 1] == 5) {
                t->pen_fg = indexed_color(params[i + 2]);
                i += 2;
            } else if (i + 4 < np && params[i + 1] == 2) {
                t->pen_fg = rgb_color(params[i + 2], params[i + 3], params[i + 4]);
                i += 4;
            }
        } else if (p == 39) {
            t->pen_fg = kDefaultColor;
        } else if (p >= 40 && p <= 47) {
            t->pen_bg = indexed_color(p - 40);
        } else if (p == 48) {
            if (i + 2 < np && params[i + 1] == 5) {
                t->pen_bg = indexed_color(params[i + 2]);
                i += 2;
            } else if (i + 4 < np && params[i + 1] == 2) {
                t->pen_bg = rgb_color(params[i + 2], params[i + 3], params[i + 4]);
                i += 4;
            }
        } else if (p == 49) {
            t->pen_bg = kDefaultColor;
        } else if (p >= 90 && p <= 97) {
            t->pen_fg = indexed_color(p - 90 + 8);
        } else if (p >= 100 && p <= 107) {
            t->pen_bg = indexed_color(p - 100 + 8);
        }
        // Other SGR codes (5 blink, 9 strikethrough, ...) ignored.
    }
}

static void execute_csi(Vt *t, char final_byte) {
    const bool priv = t->csi_len > 0 && t->csi_buf[0] == '?';
    int p[VT_MAX_PARAMS];
    const size_t np = parse_csi_params(t->csi_buf + (priv ? 1 : 0), (size_t)(t->csi_len - (priv ? 1 : 0)), p);
#define PARAM(i, def) ((long long)param_or(p, np, (i), (def)))

    switch (final_byte) {
        case 'n':
            // DSR 6 (cursor position report).  Codex probes this as part
            // of its terminal initialization and waits for the response
            // before drawing its fully styled input area.
            if (!priv && np > 0 && p[0] == 6) str_appendf(&t->replies, "\x1b[%d;%dR", t->cursor_row + 1, t->cursor_col + 1);
            break;
        case 'c':
            // A conservative xterm primary-device-attributes reply.  It
            // advertises only capabilities Vt implements sufficiently
            // for normal TUI operation, rather than claiming a full xterm.
            if (!priv) reply(t, "\x1b[?62;4;6;22c");
            break;
        case 'u':
            // Kitty keyboard-protocol capability query (CSI ? u).  We do
            // not enable that input protocol, so report its baseline state
            // explicitly instead of leaving the querying TUI waiting.
            if (priv && np == 1 && p[0] == 0) {
                reply(t, "\x1b[?0u");
            } else if (!priv) {
                t->cursor_row = t->saved_cursor_row;
                t->cursor_col = t->saved_cursor_col;
                t->pending_wrap = false;
            }
            break;
        case 'A':
            t->cursor_row = sat(llmax(t->top_margin, t->cursor_row - PARAM(0, 1)));
            break;
        case 'B':
            t->cursor_row = sat(llmin(t->bottom_margin, t->cursor_row + PARAM(0, 1)));
            break;
        case 'C':
            t->cursor_col = sat(llmin(t->cols - 1, t->cursor_col + PARAM(0, 1)));
            break;
        case 'D':
            t->cursor_col = sat(llmax(0, t->cursor_col - PARAM(0, 1)));
            break;
        case 'E':
            t->cursor_row = sat(llmin(t->bottom_margin, t->cursor_row + PARAM(0, 1)));
            t->cursor_col = 0;
            break;
        case 'F':
            t->cursor_row = sat(llmax(t->top_margin, t->cursor_row - PARAM(0, 1)));
            t->cursor_col = 0;
            break;
        case 'G':
            t->cursor_col = sat(llmin(t->cols - 1, llmax(0, PARAM(0, 1) - 1)));
            break;
        case 'd':
            t->cursor_row = sat(llmin(t->rows - 1, llmax(0, PARAM(0, 1) - 1)));
            break;
        case 'H':
        case 'f': {
            long long row = PARAM(0, 1);
            long long col = np > 1 ? PARAM(1, 1) : 1;
            t->cursor_row = sat(llmin(t->rows - 1, llmax(0, row - 1)));
            t->cursor_col = sat(llmin(t->cols - 1, llmax(0, col - 1)));
            t->pending_wrap = false;
            break;
        }
        case 'J':
            erase_in_display(t, np == 0 ? 0 : p[0]);
            break;
        case 'K':
            erase_in_line(t, np == 0 ? 0 : p[0]);
            break;
        case 'L':
        case 'M': {
            // Insert/delete n lines at the cursor row, within the scroll
            // region -- reuse scroll_region_down/up narrowed to
            // [cursor_row, bottom_margin] rather than duplicating the
            // shift logic. push_scrollback=false on the Up (delete) path:
            // this is a cursor-relative shift, not a real top-of-screen
            // scroll, even when cursor_row happens to be 0.
            int n = param_or(p, np, 0, 1);
            int saved_top = t->top_margin;
            t->top_margin = t->cursor_row;
            if (final_byte == 'L') {
                scroll_region_down(t, n);
            } else {
                scroll_region_up(t, n, /*push_scrollback=*/false);
            }
            t->top_margin = saved_top;
            break;
        }
        case 'P':
            delete_chars(t, param_or(p, np, 0, 1));
            break;
        case '@':
            insert_chars(t, param_or(p, np, 0, 1));
            break;
        case 'X':
            erase_chars(t, param_or(p, np, 0, 1));
            break;
        case 'S':
            scroll_region_up(t, param_or(p, np, 0, 1), true);
            break;
        case 'T':
            scroll_region_down(t, param_or(p, np, 0, 1));
            break;
        case 'r': {
            long long top = PARAM(0, 1) - 1;
            long long bottom = (np > 1 ? PARAM(1, t->rows) : t->rows) - 1;
            if (top < 0) top = 0;
            if (bottom >= t->rows) bottom = t->rows - 1;
            if (top < bottom) {
                t->top_margin = (int)top;
                t->bottom_margin = (int)bottom;
            } else {
                t->top_margin = 0;
                t->bottom_margin = t->rows - 1;
            }
            t->cursor_row = t->top_margin;
            t->cursor_col = 0;
            t->pending_wrap = false;
            break;
        }
        case 's':
            t->saved_cursor_row = t->cursor_row;
            t->saved_cursor_col = t->cursor_col;
            break;
        case 'm':
            execute_sgr(t, p, np);
            break;
        case 'h':
        case 'l': {
            bool set = (final_byte == 'h');
            if (priv) {
                for (size_t i = 0; i < np; i++) {
                    int mode = p[i];
                    if (mode == 25) {
                        t->cursor_visible = set;
                    } else if (mode == 1) {
                        t->app_cursor_keys = set;
                    } else if (mode == 1049 || mode == 47 || mode == 1047) {
                        if (set) enter_alt_screen(t);
                        else leave_alt_screen(t);
                    } else if (mode == 1000) {
                        t->mouse_tracking = set ? VT_MOUSE_NORMAL : VT_MOUSE_OFF;
                    } else if (mode == 1002) {
                        t->mouse_tracking = set ? VT_MOUSE_BUTTON_EVENT : VT_MOUSE_OFF;
                    } else if (mode == 1003) {
                        t->mouse_tracking = set ? VT_MOUSE_ANY_MOTION : VT_MOUSE_OFF;
                    } else if (mode == 1006) {
                        t->mouse_sgr = set;
                    } else if (mode == 1015) {
                        t->mouse_urxvt = set;
                    } else if (mode == 2004) {
                        t->bracketed_paste = set;
                    }
                    // The tracking-level modes 1000/1002/1003 are mutually
                    // exclusive levels of one machine: resetting any of them
                    // turns tracking fully Off (an app disables the mouse by
                    // resetting whatever level it set). Other unrecognized
                    // private modes are structurally consumed and ignored.
                }
            }
            break;
        }
        default:
            break;  // unrecognized final byte -- structurally consumed, silently ignored
    }
#undef PARAM
    clamp_cursor(t);
}

static void execute_esc_final(Vt *t, unsigned char c) {
    switch (c) {
        case '7':  // DECSC
            t->saved_cursor_row = t->cursor_row;
            t->saved_cursor_col = t->cursor_col;
            break;
        case '8':  // DECRC
            t->cursor_row = t->saved_cursor_row;
            t->cursor_col = t->saved_cursor_col;
            t->pending_wrap = false;
            break;
        case 'c':  // RIS -- full reset
            blank_all_rows(t);
            t->alt_active = false;
            t->app_cursor_keys = false;
            t->mouse_tracking = VT_MOUSE_OFF;
            t->mouse_sgr = false;
            t->mouse_urxvt = false;
            t->bracketed_paste = false;
            t->cursor_row = 0;
            t->cursor_col = 0;
            t->pending_wrap = false;
            t->top_margin = 0;
            t->bottom_margin = t->rows - 1;
            reset_pen(t);
            t->cursor_visible = true;
            break;
        case 'D':  // IND
            new_line_at_cursor(t);
            break;
        case 'M':  // RI (reverse index)
            if (t->cursor_row == t->top_margin) scroll_region_down(t, 1);
            else if (t->cursor_row > 0) t->cursor_row--;
            break;
        case 'E':  // NEL
            t->cursor_col = 0;
            new_line_at_cursor(t);
            break;
        default:
            break;
    }
    clamp_cursor(t);
}

// --- Grid manipulation ---------------------------------------------------

static void clamp_cursor(Vt *t) {
    t->cursor_row = imax(0, imin(t->cursor_row, t->rows - 1));
    t->cursor_col = imax(0, imin(t->cursor_col, t->cols - 1));
}

static void new_line_at_cursor(Vt *t) {
    if (t->cursor_row == t->bottom_margin) {
        scroll_region_up(t, 1, true);
    } else if (t->cursor_row < t->rows - 1) {
        t->cursor_row++;
    }
}

static void reverse_map(size_t *map, int lo, int hi) {
    for (hi--; lo < hi; lo++, hi--) {
        size_t tmp = map[lo];
        map[lo] = map[hi];
        map[hi] = tmp;
    }
}

// Rotates map[first, last) left by k (the element at first+k becomes
// first), like std::rotate(first, first + k, last).
static void rotate_left(size_t *map, int first, int k, int last) {
    if (k <= 0 || k >= last - first) return;
    reverse_map(map, first, first + k);
    reverse_map(map, first + k, last);
    reverse_map(map, first, last);
}

static void scroll_region_up(Vt *t, int n, bool push_scrollback) {
    if (n <= 0) return;
    int region_h = t->bottom_margin - t->top_margin + 1;
    n = imin(n, region_h);
    const bool to_scrollback = push_scrollback && t->top_margin == 0 && !t->alt_active;
    // Each row leaving the top of the region: its cells go to scrollback
    // (by moving the row's storage, not copying it), and the row that
    // comes back in at the bottom reuses the storage of the scrollback
    // line that just fell off the far end -- so a screenful of scrolling
    // allocates nothing once the history is full.
    for (int i = 0; i < n; i++) {
        VtLine *row = row_at(t, t->top_margin + i);
        if (to_scrollback) {
            if (!t->scrollback) t->scrollback = (VtLine *)xcalloc(VT_MAX_SCROLLBACK, sizeof(VtLine));
            VtLine recycled = {0};
            int slot;
            if (t->sb_count >= VT_MAX_SCROLLBACK) {
                slot = t->sb_head;
                recycled = t->scrollback[slot];
                t->sb_head = (t->sb_head + 1) % VT_MAX_SCROLLBACK;
            } else {
                slot = (t->sb_head + t->sb_count) % VT_MAX_SCROLLBACK;
                t->sb_count++;
            }
            t->scrollback[slot] = *row;
            *row = recycled;
        }
        line_blank(row, t->cols);  // also re-sizes a recycled line the screen has since grown past
    }
    // The cells themselves stay where they are: scrolling the region is
    // just its rows changing which logical row they answer to.
    rotate_left(row_map(t), t->top_margin, n, t->bottom_margin + 1);
}

static void scroll_region_down(Vt *t, int n) {
    if (n <= 0) return;
    int region_h = t->bottom_margin - t->top_margin + 1;
    n = imin(n, region_h);
    // Mirror of scroll_region_up, without the scrollback half: rows pushed
    // off the bottom of a region are simply lost (no terminal keeps
    // history below the screen).
    for (int i = 0; i < n; i++) line_blank(row_at(t, t->bottom_margin - i), t->cols);
    rotate_left(row_map(t), t->top_margin, region_h - n, t->bottom_margin + 1);
}
