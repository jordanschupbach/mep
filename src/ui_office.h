#ifndef MEP_UI_OFFICE_H
#define MEP_UI_OFFICE_H

// Office (WYSIWYG .docx/.odt/.rtf) panes: font selection, word-wrap and
// format runs for the page drawing (DrawOfficeContent, ui_pane.cpp), the
// pane's left icon rail with its Outline panel and the right Format/Insert
// panel, and the scrollbar drag. The model is editor_office.h's.

#include <stdbool.h>

#include "base/array.h"
#include "base/defaults.h"
#include "editor_office.h"
#include "gfx/types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UI_OFFICE_RAIL_W 40.0f
#define UI_OFFICE_OUTLINE_W 240.0f
#define UI_OFFICE_FORMAT_W 260.0f
#define UI_OFFICE_FOOTER_H 32.0f

// One Outline-panel row: the heading paragraph and where its row was drawn.
typedef struct UiOfficeOutlineRow {
    int para;
    GfxRectangle row;
} UiOfficeOutlineRow;
typedef ARRAY(UiOfficeOutlineRow) UiOfficeOutlineRows;

// Populated by DrawPane's office branch (a full-document wrap-height scan
// -- see the comment where it's filled in) and consumed by that same
// pane's own Docs-style status footer (word/page count, zoom) right after,
// and by ui_office_update_scrollbar (scrollbar hit-testing/drag)
// later the same frame. A reused scratch struct, not a persistent one: if
// several office panes are visible (a split), each one's DrawPane call
// fills it in and fully consumes it before the next pane's call reuses it
// -- so the only cross-pane sharing is the scrollbar/
// the zoom-drag state only ever tracking whichever office pane was drawn
// last that frame, same "one active thing at a time" convention as
// g_office_dropdown_open.
typedef struct OfficeStatusInfo {
    bool valid MEP_DEFAULT(false);
    int buffer_id MEP_DEFAULT(0);
    int word_count MEP_DEFAULT(0);
    int page_estimate MEP_DEFAULT(1);
    int page_total_estimate MEP_DEFAULT(1);
    float zoom MEP_DEFAULT(1.0f);
    // Scrollbar geometry/state, screen pixels: `track` is the vertical
    // strip the thumb travels in; scroll_fraction/visible_fraction locate
    // the thumb within it (0..1, top-of-viewport / visible-height, both as
    // a fraction of the total document height).
    GfxRectangle track;
    GfxRectangle thumb;
    float scroll_fraction MEP_DEFAULT(0.0f);
    float visible_fraction MEP_DEFAULT(1.0f);
    float total_height MEP_DEFAULT(0.0f);
    // Cached layout inputs (this frame's pane width/zoom-derived values) so
    // the scrollbar can redo the same paragraph-height
    // walk DrawPane's own full-document scan does, without needing pane
    // pixel geometry of its own.
    float max_width MEP_DEFAULT(0.0f);
    float body_size MEP_DEFAULT(0.0f);
    // Scratch space for the Outline panel's two-pass row draw (position
    // first, then look up which one is "active" before redrawing that
    // row's highlight) -- cleared and repopulated fresh each time
    // ui_office_draw_side_panels draws the panel, not carried across frames.
    UiOfficeOutlineRows outline_rows;
} OfficeStatusInfo;
extern OfficeStatusInfo g_office_status;

// Which of the 12 baked fonts (3 families x 4 weight/style) a run of text
// with this format draws with -- strike-through has no dedicated glyph
// variant, drawn as an overlay line instead (see the office DrawPane
// branch), so it doesn't affect font selection.
/** @brief The baked office font matching `fmt`'s family/weight/style (a ui_globals.h global). */
GfxFont *ui_office_font_for(const DocFormat *fmt);

// Body-text-relative size multiplier for a paragraph's heading level (0 =
// body). v1 simplification: a handful of fixed ratios, not a real style
// cascade (see office_doc.h's own exclusion list).
float ui_office_heading_multiplier(int heading_level);

