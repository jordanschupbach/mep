// What mepml's readers share. See mepml_import_internal.h.
#include "mepml_import_internal.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"

static StrView sv_of(const Str *s) { return sv_make(s->ptr, s->len); }

void im_fmt_init(ImFmt *f) { memset(f, 0, sizeof *f); }

void im_fmt_free(ImFmt *f) {
    str_free(&f->color);
    str_free(&f->font);
    str_free(&f->size);
    str_free(&f->link);
    str_free(&f->cls);
    str_free(&f->sheet_tag);
}

void im_fmt_copy(ImFmt *dst, const ImFmt *src) {
    if (dst == src) return;
    Str keep[6] = {dst->color, dst->font, dst->size, dst->link, dst->cls, dst->sheet_tag};
    *dst = *src;
    dst->color = str_from(sv_of(&src->color));
    dst->font = str_from(sv_of(&src->font));
    dst->size = str_from(sv_of(&src->size));
    dst->link = str_from(sv_of(&src->link));
    dst->cls = str_from(sv_of(&src->cls));
    dst->sheet_tag = str_from(sv_of(&src->sheet_tag));
    for (int i = 0; i < 6; i++) str_free(&keep[i]);
}

unsigned im_markers(const ImFmt *f) {
    unsigned flags = 0;
    if (f->b) flags |= MEPML_MARK_BOLD;
    if (f->i) flags |= MEPML_MARK_ITALIC;
    if (f->u) flags |= MEPML_MARK_UNDERLINE;
    if (f->s) flags |= MEPML_MARK_STRIKE;
    if (f->ins) flags |= MEPML_MARK_INSERT;
    if (f->del) flags |= MEPML_MARK_DELETE;
    if (f->mark) flags |= MEPML_MARK_HIGHLIGHT;
    if (f->mono) flags |= MEPML_MARK_MONO;
    if (f->small) flags |= MEPML_MARK_SMALL;
    if (f->big) flags |= MEPML_MARK_BIG;
    if (f->sup) flags |= MEPML_MARK_SUPER;
    if (f->sub) flags |= MEPML_MARK_SUB;
    return flags;
}

ImSeg *im_segs_push(ImSegs *l) {
    array_reserve(l, l->len + 1);
    ImSeg *s = &l->items[l->len++];
    memset(s, 0, sizeof *s);
    s->kind = MEPML_IMPORT_TEXT;
    return s;
}

void im_segs_push_copy(ImSegs *l, const ImSeg *src) {
    ImSeg *s = im_segs_push(l);
    s->kind = src->kind;
    s->text = str_from(sv_of(&src->text));
    im_fmt_copy(&s->f, &src->f);
    s->hard = src->hard;
}

void im_segs_push_text(ImSegs *l, StrView text, const ImFmt *f) {
    ImSeg *s = im_segs_push(l);
    s->text = str_from(text);
    if (f) im_fmt_copy(&s->f, f);
}

void im_segs_append(ImSegs *dst, const ImSegs *src) {
    for (size_t i = 0; i < src->len; i++) im_segs_push_copy(dst, &src->items[i]);
}

void im_segs_clear(ImSegs *l) {
    for (size_t i = 0; i < l->len; i++) {
        str_free(&l->items[i].text);
        im_fmt_free(&l->items[i].f);
    }
    l->len = 0;
}

void im_segs_free(ImSegs *l) {
    im_segs_clear(l);
    array_free(l);
}

void im_segs_copy(ImSegs *dst, const ImSegs *src) { im_segs_append(dst, src); }

void im_coalesce(ImSegs *l) {
    size_t w = 0;
    for (size_t i = 0; i < l->len; i++) {
        ImSeg *s = &l->items[i];
        if (w > 0 && s->kind == MEPML_IMPORT_TEXT && l->items[w - 1].kind == MEPML_IMPORT_TEXT) {
            const ImFmt *a = &l->items[w - 1].f, *b = &s->f;
            const bool same = sv_eq(sv_of(&a->link), sv_of(&b->link)) && sv_eq(sv_of(&a->color), sv_of(&b->color)) &&
                              sv_eq(sv_of(&a->font), sv_of(&b->font)) && sv_eq(sv_of(&a->size), sv_of(&b->size)) &&
                              sv_eq(sv_of(&a->cls), sv_of(&b->cls)) && im_markers(a) == im_markers(b);
            if (same) {
                str_append(&l->items[w - 1].text, sv_of(&s->text));
                str_free(&s->text);
                im_fmt_free(&s->f);
                continue;
            }
        }
        if (w != i) l->items[w] = *s;
        w++;
    }
    l->len = w;
}

