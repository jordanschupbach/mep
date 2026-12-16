#include "editor_state.h"

#include <math.h>

static unsigned char color_byte(int value) {
    return value < 0 ? 0 : value > 255 ? 255 : (unsigned char)value;
}

static float linear_channel(unsigned char channel) {
    float f = (float)channel / 255.0f;
    return f <= 0.03928f ? f / 12.92f : powf((f + 0.055f) / 1.055f, 2.4f);
}

/**
 * @brief Builds a ThemeColor from int channel values, clamping each to the valid [0, 255] range.
 * @param r Red channel (may be out of range).
 * @param g Green channel (may be out of range).
 * @param b Blue channel (may be out of range).
 * @param a Alpha channel (may be out of range; defaults to fully opaque).
 * @return The resulting color with all channels clamped to [0, 255].
 */
static ThemeColor clamp_color(int r, int g, int b, int a) {
    return (ThemeColor){color_byte(r), color_byte(g), color_byte(b), color_byte(a)};
}
/**
 * @brief Lightens a color by adding a fixed amount to each RGB channel.
 * @param c The color to lighten.
 * @param amount The amount to add to each RGB channel.
 * @return The lightened color.
 */
static ThemeColor lighten(ThemeColor c, int amount) { return clamp_color(c.r + amount, c.g + amount, c.b + amount, c.a); }
/**
 * @brief Darkens a color by subtracting a fixed amount from each RGB channel.
 * @param c The color to darken.
 * @param amount The amount to subtract from each RGB channel.
 * @return The darkened color.
 */
static ThemeColor darken(ThemeColor c, int amount) { return lighten(c, -amount); }
/**
 * @brief Linearly interpolates between two colors.
 * @param a The color at t = 0.
 * @param b The color at t = 1.
 * @param t The interpolation factor.
 * @return The blended color (alpha taken from clamping defaults, not interpolated).
 */
static ThemeColor mix(ThemeColor a, ThemeColor b, float t) {
    return clamp_color((int)(a.r + (b.r - a.r) * t), (int)(a.g + (b.g - a.g) * t),
                     (int)(a.b + (b.b - a.b) * t), 255);
}

// WCAG relative luminance (sRGB gamma-decoded, Rec.709 weights) and the
// contrast ratio built from it. Used by dim_text below to decide how far a
// text color can be faded toward the background before it stops being
// readable -- an ordinary channel-space distance can't answer that, since
// the same numeric gap is far more visible against a mid-gray than against
// near-black.
/**
 * @brief Computes a color's WCAG relative luminance.
 * @param c The color to measure (alpha ignored).
 * @return Relative luminance in [0, 1].
 */
static float relative_luminance(ThemeColor c) {
    return 0.2126f * linear_channel(c.r) + 0.7152f * linear_channel(c.g) + 0.0722f * linear_channel(c.b);
}
/**
 * @brief Computes the WCAG contrast ratio between two colors.
 * @param a First color.
 * @param b Second color.
 * @return The contrast ratio, in [1, 21]; order of the arguments does not matter.
 */
static float contrast_ratio(ThemeColor a, ThemeColor b) {
    float la = relative_luminance(a), lb = relative_luminance(b);
    return (fmaxf(la, lb) + 0.05f) / (fminf(la, lb) + 0.05f);
}

// Fades `fg` toward `bg` for text that should read as secondary (comments,
// line numbers) -- as far as `max_t`, but stopping early at whatever blend
// still clears `min_ratio` contrast against `bg`.
//
// The contrast floor is not just an accessibility nicety here, it is what
// keeps glyph antialiasing working at all. A glyph is blitted as white RGB
// + coverage alpha through an ordinary SRC_ALPHA blend (see
// backend_native_text.c / backend_native_renderer2d.c), so every
// antialiased pixel lands somewhere on the 8-bit ramp between `bg` and the
// text color -- and the number of distinct values that ramp can take is
// just the channel distance between them. Fade text to within ~20 levels
// of the background and 256 coverage steps collapse onto ~20 outputs: the
// edges stair-step and the text reads as pixelated/low-resolution rather
// than merely dim. At a 3:1 floor the narrowest ramp across the shipped
// palettes is ~75 levels, which is smooth.
// The contrast floor every secondary-text group derives against. 3:1 is
// WCAG AA's own floor for large text -- low enough that comments still
// recede from Normal in every shipped palette, high enough that they stay
// readable and antialias smoothly. It cannot go much higher: the lowest-
// contrast palette (solarized-light) only reaches 4.13:1 at *full* p->fg, so
// a 4.5:1 body-text floor would leave it no room to dim at all.
static const float kSecondaryTextContrast = 3.0f;

/**
 * @brief Fades a text color toward the background for secondary text, keeping a minimum contrast ratio.
 * @param fg The full-strength text color to fade.
 * @param bg The background the text is drawn on.
 * @param max_t How far to fade toward `bg` at most, as a mix() factor in [0, 1].
 * @param min_ratio The WCAG contrast ratio against `bg` to keep.
 * @return The most-faded blend of `fg` toward `bg` that still clears `min_ratio`, or `fg` if none does.
 */
static ThemeColor dim_text(ThemeColor fg, ThemeColor bg, float max_t, float min_ratio) {
    for (int step = (int)(max_t * 20.0f); step > 0; step--) {
        ThemeColor candidate = mix(fg, bg, (float)(step) / 20.0f);
        if (contrast_ratio(candidate, bg) >= min_ratio) return candidate;
    }
    return fg;
}

// mep's original hardcoded look (the pre-Phase-9 literals), kept as
// the default palette so nothing visually changes for existing users.
static const EditorPalette kPaletteMepDark = {
    "mep-dark",
    /*bg*/ {30, 30, 30, 255}, /*fg*/ {211, 211, 211, 255}, /*red*/ {224, 108, 117, 255},
    /*green*/ {152, 195, 121, 255}, /*yellow*/ {229, 192, 123, 255}, /*blue*/ {97, 175, 239, 255},
    /*purple*/ {198, 120, 221, 255}, /*cyan*/ {86, 182, 194, 255}, /*orange*/ {209, 154, 102, 255},
    /*border*/ {90, 90, 95, 255},
    /*accent*/ {97, 175, 239, 255},
};
static const EditorPalette kPaletteGruvboxDark = {
    "gruvbox-dark",
    {40, 40, 40, 255}, {235, 219, 178, 255}, {251, 73, 82, 255}, {184, 187, 38, 255}, {250, 189, 47, 255},
    {131, 165, 152, 255}, {211, 134, 155, 255}, {142, 192, 124, 255}, {254, 128, 25, 255}, {146, 131, 116, 255},
    /*accent*/ {254, 128, 25, 255},
};
static const EditorPalette kPaletteNord = {
    "nord",
    {46, 52, 64, 255}, {216, 222, 233, 255}, {191, 97, 106, 255}, {163, 190, 140, 255}, {235, 203, 139, 255},
    {129, 161, 193, 255}, {180, 142, 173, 255}, {136, 192, 208, 255}, {208, 135, 112, 255}, {76, 86, 106, 255},
    /*accent*/ {136, 192, 208, 255},
};
static const EditorPalette kPaletteGruvboxLight = {
    "gruvbox-light",
    {251, 241, 199, 255}, {60, 56, 54, 255}, {204, 36, 29, 255}, {152, 151, 26, 255}, {215, 153, 33, 255},
    {69, 133, 136, 255}, {177, 98, 134, 255}, {104, 157, 106, 255}, {214, 93, 14, 255}, {168, 153, 132, 255},
    /*accent*/ {214, 93, 14, 255},
};

