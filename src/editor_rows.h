#ifndef MEP_EDITOR_ROWS_H
#define MEP_EDITOR_ROWS_H

// How tall a buffer row is drawn, in visual slots, and what claims the
// room: a document's headings, the headroom of large text, pictures and
// inline maths, a mepml table row's pictures, the columns a row sits in,
// the soft-wrap length a row is measured by, the generated \toc rows and
// tab strips. Every walker that has to agree with DrawPane's row loop
// (editor_view.c's scroll walks, ui_pane.cpp's cursor-Y and card maps)
// asks these (C_MIGRATION_PLAN.md Stage 10, editor_view). The Editor's
// row-measure methods forward here.

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/str.h"
#include "editor_buffer_core.h"
#include "editor_layout_state.h"
#include "org_doc.h"

#ifdef __cplusplus
extern "C" {
#endif

struct EditorState;

// A file's extension-derived filetype tag (mep_lsp_filetype's port): the
// text after the last '.', when it is all [A-Za-z0-9_] and non-empty;
// "just" for a justfile; "" otherwise. A view into `filename` (or static).
StrView editor_filetype_of(StrView filename);
// Markdown by filetype (md, markdown, Rmd, rmd).
bool editor_filetype_is_markdown(StrView ft);
// An ATX heading's level (1-6) with a title after it, else 0.
int editor_md_heading_level(StrView line);
// The `#`s and the blanks after them: what a rendered heading hides.
int editor_md_heading_markup_len(StrView line);

// The heading level a row is drawn at (org headline, mepml or Markdown
// heading the scan recorded), 0 for none.
int editor_row_heading_level(const BufferCore *buf, int row);
// The scale and slots a row's heading is drawn with ({1, 1} for none).
void editor_row_heading_style(const BufferCore *buf, int row, float *scale, int *slots);
// The extra slots a heading level claims (kOrgHeadingStyles).
int editor_heading_extra_slots_for_level(int level);
// The columns a row has: its column's in a row of mepml \columns, else `cols`.
int editor_row_cols(const BufferCore *buf, int row, int cols);
// Slots reserved above a row: its headroom plus its place in a row of columns.
int editor_row_top_pad_slots(const struct EditorState *ed, const BufferCore *buf, int row, int text_cols);
// Slots a row's large text, tab strip, pictures or inline maths rise above it.
int editor_row_headroom_slots(const struct EditorState *ed, const BufferCore *buf, int row, int text_cols);
// Where an inline maths render's top sits relative to its line's top (px).
float editor_row_inline_math_top(const struct EditorState *ed, const OrgLatexInlineSpan *span);
// The whole slots a row's inline maths overhangs its line by.
void editor_row_inline_math_pad(const struct EditorState *ed, const BufferCore *buf, int row, int *top, int *bottom);
// The slots a row's inline maths adds over `sublines` drawn lines.
int editor_row_math_extra_slots(const struct EditorState *ed, const BufferCore *buf, int row, int sublines);
// 1 plus the inline maths overhang: the pitch of each of a row's lines.
int editor_row_line_pitch_slots(const struct EditorState *ed, const BufferCore *buf, int row);
// The length soft-wrap measures a row by (what DrawPane draws of it).
int editor_row_wrap_len(const struct EditorState *ed, const BufferCore *buf, int row, int cursor_row);

// One picture in a mepml table row's headroom (px, from the row's text left
// and the headroom's top).
typedef struct EditorCellImageBox {
    const MepmlTableImage *image;
    float x, y, w, h;
} EditorCellImageBox;
typedef ARRAY(EditorCellImageBox) EditorCellImageBoxList;
// The slots a mepml table row's pictures take above it (0: none), their
// boxes appended to `out` when it is non-NULL.
int editor_row_table_image_boxes(const struct EditorState *ed, const BufferCore *buf, int row, EditorCellImageBoxList *out);

// A \toc/\bibliography row's generated block, or NULL.
const MepmlVirtualBlock *editor_row_virtual_block(const struct EditorState *ed, const BufferCore *buf, int row);
// What a folded mepml header row reads as, or NULL.
const MepmlFoldSummary *editor_row_fold_summary(const struct EditorState *ed, const BufferCore *buf, int row, int cursor_row);
// The line of a set of tabs' strip each title goes on at `cols` columns
// (written to line_of[0..titles), when non-NULL); returns the last line.
int editor_mepml_tab_strip_lines(const MepmlTabRow *row, int cols, int *line_of);
// The tab strips pinned over a view starting at `top_row`: {strip row,
// footer row} pairs, sorted.
typedef struct EditorRowPair {
    int first, second;
} EditorRowPair;
typedef ARRAY(EditorRowPair) EditorRowPairList;
void editor_mepml_tab_pins(const BufferCore *buf, int top_row, EditorRowPairList *out);

// An inline picture's layout in a pane `avail_cols` wide (with a video's
// transport bar under it).
void editor_row_image_layout(const struct EditorState *ed, const OrgImageRender *img, int avail_cols, OrgImageLayout *out);
// A pane showing its org buffer as plain text (<leader>otr).
bool editor_pane_org_plain(const struct EditorState *ed, const Pane *pane);

#ifdef __cplusplus
}
#endif

#endif
