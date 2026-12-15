// A buffer's rendered-in-place records and the editor logic around them
// (editor_org_render.h). Ported from editor_org_render.cpp.

#include "editor_org_render.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/mem.h"
#include "editor_buffer_core.h"
#include "editor_inline_video.h"
#include "editor_org.h"
#include "editor_state.h"
#include "image_codec.h"
#include "svg_raster.h"

// --- Records -----------------------------------------------------------------

void org_image_render_init(OrgImageRender *r) {
    memset(r, 0, sizeof *r);
    r->reveal_first = -1;
    r->reveal_last = -1;
}

void org_image_render_free(OrgImageRender *r) {
    str_free(&r->path);
    org_image_render_init(r);
}

void org_image_render_copy(OrgImageRender *dst, const OrgImageRender *src) {
    if (dst == src) return;
    Str path = str_from(str_view(&src->path));
    str_free(&dst->path);
    *dst = *src;
    dst->path = path;
}

void org_image_render_move(OrgImageRender *dst, OrgImageRender *src) {
    if (dst == src) return;
    str_free(&dst->path);
    *dst = *src;
    org_image_render_init(src);
}

void org_rendered_lines_copy(MepmlRenderedLines *dst, const MepmlRenderedLines *src) {
    if (dst == src) return;
    MepmlRenderedLines out = {NULL, 0, 0};
    for (size_t i = 0; i < src->len; i++) {
        const MepmlRenderedLine *l = &src->items[i];
        MepmlRenderedLine c;
        mepml_rendered_line_init(&c);
        str_set(&c.text, str_view(&l->text));
        for (size_t k = 0; k < l->spans.len; k++) {
            MepmlRenderedSpan s = l->spans.items[k];
            s.hl = str_from(str_view(&l->spans.items[k].hl));
            array_push(&c.spans, s);
        }
        c.target_line = l->target_line;
        array_push(&out, c);
    }
    mepml_rendered_lines_free(dst);
    *dst = out;
}

void org_latex_render_init(OrgLatexRender *r) {
    memset(r, 0, sizeof *r);
    r->slots = 1;
    r->term_run = -1;
    r->styled_scale = 1.0f;
}

void org_latex_render_free(OrgLatexRender *r) {
    str_free(&r->path);
    str_free(&r->html);
    str_free(&r->base_dir);
    mepml_rendered_lines_free(&r->styled);
    org_latex_render_init(r);
}

void org_latex_render_copy(OrgLatexRender *dst, const OrgLatexRender *src) {
    if (dst == src) return;
    OrgLatexRender c = *src;
    c.path = str_from(str_view(&src->path));
    c.html = str_from(str_view(&src->html));
    c.base_dir = str_from(str_view(&src->base_dir));
    c.styled = (MepmlRenderedLines){NULL, 0, 0};
    org_rendered_lines_copy(&c.styled, &src->styled);
    org_latex_render_free(dst);
    *dst = c;
}

void org_latex_render_move(OrgLatexRender *dst, OrgLatexRender *src) {
    if (dst == src) return;
    org_latex_render_free(dst);
    *dst = *src;
    org_latex_render_init(src);
}

void org_latex_inline_span_init(OrgLatexInlineSpan *s) {
    memset(s, 0, sizeof *s);
    s->first_row = -1;
    s->last_row = -1;
    s->baseline = -1.0f;
}

void org_latex_inline_span_free(OrgLatexInlineSpan *s) {
    str_free(&s->path);
    org_latex_inline_span_init(s);
}

void org_latex_inline_span_copy(OrgLatexInlineSpan *dst, const OrgLatexInlineSpan *src) {
    if (dst == src) return;
    Str path = str_from(str_view(&src->path));
    str_free(&dst->path);
    *dst = *src;
    dst->path = path;
}

void org_latex_inline_span_move(OrgLatexInlineSpan *dst, OrgLatexInlineSpan *src) {
    if (dst == src) return;
    str_free(&dst->path);
    *dst = *src;
    org_latex_inline_span_init(src);
}

void org_latex_inline_span_list_free(OrgLatexInlineSpanList *l) {
    for (size_t i = 0; i < l->len; i++) org_latex_inline_span_free(&l->items[i]);
    array_free(l);
}

void org_latex_preview_init(OrgLatexPreview *p) {
    memset(p, 0, sizeof *p);
    p->first_row = -1;
    p->last_row = -1;
}

void org_latex_preview_free(OrgLatexPreview *p) {
    str_free(&p->path);
    str_free(&p->tex);
    str_free(&p->path_tex);
    org_latex_preview_init(p);
}

void org_latex_preview_copy(OrgLatexPreview *dst, const OrgLatexPreview *src) {
    if (dst == src) return;
    OrgLatexPreview c = *src;
    c.path = str_from(str_view(&src->path));
    c.tex = str_from(str_view(&src->tex));
    c.path_tex = str_from(str_view(&src->path_tex));
    org_latex_preview_free(dst);
    *dst = c;
}

void org_latex_preview_move(OrgLatexPreview *dst, OrgLatexPreview *src) {
    if (dst == src) return;
    org_latex_preview_free(dst);
    *dst = *src;
    org_latex_preview_init(src);
}

// Sets the preview to one fragment (its strings copied; tex / path_tex empty).
static void preview_set_fragment(OrgLatexPreview *p, StrView path, int first, int last, int col) {
    org_latex_preview_free(p);
    p->path = str_from(path);
    p->first_row = first;
    p->last_row = last;
    p->col = col;
}

// --- Row map entries -----------------------------------------------------------

void org_image_row_entry_init(void *e) { org_image_render_init(&((OrgImageRowEntry *)e)->value); }
void org_image_row_entry_free(void *e) { org_image_render_free(&((OrgImageRowEntry *)e)->value); }
void org_image_row_entry_copy(void *dst, const void *src) {
    OrgImageRowEntry *d = dst;
    const OrgImageRowEntry *s = src;
    d->row = s->row;
    org_image_render_init(&d->value);
    org_image_render_copy(&d->value, &s->value);
}