// NVIM_PARITY_PLAN.md's own "Full theme palette set (28 in mep.nvim)" note
// says the registry is just data, low-value to front-load, trivial to grow
// later -- growing it here. Every palette below is a real, published
// colorscheme's actual hex values (not invented), ported into this
// compact bg/fg/red/green/yellow/blue/purple/cyan/orange/border/accent
// shape; `border` is each scheme's own subtle "selection/line-highlight"
// tone, not a literal border color, matching how the four original
// palettes above already used that slot, and `accent` is a copy of
// whichever of the scheme's own role colors it is best known for (see
// EditorPalette in editor_theme.h).
static const EditorPalette kPaletteDracula = {
    "dracula",
    {40, 42, 54, 255}, {248, 248, 242, 255}, {255, 85, 85, 255}, {80, 250, 123, 255}, {241, 250, 140, 255},
    {98, 114, 164, 255}, {189, 147, 249, 255}, {139, 233, 253, 255}, {255, 184, 108, 255}, {68, 71, 90, 255},
    /*accent*/ {189, 147, 249, 255},
};
static const EditorPalette kPaletteTokyonightStorm = {
    "tokyonight-storm",
    {36, 40, 59, 255}, {192, 202, 245, 255}, {247, 118, 142, 255}, {158, 206, 106, 255}, {224, 175, 104, 255},
    {122, 162, 247, 255}, {187, 154, 247, 255}, {125, 207, 255, 255}, {255, 158, 100, 255}, {65, 72, 104, 255},
    /*accent*/ {122, 162, 247, 255},
};
static const EditorPalette kPaletteTokyonightNight = {
    "tokyonight-night",
    {26, 27, 38, 255}, {192, 202, 245, 255}, {247, 118, 142, 255}, {158, 206, 106, 255}, {224, 175, 104, 255},
    {122, 162, 247, 255}, {187, 154, 247, 255}, {125, 207, 255, 255}, {255, 158, 100, 255}, {41, 46, 66, 255},
    /*accent*/ {187, 154, 247, 255},
};
static const EditorPalette kPaletteTokyonightMoon = {
    "tokyonight-moon",
    {34, 36, 54, 255}, {200, 211, 245, 255}, {255, 117, 127, 255}, {195, 232, 141, 255}, {255, 199, 119, 255},
    {130, 170, 255, 255}, {192, 153, 255, 255}, {134, 225, 252, 255}, {255, 150, 108, 255}, {47, 51, 77, 255},
    /*accent*/ {134, 225, 252, 255},
};
static const EditorPalette kPaletteCatppuccinMocha = {
    "catppuccin-mocha",
    {30, 30, 46, 255}, {205, 214, 244, 255}, {243, 139, 168, 255}, {166, 227, 161, 255}, {249, 226, 175, 255},
    {137, 180, 250, 255}, {203, 166, 247, 255}, {148, 226, 213, 255}, {250, 179, 135, 255}, {69, 71, 90, 255},
    /*accent*/ {203, 166, 247, 255},
};
static const EditorPalette kPaletteCatppuccinMacchiato = {
    "catppuccin-macchiato",
    {36, 39, 58, 255}, {202, 211, 245, 255}, {237, 135, 150, 255}, {166, 218, 149, 255}, {238, 212, 159, 255},
    {138, 173, 244, 255}, {198, 160, 246, 255}, {139, 213, 202, 255}, {245, 169, 127, 255}, {73, 77, 100, 255},
    /*accent*/ {245, 169, 127, 255},
};
static const EditorPalette kPaletteCatppuccinFrappe = {
    "catppuccin-frappe",
    {48, 52, 70, 255}, {198, 208, 245, 255}, {231, 130, 132, 255}, {166, 209, 137, 255}, {229, 200, 144, 255},
    {140, 170, 238, 255}, {202, 158, 230, 255}, {129, 200, 190, 255}, {239, 159, 118, 255}, {81, 87, 109, 255},
    /*accent*/ {129, 200, 190, 255},
};
static const EditorPalette kPaletteCatppuccinLatte = {
    "catppuccin-latte",
    {239, 241, 245, 255}, {76, 79, 105, 255}, {210, 15, 57, 255}, {64, 160, 43, 255}, {223, 142, 29, 255},
    {30, 102, 245, 255}, {136, 57, 239, 255}, {23, 146, 153, 255}, {254, 100, 11, 255}, {188, 192, 204, 255},
    /*accent*/ {136, 57, 239, 255},
};
static const EditorPalette kPaletteEverforestDark = {
    "everforest-dark",
    {45, 53, 59, 255}, {211, 198, 170, 255}, {230, 126, 128, 255}, {167, 192, 128, 255}, {219, 188, 127, 255},
    {127, 187, 179, 255}, {214, 153, 182, 255}, {131, 192, 146, 255}, {230, 152, 117, 255}, {79, 88, 94, 255},
    /*accent*/ {167, 192, 128, 255},
};
static const EditorPalette kPaletteEverforestLight = {
    "everforest-light",
    {253, 246, 227, 255}, {92, 106, 114, 255}, {248, 85, 82, 255}, {141, 161, 1, 255}, {223, 160, 0, 255},
    {58, 148, 197, 255}, {223, 105, 186, 255}, {53, 167, 124, 255}, {245, 125, 38, 255}, {224, 220, 199, 255},
    /*accent*/ {141, 161, 1, 255},
};
static const EditorPalette kPaletteKanagawa = {
    "kanagawa",
    {31, 31, 40, 255}, {220, 215, 186, 255}, {195, 64, 67, 255}, {118, 148, 106, 255}, {192, 163, 110, 255},
    {126, 156, 216, 255}, {149, 127, 184, 255}, {106, 149, 137, 255}, {255, 160, 102, 255}, {84, 84, 109, 255},
    /*accent*/ {149, 127, 184, 255},
};
static const EditorPalette kPaletteOnedark = {
    "one-dark",
    {40, 44, 52, 255}, {171, 178, 191, 255}, {224, 108, 117, 255}, {152, 195, 121, 255}, {229, 192, 123, 255},
    {97, 175, 239, 255}, {198, 120, 221, 255}, {86, 182, 194, 255}, {209, 154, 102, 255}, {62, 68, 81, 255},
    /*accent*/ {97, 175, 239, 255},
};
static const EditorPalette kPaletteOneLight = {
    "one-light",
    {250, 250, 250, 255}, {56, 58, 66, 255}, {228, 86, 73, 255}, {80, 161, 79, 255}, {193, 132, 1, 255},
    {64, 120, 242, 255}, {166, 38, 164, 255}, {1, 132, 188, 255}, {152, 104, 1, 255}, {211, 211, 211, 255},
    /*accent*/ {166, 38, 164, 255},
};
static const EditorPalette kPaletteSolarizedDark = {
    "solarized-dark",
    {0, 43, 54, 255}, {131, 148, 150, 255}, {220, 50, 47, 255}, {133, 153, 0, 255}, {181, 137, 0, 255},
    {38, 139, 210, 255}, {108, 113, 196, 255}, {42, 161, 152, 255}, {203, 75, 22, 255}, {88, 110, 117, 255},
    /*accent*/ {181, 137, 0, 255},
};
static const EditorPalette kPaletteSolarizedLight = {
    "solarized-light",
    {253, 246, 227, 255}, {101, 123, 131, 255}, {220, 50, 47, 255}, {133, 153, 0, 255}, {181, 137, 0, 255},
    {38, 139, 210, 255}, {108, 113, 196, 255}, {42, 161, 152, 255}, {203, 75, 22, 255}, {147, 161, 161, 255},
    /*accent*/ {42, 161, 152, 255},
};
// The remaining palettes below close out full parity with mep.nvim/lua/
// mep/theme/palettes.lua's 28-entry set (every name in that file's
// `M.palettes` table now has a same-named, same-hex-value counterpart
// here) -- `one-dark`/`onedark` above was also renamed to match that
// file's hyphenated name exactly.
static const EditorPalette kPaletteNordLight = {
    "nord-light",
    {236, 239, 244, 255}, {46, 52, 64, 255}, {191, 97, 106, 255}, {163, 190, 140, 255}, {235, 203, 139, 255},
    {94, 129, 172, 255}, {180, 142, 173, 255}, {136, 192, 208, 255}, {208, 135, 112, 255}, {216, 222, 233, 255},
    /*accent*/ {94, 129, 172, 255},
};
static const EditorPalette kPaletteTokyoNight = {
    "tokyo-night",
    {26, 27, 38, 255}, {192, 202, 245, 255}, {247, 118, 142, 255}, {158, 206, 106, 255}, {224, 175, 104, 255},
    {122, 162, 247, 255}, {187, 154, 247, 255}, {125, 207, 255, 255}, {255, 158, 100, 255}, {65, 72, 104, 255},
    /*accent*/ {122, 162, 247, 255},
};
static const EditorPalette kPaletteRosePine = {
    "rose-pine",
    {25, 23, 36, 255}, {224, 222, 244, 255}, {235, 111, 146, 255}, {49, 116, 143, 255}, {246, 193, 119, 255},
    {156, 207, 216, 255}, {196, 167, 231, 255}, {156, 207, 216, 255}, {235, 188, 186, 255}, {64, 61, 82, 255},
    /*accent*/ {196, 167, 231, 255},
};
static const EditorPalette kPaletteRosePineDawn = {
    "rose-pine-dawn",
    {250, 244, 237, 255}, {87, 82, 121, 255}, {180, 99, 122, 255}, {40, 105, 131, 255}, {234, 157, 52, 255},
    {86, 148, 159, 255}, {144, 122, 169, 255}, {86, 148, 159, 255}, {215, 130, 126, 255}, {223, 218, 217, 255},
    /*accent*/ {215, 130, 126, 255},
};
static const EditorPalette kPaletteMonokai = {
    "monokai",
    {39, 40, 34, 255}, {248, 248, 242, 255}, {249, 38, 114, 255}, {166, 226, 46, 255}, {230, 219, 116, 255},
    {102, 217, 239, 255}, {174, 129, 255, 255}, {102, 217, 239, 255}, {253, 151, 31, 255}, {73, 72, 62, 255},
    /*accent*/ {166, 226, 46, 255},
};
static const EditorPalette kPaletteAyuDark = {
    "ayu-dark",
    {10, 14, 20, 255}, {179, 177, 173, 255}, {255, 51, 51, 255}, {194, 217, 76, 255}, {255, 180, 84, 255},
    {89, 194, 255, 255}, {210, 166, 255, 255}, {149, 230, 203, 255}, {255, 143, 64, 255}, {19, 23, 33, 255},
    /*accent*/ {255, 143, 64, 255},
};
static const EditorPalette kPaletteAyuMirage = {
    "ayu-mirage",
    {33, 39, 51, 255}, {217, 215, 206, 255}, {255, 51, 51, 255}, {187, 230, 126, 255}, {255, 196, 76, 255},
    {128, 212, 255, 255}, {212, 191, 255, 255}, {92, 207, 230, 255}, {255, 174, 87, 255}, {61, 71, 81, 255},
    /*accent*/ {255, 196, 76, 255},
};
static const EditorPalette kPaletteGithubDark = {
    "github-dark",
    {13, 17, 23, 255}, {201, 209, 217, 255}, {255, 123, 114, 255}, {63, 185, 80, 255}, {210, 153, 34, 255},
    {88, 166, 255, 255}, {210, 168, 255, 255}, {57, 197, 207, 255}, {255, 166, 87, 255}, {48, 54, 61, 255},
    /*accent*/ {88, 166, 255, 255},
};
static const EditorPalette kPaletteGithubLight = {
    "github-light",
    {255, 255, 255, 255}, {36, 41, 47, 255}, {207, 34, 46, 255}, {26, 127, 55, 255}, {154, 103, 0, 255},
    {9, 105, 218, 255}, {130, 80, 223, 255}, {27, 124, 131, 255}, {149, 56, 0, 255}, {208, 215, 222, 255},
    /*accent*/ {9, 105, 218, 255},
};
static const EditorPalette kPaletteNightfox = {
    "nightfox",
    {19, 26, 36, 255}, {205, 206, 207, 255}, {201, 79, 109, 255}, {129, 178, 154, 255}, {219, 192, 116, 255},
    {113, 156, 214, 255}, {157, 121, 214, 255}, {99, 205, 207, 255}, {244, 162, 97, 255}, {43, 59, 81, 255},
    /*accent*/ {99, 205, 207, 255},
};
static const EditorPalette kPaletteHorizon = {
    "horizon",
    {28, 30, 38, 255}, {213, 216, 218, 255}, {233, 86, 120, 255}, {9, 247, 160, 255}, {250, 183, 149, 255},
    {37, 176, 188, 255}, {184, 119, 219, 255}, {33, 191, 194, 255}, {240, 148, 131, 255}, {46, 48, 62, 255},
    /*accent*/ {233, 86, 120, 255},
};
static const EditorPalette kPaletteZenburn = {
    "zenburn",
    {63, 63, 63, 255}, {220, 220, 204, 255}, {204, 147, 147, 255}, {127, 159, 127, 255}, {240, 223, 175, 255},
    {140, 176, 211, 255}, {220, 140, 195, 255}, {147, 224, 227, 255}, {223, 175, 143, 255}, {95, 95, 95, 255},
    /*accent*/ {240, 223, 175, 255},
};
static const EditorPalette kPaletteSynthwave84 = {
    "synthwave84",
    {38, 35, 53, 255}, {255, 255, 255, 255}, {254, 68, 80, 255}, {114, 241, 184, 255}, {254, 222, 93, 255},
    {46, 226, 250, 255}, {255, 126, 219, 255}, {54, 249, 246, 255}, {255, 139, 57, 255}, {64, 61, 78, 255},
    /*accent*/ {255, 126, 219, 255},
};
static const EditorPalette kPaletteOxocarbonDark = {
    "oxocarbon-dark",
    {22, 22, 22, 255}, {242, 244, 248, 255}, {238, 83, 150, 255}, {66, 190, 101, 255}, {255, 126, 182, 255},
    {120, 169, 255, 255}, {190, 149, 255, 255}, {61, 219, 217, 255}, {255, 126, 182, 255}, {57, 57, 57, 255},
    /*accent*/ {190, 149, 255, 255},
};
static const EditorPalette kPaletteOxocarbonLight = {
    "oxocarbon-light",
    {242, 244, 248, 255}, {22, 22, 22, 255}, {238, 83, 150, 255}, {66, 190, 101, 255}, {255, 171, 145, 255},
    {15, 98, 254, 255}, {103, 58, 183, 255}, {8, 189, 186, 255}, {255, 111, 0, 255}, {82, 82, 82, 255},
    /*accent*/ {15, 98, 254, 255},
};
// JetBrains IntelliJ IDEA's default dark scheme (Darcula), not part of
// mep.nvim's ported set -- added on request. Colors are Darcula's actual
// syntax-highlighting hex values (background/foreground/keyword/string/
// number/class-name/instance-field), same as every palette above.
static const EditorPalette kPaletteIntellij = {
    "intellij",
    {43, 43, 43, 255}, {169, 183, 198, 255}, {255, 107, 104, 255}, {106, 135, 89, 255}, {255, 198, 109, 255},
    {104, 151, 187, 255}, {152, 118, 170, 255}, {82, 153, 145, 255}, {204, 120, 50, 255}, {50, 50, 50, 255},
    /*accent*/ {204, 120, 50, 255},
};

