// The driver's text primitives that are C so far. See ui_text.h.

#include "ui_text.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/map.h"
#include "base/thread.h"
#include "editor_state.h"
#include "editor_theme.h"
#include "gfx/input.h"
#include "gfx/platform.h"
#include "gfx/renderer2d.h"
#include "gfx/text.h"
#include "gfx/truetype.h"
#include "ui_globals.h"
#include "ui_math.h"

#include "embedded_fonts.h"

// Every Nerd Font icon *set* g_icon_font is baked with, as contiguous
// PUA ranges -- broadened well past mep's own original ~90-glyph UI
// palette (Devicons, Font Awesome (+Extension), Octicons, Powerline
// (+Extra), Seti-UI + Custom, Weather Icons, Pomicons, Codicons) so
// future UI code -- and, via g_terminal_font's own PUA fallback, real CLI
// tools running inside :terminal that emit these icons directly -- has a
// broad icon palette available without a new pyftsubset regeneration for
// every single new glyph. Deliberately EXCLUDES the rest of Material
// Design Icons (U+F0001-U+F1AF0, bigger than every range below combined);
// ui_icon_codepoint_extras carries the handful of individual Material
// Design codepoints mep's file-type icons use. Regenerate
// icon_font_data.h's embedded subset with pyftsubset (its own header
// comment has the command) if this set changes.
const UiCodepointRange ui_icon_codepoint_ranges[] = {
    {0x23fb, 0x23fe}, {0x2630, 0x2630}, {0x2665, 0x2665}, {0x26a1, 0x26a1}, {0x276c, 0x2771}, {0x2b58, 0x2b58},
    {0xe000, 0xe00a},  // Pomicons
    {0xe0a0, 0xe0a3},  // Powerline
    {0xe0b0, 0xe0c8}, {0xe0ca, 0xe0ca}, {0xe0cc, 0xe0d2}, {0xe0d4, 0xe0d4}, {0xe0d6, 0xe0d7},  // Powerline Extra
    {0xe200, 0xe2a9},  // Font Awesome Extension
    {0xe300, 0xe3e3},  // Weather Icons
    {0xe5fa, 0xe6b8},  // Seti-UI + Custom
    {0xe700, 0xe8ef},  // Devicons
    {0xea60, 0xeac7}, {0xeac9, 0xeac9}, {0xeacc, 0xec1e},  // Codicons
    {0xed00, 0xefce}, {0xf000, 0xf381},                    // Font Awesome
    {0xf400, 0xf533},                                      // Octicons
};
const size_t ui_icon_codepoint_ranges_count = sizeof ui_icon_codepoint_ranges / sizeof ui_icon_codepoint_ranges[0];

const int ui_icon_codepoint_extras[] = {0xf0219, 0xf031b, 0xf0331, 0xf05c0, 0xf0721, 0xf0868};
const size_t ui_icon_codepoint_extras_count = sizeof ui_icon_codepoint_extras / sizeof ui_icon_codepoint_extras[0];

const UiCodepointRange ui_emoji_codepoint_ranges[] = {
    {0x2600, 0x2604}, {0x260e, 0x260e}, {0x2611, 0x2611}, {0x2614, 0x2615}, {0x2618, 0x2618}, {0x261d, 0x261d},
    {0x2620, 0x2620}, {0x2622, 0x2623}, {0x2626, 0x2626}, {0x262a, 0x262a}, {0x262e, 0x262f}, {0x2638, 0x263a},
    {0x2640, 0x2640}, {0x2642, 0x2642}, {0x2648, 0x2653}, {0x265f, 0x2660}, {0x2663, 0x2663}, {0x2665, 0x2666},
    {0x2668, 0x2668}, {0x267b, 0x267b}, {0x267e, 0x267f}, {0x2692, 0x2697}, {0x2699, 0x2699}, {0x269b, 0x269c},
    {0x26a0, 0x26a1}, {0x26a7, 0x26a7}, {0x26aa, 0x26ab}, {0x26b0, 0x26b1}, {0x26bd, 0x26be}, {0x26c4, 0x26c5},
    {0x26c8, 0x26c8}, {0x26ce, 0x26cf}, {0x26d1, 0x26d1}, {0x26d3, 0x26d4}, {0x26e9, 0x26ea}, {0x26f0, 0x26f5},
    {0x26f7, 0x26fa}, {0x26fd, 0x26fd}, {0x2702, 0x2702}, {0x2705, 0x2705}, {0x2708, 0x270d}, {0x270f, 0x270f},
    {0x2712, 0x2712}, {0x2714, 0x2714}, {0x2716, 0x2716}, {0x271d, 0x271d}, {0x2721, 0x2721}, {0x2728, 0x2728},
    {0x2733, 0x2734}, {0x2744, 0x2744}, {0x2747, 0x2747}, {0x274c, 0x274c}, {0x274e, 0x274e}, {0x2753, 0x2755},
    {0x2757, 0x2757}, {0x2763, 0x2764}, {0x2795, 0x2797}, {0x27a1, 0x27a1}, {0x27b0, 0x27b0}, {0x27bf, 0x27bf},
    {0x2b05, 0x2b07}, {0x2b1b, 0x2b1c}, {0x2b50, 0x2b50}, {0x2b55, 0x2b55}, {0x1f300, 0x1f321}, {0x1f324, 0x1f393},
    {0x1f396, 0x1f397}, {0x1f399, 0x1f39b}, {0x1f39e, 0x1f3f0}, {0x1f3f3, 0x1f3f5}, {0x1f3f7, 0x1f4fd},
    {0x1f4ff, 0x1f53d}, {0x1f549, 0x1f54e}, {0x1f550, 0x1f567}, {0x1f56f, 0x1f570}, {0x1f573, 0x1f57a},
    {0x1f587, 0x1f587}, {0x1f58a, 0x1f58d}, {0x1f590, 0x1f590}, {0x1f595, 0x1f596}, {0x1f5a4, 0x1f5a5},
    {0x1f5a8, 0x1f5a8}, {0x1f5b1, 0x1f5b2}, {0x1f5bc, 0x1f5bc}, {0x1f5c2, 0x1f5c4}, {0x1f5d1, 0x1f5d3},
    {0x1f5dc, 0x1f5de}, {0x1f5e1, 0x1f5e1}, {0x1f5e3, 0x1f5e3}, {0x1f5e8, 0x1f5e8}, {0x1f5ef, 0x1f5ef},
    {0x1f5f3, 0x1f5f3}, {0x1f5fa, 0x1f64f}, {0x1f680, 0x1f6c5}, {0x1f6cb, 0x1f6d2}, {0x1f6d5, 0x1f6d7},
    {0x1f6dc, 0x1f6e5}, {0x1f6e9, 0x1f6e9}, {0x1f6eb, 0x1f6ec}, {0x1f6f0, 0x1f6f0}, {0x1f6f3, 0x1f6fc},
    {0x1f90c, 0x1f93a}, {0x1f93c, 0x1f945}, {0x1f947, 0x1f9ff}, {0x1fa70, 0x1fa7c}, {0x1fa80, 0x1fa88},
    {0x1fa90, 0x1fabd}, {0x1fabf, 0x1fac5}, {0x1face, 0x1fadb}, {0x1fae0, 0x1fae8}, {0x1faf0, 0x1faf8},
};
const size_t ui_emoji_codepoint_ranges_count = sizeof ui_emoji_codepoint_ranges / sizeof ui_emoji_codepoint_ranges[0];

const UiCodepointRange ui_symbol_codepoint_ranges[] = {
    {0x2800, 0x28ff},  // Braille patterns (CLI spinner glyphs -- see g_terminal_font's comment)
    {0x23e9, 0x23ea}, {0x23ed, 0x23ef}, {0x23f1, 0x23fa},  // media control symbols
    {0x2600, 0x2609}, {0x260e, 0x2612}, {0x2614, 0x2623}, {0x2630, 0x2637}, {0x263c, 0x263c},
    {0x2654, 0x2668}, {0x267f, 0x268f}, {0x269e, 0x26a1}, {0x26aa, 0x26ac}, {0x26bd, 0x26cd},
    {0x26cf, 0x26e1},  // miscellaneous symbols
    {0x2700, 0x2704}, {0x2706, 0x2709}, {0x270b, 0x271c}, {0x2722, 0x2727}, {0x2729, 0x274b},
    {0x274d, 0x274d}, {0x274f, 0x2753}, {0x2756, 0x2775}, {0x2794, 0x2794}, {0x2798, 0x27af},
    {0x27b1, 0x27be},  // dingbats
};
const size_t ui_symbol_codepoint_ranges_count = sizeof ui_symbol_codepoint_ranges / sizeof ui_symbol_codepoint_ranges[0];