void org_latex_row_entry_init(void *e) { org_latex_render_init(&((OrgLatexRowEntry *)e)->value); }
void org_latex_row_entry_free(void *e) { org_latex_render_free(&((OrgLatexRowEntry *)e)->value); }
void org_latex_row_entry_copy(void *dst, const void *src) {
    OrgLatexRowEntry *d = dst;
    const OrgLatexRowEntry *s = src;
    d->row = s->row;
    org_latex_render_init(&d->value);
    org_latex_render_copy(&d->value, &s->value);
}

void org_latex_inline_row_entry_init(void *e) {
    OrgLatexInlineRowEntry *x = e;
    x->value = (OrgLatexInlineSpanList){NULL, 0, 0};
}
void org_latex_inline_row_entry_free(void *e) { org_latex_inline_span_list_free(&((OrgLatexInlineRowEntry *)e)->value); }
void org_latex_inline_row_entry_copy(void *dst, const void *src) {
    OrgLatexInlineRowEntry *d = dst;
    const OrgLatexInlineRowEntry *s = src;
    d->row = s->row;
    d->value = (OrgLatexInlineSpanList){NULL, 0, 0};
    for (size_t i = 0; i < s->value.len; i++) {
        OrgLatexInlineSpan sp;
        org_latex_inline_span_init(&sp);
        org_latex_inline_span_copy(&sp, &s->value.items[i]);
        array_push(&d->value, sp);
    }
}

void org_table_wrap_row_init(OrgTableWrapRow *r) { memset(r, 0, sizeof *r); }

void org_table_wrap_row_free(OrgTableWrapRow *r) {
    org_table_wrap_lines_free(&r->lines);
    array_free(&r->caret);
    for (size_t i = 0; i < r->runs.len; i++) org_table_wrap_run_free(&r->runs.items[i]);
    array_free(&r->runs);
    org_table_wrap_row_init(r);
}

void org_table_wrap_row_copy(OrgTableWrapRow *dst, const OrgTableWrapRow *src) {
    OrgTableWrapRow c;
    org_table_wrap_row_init(&c);
    array_reserve(&c.lines, src->lines.len);
    for (size_t i = 0; i < src->lines.len; i++) org_table_wrap_line_copy(&c.lines.items[c.lines.len++], &src->lines.items[i]);
    c.indent = src->indent;
    c.width = src->width;
    for (size_t i = 0; i < src->caret.len; i++) array_push(&c.caret, src->caret.items[i]);
    array_reserve(&c.runs, src->runs.len);
    for (size_t i = 0; i < src->runs.len; i++) org_table_wrap_run_copy(&c.runs.items[c.runs.len++], &src->runs.items[i]);
    c.hashed = src->hashed;
    c.text_hash = src->text_hash;
    org_table_wrap_row_free(dst);
    *dst = c;
}

void org_table_wrap_row_entry_init(void *e) { org_table_wrap_row_init(&((OrgTableWrapRowEntry *)e)->value); }
void org_table_wrap_row_entry_free(void *e) { org_table_wrap_row_free(&((OrgTableWrapRowEntry *)e)->value); }
void org_table_wrap_row_entry_copy(void *dst, const void *src) {
    OrgTableWrapRowEntry *d = dst;
    const OrgTableWrapRowEntry *s = src;
    d->row = s->row;
    org_table_wrap_row_init(&d->value);
    org_table_wrap_row_copy(&d->value, &s->value);
}

void org_link_span_row_entry_init(void *e) { memset(&((OrgLinkSpanRowEntry *)e)->value, 0, sizeof(OrgDocLinkSpanArray)); }
void org_link_span_row_entry_free(void *e) { org_link_spans_free(&((OrgLinkSpanRowEntry *)e)->value); }
void org_link_span_row_entry_copy(void *dst, const void *src) {
    OrgLinkSpanRowEntry *d = dst;
    const OrgLinkSpanRowEntry *s = src;
    d->row = s->row;
    memset(&d->value, 0, sizeof d->value);
    array_reserve(&d->value, s->value.len);
    for (size_t i = 0; i < s->value.len; i++) org_link_span_copy(&d->value.items[d->value.len++], &s->value.items[i]);
}

void org_lsp_status_row_entry_init(void *e) { org_lsp_status_init(&((OrgLspStatusRowEntry *)e)->value); }
void org_lsp_status_row_entry_free(void *e) { org_lsp_status_free(&((OrgLspStatusRowEntry *)e)->value); }
void org_lsp_status_row_entry_copy(void *dst, const void *src) {
    OrgLspStatusRowEntry *d = dst;
    const OrgLspStatusRowEntry *s = src;
    d->row = s->row;
    org_lsp_status_copy(&d->value, &s->value);
}

// --- Row maps --------------------------------------------------------------------

static uint64_t row_key(int row) { return (uint64_t)(int64_t)row; }

void *editor_org_row_map_get(const IntMap *m, int row) {
    if (m->core.len == 0) return NULL;
    return intmap_get(m, row_key(row));
}

void *editor_org_row_map_put(IntMap *m, int row, size_t entry_size, void (*init)(void *), bool *added) {
    if (m->core.value_size == 0) intmap_init(m, entry_size);
    bool fresh = false;
    void *e = intmap_put(m, row_key(row), &fresh);
    if (fresh) {
        memset(e, 0, entry_size);
        *(int *)e = row;
        init(e);
    }
    if (added) *added = fresh;
    return e;
}

void editor_org_row_map_remove_at(IntMap *m, size_t i, void (*free_entry)(void *)) {
    if (i >= m->core.len) return;
    free_entry(intmap_value_at(m, i));
    intmap_remove(m, intmap_key_at(m, i), NULL);
}

bool editor_org_row_map_remove(IntMap *m, int row, void (*free_entry)(void *)) {
    void *e = editor_org_row_map_get(m, row);
    if (!e) return false;
    free_entry(e);
    intmap_remove(m, row_key(row), NULL);
    return true;
}

void editor_org_row_map_clear(IntMap *m, void (*free_entry)(void *)) {
    for (size_t i = 0; i < m->core.len; i++) free_entry(intmap_value_at(m, i));
    if (m->core.value_size) intmap_clear(m);
}

void editor_org_row_map_free(IntMap *m, void (*free_entry)(void *)) {
    for (size_t i = 0; i < m->core.len; i++) free_entry(intmap_value_at(m, i));
    if (m->core.value_size) intmap_free(m);
    memset(m, 0, sizeof *m);
}

