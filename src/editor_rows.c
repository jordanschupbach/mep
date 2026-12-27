#include "editor_rows.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "editor_mepml_render.h"
#include "editor_org_render.h"
#include "editor_state.h"
#include "mepml_doc.h"

static int rows_max(int a, int b) { return a > b ? a : b; }
static int rows_min(int a, int b) { return a < b ? a : b; }

static StrView rows_line(const BufferCore *buf, int row) { return str_view(&buf->lines.items[row]); }

static bool rows_in_range(const BufferCore *buf, int row) { return row >= 0 && (size_t)row < buf->lines.len; }

// The org headline styles (editor_types.h's kOrgHeadingStyles): scale, slots.
static const struct {
    float scale;
    int slots;
} kRowsHeadingStyles[] = {
    {1.60f, 2},
    {1.32f, 2},
    {1.12f, 1},
    {1.00f, 1},
};
enum { ROWS_HEADING_STYLES = (int)(sizeof kRowsHeadingStyles / sizeof kRowsHeadingStyles[0]) };

// --- Filetypes and headings ---------------------------------------------------

StrView editor_filetype_of(StrView fname) {
    size_t base = 0;
    for (size_t i = fname.len; i > 0; --i) {
        if (fname.ptr[i - 1] == '/') {
            base = i;
            break;
        }
    }
    static const char *const kJust[] = {"justfile", ".justfile"};
    for (size_t k = 0; k < 2; ++k) {
        const size_t n = strlen(kJust[k]);
        if (fname.len - base != n) continue;
        bool same = true;
        for (size_t i = 0; i < n && same; ++i) same = tolower((unsigned char)fname.ptr[base + i]) == kJust[k][i];
        if (same) return sv_from_cstr("just");
    }
    size_t dot = fname.len;
    for (size_t i = fname.len; i > 0; --i) {
        if (fname.ptr[i - 1] == '.') {
            dot = i - 1;
            break;
        }
    }
    if (dot == fname.len) return sv_from_cstr("");
    const size_t start = dot + 1;
    size_t i = start;
    while (i < fname.len && (isalnum((unsigned char)fname.ptr[i]) || fname.ptr[i] == '_')) i++;
    if (i != fname.len || i == start) return sv_from_cstr("");
    return sv_make(fname.ptr + start, fname.len - start);
}

bool editor_filetype_is_markdown(StrView ft) {
    return sv_eq_cstr(ft, "md") || sv_eq_cstr(ft, "markdown") || sv_eq_cstr(ft, "Rmd") || sv_eq_cstr(ft, "rmd");
}

int editor_md_heading_level(StrView line) {
    size_t i = 0;
    while (i < line.len && i < 3 && line.ptr[i] == ' ') ++i;
    int level = 0;
    while (i < line.len && line.ptr[i] == '#' && level < 7) {
        ++level;
        ++i;
    }
    if (level == 0 || level > 6) return 0;
    if (i >= line.len || (line.ptr[i] != ' ' && line.ptr[i] != '\t')) return 0;
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) ++i;
    return i < line.len ? level : 0;
}

int editor_md_heading_markup_len(StrView line) {
    const int level = editor_md_heading_level(line);
    if (level <= 0) return 0;
    size_t i = 0;
    while (i < line.len && line.ptr[i] == ' ') ++i;
    i += (size_t)level;
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) ++i;
    return (int)i;
}

static const void *rows_get(const IntMap *m, int row) { return editor_org_row_map_get(m, row); }

int editor_row_heading_level(const BufferCore *buf, int row) {
    if (!rows_in_range(buf, row)) return 0;
    const StrView line = rows_line(buf, row);
    const StrView ft = editor_filetype_of(str_view(&buf->filename));
    if (sv_eq_cstr(ft, "org")) return org_headline_level(line);
    const bool mepml = sv_eq_cstr(ft, "mepml");
    if (mepml || editor_filetype_is_markdown(ft)) {
        // Only the rows the scan read as headings (MepmlScan / MdConceal):
        // a `# comment` in a code fence is not one.
        const MepmlRowIntEntry *e = rows_get(&buf->mepml_heading_rows, row);
        if (!e) return 0;
        const int level = mepml ? mepml_line_heading_level(line) : editor_md_heading_level(line);
        return level == e->value ? e->value : 0;
    }
    return 0;
}

