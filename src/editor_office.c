// WYSIWYG office-document panes (.docx/.odt/.rtf): the session store,
// cursor motion, snapshot undo, span formatting, tables, and the
// OfficeNormal / OfficeInsert / OfficeVisual keys. See editor_office.h.

#include "editor_office.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "editor_state.h"
#include "gfx/input.h"

enum { OFFICE_MAX_UNDO = 200 };
static const float kWheelColsPerNotch = 6.0f;
static const float kWheelLinesPerNotch = 3.0f;
static const float kWheelZoomStepPerNotch = 1.25f;

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int mini(int a, int b) { return a < b ? a : b; }
static int maxi(int a, int b) { return a > b ? a : b; }

// --- Sessions -----------------------------------------------------------------------

OfficeSession *editor_office_find(const EditorState *editor, int buffer_id) {
    OfficeSession **slot = intmap_get(&editor->officedocs_, (uint64_t)buffer_id);
    return slot ? *slot : NULL;
}

OfficeSession *editor_office_current(const EditorState *editor) {
    return editor_office_find(editor, editor_office_host_current_buffer(editor));
}

size_t editor_office_count(const EditorState *editor) { return intmap_len(&editor->officedocs_); }

const OfficeSession *editor_office_at(const EditorState *editor, size_t index) {
    OfficeSession **slot = intmap_value_at(&editor->officedocs_, index);
    return slot ? *slot : NULL;
}

static void paras_free(OfficeParaList *l) {
    for (size_t i = 0; i < l->len; i++) office_para_free(&l->items[i]);
    array_free(l);
}

static void paras_copy(OfficeParaList *dst, const OfficeParaList *src) {
    *dst = (OfficeParaList){0};
    for (size_t i = 0; i < src->len; i++) {
        OfficePara p;
        office_para_copy(&p, &src->items[i]);
        array_push(dst, p);
    }
}

static void history_clear(EditorOfficeHistory *h) {
    for (size_t i = 0; i < h->len; i++) paras_free(&h->items[i]);
    h->len = 0;
}

static void free_session(OfficeSession *s) {
    office_doc_free(&s->doc);
    str_free(&s->original_bytes);
    history_clear(&s->undo_stack);
    array_free(&s->undo_stack);
    history_clear(&s->redo_stack);
    array_free(&s->redo_stack);
    array_free(&s->cursor_wrap_lines);
    free(s);
}

OfficeSession *editor_office_create(EditorState *editor, int buffer_id, OfficeDocument *doc, const unsigned char *bytes, size_t len) {
    OfficeSession *s = (OfficeSession *)xmalloc(sizeof *s);
    memset(s, 0, sizeof *s);
    s->buffer_id = buffer_id;
    s->doc = *doc;
    office_doc_init(doc);
    str_append_n(&s->original_bytes, (const char *)bytes, len);
    s->scroll_follow_last_cursor_para = -1;
    s->zoom = 1.0f;
    s->base_font_pt = 15.0f;
    s->theme_colors = true;
    s->in_table_edit = -1;
    s->cursor_wrap_lines_para = -1;
    IntMap *map = &editor->officedocs_;
    if (!map->core.value_size) intmap_init(map, sizeof(OfficeSession *));
    bool added;
    OfficeSession **slot = intmap_put(map, (uint64_t)buffer_id, &added);
    if (!added) free_session(*slot);
    *slot = s;
    return s;
}

void editor_office_free_all(EditorState *editor) {
    IntMap *map = &editor->officedocs_;
    for (size_t i = 0; i < intmap_len(map); i++) free_session(*(OfficeSession **)intmap_value_at(map, i));
    intmap_free(map);
}

bool editor_office_load(StrView path, const unsigned char *bytes, size_t len, OfficeDocument *out, Str *error) {
    if (office_is_docx_path(path)) return office_load_docx(bytes, len, out, error);
    if (office_is_odt_path(path)) return office_load_odt(bytes, len, out, error);
    if (office_is_rtf_path(path)) return office_load_rtf(bytes, len, out, error);
    str_set(error, sv_from_cstr("unsupported office document format"));
    return false;
}

void editor_office_reload(EditorState *editor, int buffer_id, StrView path, const unsigned char *bytes, size_t len) {
    OfficeSession *sess = editor_office_find(editor, buffer_id);
    if (!sess) return;
    OfficeDocument doc;
    office_doc_init(&doc);
    Str error = STR_INIT;
    if (!editor_office_load(path, bytes, len, &doc, &error)) {
        str_set(&editor->status_message_, sv_from_cstr("E-reload: "));
        str_append(&editor->status_message_, str_view(&error));
        str_free(&error);
        office_doc_free(&doc);
        return;
    }
    str_free(&error);
    office_doc_free(&sess->doc);
    sess->doc = doc;
    str_clear(&sess->original_bytes);
    str_append_n(&sess->original_bytes, (const char *)bytes, len);
    sess->cursor_para = 0;
    sess->cursor_col = 0;
    sess->has_selection = false;
    sess->sel_anchor_para = 0;
    sess->sel_anchor_col = 0;
    sess->modified = false;
    history_clear(&sess->undo_stack);
    history_clear(&sess->redo_stack);
    sess->scroll_para = 0;
    sess->scroll_line_in_para = 0;
    sess->scroll_follow_last_cursor_para = -1;
    sess->in_table_edit = -1;
    sess->table_cursor_row = 0;
    sess->table_cursor_col = 0;
}

// --- The UI's per-frame results ---------------------------------------------------

static int max_para(const OfficeSession *sess) { return maxi(0, (int)sess->doc.paragraphs.len - 1); }

