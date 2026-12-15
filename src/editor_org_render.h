#ifndef MEP_EDITOR_ORG_RENDER_H
#define MEP_EDITOR_ORG_RENDER_H

// A buffer's rendered-in-place records (C_MIGRATION_PLAN.md Stage 10,
// editor_org_render): inline images and videos (org_image_rows,
// mepml_hidden_videos), whole-row LaTeX renders and mepml HTML/styled
// results (org_latex_rows, mepml_html_rows), inline-maths spans
// (org_latex_inline), the maths preview popup's fragment
// (org_latex_preview), and the editor logic that fills and reads them.
// The records live in BufferCore; DrawPane (ui_pane.cpp) reads them.
//
// Shared with C++ (pattern 2): the records have std::string-shaped
// fields and value semantics there, and each row map reads like the
// std::unordered_map<int, T> it replaced (find/count/[]/erase/iteration,
// entries with `.first`/`.second`). Iteration order is the map's dense
// order (insertion order, disturbed by removals), which no reader relies
// on.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"
#include "mepml_doc.h"
#include "org_doc.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
#define MEP_ORG_RENDER_FIELD(cxx, c) cxx
#else
#define MEP_ORG_RENDER_FIELD(cxx, c) c
#endif

struct EditorState;
struct BufferCore;

#ifdef __cplusplus
namespace editor_org_render_cxx {
// MepmlRenderedLines read like the std::vector<mepml::RenderedLine> it
// replaced: elements come out converted, by value.
struct StyledLinesField {
    MepmlRenderedLine *items;
    size_t len;
    size_t cap;

    StyledLinesField() = default;
    StyledLinesField(const StyledLinesField &) = delete;
    StyledLinesField &operator=(const StyledLinesField &) = delete;
    bool empty() const { return len == 0; }
    size_t size() const { return len; }
    inline mepml::RenderedLine operator[](size_t i) const;
    inline StyledLinesField &operator=(const std::vector<mepml::RenderedLine> &lines);
    // Iterates by value (each line converted as it is read).
    struct const_iterator {
        const StyledLinesField *f;
        size_t i;
        mepml::RenderedLine operator*() const { return (*f)[i]; }
        const_iterator &operator++() {
            ++i;
            return *this;
        }
        bool operator!=(const const_iterator &o) const { return i != o.i; }
        bool operator==(const const_iterator &o) const { return i == o.i; }
    };
    const_iterator begin() const { return const_iterator{this, 0}; }
    const_iterator end() const { return const_iterator{this, len}; }
};
}  // namespace editor_org_render_cxx
#endif

// One inline picture or video row (see Buffer's org_image_rows note).
typedef struct OrgImageRender {
#ifdef __cplusplus
    OrgImageRender();
    ~OrgImageRender();
    OrgImageRender(const OrgImageRender &other);
    OrgImageRender &operator=(const OrgImageRender &other);
    OrgImageRender(OrgImageRender &&other) noexcept;
    OrgImageRender &operator=(OrgImageRender &&other) noexcept;
#endif
    MEP_ORG_RENDER_FIELD(mep_cxx::StrField, Str) path;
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
#ifdef __cplusplus
    OrgLatexRender();
    ~OrgLatexRender();
    OrgLatexRender(const OrgLatexRender &other);
    OrgLatexRender &operator=(const OrgLatexRender &other);
    OrgLatexRender(OrgLatexRender &&other) noexcept;
    OrgLatexRender &operator=(OrgLatexRender &&other) noexcept;
#endif
    MEP_ORG_RENDER_FIELD(mep_cxx::StrField, Str) path;
    int slots;    // default 1
    int end_row;  // the fragment's last source row
    // A mepml HTML result: its markup and the directory it resolves
    // against; drawn by the HTML engine instead of a PNG.
    MEP_ORG_RENDER_FIELD(mep_cxx::StrField, Str) html;
    MEP_ORG_RENDER_FIELD(mep_cxx::StrField, Str) base_dir;
    int html_cols;  // the width (columns) it was laid out at, and is drawn at
    // A running mepml terminal/gui program's results: its run id, -1 for none.
    int term_run;
    // Styled lines (a caption, alt text) drawn at `styled_scale`.
    MEP_ORG_RENDER_FIELD(editor_org_render_cxx::StyledLinesField, MepmlRenderedLines) styled;
    float styled_scale;  // default 1
} OrgLatexRender;

