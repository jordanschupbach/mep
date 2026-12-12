#ifndef MEP_THEME_RECOLOR_H
#define MEP_THEME_RECOLOR_H

// Recolouring a rendered page (or image) onto the editor's own two
// colours -- the "night mode" a PDF pane applies when
// PdfSession::theme_colors is set, which it is by default.
//
// Lives in its own header because it is pure arithmetic with two
// properties worth asserting, and main.cpp (where it is used, and where
// it used to live) has no test of its own and is the one translation
// unit `just lint-tidy` cannot analyse at all:
//
//   1. A light theme must be a no-op. Black text on white paper has to
//      map to itself exactly, or every light-theme reader sees the
//      recolour they did not ask for.
//   2. A dark theme must preserve how heavy the text looks. A
//      half-covered glyph edge should carry half the light either way.
//
// The second is why this is not the obvious lerp. The original version
// took a Rec.601 luma of the gamma-encoded channel values and
// interpolated the gamma-encoded theme colours by it -- two mistakes
// pointing the same way, landing on exactly the mid-luminance pixels
// that antialiased edges are made of. Measured over a rendered page of
// equations, the dark-theme recolour came out with 31.7% less perceived
// ink than the same page in light theme: stems and fraction bars really
// did render about a third lighter, which is what "dark-theme maths
// looks thin and muddy" was.
//
// So: the source pixel's luminance is taken in linear light, the theme
// colours are interpolated in linear light, and the result is re-encoded
// to sRGB.

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Ramp resolution, deliberately far finer than the 8 bits of the pixels
// it maps: the quantization happens in *linear* light while the output
// is gamma-encoded, and near black the sRGB curve has slope 12.92, so
// one step of a 256-entry linear ramp is about 13 output levels there.
// At 256 entries property (1) above failed by up to 6 levels in the
// shadows. 4096 makes it exact for all 256 greys, for 12KB of tables.
#define THEME_RAMP_SIZE 4096

// The whole coverage-to-colour mapping for one (fg, bg) pair, built once
// per image rather than per pixel: a page raster can be 16 megapixels at
// the scales rendered_scale now reaches, so the per-pixel work has to
// stay a few table lookups rather than a few pow() calls.
typedef struct ThemeRamp {
    unsigned char r[THEME_RAMP_SIZE], g[THEME_RAMP_SIZE], b[THEME_RAMP_SIZE];
    // Fast path for a grey pixel, as one 256-entry table of RGB triples.
    //
    // Worth having because a rendered page is essentially all grey:
    // white paper, black text, and the antialiased edges between them --
    // a page of equations measured 100.00% grey. The luminance
    // coefficients sum to 1, so for r == g == b the coverage index
    // depends on that one value alone and the whole mapping collapses to
    // a single lookup, which is what keeps a 16-megapixel page's
    // recolour off the slow path entirely.
    //
    // Measured cost on a real page: 3.7 ms/Mpx here against 2.2 ms/Mpx
    // for the arithmetic lerp this replaced. The gap is not the lookup
    // -- it is that the old version had no data-dependent branch and no
    // table, so the compiler vectorized it and cannot vectorize this.
    // Accepted: +1.5 ms/Mpx is ~3ms for a page at the normal reading
    // scale, it happens once per page per upload rather than per frame,
    // and it buys back the 31.7% ink error described above.
    unsigned char grey[256 * 3];
} ThemeRamp;

/** @brief The sRGB transfer function's inverse, as a 256-entry table (IEC 61966-2-1). */
const float *theme_srgb_to_linear_table(void);
/** @brief A linear-light value in [0,1] re-encoded to an sRGB byte. */
unsigned char theme_linear_to_srgb_byte(float lin);
// How dark a pixel is, in linear light, as a ramp index: 0 = the page's
// own paper, kRampSize-1 = fully inked.
//
// Rec.709's coefficients, which are the ones defined for linear-light
// luminance. (Rec.601's 0.299/0.587/0.114 are a luma of gamma-encoded
// values -- a different quantity, which this used as though it were this
// one.)
int theme_coverage_index(unsigned char r, unsigned char g, unsigned char b);
/** @brief Builds the ramp: `fg` is the colour fully-inked pixels become, `bg` the colour the page's own paper becomes. */
void theme_ramp_make(ThemeRamp *ramp, unsigned char fr, unsigned char fg, unsigned char fb, unsigned char br,
                     unsigned char bg, unsigned char bb);
/** @brief One pixel's recoloured RGB, taking the grey path when it can (on a page of text, nearly always). */
void theme_ramp_apply(const ThemeRamp *ramp, const unsigned char *src, unsigned char *dst);
/** @brief Recolours `count` RGBA pixels from `src` into `dst`, alpha carried through unchanged. */
void theme_ramp_apply_rgba(const ThemeRamp *ramp, const unsigned char *src, unsigned char *dst, size_t count);
/**
 * @brief Relative luminance of an already-encoded colour, in linear light --
 * exposed for the tests, which measure "how heavy does this look".
 */
float theme_relative_luminance(unsigned char r, unsigned char g, unsigned char b);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <algorithm>
#include <array>

namespace theme {
constexpr int kRampSize = THEME_RAMP_SIZE;
inline const std::array<float, 256> &SrgbToLinearTable() {
    static const std::array<float, 256> table = [] {
        std::array<float, 256> t{};
        const float *c = theme_srgb_to_linear_table();
        std::copy(c, c + 256, t.begin());
        return t;
    }();
    return table;
}
inline unsigned char LinearToSrgbByte(float lin) { return theme_linear_to_srgb_byte(lin); }
inline int CoverageIndex(unsigned char r, unsigned char g, unsigned char b) { return theme_coverage_index(r, g, b); }
struct Ramp : ThemeRamp {
    static Ramp Make(unsigned char fr, unsigned char fg, unsigned char fb, unsigned char br, unsigned char bg,
                     unsigned char bb) {
        Ramp ramp;
        theme_ramp_make(&ramp, fr, fg, fb, br, bg, bb);
        return ramp;
    }
    void Apply(const unsigned char *src, unsigned char *dst) const { theme_ramp_apply(this, src, dst); }
};
inline float RelativeLuminance(unsigned char r, unsigned char g, unsigned char b) {
    return theme_relative_luminance(r, g, b);
}
}  // namespace theme
#endif

#endif  // MEP_THEME_RECOLOR_H