void editor_office_resize_viewport(EditorState *editor, int buffer_id, int w, int h) {
    OfficeSession *sess = editor_office_find(editor, buffer_id);
    if (!sess) return;
    sess->viewport_w = w;
    sess->viewport_h = h;
    sess->scroll_para = clampi(sess->scroll_para, 0, max_para(sess));
}

void editor_office_set_scroll(EditorState *editor, int buffer_id, int scroll_para, int scroll_line_in_para) {
    OfficeSession *sess = editor_office_find(editor, buffer_id);
    if (!sess) return;
    sess->scroll_para = clampi(scroll_para, 0, max_para(sess));
    sess->scroll_line_in_para = maxi(0, scroll_line_in_para);
}

void editor_office_set_scroll_follow(EditorState *editor, int buffer_id, int cursor_para) {
    OfficeSession *sess = editor_office_find(editor, buffer_id);
    if (sess) sess->scroll_follow_last_cursor_para = cursor_para;
}

// Jumps the cursor to the start of a given paragraph -- the Outline
// panel's click-to-jump. Without also moving the cursor, DrawPane's own
// scroll-follow-cursor scan would walk scroll_para back toward wherever
// the cursor still sits, undoing the jump.
void editor_office_set_cursor_para(EditorState *editor, int buffer_id, int para) {
    OfficeSession *sess = editor_office_find(editor, buffer_id);
    if (!sess) return;
    sess->cursor_para = clampi(para, 0, max_para(sess));
    sess->cursor_col = 0;
    sess->has_selection = false;
}

void editor_office_set_cursor_wrap_lines(EditorState *editor, int buffer_id, int cursor_para, const EditorOfficeWrapLine *lines, size_t n) {
    OfficeSession *sess = editor_office_find(editor, buffer_id);
    if (!sess) return;
    sess->cursor_wrap_lines_para = cursor_para;
    sess->cursor_wrap_lines.len = 0;
    for (size_t i = 0; i < n; i++) array_push(&sess->cursor_wrap_lines, lines[i]);
}

// --- Cursor -----------------------------------------------------------------------

static int para_len(const OfficeSession *sess, int para) { return (int)sess->doc.paragraphs.items[para].text.len; }
static int cur_len(const OfficeSession *sess) { return para_len(sess, sess->cursor_para); }

bool editor_office_move_visual_line(OfficeSession *sess, int dir) {
    const EditorOfficeWrapLines *lines = &sess->cursor_wrap_lines;
    const bool cache_fresh = sess->cursor_wrap_lines_para == sess->cursor_para && lines->len != 0;
    if (cache_fresh) {
        // Which cached visual line cursor_col is on -- the LAST line whose
        // start it has reached (a contiguous wrap point has line[k].end ==
        // line[k+1].start, and "first line whose end it doesn't exceed"
        // would resolve that shared value one line short).
        int line_index = 0;
        for (int i = 0; i < (int)lines->len; i++) {
            if (lines->items[i].start > sess->cursor_col) break;
            line_index = i;
        }
        const int target_index = line_index + (dir < 0 ? -1 : 1);
        if (target_index >= 0 && target_index < (int)lines->len) {
            // Keep cursor_col's offset into its visual line (a screen-column
            // goal) rather than an absolute byte offset.
            const int offset = sess->cursor_col - lines->items[line_index].start;
            const EditorOfficeWrapLine target = lines->items[target_index];
            sess->cursor_col = clampi(target.start + offset, target.start, target.end);
            return false;  // stayed within the same paragraph
        }
    }
    // Off the paragraph's first/last visual line (or no fresh wrap cache
    // yet): the plain prev/next-paragraph step.
    const int para_count = (int)sess->doc.paragraphs.len;
    const int new_para = clampi(sess->cursor_para + dir, 0, para_count - 1);
    const bool moved = new_para != sess->cursor_para;
    sess->cursor_para = new_para;
    sess->cursor_col = mini(sess->cursor_col, cur_len(sess));
    return moved;
}

// --- Undo -------------------------------------------------------------------------

static void set_status(EditorState *editor, const char *msg) { str_set(&editor->status_message_, sv_from_cstr(msg)); }

void editor_office_push_undo(EditorState *editor) {
    OfficeSession *sess = editor_office_current(editor);
    if (!sess) return;
    OfficeParaList snap;
    paras_copy(&snap, &sess->doc.paragraphs);
    array_push(&sess->undo_stack, snap);
    if (sess->undo_stack.len > OFFICE_MAX_UNDO) {
        paras_free(&sess->undo_stack.items[0]);
        array_remove(&sess->undo_stack, 0);
    }
    history_clear(&sess->redo_stack);
}

static void history_step(OfficeSession *sess, EditorOfficeHistory *from, EditorOfficeHistory *to) {
    OfficeParaList snap;
    paras_copy(&snap, &sess->doc.paragraphs);
    array_push(to, snap);
    // The newest snapshot becomes the document.
    paras_free(&sess->doc.paragraphs);
    sess->doc.paragraphs = from->items[--from->len];
    sess->modified = true;
    sess->cursor_para = clampi(sess->cursor_para, 0, max_para(sess));
    if (sess->doc.paragraphs.len) sess->cursor_col = mini(sess->cursor_col, cur_len(sess));
}

void editor_office_undo(EditorState *editor) {
    OfficeSession *sess = editor_office_current(editor);
    if (!sess) return;
    if (sess->undo_stack.len == 0) {
        set_status(editor, "Already at oldest change");
        return;
    }
    history_step(sess, &sess->undo_stack, &sess->redo_stack);
}