// Fills *dst (whose contents are not owned) with a deep copy of src.
static void row_map_copy_raw(IntMap *dst, const IntMap *src, size_t entry_size, void (*copy)(void *, const void *)) {
    memset(dst, 0, sizeof *dst);
    if (src->core.len == 0) return;
    intmap_init(dst, entry_size);
    for (size_t i = 0; i < src->core.len; i++) {
        void *e = intmap_put(dst, intmap_key_at(src, i), NULL);
        copy(e, intmap_value_at(src, i));
    }
}

void editor_org_row_map_copy(IntMap *dst, const IntMap *src, size_t entry_size, void (*free_entry)(void *),
                             void (*copy)(void *, const void *)) {
    if (dst == src) return;
    IntMap fresh;
    row_map_copy_raw(&fresh, src, entry_size, copy);
    editor_org_row_map_free(dst, free_entry);
    *dst = fresh;
}

void editor_org_render_buffer_free(BufferCore *buf) {
    editor_org_row_map_free(&buf->org_image_rows, org_image_row_entry_free);
    editor_org_row_map_free(&buf->mepml_hidden_videos, org_image_row_entry_free);
    editor_org_row_map_free(&buf->org_latex_rows, org_latex_row_entry_free);
    editor_org_row_map_free(&buf->mepml_html_rows, org_latex_row_entry_free);
    editor_org_row_map_free(&buf->org_latex_inline, org_latex_inline_row_entry_free);
    org_latex_preview_free(&buf->org_latex_preview);
    editor_org_row_map_free(&buf->org_table_wrap_rows, org_table_wrap_row_entry_free);
    editor_org_row_map_free(&buf->org_link_spans, org_link_span_row_entry_free);
    editor_org_row_map_free(&buf->org_lsp_status_rows, org_lsp_status_row_entry_free);
    if (buf->mepml_table_math_cols.core.value_size) intmap_free(&buf->mepml_table_math_cols);
    memset(&buf->mepml_table_math_cols, 0, sizeof buf->mepml_table_math_cols);
    buf->mepml_table_math_gen = 0;
}

void editor_org_render_buffer_copy(BufferCore *dst, const BufferCore *src) {
    row_map_copy_raw(&dst->org_image_rows, &src->org_image_rows, sizeof(OrgImageRowEntry), org_image_row_entry_copy);
    row_map_copy_raw(&dst->mepml_hidden_videos, &src->mepml_hidden_videos, sizeof(OrgImageRowEntry),
                     org_image_row_entry_copy);
    row_map_copy_raw(&dst->org_latex_rows, &src->org_latex_rows, sizeof(OrgLatexRowEntry), org_latex_row_entry_copy);
    row_map_copy_raw(&dst->mepml_html_rows, &src->mepml_html_rows, sizeof(OrgLatexRowEntry), org_latex_row_entry_copy);
    row_map_copy_raw(&dst->org_latex_inline, &src->org_latex_inline, sizeof(OrgLatexInlineRowEntry),
                     org_latex_inline_row_entry_copy);
    org_latex_preview_init(&dst->org_latex_preview);
    org_latex_preview_copy(&dst->org_latex_preview, &src->org_latex_preview);
    row_map_copy_raw(&dst->org_table_wrap_rows, &src->org_table_wrap_rows, sizeof(OrgTableWrapRowEntry),
                     org_table_wrap_row_entry_copy);
    row_map_copy_raw(&dst->org_link_spans, &src->org_link_spans, sizeof(OrgLinkSpanRowEntry), org_link_span_row_entry_copy);
    row_map_copy_raw(&dst->org_lsp_status_rows, &src->org_lsp_status_rows, sizeof(OrgLspStatusRowEntry),
                     org_lsp_status_row_entry_copy);
    memset(&dst->mepml_table_math_cols, 0, sizeof dst->mepml_table_math_cols);
    const IntMap *cols = &src->mepml_table_math_cols;
    if (cols->core.len) {
        intmap_init(&dst->mepml_table_math_cols, sizeof(int));
        for (size_t i = 0; i < cols->core.len; i++)
            *(int *)intmap_put(&dst->mepml_table_math_cols, intmap_key_at(cols, i), NULL) = *(const int *)intmap_value_at(cols, i);
    }
    dst->mepml_table_math_gen = src->mepml_table_math_gen;
}

static OrgImageRender *image_row_put(IntMap *m, int row) {
    return &((OrgImageRowEntry *)editor_org_row_map_put(m, row, sizeof(OrgImageRowEntry), org_image_row_entry_init, NULL))->value;
}

static OrgLatexRender *latex_row_put(IntMap *m, int row) {
    return &((OrgLatexRowEntry *)editor_org_row_map_put(m, row, sizeof(OrgLatexRowEntry), org_latex_row_entry_init, NULL))->value;
}

static OrgLatexInlineSpanList *inline_row_put(IntMap *m, int row) {
    return &((OrgLatexInlineRowEntry *)editor_org_row_map_put(m, row, sizeof(OrgLatexInlineRowEntry),
                                                              org_latex_inline_row_entry_init, NULL))
                ->value;
}

// --- Image sizes -------------------------------------------------------------------

// One remembered header sniff, so rescanning a buffer full of figures --
// which the image scan does on every debounced edit -- costs one stat per
// figure instead of re-reading each file. Keyed by resolved path with its
// mtime (an opaque change token, compared for equality only).
typedef struct OrgImageSizeCacheEntry {
    int width, height;
    int64_t stamp;
} OrgImageSizeCacheEntry;

static StrMap g_org_image_sizes;