bool ui_is_icon_codepoint(int cp) {
    for (size_t i = 0; i < ui_icon_codepoint_ranges_count; i++) {
        if (cp >= ui_icon_codepoint_ranges[i].first && cp <= ui_icon_codepoint_ranges[i].second) return true;
    }
    for (size_t i = 0; i < ui_icon_codepoint_extras_count; i++) {
        if (ui_icon_codepoint_extras[i] == cp) return true;
    }
    return false;
}

static bool in_ranges(const UiCodepointRange *ranges, size_t count, int cp) {
    for (size_t i = 0; i < count; i++) {
        if (cp >= ranges[i].first && cp <= ranges[i].second) return true;
    }
    return false;
}

bool ui_is_emoji_codepoint(int cp) { return in_ranges(ui_emoji_codepoint_ranges, ui_emoji_codepoint_ranges_count, cp); }

bool ui_is_symbol_codepoint(int cp) {
    return in_ranges(ui_symbol_codepoint_ranges, ui_symbol_codepoint_ranges_count, cp);
}

static GfxColor to_color(ThemeColor c) {
    const GfxColor out = {c.r, c.g, c.b, c.a};
    return out;
}

// A group's color, or `fallback` when the theme has no such group.
static ThemeColor theme_get(const char *group, ThemeColor fallback) {
    ThemeColor v;
    return editor_theme_resolve(g_ui_editor, sv_from_cstr(group), &v) ? v : fallback;
}

static bool contains(StrView name, const char *s) { return sv_find(name, sv_from_cstr(s), 0) != SV_NPOS; }

static ThemeColor rgba(unsigned char r, unsigned char g, unsigned char b, unsigned char a) {
    const ThemeColor c = {r, g, b, a};
    return c;
}

GfxColor ui_resolve_hl_group(StrView name) {
    if (name.len == 0) return to_color(theme_get("Normal", rgba(211, 211, 211, 255)));
    ThemeColor c;
    if (editor_theme_resolve(g_ui_editor, name, &c)) return to_color(c);
    if (contains(name, "Error") || contains(name, "Delete") || contains(name, "Red"))
        return to_color(theme_get("Red", rgba(224, 108, 117, 255)));
    if (contains(name, "Warn") || contains(name, "Yellow")) return to_color(theme_get("Yellow", rgba(229, 192, 123, 255)));
    if (contains(name, "Add") || contains(name, "Green")) return to_color(theme_get("Green", rgba(152, 195, 121, 255)));
    if (contains(name, "Info") || contains(name, "Blue") || contains(name, "Hint"))
        return to_color(theme_get("Blue", rgba(97, 175, 239, 255)));
    if (contains(name, "Purple") || contains(name, "Magenta"))
        return to_color(theme_get("Purple", rgba(198, 120, 221, 255)));
    if (contains(name, "Cyan")) return to_color(theme_get("Cyan", rgba(86, 182, 194, 255)));
    // Routes to the theme's own Comment group, not the raw Border color it
    // used to read. Border is structural ("pane and panel edges"); most
    // palettes pin it within a handful of levels of the background, which as
    // *text* renders pixelated rather than merely dim -- the glyph
    // antialiasing ramp is only as wide as the text/background gap. The
    // Comment group is a fade from the foreground held above a contrast
    // floor, which is what dim text wants.
    if (contains(name, "Comment") || contains(name, "Gray") || contains(name, "Grey"))
        return to_color(theme_get("Comment", rgba(130, 130, 135, 255)));
    return to_color(theme_get("Normal", rgba(200, 200, 200, 255)));
}

// --- Codepoint tables --------------------------------------------------

// Greek letters (lower+upper) + a curated set of common LaTeX math
// operators/relations/arrows, *beyond* the ASCII 32..126 range
// ui_bake_math_font prepends -- see the old C++ ui_state.h's kMathCodepoints comment.
const int ui_math_codepoints[] = {
    0xab, 0xbb, 0x2013, 0x2014, 0x2018, 0x2019, 0x201c, 0x201d, 0x25a0, 0x25aa, 0x25b6, 0x25b8,
    0x25ba, 0x25c6, 0x25c7, 0x25cb, 0x25cf, 0x25e6, 0x2717, 0x276f,
    0xa3, 0xa7, 0xa8, 0xa9, 0xac, 0xb0, 0xb1, 0xb2, 0xb3, 0xb4, 0xb6, 0xb7,
    0xb9, 0xd7, 0xf7, 0x127, 0x2c7, 0x2d8, 0x2dc, 0x391, 0x393, 0x394, 0x398, 0x39b,
    0x39e, 0x3a0, 0x3a3, 0x3a5, 0x3a6, 0x3a8, 0x3a9, 0x3b1, 0x3b2, 0x3b3, 0x3b4, 0x3b5,
    0x3b6, 0x3b7, 0x3b8, 0x3b9, 0x3ba, 0x3bb, 0x3bc, 0x3bd, 0x3be, 0x3bf, 0x3c0, 0x3c1,
    0x3c2, 0x3c3, 0x3c4, 0x3c5, 0x3c6, 0x3c7, 0x3c8, 0x3c9, 0x3d6, 0x2016, 0x2020, 0x2021,
    0x2022, 0x2026, 0x2032, 0x2033, 0x2070, 0x2074, 0x2075, 0x2076, 0x2077, 0x2078, 0x2079, 0x207a,
    0x207c, 0x2080, 0x2081, 0x2082, 0x2083, 0x2084, 0x2085, 0x2086, 0x2087, 0x2088, 0x2089, 0x2102,
    0x210d, 0x2113, 0x2115, 0x2119, 0x211a, 0x211d, 0x2124, 0x2190, 0x2191, 0x2192, 0x2193, 0x2194,
    0x2195, 0x2196, 0x2197, 0x2198, 0x2199, 0x21a6, 0x21a9, 0x21aa, 0x21d0, 0x21d2, 0x21d4, 0x2200,
    0x2201, 0x2202, 0x2203, 0x2205, 0x2207, 0x2208, 0x2209, 0x220b, 0x220e, 0x220f, 0x2210, 0x2211, 0x2212,
    0x2213, 0x2218, 0x2219, 0x221a, 0x221e, 0x2223, 0x2224, 0x2225, 0x2227, 0x2228, 0x2229, 0x222a,
    0x222b, 0x2234, 0x2235, 0x223c, 0x2243, 0x2245, 0x2248, 0x224d, 0x2254, 0x2260, 0x2261, 0x2264,
    0x2265, 0x226a, 0x226b, 0x227a, 0x227b, 0x2282, 0x2283, 0x2286, 0x2287, 0x2288, 0x228e, 0x2291,
    0x2292, 0x2293, 0x2294, 0x2295, 0x2296, 0x2297, 0x2298, 0x2299, 0x22a2, 0x22a3, 0x22a4, 0x22a5,
    0x22c2, 0x22c3, 0x22c4, 0x22c6, 0x22ee, 0x22ef, 0x22f1, 0x2308, 0x2309, 0x230a, 0x230b, 0x2500,
    0x2502, 0x251c, 0x2524, 0x253c, 0x25a1, 0x25b3, 0x25b7, 0x25c1, 0x266d, 0x266f, 0x2713, 0x27e8,
    0x27e9, 0x27f5, 0x27f6, 0x27f7,
};
const size_t ui_math_codepoints_count = sizeof ui_math_codepoints / sizeof ui_math_codepoints[0];

// Check/cross marks, the warning sign and Powerline's separator/status
// glyphs: g_terminal_font extras outside its contiguous ranges.
const int ui_terminal_extra_codepoints[] = {
    0x2713, 0x2715, 0x2717, 0x26a0, 0x26a1,
    0xe0a0, 0xe0a1, 0xe0a2, 0xe0a3, 0xe0b0, 0xe0b1, 0xe0b2, 0xe0b3,
};
const size_t ui_terminal_extra_codepoints_count =
    sizeof ui_terminal_extra_codepoints / sizeof ui_terminal_extra_codepoints[0];

// The office pane's special-character palette (the old C++ ui_state.h's
// kOfficeSpecialChars comment).
const int ui_office_special_chars[] = {
    0x00A9, 0x00AE, 0x2122, 0x20AC, 0x00A3, 0x00A5, 0x00A7, 0x00B6,  // (c)(r)(tm) EUR GBP YEN section pilcrow
    0x00B0, 0x00B1, 0x00D7, 0x00F7, 0x2248, 0x2260, 0x2264, 0x2265,  // deg +- x div ~= != <= >=
    0x2026, 0x2013, 0x2014, 0x00BD, 0x00BC, 0x00BE, 0x2192, 0x2190,  // ... en-dash em-dash 1/2 1/4 3/4 -> <-
    0x2191, 0x2193, 0x03B1, 0x03B2, 0x03B3, 0x03B4, 0x03C0, 0x03A9,  // up down alpha beta gamma delta pi Omega
};
const size_t ui_office_special_chars_count = sizeof ui_office_special_chars / sizeof ui_office_special_chars[0];