void editor_row_heading_style(const BufferCore *buf, int row, float *scale, int *slots) {
    const int level = editor_row_heading_level(buf, row);
    *scale = 1.0f;
    *slots = 1;
    if (level <= 0) return;
    const int k = rows_min(level, ROWS_HEADING_STYLES) - 1;
    *scale = kRowsHeadingStyles[k].scale;
    *slots = kRowsHeadingStyles[k].slots;
    // A mepml heading's size is its style's; a larger one takes a second
    // slot (and a third ...) once it no longer fits the line's own.
    const MepmlRowFloatEntry *e = rows_get(&buf->mepml_heading_scale, row);
    if (e) {
        *scale = e->value;
        *slots = rows_max(1, (int)ceil((double)e->value - 0.2));
    }
}

int editor_heading_extra_slots_for_level(int level) {
    if (level <= 0) return 0;
    return kRowsHeadingStyles[rows_min(level, ROWS_HEADING_STYLES) - 1].slots - 1;
}

int editor_row_cols(const BufferCore *buf, int row, int cols) {
    if (buf->mepml_col_place.core.len == 0) return cols;
    const MepmlColumnPlaceEntry *e = rows_get(&buf->mepml_col_place, row);
    return e ? rows_min(cols, e->value.w_cols) : cols;
}

// --- Headroom ----------------------------------------------------------------

int editor_row_top_pad_slots(const EditorState *ed, const BufferCore *buf, int row, int text_cols) {
    const int headroom = editor_row_headroom_slots(ed, buf, row, text_cols);
    if (buf->mepml_col_pad.core.len == 0) return headroom;
    const MepmlRowIntEntry *pad = rows_get(&buf->mepml_col_pad, row);
    return headroom + (pad ? pad->value : 0);
}

int editor_row_headroom_slots(const EditorState *ed, const BufferCore *buf, int row, int text_cols) {
    if (!rows_in_range(buf, row)) return 0;
    bool folded = false, tab_fold = false;
    for (size_t i = 0; i < buf->folds.len; i++) {
        const FoldSpan *f = &buf->folds.items[i];
        if (f->closed && f->start_row == row) {
            folded = true;
            tab_fold = tab_fold || sv_eq_cstr(str_view(&f->provider), "mepml-tabs");
        }
    }
    // A set of tabs' strip too long for the pane wraps: its first lines
    // are drawn in headroom above the row, its last on the row itself.
    if (tab_fold && !buf->mepml_raw) {
        const MepmlTabRowEntry *tr = rows_get(&buf->mepml_tab_rows, row);
        if (tr && !tr->value.footer && tr->value.titles.len)
            return editor_mepml_tab_strip_lines(&tr->value, editor_row_cols(buf, row, text_cols), NULL);
    }
    // A closed fold draws its summary line, not the row's maths.
    int math = 0, math_bottom = 0;
    if (!folded) editor_row_inline_math_pad(ed, buf, row, &math, &math_bottom);
    if (!ed->org_conceal_visible_) return math;  // scaled runs are only drawn while concealing
    float scale = 1.0f;
    if (folded) {
        // Only a folded mepml header's summary has a large title.
        const MepmlFoldSummaryEntry *s = rows_get(&buf->mepml_fold_summaries, row);
        if (!s || s->value.text_hash != editor_mepml_text_hash(rows_line(buf, row))) return 0;
        scale = s->value.title_scale;
    } else {
        // A table row drawn as its wrapped layout has its formulas' room
        // in the layout's own lines: only its pictures are above it.
        if (editor_org_table_wrap_row_for(ed, buf, row)) return editor_row_table_image_boxes(ed, buf, row, NULL);
        const int pics = editor_row_table_image_boxes(ed, buf, row, NULL);
        if (pics) return rows_max(pics, math);
        const MepmlRowScaleEntry *e = rows_get(&buf->mepml_row_scale, row);
        if (!e || editor_mepml_text_hash(rows_line(buf, row)) != e->value.text_hash) return math;
        if (ed->org_images_visible_ && rows_get(&buf->org_image_rows, row)) return 0;
        scale = e->value.scale;
    }
    // How far the tallest run rises above the body text's own box
    // (DrawStyledRun bottom-aligns on a ~0.78em ascent).
    const double lh = ed->render_line_height_;
    const double fs = lh - 6.0;
    const double over = 0.78 * ((double)scale - 1.0) * fs;
    // A glyph's box starts above its ink, and every line has 6px of leading.
    const double slack = 6.0;
    if (over <= slack) return math;
    return rows_max(math, (int)ceil((over - slack) / lh));
}