// Greedy word-wrap: tokenize into maximal non-whitespace runs ("words")
// and single whitespace characters (space/tab/newline), then pack tokens
// onto lines against max_width -- literally the algorithm the design plan
// specifies ("split on spaces, MeasureTextEx per word"), not a
// codepoint-precise typesetting engine. A word longer than max_width on
// its own is never itself split mid-word (an accepted v1 gap: it simply
// overflows the pane's right edge). Font/size selection for a token uses
// the format at the token's start -- spans from both parsers already align
// to word boundaries in practice, so a token straddling a format change
// is not a case real documents hit.
//
// Every paragraph's lines are contiguous [start,end) byte ranges covering
// the whole text (a wrapped-away trailing space is simply excluded from
// both the line that dropped it and the next line's start) -- contiguity
// is what lets cursor<->visual-line mapping stay exact.
/** @brief Word-wraps `p` against `max_width` pixels at `font_size` into `out` (cleared first). */
void ui_office_word_wrap(const OfficePara *p, float max_width, float font_size, EditorOfficeWrapLines *out);

// Extra vertical space a paragraph's anchored table/image (table_ref/
// image_ref) adds *below* its own wrapped text lines -- shared by the
// scroll-follow scan and the real draw loop (both in DrawPane's Office
// branch) so they can't drift apart. Mirrors the draw loop's own height
// math exactly (image scaled down to fit max_width, same +8.0f gaps)
// without touching a texture -- natural_w/natural_h come straight from
// OfficeImage, so this needs no GPU load.
float ui_office_para_extra_height(const OfficeDocument *doc, const OfficePara *para, float max_width, float body_size);

// One contiguous [start,end) run within a paragraph sharing one DocFormat
// -- the renderer's unit of a single DrawTextEx call, built by walking
// p.spans (already sorted/non-overlapping, see office_doc.h) and filling
// the gaps between them with a default-format run.
typedef struct OfficeFormatRun {
    int start MEP_DEFAULT(0), end MEP_DEFAULT(0);
    DocFormat fmt;
    // Presentation-only flag: this run came from an ordinary `$...$`
    // delimiter pair, not a persisted DocSpan. The delimiters are omitted
    // while typeset but remain in OfficePara::text for source editing.
    bool dollar_delimited_math MEP_DEFAULT(false);
} OfficeFormatRun;
typedef ARRAY(OfficeFormatRun) OfficeFormatRunList;

/** @brief Splits `p`'s [a,b) into runs sharing one format each (gaps get a default format); appends to `out`. */
void ui_office_format_runs(const OfficePara *p, int a, int b, OfficeFormatRunList *out);
// Builds the WYSIWYG runs for one visual line. Plain text may opt into the
// editor's small MathJax-compatible subset with `$...$`; escaped dollars and
// `$$` display blocks deliberately remain literal here. Persisted math spans
// (created by the fx command) already carry DocFormat::math and pass through.
/**
 * @brief Display runs for [a,b) with `$...$` chunks flagged as math; appends to `out`.
 * @param reveal_active_source Show the raw `$...$` source of the chunk holding `cursor_col`.
 */
void ui_office_display_runs(const OfficePara *p, int a, int b, bool reveal_active_source, int cursor_col,
                            OfficeFormatRunList *out);

// Office pane's own left icon-rail/Outline panel and right Format/Insert
// panel -- hand-drawn (not routed through the generic sidebars; see the
// WYSIWYG restyle plan for why: the Format panel needs richer controls --
// toggle icon buttons, tab switching -- than that generic text-row system
// models). Docked to the sides of *this specific pane* (pane_x/pane_w/
// content_y/content_h, its own screen rect) rather than the app window --
// called from inside DrawPane's own office branch, same as the toolbar, so
// every office pane gets its own rail/panels regardless of which pane
// currently has focus.
/**
 * @brief Draws the pane's icon rail and its open Outline / Format panels.
 * @param office_sess The session drawn, or NULL.
 * @param ocx Receives the left edge left over for the toolbar/page.
 * @param ocw Receives the width left over for the toolbar/page.
 */
void ui_office_draw_side_panels(float pane_x, float pane_w, float content_y, float content_h, int buffer_id,
                                const OfficeSession *office_sess, float *ocx, float *ocw);

// Scrollbar drag/click-to-jump for the office pane -- same "Draw computes
// this frame's geometry into a global, a sibling Update* consumes it"
// split as the kanban/gantt mouse handlers, since this scrollbar needs
// freshly-refreshed per-frame geometry (g_office_status, set by DrawPane's
// office branch) rather than its own independently-tracked layout.
void ui_office_update_scrollbar(void);

#ifdef __cplusplus
}
#endif

#endif  // MEP_UI_OFFICE_H