void editor_org_image_pixel_size(StrView path, int *width, int *height) {
    if (g_org_image_sizes.core.value_size == 0) strmap_init(&g_org_image_sizes, sizeof(OrgImageSizeCacheEntry));
    Str cpath = str_from(path);
    int64_t mtime = 0;
    const int64_t stamp = fs_mtime_ns(str_cstr(&cpath), &mtime) ? mtime : -1;
    bool added = false;
    OrgImageSizeCacheEntry *entry = strmap_put(&g_org_image_sizes, path, &added);
    if (added) *entry = (OrgImageSizeCacheEntry){0, 0, -1};
    // A miss on the stamp, or a remembered failure: the second case
    // retries every scan on purpose, since the usual reason a sniff fails
    // is a file caught halfway through being written (an org-babel plot
    // landing) that will read fine a moment later.
    if (entry->stamp != stamp || entry->width == 0 || entry->height == 0) {
        entry->stamp = stamp;
        entry->width = 0;
        entry->height = 0;
        int w = 0, h = 0;
        Str err = STR_INIT;
        if (image_codec_dimensions_file(str_cstr(&cpath), &w, &h, &err)) {
            entry->width = w;
            entry->height = h;
        } else {
            // An SVG has no binary header: its size is its width/height
            // (or viewBox), what svg_raster draws it at.
            Str bytes = STR_INIT;
            if (!fs_read_file(str_cstr(&cpath), &bytes)) str_clear(&bytes);
            if (svg_raster_dimensions((const unsigned char *)bytes.ptr, bytes.len, &w, &h)) {
                entry->width = w;
                entry->height = h;
            }
            str_free(&bytes);
        }
        str_free(&err);
    }
    *width = entry->width;
    *height = entry->height;
    str_free(&cpath);
}

void editor_org_image_pixel_size_update(StrView path, int width, int height) {
    if (g_org_image_sizes.core.len == 0) return;
    OrgImageSizeCacheEntry *entry = strmap_get(&g_org_image_sizes, path);
    if (!entry) return;
    entry->width = width;
    entry->height = height;
}

// --- Images and videos ---------------------------------------------------------------

static bool row_in_buffer(const BufferCore *buf, int row) { return row >= 0 && (size_t)row < buf->lines.len; }

void editor_org_set_image_row(BufferCore *buf, int row, StrView path) {
    if (!row_in_buffer(buf, row)) return;
    OrgImageRender entry;
    org_image_render_init(&entry);
    entry.path = str_from(path);
    editor_org_image_pixel_size(path, &entry.width, &entry.height);
    org_image_render_move(image_row_put(&buf->org_image_rows, row), &entry);
}

void editor_org_set_image_row_size(BufferCore *buf, int row, int px_w, int px_h) {
    if (px_w <= 0 || px_h <= 0) return;
    OrgImageRowEntry *e = editor_org_row_map_get(&buf->org_image_rows, row);
    if (!e) return;
    e->value.width = px_w;
    e->value.height = px_h;
    // Keep the sniff cache in step, so the next rescan doesn't hand the
    // stale size straight back.
    editor_org_image_pixel_size_update(str_view(&e->value.path), px_w, px_h);
}

void editor_org_clear_image_rows(BufferCore *buf) {
    editor_org_row_map_clear(&buf->org_image_rows, org_image_row_entry_free);
    editor_org_row_map_clear(&buf->mepml_hidden_videos, org_image_row_entry_free);
}

void editor_org_set_video_row(EditorState *ed, BufferCore *buf, int row, StrView path, int reveal_first, int reveal_last) {
    if (!row_in_buffer(buf, row)) return;
    OrgImageRender entry;
    org_image_render_init(&entry);
    entry.path = str_from(path);
    entry.video = true;
    entry.reveal_first = reveal_first;
    entry.reveal_last = reveal_last;
    const InlineVideo *v = editor_inline_video_for(ed, path);
    entry.width = v->width;
    entry.height = v->height;
    org_image_render_move(image_row_put(&buf->org_image_rows, row), &entry);
}

bool editor_org_video_toggle_at(EditorState *ed, const BufferCore *buf, int cursor_row, double now) {
    // The clip on the cursor's row, else the nearest one a few rows away
    // (the cursor sits on the caption or the results marker as often as
    // on the \video line itself). A tie goes to the upper clip.
    const OrgImageRowEntry *best = NULL;
    int best_dist = 0;
    const IntMap *m = &buf->org_image_rows;
    for (size_t i = 0; i < m->core.len; i++) {
        const OrgImageRowEntry *e = intmap_value_at(m, i);
        if (!e->value.video) continue;
        const long long d = (long long)e->row - cursor_row;
        if (d > 6 || d < -6) continue;
        const int dist = (int)(d < 0 ? -d : d);
        if (!best || dist < best_dist || (dist == best_dist && e->row < best->row)) {
            best = e;
            best_dist = dist;
        }
    }
    if (!best) return false;
    editor_inline_video_toggle(editor_inline_video_for(ed, str_view(&best->value.path)), now);
    return true;
}

static bool video_inside(const OrgImageRender *r, int cursor) {
    return cursor >= 0 && r->reveal_first >= 0 && cursor >= r->reveal_first && cursor <= r->reveal_last;
}

void editor_org_video_reveal(EditorState *ed, BufferCore *buf, int cursor_row, double now) {
    IntMap *hidden = &buf->mepml_hidden_videos;
    for (size_t i = 0; i < hidden->core.len;) {
        OrgImageRowEntry *e = intmap_value_at(hidden, i);
        if (video_inside(&e->value, cursor_row)) {
            i++;
            continue;
        }
        const int row = e->row;
        OrgImageRender moved = e->value;
        org_image_render_init(&e->value);
        editor_org_row_map_remove_at(hidden, i, org_image_row_entry_free);
        org_image_render_move(image_row_put(&buf->org_image_rows, row), &moved);
    }
    IntMap *rows = &buf->org_image_rows;
    for (size_t i = 0; i < rows->core.len;) {
        OrgImageRowEntry *e = intmap_value_at(rows, i);
        if (!e->value.video || !video_inside(&e->value, cursor_row)) {
            i++;
            continue;
        }
        // (Out of sight, it stops: no sound from a clip nobody can see.)
        InlineVideo *video = editor_inline_video_find(ed, str_view(&e->value.path));
        if (video && video->playing) editor_inline_video_toggle(video, now);
        const int row = e->row;
        OrgImageRender moved = e->value;
        org_image_render_init(&e->value);
        editor_org_row_map_remove_at(rows, i, org_image_row_entry_free);
        org_image_render_move(image_row_put(hidden, row), &moved);
    }
}

// --- Display maths and mepml results -----------------------------------------------------

void editor_org_set_latex_row(BufferCore *buf, int row, StrView path, int slots, int end_row) {
    if (!row_in_buffer(buf, row)) return;
    OrgLatexRender r;
    org_latex_render_init(&r);
    r.path = str_from(path);
    r.slots = slots > 1 ? slots : 1;
    r.end_row = end_row > row ? end_row : row;
    org_latex_render_move(latex_row_put(&buf->org_latex_rows, row), &r);
}