// HTML UI glyphs baked into the office fonts but kept out of the palette.
const int ui_html_ui_glyphs[] = {
0x2039, 0x203A, 0x25BC, 0x25B2, 0x25BA, 0x2261, 0x00B7, 0x25CF,
                                 // NBSP (&#xa0; -- org tables pad empty cells with it; unbaked it
                                 // drew as "?") -- Liberation gives it a plain space advance.
                                 0x00A0
};
const size_t ui_html_ui_glyphs_count = sizeof ui_html_ui_glyphs / sizeof ui_html_ui_glyphs[0];

// --- Glyph decoding helpers ----------------------------------------------

// gfx_get_codepoint_next reads up to four bytes and stops at a NUL, which
// the std::string callers this replaced always had after the text. A view
// need not, so near its end the bytes are copied into a NUL-padded buffer.
static int codepoint_next(StrView s, size_t i, int *size) {
    if (s.len - i >= 4) return gfx_get_codepoint_next(s.ptr + i, size);
    char buf[5] = {0, 0, 0, 0, 0};
    memcpy(buf, s.ptr + i, s.len - i);
    return gfx_get_codepoint_next(buf, size);
}

// One codepoint's bytes as a C string, for the per-glyph draw calls.
static void glyph_cstr(StrView s, size_t i, int size, char out[8]) {
    size_t n = (size_t)size;
    if (n > 7) n = 7;
    if (n > s.len - i) n = s.len - i;
    memcpy(out, s.ptr + i, n);
    out[n] = '\0';
}

// A NUL-terminated copy of `s` for the whole-string draw/measure calls:
// on the stack when it fits, otherwise on the heap (release with
// cstr_done).
typedef struct CStrTmp {
    char small[256];
    char *heap;
    const char *p;
} CStrTmp;

static const char *cstr_of(CStrTmp *t, StrView s) {
    t->heap = NULL;
    char *dst = t->small;
    if (s.len >= sizeof t->small) dst = t->heap = (char *)malloc(s.len + 1);
    if (s.len) memcpy(dst, s.ptr, s.len);
    dst[s.len] = '\0';
    t->p = dst;
    return dst;
}

static void cstr_done(CStrTmp *t) { free(t->heap); }

// --- Font sizes and baking -------------------------------------------------

int ui_icon_font_base_size(void) {
    const int a = (int)(g_font_size * 2);
    return UI_MAX_ICON_FONT_BAKE_PX < a ? UI_MAX_ICON_FONT_BAKE_PX : a;
}

static void push_ranges(UiCodepointArray *out, const UiCodepointRange *ranges, size_t count) {
    int total = 0;
    for (size_t r = 0; r < count; r++) total += ranges[r].second - ranges[r].first + 1;
    array_reserve(out, out->len + (size_t)total);
    for (size_t r = 0; r < count; r++) {
        for (int c = ranges[r].first; c <= ranges[r].second; c++) array_push(out, c);
    }
}

void ui_build_icon_codepoints(UiCodepointArray *out) {
    push_ranges(out, ui_icon_codepoint_ranges, ui_icon_codepoint_ranges_count);
    for (size_t i = 0; i < ui_icon_codepoint_extras_count; i++) array_push(out, ui_icon_codepoint_extras[i]);
}

void ui_build_emoji_codepoints(UiCodepointArray *out) {
    push_ranges(out, ui_emoji_codepoint_ranges, ui_emoji_codepoint_ranges_count);
}

#if !defined(__EMSCRIPTEN__)
// Baking g_icon_font's atlas (~3,500 glyphs) is the largest single chunk
// of startup: LoadFontData/GenImageFontAtlas are pure CPU work, so it runs
// on a background thread that overlaps InitWindow; only the GPU upload
// (LoadTextureFromImage) stays on the main thread. See the old C++ ui_state.h's
// FontBakeResult comment for the full story.
typedef struct UiFontBakeResult {
    GfxGlyphInfo *glyphs;
    GfxRectangle *recs;
    GfxImage atlas;
    int glyph_count;
    int base_size;  // the exact LoadFontData/GenImageFontAtlas fontSize this was baked for
} UiFontBakeResult;

// One thread bakes both atlases (icon then emoji) into these two slots;
// ui_apply_font_size joins once and consumes each at its font's reload.
static Thread font_bake_thread;
static UiFontBakeResult icon_font_bake_result;
static UiFontBakeResult emoji_font_bake_result;
// Completion flag, so the zoom settle path can poll without blocking; the
// sequentially consistent store/load publishes the slots' plain fields.
static AtomicInt font_bake_done;
static int font_bake_base_size;

typedef struct UiCropRange {
    GfxGlyphInfo *glyphs;
    const GfxRectangle *recs;
    GfxImage atlas;
    int from, to;
} UiCropRange;

static void crop_glyph_range(void *ctx) {
    const UiCropRange *r = (const UiCropRange *)ctx;
    for (int i = r->from; i < r->to; i++) {
        gfx_unload_image(r->glyphs[i].image);
        r->glyphs[i].image = gfx_image_from_image(r->atlas, r->recs[i]);
    }
}

// Each glyph's crop is independent: spread them over a few threads.
enum { kMaxCropWorkers = 4, kMinGlyphsPerCropWorker = 256 };
static void crop_glyphs_parallel(GfxGlyphInfo *glyphs, const GfxRectangle *recs, GfxImage atlas, int count) {
    int workers = thread_hardware_concurrency();
    if (workers > kMaxCropWorkers) workers = kMaxCropWorkers;
    if (workers > count / kMinGlyphsPerCropWorker) workers = count / kMinGlyphsPerCropWorker;
    if (workers < 1) workers = 1;
    UiCropRange ranges[kMaxCropWorkers];
    Thread threads[kMaxCropWorkers];
    bool started[kMaxCropWorkers] = {false};
    for (int w = 0; w < workers; w++)
        ranges[w] = (UiCropRange){glyphs, recs, atlas, (int)((long long)count * w / workers),
                                  (int)((long long)count * (w + 1) / workers)};
    for (int w = 1; w < workers; w++) started[w] = thread_start(&threads[w], crop_glyph_range, &ranges[w]);
    crop_glyph_range(&ranges[0]);
    for (int w = 1; w < workers; w++) {
        if (started[w]) thread_join(&threads[w]);
        else crop_glyph_range(&ranges[w]);
    }
}

static void bake_font(const unsigned char *ttf, int ttf_len, UiCodepointArray *codepoints, int base_size,
                      UiFontBakeResult *out) {
    GfxGlyphInfo *glyphs = gfx_load_font_data(ttf, ttf_len, base_size, codepoints->items, (int)codepoints->len);
    GfxRectangle *recs = NULL;
    const GfxImage atlas = gfx_gen_image_font_atlas(glyphs, &recs, (int)codepoints->len, base_size,
                                                    UI_FONT_TTF_DEFAULT_CHARS_PADDING);
    // LoadFontFromMemory's own post-atlas step: each glyph image becomes
    // an alpha crop of the atlas (parity with the synchronous path). Done
    // here, over threads, rather than at consume time: it is CPU work the
    // first frame would otherwise wait for.
    if (glyphs != NULL) crop_glyphs_parallel(glyphs, recs, atlas, (int)codepoints->len);
    out->glyphs = glyphs;
    out->recs = recs;
    out->atlas = atlas;
    out->glyph_count = (int)codepoints->len;
    out->base_size = base_size;
}

static void emoji_bake_main(void *ctx) {
    UiCodepointArray cps = ARRAY_INIT;
    ui_build_emoji_codepoints(&cps);
    bake_font(kEmojiFontBytes.data, (int)kEmojiFontBytes.size, &cps, *(const int *)ctx, &emoji_font_bake_result);
    array_free(&cps);
}

