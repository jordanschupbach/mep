#ifndef MEP_WEB_THEME_SCRIPT_H
#define MEP_WEB_THEME_SCRIPT_H
#include "embed/web/theme.js.h"

// The script a :Browser pane's web view runs in every page and frame
// (WebView::SetTheme): it draws the page in mep's colours, the way a PDF
// or :Browse pane is drawn with theme colours on (theme_recolor.h).
//
// It runs in a block that first declares `const MEP_THEME = {...};` -- the theme as JSON:
// recolor, dark, and "#rrggbb" strings bg, fg, dim, selection, border and
// pal (red, green, yellow, blue, purple, cyan, orange) -- and run in a
// script world of its own, so the page can neither see nor undo it. Run a
// second time in the same page (a theme change), it re-themes that page.
//
// The mapping, per colour the page uses:
//   - How much ink it is: its lightness (CIE L*), read against
//     the page's own polarity -- on a light page white is paper and black
//     ink, on a dark page the other way round. So a site's own dark mode
//     (prefers-color-scheme follows mep's theme) maps just as cleanly.
//   - Paper-to-ink becomes mep's bg-to-fg. (Not in linear light, as
//     theme_recolor.h does for glyph edges: that lifts the near-white
//     panels pages are built of to a visibly grey surface.)
//   - A coloured one (a link, a button, a highlight) is pulled towards
//     the palette hue nearest its own -- all the way for text, by how
//     saturated it is for a background.
// Every element's background, text, border, outline, decoration and SVG
// fill/stroke colour is pinned to its mapped value as an !important
// inline style, its own value kept to put back. Images, video and canvas
// are left alone, and so is text over a background image.
//
// The one subtlety is inheritance: a child whose colour is inherited would
// read the parent's already-mapped colour and map it again. Elements are
// done parents first, and a colour equal to the parent's current one is
// taken to be inherited and left to follow it.
//
// Elements are re-done when the page adds them or changes their class
// (a whole subtree, since a class can restyle its descendants), and the
// whole page once more when it has loaded (late style sheets).

#ifdef __cplusplus
extern "C" {
#endif

// A macro rather than a pointer variable: the same meaning in C and C++,
// and nothing to warn about in a translation unit that does not use it.
#define kWebThemeScript kEmbed_web_theme_js

#ifdef __cplusplus
}
#endif

#endif  // MEP_WEB_THEME_SCRIPT_H