// Past mep.nvim's own set: more real, published colorschemes in the same
// ported-hex-values shape as the block above (same `border` = the scheme's
// own selection/line-highlight tone, same `accent` = a copy of whichever
// role color the scheme is best known for). Ordered so each one sits next
// to the family it belongs to where it completes one (tokyonight's day,
// ayu's light, rose-pine's moon, kanagawa's dragon/lotus, github's dimmed)
// and roughly popularity-first after that.
static const EditorPalette kPaletteTokyonightDay = {
    "tokyonight-day",
    {225, 226, 231, 255}, {55, 96, 191, 255}, {245, 42, 101, 255}, {88, 117, 57, 255}, {140, 108, 62, 255},
    {46, 125, 233, 255}, {152, 84, 241, 255}, {0, 113, 151, 255}, {177, 92, 0, 255}, {196, 200, 218, 255},
    /*accent*/ {46, 125, 233, 255},
};
static const EditorPalette kPaletteAyuLight = {
    "ayu-light",
    {252, 252, 252, 255}, {92, 97, 102, 255}, {240, 113, 113, 255}, {134, 179, 0, 255}, {242, 174, 73, 255},
    {57, 158, 230, 255}, {163, 122, 204, 255}, {76, 191, 153, 255}, {250, 141, 62, 255}, {231, 232, 233, 255},
    /*accent*/ {250, 141, 62, 255},
};
static const EditorPalette kPaletteRosePineMoon = {
    "rose-pine-moon",
    {35, 33, 54, 255}, {224, 222, 244, 255}, {235, 111, 146, 255}, {62, 143, 176, 255}, {246, 193, 119, 255},
    {156, 207, 216, 255}, {196, 167, 231, 255}, {156, 207, 216, 255}, {234, 154, 151, 255}, {68, 65, 90, 255},
    /*accent*/ {196, 167, 231, 255},
};
static const EditorPalette kPaletteKanagawaDragon = {
    "kanagawa-dragon",
    {24, 22, 22, 255}, {197, 201, 197, 255}, {196, 116, 110, 255}, {138, 154, 123, 255}, {196, 178, 138, 255},
    {139, 164, 176, 255}, {162, 146, 163, 255}, {142, 164, 162, 255}, {182, 146, 123, 255}, {40, 39, 39, 255},
    /*accent*/ {139, 164, 176, 255},
};
static const EditorPalette kPaletteKanagawaLotus = {
    "kanagawa-lotus",
    {242, 236, 188, 255}, {84, 84, 100, 255}, {200, 64, 83, 255}, {111, 137, 78, 255}, {119, 113, 63, 255},
    {77, 105, 155, 255}, {179, 91, 121, 255}, {89, 123, 117, 255}, {204, 109, 0, 255}, {229, 221, 176, 255},
    /*accent*/ {77, 105, 155, 255},
};
static const EditorPalette kPaletteGithubDarkDimmed = {
    "github-dark-dimmed",
    {34, 39, 46, 255}, {173, 186, 199, 255}, {244, 112, 103, 255}, {87, 171, 90, 255}, {218, 170, 63, 255},
    {83, 155, 245, 255}, {176, 131, 240, 255}, {57, 197, 207, 255}, {224, 130, 61, 255}, {68, 76, 86, 255},
    /*accent*/ {83, 155, 245, 255},
};
static const EditorPalette kPaletteNightOwl = {
    "night-owl",
    {1, 22, 39, 255}, {214, 222, 235, 255}, {239, 83, 80, 255}, {173, 219, 103, 255}, {236, 196, 141, 255},
    {130, 170, 255, 255}, {199, 146, 234, 255}, {33, 199, 168, 255}, {247, 140, 108, 255}, {29, 59, 83, 255},
    /*accent*/ {130, 170, 255, 255},
};
static const EditorPalette kPaletteMaterialPalenight = {
    "material-palenight",
    {41, 45, 62, 255}, {166, 172, 205, 255}, {240, 113, 120, 255}, {195, 232, 141, 255}, {255, 203, 107, 255},
    {130, 170, 255, 255}, {199, 146, 234, 255}, {137, 221, 255, 255}, {247, 140, 108, 255}, {68, 66, 103, 255},
    /*accent*/ {199, 146, 234, 255},
};
static const EditorPalette kPaletteMaterialDarker = {
    "material-darker",
    {33, 33, 33, 255}, {238, 255, 255, 255}, {240, 113, 120, 255}, {195, 232, 141, 255}, {255, 203, 107, 255},
    {130, 170, 255, 255}, {199, 146, 234, 255}, {137, 221, 255, 255}, {247, 140, 108, 255}, {66, 66, 66, 255},
    /*accent*/ {137, 221, 255, 255},
};
static const EditorPalette kPaletteNightfly = {
    "nightfly",
    {1, 22, 39, 255}, {195, 204, 220, 255}, {252, 81, 78, 255}, {161, 205, 94, 255}, {227, 209, 138, 255},
    {130, 170, 255, 255}, {174, 129, 255, 255}, {127, 219, 202, 255}, {247, 140, 108, 255}, {29, 59, 83, 255},
    /*accent*/ {130, 170, 255, 255},
};
static const EditorPalette kPaletteMoonfly = {
    "moonfly",
    {8, 8, 8, 255}, {189, 189, 189, 255}, {255, 84, 84, 255}, {140, 200, 95, 255}, {227, 199, 138, 255},
    {128, 160, 255, 255}, {207, 135, 232, 255}, {121, 218, 200, 255}, {222, 147, 95, 255}, {50, 52, 55, 255},
    /*accent*/ {128, 160, 255, 255},
};
static const EditorPalette kPaletteOceanicNext = {
    "oceanic-next",
    {27, 43, 52, 255}, {205, 211, 222, 255}, {236, 95, 103, 255}, {153, 199, 148, 255}, {250, 200, 99, 255},
    {102, 153, 204, 255}, {197, 148, 197, 255}, {95, 179, 179, 255}, {249, 145, 87, 255}, {52, 61, 70, 255},
    /*accent*/ {102, 153, 204, 255},
};
static const EditorPalette kPaletteIcebergDark = {
    "iceberg-dark",
    {22, 24, 33, 255}, {198, 200, 209, 255}, {226, 120, 120, 255}, {180, 190, 130, 255}, {226, 164, 120, 255},
    {132, 160, 198, 255}, {160, 147, 199, 255}, {137, 184, 194, 255}, {226, 164, 120, 255}, {58, 63, 75, 255},
    /*accent*/ {132, 160, 198, 255},
};
static const EditorPalette kPaletteIcebergLight = {
    "iceberg-light",
    {232, 233, 236, 255}, {51, 55, 76, 255}, {204, 81, 122, 255}, {102, 142, 61, 255}, {197, 115, 57, 255},
    {45, 83, 158, 255}, {119, 89, 180, 255}, {63, 131, 166, 255}, {197, 115, 57, 255}, {202, 208, 222, 255},
    /*accent*/ {45, 83, 158, 255},
};
static const EditorPalette kPaletteMelange = {
    "melange",
    {41, 37, 34, 255}, {236, 225, 215, 255}, {212, 119, 102, 255}, {133, 182, 149, 255}, {235, 192, 109, 255},
    {163, 169, 206, 255}, {207, 155, 194, 255}, {137, 179, 182, 255}, {228, 155, 93, 255}, {64, 58, 54, 255},
    /*accent*/ {235, 192, 109, 255},
};
static const EditorPalette kPaletteGruvboxMaterial = {
    "gruvbox-material",
    {40, 40, 40, 255}, {212, 190, 152, 255}, {234, 105, 98, 255}, {169, 182, 101, 255}, {216, 166, 87, 255},
    {125, 174, 163, 255}, {211, 134, 155, 255}, {137, 180, 130, 255}, {231, 138, 78, 255}, {91, 83, 77, 255},
    /*accent*/ {231, 138, 78, 255},
};
static const EditorPalette kPaletteSonokai = {
    "sonokai",
    {44, 46, 52, 255}, {226, 226, 227, 255}, {252, 93, 124, 255}, {158, 208, 114, 255}, {231, 198, 100, 255},
    {118, 204, 224, 255}, {179, 157, 243, 255}, {133, 211, 242, 255}, {243, 150, 96, 255}, {127, 132, 144, 255},
    /*accent*/ {158, 208, 114, 255},
};
static const EditorPalette kPaletteSrcery = {
    "srcery",
    {28, 27, 25, 255}, {252, 232, 195, 255}, {239, 47, 39, 255}, {81, 159, 80, 255}, {251, 184, 41, 255},
    {44, 120, 191, 255}, {224, 44, 109, 255}, {10, 174, 179, 255}, {255, 95, 0, 255}, {145, 129, 117, 255},
    /*accent*/ {255, 95, 0, 255},
};
static const EditorPalette kPaletteJellybeans = {
    "jellybeans",
    {21, 21, 21, 255}, {232, 232, 211, 255}, {207, 106, 76, 255}, {153, 173, 106, 255}, {250, 208, 122, 255},
    {129, 151, 191, 255}, {198, 182, 238, 255}, {143, 191, 220, 255}, {232, 125, 62, 255}, {64, 60, 65, 255},
    /*accent*/ {250, 208, 122, 255},
};
static const EditorPalette kPaletteTomorrowNight = {
    "tomorrow-night",
    {29, 31, 33, 255}, {197, 200, 198, 255}, {204, 102, 102, 255}, {181, 189, 104, 255}, {240, 198, 116, 255},
    {129, 162, 190, 255}, {178, 148, 187, 255}, {138, 190, 183, 255}, {222, 147, 95, 255}, {55, 59, 65, 255},
    /*accent*/ {129, 162, 190, 255},
};
static const EditorPalette kPaletteCobalt2 = {
    "cobalt2",
    {25, 53, 73, 255}, {255, 255, 255, 255}, {255, 98, 140, 255}, {58, 217, 0, 255}, {255, 198, 0, 255},
    {0, 136, 255, 255}, {251, 148, 255, 255}, {128, 252, 255, 255}, {255, 157, 0, 255}, {31, 70, 98, 255},
    /*accent*/ {255, 198, 0, 255},
};
static const EditorPalette kPaletteFlexokiDark = {
    "flexoki-dark",
    {16, 15, 15, 255}, {206, 205, 195, 255}, {209, 77, 65, 255}, {135, 154, 57, 255}, {208, 162, 21, 255},
    {67, 133, 190, 255}, {139, 126, 200, 255}, {58, 169, 159, 255}, {218, 112, 44, 255}, {64, 62, 60, 255},
    /*accent*/ {218, 112, 44, 255},
};
static const EditorPalette kPaletteFlexokiLight = {
    "flexoki-light",
    {255, 252, 240, 255}, {16, 15, 15, 255}, {175, 48, 41, 255}, {102, 128, 11, 255}, {173, 131, 1, 255},
    {32, 94, 166, 255}, {94, 64, 157, 255}, {36, 131, 123, 255}, {188, 82, 21, 255}, {230, 228, 217, 255},
    /*accent*/ {188, 82, 21, 255},
};
static const EditorPalette kPaletteModusVivendi = {
    "modus-vivendi",
    {0, 0, 0, 255}, {255, 255, 255, 255}, {255, 128, 89, 255}, {68, 188, 68, 255}, {208, 188, 0, 255},
    {47, 175, 255, 255}, {254, 172, 208, 255}, {0, 211, 208, 255}, {239, 139, 80, 255}, {83, 83, 83, 255},
    /*accent*/ {47, 175, 255, 255},
};
static const EditorPalette kPaletteModusOperandi = {
    "modus-operandi",
    {255, 255, 255, 255}, {0, 0, 0, 255}, {166, 0, 0, 255}, {0, 104, 0, 255}, {111, 85, 0, 255},
    {0, 49, 169, 255}, {114, 16, 69, 255}, {0, 94, 139, 255}, {168, 82, 0, 255}, {215, 215, 215, 255},
    /*accent*/ {0, 49, 169, 255},
};
static const EditorPalette kPaletteVscodeDark = {
    "vscode-dark",
    {30, 30, 30, 255}, {212, 212, 212, 255}, {244, 71, 71, 255}, {106, 153, 85, 255}, {220, 220, 170, 255},
    {86, 156, 214, 255}, {197, 134, 192, 255}, {78, 201, 176, 255}, {206, 145, 120, 255}, {62, 62, 66, 255},
    /*accent*/ {86, 156, 214, 255},
};
static const EditorPalette kPaletteApprentice = {
    "apprentice",
    {38, 38, 38, 255}, {188, 188, 188, 255}, {175, 95, 95, 255}, {95, 135, 95, 255}, {255, 255, 175, 255},
    {95, 135, 175, 255}, {135, 135, 175, 255}, {95, 135, 135, 255}, {255, 135, 0, 255}, {68, 68, 68, 255},
    /*accent*/ {95, 135, 175, 255},
};
static const EditorPalette kPaletteTerafox = {
    "terafox",
    {21, 37, 40, 255}, {230, 234, 234, 255}, {232, 92, 81, 255}, {122, 164, 161, 255}, {253, 164, 127, 255},
    {90, 147, 170, 255}, {173, 92, 124, 255}, {161, 205, 216, 255}, {255, 131, 73, 255}, {41, 62, 64, 255},
    /*accent*/ {90, 147, 170, 255},
};