// The icon and emoji atlases bake side by side (the first frame waits for
// both); each spreads its glyphs over threads of its own (gfx_load_font_data).
static void font_bake_main(void *ctx) {
    (void)ctx;
    const int base_size = font_bake_base_size;
    Thread emoji;
    const bool emoji_started = thread_start(&emoji, emoji_bake_main, (void *)&base_size);
    UiCodepointArray cps = ARRAY_INIT;
    ui_build_icon_codepoints(&cps);
    bake_font(kIconFontBytes.data, (int)kIconFontBytes.size, &cps, base_size, &icon_font_bake_result);
    array_free(&cps);
    if (emoji_started) thread_join(&emoji);
    else emoji_bake_main((void *)&base_size);
    atomic_int_store(&font_bake_done, 1);
    // Next, the document faces (once): after these two, which the first
    // frame waits for, so they do not compete for the cores.
    ui_start_document_font_bakes_async();
}

void ui_start_font_bakes_async(int base_size) {
    atomic_int_store(&font_bake_done, 0);
    font_bake_base_size = base_size;
    thread_start(&font_bake_thread, font_bake_main, NULL);
}

static void free_bake(UiFontBakeResult *r) {
    gfx_unload_font_data(r->glyphs, r->glyph_count);
    gfx_free_glyph_rects(r->recs);
    gfx_unload_image(r->atlas);
    memset(r, 0, sizeof *r);
}

// Uploads one background bake into `font` when it matches base_size,
// discards it otherwise; the slot is cleared either way. True if `font`
// was populated (else the caller loads synchronously).
static bool consume_font_bake(UiFontBakeResult *result, GfxFont *font, int base_size) {
    if (result->glyphs == NULL) return false;
    if (result->base_size != base_size) {
        free_bake(result);
        return false;
    }
    font->baseSize = base_size;
    font->glyphCount = result->glyph_count;
    font->glyphPadding = UI_FONT_TTF_DEFAULT_CHARS_PADDING;
    font->glyphs = result->glyphs;
    font->recs = result->recs;
    font->texture = gfx_load_texture_from_image(result->atlas);
    gfx_unload_image(result->atlas);
    memset(result, 0, sizeof *result);
    return true;
}
#endif

// --- Codepoint routing ------------------------------------------------------

// g_math_font's on-demand extras: the order they were asked for (the bake
// list) and the same set for lookup (IntMap with no values).
static UiCodepointArray math_extra_codepoints;
static IntMap math_extra_set;
static bool math_extra_set_ready;

bool ui_is_math_codepoint(int cp) {
    if (cp < 0x80) return false;  // ASCII always renders from the caller's own font tier
    for (size_t i = 0; i < ui_math_codepoints_count; i++) {
        if (ui_math_codepoints[i] == cp) return true;
    }
    return math_extra_set_ready && intmap_has(&math_extra_set, (uint64_t)(int64_t)cp);
}

void ui_add_math_extra_codepoint(int cp) {
    if (!math_extra_set_ready) {
        intmap_init(&math_extra_set, 0);
        math_extra_set_ready = true;
    }
    bool added = false;
    intmap_put(&math_extra_set, (uint64_t)(int64_t)cp, &added);
    if (added) array_push(&math_extra_codepoints, cp);
}

const int *ui_math_extra_codepoints(size_t *count) {
    *count = math_extra_codepoints.len;
    return math_extra_codepoints.items;
}

void ui_request_text_glyph(int cp) {
    static IntMap asked;
    static bool asked_ready;
    static TtFontInfo face;
    static bool face_tried, face_ok;
    if (!asked_ready) {
        intmap_init(&asked, 0);
        asked_ready = true;
    }
    // A cap, so a file of CJK text (which this face lacks anyway) cannot
    // grow the set without bound.
    if (cp < 0x80 || intmap_len(&asked) >= 4096) return;
    bool added = false;
    intmap_put(&asked, (uint64_t)(int64_t)cp, &added);
    if (!added) return;
    if (ui_is_icon_codepoint(cp) || ui_is_symbol_codepoint(cp) || ui_is_math_codepoint(cp)) return;
    if (!face_tried) {
        face_tried = true;
        face_ok = tt_init_font(&face, kJetBrainsMonoRegularBytes.data, (int)kJetBrainsMonoRegularBytes.size, 0);
    }
    if (!face_ok || tt_find_glyph_index(&face, cp) == 0) return;
    ui_add_math_extra_codepoint(cp);
    g_math_rebake_pending = true;
}

const GfxFont *ui_buffer_glyph_font(int cp) {
    if (ui_is_icon_codepoint(cp)) return &g_icon_font;
    if (ui_is_symbol_codepoint(cp)) return &g_symbol_font;
    if (ui_is_math_codepoint(cp)) return &g_math_font;
    return &g_font;
}

// The UI-text font ladder: icon, symbol, emoji, math tier, else g_font.
static const GfxFont *ui_text_font(int cp) {
    return ui_is_icon_codepoint(cp)     ? &g_icon_font
           : ui_is_symbol_codepoint(cp) ? &g_symbol_font
           : ui_is_emoji_codepoint(cp)  ? &g_emoji_font
           : ui_is_math_codepoint(cp)   ? &g_math_font
                                        : &g_font;
}

// --- Font loading -------------------------------------------------------------

static void cache_glyph_indices(void) {
    for (int c = 32; c <= 126; c++) g_glyph_index[c - 32] = gfx_get_glyph_index(g_font, c);
}

void ui_bake_math_font(void) {
    if (g_math_font.texture.id != 0) gfx_unload_font(g_math_font);
    static UiCodepointArray math_codepoints;
    array_clear(&math_codepoints);
    for (int c = 32; c <= 126; c++) array_push(&math_codepoints, c);
    for (size_t i = 0; i < ui_math_codepoints_count; i++) array_push(&math_codepoints, ui_math_codepoints[i]);
    for (size_t i = 0; i < math_extra_codepoints.len; i++) array_push(&math_codepoints, math_extra_codepoints.items[i]);
    g_math_font = gfx_load_font_from_memory(".ttf", kJetBrainsMonoRegularBytes.data, (int)kJetBrainsMonoRegularBytes.size,
                                            (int)(g_font_size * 2), math_codepoints.items, (int)math_codepoints.len);
    gfx_set_texture_filter(g_math_font.texture, GFX_TEXTURE_FILTER_BILINEAR);
}

static float clamp_font_size(float size) {
    // std::max(kMinFontSize, std::min(size, kMaxFontSize)), operand order kept.
    const float hi = UI_MAX_FONT_SIZE < size ? UI_MAX_FONT_SIZE : size;
    return UI_MIN_FONT_SIZE < hi ? hi : UI_MIN_FONT_SIZE;
}