void editor_org_clear_latex_rows(BufferCore *buf, int cursor_row) {
    // The fragment being edited loses its render here (the scan defers
    // it); until the preview's own render of the edit compiles, the popup
    // keeps showing this one rather than blinking out.
    if (buf->org_latex_preview.path.len == 0) {
        const IntMap *m = &buf->org_latex_rows;
        for (size_t i = 0; i < m->core.len; i++) {
            const OrgLatexRowEntry *e = intmap_value_at(m, i);
            if (cursor_row >= e->row && cursor_row <= e->value.end_row && e->value.path.len) {
                preview_set_fragment(&buf->org_latex_preview, str_view(&e->value.path), e->row, e->value.end_row, 0);
                break;
            }
        }
    }
    editor_org_row_map_clear(&buf->org_latex_rows, org_latex_row_entry_free);
}

const OrgLatexRender *editor_org_latex_render_for_row(const EditorState *ed, const BufferCore *buf, bool view, int row,
                                                      int cursor_row, bool pane_plain) {
    // A plain-text pane draws every row as its own text.
    if (pane_plain) return NULL;
    // Document view mode: nothing is revealed for the cursor.
    if (view) cursor_row = -1;
    // A mepml html result: drawn while concealing, its raw markup back
    // whenever the cursor is inside it.
    if (ed->org_conceal_visible_) {
        const OrgLatexRowEntry *h = editor_org_row_map_get(&buf->mepml_html_rows, row);
        if (h) {
            // A running terminal stays drawn under the cursor.
            if (h->value.term_run < 0 && cursor_row >= row && cursor_row <= h->value.end_row) return NULL;
            return &h->value;
        }
    }
    if (!ed->org_latex_visible_) return NULL;
    const OrgLatexRowEntry *e = editor_org_row_map_get(&buf->org_latex_rows, row);
    if (!e) return NULL;
    // A cursor anywhere in the fragment's own source rows puts the raw LaTeX back.
    if (ed->org_plain_cursor_line_ && cursor_row >= row && cursor_row <= e->value.end_row) return NULL;
    return &e->value;
}

// --- Inline maths ----------------------------------------------------------------------------

// Where an inline maths render's baseline is, in pixels from its top, as
// its renderer wrote it beside the PNG (`<key>.base`); -1 for none. Read
// as an istream would: leading space, then a decimal number.
static float latex_inline_baseline_of(StrView png) {
    Str side = str_from(png);
    if (side.len > 4 && memcmp(side.ptr + side.len - 4, ".png", 4) == 0) side.len -= 4;
    str_append(&side, sv_from_cstr(".base"));
    Str text = STR_INIT;
    float baseline = -1.0f;
    if (fs_read_file(str_cstr(&side), &text)) {
        const char *p = str_cstr(&text);
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '\v' || *p == '\f') p++;
        // Only what a decimal float can hold (no inf/nan/hex), as num_get.
        size_t n = 0;
        while (p[n] && strchr("0123456789+-.eE", p[n])) n++;
        if (n > 0 && n < 64) {
            char buf[64];
            memcpy(buf, p, n);
            buf[n] = '\0';
            char *end = NULL;
            const float v = strtof(buf, &end);
            if (end != buf && isfinite(v)) baseline = v;
        }
    }
    str_free(&text);
    str_free(&side);
    return baseline;
}

// A maths render's size and baseline, by path. Its name is its content's
// hash, so what is read once is right for good. Only a complete read is kept.
typedef struct LatexRenderInfo {
    int width, height;
    float baseline;
} LatexRenderInfo;

static StrMap g_latex_render_info;

static LatexRenderInfo latex_render_info_of(StrView path) {
    if (g_latex_render_info.core.value_size == 0) strmap_init(&g_latex_render_info, sizeof(LatexRenderInfo));
    const LatexRenderInfo *hit = strmap_get(&g_latex_render_info, path);
    if (hit) return *hit;
    LatexRenderInfo info = {0, 0, -1.0f};
    editor_org_image_pixel_size(path, &info.width, &info.height);
    if (info.width <= 0 || info.height <= 0) return info;
    info.baseline = latex_inline_baseline_of(path);
    *(LatexRenderInfo *)strmap_put(&g_latex_render_info, path, NULL) = info;
    return info;
}

int editor_org_latex_inline_draw_cols(const EditorState *ed, StrView path) {
    const LatexRenderInfo info = latex_render_info_of(path);
    const int w = info.width, h = info.height;
    if (w <= 0 || h <= 0 || !(ed->render_char_width_ > 0.0) || !(ed->render_line_height_ > 0.0)) return -1;
    // DrawPane's OrgLatexInlineCols, from the size (drawn 1:1).
    const double cols = ceil((double)w / ed->render_char_width_ - 0.05);
    if (cols >= (double)INT_MAX) return INT_MAX;
    return cols < 1.0 ? 1 : (int)cols;
}

static uint64_t math_key(int row, int col) { return ((uint64_t)(uint32_t)row << 32) | (uint32_t)col; }

int *editor_mepml_table_math_cols_get(const BufferCore *buf, int row, int col) {
    if (buf->mepml_table_math_cols.core.len == 0) return NULL;
    return intmap_get(&buf->mepml_table_math_cols, math_key(row, col));
}

void editor_mepml_table_math_cols_set(BufferCore *buf, int row, int col, int cols) {
    if (buf->mepml_table_math_cols.core.value_size == 0) intmap_init(&buf->mepml_table_math_cols, sizeof(int));
    *(int *)intmap_put(&buf->mepml_table_math_cols, math_key(row, col), NULL) = cols;
}

void editor_mepml_table_math_cols_drop_rows(BufferCore *buf, int first_row, int last_row) {
    IntMap *m = &buf->mepml_table_math_cols;
    for (size_t i = 0; i < m->core.len;) {
        const uint64_t k = intmap_key_at(m, i);
        const int row = (int)(int32_t)(uint32_t)(k >> 32);
        const int col = (int)(int32_t)(uint32_t)k;
        // (The ordered map's range: from (first_row, -1) through last_row.)
        if (row >= first_row && row <= last_row && (row != first_row || col >= -1)) {
            intmap_remove(m, k, NULL);
        } else {
            i++;
        }
    }
}