float editor_row_inline_math_top(const EditorState *ed, const OrgLatexInlineSpan *span) {
    const double lh = ed->render_line_height_;
    if (span->baseline < 0.0f) return (float)((lh - (double)span->height) / 2.0);
    // The prose's baseline: JetBrains Mono's ascent is 1020 of 1320 units
    // of the font size; the line's 6px of leading sit under the text.
    const double text_ascent_em = 1020.0 / 1320.0;
    const double text_baseline = text_ascent_em * (lh - 6.0);
    return (float)(text_baseline - (double)span->baseline);
}

static int rows_math_slots(double over, double slack, double lh) {
    return over > slack ? (int)ceil((over - slack) / lh) : 0;
}

void editor_row_inline_math_pad(const EditorState *ed, const BufferCore *buf, int row, int *top, int *bottom) {
    *top = *bottom = 0;
    if (!ed->org_latex_visible_ || ed->render_line_height_ <= 0.0) return;
    const OrgLatexInlineRowEntry *e = rows_get(&buf->org_latex_inline, row);
    if (!e) return;
    if (ed->org_images_visible_ && rows_get(&buf->org_image_rows, row)) return;  // drawn as its picture
    const double lh = ed->render_line_height_;
    double over_top = 0.0, over_bottom = 0.0;
    for (size_t i = 0; i < e->value.len; i++) {
        const OrgLatexInlineSpan *sp = &e->value.items[i];
        if (sp->path.len == 0 || sp->height <= 0) continue;
        const double t = (double)editor_row_inline_math_top(ed, sp);
        if (over_top < -t) over_top = -t;
        const double b = t + (double)sp->height - lh;
        if (over_bottom < b) over_bottom = b;
    }
    // A superscript pokes a few pixels into the leading: no reason to push
    // whole lines apart for that.
    const double slack = 0.25 * lh;
    *top = rows_math_slots(over_top, slack, lh);
    *bottom = rows_math_slots(over_bottom, slack, lh);
}

int editor_row_math_extra_slots(const EditorState *ed, const BufferCore *buf, int row, int sublines) {
    int top = 0, bottom = 0;
    editor_row_inline_math_pad(ed, buf, row, &top, &bottom);
    if (top + bottom == 0) return 0;
    const int lines = rows_max(1, sublines);
    return (lines - 1) * (top + bottom) + bottom;
}

int editor_row_line_pitch_slots(const EditorState *ed, const BufferCore *buf, int row) {
    int top = 0, bottom = 0;
    editor_row_inline_math_pad(ed, buf, row, &top, &bottom);
    return 1 + top + bottom;
}

// --- Soft-wrap length ----------------------------------------------------------

typedef struct RowsRun {
    int a, b, c;  // col_start, col_end, columns drawn instead
} RowsRun;
typedef ARRAY(RowsRun) RowsRunList;