void im_native_runs(const ImSegs *l, MepmlImportRun *runs) {
    for (size_t i = 0; i < l->len; i++) {
        const ImSeg *s = &l->items[i];
        const ImFmt *f = &s->f;
        MepmlImportRun r = {s->kind, im_markers(f), sv_of(&s->text), sv_of(&f->link), sv_of(&f->cls), sv_of(&f->size), sv_of(&f->font),
                            sv_of(&f->color), sv_of(&f->sheet_tag)};
        runs[i] = r;
    }
}

void im_render(const ImSegs *l, Str *out) {
    MepmlImportRun *runs = calloc(l->len ? l->len : 1, sizeof *runs);
    im_native_runs(l, runs);
    mepml_import_render_runs(runs, l->len, out);
    free(runs);
}

void im_compact_text(const ImSegs *l, Str *out) {
    ImSegs c = {NULL, 0, 0};
    im_segs_copy(&c, l);
    im_coalesce(&c);
    im_render(&c, out);
    im_segs_free(&c);
}

void im_plain_paragraph(const ImSegs *l, Str *out) {
    str_clear(out);
    for (size_t i = 0; i < l->len; i++) {
        if (l->items[i].kind != MEPML_IMPORT_TEXT) {
            str_clear(out);
            return;
        }
        str_append(out, sv_of(&l->items[i].text));
    }
}

bool im_is_sp(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

StrView im_trim(StrView s) {
    size_t a = 0;
    while (a < s.len && im_is_sp(s.ptr[a])) a++;
    if (a == s.len) return sv_make(s.ptr, 0);
    size_t b = s.len;
    while (b > a && im_is_sp(s.ptr[b - 1])) b--;
    return sv_sub(s, a, b - a);
}

void im_lower(StrView s, Str *out) {
    Str o = STR_INIT;
    for (size_t i = 0; i < s.len; i++) str_push(&o, (char)tolower((unsigned char)s.ptr[i]));
    str_free(out);
    *out = o;
}

void im_upper(StrView s, Str *out) {
    Str o = STR_INIT;
    for (size_t i = 0; i < s.len; i++) str_push(&o, (char)toupper((unsigned char)s.ptr[i]));
    str_free(out);
    *out = o;
}

void im_split_lines(StrView s, StrList *out) {
    size_t start = 0;
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] != '\n') continue;
        size_t end = i;
        if (end > start && s.ptr[end - 1] == '\r') end--;
        strlist_push(out, sv_sub(s, start, end - start));
        start = i + 1;
    }
    if (start < s.len) strlist_push(out, sv_tail(s, start));
}

void im_paren_esc(StrView s, Str *out) {
    Str t = STR_INIT;
    mepml_import_escape_parentheses(s, &t);
    str_append(out, sv_of(&t));
    str_free(&t);
}

void im_group_esc(StrView s, Str *out) {
    Str t = STR_INIT;
    mepml_import_group_escape(s, &t);
    str_append(out, sv_of(&t));
    str_free(&t);
}

void im_attach_alttext(MepmlImportOutput *out, StrView text) {
    Str a = str_from_cstr("\\alttext(");
    im_paren_esc(text, &a);
    str_push(&a, ')');
    mepml_import_attach(out, sv_of(&a));
    str_free(&a);
}

void im_paragraph(MepmlImportOutput *out, const ImSegs *segs) {
    Str text = STR_INIT, plain = STR_INIT;
    im_compact_text(segs, &text);
    im_plain_paragraph(segs, &plain);
    mepml_import_paragraph(out, sv_of(&text), sv_of(&plain));
    str_free(&text);
    str_free(&plain);
}

void im_heading(MepmlImportOutput *out, int level, const ImSegs *segs) {
    Str text = STR_INIT;
    im_compact_text(segs, &text);
    mepml_import_heading(out, level, sv_of(&text));
    str_free(&text);
}

void im_caption(MepmlImportOutput *out, const ImSegs *segs) {
    Str text = STR_INIT, plain = STR_INIT;
    im_compact_text(segs, &text);
    im_plain_paragraph(segs, &plain);
    mepml_import_caption(out, sv_of(&text), sv_of(&plain));
    str_free(&text);
    str_free(&plain);
}

void im_callout(MepmlImportOutput *out, StrView kind, const ImSegs *segs) {
    Str text = STR_INIT;
    im_compact_text(segs, &text);
    mepml_import_callout(out, kind, sv_of(&text));
    str_free(&text);
}

void im_box_open(MepmlImportOutput *out, StrView kind, const ImSegs *title) {
    Str text = STR_INIT;
    im_compact_text(title, &text);
    mepml_import_box_open(out, kind, sv_of(&text));
    str_free(&text);
}

void im_abstract(MepmlImportOutput *out, const ImSegs *paras, size_t count) {
    StrList text = STRLIST_INIT;
    for (size_t i = 0; i < count; i++) {
        Str t = STR_INIT;
        im_compact_text(&paras[i], &t);
        strlist_push(&text, sv_of(&t));
        str_free(&t);
    }
    StrView *views = calloc(count ? count : 1, sizeof *views);
    for (size_t i = 0; i < count; i++) views[i] = sv_of(&text.items[i]);
    mepml_import_abstract(out, views, count);
    free(views);
    strlist_free(&text);
}

