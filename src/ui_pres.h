#ifndef MEP_UI_PRES_H
#define MEP_UI_PRES_H

// Presentation panes (a PresSession buffer: a .pptx/.odp in the WYSIWYG
// slide editor): the toolbar and colour row, the slide thumbnails, the
// canvas with the selection, its handles and the caret, and the canvas
// mouse (select, move, resize, click into text). What is drawn is laid out
// from the model each frame (ui_pres_layout_text), so the caret, the
// click-to-character mapping and the picture all come from one layout.

#include <stdbool.h>

#include "base/array.h"
#include "base/str.h"
#include "editor_pres.h"
#include "gfx/types.h"
#include "ui_math.h"

#ifdef __cplusplus
extern "C" {
#endif

// One run of a laid-out line: text in one face, size and colour.
typedef struct UiPresRun {
    Str text;  // as in the paragraph (tabs included)
    const GfxFont *font;
    float size;  // pixels
    GfxColor color;
    bool underline, strike;
    int baseline;  // +1 raised (superscript), -1 lowered
    float x, w;
    int off;  // byte offset of `text` in its paragraph
    // Maths: typeset by mep's own engine -- one unbreakable piece, drawn
    // with its alignment line on the text's baseline. Owned by the layout
    // cache; valid until the next ui_pres_layout_text call.
    const UiMathLayout *math;
} UiPresRun;
typedef ARRAY(UiPresRun) UiPresRuns;

typedef struct UiPresLine {
    UiPresRuns runs;
    int para, start, end;  // the paragraph and the bytes of it on this line
    float y, h, max_size;  // relative to the shape's top-left
    float asc;             // from the line's top to its baseline
    float x;               // where the text starts
    Str label;             // a list item's bullet or number, on its first line
    float label_x, label_size;
    GfxColor label_color;
} UiPresLine;
typedef ARRAY(UiPresLine) UiPresLines;

typedef struct UiPresLayout {
    UiPresLines lines;
} UiPresLayout;

void ui_pres_layout_free(UiPresLayout *lay);

/**
 * @brief Lays out a shape's text at `k` pixels per EMU into `out` (initialised here).
 *
 * Words wrapped to the box less its insets, lists indented, lines aligned
 * and the whole block anchored top/middle/bottom -- and, for a
 * shrink-to-fit shape, set smaller until it fits.
 */
void ui_pres_layout_text(const PresShape *sh, float k, UiPresLayout *out);

/** @brief Draws the pane: toolbar, thumbnails, canvas, footer; and handles its mouse. */
void ui_pres_draw_pane(int pane_id, int buffer_id, PresSession *sess, float x, float y, float w, float h, bool is_active);

#ifdef __cplusplus
}
#endif

#endif  // MEP_UI_PRES_H