static int rows_run_cmp(const void *x, const void *y) {
    const RowsRun *p = x, *q = y;
    if (p->a != q->a) return p->a < q->a ? -1 : 1;
    if (p->b != q->b) return p->b < q->b ? -1 : 1;
    if (p->c != q->c) return p->c < q->c ? -1 : 1;
    return 0;
}

int editor_row_wrap_len(const EditorState *ed, const BufferCore *buf, int row, int cursor_row) {
    if (rows_get(&buf->mepml_single_line_rows, row)) return 1;
    if (buf->mepml_col_place.core.len) {
        const MepmlColumnPlaceEntry *pl = rows_get(&buf->mepml_col_place, row);
        if (pl && pl->value.drawn_cols >= 0) return pl->value.drawn_cols;
    }
    const MepmlRowIntEntry *tbl = rows_get(&buf->mepml_table_row_cols, row);
    if (tbl) return tbl->value;
    const StrView line = rows_line(buf, row);
    const int raw = (int)line.len;
    if (row == cursor_row && !buf->mepml_view) return raw;
    // DrawPane's collapse (its `conceal_runs`), from the same registries.
    RowsRunList runs = ARRAY_INIT;
    if (ed->org_conceal_visible_ || buf->mepml_view) {
        const MepmlConcealEntry *c = rows_get(&buf->mepml_row_conceal, row);
        for (size_t i = 0; c && i < c->value.len; i++) {
            const RowsRun r = {c->value.items[i].col_start, c->value.items[i].col_end, c->value.items[i].cols};
            array_push(&runs, r);
        }
    }
    const OrgLatexInlineRowEntry *maths = ed->org_latex_visible_ ? rows_get(&buf->org_latex_inline, row) : NULL;
    if (maths && ed->render_char_width_ > 0.0) {
        // An org table row hands a cell's slack back before its `|`: the
        // row is as long as it was.
        size_t first_glyph = 0;
        while (first_glyph < line.len && (line.ptr[first_glyph] == ' ' || line.ptr[first_glyph] == '\t')) ++first_glyph;
        if (first_glyph < line.len && line.ptr[first_glyph] == '|' &&
            !sv_eq_cstr(editor_filetype_of(str_view(&buf->filename)), "mepml")) {
            array_free(&runs);
            return raw;
        }
        size_t marked = runs.len;  // the markup's runs: the first `marked`
        for (size_t k = 0; k < maths->value.len; k++) {
            const OrgLatexInlineSpan *sp = &maths->value.items[k];
            if (sp->col_end <= sp->col_start ||
                editor_org_latex_inline_revealed(ed, buf->mepml_view, sp, row, cursor_row))
                continue;
            int drawn = 0;  // a fragment's continuation rows collapse to nothing
            if (sp->path.len) {
                if (sp->width <= 0) continue;  // unreadable: its source stays
                drawn = rows_max(1, (int)ceil((double)sp->width / ed->render_char_width_ - 0.05));
            }
            // A formula owns its whole source span: the markup concealed
            // inside it goes with it.
            size_t kept = 0;
            for (size_t i = 0; i < marked; i++) {
                const RowsRun r = runs.items[i];
                if (r.a < sp->col_end && r.b > sp->col_start) continue;
                runs.items[kept++] = r;
            }
            if (kept < marked) {
                memmove(runs.items + kept, runs.items + marked, (runs.len - marked) * sizeof(RowsRun));
                runs.len -= marked - kept;
            }
            marked = kept;
            const RowsRun r = {sp->col_start, sp->col_end, drawn};
            array_push(&runs, r);
        }
    }
    // (A headline is drawn at its own size, with nothing collapsed.)
    if (runs.len == 0 || editor_row_heading_level(buf, row) > 0) {
        array_free(&runs);
        return raw;
    }
    qsort(runs.items, runs.len, sizeof(RowsRun), rows_run_cmp);
    int len = raw, end = 0;
    for (size_t i = 0; i < runs.len; i++) {
        const RowsRun r = runs.items[i];
        if (r.a < end || r.b > raw) continue;  // only the first of an overlapping pair counts
        end = r.b;
        len -= (r.b - r.a) - r.c;
    }
    array_free(&runs);
    return rows_max(1, len);
}