void editor_office_redo(EditorState *editor) {
    OfficeSession *sess = editor_office_current(editor);
    if (!sess) return;
    if (sess->redo_stack.len == 0) {
        set_status(editor, "Already at newest change");
        return;
    }
    history_step(sess, &sess->redo_stack, &sess->undo_stack);
}

// --- Formatting -------------------------------------------------------------------

static bool visual_selection(const EditorState *editor, const OfficeSession *sess) {
    return editor->mode_ == EDITOR_MODE_OFFICE_VISUAL && sess->has_selection;
}

// The selection as [pa:ca, pb:cb], ordered.
static void ordered_selection(const OfficeSession *sess, int *pa, int *ca, int *pb, int *cb) {
    const int ap = sess->sel_anchor_para, ac = sess->sel_anchor_col;
    const int cp = sess->cursor_para, cc = sess->cursor_col;
    if (ap < cp || (ap == cp && ac <= cc)) {
        *pa = ap; *ca = ac; *pb = cp; *cb = cc;
    } else {
        *pa = cp; *ca = cc; *pb = ap; *cb = ac;
    }
}

// Runs `edit` over the Visual selection (ending Visual mode, the cursor
// at the selection's start) or else the character under the cursor.
typedef void (*RangeEdit)(OfficePara *p, int a, int b, void *ctx);

static void over_selection(EditorState *editor, OfficeSession *sess, RangeEdit edit, void *ctx) {
    if (visual_selection(editor, sess)) {
        int pa, ca, pb, cb;
        ordered_selection(sess, &pa, &ca, &pb, &cb);
        OfficePara *paras = sess->doc.paragraphs.items;
        if (pa == pb) {
            edit(&paras[pa], ca, cb, ctx);
        } else {
            edit(&paras[pa], ca, (int)paras[pa].text.len, ctx);
            for (int pi = pa + 1; pi < pb; pi++) edit(&paras[pi], 0, (int)paras[pi].text.len, ctx);
            edit(&paras[pb], 0, cb, ctx);
        }
        sess->has_selection = false;
        sess->cursor_para = pa;
        sess->cursor_col = ca;
        editor->mode_ = EDITOR_MODE_OFFICE_NORMAL;
    } else {
        const int len = cur_len(sess);
        const int a = clampi(sess->cursor_col, 0, len);
        const int b = mini(a + 1, len);
        if (b > a) edit(&sess->doc.paragraphs.items[sess->cursor_para], a, b, ctx);
    }
    sess->modified = true;
}

static void toggle_edit(OfficePara *p, int a, int b, void *ctx) { office_toggle_format(p, a, b, *(const DocFormatFlag *)ctx); }

void editor_office_toggle_format(EditorState *editor, char which) {
    OfficeSession *sess = editor_office_current(editor);
    if (!sess || sess->doc.paragraphs.len == 0) return;
    DocFormatFlag flag = which == 'b' ? DOC_FLAG_BOLD : which == 'i' ? DOC_FLAG_ITALIC : which == 's' ? DOC_FLAG_STRIKE : DOC_FLAG_UNDERLINE;
    editor_office_push_undo(editor);
    over_selection(editor, sess, toggle_edit, &flag);
}

// The format at the selection's first character (or the cursor) -- an
// approximation of office_toggle_format's real all-on check, good enough
// for a toolbar's pressed look.
static bool sampled_format(const EditorState *editor, DocFormat *out) {
    const OfficeSession *sess = editor_office_current(editor);
    if (!sess) return false;
    const int para_count = (int)sess->doc.paragraphs.len;
    if (para_count <= 0) return false;
    int cp, col;
    if (visual_selection(editor, sess)) {
        int pb, cb;
        ordered_selection(sess, &cp, &col, &pb, &cb);
    } else {
        cp = sess->cursor_para;
        col = sess->cursor_col;
    }
    cp = clampi(cp, 0, para_count - 1);
    col = mini(col, para_len(sess, cp));
    const OfficePara *p = &sess->doc.paragraphs.items[cp];
    office_format_at(p->spans.items, p->spans.len, col, out);
    return true;
}

bool editor_office_format_active(const EditorState *editor, char which) {
    DocFormat f;
    if (!sampled_format(editor, &f)) return false;
    return which == 'b' ? f.bold : which == 'i' ? f.italic : which == 's' ? f.strike : f.underline;
}

typedef struct ApplyCtx {
    void (*apply)(DocFormat *fmt, void *ctx);
    void *ctx;
} ApplyCtx;

static void apply_edit(OfficePara *p, int a, int b, void *ctx) {
    const ApplyCtx *c = (const ApplyCtx *)ctx;
    office_set_format_over_range(p, a, b, c->apply, c->ctx);
}

void editor_office_apply_format(EditorState *editor, void (*apply)(DocFormat *fmt, void *ctx), void *ctx) {
    OfficeSession *sess = editor_office_current(editor);
    if (!sess || sess->doc.paragraphs.len == 0) return;
    editor_office_push_undo(editor);
    ApplyCtx c = {apply, ctx};
    over_selection(editor, sess, apply_edit, &c);
}