void editor_org_add_latex_inline_span(EditorState *ed, BufferCore *buf, int row, int col_start, int col_end, StrView path,
                                      int first_row, int last_row, size_t identity, const char *math_rows,
                                      size_t math_rows_len) {
    if (!row_in_buffer(buf, row)) return;
    // In a mepml table laid out for another width: lay it out again.
    int *used = editor_mepml_table_math_cols_get(buf, row, col_start);
    if (used && path.len) {
        const int cols = editor_org_latex_inline_draw_cols(ed, path);
        if (cols != *used) {
            *used = cols;
            ++buf->mepml_table_math_gen;
        }
    }
    // A fragment registered again takes its old span's place.
    OrgLatexInlineSpan span;
    org_latex_inline_span_init(&span);
    span.col_start = col_start;
    span.col_end = col_end;
    span.path = str_from(path);
    span.first_row = first_row < 0 ? row : first_row;
    span.last_row = last_row < 0 ? row : last_row;
    span.identity = identity;
    if (path.len) {
        const LatexRenderInfo info = latex_render_info_of(path);
        span.width = info.width;
        span.height = info.height;
        span.baseline = info.baseline;
    }
    // On a table row: its table is laid out around its renders' widths.
    if (path.len && (size_t)row < math_rows_len && math_rows[row]) ed->org_table_wrap_math_stale_ = true;
    OrgLatexInlineSpanList *spans = inline_row_put(&buf->org_latex_inline, row);
    for (size_t i = 0; i < spans->len; i++) {
        OrgLatexInlineSpan *sp = &spans->items[i];
        if (sp->col_start == col_start && sp->col_end == col_end) {
            org_latex_inline_span_move(sp, &span);
            return;
        }
    }
    array_push(spans, span);
}

bool editor_org_latex_inline_revealed(const EditorState *ed, bool view, const OrgLatexInlineSpan *span, int row,
                                      int cursor_row) {
    if (!ed->org_plain_cursor_line_ || cursor_row < 0 || view) return false;
    const int first = span->first_row < 0 ? row : span->first_row;
    const int last = span->last_row < 0 ? row : span->last_row;
    return cursor_row >= first && cursor_row <= last;
}

size_t editor_org_latex_fragment_identity(StrView variant, StrView body) {
    // FNV-1a over variant, a unit separator, body.
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < variant.len; i++) h = (h ^ (unsigned char)variant.ptr[i]) * UINT64_C(1099511628211);
    h = (h ^ 0x1fu) * UINT64_C(1099511628211);
    for (size_t i = 0; i < body.len; i++) h = (h ^ (unsigned char)body.ptr[i]) * UINT64_C(1099511628211);
    return (size_t)h;
}

static void free_latex_inline(OrgDocLatexInline *f) {
    str_free(&f->body);
    array_free(&f->parts);
}

// Seeds an empty preview from a span (on `row`) the cursor is in.
static bool seed_preview_from_span(BufferCore *buf, const OrgLatexInlineSpan *sp, int row, int cur_row) {
    if (buf->org_latex_preview.path.len || sp->path.len == 0) return false;
    const int lo = sp->first_row < 0 ? row : sp->first_row;
    const int hi = sp->last_row < 0 ? row : sp->last_row;
    if (cur_row < lo || cur_row > hi) return false;
    preview_set_fragment(&buf->org_latex_preview, str_view(&sp->path), lo, hi, sp->col_start);
    return true;
}

void editor_org_latex_scan_delta(EditorState *ed, BufferCore *buf, int cursor_row, int cur_row, StrView variant,
                                 bool has_wrap_rows, OrgDocLatexFragments *f) {
    IntMap *m = &buf->org_latex_inline;
    // The registry by where each span starts: a flat index over the
    // entries' spans in dense order (the last of a duplicate wins).
    size_t total = 0;
    for (size_t i = 0; i < m->core.len; i++) total += ((OrgLatexInlineRowEntry *)intmap_value_at(m, i))->value.len;
    OrgLatexInlineSpan **flat = xcalloc(total ? total : 1, sizeof *flat);
    bool *keep = xcalloc(total ? total : 1, sizeof *keep);
    IntMap at;
    intmap_init(&at, sizeof(size_t));
    size_t k = 0;
    for (size_t i = 0; i < m->core.len; i++) {
        OrgLatexInlineRowEntry *e = intmap_value_at(m, i);
        for (size_t j = 0; j < e->value.len; j++, k++) {
            flat[k] = &e->value.items[j];
            *(size_t *)intmap_put(&at, math_key(e->row, e->value.items[j].col_start), NULL) = k;
        }
    }
    size_t *mine = xcalloc(1, sizeof *mine);
    size_t mine_cap = 1;
    size_t todo = 0;
    for (size_t fi = 0; fi < f->inlines.len; fi++) {
        OrgDocLatexInline *frag = &f->inlines.items[fi];
        if (frag->parts.len == 0) {
            free_latex_inline(frag);
            continue;
        }
        const int first = frag->parts.items[0].row - 1, last = frag->parts.items[frag->parts.len - 1].row - 1;
        bool settled = !(cursor_row >= first && cursor_row <= last);
        const size_t identity = settled ? editor_org_latex_fragment_identity(variant, str_view(&frag->body)) : 0;
        if (frag->parts.len > mine_cap) {
            mine_cap = frag->parts.len;
            mine = xrealloc(mine, mine_cap * sizeof *mine);
        }
        size_t nmine = 0;
        for (size_t p = 0; settled && p < frag->parts.len; ++p) {
            const OrgLatexInlinePart *part = &frag->parts.items[p];
            const size_t *idx = intmap_get(&at, math_key(part->row - 1, part->col_start - 1));
            const OrgLatexInlineSpan *sp = idx ? flat[*idx] : NULL;
            // The render goes on the first part; the rest only conceal.
            settled = sp != NULL && sp->col_end == part->col_end - 1 && sp->first_row == first && sp->last_row == last &&
                      sp->identity == identity && (sp->path.len == 0) == (p != 0);
            if (settled) mine[nmine++] = *idx;
        }
        if (settled) {
            for (size_t q = 0; q < nmine; q++) keep[mine[q]] = true;
            free_latex_inline(frag);
        } else {
            f->inlines.items[todo++] = *frag;
        }
    }
    f->inlines.len = todo;
    free(mine);
    // Everything else goes -- seeding the preview popup from a render the
    // cursor is now on, as editor_org_clear_latex_inline_spans does.
    bool dropped = false;
    k = 0;
    for (size_t i = 0; i < m->core.len; i++) {
        OrgLatexInlineRowEntry *e = intmap_value_at(m, i);
        OrgLatexInlineSpanList *spans = &e->value;
        for (size_t j = 0; j < spans->len; j++)
            if (!keep[k + j]) seed_preview_from_span(buf, &spans->items[j], e->row, cur_row);
        size_t w = 0;
        for (size_t j = 0; j < spans->len; j++) {
            if (keep[k + j]) {
                spans->items[w++] = spans->items[j];
            } else {
                org_latex_inline_span_free(&spans->items[j]);
            }
        }
        k += spans->len;
        dropped = dropped || w != spans->len;
        spans->len = w;
    }
    for (size_t i = m->core.len; i-- > 0;) {
        OrgLatexInlineRowEntry *e = intmap_value_at(m, i);
        if (e->value.len == 0) editor_org_row_map_remove_at(m, i, org_latex_inline_row_entry_free);
    }
    if (dropped && has_wrap_rows) ed->org_table_wrap_math_stale_ = true;
    intmap_free(&at);
    free(flat);
    free(keep);
}