void ui_apply_font_size(float size) {
    g_font_size = clamp_font_size(size);
    if (g_font.texture.id != 0) gfx_unload_font(g_font);
    g_font = gfx_load_font_from_memory(".ttf", kJetBrainsMonoRegularBytes.data, (int)kJetBrainsMonoRegularBytes.size,
                                       (int)(g_font_size * 2), NULL, 0);
    gfx_set_texture_filter(g_font.texture, GFX_TEXTURE_FILTER_BILINEAR);
    g_char_width = gfx_measure_text_ex(g_font, "M", g_font_size, 0).x;
    cache_glyph_indices();

    if (g_icon_font.texture.id != 0) gfx_unload_font(g_icon_font);
    // gfx_unload_font takes the font by value and cannot clear the global:
    // without this reset a later reload would see the stale texture id,
    // skip the synchronous load below and keep freed memory (a real
    // use-after-free on the next icon drawn).
    memset(&g_icon_font, 0, sizeof g_icon_font);
    const int icon_base_size = ui_icon_font_base_size();
#if !defined(__EMSCRIPTEN__)
    // Consume the background bake if there is one; the join is a no-op
    // once it has finished (the usual case at startup). Every later call
    // (zoom) finds the thread joined and the slots empty.
    thread_join(&font_bake_thread);
    consume_font_bake(&icon_font_bake_result, &g_icon_font, icon_base_size);
    if (g_icon_font.texture.id == 0) {
#endif
        UiCodepointArray icon_codepoints = ARRAY_INIT;
        ui_build_icon_codepoints(&icon_codepoints);
        g_icon_font = gfx_load_font_from_memory(".ttf", kIconFontBytes.data, (int)kIconFontBytes.size, icon_base_size,
                                                icon_codepoints.items, (int)icon_codepoints.len);
        array_free(&icon_codepoints);
#if !defined(__EMSCRIPTEN__)
    }
#endif
    gfx_set_texture_filter(g_icon_font.texture, GFX_TEXTURE_FILTER_BILINEAR);

    ui_bake_math_font();

    if (g_terminal_font.texture.id != 0) gfx_unload_font(g_terminal_font);
    // ASCII first (DrawTerminalGrid's common case finds it in the first 95
    // entries of GetGlyphIndex's linear scan), then whole Unicode blocks,
    // then the sparse extras -- see g_terminal_font's comment.
    static const UiCodepointRange terminal_ranges[] = {
        {0x00a0, 0x017f},  // Latin-1 Supplement + Latin Extended-A (accents, middle dot, ...)
        {0x2500, 0x257f},  // box drawing
        {0x2580, 0x259f},  // block elements
        {0x25a0, 0x25ff},  // geometric shapes
        {0x2010, 0x203a},  // general punctuation (dashes, quotes, bullet, ellipsis, right-angle prompt mark)
        {0x2190, 0x21ff},  // arrows
        {0x0370, 0x03ff},  // Greek (starship's haskell λ et al. -- in the font, was just unbaked)
    };
    const size_t terminal_range_count = sizeof terminal_ranges / sizeof terminal_ranges[0];
    static UiCodepointArray terminal_codepoints;
    array_clear(&terminal_codepoints);
    for (int c = 32; c <= 126; c++) array_push(&terminal_codepoints, c);
    push_ranges(&terminal_codepoints, terminal_ranges, terminal_range_count);
    for (size_t i = 0; i < ui_terminal_extra_codepoints_count; i++)
        array_push(&terminal_codepoints, ui_terminal_extra_codepoints[i]);
    g_terminal_font = gfx_load_font_from_memory(".ttf", kJetBrainsMonoRegularBytes.data, (int)kJetBrainsMonoRegularBytes.size,
                                                (int)(g_font_size * 2), terminal_codepoints.items,
                                                (int)terminal_codepoints.len);
    gfx_set_texture_filter(g_terminal_font.texture, GFX_TEXTURE_FILTER_BILINEAR);

    if (g_symbol_font.texture.id != 0) gfx_unload_font(g_symbol_font);
    static UiCodepointArray symbol_codepoints;
    array_clear(&symbol_codepoints);
    push_ranges(&symbol_codepoints, ui_symbol_codepoint_ranges, ui_symbol_codepoint_ranges_count);
    g_symbol_font = gfx_load_font_from_memory(".ttf", kSymbolFontBytes.data, (int)kSymbolFontBytes.size, (int)(g_font_size * 2),
                                              symbol_codepoints.items, (int)symbol_codepoints.len);
    gfx_set_texture_filter(g_symbol_font.texture, GFX_TEXTURE_FILTER_BILINEAR);

    if (g_emoji_font.texture.id != 0) gfx_unload_font(g_emoji_font);
    // Same by-value reset as g_icon_font above.
    memset(&g_emoji_font, 0, sizeof g_emoji_font);
#if !defined(__EMSCRIPTEN__)
    consume_font_bake(&emoji_font_bake_result, &g_emoji_font, icon_base_size);
    if (g_emoji_font.texture.id == 0) {
#endif
        UiCodepointArray emoji_codepoints = ARRAY_INIT;
        ui_build_emoji_codepoints(&emoji_codepoints);
        g_emoji_font = gfx_load_font_from_memory(".ttf", kEmojiFontBytes.data, (int)kEmojiFontBytes.size, icon_base_size,
                                                 emoji_codepoints.items, (int)emoji_codepoints.len);
        array_free(&emoji_codepoints);
#if !defined(__EMSCRIPTEN__)
    }
#endif
    gfx_set_texture_filter(g_emoji_font.texture, GFX_TEXTURE_FILTER_BILINEAR);
}

static int cmp_int(const void *a, const void *b) {
    const int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

// ASCII, U+2022 BULLET, the special-character palette, the HTML UI
// glyphs, Latin-1, Greek, curly quotes and common maths symbols: what
// documents and decks are written in. Sorted and deduplicated.
static void office_codepoints(UiCodepointArray *out) {
    UiCodepointArray list = ARRAY_INIT;
    for (int c = 32; c <= 126; c++) array_push(&list, c);
    array_push(&list, 0x2022);
    for (size_t i = 0; i < ui_office_special_chars_count; i++) array_push(&list, ui_office_special_chars[i]);
    for (size_t i = 0; i < ui_html_ui_glyphs_count; i++) array_push(&list, ui_html_ui_glyphs[i]);
    for (int c = 0xA0; c <= 0xFF; c++) array_push(&list, c);
    // 0x3A2 is a reserved (unassigned) slot in the Greek block -- skip it.
    for (int c = UI_GREEK_FIRST; c <= UI_GREEK_LAST; c++)
        if (c != 0x3A2) array_push(&list, c);
    // (Each one Liberation has: a codepoint it lacks would claim an empty
    // glyph and stop a fallback face from drawing it.)
    static const int extra[] = {0x2018, 0x2019, 0x201C, 0x201D, 0x25E6, 0x2212, 0x221A, 0x221E, 0x2211, 0x2032, 0x00B7};
    for (size_t i = 0; i < sizeof extra / sizeof extra[0]; i++) array_push(&list, extra[i]);
    qsort(list.items, list.len, sizeof list.items[0], cmp_int);
    size_t n = 0;
    for (size_t i = 0; i < list.len; i++) {
        if (n == 0 || list.items[n - 1] != list.items[i]) list.items[n++] = list.items[i];
    }
    list.len = n;
    *out = list;
}

// The document faces (office and maths): rasterized on a background thread
// from startup, so the first frame does not wait for them; the GPU upload
// stays on the main thread (doc_font below).
enum { kOfficeFontBasePt = 48, kMathFontBasePt = 64, kDocFaceCount = 15 };

static const EmbeddedFont *doc_face_bytes(int face) {
    static const EmbeddedFont *const faces[kDocFaceCount] = {
        &kLiberationSansRegularBytes,  &kLiberationSansBoldBytes,       &kLiberationSansItalicBytes,
        &kLiberationSansBoldItalicBytes, &kLiberationSerifRegularBytes, &kLiberationSerifBoldBytes,
        &kLiberationSerifItalicBytes,  &kLiberationSerifBoldItalicBytes, &kLiberationMonoRegularBytes,
        &kLiberationMonoBoldBytes,     &kLiberationMonoItalicBytes,     &kLiberationMonoBoldItalicBytes,
        // the maths faces
        &kLiberationSerifRegularBytes, &kLiberationSerifItalicBytes,    &kLiberationSerifBoldBytes,
    };
    return faces[face];
}

static void math_codepoints(UiCodepointArray *out) {
    static const int serif_extra[] = {UI_MATH_SERIF_CODEPOINTS};
    for (int c = 32; c <= 126; c++) array_push(out, c);
    for (size_t i = 0; i < sizeof serif_extra / sizeof serif_extra[0]; i++) array_push(out, serif_extra[i]);
}

typedef struct UiDocFontBake {
    GfxGlyphInfo *glyphs;
    GfxRectangle *recs;
    GfxImage atlas;
} UiDocFontBake;

static UiCodepointArray office_cps, math_cps;
static UiDocFontBake doc_bakes[kDocFaceCount];
#if !defined(__EMSCRIPTEN__)
static Thread doc_bake_thread;

static void doc_bake_main(void *ctx) {
    (void)ctx;
    for (int face = 0; face < kDocFaceCount; face++) {
        const bool math = face >= 12;
        const UiCodepointArray *cps = math ? &math_cps : &office_cps;
        const int pt = math ? kMathFontBasePt : kOfficeFontBasePt * 2;
        const EmbeddedFont *f = doc_face_bytes(face);
        UiDocFontBake *b = &doc_bakes[face];
        b->glyphs = gfx_load_font_data(f->data, (int)f->size, pt, cps->items, (int)cps->len);
        if (b->glyphs != NULL) b->atlas = gfx_gen_image_font_atlas(b->glyphs, &b->recs, (int)cps->len, pt, 2);
    }
}
#endif

void ui_start_document_font_bakes_async(void) {
    static bool started;  // once per process: the faces never change size
    if (started) return;
    started = true;
    office_codepoints(&office_cps);
    math_codepoints(&math_cps);
#if !defined(__EMSCRIPTEN__)
    thread_start(&doc_bake_thread, doc_bake_main, NULL);
#endif
}

// gfx_load_font_from_memory for document face `face`, from its background
// bake when there is one (the same font that call would build).
static GfxFont doc_font(int face) {
    const bool math = face >= 12;
    const UiCodepointArray *cps = math ? &math_cps : &office_cps;
    const int pt = math ? kMathFontBasePt : kOfficeFontBasePt * 2;
    UiDocFontBake *b = &doc_bakes[face];
    if (b->glyphs == NULL) {
        const EmbeddedFont *f = doc_face_bytes(face);
        return gfx_load_font_from_memory(".ttf", f->data, (int)f->size, pt, cps->items, (int)cps->len);
    }
    GfxFont font;
    memset(&font, 0, sizeof font);
    font.baseSize = pt;
    font.glyphCount = (int)cps->len;
    font.glyphPadding = 2;
    font.texture = gfx_load_texture_from_image(b->atlas);
    font.recs = b->recs;
    font.glyphs = b->glyphs;
    free(b->atlas.data);
    memset(b, 0, sizeof *b);
    return font;
}

static void join_document_font_bakes(void) {
    ui_start_document_font_bakes_async();  // a no-op unless nothing started it
#if !defined(__EMSCRIPTEN__)
    thread_join(&doc_bake_thread);
#endif
}

void ui_load_office_fonts(void) {
    join_document_font_bakes();
    g_office_font_regular = doc_font(0);
    g_office_font_bold = doc_font(1);
    g_office_font_italic = doc_font(2);
    g_office_font_bolditalic = doc_font(3);
    g_office_font_serif_regular = doc_font(4);
    g_office_font_serif_bold = doc_font(5);
    g_office_font_serif_italic = doc_font(6);
    g_office_font_serif_bolditalic = doc_font(7);
    g_office_font_mono_regular = doc_font(8);
    g_office_font_mono_bold = doc_font(9);
    g_office_font_mono_italic = doc_font(10);
    g_office_font_mono_bolditalic = doc_font(11);
    const GfxFont *const all[] = {&g_office_font_regular,       &g_office_font_bold,
                                  &g_office_font_italic,        &g_office_font_bolditalic,
                                  &g_office_font_serif_regular, &g_office_font_serif_bold,
                                  &g_office_font_serif_italic,  &g_office_font_serif_bolditalic,
                                  &g_office_font_mono_regular,  &g_office_font_mono_bold,
                                  &g_office_font_mono_italic,   &g_office_font_mono_bolditalic};
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++)
        gfx_set_texture_filter(all[i]->texture, GFX_TEXTURE_FILTER_BILINEAR);
}