static void set_family(DocFormat *f, void *ctx) { f->font_family = *(const DocFontFamily *)ctx; }
static void set_size(DocFormat *f, void *ctx) { f->font_size_pt = *(const float *)ctx; }
static void set_color(DocFormat *f, void *ctx) {
    const unsigned char *rgb = (const unsigned char *)ctx;
    f->has_color = true;
    f->color_r = rgb[0];
    f->color_g = rgb[1];
    f->color_b = rgb[2];
}
static void clear_color(DocFormat *f, void *ctx) {
    (void)ctx;
    f->has_color = false;
}
static void set_highlight(DocFormat *f, void *ctx) {
    const unsigned char *rgb = (const unsigned char *)ctx;
    f->has_highlight = true;
    f->highlight_r = rgb[0];
    f->highlight_g = rgb[1];
    f->highlight_b = rgb[2];
}
static void clear_highlight(DocFormat *f, void *ctx) {
    (void)ctx;
    f->has_highlight = false;
}
static void set_super(DocFormat *f, void *ctx) {
    f->superscript = !*(const bool *)ctx;
    f->subscript = false;
}
static void set_sub(DocFormat *f, void *ctx) {
    f->subscript = !*(const bool *)ctx;
    f->superscript = false;
}

void editor_office_set_font_family(EditorState *editor, DocFontFamily family) { editor_office_apply_format(editor, set_family, &family); }
void editor_office_set_font_size(EditorState *editor, float pt) { editor_office_apply_format(editor, set_size, &pt); }
void editor_office_set_color(EditorState *editor, unsigned char r, unsigned char g, unsigned char b) {
    unsigned char rgb[3] = {r, g, b};
    editor_office_apply_format(editor, set_color, rgb);
}
void editor_office_clear_color(EditorState *editor) { editor_office_apply_format(editor, clear_color, NULL); }
void editor_office_set_highlight(EditorState *editor, unsigned char r, unsigned char g, unsigned char b) {
    unsigned char rgb[3] = {r, g, b};
    editor_office_apply_format(editor, set_highlight, rgb);
}
void editor_office_clear_highlight(EditorState *editor) { editor_office_apply_format(editor, clear_highlight, NULL); }

bool editor_office_script_active(const EditorState *editor, bool super) {
    DocFormat f;
    if (!sampled_format(editor, &f)) return false;
    return super ? f.superscript : f.subscript;
}

// Reads the state once (single-char/first-selection-char sample) so the
// whole selection ends up in one consistent state; super- and subscript
// are mutually exclusive.
void editor_office_toggle_script(EditorState *editor, bool super) {
    bool active = editor_office_script_active(editor, super);
    editor_office_apply_format(editor, super ? set_super : set_sub, &active);
}

// The paragraph range alignment / list kind apply to, ending Visual mode.
static void para_range(EditorState *editor, OfficeSession *sess, int *first, int *last) {
    *first = *last = sess->cursor_para;
    if (visual_selection(editor, sess)) {
        *first = mini(sess->sel_anchor_para, sess->cursor_para);
        *last = maxi(sess->sel_anchor_para, sess->cursor_para);
        sess->has_selection = false;
        editor->mode_ = EDITOR_MODE_OFFICE_NORMAL;
    }
}

void editor_office_set_alignment(EditorState *editor, DocAlign align) {
    OfficeSession *sess = editor_office_current(editor);
    if (!sess || sess->doc.paragraphs.len == 0) return;
    editor_office_push_undo(editor);
    int first, last, lo = 0, hi = -1;
    para_range(editor, sess, &first, &last);
    office_para_range(sess->doc.paragraphs.len, first, last, &lo, &hi);
    for (int i = lo; i <= hi; i++) sess->doc.paragraphs.items[i].align = align;
    sess->modified = true;
}

bool editor_office_alignment_active(const EditorState *editor, DocAlign align) {
    const OfficeSession *sess = editor_office_current(editor);
    if (!sess) return false;
    const int cp = clampi(sess->cursor_para, 0, (int)sess->doc.paragraphs.len - 1);
    return cp >= 0 && sess->doc.paragraphs.items[cp].align == align;
}

void editor_office_set_list_kind(EditorState *editor, DocListKind kind) {
    OfficeSession *sess = editor_office_current(editor);
    if (!sess || sess->doc.paragraphs.len == 0) return;
    editor_office_push_undo(editor);
    int first, last, lo = 0, hi = -1;
    para_range(editor, sess, &first, &last);
    // Press-again-to-undo: if every paragraph in range already has `kind`,
    // clear back to none instead of re-applying it.
    bool all_already = true;
    for (int i = first; i <= last && all_already; i++)
        if (sess->doc.paragraphs.items[i].list_kind != kind) all_already = false;
    office_para_range(sess->doc.paragraphs.len, first, last, &lo, &hi);
    for (int i = lo; i <= hi; i++) sess->doc.paragraphs.items[i].list_kind = all_already ? DOC_LIST_NONE : kind;
    sess->modified = true;
}

bool editor_office_list_kind_active(const EditorState *editor, DocListKind kind) {
    const OfficeSession *sess = editor_office_current(editor);
    if (!sess) return false;
    const int cp = clampi(sess->cursor_para, 0, (int)sess->doc.paragraphs.len - 1);
    return cp >= 0 && sess->doc.paragraphs.items[cp].list_kind == kind;
}

// --- Insertion --------------------------------------------------------------------

void editor_office_insert_text(EditorState *editor, StrView utf8) {
    OfficeSession *sess = editor_office_current(editor);
    if (!sess || sess->doc.paragraphs.len == 0 || utf8.len == 0) return;
    editor_office_push_undo(editor);
    office_apply_insert(&sess->doc.paragraphs.items[sess->cursor_para], sess->cursor_col, utf8);
    sess->cursor_col += (int)utf8.len;
    sess->modified = true;
}