// --- A mepml table row's pictures ---------------------------------------------

int editor_row_table_image_boxes(const EditorState *ed, const BufferCore *buf, int row, EditorCellImageBoxList *out) {
    if (out) out->len = 0;
    if (!ed->org_conceal_visible_ || !ed->org_images_visible_) return 0;
    const MepmlTableImageRowEntry *e = rows_get(&buf->mepml_table_images, row);
    if (!e || !rows_in_range(buf, row)) return 0;
    if (editor_mepml_text_hash(rows_line(buf, row)) != e->value.text_hash) return 0;
    const float cw0 = (float)ed->render_char_width_, lh0 = (float)ed->render_line_height_;
    const float cw = 1.0f < cw0 ? cw0 : 1.0f;
    const float lh = 1.0f < lh0 ? lh0 : 1.0f;
    // A picture fills its cell's width, but never grows past its own
    // pixels, nor taller than 12 lines (a portrait shrinks instead).
    const int max_slots = 12, unknown_slots = 6;
    const float pad = 4.0f;  // px above and below the tallest picture
    EditorCellImageBoxList boxes = ARRAY_INIT;
    float tallest = 0.0f;
    for (size_t i = 0; i < e->value.cells.len; i++) {
        const MepmlTableImage *img = &e->value.cells.items[i];
        EditorCellImageBox b = {img, 0.0f, 0.0f, 0.0f, 0.0f};
        const float bw = (float)img->cols * cw;
        const float box_w = 1.0f < bw ? bw : 1.0f;
        if (img->width > 0 && img->height > 0) {
            float k = 1.0f;
            const float kw = box_w / (float)img->width;
            const float kh = (float)max_slots * lh / (float)img->height;
            if (kw < k) k = kw;
            if (kh < k) k = kh;
            b.w = (float)img->width * k;
            b.h = (float)img->height * k;
        } else {
            b.w = box_w;
            b.h = (float)unknown_slots * lh;
        }
        b.x = (float)img->col * cw + (box_w - b.w) * 0.5f;
        if (tallest < b.h) tallest = b.h;
        array_push(&boxes, b);
    }
    if (boxes.len == 0) {
        array_free(&boxes);
        return 0;
    }
    const int slots = (int)ceilf((tallest + 2.0f * pad) / lh - 1e-3f);
    // Every picture centred in the headroom, so a row of mixed shapes
    // shares one middle line.
    const float room = (float)slots * lh;
    for (size_t i = 0; i < boxes.len; i++) boxes.items[i].y = (room - boxes.items[i].h) * 0.5f;
    if (out) {
        for (size_t i = 0; i < boxes.len; i++) array_push(out, boxes.items[i]);
    }
    array_free(&boxes);
    return slots;
}

// --- Generated rows, fold summaries, tabs ---------------------------------------

const MepmlVirtualBlock *editor_row_virtual_block(const EditorState *ed, const BufferCore *buf, int row) {
    // Drawn even under the cursor, like an inline image.
    if (!ed->org_conceal_visible_) return NULL;
    const MepmlVirtualBlockEntry *e = rows_get(&buf->mepml_virtual_rows, row);
    if (!e || !rows_in_range(buf, row)) return NULL;
    if (editor_mepml_text_hash(rows_line(buf, row)) != e->value.text_hash) return NULL;
    for (size_t i = 0; i < buf->folds.len; i++) {
        const FoldSpan *f = &buf->folds.items[i];
        if (f->closed && f->start_row <= row && f->end_row >= row) return NULL;
    }
    return &e->value;
}