void im_code(MepmlImportOutput *out, StrView lang, const StrList *keys, const StrList *values, StrView body) {
    const size_t n = keys ? keys->len : 0;
    MepmlImportOption *opts = calloc(n ? n : 1, sizeof *opts);
    for (size_t i = 0; i < n; i++) {
        opts[i].key = sv_of(&keys->items[i]);
        opts[i].value = sv_of(&values->items[i]);
    }
    mepml_import_code(out, lang, opts, n, body);
    free(opts);
}

static StrView *views_of(const StrList *l) {
    StrView *v = calloc(l->len ? l->len : 1, sizeof *v);
    for (size_t i = 0; i < l->len; i++) v[i] = sv_of(&l->items[i]);
    return v;
}

void im_results(MepmlImportOutput *out, const StrList *lines, StrView format) {
    StrView *v = views_of(lines);
    mepml_import_results(out, v, lines->len, format);
    free(v);
}

bool im_result_images(MepmlImportOutput *out, const StrList *paths) {
    StrView *v = views_of(paths);
    const bool ok = mepml_import_result_images(out, v, paths->len);
    free(v);
    return ok;
}

ImItem *im_items_push(ImItems *l) {
    array_reserve(l, l->len + 1);
    ImItem *it = &l->items[l->len++];
    memset(it, 0, sizeof *it);
    it->number = 1;
    it->checkbox = -1;
    return it;
}

void im_items_free(ImItems *l) {
    for (size_t i = 0; i < l->len; i++) im_segs_free(&l->items[i].segs);
    array_free(l);
}

void im_list(MepmlImportOutput *out, const ImItems *items) {
    StrList text = STRLIST_INIT;
    for (size_t i = 0; i < items->len; i++) {
        Str t = STR_INIT;
        im_compact_text(&items->items[i].segs, &t);
        strlist_push(&text, sv_of(&t));
        str_free(&t);
    }
    MepmlImportListItem *native = calloc(items->len ? items->len : 1, sizeof *native);
    for (size_t i = 0; i < items->len; i++) {
        const ImItem *it = &items->items[i];
        MepmlImportListItem n = {sv_of(&text.items[i]), it->indent, it->number, it->checkbox, it->ordered};
        native[i] = n;
    }
    mepml_import_list(out, native, items->len);
    free(native);
    strlist_free(&text);
}

ImRow *im_rows_push(ImRows *l) {
    array_reserve(l, l->len + 1);
    ImRow *r = &l->items[l->len++];
    memset(r, 0, sizeof *r);
    return r;
}

ImSegs *im_row_push(ImRow *r) {
    array_reserve(r, r->len + 1);
    ImSegs *s = &r->items[r->len++];
    memset(s, 0, sizeof *s);
    return s;
}

void im_row_free(ImRow *r) {
    for (size_t i = 0; i < r->len; i++) im_segs_free(&r->items[i]);
    array_free(r);
}

void im_rows_free(ImRows *l) {
    for (size_t i = 0; i < l->len; i++) im_row_free(&l->items[i]);
    array_free(l);
}

void im_table(MepmlImportOutput *out, const ImRows *rows, int header, const MepmlImportAlignment *aligns, size_t align_count,
              MepmlOfficeAssembly *office, StrView description) {
    size_t cell_count = 0;
    for (size_t r = 0; r < rows->len; r++) cell_count += rows->items[r].len;
    MepmlImportRun **runs = calloc(cell_count ? cell_count : 1, sizeof *runs);
    MepmlImportRunCell *cells = calloc(cell_count ? cell_count : 1, sizeof *cells);
    MepmlImportRunRow *native_rows = calloc(rows->len ? rows->len : 1, sizeof *native_rows);
    size_t k = 0;
    for (size_t r = 0; r < rows->len; r++) {
        const size_t begin = k;
        for (size_t c = 0; c < rows->items[r].len; c++) {
            const ImSegs *cell = &rows->items[r].items[c];
            runs[k] = calloc(cell->len ? cell->len : 1, sizeof **runs);
            im_native_runs(cell, runs[k]);
            cells[k].runs = runs[k];
            cells[k].count = cell->len;
            k++;
        }
        native_rows[r].cells = rows->items[r].len == 0 ? NULL : cells + begin;
        native_rows[r].count = rows->items[r].len;
    }
    mepml_import_run_table(office, out, native_rows, rows->len, header, aligns, align_count, description);
    for (size_t i = 0; i < cell_count; i++) free(runs[i]);
    free(runs);
    free(cells);
    free(native_rows);
}