void editor_office_insert_math(EditorState *editor, int buffer_id, StrView latex) {
    if (latex.len == 0) return;
    OfficeSession *sess = editor_office_find(editor, buffer_id);
    if (!sess || sess->doc.paragraphs.len == 0) return;
    editor_office_push_undo(editor);
    OfficePara *p = &sess->doc.paragraphs.items[sess->cursor_para];
    const int start = sess->cursor_col;
    office_apply_insert(p, start, latex);
    // office_apply_insert already shifted every span at/after `start`; a
    // fresh math span for exactly the inserted range is added directly,
    // then coalesced like any parser-built span list.
    DocSpan span;
    span.start = start;
    span.end = start + (int)latex.len;
    doc_format_init(&span.fmt);
    span.fmt.math = true;
    array_push(&p->spans, span);
    office_coalesce_spans(&p->spans);
    sess->cursor_col = start + (int)latex.len;
    sess->modified = true;
}

void editor_office_insert_table(EditorState *editor, int buffer_id, int rows, int cols) {
    OfficeSession *sess = editor_office_find(editor, buffer_id);
    if (!sess || sess->doc.paragraphs.len == 0) return;
    editor_office_push_undo(editor);
    OfficeTable table;
    office_table_init(&table);
    table.rows = rows;
    table.cols = cols;
    for (size_t i = 0; i < (size_t)rows * (size_t)cols; i++) strlist_push(&table.cells, sv_from_cstr(""));
    array_push(&sess->doc.tables, table);
    const int table_ref = (int)sess->doc.tables.len - 1;
    sess->doc.paragraphs.items[sess->cursor_para].table_ref = table_ref;
    sess->modified = true;
    editor_office_enter_table(editor, table_ref);
}

void editor_office_insert_image(EditorState *editor, int buffer_id, StrView bytes, int natural_w, int natural_h) {
    OfficeSession *sess = editor_office_find(editor, buffer_id);
    if (!sess || sess->doc.paragraphs.len == 0) return;
    editor_office_push_undo(editor);
    OfficeImage img;
    office_image_init(&img);
    img.bytes = str_from(bytes);
    img.natural_w = natural_w;
    img.natural_h = natural_h;
    array_push(&sess->doc.images, img);
    sess->doc.paragraphs.items[sess->cursor_para].image_ref = (int)sess->doc.images.len - 1;
    sess->modified = true;
}

// --- Tables, zoom, wheel ------------------------------------------------------------

void editor_office_enter_table(EditorState *editor, int table_ref) {
    OfficeSession *sess = editor_office_current(editor);
    if (!sess) return;
    if (table_ref < 0 || table_ref >= (int)sess->doc.tables.len) return;
    sess->in_table_edit = table_ref;
    sess->table_cursor_row = 0;
    sess->table_cursor_col = 0;
    sess->table_cell_editing = false;
}

void editor_office_exit_table(EditorState *editor) {
    OfficeSession *sess = editor_office_current(editor);
    if (!sess) return;
    sess->in_table_edit = -1;
    sess->table_cell_editing = false;
}

void editor_office_move_table_cell(EditorState *editor, int dr, int dc) {
    OfficeSession *sess = editor_office_current(editor);
    if (!sess) return;
    if (sess->in_table_edit < 0 || sess->in_table_edit >= (int)sess->doc.tables.len) return;
    const OfficeTable *t = &sess->doc.tables.items[sess->in_table_edit];
    sess->table_cursor_row = clampi(sess->table_cursor_row + dr, 0, t->rows - 1);
    sess->table_cursor_col = clampi(sess->table_cursor_col + dc, 0, t->cols - 1);
}

void editor_office_set_zoom(EditorState *editor, float factor) {
    OfficeSession *sess = editor_office_current(editor);
    if (!sess) return;
    const float z = sess->zoom * factor;
    sess->zoom = z < 0.5f ? 0.5f : z > 3.0f ? 3.0f : z;
}

static bool ctrl_down(void) { return gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL); }
static bool shift_down(void) { return gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT); }
static bool held(GfxKey key) { return gfx_is_key_pressed(key) || gfx_is_key_pressed_repeat(key); }

static int wheel_steps(float *accum, float delta, float units_per_notch) {
    *accum += delta * units_per_notch;
    const int steps = (int)*accum;  // truncates toward zero
    *accum -= (float)steps;
    return steps;
}

void editor_office_wheel(EditorState *editor, float dx, float dy) {
    OfficeSession *sess = editor_office_current(editor);
    if (!sess) return;
    const int para_count = (int)sess->doc.paragraphs.len;
    if (para_count <= 0) return;
    // Ctrl-scroll zooms instead of moving the cursor, checked before the
    // table exit below so a zoom gesture does not also leave a table.
    if (ctrl_down() && dy != 0.0f) {
        editor_office_set_zoom(editor, powf(kWheelZoomStepPerNotch, dy));
        return;
    }
    if (sess->in_table_edit >= 0) {
        // Scrolling away from a table exits cell/table navigation.
        sess->in_table_edit = -1;
        sess->table_cell_editing = false;
    }
    if (dy != 0.0f) {
        const int steps = wheel_steps(&editor->wheel_accum_office_para_, -dy, kWheelLinesPerNotch);
        if (steps != 0) {
            sess->cursor_para = clampi(sess->cursor_para + steps, 0, para_count - 1);
            sess->cursor_col = mini(sess->cursor_col, cur_len(sess));
        }
    }
    if (dx != 0.0f) {
        const int steps = wheel_steps(&editor->wheel_accum_office_col_, dx, kWheelColsPerNotch);
        if (steps != 0) sess->cursor_col = clampi(sess->cursor_col + steps, 0, cur_len(sess));
    }
}

// --- Keys -------------------------------------------------------------------------