void editor_org_clear_latex_inline_spans(EditorState *ed, BufferCore *buf, int cur_row, bool has_wrap_rows) {
    const IntMap *m = &buf->org_latex_inline;
    for (size_t i = 0; i < m->core.len && buf->org_latex_preview.path.len == 0; i++) {
        const OrgLatexInlineRowEntry *e = intmap_value_at(m, i);
        for (size_t j = 0; j < e->value.len; j++)
            if (seed_preview_from_span(buf, &e->value.items[j], e->row, cur_row)) break;
    }
    // (A table laid out around them is planned again.)
    if (has_wrap_rows) ed->org_table_wrap_math_stale_ = true;
    editor_org_row_map_clear(&buf->org_latex_inline, org_latex_inline_row_entry_free);
}

void editor_org_shift_latex_inline(BufferCore *buf, int at_row, int count) {
    IntMap *m = &buf->org_latex_inline;
    if (count == 0 || m->core.len == 0) return;
    const long long removed = count < 0 ? -(long long)count : 0;
    IntMap shifted;
    intmap_init(&shifted, sizeof(OrgLatexInlineRowEntry));
    for (size_t i = 0; i < m->core.len; i++) {
        OrgLatexInlineRowEntry *e = intmap_value_at(m, i);
        if (removed > 0 && e->row >= at_row && e->row < at_row + removed) {
            org_latex_inline_row_entry_free(e);
            continue;
        }
        for (size_t j = 0; j < e->value.len; j++) {
            OrgLatexInlineSpan *sp = &e->value.items[j];
            if (sp->first_row >= 0 && sp->first_row >= at_row + removed) sp->first_row += count;
            if (sp->last_row >= 0 && sp->last_row >= at_row + removed) sp->last_row += count;
        }
        const int row = e->row >= at_row + removed ? e->row + count : e->row;
        OrgLatexInlineRowEntry *dst = intmap_put(&shifted, row_key(row), NULL);
        *dst = *e;
        dst->row = row;
    }
    intmap_free(m);
    *m = shifted;
}

void editor_org_set_latex_preview(BufferCore *buf, int first_row, int last_row, int col, const StrView *path,
                                  const StrView *path_tex, const StrView *tex) {
    OrgLatexPreview *p = &buf->org_latex_preview;
    p->first_row = first_row;
    p->last_row = last_row > first_row ? last_row : first_row;
    p->col = col > 0 ? col : 0;
    if (path) str_set(&p->path, *path);
    if (path_tex) str_set(&p->path_tex, *path_tex);
    if (tex) str_set(&p->tex, *tex);
}

void editor_org_clear_latex_preview(BufferCore *buf) { org_latex_preview_free(&buf->org_latex_preview); }

// --- Wrapped tables -----------------------------------------------------------------------------

static int display_width_prefix(StrView s, size_t n) { return org_table_display_width(sv_make(s.ptr, n < s.len ? n : s.len)); }

// Fills `map` (line.len + 1 zeroed positions) from the row's layout.
static void cursor_row_map(StrView line, bool is_sep, const int *widths, size_t n_widths, int indent,
                           const OrgDocTableWrapLineArray *lines, const OrgDocTableWrapPosLists *cell_pos,
                           OrgDocTableWrapPosList *map) {
    if (lines->len == 0) return;
    const char *bar0 = line.len ? memchr(line.ptr, '|', line.len) : NULL;
    if (!bar0) return;
    const size_t lead = (size_t)(bar0 - line.ptr);
    for (size_t b = 0; b < lead; b++) map->items[b] = (OrgTableWrapPos){0, display_width_prefix(line, b)};
    if (is_sep) {
        const int last = org_table_display_width(str_view(&lines->items[0].text)) - 1;
        for (size_t b = lead; b <= line.len; b++) {
            const int col = indent + org_table_display_width(sv_make(line.ptr + lead, b - lead));
            map->items[b] = (OrgTableWrapPos){0, last < col ? last : col};
        }
        return;
    }
    // Rule columns: indent, then past each column's cell and padding.
    ARRAY(int) rule_cols = ARRAY_INIT;
    array_push(&rule_cols, indent);
    for (size_t c = 0; c < n_widths; c++) {
        const int next = array_last(&rule_cols) + widths[c] + 3;
        array_push(&rule_cols, next);
    }
    map->items[lead] = (OrgTableWrapPos){0, rule_cols.items[0]};
    size_t seg = lead + 1;
    for (size_t c = 0;; c++) {
        const char *barp = seg < line.len ? memchr(line.ptr + seg, '|', line.len - seg) : NULL;
        const bool has_bar = barp != NULL;
        const size_t seg_end = has_bar ? (size_t)(barp - line.ptr) : line.len;
        size_t cs = seg, ce = seg_end;
        while (cs < ce && (line.ptr[cs] == ' ' || line.ptr[cs] == '\t')) cs++;
        while (ce > cs && (line.ptr[ce - 1] == ' ' || line.ptr[ce - 1] == '\t')) ce--;
        // Up to and including the end of the line when no `|` closes this segment.
        const size_t stop = has_bar ? seg_end : line.len + 1;  // one past the last byte mapped
        for (size_t b = seg; b < stop; b++) {
            if (c >= cell_pos->len) {
                map->items[b] = (OrgTableWrapPos){0, array_last(&rule_cols) + 1};
                continue;
            }
            const OrgDocTableWrapPosList *pos = &cell_pos->items[c];
            const size_t kk = b < cs ? 0 : (b < ce ? b : ce) - cs;
            const OrgTableWrapPos p = pos->items[kk < pos->len - 1 ? kk : pos->len - 1];
            const OrgDocTableWrapLine *pl = &lines->items[p.line];
            const size_t upto = (size_t)p.col < pl->text.len ? (size_t)p.col : pl->text.len;
            map->items[b] = (OrgTableWrapPos){p.line, display_width_prefix(str_view(&pl->text), upto)};
        }
        if (!has_bar) break;
        const size_t ri = c + 1 < rule_cols.len - 1 ? c + 1 : rule_cols.len - 1;
        map->items[seg_end] = (OrgTableWrapPos){0, rule_cols.items[ri]};
        seg = seg_end + 1;
        if (seg > line.len) break;
    }
    // A line ending on its closing `|`: just past it.
    if (line.ptr[line.len - 1] == '|') map->items[line.len] = (OrgTableWrapPos){0, map->items[line.len - 1].col + 1};
    array_free(&rule_cols);
}

