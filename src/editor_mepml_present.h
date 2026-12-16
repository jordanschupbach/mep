#ifndef MEP_EDITOR_MEPML_PRESENT_H
#define MEP_EDITOR_MEPML_PRESENT_H

// A mepml document presented as slides (editor_mepml_present.c): its
// pages, the view buffer that shows one at a time, full-screen sizing, the
// reveal that waits for a slide's maths, and the presentation's keys. The
// state is one EditorMepmlPresent per editor (EditorMepmlStyles `present`,
// created on first start). Also here: the LaTeX fragments of a mepml text
// (the preview's, and what a slide must render before it shows), the
// spell checker's literal spans, and splicing a run's output into results.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "editor_mepml.h"
#include "mepml_doc.h"
#include "org_doc.h"

struct EditorState;

typedef struct EditorMepmlPagePx {
    int page;
    float px;
} EditorMepmlPagePx;

typedef struct EditorMepmlPresent {
    bool active;
    bool fullscreen;
    bool caret;
    int source_buffer;
    int view_buffer;
    int pane_id;
    int page;
    MepmlPresentationPages pages;
    StrList source_lines;  // what `pages` were built from
    // The document's style sheets (its `//? Style:` lines, resolved): the
    // view's pages have no header of their own to name them.
    StrList sheet_paths;
    StrList inline_sheets;  // ... and its `\raw(style, ...)` blocks' texts
    StrList view_lines;     // what the view buffer should hold
    double next_source_check;
    int source_cursor_row, source_cursor_col;
    int source_scroll;
    int saved_zoomed_pane;
    bool saved_zen;
    float saved_font_px;  // 0: the font was never changed
    bool autofit;         // full screen sizes the text to the screen
    int fit_w, fit_h;     // the screen size it was last sized for
    float fit_px;         // the text size that screen gets; a slide too full for it gets less
    float seen_px;        // the text size of the last frame the tick saw
    int wrap_cols;        // the pane's text width the pages were filled to
    // Full screen: the size each slide visited settled at, by page
    // (ascending), and the pages measured at it and found to fit.
    struct {
        EditorMepmlPagePx *items;
        size_t len, cap;
    } page_px;
    MepmlInts settled;  // ascending
    // Every page's maths is rendered ahead (editor_mepml_present_take_warm):
    // set when that list changes (a start, a new text size, an edit).
    bool warm_pending;
    // Live blocks the presentation started itself on showing their slide,
    // by source fence (ascending): its end stops them.
    MepmlInts auto_started;
    // A slide is shown only once it is ready -- every formula on it
    // rendered and, full screen, its size settled -- for at most
    // EDITOR_MEPML_PRESENT_REVEAL_WAIT seconds.
    bool revealed;
    double reveal_deadline;
    int timed_out_page;  // a page shown anyway (a formula that fails to compile)
    bool fit_checked;    // full screen: this page was measured and fits
    // Where the view is on a slide taller than the pane, in visual lines.
    int scroll_top, scroll_visible, scroll_total;
    MepmlInts need_rows;        // display formulas' first rows (org_latex_rows keys)
    MepmlIntPairs need_inline;  // inline formulas' (row, col_start)
} EditorMepmlPresent;

// The editor's presentation state (a stopped, empty one when there has
// been none). Never NULL.
const EditorMepmlPresent *editor_mepml_present(const struct EditorState *editor);
// Frees it (with the style state).
void editor_mepml_present_free(EditorMepmlStyles *s);

// The presentation view (formerly Editor::MepmlPresent*).
bool editor_mepml_present_start(struct EditorState *editor, bool fullscreen, Str *error);
void editor_mepml_present_stop(struct EditorState *editor);
void editor_mepml_present_show_page(struct EditorState *editor, bool keep_cursor);
bool editor_mepml_present_math_ready(const struct EditorState *editor);
void editor_mepml_present_update_reveal(struct EditorState *editor);
void editor_mepml_present_goto(struct EditorState *editor, int page);
void editor_mepml_present_set_fullscreen(struct EditorState *editor, bool on);
void editor_mepml_present_set_caret(struct EditorState *editor, bool on);
bool editor_mepml_present_scroll(struct EditorState *editor, int slots);
void editor_mepml_present_rebuild(struct EditorState *editor);
void editor_mepml_present_tick(struct EditorState *editor);
bool editor_mepml_present_handle_input(struct EditorState *editor);
void editor_mepml_present_key(struct EditorState *editor, int ch);
int editor_mepml_present_source_fence(const struct EditorState *editor, int run_id);
int editor_mepml_present_running_at(const struct EditorState *editor, int fence);
bool editor_mepml_present_run_blocks(struct EditorState *editor, int view_row);
// The maths of every page to render ahead, once per change: {TeX body,
// text size in px}, the slide shown first, then the ones after it (replaced).
typedef struct EditorMepmlWarm {
    Str body;
    float px;
} EditorMepmlWarm;
typedef struct EditorMepmlWarmList {
    EditorMepmlWarm *items;
    size_t len, cap;
} EditorMepmlWarmList;
void editor_mepml_warm_list_free(EditorMepmlWarmList *l);
void editor_mepml_present_take_warm(struct EditorState *editor, EditorMepmlWarmList *out);
// The presented page's outputs (appended), when the current buffer is the view.
void editor_mepml_present_outputs(const struct EditorState *editor, MepmlInts *out);
// Whether the current buffer is the presentation's view with a page: the
// page's blocks and its alt texts. Replaced.
bool editor_mepml_present_page_of(const struct EditorState *editor, EditorMepmlShownList *shown, MepmlLineTexts *alts);

