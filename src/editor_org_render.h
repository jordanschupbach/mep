#ifndef MEP_EDITOR_ORG_RENDER_H
#define MEP_EDITOR_ORG_RENDER_H

// A buffer's rendered-in-place records (C_MIGRATION_PLAN.md Stage 10,
// editor_org_render): inline images and videos (org_image_rows,
// mepml_hidden_videos), whole-row LaTeX renders and mepml HTML/styled
// results (org_latex_rows, mepml_html_rows), inline-maths spans
// (org_latex_inline), the maths preview popup's fragment
// (org_latex_preview), and the editor logic that fills and reads them.
// The records live in BufferCore; DrawPane (src/pure_c/ui_pane*.c) reads them.
//
// Each row map replaced a C++ std::unordered_map<int, T>. Iteration
// order is the map's dense order (insertion order, disturbed by removals),
// which no reader relies on.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"
#include "mepml_doc.h"
#include "org_doc.h"



struct EditorState;
struct BufferCore;

// One inline picture or video row (see Buffer's org_image_rows note).
typedef struct OrgImageRender {
    Str path;
    int width;
    int height;
    // A mepml \video(path) (or a code block's video result): the row
    // draws the clip's current frame and a transport bar under it.
    bool video;
    // A video's block: while the cursor is inside it the row shows its
    // source (editor_org_video_reveal).
    int reveal_first, reveal_last;
} OrgImageRender;

// One rendered display fragment (or mepml HTML result / styled caption)
// anchored at its first source row and drawn over `slots` row-heights.
typedef struct OrgLatexRender {
    Str path;
    int slots;    // default 1
    int end_row;  // the fragment's last source row
    // A mepml HTML result: its markup and the directory it resolves
    // against; drawn by the HTML engine instead of a PNG.
    Str html;
    Str base_dir;
    int html_cols;  // the width (columns) it was laid out at, and is drawn at
    // A running mepml terminal/gui program's results: its run id, -1 for none.
    int term_run;
    // Styled lines (a caption, alt text) drawn at `styled_scale`.
    MepmlRenderedLines styled;
    float styled_scale;  // default 1
} OrgLatexRender;

// One inline-maths span on a row (see Buffer's org_latex_inline note).
typedef struct OrgLatexInlineSpan {
    int col_start;
    int col_end;  // exclusive
    Str path;  // "" for a concealing-only part
    int first_row;  // the fragment's rows, -1 = this row
    int last_row;
    int width, height;  // the render's pixels (0 = unknown)
    float baseline;     // pixels from its top, -1 for none
    size_t identity;    // editor_org_latex_fragment_identity of what it renders, 0 = unknown
} OrgLatexInlineSpan;

typedef struct OrgLatexInlineSpanList {
    OrgLatexInlineSpan *items;
    size_t len, cap;
} OrgLatexInlineSpanList;

// The maths preview popup's fragment (mep.org_latex_preview_set).
typedef struct OrgLatexPreview {
    Str path;
    int first_row;
    int last_row;
    int col;
    Str tex;
    Str path_tex;
} OrgLatexPreview;

// Row map entries: the key is kept beside the value so an entry reads as a
// pair.
typedef struct OrgImageRowEntry {
    int row;
    OrgImageRender value;
} OrgImageRowEntry;
typedef struct OrgLatexRowEntry {
    int row;
    OrgLatexRender value;
} OrgLatexRowEntry;
typedef struct OrgLatexInlineRowEntry {
    int row;
    OrgLatexInlineSpanList value;
} OrgLatexInlineRowEntry;

// A table row laid out for the screen (see Buffer's org_table_wrap_rows
// note): the lines it draws as, top to bottom, each with the links on it;
// where the rendered leading `|` sits and how wide the row is; on the
// cursor's row, where each byte of the stored line lands (`caret`); for a
// mepml table, what each run of the layout stands for (`runs`). A hashed
// entry is for the stored text whose editor_org_table_wrap_hash is
// `text_hash` and no other (editor_org_table_wrap_row_for).
typedef struct OrgTableWrapRow {
    OrgDocTableWrapLineArray lines;
    int indent;  // display column the rendered leading `|` sits at
    int width;   // rendered columns from `indent` to the trailing `|`
    OrgDocTableWrapPosList caret;
    OrgDocTableWrapRunArray runs;
    bool hashed;
    uint64_t text_hash;
} OrgTableWrapRow;

typedef struct OrgTableWrapRowEntry {
    int row;
    OrgTableWrapRow value;
} OrgTableWrapRowEntry;
// A row's links (Buffer::org_link_spans), in column order.
typedef struct OrgLinkSpanRowEntry {
    int row;
    OrgDocLinkSpanArray value;
} OrgLinkSpanRowEntry;
// A src block's language-server status by its `#+begin_src` row.
typedef struct OrgLspStatusRowEntry {
    int row;
    OrgLspStatus value;
} OrgLspStatusRowEntry;