// Ctrl+= / Ctrl+-: document zoom, from every office mode.
static bool zoom_keys(EditorState *editor, OfficeSession *sess) {
    const bool ctrl = ctrl_down();
    float factor = 0.0f;
    if (ctrl && held(GFX_KEY_EQUAL)) factor = 1.1f;
    else if (ctrl && held(GFX_KEY_MINUS)) factor = 1.0f / 1.1f;
    if (factor == 0.0f) return false;
    editor_office_set_zoom(editor, factor);
    char msg[64];
    snprintf(msg, sizeof msg, "Document zoom: %d%%", (int)lroundf(sess->zoom * 100.0f));
    set_status(editor, msg);
    return true;
}

static OfficeSession *session_or_normal(EditorState *editor) {
    OfficeSession *sess = editor_office_current(editor);
    if (!sess) editor->mode_ = EDITOR_MODE_NORMAL;
    return sess;
}

// Moves the cursor to a clamped paragraph, entering a table if an actual
// move lands on a paragraph anchoring one. (A no-op move at the first or
// last paragraph must not re-enter: Escape out of a table at the document's
// edge, then k/j to leave, would otherwise re-trap the cursor.)
static void goto_para(EditorState *editor, OfficeSession *sess, int new_para) {
    const int clamped = clampi(new_para, 0, (int)sess->doc.paragraphs.len - 1);
    const bool moved = clamped != sess->cursor_para;
    sess->cursor_para = clamped;
    sess->cursor_col = mini(sess->cursor_col, cur_len(sess));
    if (moved) {
        const int tref = sess->doc.paragraphs.items[sess->cursor_para].table_ref;
        if (tref >= 0) editor_office_enter_table(editor, tref);
    }
}

static void enter_table_after_move(EditorState *editor, OfficeSession *sess) {
    const int tref = sess->doc.paragraphs.items[sess->cursor_para].table_ref;
    if (tref >= 0) editor_office_enter_table(editor, tref);
}

// Table-cell navigation: hjkl/arrows/Tab move between cells; stepping off
// the top/bottom row exits onto the neighbouring paragraph, the left/right
// edges clamp.
static void table_nav_input(EditorState *editor, OfficeSession *sess) {
    if (gfx_is_key_pressed(GFX_KEY_ESCAPE)) {
        editor_office_exit_table(editor);
        return;
    }
    const OfficeTable *t = &sess->doc.tables.items[sess->in_table_edit];
    const int rows = t->rows, cols = t->cols;
    if (held(GFX_KEY_J) || held(GFX_KEY_DOWN)) {
        if (sess->table_cursor_row + 1 < rows) {
            editor_office_move_table_cell(editor, 1, 0);
        } else {
            editor_office_exit_table(editor);
            goto_para(editor, sess, sess->cursor_para + 1);
            sess->cursor_col = 0;
        }
    } else if (held(GFX_KEY_K) || held(GFX_KEY_UP)) {
        if (sess->table_cursor_row > 0) {
            editor_office_move_table_cell(editor, -1, 0);
        } else {
            editor_office_exit_table(editor);
            goto_para(editor, sess, sess->cursor_para - 1);
            sess->cursor_col = cur_len(sess);
        }
    } else if (held(GFX_KEY_H) || held(GFX_KEY_LEFT)) {
        editor_office_move_table_cell(editor, 0, -1);
    } else if (held(GFX_KEY_L) || held(GFX_KEY_RIGHT)) {
        editor_office_move_table_cell(editor, 0, 1);
    } else if (held(GFX_KEY_TAB)) {
        if (!shift_down()) {
            if (sess->table_cursor_col + 1 < cols) editor_office_move_table_cell(editor, 0, 1);
            else if (sess->table_cursor_row + 1 < rows) editor_office_move_table_cell(editor, 1, -sess->table_cursor_col);
        } else {
            if (sess->table_cursor_col > 0) editor_office_move_table_cell(editor, 0, -1);
            else if (sess->table_cursor_row > 0) editor_office_move_table_cell(editor, -1, cols - 1 - sess->table_cursor_col);
        }
    }
    for (int tcp = gfx_get_char_pressed(); tcp > 0; tcp = gfx_get_char_pressed()) {
        if (tcp == 'i' || tcp == 'a') {
            editor_office_push_undo(editor);
            sess->table_cell_editing = true;
            // `t` is the table this frame started in (the undo push copies
            // paragraphs only, so it stays valid), even if a key above
            // just left it.
            sess->table_cell_col = tcp == 'i' ? 0 : (int)office_table_cell(t, sess->table_cursor_row, sess->table_cursor_col)->len;
            editor->mode_ = EDITOR_MODE_OFFICE_INSERT;
            return;
        }
        if (tcp == ':') {
            editor_office_host_enter_command(editor);
            return;
        }
    }
}