void editor_org_table_cursor_row_layout(StrView line, const int *widths, size_t n_widths, int indent,
                                        OrgDocTableWrapLineArray *lines, OrgDocTableWrapPosList *map) {
    EditorOrgTableRow pr = {0};
    editor_org_table_row_parse(line, &pr);
    OrgDocTableCells cells = {0};
    cells.is_sep = pr.is_sep;
    for (size_t c = 0; c < pr.cells.len; c++) {
        OrgDocTableCellLinkArray links = ARRAY_INIT;
        Str text = STR_INIT;
        org_table_cell_display_text(pr.cells.items[c], false, &links, NULL, &text);
        strlist_push(&cells.cells, str_view(&text));
        str_free(&text);
        array_push(&cells.links, links);
    }
    const bool is_sep = pr.is_sep;
    editor_org_table_row_free(&pr);
    org_table_wrap_lines_free(lines);
    OrgDocTableWrapPosLists cell_pos = ARRAY_INIT;
    org_layout_table_row(&cells, widths, n_widths, indent, lines, &cell_pos);
    org_table_cells_free(&cells);
    map->len = 0;
    (void)array_push_zeroed(map, line.len + 1);
    cursor_row_map(line, is_sep, widths, n_widths, indent, lines, &cell_pos, map);
    org_table_wrap_pos_lists_free(&cell_pos);
}

// --- Laid-out table rows, links, LSP status lines ------------------------------

uint64_t editor_org_table_wrap_hash(StrView line) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < line.len; i++) {
        h ^= (unsigned char)line.ptr[i];
        h *= 1099511628211ull;
    }
    return h;
}

const OrgTableWrapRow *editor_org_table_wrap_row_for(const EditorState *ed, const BufferCore *buf, int row) {
    if (!ed->org_table_wrap_visible_ || buf->org_table_wrap_rows.core.len == 0) return NULL;
    const OrgTableWrapRowEntry *e = editor_org_row_map_get(&buf->org_table_wrap_rows, row);
    if (!e || e->value.lines.len == 0) return NULL;
    if (e->value.hashed && (row < 0 || (size_t)row >= buf->lines.len ||
                            editor_org_table_wrap_hash(str_view(&buf->lines.items[row])) != e->value.text_hash))
        return NULL;
    return &e->value;
}

void editor_org_table_wrap_row_set(BufferCore *buf, int row, OrgTableWrapRow *w) {
    OrgTableWrapRowEntry *e = editor_org_row_map_put(&buf->org_table_wrap_rows, row, sizeof(OrgTableWrapRowEntry),
                                                     org_table_wrap_row_entry_init, NULL);
    org_table_wrap_row_free(&e->value);
    e->value = *w;
    org_table_wrap_row_init(w);
}

void editor_org_table_wrap_rows_clear(BufferCore *buf) {
    editor_org_row_map_clear(&buf->org_table_wrap_rows, org_table_wrap_row_entry_free);
}

const OrgDocLinkSpanArray *editor_org_link_spans_at(const BufferCore *buf, int row) {
    const OrgLinkSpanRowEntry *e = editor_org_row_map_get(&buf->org_link_spans, row);
    return e ? &e->value : NULL;
}

OrgDocLinkSpan *editor_org_link_span_add(BufferCore *buf, int row) {
    OrgLinkSpanRowEntry *e = editor_org_row_map_put(&buf->org_link_spans, row, sizeof(OrgLinkSpanRowEntry),
                                                    org_link_span_row_entry_init, NULL);
    OrgDocLinkSpan sp;
    org_link_span_init(&sp);
    array_push(&e->value, sp);
    return &e->value.items[e->value.len - 1];
}

void editor_org_link_spans_clear(BufferCore *buf) { editor_org_row_map_clear(&buf->org_link_spans, org_link_span_row_entry_free); }

void editor_org_lsp_status_set(BufferCore *buf, int row, const OrgLspStatus *status) {
    OrgLspStatusRowEntry *e = editor_org_row_map_put(&buf->org_lsp_status_rows, row, sizeof(OrgLspStatusRowEntry),
                                                     org_lsp_status_row_entry_init, NULL);
    if (&e->value == status) return;
    OrgLspStatus c;
    org_lsp_status_copy(&c, status);
    org_lsp_status_free(&e->value);
    e->value = c;
}

void editor_org_lsp_status_clear(BufferCore *buf) {
    editor_org_row_map_clear(&buf->org_lsp_status_rows, org_lsp_status_row_entry_free);
}

const OrgLspStatus *editor_org_lsp_status_for_row(const EditorState *ed, const BufferCore *buf, int row) {
    if (!ed->org_lsp_status_visible_) return NULL;
    const OrgLspStatusRowEntry *e = editor_org_row_map_get(&buf->org_lsp_status_rows, row);
    return e ? &e->value : NULL;
}
