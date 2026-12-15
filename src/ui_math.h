#ifndef MEP_UI_MATH_H
#define MEP_UI_MATH_H

// --- Mini LaTeX math layout -------------------------------------------------
//
// The back half of mep's small LaTeX-math typesetter: turning the tree
// tex_math_parse (math_tex.h) produced into positioned glyph runs, rules and
// stretched delimiters, and drawing them. Only this half lives here, and only
// because it needs real font metrics (gfx_measure_text_ex against the baked
// math faces) -- the parse, the atom classes and the inter-atom spacing table
// are pure text handling and sit in math_tex.c where mep-math-tex-test can
// reach them. See math_tex.h's own header for what this engine deliberately
// does not do.
//
// The math faces are the driver's (ui_state.h's g_math_font and the three
// Liberation Serif faces); ui_math_bind_fonts tells this module where they
// are. Their contents may be re-baked at any time; only their addresses
// have to stay put.

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/str.h"
#include "gfx/types.h"
#include "math_tex.h"

#ifdef __cplusplus
extern "C" {
#endif

// TeX's four styles. Everything that makes a formula read as *typeset*
// rather than merely correct is a function of this: how big a big operator
// is drawn, whether its limits go over it or beside it, how much a script
// shrinks, and -- the one that fixes the worst of it -- whether the
// inter-atom spacing table's parenthesized entries apply at all, which is
// the difference between a subscript reading `i=1` and `i = 1`.
typedef enum UiMathStyle { UI_MATH_DISPLAY, UI_MATH_TEXT, UI_MATH_SCRIPT, UI_MATH_SCRIPT_SCRIPT } UiMathStyle;

// A relative glyph run inside a laid-out math expression -- (rel_x, rel_y)
// are offsets from the expression's own top-left, filled in once and never
// touched again once placed inline (mirrors HtmlRun's own "fixed at
// placement time" contract, just nested one level deeper).
typedef struct UiMathGlyphRun {
    float rel_x, rel_y, font_size;
    Str text;
    const GfxFont *font;  // NULL draws from the mono math face
} UiMathGlyphRun;

// A \left..\right delimiter that had to grow past its natural size, drawn
// from strokes rather than set from a glyph. Two reasons, and either alone
// would be enough: a bitmap glyph scaled 3x vertically is visibly blurred
// and wrongly weighted, and gfx's matrix stack belongs to the *3D*
// renderer, which gfx_draw_text_ex (2D) never reads -- so there is no
// transform to stretch a glyph with in the first place. HBRACE is
// \underbrace/\overbrace's horizontal brace, lying along the base
// (mirrored = the \overbrace one, spike up); the rest stand upright.
typedef enum UiMathDelimKind {
    UI_MATH_DELIM_PAREN,
    UI_MATH_DELIM_BRACKET,
    UI_MATH_DELIM_BRACE,
    UI_MATH_DELIM_BAR,
    UI_MATH_DELIM_DOUBLE_BAR,
    UI_MATH_DELIM_FLOOR,
    UI_MATH_DELIM_CEIL,
    UI_MATH_DELIM_ANGLE,
    UI_MATH_DELIM_SLASH,
    UI_MATH_DELIM_HBRACE,
} UiMathDelimKind;
typedef struct UiMathDelimRun {
    float rel_x, rel_y, w, h, thickness;
    UiMathDelimKind kind;
    bool mirrored;  // the closing half of the pair
} UiMathDelimRun;

// A horizontal rule (a fraction's bar, an \overline, the top of a radical),
// same relative-offset convention as UiMathGlyphRun.
typedef struct UiMathBarRun {
    float rel_x, rel_y, w, thickness;
} UiMathBarRun;

// The two diagonal strokes of a radical sign, drawn rather than set from a
// glyph so the sign actually grows with what it covers. Coordinates are
// relative, like everything else here.
typedef struct UiMathRadicalRun {
    float rel_x, rel_y, w, h, thickness;
} UiMathRadicalRun;

typedef ARRAY(UiMathGlyphRun) UiMathGlyphRuns;
typedef ARRAY(UiMathBarRun) UiMathBarRuns;
typedef ARRAY(UiMathRadicalRun) UiMathRadicalRuns;
typedef ARRAY(UiMathDelimRun) UiMathDelimRuns;

typedef struct UiMathLayout {
    float width, height;
    // Distance from this box's top edge to its "alignment line" -- the row
    // this expression sits within (ui_math_layout_row) shifts every sibling
    // so their own baselines line up on one shared value, the same way real
    // text baselines align across mixed inline font sizes.
    float baseline;
    UiMathGlyphRuns glyphs;
    UiMathBarRuns bars;
    UiMathRadicalRuns radicals;
    UiMathDelimRuns delims;
} UiMathLayout;

// Every vertical measurement in this engine is expressed against these two
// numbers rather than against the font's own metrics: the faces involved
// disagree (a JetBrains Mono fallback glyph and a Liberation Serif letter
// have different ascents), and an equation only looks right if every piece
// of it sits on one shared notion of where the baseline and the axis are.
// The axis is TeX's "math axis": the height a fraction bar and a minus
// sign centre on, which is what every stacked construct here aligns to.
#define UI_MATH_BASELINE_RATIO 0.78f  // top of the em box to the baseline
#define UI_MATH_AXIS_RATIO 0.25f      // baseline up to the math axis

// The subset of the math codepoints (ui_state.h's kMathCodepoints) that
// the embedded Liberation Serif faces cover, and which the typesetter
// therefore sets in serif rather than in the JetBrains Mono fallback (see
// ui_math_glyph_font). Greek, the arrows, the common relations and the big
// operators are all here; the set-theory and logic symbols mostly are not,
// which is exactly why the fallback tier exists at all. Both lists were
// generated against the embedded TTFs' own cmaps, so neither can name a
// glyph its font hasn't got. A macro so C++ can size a constexpr array by
// it (LoadMathFonts bakes these into a static codepoint list).
#define UI_MATH_SERIF_CODEPOINTS \
    0xa3, 0xa7, 0xa8, 0xa9, 0xac, 0xb0, 0xb1, 0xb4, 0xb6, 0xb7, 0xd7, 0xf7, \
    0x127, 0x2c7, 0x2d8, 0x2dc, 0x391, 0x393, 0x394, 0x398, 0x39b, 0x39e, 0x3a0, 0x3a3, \
    0x3a5, 0x3a6, 0x3a8, 0x3a9, 0x3b1, 0x3b2, 0x3b3, 0x3b4, 0x3b5, 0x3b6, 0x3b7, 0x3b8, \
    0x3b9, 0x3ba, 0x3bb, 0x3bc, 0x3bd, 0x3be, 0x3bf, 0x3c0, 0x3c1, 0x3c2, 0x3c3, 0x3c4, \
    0x3c5, 0x3c6, 0x3c7, 0x3c8, 0x3c9, 0x3d1, 0x3d6, 0x5d0, 0x2016, 0x2020, 0x2021, 0x2022, \
    0x2026, 0x2032, 0x2033, 0x2113, 0x2190, 0x2191, 0x2192, 0x2193, 0x2194, 0x2195, 0x21d4, 0x2202, \
    0x220f, 0x2211, 0x2212, 0x2219, 0x221a, 0x221d, 0x221e, 0x2229, 0x222b, 0x2248, 0x2260, 0x2261, \
    0x2264, 0x2265, 0x25a1, 0x2660, 0x2663, 0x266f

/** @brief Tells the layout and drawing code where the four baked math faces live. */
void ui_math_bind_fonts(const GfxFont *mono, const GfxFont *serif, const GfxFont *serif_italic,
                        const GfxFont *serif_bold);

void ui_math_layout_init(UiMathLayout *m);
void ui_math_layout_free(UiMathLayout *m);
/** @brief Makes `dst` (initialized or not) a deep copy of `src`. */
void ui_math_layout_copy(UiMathLayout *dst, const UiMathLayout *src);

/** @brief Returns the style a superscript/subscript of an expression in `s` is set in. */
UiMathStyle ui_math_script_style(UiMathStyle s);
/** @brief Returns the style a \\frac's numerator and denominator are set in. */
UiMathStyle ui_math_frac_style(UiMathStyle s);
/** @brief A style's font size as a fraction of the expression's base size. */
float ui_math_style_scale(UiMathStyle s);
/** @brief True in script and scriptscript style. */
bool ui_math_is_script_style(UiMathStyle s);

/** @brief The baked face a glyph run of `text` in `face` draws from. */
const GfxFont *ui_math_glyph_font(StrView text, TexMathFace face);

/**
 * @brief Lays out one node of a parsed expression.
 * @param n The node.
 * @param base_size The expression's base font size; each style's own size derives from it.
 * @param style The style the node is set in.
 * @param out Set to the layout (initialized here; free with ui_math_layout_free).
 */
void ui_math_layout_atom(const TexMathNode *n, float base_size, UiMathStyle style, UiMathLayout *out);

/**
 * @brief Parses and lays out a LaTeX math span (its delimiters already stripped).
 * @param latex The source.
 * @param font_size The base font size.
 * @param display Display style rather than text style.
 * @param out Set to the layout (initialized here; free with ui_math_layout_free).
 */
void ui_math_layout_expression(StrView latex, float font_size, bool display, UiMathLayout *out);

/**
 * @brief Strips a span's own math delimiters, reporting which kind they were.
 * @param body The span, possibly padded with whitespace.
 * @param display Set to true for $$..$$, \\[..\\] or a bare body; false for $..$ and \\(..\\).
 * @return The body inside the delimiters (whitespace-trimmed when there were none).
 */
Str ui_math_strip_delimiters(StrView body, bool *display);

/** @brief Draws a laid-out expression with its top-left at (x, y). */
void ui_math_draw(float x, float y, const UiMathLayout *m, GfxColor color);

/**
 * @brief Typesets a LaTeX math span into a PNG for document export.
 * @param tex The span's source, delimiters stripped.
 * @param display Display style rather than text style.
 * @param pt The point size the picture stands in for.
 * @param out_png Set to the malloc'd PNG bytes on success (caller frees).
 * @param out_len Set to their length.
 * @param out_w_pt Set to the picture's width in points.
 * @param out_h_pt Set to the picture's height in points.
 * @return False when the expression lays out empty or the PNG cannot be made (outputs untouched).
 */
bool ui_math_render_picture(StrView tex, bool display, double pt, unsigned char **out_png, size_t *out_len,
                            double *out_w_pt, double *out_h_pt);

/**
 * @brief The typesetter's instant stand-in (mep.math_render_fast): one span to a PNG file.
 * @param body The span, with its delimiters ($..$, $$..$$, \\(..\\), \\[..\\]).
 * @param px The font size in pixels.
 * @param path The PNG to write; an inline span also gets `<path minus .png>.base` with its baseline.
 * @return False when the expression lays out empty or the file cannot be written.
 */
bool ui_math_render_fast_png(StrView body, float px, const char *path);

#ifdef __cplusplus
}
#endif

#endif  // MEP_UI_MATH_H