void ui_load_math_fonts(void) {
    join_document_font_bakes();
    g_math_serif_font = doc_font(12);
    g_math_serif_italic_font = doc_font(13);
    g_math_serif_bold_font = doc_font(14);
    const GfxFont *const faces[] = {&g_math_serif_font, &g_math_serif_italic_font, &g_math_serif_bold_font};
    for (size_t i = 0; i < 3; i++) gfx_set_texture_filter(faces[i]->texture, GFX_TEXTURE_FILTER_BILINEAR);
}

void ui_preview_font_size(float size) {
    g_font_size = clamp_font_size(size);
    // Stale-atlas measurement is proportionally exact, so layout tracks the
    // preview size; the settle re-bake re-measures.
    g_char_width = gfx_measure_text_ex(g_font, "M", g_font_size, 0).x;
    g_font_settle_deadline = gfx_get_time() + UI_FONT_REBAKE_SETTLE_SECONDS;
    // Re-zoomed while a settle bake was in flight: back to waiting.
    g_font_settle_bake_started = false;
}

void ui_poll_font_rebake(void) {
    if (g_font_settle_deadline == 0.0) return;
#if defined(__EMSCRIPTEN__)
    // No threads in the wasm build: one synchronous re-bake at settle.
    if (gfx_get_time() < g_font_settle_deadline) return;
    g_font_settle_deadline = 0.0;
    ui_apply_font_size(g_font_size);
    ui_recompute_menu_label_layout();
#else
    if (!g_font_settle_bake_started) {
        if (gfx_get_time() < g_font_settle_deadline) return;
        if (font_bake_thread.started) {
            // Orphaned bakes from an interrupted settle are stale-sized:
            // free whatever both slots hold.
            thread_join(&font_bake_thread);
            UiFontBakeResult *const slots[] = {&icon_font_bake_result, &emoji_font_bake_result};
            for (size_t i = 0; i < 2; i++) {
                if (slots[i]->glyphs == NULL) continue;
                free_bake(slots[i]);
            }
        }
        ui_start_font_bakes_async(ui_icon_font_base_size());
        g_font_settle_bake_started = true;
        return;
    }
    if (!atomic_int_load(&font_bake_done)) return;
    g_font_settle_deadline = 0.0;
    g_font_settle_bake_started = false;
    // Joins the finished bake, consumes its icon/emoji results, and
    // re-bakes the cheaper text fonts.
    ui_apply_font_size(g_font_size);
    ui_recompute_menu_label_layout();
#endif
}

void ui_handle_font_size_shortcuts(void) {
    ui_poll_font_rebake();
    const bool ctrl = gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL);
    const bool shift = gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT);
    if (!ctrl || !shift) return;
    if (gfx_is_key_pressed(GFX_KEY_EQUAL) || gfx_is_key_pressed_repeat(GFX_KEY_EQUAL)) {
        ui_preview_font_size(g_font_size + UI_FONT_SIZE_STEP);
        ui_recompute_menu_label_layout();
    } else if (gfx_is_key_pressed(GFX_KEY_MINUS) || gfx_is_key_pressed_repeat(GFX_KEY_MINUS)) {
        ui_preview_font_size(g_font_size - UI_FONT_SIZE_STEP);
        ui_recompute_menu_label_layout();
    }
}

// --- Line metrics ---------------------------------------------------------------

int ui_line_height(void) { return (int)g_font_size + 6; }
int ui_menu_bar_height(void) { return (int)g_font_size + 12; }
int ui_menu_item_height(void) { return (int)g_font_size + 8; }
float ui_menu_font_size(void) {
    // std::max(kMinFontSize, g_font_size - 2)
    const float b = g_font_size - 2;
    return UI_MIN_FONT_SIZE < b ? b : UI_MIN_FONT_SIZE;
}
int ui_tab_bar_height(void) { return (int)ui_menu_font_size() + 10; }
int ui_pane_header_height(void) { return (int)ui_menu_font_size() + 8; }

// --- Drawing ----------------------------------------------------------------------

float ui_draw_text(StrView text, GfxVector2 pos, float font_size, GfxColor tint, bool measure_only) {
    float x = pos.x;
    for (size_t i = 0; i < text.len;) {
        int cp_size = 0;
        const int cp = codepoint_next(text, i, &cp_size);
        char glyph[8];
        glyph_cstr(text, i, cp_size, glyph);
        i += (size_t)cp_size;
        // Math tier: g_font's bake is ASCII-only, so a Greek letter or math
        // operator in UI text needs it; ASCII never routes there.
        const GfxFont *f = ui_text_font(cp);
        if (cp >= 0x80 && f == &g_font) ui_request_text_glyph(cp);
        if (!measure_only) {
            const GfxVector2 at = {x, pos.y};
            gfx_draw_text_ex(*f, glyph, at, font_size, 0, tint);
        }
        x += gfx_measure_text_ex(*f, glyph, font_size, 0).x;
    }
    return x - pos.x;
}

float ui_measure_text(StrView text, float font_size) {
    const GfxVector2 origin = {0, 0};
    const GfxColor blank = GFX_BLANK_INIT;
    return ui_draw_text(text, origin, font_size, blank, true);
}

float ui_draw_text_spans(StrView text, GfxVector2 pos, float font_size, GfxColor tint, const PickerHlSpan *spans,
                         size_t span_count) {
    if (span_count == 0) return ui_draw_text(text, pos, font_size, tint, false);
    GfxColor small[256];
    GfxColor *colors = text.len <= 256 ? small : (GfxColor *)malloc(text.len * sizeof *colors);
    for (size_t i = 0; i < text.len; i++) colors[i] = tint;
    const int len = (int)text.len;
    for (size_t k = 0; k < span_count; k++) {
        const PickerHlSpan *sp = &spans[k];
        const GfxColor c = ui_resolve_hl_group(str_view(&sp->hl_group));
        const int cs = 0 < sp->col_start ? sp->col_start : 0;
        const int ce = sp->col_end < len ? sp->col_end : len;
        for (int i = cs; i < ce; i++) colors[(size_t)i] = c;
    }
    float x = pos.x;
    for (size_t i = 0; i < text.len;) {
        int cp_size = 0;
        const int cp = codepoint_next(text, i, &cp_size);
        char glyph[8];
        glyph_cstr(text, i, cp_size, glyph);
        const GfxColor color = colors[i];
        i += (size_t)cp_size;
        // Same font ladder as ui_draw_text, math tier included.
        const GfxFont *f = ui_text_font(cp);
        const GfxVector2 at = {x, pos.y};
        gfx_draw_text_ex(*f, glyph, at, font_size, 0, color);
        x += gfx_measure_text_ex(*f, glyph, font_size, 0).x;
    }
    if (colors != small) free(colors);
    return x - pos.x;
}