// Every registered palette, in the order the :colorscheme picker lists them.
// Single source of truth: both FindEditorPalette (name lookup) and
// ed_theme_names (the picker's list) read this one table, so adding a
// theme means adding its EditorPalette above and one entry here -- there is no
// second list to keep in sync.
static const EditorPalette *const kAllPalettes[] = {
    &kPaletteMepDark, &kPaletteGruvboxDark, &kPaletteNord, &kPaletteGruvboxLight, &kPaletteDracula,
    &kPaletteTokyonightStorm, &kPaletteTokyonightNight, &kPaletteTokyonightMoon, &kPaletteCatppuccinMocha,
    &kPaletteCatppuccinMacchiato, &kPaletteCatppuccinFrappe, &kPaletteCatppuccinLatte, &kPaletteEverforestDark,
    &kPaletteEverforestLight, &kPaletteKanagawa, &kPaletteOnedark, &kPaletteOneLight, &kPaletteSolarizedDark,
    &kPaletteSolarizedLight, &kPaletteNordLight, &kPaletteTokyoNight, &kPaletteRosePine, &kPaletteRosePineDawn,
    &kPaletteMonokai, &kPaletteAyuDark, &kPaletteAyuMirage, &kPaletteGithubDark, &kPaletteGithubLight,
    &kPaletteNightfox, &kPaletteHorizon, &kPaletteZenburn, &kPaletteSynthwave84, &kPaletteOxocarbonDark,
    &kPaletteOxocarbonLight, &kPaletteTokyonightDay, &kPaletteAyuLight, &kPaletteRosePineMoon,
    &kPaletteKanagawaDragon, &kPaletteKanagawaLotus, &kPaletteGithubDarkDimmed, &kPaletteNightOwl,
    &kPaletteMaterialPalenight, &kPaletteMaterialDarker, &kPaletteNightfly, &kPaletteMoonfly, &kPaletteOceanicNext,
    &kPaletteIcebergDark, &kPaletteIcebergLight, &kPaletteMelange, &kPaletteGruvboxMaterial, &kPaletteSonokai,
    &kPaletteSrcery, &kPaletteJellybeans, &kPaletteTomorrowNight, &kPaletteCobalt2, &kPaletteFlexokiDark,
    &kPaletteFlexokiLight, &kPaletteModusVivendi, &kPaletteModusOperandi, &kPaletteVscodeDark, &kPaletteApprentice,
    &kPaletteTerafox, &kPaletteIntellij,
};