void editor_office_handle_normal_input(EditorState *editor) {
    OfficeSession *sess = session_or_normal(editor);
    if (!sess) return;
    const int para_count = (int)sess->doc.paragraphs.len;
    if (para_count <= 0) return;
    // Zoom first, so Ctrl+= and Ctrl+- work from every reading state.
    if (zoom_keys(editor, sess)) return;

    if (sess->in_table_edit >= 0 && !sess->table_cell_editing) {
        table_nav_input(editor, sess);
        return;
    }

    // h/l move within the paragraph's flat text; j/k move by visual
    // (word-wrapped) line when the UI's wrap cache is fresh, falling back
    // to a paragraph step (and table entry on an actual paragraph change).
    if (held(GFX_KEY_H) || held(GFX_KEY_LEFT)) sess->cursor_col = maxi(0, sess->cursor_col - 1);
    if (held(GFX_KEY_L) || held(GFX_KEY_RIGHT)) sess->cursor_col = mini(cur_len(sess), sess->cursor_col + 1);
    if (held(GFX_KEY_J) || held(GFX_KEY_DOWN)) {
        if (editor_office_move_visual_line(sess, 1)) enter_table_after_move(editor, sess);
    }
    if (held(GFX_KEY_K) || held(GFX_KEY_UP)) {
        if (editor_office_move_visual_line(sess, -1)) enter_table_after_move(editor, sess);
    }

    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        if (cp == ':') {
            editor_office_host_enter_command(editor);
            return;  // no longer OfficeNormal -- stop draining as this mode
        } else if (cp == (int)editor->leader_key_ && editor_office_host_leader(editor)) {
            return;
        } else if (cp == 'g') {
            // gg -> first paragraph.
            if (editor->pending_g_) {
                editor->pending_g_ = false;
                goto_para(editor, sess, 0);
                sess->cursor_col = 0;
            } else {
                editor->pending_g_ = true;
            }
        } else if (cp == 'G') {
            editor->pending_g_ = false;
            goto_para(editor, sess, para_count - 1);
            sess->cursor_col = 0;
        } else if (cp == '0') {
            editor->pending_g_ = false;
            sess->cursor_col = 0;
        } else if (cp == '$') {
            editor->pending_g_ = false;
            sess->cursor_col = cur_len(sess);
        } else if (cp == 'i') {
            editor->pending_g_ = false;
            editor_office_push_undo(editor);
            editor->mode_ = EDITOR_MODE_OFFICE_INSERT;
            return;
        } else if (cp == 'a') {
            editor->pending_g_ = false;
            editor_office_push_undo(editor);
            sess->cursor_col = mini(cur_len(sess), sess->cursor_col + 1);
            editor->mode_ = EDITOR_MODE_OFFICE_INSERT;
            return;
        } else if (cp == 'v') {
            editor->pending_g_ = false;
            sess->has_selection = true;
            sess->sel_anchor_para = sess->cursor_para;
            sess->sel_anchor_col = sess->cursor_col;
            editor->mode_ = EDITOR_MODE_OFFICE_VISUAL;
            return;
        } else if (cp == 'u') {
            editor->pending_g_ = false;
            editor_office_undo(editor);
        } else {
            editor->pending_g_ = false;
        }
    }
    const bool ctrl = ctrl_down();
    // Ctrl-R is the theme toggle (as in every other rendered document), so
    // redo is on Ctrl-Y, as in the slide editor.
    if (ctrl && gfx_is_key_pressed(GFX_KEY_R)) {
        sess->theme_colors = !sess->theme_colors;
        set_status(editor, sess->theme_colors ? "Document: theme colours" : "Document: paper (the document's own colours)");
    }
    if (ctrl && gfx_is_key_pressed(GFX_KEY_Y)) editor_office_redo(editor);
    if (ctrl && (held(GFX_KEY_D) || held(GFX_KEY_U))) {
        const bool down = held(GFX_KEY_D);
        // Half a screen in paragraphs, approximated from the body font's
        // line height (word-wrap needs the UI's font metrics).
        const float lh = sess->base_font_pt * sess->zoom * 1.35f;
        const float line_h = lh > 1.0f ? lh : 1.0f;
        const int half_page = maxi(1, (int)((float)sess->viewport_h / (2.0f * line_h)));
        goto_para(editor, sess, sess->cursor_para + (down ? half_page : -half_page));
    }
}

// Table-cell text editing: a cell is plain single-line text, so Enter ends
// the edit like Escape, and only printable ASCII goes in.
static void cell_insert_input(EditorState *editor, OfficeSession *sess) {
    OfficeTable *t = &sess->doc.tables.items[sess->in_table_edit];
    Str *cell = office_table_cell(t, sess->table_cursor_row, sess->table_cursor_col);
    int *cc = &sess->table_cell_col;
    *cc = clampi(*cc, 0, (int)cell->len);
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE || key == GFX_KEY_ENTER) {
            sess->table_cell_editing = false;
            editor->mode_ = EDITOR_MODE_OFFICE_NORMAL;
            return;
        } else if (key == GFX_KEY_BACKSPACE) {
            if (*cc > 0) {
                str_erase(cell, (size_t)(*cc - 1), 1);
                (*cc)--;
                sess->modified = true;
            }
        } else if (key == GFX_KEY_DELETE) {
            if (*cc < (int)cell->len) {
                str_erase(cell, (size_t)*cc, 1);
                sess->modified = true;
            }
        } else if (key == GFX_KEY_LEFT) {
            *cc = maxi(0, *cc - 1);
        } else if (key == GFX_KEY_RIGHT) {
            *cc = mini((int)cell->len, *cc + 1);
        }
    }
    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        if (cp >= 32 && cp <= 126) {
            const char ch = (char)cp;
            str_insert(cell, (size_t)*cc, sv_make(&ch, 1));
            (*cc)++;
            sess->modified = true;
        }
    }
}