// One inline-maths span on a row (see Buffer's org_latex_inline note).
typedef struct OrgLatexInlineSpan {
#ifdef __cplusplus
    OrgLatexInlineSpan();
    ~OrgLatexInlineSpan();
    OrgLatexInlineSpan(const OrgLatexInlineSpan &other);
    OrgLatexInlineSpan &operator=(const OrgLatexInlineSpan &other);
    OrgLatexInlineSpan(OrgLatexInlineSpan &&other) noexcept;
    OrgLatexInlineSpan &operator=(OrgLatexInlineSpan &&other) noexcept;
#endif
    int col_start;
    int col_end;  // exclusive
    MEP_ORG_RENDER_FIELD(mep_cxx::StrField, Str) path;  // "" for a concealing-only part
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
#ifdef __cplusplus
    OrgLatexPreview();
    ~OrgLatexPreview();
    OrgLatexPreview(const OrgLatexPreview &other);
    OrgLatexPreview &operator=(const OrgLatexPreview &other);
    OrgLatexPreview(OrgLatexPreview &&other) noexcept;
    OrgLatexPreview &operator=(OrgLatexPreview &&other) noexcept;
#endif
    MEP_ORG_RENDER_FIELD(mep_cxx::StrField, Str) path;
    int first_row;
    int last_row;
    int col;
    MEP_ORG_RENDER_FIELD(mep_cxx::StrField, Str) tex;
    MEP_ORG_RENDER_FIELD(mep_cxx::StrField, Str) path_tex;
} OrgLatexPreview;

// Row map entries: the key is kept beside the value so an entry reads as a
// pair. C++ names the members as std::pair does.
typedef struct OrgImageRowEntry {
    int MEP_ORG_RENDER_FIELD(first, row);
    OrgImageRender MEP_ORG_RENDER_FIELD(second, value);
} OrgImageRowEntry;
typedef struct OrgLatexRowEntry {
    int MEP_ORG_RENDER_FIELD(first, row);
    OrgLatexRender MEP_ORG_RENDER_FIELD(second, value);
} OrgLatexRowEntry;
typedef struct OrgLatexInlineRowEntry {
    int MEP_ORG_RENDER_FIELD(first, row);
    MEP_ORG_RENDER_FIELD(mep_cxx::ListField<OrgLatexInlineSpan>, OrgLatexInlineSpanList) MEP_ORG_RENDER_FIELD(second, value);
} OrgLatexInlineRowEntry;

// A table row laid out for the screen (see Buffer's org_table_wrap_rows
// note): the lines it draws as, top to bottom, each with the links on it;
// where the rendered leading `|` sits and how wide the row is; on the
// cursor's row, where each byte of the stored line lands (`caret`); for a
// mepml table, what each run of the layout stands for (`runs`). A hashed
// entry is for the stored text whose editor_org_table_wrap_hash is
// `text_hash` and no other (editor_org_table_wrap_row_for).
typedef struct OrgTableWrapRow {
#ifdef __cplusplus
    OrgTableWrapRow();
    ~OrgTableWrapRow();
    OrgTableWrapRow(const OrgTableWrapRow &other);
    OrgTableWrapRow &operator=(const OrgTableWrapRow &other);
    OrgTableWrapRow(OrgTableWrapRow &&other) noexcept;
    OrgTableWrapRow &operator=(OrgTableWrapRow &&other) noexcept;
#endif
    MEP_ORG_RENDER_FIELD(mep_cxx::ListField<OrgDocTableWrapLine>, OrgDocTableWrapLineArray) lines;
    int indent;  // display column the rendered leading `|` sits at
    int width;   // rendered columns from `indent` to the trailing `|`
    MEP_ORG_RENDER_FIELD(mep_cxx::ListField<OrgTableWrapPos>, OrgDocTableWrapPosList) caret;
    MEP_ORG_RENDER_FIELD(mep_cxx::ListField<OrgDocTableWrapRun>, OrgDocTableWrapRunArray) runs;
    bool hashed;
    uint64_t text_hash;
} OrgTableWrapRow;