/**
 * @brief Looks up a registered color palette by name.
 * @param name The palette name to search for (e.g. "gruvbox-dark").
 * @return A pointer to the matching EditorPalette, or nullptr if no palette has that name.
 */
size_t editor_theme_count(void) { return sizeof kAllPalettes / sizeof kAllPalettes[0]; }

const EditorPalette *editor_theme_at(size_t index) {
    return index < editor_theme_count() ? kAllPalettes[index] : NULL;
}

const EditorPalette *editor_theme_find(StrView name) {
    for (size_t i = 0; i < editor_theme_count(); i++)
        if (sv_eq_cstr(name, kAllPalettes[i]->name)) return kAllPalettes[i];
    return NULL;
}

// Expands a compact 11-color palette into every named highlight group the UI's
// chrome rendering and ResolveHlGroup's decoration-color fallback target --
// mirrors mep.nvim's palette-to-highlight-group renderer, scoped to the
// groups mep actually has consumers for today (grows as more land).
/**
 * @brief Expands a compact 11-color palette into the full set of named highlight groups used by the UI.
 * @param p The source palette to expand.
 * @return A map from highlight-group name to resolved ThemeColor.
 */
static void put_color(StrMap *groups, StrView name, ThemeColor color) {
    *(ThemeColor *)strmap_put(groups, name, NULL) = color;
}