// Whether the current buffer is the presentation's view.
bool editor_mepml_presenting(const struct EditorState *editor);
// The presented page as highlighting context (slide[number=N], `title`
// on the title page), when the current buffer is the view. out->container replaced.
bool editor_mepml_present_context(const struct EditorState *editor, MepmlHighlightContext *out);
// The presented document's style sheets (appended), when the current buffer is the view.
bool editor_mepml_present_sheet_sources(const struct EditorState *editor, StrList *paths, StrList *inline_texts);

// One drawn row of a presented slide, as the pane walks it (MepmlPresentPlaceScroll).
typedef struct EditorMepmlPlacedRow {
    int row, top, slots;
} EditorMepmlPlacedRow;
// Where the view's top goes for a slide walked as `rows` (`top` the line
// the pane's top is on now, `total` the slide's lines, `visible` the
// pane's), moved by `move` lines: *row / *sub the view's new top row and
// its sub-line (false: no row covers that line). Records the overflow.
bool editor_mepml_present_place(struct EditorState *editor, const EditorMepmlPlacedRow *rows, size_t n, int top, int total,
                                int visible, int move, int *row, int *sub);

// --- Fragments, spans, results ------------------------------------------------------------

// The LaTeX fragments of mepml text `lines` parsed as `doc` (appended).
void editor_mepml_latex_fragments_of(const MepmlDocument *doc, const StrList *lines, OrgDocLatexFragments *out);
// The current buffer's (none for a raw document).
void editor_mepml_latex_fragments(struct EditorState *editor, OrgDocLatexFragments *out);
// The current buffer's literal spans (code, results, maths, markup ...), 1-based (appended).
void editor_mepml_literal_spans(struct EditorState *editor, OrgLiteralSpan **out, size_t *n);
// Splices a block's run output in as its results (formerly
// Editor::MepmlSpliceResults).
bool editor_mepml_splice_results(struct EditorState *editor, int buffer_id, int fence_row, StrView code, StrView output,
                                 StrView run_key);

// --- Host (pure_c/editor_mepml_impl.c) ---
typedef struct EditorMepmlPaneInfo {
    int id;  // ActivePaneId()
    int buffer_id;
    int cursor_row, cursor_col;
    int scroll_row;
    int text_cols;
    int visible_lines;
    int wrap_cols;
} EditorMepmlPaneInfo;
void editor_mepml_host_cur_pane(const struct EditorState *editor, EditorMepmlPaneInfo *out);
void editor_mepml_host_pane_set_buffer(struct EditorState *editor, int buffer_id);
void editor_mepml_host_pane_set_cursor(struct EditorState *editor, int row, int col);
void editor_mepml_host_pane_set_scroll_row(struct EditorState *editor, int row);
// SetPaneScrollTop(CurPane(), row, sub).
void editor_mepml_host_pane_scroll_top(struct EditorState *editor, int row, int sub);
// Moves the view's top by `move` lines (MepmlPresentPlaceScroll on the current pane).
void editor_mepml_host_present_place_scroll(struct EditorState *editor, int move);
void editor_mepml_host_focus_pane(struct EditorState *editor, int pane_id);
void editor_mepml_host_sync_mode(struct EditorState *editor);
int editor_mepml_host_create_empty_buffer(struct EditorState *editor);
void editor_mepml_host_enter_command(struct EditorState *editor);
// Runs Lua `code`; false when there is no Lua.
bool editor_mepml_host_lua_do(struct EditorState *editor, const char *code);
bool editor_mepml_host_has_lua(const struct EditorState *editor);
float editor_mepml_host_font_px(void);
void editor_mepml_host_set_font_px(float px);
// Buffer `buffer_id`'s undo history reset and its folds cleared.
void editor_mepml_host_view_reset(struct EditorState *editor, int buffer_id);
// The current pane's slide in visual lines, walked as the draw loop does.
int editor_mepml_host_present_slots(struct EditorState *editor);

#endif