typedef struct OrgTableWrapRowEntry {
    int MEP_ORG_RENDER_FIELD(first, row);
    OrgTableWrapRow MEP_ORG_RENDER_FIELD(second, value);
} OrgTableWrapRowEntry;
// A row's links (Buffer::org_link_spans), in column order.
typedef struct OrgLinkSpanRowEntry {
    int MEP_ORG_RENDER_FIELD(first, row);
    MEP_ORG_RENDER_FIELD(mep_cxx::ListField<OrgDocLinkSpan>, OrgDocLinkSpanArray) MEP_ORG_RENDER_FIELD(second, value);
} OrgLinkSpanRowEntry;
// A src block's language-server status by its `#+begin_src` row.
typedef struct OrgLspStatusRowEntry {
    int MEP_ORG_RENDER_FIELD(first, row);
    OrgLspStatus MEP_ORG_RENDER_FIELD(second, value);
} OrgLspStatusRowEntry;

#ifdef __cplusplus
extern "C" {
#endif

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
// The render drawn for `row`, or NULL (see Editor::OrgLatexRenderForRow).
// `view`: the buffer's document view mode (Buffer::mepml_view).
const OrgLatexRender *editor_org_latex_render_for_row(const struct EditorState *ed, const struct BufferCore *buf, bool view,
                                                      int row, int cursor_row, bool pane_plain);
// The columns an inline render draws over, -1 when its size or the font
// metrics are unknown.
int editor_org_latex_inline_draw_cols(const struct EditorState *ed, StrView path);
// Registers (or replaces, by its columns) one inline span on `row`.
// `math_rows`: Editor::org_table_wrap_math_rows_ (1 = a table row).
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

#ifdef __cplusplus
}

inline OrgImageRender::OrgImageRender() { org_image_render_init(this); }
inline OrgImageRender::~OrgImageRender() { org_image_render_free(this); }
inline OrgImageRender::OrgImageRender(const OrgImageRender &o) : OrgImageRender() { org_image_render_copy(this, &o); }
inline OrgImageRender &OrgImageRender::operator=(const OrgImageRender &o) {
    org_image_render_copy(this, &o);
    return *this;
}
inline OrgImageRender::OrgImageRender(OrgImageRender &&o) noexcept : OrgImageRender() { org_image_render_move(this, &o); }
inline OrgImageRender &OrgImageRender::operator=(OrgImageRender &&o) noexcept {
    org_image_render_move(this, &o);
    return *this;
}

inline OrgLatexRender::OrgLatexRender() { org_latex_render_init(this); }
inline OrgLatexRender::~OrgLatexRender() { org_latex_render_free(this); }
inline OrgLatexRender::OrgLatexRender(const OrgLatexRender &o) : OrgLatexRender() { org_latex_render_copy(this, &o); }
inline OrgLatexRender &OrgLatexRender::operator=(const OrgLatexRender &o) {
    org_latex_render_copy(this, &o);
    return *this;
}
inline OrgLatexRender::OrgLatexRender(OrgLatexRender &&o) noexcept : OrgLatexRender() { org_latex_render_move(this, &o); }
inline OrgLatexRender &OrgLatexRender::operator=(OrgLatexRender &&o) noexcept {
    org_latex_render_move(this, &o);
    return *this;
}

inline OrgLatexInlineSpan::OrgLatexInlineSpan() { org_latex_inline_span_init(this); }
inline OrgLatexInlineSpan::~OrgLatexInlineSpan() { org_latex_inline_span_free(this); }
inline OrgLatexInlineSpan::OrgLatexInlineSpan(const OrgLatexInlineSpan &o) : OrgLatexInlineSpan() {
    org_latex_inline_span_copy(this, &o);
}
inline OrgLatexInlineSpan &OrgLatexInlineSpan::operator=(const OrgLatexInlineSpan &o) {
    org_latex_inline_span_copy(this, &o);
    return *this;
}
inline OrgLatexInlineSpan::OrgLatexInlineSpan(OrgLatexInlineSpan &&o) noexcept : OrgLatexInlineSpan() {
    org_latex_inline_span_move(this, &o);
}
inline OrgLatexInlineSpan &OrgLatexInlineSpan::operator=(OrgLatexInlineSpan &&o) noexcept {
    org_latex_inline_span_move(this, &o);
    return *this;
}