static void build_highlight_groups(const EditorPalette *p, StrMap *groups) {
    // Base roles -- also what ResolveHlGroup's substring fallback reads
    // for arbitrary un-migrated hl_group names (e.g. "MepGitAdd").
    put_color(groups, SV_LIT("Normal"), p->fg);
    put_color(groups, SV_LIT("NormalBg"), p->bg);
    put_color(groups, SV_LIT("Red"), p->red);
    put_color(groups, SV_LIT("Green"), p->green);
    put_color(groups, SV_LIT("Yellow"), p->yellow);
    put_color(groups, SV_LIT("Blue"), p->blue);
    put_color(groups, SV_LIT("Purple"), p->purple);
    put_color(groups, SV_LIT("Cyan"), p->cyan);
    put_color(groups, SV_LIT("Orange"), p->orange);
    put_color(groups, SV_LIT("Border"), p->border);
    // Diagnostics/git/notify, matching the exact names those consumers use.
    put_color(groups, SV_LIT("Error"), p->red);
    put_color(groups, SV_LIT("Warn"), p->yellow);
    put_color(groups, SV_LIT("Info"), p->blue);
    put_color(groups, SV_LIT("Hint"), p->blue);
    // Spell checker (kBuiltinSpell): a misspelling underlines Red, a
    // lowercase-where-capitalization-is-expected/rare word Yellow, matching
    // vim's SpellBad/SpellCap/SpellRare highlight-group convention.
    put_color(groups, SV_LIT("SpellBad"), p->red);
    put_color(groups, SV_LIT("SpellCap"), p->yellow);
    put_color(groups, SV_LIT("SpellRare"), p->yellow);
    put_color(groups, SV_LIT("Debug"), dim_text(p->fg, p->bg, 0.55f, kSecondaryTextContrast));
    put_color(groups, SV_LIT("Add"), p->green);
    put_color(groups, SV_LIT("Delete"), p->red);
    put_color(groups, SV_LIT("Change"), p->yellow);
    // Secondary *text*, so it fades from p->fg rather than reusing p->border.
    // Border is a structural color -- "pane and panel edges" (help/themes.org)
    // -- which most palettes deliberately pin a few levels off p->bg; as text
    // that is not merely dim but actively pixelated, because the glyph
    // antialiasing ramp has nowhere to land (see dim_text's comment). Across
    // the shipped palettes p->border averaged ~1.6:1 against p->bg and bottomed
    // out at 1.08:1 (ayu-dark), i.e. all but invisible.
    put_color(groups, SV_LIT("Comment"), dim_text(p->fg, p->bg, 0.55f, kSecondaryTextContrast));
    // Chrome. Everything that marks "the active/selected one" (pane
    // header, workspace pill, sidebar tab, picker title/selection, menu
    // hover) tints from p->accent -- the scheme's own signature color --
    // rather than p->blue, so the chrome varies across themes the way the
    // syntax colors already do. Visual/ModeNormal/Info stay on p->blue:
    // they sit over code text where a yellow or green accent would fight
    // the syntax highlighting.
    put_color(groups, SV_LIT("StatusLine"), lighten(p->bg, 15));
    put_color(groups, SV_LIT("StatusLineFg"), p->fg);
    put_color(groups, SV_LIT("MenuBar"), lighten(p->bg, 10));
    put_color(groups, SV_LIT("MenuBarFg"), p->fg);
    put_color(groups, SV_LIT("MenuHighlight"), mix(p->accent, p->bg, 0.55f));
    put_color(groups, SV_LIT("TabBar"), darken(p->bg, 5));
    put_color(groups, SV_LIT("TabActive"), mix(p->accent, p->bg, 0.55f));
    put_color(groups, SV_LIT("TabInactive"), lighten(p->bg, 5));
    // WORKSPACES_PLAN.md Phase 8: the `[project] [ws1] [ws2*]` labels. Text,
    // not glyph fills, so the inactive one needs to stay legible (a muted
    // fg) where TabInactive's near-bg tint only works for circle outlines.
    put_color(groups, SV_LIT("ProjectLabel"), mix(p->accent, p->fg, 0.4f));
    put_color(groups, SV_LIT("WorkspaceActive"), p->fg);
    put_color(groups, SV_LIT("WorkspaceActiveBg"), mix(p->accent, p->bg, 0.55f));
    put_color(groups, SV_LIT("WorkspaceInactive"), mix(p->fg, p->bg, 0.5f));
    // The active pane's outline matches the active pane header exactly.
    // Both use the accent toned toward the background, so the border does
    // not become brighter in dark themes or darker in light ones.
    put_color(groups, SV_LIT("BorderActive"), mix(p->accent, p->bg, 0.55f));
    put_color(groups, SV_LIT("BorderInactive"), p->border);
    put_color(groups, SV_LIT("CursorLine"), lighten(p->bg, 8));
    put_color(groups, SV_LIT("Visual"), mix(p->blue, p->bg, 0.35f));
    // The status bar's active-todo chip (kBuiltinActivityBar's Todo
    // sidebar clock, the status line in pure_c/ui_layout.c): green while a todo
    // is clocked in, red while none is -- toned toward the background so
    // StatusLineFg stays legible on top of either.
    put_color(groups, SV_LIT("TodoActive"), mix(p->green, p->bg, 0.3f));
    put_color(groups, SV_LIT("TodoInactive"), mix(p->red, p->bg, 0.3f));
    // Pomodoro chip (the status line, pure_c/ui_layout.c, docked left of the
    // Todo chip): idle/gray, work/orange, break/cyan -- same "toned
    // toward background" treatment as the Todo chip above.
    put_color(groups, SV_LIT("PomodoroIdle"), mix(p->fg, p->bg, 0.5f));
    put_color(groups, SV_LIT("PomodoroWork"), mix(p->orange, p->bg, 0.3f));
    put_color(groups, SV_LIT("PomodoroBreak"), mix(p->cyan, p->bg, 0.3f));
    // Direnv chip (the status line, pure_c/ui_layout.c, docked left of
    // Pomodoro): green while the active project's .envrc is loaded into
    // this process, gray (PomodoroIdle's own "nothing going on" tone,
    // not red -- direnv being off isn't an error state the way no active
    // todo arguably is) otherwise.
    put_color(groups, SV_LIT("DirenvActive"), mix(p->green, p->bg, 0.3f));
    put_color(groups, SV_LIT("DirenvInactive"), mix(p->fg, p->bg, 0.5f));
    // YouTube now-playing pill (the status line, pure_c/ui_layout.c, docked
    // left of Direnv): red while a track is running -- the same Red the
    // player pane's own progress bar fills with -- and the idle gray
    // above once it is paused or finished.
    put_color(groups, SV_LIT("YoutubePlaying"), mix(p->red, p->bg, 0.3f));
    put_color(groups, SV_LIT("YoutubePaused"), mix(p->fg, p->bg, 0.5f));
    // The :Mail pane (pure_c/editor_mail_*.c): unread rows in full foreground
    // (and bold), senders blue, dates and read mail muted, the N/*
    // markers in the theme's attention colours.
    put_color(groups, SV_LIT("MailUnread"), p->fg);
    put_color(groups, SV_LIT("MailSender"), p->blue);
    put_color(groups, SV_LIT("MailDate"), dim_text(p->fg, p->bg, 0.55f, kSecondaryTextContrast));
    put_color(groups, SV_LIT("MailRead"), mix(p->fg, p->bg, 0.25f));
    put_color(groups, SV_LIT("MailNew"), p->cyan);
    put_color(groups, SV_LIT("MailFlagged"), p->yellow);
    put_color(groups, SV_LIT("MailTitle"), p->purple);
    put_color(groups, SV_LIT("MailHeader"), p->orange);
    put_color(groups, SV_LIT("MailQuote"), mix(p->green, p->bg, 0.25f));
    // Status bar's mode chip (the status line, pure_c/ui_layout.c): a filled
    // badge colored by editing mode, toned toward the background the same
    // way as the Todo chip above so StatusLineFg text stays legible on top.
    put_color(groups, SV_LIT("ModeNormal"), mix(p->blue, p->bg, 0.35f));
    put_color(groups, SV_LIT("ModeInsert"), mix(p->green, p->bg, 0.35f));
    put_color(groups, SV_LIT("ModeReplace"), mix(p->red, p->bg, 0.35f));
    put_color(groups, SV_LIT("ModeVisual"), mix(p->purple, p->bg, 0.35f));
    put_color(groups, SV_LIT("ModeCommand"), mix(p->yellow, p->bg, 0.35f));
    put_color(groups, SV_LIT("ModeOther"), mix(p->cyan, p->bg, 0.35f));
    put_color(groups, SV_LIT("ModePdfNav"), mix(p->orange, p->bg, 0.35f));
    // incsearch's live match preview (Phase 4 stretch item) -- a span
    // recolor via the plain Decoration/hl_group pipeline (see
    // ed_update_inc_search), so it wants to read as "found" against
    // either theme rather than blend in like Visual's selection tint does.
    put_color(groups, SV_LIT("IncSearch"), mix(p->orange, p->fg, 0.5f));
    // Gutter line numbers are text too, and want the same treatment as
    // Comment above -- dimmer than Normal, but never faded so far into p->bg
    // that the digits stair-step. Kept a touch dimmer than Comment (the
    // gutter should recede further than inline prose) but on the same floor.
    put_color(groups, SV_LIT("LineNr"), dim_text(p->fg, p->bg, 0.6f, kSecondaryTextContrast));
    put_color(groups, SV_LIT("FloatBg"), lighten(p->bg, 5));
    put_color(groups, SV_LIT("FloatBorder"), p->border);
    put_color(groups, SV_LIT("Overlay"), (ThemeColor){0, 0, 0, 140});
    put_color(groups, SV_LIT("Sidebar"), lighten(p->bg, 5));
    put_color(groups, SV_LIT("SidebarBorder"), p->border);
    put_color(groups, SV_LIT("SidebarTitle"), mix(p->accent, p->fg, 0.4f));
    put_color(groups, SV_LIT("Picker"), lighten(p->bg, 5));
    put_color(groups, SV_LIT("PickerBorder"), p->border);
    put_color(groups, SV_LIT("PickerTitle"), mix(p->accent, p->fg, 0.4f));
    put_color(groups, SV_LIT("PickerSelected"), mix(p->accent, p->bg, 0.45f));
    // Office (docx/odt WYSIWYG) pane's own chrome -- kept as its own small
    // group of names, rather than reusing e.g. TabActive/Visual for the
    // page/active-button fill the way the pane's toolbar briefly hardcoded
    // a fixed light palette, so :colorscheme still governs it like
    // everything else. "Accent" is deliberately the palette's raw accent
    // (not blended toward bg/fg like MenuHighlight/Visual already are) so
    // an active toolbar/format-panel control reads clearly as "the accent
    // color" against any theme; "AccentTint" is that same color blended
    // toward the current bg for its active-state fill, so the tint stays
    // subtle in both light and dark palettes instead of a fixed pastel
    // that would glow against a dark one.
    put_color(groups, SV_LIT("Accent"), p->accent);
    put_color(groups, SV_LIT("AccentTint"), mix(p->accent, p->bg, 0.18f));
    // A closed fold's summary row. It used to borrow CursorLine, which
    // says "the line the cursor is on" -- not "there are forty hidden
    // lines behind this one", and indistinguishable from the real
    // cursorline the moment the cursor sat there. These are a band with a
    // trace of the accent in it, a bright accent rule down the row's left
    // edge, and a secondary foreground for the "N lines" count that
    // follows the summary text. All derived from the palette, so a fold
    // reads the same way in every theme.
    put_color(groups, SV_LIT("Folded"), mix(p->accent, p->bg, 0.86f));
    put_color(groups, SV_LIT("FoldedEdge"), mix(p->accent, p->bg, 0.25f));
    put_color(groups, SV_LIT("FoldedCount"), dim_text(p->fg, p->bg, 0.5f, kSecondaryTextContrast));
    // A dimmer foreground than Normal for secondary text (word/page count,
    // placeholder text, inert rail icons) -- the same role Comment fills for
    // syntax comments, and now the same derivation, so this one also stops
    // fading once it hits the readability floor instead of blending into a
    // low-contrast palette's background.
    put_color(groups, SV_LIT("MutedFg"), dim_text(p->fg, p->bg, 0.55f, kSecondaryTextContrast));
    // The page itself: lighter than the surrounding canvas/chrome in every
    // palette (light or dark) so it still reads as "a sheet of paper" set
    // against the work surface, without hardcoding an actual white.
    put_color(groups, SV_LIT("OfficePage"), lighten(p->bg, 14));
}


