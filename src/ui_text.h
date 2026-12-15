#ifndef MEP_UI_TEXT_H
#define MEP_UI_TEXT_H

// The driver's text primitives (C migration Stage 11, `ui_text.c`): which
// embedded fallback font a codepoint routes to, font baking and sizing (with
// the background icon/emoji bake), UI chrome text, the buffer-line fast
// path, line metrics, styled runs, scope guides and highlight-group color
// resolution. C++ reaches these through ui_state.h's old-name wrappers;
// what is left in ui_text.cpp is std::string helpers and the mepml
// rendered-line drawer.

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/defaults.h"
#include "base/str.h"
#include "editor_picker.h"
#include "gfx/types.h"

#ifdef __cplusplus
extern "C" {
#endif

// An inclusive codepoint range. The field names are std::pair's, so C++
// code that walked the old `std::pair<int, int>` tables reads unchanged.
typedef struct UiCodepointRange {
    int first, second;
} UiCodepointRange;

// Every Nerd Font icon *set* g_icon_font is baked with, as contiguous PUA
// ranges (see ui_text.c for the sets and why the rest of Material Design
// Icons is excluded), plus individual Material Design codepoints mep's
// file-type icons use. Together they are both the routing predicate
// (ui_is_icon_codepoint) and the bake list (BuildIconCodepoints).
extern const UiCodepointRange ui_icon_codepoint_ranges[];
extern const size_t ui_icon_codepoint_ranges_count;
extern const int ui_icon_codepoint_extras[];
extern const size_t ui_icon_codepoint_extras_count;
// Exactly the codepoints emoji_font_data.h's cmap maps (generated with
// tools/font_coverage.py): the emoji routing predicate and bake list.
extern const UiCodepointRange ui_emoji_codepoint_ranges[];
extern const size_t ui_emoji_codepoint_ranges_count;
// The symbol tier's ranges (Noto Sans Symbols 2, g_symbol_font).
extern const UiCodepointRange ui_symbol_codepoint_ranges[];
extern const size_t ui_symbol_codepoint_ranges_count;

bool ui_is_icon_codepoint(int cp);
bool ui_is_emoji_codepoint(int cp);
bool ui_is_symbol_codepoint(int cp);

// Resolves a highlight-group name to a color via the active theme (Phase 9,
// NVIM_PARITY_PLAN.md Part II): an exact lookup into the theme's built
// group map first (chrome call sites all use exact names like
// "StatusLine"), falling back to a substring heuristic sourced from the
// same theme's base role colors for un-migrated decoration hl_group names
// (e.g. "MepGitAdd") that don't match a group 1:1.
MEP_BEGIN_C_STRUCT_RETURNS
GfxColor ui_resolve_hl_group(StrView name);
MEP_END_C_STRUCT_RETURNS

// --- Font sizes and baking ---------------------------------------------

#define UI_MIN_FONT_SIZE 6.0f
#define UI_MAX_FONT_SIZE 96.0f
#define UI_FONT_SIZE_STEP 2.0f
// Ceiling on the icon font's *bake* size (not its draw size); see
// ui_state.h's kMaxIconFontBakePx for why 96.
#define UI_MAX_ICON_FONT_BAKE_PX 96
// FONT_TTF_DEFAULT_CHARS_PADDING (rtext.c), LoadFontFromMemory's padding.
#define UI_FONT_TTF_DEFAULT_CHARS_PADDING 4
// How long zoom input has to rest before the real re-bake (PollFontRebake).
#define UI_FONT_REBAKE_SETTLE_SECONDS 0.25

// The math tier's baked set beyond ASCII (g_math_font); see ui_state.h's
// kMathCodepoints comment for what it covers.
extern const int ui_math_codepoints[];
extern const size_t ui_math_codepoints_count;
// g_terminal_font's sparse extras beyond its contiguous ranges.
extern const int ui_terminal_extra_codepoints[];
extern const size_t ui_terminal_extra_codepoints_count;
// The office pane's special-character palette (also baked into the office
// fonts), and the HTML UI glyphs baked beside it.
extern const int ui_office_special_chars[];
extern const size_t ui_office_special_chars_count;
extern const int ui_html_ui_glyphs[];
extern const size_t ui_html_ui_glyphs_count;
#define UI_GREEK_FIRST 0x0391
#define UI_GREEK_LAST 0x03C9

typedef ARRAY(int) UiCodepointArray;

/** @brief The icon-font bake size for g_font_size: 2x-supersampled, capped at UI_MAX_ICON_FONT_BAKE_PX. */
int ui_icon_font_base_size(void);
/** @brief Appends every icon-font codepoint (ranges expanded, then the extras) to `out`. */
void ui_build_icon_codepoints(UiCodepointArray *out);
/** @brief Appends every emoji-font codepoint to `out`. */
void ui_build_emoji_codepoints(UiCodepointArray *out);
/** @brief Starts the icon+emoji glyph/atlas bakes on a background thread (native builds). */
void ui_start_font_bakes_async(int base_size);
/** @brief Bakes g_math_font: ASCII, the math codepoints and every extra asked for since. */
void ui_bake_math_font(void);
/** @brief Reloads g_font and the icon/math/terminal/symbol/emoji fonts at `size` (clamped). */
void ui_apply_font_size(float size);
/** @brief Bakes the 12 office-pane faces once, at startup. */
void ui_load_office_fonts(void);
/** @brief Bakes the three Liberation Serif math faces once, at startup. */
void ui_load_math_fonts(void);
/** @brief Applies a font size without re-baking (zoom preview) and schedules the settle re-bake. */
void ui_preview_font_size(float size);
/** @brief Runs the deferred re-bake once zoom input has settled; called every frame. */
void ui_poll_font_rebake(void);
/** @brief Ctrl+Shift+=/- zoom; polls the settle re-bake first. */
void ui_handle_font_size_shortcuts(void);
// Defined by the C++ menu code (ui_menus.cpp): re-lays the menu bar out
// after a font size change.
void ui_recompute_menu_label_layout(void);

// --- Codepoint routing ---------------------------------------------------

/** @brief Whether `cp` is in g_math_font's baked set (never ASCII). */
bool ui_is_math_codepoint(int cp);
/** @brief Adds `cp` to g_math_font's on-demand extras (baked at the next ui_bake_math_font). */
void ui_add_math_extra_codepoint(int cp);
/** @brief The on-demand extras, in the order they were added. */
const int *ui_math_extra_codepoints(size_t *count);
/** @brief Asks for a glyph no tier has baked; JetBrains Mono's ones join g_math_font next frame. */
void ui_request_text_glyph(int cp);
/** @brief The font a buffer-text glyph draws from (icon, symbol, math or g_font). */
const GfxFont *ui_buffer_glyph_font(int cp);

// --- Line metrics --------------------------------------------------------

int ui_line_height(void);
int ui_menu_bar_height(void);
int ui_menu_item_height(void);
float ui_menu_font_size(void);
int ui_tab_bar_height(void);
int ui_pane_header_height(void);

// --- Drawing -------------------------------------------------------------

/** @brief Draws (or only measures) UI chrome text, each codepoint from its tier's font; returns the width. */
float ui_draw_text(StrView text, GfxVector2 pos, float font_size, GfxColor tint, bool measure_only);
float ui_measure_text(StrView text, float font_size);
/** @brief ui_draw_text with per-byte colors from `spans` (later spans win). */
float ui_draw_text_spans(StrView text, GfxVector2 pos, float font_size, GfxColor tint, const PickerHlSpan *spans,
                         size_t span_count);
/** @brief One buffer line on the monospace grid; `char_w` <= 0 uses g_char_width. */
void ui_draw_line_fast(StrView line, float x, float y, float font_size, GfxColor tint, float char_w);
/** @brief Where column `col` of a soft-wrapped row lands. */
MEP_BEGIN_C_STRUCT_RETURNS
GfxVector2 ui_wrap_pos(int col, int wrap_cols, float text_x, float base_ly, int line_height);
MEP_END_C_STRUCT_RETURNS
/** @brief Text on the editor's column grid, each glyph from its tier; `bold` double-draws. */
void ui_draw_grid_text(StrView text, float x, float y, GfxColor color, bool bold);
/** @brief The face a styled run draws from: "serif", "mono", else sans. */
const GfxFont *ui_styled_run_font(StrView family, bool bold, bool italic);
/** @brief Columns a styled run reserves on the row. */
int ui_styled_run_cols(StrView text, float scale, StrView family, bool bold, bool italic);
/** @brief One run at its own size and face, bottom-aligned into `cols` columns at (x, y). */
void ui_draw_styled_run(StrView text, float x, float y, int cols, float scale, StrView family, bool bold, bool italic,
                        float raise, GfxColor color);
/** @brief Italic text on the column grid (Liberation Mono Italic, upright fallback). */
void ui_draw_italic_columns(StrView text, float x, float y, GfxColor color);

// --- Columns and scope guides ---------------------------------------------

/** @brief The byte offset of character column `col` in `line`. */
size_t ui_column_to_byte_offset(StrView line, int col);
/** @brief The character column of byte offset `byte_offset` in `line`. */
int ui_byte_offset_to_column(StrView line, int byte_offset);

// A delimiter pair spanning at least two rows; see ui_state.h.
typedef struct UiScopeGuide {
    int open_row MEP_DEFAULT(0);
    int close_row MEP_DEFAULT(0);
    int close_col MEP_DEFAULT(0);
} UiScopeGuide;
typedef ARRAY(UiScopeGuide) UiScopeGuideList;

bool ui_is_prose_guide_filetype(StrView filetype);
bool ui_prose_match_at(StrView s, size_t pos, const char *lit);
size_t ui_prose_fence_indent(StrView line);
bool ui_prose_fence_open(StrView filetype, StrView line, Str *fence);
bool ui_prose_fence_close(StrView line, StrView fence);
/** @brief Appends the buffer's multi-line (), [] and {} pairs to `out`. */
void ui_find_scope_guides(const StrList *lines, StrView filetype, UiScopeGuideList *out);
/** @brief ui_find_scope_guides cached per buffer; valid until the next call for the same buffer. */
const UiScopeGuideList *ui_scope_guides_cached(int buffer_id, const StrList *lines, StrView filetype,
                                               int change_epoch);

#ifdef __cplusplus
}

// C++ views of the tables, iterable like the arrays they were.
struct UiCodepointRangeList {
    const UiCodepointRange *items;
    size_t count;
    const UiCodepointRange *begin() const { return items; }
    const UiCodepointRange *end() const { return items + count; }
    size_t size() const { return count; }
};
struct UiCodepointList {
    const int *items;
    size_t count;
    const int *begin() const { return items; }
    const int *end() const { return items + count; }
    size_t size() const { return count; }
    int operator[](int i) const { return items[i]; }
};
#endif

#endif  // MEP_UI_TEXT_H