void ui_draw_line_fast(StrView line, float x, float y, float font_size, GfxColor tint, float char_w) {
    // Decodes by codepoint, so a multi-byte character advances one column
    // and draws as one glyph.
    const float scale = font_size / (float)g_font.baseSize;
    const float pad = (float)g_font.glyphPadding;
    // char_w <= 0: the editor's own column grid (every caller but the
    // scaled org-headline renderer).
    if (char_w <= 0.0f) char_w = g_char_width;
    int col = 0;
    for (size_t i = 0; i < line.len;) {
        int codepoint_size = 0;
        const int codepoint = codepoint_next(line, i, &codepoint_size);
        const size_t start = i;
        i += (size_t)codepoint_size;
        const float cx = x + (float)col * char_w;
        col++;
        if (codepoint == ' ' || codepoint == '\t') continue;
        if (codepoint < 32 || codepoint > 126) {
            // Icon/symbol/math codepoints are not in g_font's atlas (which
            // would draw '?'): route them like ui_draw_text.
            if (ui_is_icon_codepoint(codepoint) || ui_is_symbol_codepoint(codepoint) || ui_is_math_codepoint(codepoint)) {
                const GfxFont *f = ui_is_icon_codepoint(codepoint)     ? &g_icon_font
                                   : ui_is_symbol_codepoint(codepoint) ? &g_symbol_font
                                                                       : &g_math_font;
                char glyph[8];
                glyph_cstr(line, start, codepoint_size, glyph);
                const GfxVector2 at = {cx, y};
                gfx_draw_text_ex(*f, glyph, at, font_size, 0, tint);
            } else {
                ui_request_text_glyph(codepoint);
                const GfxVector2 at = {cx, y};
                gfx_draw_text_codepoint(g_font, codepoint, at, font_size, tint);
            }
            continue;
        }
        const int index = g_glyph_index[codepoint - 32];
        const GfxRectangle dst = {cx + (float)g_font.glyphs[index].offsetX * scale - pad * scale,
                                  y + (float)g_font.glyphs[index].offsetY * scale - pad * scale,
                                  (g_font.recs[index].width + 2.0f * pad) * scale,
                                  (g_font.recs[index].height + 2.0f * pad) * scale};
        const GfxRectangle src = {g_font.recs[index].x - pad, g_font.recs[index].y - pad,
                                  g_font.recs[index].width + 2.0f * pad, g_font.recs[index].height + 2.0f * pad};
        const GfxVector2 origin = {0, 0};
        gfx_draw_texture_pro(g_font.texture, src, dst, origin, 0.0f, tint);
    }
}

GfxVector2 ui_wrap_pos(int col, int wrap_cols, float text_x, float base_ly, int line_height) {
    if (wrap_cols <= 0 || col < wrap_cols) {
        const GfxVector2 p = {text_x + (float)col * g_char_width, base_ly};
        return p;
    }
    const int sub = col / wrap_cols;
    const GfxVector2 p = {text_x + (float)(col - sub * wrap_cols) * g_char_width, base_ly + (float)(sub * line_height)};
    return p;
}

void ui_draw_grid_text(StrView text, float x, float y, GfxColor color, bool bold) {
    float dx = x;
    for (size_t i = 0; i < text.len;) {
        int cp_size = 0;
        const int cp = codepoint_next(text, i, &cp_size);
        char glyph[8];
        glyph_cstr(text, i, cp_size, glyph);
        i += (size_t)cp_size;
        if (cp != ' ' && cp != '\t') {
            const GfxFont *f = ui_is_icon_codepoint(cp)     ? &g_icon_font
                               : ui_is_symbol_codepoint(cp) ? &g_symbol_font
                               : ui_is_math_codepoint(cp)   ? &g_math_font
                                                            : &g_font;
            const GfxVector2 at = {dx, y};
            gfx_draw_text_ex(*f, glyph, at, g_font_size, 0, color);
            if (bold) {
                const GfxVector2 at1 = {dx + 1, y};
                gfx_draw_text_ex(*f, glyph, at1, g_font_size, 0, color);
            }
        }
        dx += g_char_width;
    }
}

const GfxFont *ui_styled_run_font(StrView family, bool bold, bool italic) {
    if (sv_eq_cstr(family, "serif"))
        return bold && italic ? &g_office_font_serif_bolditalic
               : bold         ? &g_office_font_serif_bold
               : italic       ? &g_office_font_serif_italic
                              : &g_office_font_serif_regular;
    if (sv_eq_cstr(family, "mono"))
        return bold && italic ? &g_office_font_mono_bolditalic
               : bold         ? &g_office_font_mono_bold
               : italic       ? &g_office_font_mono_italic
                              : &g_office_font_mono_regular;
    return bold && italic ? &g_office_font_bolditalic
           : bold         ? &g_office_font_bold
           : italic       ? &g_office_font_italic
                          : &g_office_font_regular;
}

int ui_styled_run_cols(StrView text, float scale, StrView family, bool bold, bool italic) {
    const int cp = ui_byte_offset_to_column(text, (int)text.len);
    const int m = (int)ceilf((float)cp * scale - 1e-3f);
    const int mono_cols = 1 < m ? m : 1;
    if (family.len == 0 || g_char_width <= 0.0f) return mono_cols;
    CStrTmp t;
    const float w = gfx_measure_text_ex(*ui_styled_run_font(family, bold, italic), cstr_of(&t, text),
                                        g_font_size * scale, 0).x;
    cstr_done(&t);
    const int c = (int)ceilf(w / g_char_width - 0.05f);
    return 1 < c ? c : 1;
}

void ui_draw_styled_run(StrView text, float x, float y, int cols, float scale, StrView family, bool bold, bool italic,
                        float raise, GfxColor color) {
    const float fs = g_font_size * scale;
    const float top = y + 0.78f * (g_font_size - fs) - raise * g_font_size;
    if (family.len == 0) {
        const float stride = g_char_width * scale;
        float dx = x;
        for (size_t i = 0; i < text.len;) {
            int cp_size = 0;
            const int cp = codepoint_next(text, i, &cp_size);
            char glyph[8];
            glyph_cstr(text, i, cp_size, glyph);
            i += (size_t)cp_size;
            if (cp != ' ' && cp != '\t') {
                const GfxFont *f = (italic && cp < 0x2000 && g_office_font_mono_italic.texture.id != 0)
                                       ? &g_office_font_mono_italic
                                   : ui_is_icon_codepoint(cp)   ? &g_icon_font
                                   : ui_is_symbol_codepoint(cp) ? &g_symbol_font
                                   : ui_is_math_codepoint(cp)   ? &g_math_font
                                                                : &g_font;
                const GfxVector2 at = {dx, top};
                gfx_draw_text_ex(*f, glyph, at, fs, 0, color);
                if (bold) {
                    const GfxVector2 at1 = {dx + 1, top};
                    gfx_draw_text_ex(*f, glyph, at1, fs, 0, color);
                }
            }
            dx += stride;
        }
        return;
    }
    const GfxFont *f = ui_styled_run_font(family, bold, italic);
    const float avail = (float)cols * g_char_width;
    CStrTmp t;
    const char *cs = cstr_of(&t, text);
    const float w = gfx_measure_text_ex(*f, cs, fs, 0).x;
    const float size = (w > avail && w > 0.0f) ? fs * avail / w : fs;
    const GfxVector2 at = {x, top + 0.78f * (fs - size)};
    gfx_draw_text_ex(*f, cs, at, size, 0, color);
    cstr_done(&t);
}

void ui_draw_italic_columns(StrView text, float x, float y, GfxColor color) {
    const bool have_italic = g_office_font_mono_italic.texture.id != 0;
    float dx = x;
    for (size_t i = 0; i < text.len;) {
        int cp_size = 0;
        const int cp = codepoint_next(text, i, &cp_size);
        const size_t start = i;
        i += (size_t)cp_size;
        if (cp != ' ' && cp != '\t') {
            const bool italic_ok = have_italic && gfx_get_glyph_index(g_office_font_mono_italic, cp) >= 0 && cp < 0x2000;
            if (italic_ok) {
                char glyph[8];
                glyph_cstr(text, start, cp_size, glyph);
                const GfxVector2 at = {dx, y};
                gfx_draw_text_ex(g_office_font_mono_italic, glyph, at, g_font_size, 0, color);
            } else {
                ui_draw_grid_text(sv_make(text.ptr + start, (size_t)cp_size), dx, y, color, false);
            }
        }
        dx += g_char_width;
    }
}

// --- Columns and scope guides ---------------------------------------------------