bool editor_theme_apply(EditorState *editor, StrView name) {
    const EditorPalette *palette = editor_theme_find(name);
    if (!palette) return false;
    StrMap groups;
    strmap_init(&groups, sizeof(ThemeColor));
    build_highlight_groups(palette, &groups);
    strmap_free(&editor->current_theme_groups_);
    editor->current_theme_groups_ = groups;
    editor->current_theme_name_ = palette->name;
    editor->theme_epoch_++;
    return true;
}

static int hex_digit(char digit) {
    if (digit >= '0' && digit <= '9') return digit - '0';
    if (digit >= 'a' && digit <= 'f') return digit - 'a' + 10;
    if (digit >= 'A' && digit <= 'F') return digit - 'A' + 10;
    return -1;
}

static bool literal_color(StrView name, ThemeColor *out) {
    if ((name.len != 7 && name.len != 9) || name.ptr[0] != '#') return false;
    unsigned char channels[4] = {0, 0, 0, 255};
    for (size_t i = 1; i < name.len; i += 2) {
        int high = hex_digit(name.ptr[i]), low = hex_digit(name.ptr[i + 1]);
        if (high < 0 || low < 0) return false;
        channels[(i - 1) / 2] = (unsigned char)(high * 16 + low);
    }
    *out = (ThemeColor){channels[0], channels[1], channels[2], channels[3]};
    return true;
}

bool editor_theme_resolve(const EditorState *editor, StrView name, ThemeColor *out) {
    if (literal_color(name, out)) return true;
    const ThemeColor *color = strmap_get(&editor->current_theme_groups_, name);
    if (!color) return false;
    *out = *color;
    return true;
}

void editor_theme_free(EditorState *editor) {
    strmap_free(&editor->current_theme_groups_);
    editor->current_theme_name_ = NULL;
}