void editor_office_handle_insert_input(EditorState *editor) {
    OfficeSession *sess = session_or_normal(editor);
    if (!sess) return;
    if (zoom_keys(editor, sess)) return;
    if (sess->in_table_edit >= 0 && sess->table_cell_editing) {
        cell_insert_input(editor, sess);
        return;
    }

    bool escape = false, enter = false, backspace = false, del = false;
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) escape = true;
        else if (key == GFX_KEY_ENTER) enter = true;
        else if (key == GFX_KEY_BACKSPACE) backspace = true;
        else if (key == GFX_KEY_DELETE) del = true;
    }
    if (escape) {
        editor->mode_ = EDITOR_MODE_OFFICE_NORMAL;
        sess->cursor_col = maxi(0, mini(sess->cursor_col, cur_len(sess)));
        return;
    }

    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        if (cp >= 32 && cp <= 126) {
            const char ch = (char)cp;
            office_apply_insert(&sess->doc.paragraphs.items[sess->cursor_para], sess->cursor_col, sv_make(&ch, 1));
            sess->cursor_col++;
            sess->modified = true;
        }
    }

    OfficeParaList *paras = &sess->doc.paragraphs;
    if (enter || gfx_is_key_pressed_repeat(GFX_KEY_ENTER)) {
        OfficePara second;
        office_split_para(&paras->items[sess->cursor_para], sess->cursor_col, &second);
        array_insert(paras, (size_t)sess->cursor_para + 1, second);
        sess->cursor_para++;
        sess->cursor_col = 0;
        sess->modified = true;
    }
    if (backspace || gfx_is_key_pressed_repeat(GFX_KEY_BACKSPACE)) {
        if (sess->cursor_col > 0) {
            office_apply_delete(&paras->items[sess->cursor_para], sess->cursor_col - 1, sess->cursor_col);
            sess->cursor_col--;
            sess->modified = true;
        } else if (sess->cursor_para > 0) {
            const int prev_len = para_len(sess, sess->cursor_para - 1);
            office_merge_paras(&paras->items[sess->cursor_para - 1], &paras->items[sess->cursor_para]);
            office_para_free(&paras->items[sess->cursor_para]);
            array_remove(paras, (size_t)sess->cursor_para);
            sess->cursor_para--;
            sess->cursor_col = prev_len;
            sess->modified = true;
        }
    }
    if (del || gfx_is_key_pressed_repeat(GFX_KEY_DELETE)) {
        if (sess->cursor_col < cur_len(sess)) {
            office_apply_delete(&paras->items[sess->cursor_para], sess->cursor_col, sess->cursor_col + 1);
            sess->modified = true;
        } else if (sess->cursor_para + 1 < (int)paras->len) {
            office_merge_paras(&paras->items[sess->cursor_para], &paras->items[sess->cursor_para + 1]);
            office_para_free(&paras->items[sess->cursor_para + 1]);
            array_remove(paras, (size_t)sess->cursor_para + 1);
            sess->modified = true;
        }
    }
    if (held(GFX_KEY_LEFT)) sess->cursor_col = maxi(0, sess->cursor_col - 1);
    if (held(GFX_KEY_RIGHT)) sess->cursor_col = mini(cur_len(sess), sess->cursor_col + 1);
    if (held(GFX_KEY_UP)) editor_office_move_visual_line(sess, -1);
    if (held(GFX_KEY_DOWN)) editor_office_move_visual_line(sess, 1);
}

void editor_office_handle_visual_input(EditorState *editor) {
    OfficeSession *sess = session_or_normal(editor);
    if (!sess) return;
    if (zoom_keys(editor, sess)) return;
    const int para_count = (int)sess->doc.paragraphs.len;
    if (para_count <= 0) {
        editor->mode_ = EDITOR_MODE_OFFICE_NORMAL;
        return;
    }
    if (held(GFX_KEY_H) || held(GFX_KEY_LEFT)) sess->cursor_col = maxi(0, sess->cursor_col - 1);
    if (held(GFX_KEY_L) || held(GFX_KEY_RIGHT)) sess->cursor_col = mini(cur_len(sess), sess->cursor_col + 1);
    // Visual-line motion with no table auto-entry (this mode never had it).
    if (held(GFX_KEY_J) || held(GFX_KEY_DOWN)) editor_office_move_visual_line(sess, 1);
    if (held(GFX_KEY_K) || held(GFX_KEY_UP)) editor_office_move_visual_line(sess, -1);

    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        if (cp == 'g') {
            if (editor->pending_g_) {
                editor->pending_g_ = false;
                sess->cursor_para = 0;
                sess->cursor_col = 0;
            } else {
                editor->pending_g_ = true;
            }
        } else if (cp == 'G') {
            editor->pending_g_ = false;
            sess->cursor_para = para_count - 1;
            sess->cursor_col = cur_len(sess);
        } else if (cp == '0') {
            editor->pending_g_ = false;
            sess->cursor_col = 0;
        } else if (cp == '$') {
            editor->pending_g_ = false;
            sess->cursor_col = cur_len(sess);
        } else if (cp == 'b' || cp == 'i' || cp == 'u' || cp == 's') {
            editor->pending_g_ = false;
            editor_office_toggle_format(editor, (char)cp);
            return;
        } else if (cp == 'c' || cp == 'L' || cp == 'r' || cp == 'f') {
            // Alignment: c=center, L=left (lowercase l is cursor-right),
            // r=right, f=full/justify (j is cursor-down).
            editor->pending_g_ = false;
            editor_office_set_alignment(editor, cp == 'c'   ? DOC_ALIGN_CENTER
                                                : cp == 'L' ? DOC_ALIGN_LEFT
                                                : cp == 'r' ? DOC_ALIGN_RIGHT
                                                            : DOC_ALIGN_JUSTIFY);
            return;
        } else if (cp == '*' || cp == '#') {
            editor->pending_g_ = false;
            editor_office_set_list_kind(editor, cp == '*' ? DOC_LIST_BULLET : DOC_LIST_NUMBERED);
            return;
        } else if (cp == '^' || cp == '_') {
            editor->pending_g_ = false;
            editor_office_toggle_script(editor, cp == '^');
            return;
        } else {
            editor->pending_g_ = false;
        }
    }

    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) {
            sess->has_selection = false;
            editor->mode_ = EDITOR_MODE_OFFICE_NORMAL;
            return;
        }
    }
}