const MepmlFoldSummary *editor_row_fold_summary(const EditorState *ed, const BufferCore *buf, int row, int cursor_row) {
    if (!ed->org_conceal_visible_ || !rows_in_range(buf, row)) return NULL;
    const MepmlFoldSummaryEntry *e = rows_get(&buf->mepml_fold_summaries, row);
    if (!e) return NULL;
    if (row == cursor_row && !e->value.keep_under_cursor && !buf->mepml_view) return NULL;
    if (editor_mepml_text_hash(rows_line(buf, row)) != e->value.text_hash) return NULL;
    return &e->value;
}

int editor_mepml_tab_strip_lines(const MepmlTabRow *row, int cols, int *line_of) {
    int line = 0, used = 0;
    for (size_t t = 0; t < row->titles.len; t++) {
        // One column per codepoint, as the strip is drawn.
        int cw = 2;
        const Str *title = &row->titles.items[t];
        for (size_t i = 0; i < title->len; i++)
            if (((unsigned char)title->ptr[i] & 0xC0) != 0x80) ++cw;
        if (used > 0 && cols > 0 && used + 1 + cw > cols) {
            ++line;
            used = 0;
        }
        used += (used > 0 ? 1 : 0) + cw;
        if (line_of) line_of[t] = line;
    }
    return line;
}

static int rows_pair_cmp(const void *x, const void *y) {
    const EditorRowPair *p = x, *q = y;
    if (p->first != q->first) return p->first < q->first ? -1 : 1;
    if (p->second != q->second) return p->second < q->second ? -1 : 1;
    return 0;
}

void editor_mepml_tab_pins(const BufferCore *buf, int top_row, EditorRowPairList *out) {
    if (buf->mepml_raw) return;
    const IntMap *tabs = &buf->mepml_tab_rows;
    const size_t first = out->len;
    for (size_t i = 0; i < tabs->core.len; i++) {
        const MepmlTabRowEntry *tr = intmap_value_at(tabs, i);
        const int srow = tr->row;
        if (tr->value.footer || tr->value.titles.len == 0 || srow >= top_row) continue;
        // Shown as tabs (a set opened out with zo is plain text), its whole
        // strip above the view.
        bool strip_folded = false;
        for (size_t k = 0; k < buf->folds.len; k++) {
            const FoldSpan *f = &buf->folds.items[k];
            if (f->closed && sv_eq_cstr(str_view(&f->provider), "mepml-tabs") && f->start_row == srow &&
                f->end_row < top_row)
                strip_folded = true;
        }
        if (!strip_folded) continue;
        for (size_t j = 0; j < tabs->core.len; j++) {
            const MepmlTabRowEntry *ft = intmap_value_at(tabs, j);
            if (ft->value.footer && ft->value.set == tr->value.set && ft->row > top_row) {
                const EditorRowPair p = {srow, ft->row};
                array_push(out, p);
            }
        }
    }
    if (out->len > first) qsort(out->items + first, out->len - first, sizeof(EditorRowPair), rows_pair_cmp);
}

void editor_row_image_layout(const EditorState *ed, const OrgImageRender *img, int avail_cols, OrgImageLayout *out) {
    org_image_layout_for(img->width, img->height, (float)ed->render_char_width_, (float)ed->render_line_height_,
                         avail_cols, ed->text_width_ > 0 ? ed->text_width_ : avail_cols, out);
    // A video's transport bar takes the row under its picture.
    if (img->video) out->slots += 1;
}

bool editor_pane_org_plain(const EditorState *ed, const Pane *pane) {
    if (!pane->org_plain) return false;
    const BufferCore *buf = editor_buffer_at_const(ed, pane->buffer_id);
    if (!buf) return false;
    // Org only: a .mepml buffer's own rendering runs off the same
    // concealment machinery but is not what this toggle is about.
    return sv_eq_cstr(editor_filetype_of(str_view(&buf->filename)), "org");
}