inline OrgLatexPreview::OrgLatexPreview() { org_latex_preview_init(this); }
inline OrgLatexPreview::~OrgLatexPreview() { org_latex_preview_free(this); }
inline OrgLatexPreview::OrgLatexPreview(const OrgLatexPreview &o) : OrgLatexPreview() { org_latex_preview_copy(this, &o); }
inline OrgLatexPreview &OrgLatexPreview::operator=(const OrgLatexPreview &o) {
    org_latex_preview_copy(this, &o);
    return *this;
}
inline OrgLatexPreview::OrgLatexPreview(OrgLatexPreview &&o) noexcept : OrgLatexPreview() { org_latex_preview_move(this, &o); }
inline OrgLatexPreview &OrgLatexPreview::operator=(OrgLatexPreview &&o) noexcept {
    org_latex_preview_move(this, &o);
    return *this;
}

inline OrgTableWrapRow::OrgTableWrapRow() { org_table_wrap_row_init(this); }
inline OrgTableWrapRow::~OrgTableWrapRow() { org_table_wrap_row_free(this); }
inline OrgTableWrapRow::OrgTableWrapRow(const OrgTableWrapRow &o) : OrgTableWrapRow() { org_table_wrap_row_copy(this, &o); }
inline OrgTableWrapRow &OrgTableWrapRow::operator=(const OrgTableWrapRow &o) {
    if (this != &o) org_table_wrap_row_copy(this, &o);
    return *this;
}
inline OrgTableWrapRow::OrgTableWrapRow(OrgTableWrapRow &&o) noexcept {
    std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(OrgTableWrapRow));
    org_table_wrap_row_init(&o);
}
inline OrgTableWrapRow &OrgTableWrapRow::operator=(OrgTableWrapRow &&o) noexcept {
    if (this != &o) {
        org_table_wrap_row_free(this);
        std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(OrgTableWrapRow));
        org_table_wrap_row_init(&o);
    }
    return *this;
}