void org_image_render_init(OrgImageRender *r);
void org_image_render_free(OrgImageRender *r);
void org_image_render_copy(OrgImageRender *dst, const OrgImageRender *src);
void org_image_render_move(OrgImageRender *dst, OrgImageRender *src);
void org_latex_render_init(OrgLatexRender *r);
void org_latex_render_free(OrgLatexRender *r);
void org_latex_render_copy(OrgLatexRender *dst, const OrgLatexRender *src);
void org_latex_render_move(OrgLatexRender *dst, OrgLatexRender *src);
void org_latex_inline_span_init(OrgLatexInlineSpan *s);
void org_latex_inline_span_free(OrgLatexInlineSpan *s);
void org_latex_inline_span_copy(OrgLatexInlineSpan *dst, const OrgLatexInlineSpan *src);
void org_latex_inline_span_move(OrgLatexInlineSpan *dst, OrgLatexInlineSpan *src);
void org_latex_inline_span_list_free(OrgLatexInlineSpanList *l);
void org_latex_preview_init(OrgLatexPreview *p);
void org_latex_preview_free(OrgLatexPreview *p);
void org_latex_preview_copy(OrgLatexPreview *dst, const OrgLatexPreview *src);
void org_latex_preview_move(OrgLatexPreview *dst, OrgLatexPreview *src);
// Replaces *dst with a deep copy of src.
void org_rendered_lines_copy(MepmlRenderedLines *dst, const MepmlRenderedLines *src);

// The entry callbacks (void * for the generic row map below).
void org_image_row_entry_init(void *e);
void org_image_row_entry_free(void *e);
void org_image_row_entry_copy(void *dst, const void *src);
void org_latex_row_entry_init(void *e);
void org_latex_row_entry_free(void *e);
void org_latex_row_entry_copy(void *dst, const void *src);
void org_latex_inline_row_entry_init(void *e);
void org_latex_inline_row_entry_free(void *e);
void org_latex_inline_row_entry_copy(void *dst, const void *src);
void org_table_wrap_row_init(OrgTableWrapRow *r);
void org_table_wrap_row_free(OrgTableWrapRow *r);
void org_table_wrap_row_copy(OrgTableWrapRow *dst, const OrgTableWrapRow *src);  // dst initialized: replaced
void org_table_wrap_row_entry_init(void *e);
void org_table_wrap_row_entry_free(void *e);
void org_table_wrap_row_entry_copy(void *dst, const void *src);
void org_link_span_row_entry_init(void *e);
void org_link_span_row_entry_free(void *e);
void org_link_span_row_entry_copy(void *dst, const void *src);
void org_lsp_status_row_entry_init(void *e);
void org_lsp_status_row_entry_free(void *e);
void org_lsp_status_row_entry_copy(void *dst, const void *src);

// A row map: an IntMap of entries whose first member is the row. A zeroed
// IntMap is an empty map (initialised on first put).
void *editor_org_row_map_get(const IntMap *m, int row);
// The entry for `row`, created (key set, `init` run) when missing.
void *editor_org_row_map_put(IntMap *m, int row, size_t entry_size, void (*init)(void *), bool *added);
// Removes the entry at dense index `i`; the last entry takes its place.
void editor_org_row_map_remove_at(IntMap *m, size_t i, void (*free_entry)(void *));
bool editor_org_row_map_remove(IntMap *m, int row, void (*free_entry)(void *));
void editor_org_row_map_clear(IntMap *m, void (*free_entry)(void *));
void editor_org_row_map_free(IntMap *m, void (*free_entry)(void *));
// Replaces *dst (freed with free_entry) with a deep copy of src.
void editor_org_row_map_copy(IntMap *dst, const IntMap *src, size_t entry_size, void (*free_entry)(void *),
                             void (*copy)(void *, const void *));

// BufferCore's share: its render records freed (left empty), and
// deep-copied into `dst`, whose fields are overwritten unfreed (they hold
// a shallow copy of src's when editor_buffer_core_copy calls this).
void editor_org_render_buffer_free(struct BufferCore *buf);
void editor_org_render_buffer_copy(struct BufferCore *dst, const struct BufferCore *src);

// An image file's native pixel size from its header (SVGs: their
// width/height or viewBox), memoized on the file's mtime; 0/0 when it
// can't be read (a failure is retried on the next call).
void editor_org_image_pixel_size(StrView path, int *width, int *height);
// Corrects a remembered size (what a texture actually decoded to).
void editor_org_image_pixel_size_update(StrView path, int width, int height);

void editor_org_set_image_row(struct BufferCore *buf, int row, StrView path);
void editor_org_set_image_row_size(struct BufferCore *buf, int row, int px_w, int px_h);
void editor_org_clear_image_rows(struct BufferCore *buf);
void editor_org_set_video_row(struct EditorState *ed, struct BufferCore *buf, int row, StrView path, int reveal_first,
                              int reveal_last);
// Toggles the clip nearest the cursor (within 6 rows; the lower row on a tie).
bool editor_org_video_toggle_at(struct EditorState *ed, const struct BufferCore *buf, int cursor_row, double now);
// Moves video rows whose block holds `cursor_row` (-1: none) out of
// org_image_rows (pausing them), and the others back.
void editor_org_video_reveal(struct EditorState *ed, struct BufferCore *buf, int cursor_row, double now);