size_t ui_column_to_byte_offset(StrView line, int col) {
    if (col <= 0) return 0;
    const int byte_len = (int)line.len;
    int column = 0;
    int i = 0;
    while (i < byte_len && column < col) {
        int codepoint_size = 0;
        codepoint_next(line, (size_t)i, &codepoint_size);
        i += codepoint_size;
        column++;
    }
    return (size_t)i;
}

int ui_byte_offset_to_column(StrView line, int byte_offset) {
    if (byte_offset <= 0) return 0;
    const int byte_len = (int)line.len;
    if (byte_len < byte_offset) byte_offset = byte_len;
    int column = 0;
    int i = 0;
    while (i < byte_offset) {
        int codepoint_size = 0;
        codepoint_next(line, (size_t)i, &codepoint_size);
        i += codepoint_size;
        column++;
    }
    return column;
}

// Prose filetypes: English text, where an apostrophe is not a quote and a
// `(` in one paragraph is never closed by a `)` pages later. Only fenced
// code blocks in them are scanned (ui_find_scope_guides).
bool ui_is_prose_guide_filetype(StrView filetype) {
    static const char *const kProseFiletypes[] = {"org",  "md",  "markdown", "Rmd",  "rmd",     "mepml",
                                                  "rst",  "txt", "text",     "adoc", "asciidoc"};
    for (size_t i = 0; i < sizeof kProseFiletypes / sizeof kProseFiletypes[0]; i++) {
        if (sv_eq_cstr(filetype, kProseFiletypes[i])) return true;
    }
    return false;
}

// Case-insensitive ASCII literal match at `pos` (`#+begin_src`/`#+BEGIN_SRC`).
bool ui_prose_match_at(StrView s, size_t pos, const char *lit) {
    for (size_t i = 0; lit[i] != '\0'; ++i) {
        if (pos + i >= s.len) return false;
        if (tolower((unsigned char)s.ptr[pos + i]) != tolower((unsigned char)lit[i])) return false;
    }
    return true;
}

size_t ui_prose_fence_indent(StrView line) {
    size_t i = 0;
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) ++i;
    return i;
}

// IsMarkdownFiletype (editor_mepml_impl.c): the filetypes rendered as Markdown.
static bool is_markdown_filetype(StrView ft) {
    return sv_eq_cstr(ft, "md") || sv_eq_cstr(ft, "markdown") || sv_eq_cstr(ft, "Rmd") || sv_eq_cstr(ft, "rmd");
}

// True if `line` opens a code block in a prose `filetype`, with `fence` set
// to the marker closing it. Only that filetype's own fence forms count.
bool ui_prose_fence_open(StrView filetype, StrView line, Str *fence) {
    const size_t i = ui_prose_fence_indent(line);
    if (sv_eq_cstr(filetype, "org")) {
        if (ui_prose_match_at(line, i, "#+begin_src")) {
            str_set(fence, sv_from_cstr("#+end_src"));
            return true;
        }
        return false;
    }
    // mepml's code blocks are markdown's backtick fences (```{lang, ...}).
    if (sv_eq_cstr(filetype, "mepml") && ui_prose_match_at(line, i, "```")) {
        str_set(fence, sv_from_cstr("```"));
        return true;
    }
    if (is_markdown_filetype(filetype)) {
        if (ui_prose_match_at(line, i, "```")) {
            str_set(fence, sv_from_cstr("```"));
            return true;
        }
        if (ui_prose_match_at(line, i, "~~~")) {
            str_set(fence, sv_from_cstr("~~~"));
            return true;
        }
    }
    return false;
}

bool ui_prose_fence_close(StrView line, StrView fence) {
    // The fence is matched as a C string, as the std::string version did.
    CStrTmp t;
    const bool r = ui_prose_match_at(line, ui_prose_fence_indent(line), cstr_of(&t, fence));
    cstr_done(&t);
    return r;
}

typedef struct OpenDelimiter {
    char character;
    int row;
    int col;
} OpenDelimiter;

static char closing_for(char c) {
    if (c == '(') return ')';
    if (c == '[') return ']';
    return '}';
}

// A small lexical pass, not a parser: useful in every language, skipping
// quotes and the common comment forms so delimiters inside them do not
// make misleading guides. In a prose filetype only fenced code is scanned
// and every fence boundary restarts the scan.
void ui_find_scope_guides(const StrList *lines, StrView filetype, UiScopeGuideList *guides) {
    ARRAY(OpenDelimiter) stack = ARRAY_INIT;
    bool in_block_comment = false;
    char quote = 0;
    bool escaped = false;
    const bool prose = ui_is_prose_guide_filetype(filetype);
    Str fence;  // prose only: the marker closing the open block, "" outside one
    str_init(&fence);
    for (int row = 0; row < (int)lines->len; ++row) {
        const StrView line = str_view(&lines->items[row]);
        if (prose) {
            // Fence lines are markup, and whatever the block left open
            // dies with it.
            if (fence.len == 0) {
                ui_prose_fence_open(filetype, line, &fence);
                array_clear(&stack);
                in_block_comment = false;
                quote = 0;
                escaped = false;
                continue;
            }
            if (ui_prose_fence_close(line, str_view(&fence))) {
                str_clear(&fence);
                array_clear(&stack);
                in_block_comment = false;
                quote = 0;
                escaped = false;
                continue;
            }
        }
        for (int col = 0; col < (int)line.len; ++col) {
            const char c = line.ptr[col];
            const char next = col + 1 < (int)line.len ? line.ptr[col + 1] : '\0';
            if (in_block_comment) {
                if (c == '*' && next == '/') {
                    in_block_comment = false;
                    ++col;
                }
                continue;
            }
            if (quote != 0) {
                if (escaped) {
                    escaped = false;
                    continue;
                }
                if (c == '\\') {
                    escaped = true;
                    continue;
                }
                if (c == quote) quote = 0;
                continue;
            }
            if (c == '/' && next == '*') {
                in_block_comment = true;
                ++col;
                continue;
            }
            // //, #, and -- cover the C-family, Python/shell, SQL/Haskell and
            // Lua line comments.
            if ((c == '/' && next == '/') || c == '#' || (c == '-' && next == '-')) break;
            if (c == '\'' || c == '"' || c == '`') {
                quote = c;
                escaped = false;
                continue;
            }
            if (c == '(' || c == '[' || c == '{') {
                const OpenDelimiter d = {c, row, col};
                array_push(&stack, d);
            } else if (c == ')' || c == ']' || c == '}') {
                if (stack.len == 0 || closing_for(array_last(&stack).character) != c) continue;
                const OpenDelimiter open = array_pop(&stack);
                if (open.row < row) {
                    const UiScopeGuide g = {open.row, row, col};
                    array_push(guides, g);
                }
            }
        }
        // Ordinary quoted strings do not cross a line; block comments do.
        if (quote != 0 && quote != '`') {
            quote = 0;
            escaped = false;
        }
    }
    str_free(&fence);
    array_free(&stack);
}

// Cached per buffer: lexing every byte each frame for every pane was the
// top self-time function on a big idle file (PERFORMANCE_PLAN.md R1).
// Reused while the edit epoch, line count, byte total and filetype agree.
// Entries are boxed so a returned list survives other buffers' inserts.
typedef struct ScopeGuideEntry {
    int epoch;
    size_t line_count;
    size_t bytes;
    Str filetype;
    UiScopeGuideList guides;
} ScopeGuideEntry;

const UiScopeGuideList *ui_scope_guides_cached(int buffer_id, const StrList *lines, StrView filetype,
                                               int change_epoch) {
    static IntMap cache;  // buffer id -> ScopeGuideEntry *
    static bool cache_ready;
    if (!cache_ready) {
        intmap_init(&cache, sizeof(ScopeGuideEntry *));
        cache_ready = true;
    }
    size_t bytes = 0;
    for (size_t i = 0; i < lines->len; i++) bytes += lines->items[i].len;
    bool added = false;
    ScopeGuideEntry **slot = (ScopeGuideEntry **)intmap_put(&cache, (uint64_t)(int64_t)buffer_id, &added);
    if (added) {
        *slot = (ScopeGuideEntry *)calloc(1, sizeof **slot);
        (*slot)->epoch = -1;
        str_init(&(*slot)->filetype);
    }
    ScopeGuideEntry *e = *slot;
    if (e->epoch == change_epoch && e->line_count == lines->len && e->bytes == bytes &&
        sv_eq(str_view(&e->filetype), filetype))
        return &e->guides;
    e->epoch = change_epoch;
    e->line_count = lines->len;
    e->bytes = bytes;
    str_set(&e->filetype, filetype);
    array_clear(&e->guides);
    ui_find_scope_guides(lines, filetype, &e->guides);
    return &e->guides;
}