namespace editor_org_render_cxx {

inline mepml::RenderedLine StyledLinesField::operator[](size_t i) const {
    const MepmlRenderedLine &c = items[i];
    mepml::RenderedLine r;
    r.text = mepc::to_std(c.text);
    r.spans.reserve(c.spans.len);
    for (size_t k = 0; k < c.spans.len; k++) {
        mepml::RenderedSpan s;
        s.col_start = c.spans.items[k].col_start;
        s.col_end = c.spans.items[k].col_end;
        s.style = c.spans.items[k].style;
        s.heading_level = c.spans.items[k].heading_level;
        s.hl = mepc::to_std(c.spans.items[k].hl);
        r.spans.push_back(std::move(s));
    }
    r.target_line = c.target_line;
    return r;
}

inline StyledLinesField &StyledLinesField::operator=(const std::vector<mepml::RenderedLine> &lines) {
    MepmlRenderedLines *self = reinterpret_cast<MepmlRenderedLines *>(this);
    MepmlRenderedLines fresh = {nullptr, 0, 0};
    if (!lines.empty()) {
        fresh.items = static_cast<MepmlRenderedLine *>(xmalloc(lines.size() * sizeof(MepmlRenderedLine)));
        fresh.cap = lines.size();
    }
    for (const mepml::RenderedLine &l : lines) {
        MepmlRenderedLine &c = fresh.items[fresh.len++];
        mepml_rendered_line_init(&c);
        str_set(&c.text, mepc::sv(l.text));
        if (!l.spans.empty()) {
            c.spans.items = static_cast<MepmlRenderedSpan *>(xmalloc(l.spans.size() * sizeof(MepmlRenderedSpan)));
            c.spans.cap = l.spans.size();
        }
        for (const mepml::RenderedSpan &s : l.spans) {
            MepmlRenderedSpan &cs = c.spans.items[c.spans.len++];
            cs = MepmlRenderedSpan{s.col_start, s.col_end, s.style, s.heading_level, STR_INIT};
            str_set(&cs.hl, mepc::sv(s.hl));
        }
        c.target_line = l.target_line;
    }
    mepml_rendered_lines_free(self);
    *self = fresh;
    return *this;
}

// What each entry type's map needs from C.
template <class E> struct RowEntryOps;
template <> struct RowEntryOps<OrgImageRowEntry> {
    static void init(void *e) { org_image_row_entry_init(e); }
    static void free(void *e) { org_image_row_entry_free(e); }
};
template <> struct RowEntryOps<OrgLatexRowEntry> {
    static void init(void *e) { org_latex_row_entry_init(e); }
    static void free(void *e) { org_latex_row_entry_free(e); }
};
template <> struct RowEntryOps<OrgLatexInlineRowEntry> {
    static void init(void *e) { org_latex_inline_row_entry_init(e); }
    static void free(void *e) { org_latex_inline_row_entry_free(e); }
};
template <> struct RowEntryOps<OrgTableWrapRowEntry> {
    static void init(void *e) { org_table_wrap_row_entry_init(e); }
    static void free(void *e) { org_table_wrap_row_entry_free(e); }
};
template <> struct RowEntryOps<OrgLinkSpanRowEntry> {
    static void init(void *e) { org_link_span_row_entry_init(e); }
    static void free(void *e) { org_link_span_row_entry_free(e); }
};
template <> struct RowEntryOps<OrgLspStatusRowEntry> {
    static void init(void *e) { org_lsp_status_row_entry_init(e); }
    static void free(void *e) { org_lsp_status_row_entry_free(e); }
};

// An IntMap of entries, read like std::unordered_map<int, V>.
template <class E> struct RowMapField {
    HashCore core;

    using mapped_type = decltype(E::second);

    template <bool Const> struct Iter {
        using Map = std::conditional_t<Const, const RowMapField, RowMapField>;
        using Ref = std::conditional_t<Const, const E &, E &>;
        using Ptr = std::conditional_t<Const, const E *, E *>;
        using iterator_category = std::forward_iterator_tag;
        using value_type = E;
        using difference_type = std::ptrdiff_t;
        using pointer = Ptr;
        using reference = Ref;
        Map *m = nullptr;
        size_t i = 0;
        Ref operator*() const { return *static_cast<Ptr>(intmap_value_at(m->c(), i)); }
        Ptr operator->() const { return static_cast<Ptr>(intmap_value_at(m->c(), i)); }
        Iter &operator++() {
            ++i;
            return *this;
        }
        bool operator==(const Iter &o) const { return i == o.i; }
        bool operator!=(const Iter &o) const { return i != o.i; }
        operator Iter<true>() const { return Iter<true>{m, i}; }
    };
    using iterator = Iter<false>;
    using const_iterator = Iter<true>;

    RowMapField() = default;
    RowMapField(const RowMapField &) = delete;
    RowMapField &operator=(const RowMapField &) = delete;

    IntMap *c() { return reinterpret_cast<IntMap *>(this); }
    const IntMap *c() const { return reinterpret_cast<const IntMap *>(this); }
    size_t size() const { return core.len; }
    bool empty() const { return core.len == 0; }
    iterator begin() { return iterator{this, 0}; }
    iterator end() { return iterator{this, core.len}; }
    const_iterator begin() const { return const_iterator{this, 0}; }
    const_iterator end() const { return const_iterator{this, core.len}; }
    size_t index_of(int row) const {
        const void *v = editor_org_row_map_get(c(), row);
        if (!v) return core.len;
        return static_cast<size_t>(static_cast<const unsigned char *>(v) - core.values) / sizeof(E);
    }
    iterator find(int row) { return iterator{this, index_of(row)}; }
    const_iterator find(int row) const { return const_iterator{this, index_of(row)}; }
    size_t count(int row) const { return editor_org_row_map_get(c(), row) ? 1 : 0; }
    mapped_type &at(int row) {
        void *v = editor_org_row_map_get(c(), row);
        if (!v) throw std::out_of_range("RowMapField::at");
        return static_cast<E *>(v)->second;
    }
    const mapped_type &at(int row) const {
        const void *v = editor_org_row_map_get(c(), row);
        if (!v) throw std::out_of_range("RowMapField::at");
        return static_cast<const E *>(v)->second;
    }
    mapped_type &operator[](int row) {
        return static_cast<E *>(editor_org_row_map_put(c(), row, sizeof(E), RowEntryOps<E>::init, nullptr))->second;
    }
    iterator erase(const_iterator it) {
        editor_org_row_map_remove_at(c(), it.i, RowEntryOps<E>::free);
        return iterator{this, it.i};
    }
    size_t erase(int row) { return editor_org_row_map_remove(c(), row, RowEntryOps<E>::free) ? 1 : 0; }
    void clear() { editor_org_row_map_clear(c(), RowEntryOps<E>::free); }
};

}  // namespace editor_org_render_cxx

static_assert(sizeof(editor_org_render_cxx::StyledLinesField) == sizeof(MepmlRenderedLines), "styled layout");
static_assert(sizeof(mep_cxx::ListField<OrgLatexInlineSpan>) == sizeof(OrgLatexInlineSpanList), "span list layout");
#endif

#undef MEP_ORG_RENDER_FIELD

#endif