void editor_org_set_latex_row(struct BufferCore *buf, int row, StrView path, int slots, int end_row);
// Clears org_latex_rows, first seeding an empty preview from the render
// the cursor (row `cursor_row`) is in.
void editor_org_clear_latex_rows(struct BufferCore *buf, int cursor_row);
// The render drawn for `row`, or NULL (see ed_org_latex_render_for_row).
// `view`: the buffer's document view mode (Buffer::mepml_view).
const OrgLatexRender *editor_org_latex_render_for_row(const struct EditorState *ed, const struct BufferCore *buf, bool view,
                                                      int row, int cursor_row, bool pane_plain);
// The columns an inline render draws over, -1 when its size or the font
// metrics are unknown.
int editor_org_latex_inline_draw_cols(const struct EditorState *ed, StrView path);
// Registers (or replaces, by its columns) one inline span on `row`.
// `math_rows`: the editor's org_table_wrap_math_rows_ (1 = a table row).
void editor_org_add_latex_inline_span(struct EditorState *ed, struct BufferCore *buf, int row, int col_start, int col_end,
                                      StrView path, int first_row, int last_row, size_t identity,
                                      const char *math_rows, size_t math_rows_len);
bool editor_org_latex_inline_revealed(const struct EditorState *ed, bool view, const OrgLatexInlineSpan *span, int row,
                                      int cursor_row);
// A fragment's identity: a hash of its variant and source.
size_t editor_org_latex_fragment_identity(StrView variant, StrView body);
// Keeps the registered spans still rendering a fragment of `f` (outside
// the cursor's rows) and drops the rest; `f->inlines` is left with the
// fragments still to render. `cur_row`: the pane cursor (preview seeding),
// `has_wrap_rows`: the buffer has wrapped tables.
void editor_org_latex_scan_delta(struct EditorState *ed, struct BufferCore *buf, int cursor_row, int cur_row,
                                 StrView variant, bool has_wrap_rows, OrgDocLatexFragments *f);
void editor_org_clear_latex_inline_spans(struct EditorState *ed, struct BufferCore *buf, int cur_row, bool has_wrap_rows);
// Shifts org_latex_inline for `count` lines inserted (>0) or removed (<0) at `at_row`.
void editor_org_shift_latex_inline(struct BufferCore *buf, int at_row, int count);
void editor_org_set_latex_preview(struct BufferCore *buf, int first_row, int last_row, int col, const StrView *path,
                                  const StrView *path_tex, const StrView *tex);
void editor_org_clear_latex_preview(struct BufferCore *buf);

// The laid-out table row `row` draws as (BufferCore::org_table_wrap_rows),
// or NULL: none, laid-out tables toggled off, no lines, or (a hashed
// entry) the row edited since it was laid out.
const OrgTableWrapRow *editor_org_table_wrap_row_for(const struct EditorState *ed, const struct BufferCore *buf, int row);
// The current text's hash a hashed entry is checked against.
uint64_t editor_org_table_wrap_hash(StrView line);
// Sets `row`'s layout, moved out of *w (left empty).
void editor_org_table_wrap_row_set(struct BufferCore *buf, int row, OrgTableWrapRow *w);
void editor_org_table_wrap_rows_clear(struct BufferCore *buf);
// Buffer::org_link_spans: the row's links (NULL: none), appended to, cleared.
const OrgDocLinkSpanArray *editor_org_link_spans_at(const struct BufferCore *buf, int row);
OrgDocLinkSpan *editor_org_link_span_add(struct BufferCore *buf, int row);
void editor_org_link_spans_clear(struct BufferCore *buf);
// Buffer::org_lsp_status_rows.
void editor_org_lsp_status_set(struct BufferCore *buf, int row, const OrgLspStatus *status);
void editor_org_lsp_status_clear(struct BufferCore *buf);
// The status drawn under the block starting at `row`, or NULL (none, or the
// status line toggled off).
const OrgLspStatus *editor_org_lsp_status_for_row(const struct EditorState *ed, const struct BufferCore *buf, int row);

// mepml table maths (BufferCore::mepml_table_math_cols, keyed by row and
// start column): the columns each render was laid out at.
int *editor_mepml_table_math_cols_get(const struct BufferCore *buf, int row, int col);
void editor_mepml_table_math_cols_set(struct BufferCore *buf, int row, int col, int cols);
void editor_mepml_table_math_cols_drop_rows(struct BufferCore *buf, int first_row, int last_row);

// The cursor's row of a wrapped org table laid out at the table's widths
// with its cells as stored (markup and all): `lines` replaced with the
// layout, `map` with where each byte of `line` (and one past its end)
// lands, as a layout line and display column.
void editor_org_table_cursor_row_layout(StrView line, const int *widths, size_t n_widths, int indent,
                                        OrgDocTableWrapLineArray *lines, OrgDocTableWrapPosList *map);


#endif
