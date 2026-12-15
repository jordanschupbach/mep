#include "pres_doc.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "math_markup.h"
#include "pres_internal.h"

// --- Lifetimes ---------------------------------------------------------------------------

void pres_run_init(PresRun *r) { memset(r, 0, sizeof *r); }

void pres_run_free(PresRun *r) {
    str_free(&r->text);
    str_free(&r->color);
    str_free(&r->font);
    str_free(&r->link);
    str_free(&r->tex);
}

void pres_run_copy(PresRun *dst, const PresRun *src) {
    *dst = *src;
    dst->text = str_from(str_view(&src->text));
    dst->color = str_from(str_view(&src->color));
    dst->font = str_from(str_view(&src->font));
    dst->link = str_from(str_view(&src->link));
    dst->tex = str_from(str_view(&src->tex));
}

void pres_para_init(PresPara *p) { memset(p, 0, sizeof *p); }

void pres_para_free(PresPara *p) {
    for (size_t i = 0; i < p->runs.len; i++) pres_run_free(&p->runs.items[i]);
    array_free(&p->runs);
}

void pres_para_copy(PresPara *dst, const PresPara *src) {
    *dst = *src;
    dst->runs = (PresRunList)ARRAY_INIT;
    for (size_t i = 0; i < src->runs.len; i++) {
        PresRun r;
        pres_run_copy(&r, &src->runs.items[i]);
        array_push(&dst->runs, r);
    }
}

PresBlob *pres_blob_new(StrView bytes) {
    PresBlob *b = (PresBlob *)xmalloc(sizeof *b);
    b->refs = 1;
    b->bytes = str_from(bytes);
    return b;
}

PresBlob *pres_blob_ref(PresBlob *b) {
    if (b) b->refs++;
    return b;
}

void pres_blob_unref(PresBlob *b) {
    if (!b || --b->refs) return;
    str_free(&b->bytes);
    free(b);
}

void pres_shape_init(PresShape *s) {
    memset(s, 0, sizeof *s);
    s->kind = PRES_SHAPE_TEXT;
    s->font_pt = 18;
    s->valign = PRES_VALIGN_TOP;
}

static void paras_free(PresParaList *l) {
    for (size_t i = 0; i < l->len; i++) pres_para_free(&l->items[i]);
    array_free(l);
}

void pres_shape_free(PresShape *s) {
    str_free(&s->name);
    str_free(&s->fill);
    str_free(&s->line);
    paras_free(&s->paras);
    str_free(&s->text_color);
    pres_blob_unref(s->image);
    s->image = NULL;
    str_free(&s->image_ext);
    str_free(&s->alt);
}

static void paras_copy(PresParaList *dst, const PresParaList *src) {
    *dst = (PresParaList)ARRAY_INIT;
    for (size_t i = 0; i < src->len; i++) {
        PresPara p;
        pres_para_copy(&p, &src->items[i]);
        array_push(dst, p);
    }
}

void pres_shape_copy(PresShape *dst, const PresShape *src) {
    *dst = *src;
    dst->name = str_from(str_view(&src->name));
    dst->fill = str_from(str_view(&src->fill));
    dst->line = str_from(str_view(&src->line));
    paras_copy(&dst->paras, &src->paras);
    dst->text_color = str_from(str_view(&src->text_color));
    dst->image = pres_blob_ref(src->image);
    dst->image_ext = str_from(str_view(&src->image_ext));
    dst->alt = str_from(str_view(&src->alt));
}

void pres_slide_init(PresSlide *s) { memset(s, 0, sizeof *s); }

void pres_slide_free(PresSlide *s) {
    for (size_t i = 0; i < s->shapes.len; i++) pres_shape_free(&s->shapes.items[i]);
    array_free(&s->shapes);
    str_free(&s->background);
    str_free(&s->notes);
}

void pres_slide_copy(PresSlide *dst, const PresSlide *src) {
    pres_slide_init(dst);
    for (size_t i = 0; i < src->shapes.len; i++) {
        PresShape s;
        pres_shape_copy(&s, &src->shapes.items[i]);
        array_push(&dst->shapes, s);
    }
    dst->background = str_from(str_view(&src->background));
    dst->notes = str_from(str_view(&src->notes));
}

void pres_deck_init(PresDeck *d) {
    memset(d, 0, sizeof *d);
    d->width = 12192000;
    d->height = 6858000;
}

void pres_deck_free(PresDeck *d) {
    for (size_t i = 0; i < d->slides.len; i++) pres_slide_free(&d->slides.items[i]);
    array_free(&d->slides);
    str_free(&d->title);
    str_free(&d->author);
}

void pres_deck_copy(PresDeck *dst, const PresDeck *src) {
    pres_deck_init(dst);
    dst->width = src->width;
    dst->height = src->height;
    for (size_t i = 0; i < src->slides.len; i++) {
        PresSlide s;
        pres_slide_copy(&s, &src->slides.items[i]);
        array_push(&dst->slides, s);
    }
    dst->title = str_from(str_view(&src->title));
    dst->author = str_from(str_view(&src->author));
}

// --- The model ---------------------------------------------------------------------------

bool pres_run_is_math(const PresRun *r) { return r->tex.len != 0; }

void pres_para_plain_text(const PresPara *p, Str *out) {
    for (size_t i = 0; i < p->runs.len; i++) str_append(out, str_view(&p->runs.items[i].text));
}

static size_t para_text_len(const PresPara *p) {
    size_t n = 0;
    for (size_t i = 0; i < p->runs.len; i++) n += p->runs.items[i].text.len;
    return n;
}

void pres_math_run(PresRun *out, StrView tex, bool display) {
    pres_run_init(out);
    str_set(&out->text, SV_LIT(PRES_MATH_CHAR));
    str_set(&out->tex, tex);
    out->display = display;
}

bool pres_is_equation_shape(const PresShape *s) {
    return pres_shape_has_text(s) && s->paras.len == 1 && s->paras.items[0].runs.len == 1 &&
           pres_run_is_math(&s->paras.items[0].runs.items[0]) && s->paras.items[0].runs.items[0].display;
}

bool pres_shape_has_text(const PresShape *s) { return s->kind != PRES_SHAPE_IMAGE && s->kind != PRES_SHAPE_LINE; }

void pres_shape_plain_text(const PresShape *s, Str *out) {
    for (size_t i = 0; i < s->paras.len; ++i) {
        if (i) str_push(out, '\n');
        pres_para_plain_text(&s->paras.items[i], out);
    }
}

static void push_para(PresParaList *l, StrView text, PresAlign align) {
    PresPara p;
    pres_para_init(&p);
    p.align = align;
    if (text.len) {
        PresRun r;
        pres_run_init(&r);
        str_set(&r.text, text);
        array_push(&p.runs, r);
    }
    array_push(l, p);
}

static void push_shape(PresShapeList *l, const PresShape *s) {
    PresShape c;
    pres_shape_copy(&c, s);
    array_push(l, c);
}

void pres_new_presentation(PresDeck *p) {
    pres_deck_init(p);
    PresSlide s;
    pres_slide_init(&s);
    PresShape title;
    pres_shape_init(&title);
    title.kind = PRES_SHAPE_TEXT;
    str_set(&title.name, SV_LIT("Title"));
    title.is_title = true;
    title.x = p->width / 12;
    title.y = p->height * 30 / 100;
    title.w = p->width - 2 * title.x;
    title.h = p->height * 20 / 100;
    title.font_pt = 44;
    title.valign = PRES_VALIGN_BOTTOM;
    push_para(&title.paras, SV_LIT("Title"), PRES_ALIGN_CENTER);
    title.paras.items[0].runs.items[0].bold = true;
    push_shape(&s.shapes, &title);
    PresShape sub;
    pres_shape_copy(&sub, &title);
    str_set(&sub.name, SV_LIT("Subtitle"));
    sub.is_title = false;
    sub.y = title.y + title.h + p->height * 3 / 100;
    sub.h = p->height * 15 / 100;
    sub.font_pt = 24;
    sub.valign = PRES_VALIGN_TOP;
    str_set(&sub.text_color, SV_LIT("59636E"));
    paras_free(&sub.paras);
    push_para(&sub.paras, SV_LIT("Subtitle"), PRES_ALIGN_CENTER);
    array_push(&s.shapes, sub);
    array_push(&p->slides, s);
    pres_shape_free(&title);
}

void pres_new_slide(const PresDeck *p, bool with_boxes, PresSlide *s) {
    pres_slide_init(s);
    if (!with_boxes) return;
    const long margin = p->width / 24;
    PresShape title;
    pres_shape_init(&title);
    str_set(&title.name, SV_LIT("Title"));
    title.is_title = true;
    title.x = margin;
    title.y = p->height * 5 / 100;
    title.w = p->width - 2 * margin;
    title.h = p->height * 15 / 100;
    title.font_pt = 36;
    title.valign = PRES_VALIGN_MIDDLE;
    push_para(&title.paras, SV_LIT("Title"), PRES_ALIGN_LEFT);
    title.paras.items[0].runs.items[0].bold = true;
    PresShape body;
    pres_shape_init(&body);
    str_set(&body.name, SV_LIT("Content"));
    body.x = margin;
    body.y = title.y + title.h + p->height * 3 / 100;
    body.w = title.w;
    body.h = p->height - body.y - p->height * 7 / 100;
    body.font_pt = 24;
    body.autofit = true;
    push_para(&body.paras, SV_LIT("Point"), PRES_ALIGN_LEFT);
    body.paras.items[0].bullet = true;
    array_push(&s->shapes, title);
    array_push(&s->shapes, body);
}

void pres_new_text_box(const PresDeck *p, StrView text, PresShape *s) {
    pres_shape_init(s);
    str_set(&s->name, SV_LIT("Text"));
    s->w = p->width / 3;
    s->h = p->height / 8;
    s->x = (p->width - s->w) / 2;
    s->y = (p->height - s->h) / 2;
    s->font_pt = 24;
    push_para(&s->paras, text, PRES_ALIGN_LEFT);
}

void pres_new_shape(const PresDeck *p, PresShapeKind kind, PresShape *s) {
    pres_shape_init(s);
    s->kind = kind;
    str_set(&s->name, kind == PRES_SHAPE_ELLIPSE ? SV_LIT("Ellipse") : kind == PRES_SHAPE_LINE ? SV_LIT("Line") : SV_LIT("Rectangle"));
    s->w = p->width / 4;
    s->h = kind == PRES_SHAPE_LINE ? 0 : p->height / 4;
    s->x = (p->width - s->w) / 2;
    s->y = (p->height - s->h) / 2;
    if (kind == PRES_SHAPE_LINE) {
        str_set(&s->line, SV_LIT("1F2328"));
        s->line_pt = 2;
    } else {
        str_set(&s->fill, SV_LIT("6B8AFD"));
        str_set(&s->line, SV_LIT("3F5FD6"));
        s->line_pt = 1;
        str_set(&s->text_color, SV_LIT("FFFFFF"));
        s->valign = PRES_VALIGN_MIDDLE;
        push_para(&s->paras, SV_LIT(""), PRES_ALIGN_CENTER);
    }
}

// --- Text editing ----------------------------------------------------------------------

static int prev_utf8(StrView s, int off) {
    if (off <= 0) return 0;
    int i = off - 1;
    while (i > 0 && ((unsigned char)s.ptr[i] & 0xC0) == 0x80) --i;
    return i;
}
static int next_utf8(StrView s, int off) {
    const int n = (int)s.len;
    if (off >= n) return n;
    int i = off + 1;
    while (i < n && ((unsigned char)s.ptr[i] & 0xC0) == 0x80) ++i;
    return i;
}
static int imax(int a, int b) { return a < b ? b : a; }
static int imin(int a, int b) { return b < a ? b : a; }
// std::clamp as libstdc++ computes it.
static int iclamp(int v, int lo, int hi) { return imin(imax(v, lo), hi); }

// The run holding byte `off` of a paragraph's text, and the offset in it.
// At a boundary between two runs the earlier one wins, so typing at the
// end of a bold word carries on in bold.
static void locate_run(const PresPara *p, int off, size_t *run, int *in) {
    int pos = 0;
    for (size_t i = 0; i < p->runs.len; ++i) {
        const int len = (int)p->runs.items[i].text.len;
        if (off <= pos + len) {
            *run = i;
            *in = off - pos;
            return;
        }
        pos += len;
    }
    *run = p->runs.len == 0 ? 0 : p->runs.len - 1;
    *in = p->runs.len == 0 ? 0 : (int)array_last(&p->runs).text.len;
}

static void remove_run(PresPara *p, size_t i) {
    pres_run_free(&p->runs.items[i]);
    array_remove(&p->runs, i);
}

static void insert_run(PresPara *p, size_t i, const PresRun *r) {
    PresRun c;
    pres_run_copy(&c, r);
    array_insert(&p->runs, i, c);
}

// Deletes bytes [a, b) of a paragraph's text, across runs; runs left
// empty go, except the last one standing (it keeps the paragraph's style).
static void delete_text_range(PresPara *p, int a, int b) {
    int pos = 0;
    for (size_t i = 0; i < p->runs.len; i++) {
        PresRun *r = &p->runs.items[i];
        const int len = (int)r->text.len;
        const int lo = imax(a, pos), hi = imin(b, pos + len);
        if (lo < hi) str_erase(&r->text, (size_t)(lo - pos), (size_t)(hi - lo));
        if (r->text.len == 0) {
            str_clear(&r->tex);  // an equation deleted is gone, not an empty equation
            r->display = false;
        }
        pos += len;
    }
    for (size_t i = p->runs.len; i-- > 0;)
        if (p->runs.items[i].text.len == 0 && p->runs.len > 1) remove_run(p, i);
}

static void clamp_caret(PresShape *s, int *para, int *off) {
    if (s->paras.len == 0) push_para(&s->paras, SV_LIT(""), PRES_ALIGN_LEFT);
    *para = iclamp(*para, 0, (int)s->paras.len - 1);
    *off = iclamp(*off, 0, (int)para_text_len(&s->paras.items[*para]));
}

void pres_insert_text(PresShape *s, int *para, int *off, StrView text) {
    clamp_caret(s, para, off);
    PresPara *p = &s->paras.items[*para];
    if (p->runs.len == 0) {
        // A new paragraph takes the look of the text before it.
        PresRun r;
        pres_run_init(&r);
        for (int k = *para - 1; k >= 0; --k) {
            const PresPara *prev = &s->paras.items[k];
            if (prev->runs.len) {
                pres_run_free(&r);
                pres_run_copy(&r, &array_last(&prev->runs));
                str_clear(&r.link);
                break;
            }
        }
        str_clear(&r.text);
        array_push(&p->runs, r);
    }
    size_t run = 0;
    int in = 0;
    locate_run(p, *off, &run, &in);
    if (pres_run_is_math(&p->runs.items[run])) {
        // Beside an equation, not in it: a plain run of its own there
        // (the neighbouring text run's, when there is one).
        const bool after = in > 0;
        const size_t nb = after ? run + 1 : run;
        if (after && nb < p->runs.len && !pres_run_is_math(&p->runs.items[nb])) {
            run = nb;
            in = 0;
        } else if (!after && run > 0 && !pres_run_is_math(&p->runs.items[run - 1])) {
            run = run - 1;
            in = (int)p->runs.items[run].text.len;
        } else {
            PresRun plain;
            pres_run_copy(&plain, &p->runs.items[run]);
            str_clear(&plain.tex);
            plain.display = false;
            str_clear(&plain.text);
            array_insert(&p->runs, nb, plain);
            run = nb;
            in = 0;
        }
    }
    str_insert(&p->runs.items[run].text, (size_t)in, text);
    *off += (int)text.len;
}

void pres_insert_math(PresShape *s, int *para, int *off, StrView tex) {
    clamp_caret(s, para, off);
    PresPara *p = &s->paras.items[*para];
    PresRun m;
    pres_math_run(&m, tex, false);
    const int mlen = (int)m.text.len;
    if (p->runs.len == 0) {
        array_push(&p->runs, m);
        *off += mlen;
        return;
    }
    size_t run = 0;
    int in = 0;
    locate_run(p, *off, &run, &in);
    const PresRun *at = &p->runs.items[run];
    m.bold = at->bold;
    m.italic = at->italic;
    str_set(&m.color, str_view(&at->color));
    m.size_pt = at->size_pt;
    if (pres_run_is_math(at) || in == (int)at->text.len) {
        array_insert(&p->runs, run + (in > 0 ? 1 : 0), m);
    } else if (in == 0) {
        array_insert(&p->runs, run, m);
    } else {
        PresRun rest;
        pres_run_copy(&rest, at);
        str_set(&rest.text, sv_tail(str_view(&at->text), (size_t)in));
        str_truncate(&p->runs.items[run].text, (size_t)in);
        array_insert(&p->runs, run + 1, rest);
        array_insert(&p->runs, run + 1, m);
    }
    *off += mlen;
}

static void remove_para(PresShape *s, size_t i) {
    pres_para_free(&s->paras.items[i]);
    array_remove(&s->paras, i);
}

bool pres_delete_char(PresShape *s, int *para, int *off, bool forward) {
    clamp_caret(s, para, off);
    PresPara *p = &s->paras.items[*para];
    Str text = STR_INIT;
    pres_para_plain_text(p, &text);
    const StrView t = str_view(&text);
    bool done = true;
    if (!forward && *off > 0) {
        const int a = prev_utf8(t, *off);
        delete_text_range(p, a, *off);
        *off = a;
    } else if (forward && *off < (int)t.len) {
        delete_text_range(p, *off, next_utf8(t, *off));
    } else if (!forward && *para > 0) {
        // Joins the previous paragraph.
        PresPara *prev = &s->paras.items[*para - 1];
        const int len = (int)para_text_len(prev);
        for (size_t i = 0; i < p->runs.len; i++)
            if (p->runs.items[i].text.len) insert_run(prev, prev->runs.len, &p->runs.items[i]);
        remove_para(s, (size_t)*para);
        --*para;
        *off = len;
    } else if (forward && *para + 1 < (int)s->paras.len) {
        PresPara next;
        pres_para_copy(&next, &s->paras.items[*para + 1]);
        for (size_t i = 0; i < next.runs.len; i++)
            if (next.runs.items[i].text.len) insert_run(p, p->runs.len, &next.runs.items[i]);
        pres_para_free(&next);
        remove_para(s, (size_t)*para + 1);
    } else {
        done = false;
    }
    str_free(&text);
    return done;
}

void pres_split_paragraph(PresShape *s, int *para, int *off) {
    clamp_caret(s, para, off);
    PresPara *p = &s->paras.items[*para];
    PresPara tail = *p;
    tail.runs = (PresRunList)ARRAY_INIT;
    size_t run = 0;
    int in = 0;
    locate_run(p, *off, &run, &in);
    if (p->runs.len && pres_run_is_math(&p->runs.items[run])) {
        // An equation goes whole to whichever side the caret leaves it on.
        const size_t first_tail = in > 0 ? run + 1 : run;
        for (size_t k = first_tail; k < p->runs.len; ++k) array_push(&tail.runs, p->runs.items[k]);
        p->runs.len = first_tail;
    } else if (p->runs.len) {
        PresRun *head = &p->runs.items[run];
        PresRun rest;
        pres_run_copy(&rest, head);
        str_set(&rest.text, sv_tail(str_view(&head->text), (size_t)in));
        str_truncate(&head->text, (size_t)in);
        array_push(&tail.runs, rest);
        for (size_t k = run + 1; k < p->runs.len; ++k) array_push(&tail.runs, p->runs.items[k]);
        p->runs.len = run + 1;
    }
    array_insert(&s->paras, (size_t)*para + 1, tail);
    ++*para;
    *off = 0;
}

void pres_new_equation(const PresDeck *p, StrView tex, double pt, PresShape *s) {
    pres_shape_init(s);
    str_set(&s->name, SV_LIT("Equation"));
    double wem = 0, hem = 0;
    tex_math_extent(tex, true, &wem, &hem, NULL);
    s->font_pt = pt;
    // (With room to spare: the estimate is not the typesetter.)
    s->w = lround((wem * 1.15 + 1.0) * pt * (double)PRES_EMU_PER_PT);
    s->h = lround((hem + 0.8) * pt * (double)PRES_EMU_PER_PT);
    s->x = (p->width - s->w) / 2;
    s->y = (p->height - s->h) / 2;
    s->valign = PRES_VALIGN_MIDDLE;
    PresPara para;
    pres_para_init(&para);
    para.align = PRES_ALIGN_CENTER;
    PresRun r;
    pres_math_run(&r, tex, true);
    array_push(&para.runs, r);
    array_push(&s->paras, para);
}

bool pres_is_presentation_path(StrView path) {
    Str ext = pres_ext_of(path);
    const bool r = sv_eq_cstr(str_view(&ext), "pptx") || sv_eq_cstr(str_view(&ext), "odp");
    str_free(&ext);
    return r;
}

static void set_error(Str *error, const char *a, StrView b, const char *c) {
    if (!error) return;
    str_set(error, sv_from_cstr(a));
    str_append(error, b);
    str_append_cstr(error, c);
}

bool pres_load(StrView path, PresDeck *out, Str *error) {
    Str cpath = str_from(path);
    FILE *f = fopen(str_cstr(&cpath), "rb");
    str_free(&cpath);
    if (!f) {
        set_error(error, "cannot read ", path, "");
        return false;
    }
    Str bytes = STR_INIT;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) str_append_n(&bytes, buf, n);
    fclose(f);
    Str ext = pres_ext_of(path);
    bool ok = false;
    if (sv_eq_cstr(str_view(&ext), "pptx")) ok = pres_load_pptx(str_view(&bytes), out, error);
    else if (sv_eq_cstr(str_view(&ext), "odp")) ok = pres_load_odp(str_view(&bytes), out, error);
    else set_error(error, "not a presentation (.pptx or .odp): ", path, "");
    str_free(&ext);
    str_free(&bytes);
    return ok;
}

bool pres_save(const PresDeck *p, StrView path, Str *error) {
    Str ext = pres_ext_of(path);
    Str bytes = STR_INIT;
    bool ok = true;
    if (sv_eq_cstr(str_view(&ext), "pptx")) pres_save_pptx(p, &bytes);
    else if (sv_eq_cstr(str_view(&ext), "odp")) pres_save_odp(p, &bytes);
    else {
        set_error(error, "cannot save a presentation as .", str_view(&ext), " (pptx or odp)");
        ok = false;
    }
    if (ok) {
        Str cpath = str_from(path);
        FILE *f = fopen(str_cstr(&cpath), "wb");
        str_free(&cpath);
        ok = f && fwrite(bytes.ptr ? bytes.ptr : "", 1, bytes.len, f) == bytes.len;
        if (f) fclose(f);
        if (!ok) set_error(error, "cannot write ", path, "");
    }
    str_free(&bytes);
    str_free(&ext);
    return ok;
}

Str pres_normalize_color(StrView c) {
    Str s = str_from(c);
    if (s.len && s.ptr[0] == '#') str_erase(&s, 0, 1);
    if (s.len == 3) {
        const char t[6] = {s.ptr[0], s.ptr[0], s.ptr[1], s.ptr[1], s.ptr[2], s.ptr[2]};
        str_set(&s, sv_make(t, 6));
    }
    if (s.len != 6) {
        str_clear(&s);
        return s;
    }
    for (size_t i = 0; i < s.len; i++) {
        if (!isxdigit((unsigned char)s.ptr[i])) {
            str_clear(&s);
            return s;
        }
        s.ptr[i] = (char)toupper((unsigned char)s.ptr[i]);
    }
    return s;
}

long pres_odf_length_to_emu(const char *len) {
    char *end = NULL;
    const double v = strtod(len, &end);
    const char *unit = end ? end : "";
    double emu_per = 360000.0;  // cm
    if (strcmp(unit, "mm") == 0) emu_per = 36000.0;
    else if (strcmp(unit, "in") == 0 || strcmp(unit, "inch") == 0) emu_per = 914400.0;
    else if (strcmp(unit, "pt") == 0) emu_per = 12700.0;
    else if (strcmp(unit, "pc") == 0) emu_per = 152400.0;
    else if (strcmp(unit, "px") == 0) emu_per = 9525.0;
    else if (strcmp(unit, "m") == 0) emu_per = 36000000.0;
    return lround(v * emu_per);
}

Str pres_emu_to_cm(long emu) {
    char b[32];
    snprintf(b, sizeof b, "%.3fcm", (double)emu / 360000.0);
    return str_from_cstr(b);
}

// --- Shared helpers ------------------------------------------------------------------

void pres_nodes_free(PresNodes *l) { array_free(l); }

const char *pres_local(const char *name) {
    if (!name) return "";
    const char *colon = strrchr(name, ':');
    return colon ? colon + 1 : name;
}

bool pres_is(const XmlNode *n, const char *local) {
    return n && n->type == XML_NODE_ELEMENT && strcmp(pres_local(xml_node_name(n)), local) == 0;
}

XmlNode *pres_child(const XmlNode *n, const char *local) {
    if (!n) return NULL;
    for (size_t i = 0; i < n->nchildren; i++)
        if (pres_is(n->children[i], local)) return n->children[i];
    return NULL;
}

PresNodes pres_children(const XmlNode *n, const char *local) {
    PresNodes out = ARRAY_INIT;
    if (!n) return out;
    for (size_t i = 0; i < n->nchildren; i++)
        if (pres_is(n->children[i], local)) array_push(&out, n->children[i]);
    return out;
}

PresNodes pres_elements(const XmlNode *n) {
    PresNodes out = ARRAY_INIT;
    if (!n) return out;
    for (size_t i = 0; i < n->nchildren; i++)
        if (n->children[i]->type == XML_NODE_ELEMENT) array_push(&out, n->children[i]);
    return out;
}

XmlNode *pres_path(const XmlNode *n, const char *path) {
    XmlNode *cur = (XmlNode *)n;
    const size_t plen = strlen(path);
    size_t i = 0;
    Str seg = STR_INIT;
    while (cur && i <= plen) {
        const char *slash = strchr(path + i, '/');
        const size_t j = slash ? (size_t)(slash - path) : plen;
        str_set(&seg, sv_make(path + i, j - i));
        cur = pres_child(cur, str_cstr(&seg));
        i = j + 1;
    }
    str_free(&seg);
    return cur;
}

static const char *const kPrefixes[] = {"r:", "xlink:", "svg:", "draw:", "fo:", "style:", "text:", "presentation:", "table:", "office:", "a:", "p:"};

// The index of attribute `local` (any of the prefixes above), or XML_NO_ATTR.
static size_t find_attr(const XmlNode *n, const char *local) {
    size_t i = xml_node_attribute(n, local);
    if (i != XML_NO_ATTR) return i;
    Str q = STR_INIT;
    for (size_t k = 0; k < sizeof kPrefixes / sizeof kPrefixes[0] && i == XML_NO_ATTR; k++) {
        str_set(&q, sv_from_cstr(kPrefixes[k]));
        str_append_cstr(&q, local);
        i = xml_node_attribute(n, str_cstr(&q));
    }
    str_free(&q);
    return i;
}

const char *pres_attr(const XmlNode *n, const char *local) {
    if (!n) return "";
    const size_t i = find_attr(n, local);
    return i == XML_NO_ATTR ? "" : xml_attr_as_string(n, i, "");
}

bool pres_has_attr(const XmlNode *n, const char *local) { return n && find_attr(n, local) != XML_NO_ATTR; }

void pres_all_text(const XmlNode *n, Str *out) {
    if (!n) return;
    for (size_t i = 0; i < n->nchildren; i++) {
        const XmlNode *c = n->children[i];
        if (c->type == XML_NODE_PCDATA || c->type == XML_NODE_CDATA) str_append_cstr(out, xml_node_value(c));
        else if (c->type == XML_NODE_ELEMENT) pres_all_text(c, out);
    }
}

bool pres_parse_xml(StrView text, XmlDocument *doc, XmlNode **root) {
    if (!xml_document_load(doc, text.ptr ? text.ptr : "", text.len, NULL)) return false;
    *root = xml_document_element(doc);
    return *root != NULL;
}

void pres_esc(Str *o, StrView s) {
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        switch (c) {
            case '&': str_append_cstr(o, "&amp;"); break;
            case '<': str_append_cstr(o, "&lt;"); break;
            case '>': str_append_cstr(o, "&gt;"); break;
            case '"': str_append_cstr(o, "&quot;"); break;
            default:
                if ((unsigned char)c < 0x20 && c != '\t' && c != '\n') break;
                str_push(o, c);
        }
    }
}

static void rgb_of(StrView rgb, double *r, double *g, double *b) {
    Str c = str_from(rgb);
    const long v = strtol(str_cstr(&c), NULL, 16);
    str_free(&c);
    *r = (double)((v >> 16) & 0xFF) / 255.0;
    *g = (double)((v >> 8) & 0xFF) / 255.0;
    *b = (double)(v & 0xFF) / 255.0;
}

static double dclamp01(double v) {
    const double m = v < 0.0 ? 0.0 : v;  // std::max(v, 0.0)
    return 1.0 < m ? 1.0 : m;            // std::min(.., 1.0)
}
static int hex_channel(double v) { return (int)lround(dclamp01(v) * 255.0); }

static Str hex_of(double r, double g, double b) {
    return str_printf("%02X%02X%02X", hex_channel(r), hex_channel(g), hex_channel(b));
}

static double hue_to_rgb(double p, double q, double t) {
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.0 / 6) return p + (q - p) * 6 * t;
    if (t < 0.5) return q;
    if (t < 2.0 / 3) return p + (q - p) * (2.0 / 3 - t) * 6;
    return p;
}

static double dmax(double a, double b) { return a < b ? b : a; }
static double dmin(double a, double b) { return b < a ? b : a; }

Str pres_apply_lum(StrView rgb, int lum_mod, int lum_off) {
    if (rgb.len != 6 || (lum_mod == 100000 && lum_off == 0)) return str_from(rgb);
    double r, g, b;
    rgb_of(rgb, &r, &g, &b);
    const double mx = dmax(dmax(r, g), b), mn = dmin(dmin(r, g), b);
    double h = 0, s = 0, l = (mx + mn) / 2;
    if (mx != mn) {
        const double d = mx - mn;
        s = l > 0.5 ? d / (2 - mx - mn) : d / (mx + mn);
        if (mx == r) h = (g - b) / d + (g < b ? 6 : 0);
        else if (mx == g) h = (b - r) / d + 2;
        else h = (r - g) / d + 4;
        h /= 6;
    }
    l = dclamp01(l * lum_mod / 100000.0 + lum_off / 100000.0);
    if (s == 0) return hex_of(l, l, l);
    const double q = l < 0.5 ? l * (1 + s) : l + s - l * s, p = 2 * l - q;
    return hex_of(hue_to_rgb(p, q, h + 1.0 / 3), hue_to_rgb(p, q, h), hue_to_rgb(p, q, h - 1.0 / 3));
}

Str pres_apply_shade(StrView rgb, int shade, int tint) {
    if (rgb.len != 6) return str_from(rgb);
    double r, g, b;
    rgb_of(rgb, &r, &g, &b);
    if (shade > 0) {
        const double k = shade / 100000.0;
        r *= k;
        g *= k;
        b *= k;
    }
    if (tint > 0) {
        const double k = tint / 100000.0;
        r = 1 - (1 - r) * k;
        g = 1 - (1 - g) * k;
        b = 1 - (1 - b) * k;
    }
    return hex_of(r, g, b);
}

Str pres_resolve_part(StrView owner_part, StrView target) {
    Str base = STR_INIT;
    if (target.len && target.ptr[0] == '/') {
        str_set(&base, sv_tail(target, 1));
    } else {
        const size_t slash = sv_rfind_char(owner_part, '/');
        if (slash != SV_NPOS) str_set(&base, sv_sub(owner_part, 0, slash + 1));
        str_append(&base, target);
    }
    // The segments kept, as (offset, length) into base.
    typedef struct {
        size_t at, len;
    } Seg;
    ARRAY(Seg) parts = ARRAY_INIT;
    size_t i = 0;
    while (i < base.len) {
        size_t j = i;
        while (j < base.len && base.ptr[j] != '/') j++;
        const StrView seg = sv_make(base.ptr + i, j - i);
        if (seg.len == 0 || sv_eq_cstr(seg, ".")) {
        } else if (sv_eq_cstr(seg, "..")) {
            if (parts.len) parts.len--;
        } else {
            Seg sg = {i, j - i};
            array_push(&parts, sg);
        }
        i = j + 1;
    }
    Str out = STR_INIT;
    for (size_t k = 0; k < parts.len; ++k) {
        if (k) str_push(&out, '/');
        str_append(&out, sv_make(base.ptr + parts.items[k].at, parts.items[k].len));
    }
    array_free(&parts);
    str_free(&base);
    return out;
}

Str pres_ext_of(StrView path) {
    const size_t dot = sv_rfind_char(path, '.');
    size_t slash = SV_NPOS;
    for (size_t i = path.len; i-- > 0;)
        if (path.ptr[i] == '/' || path.ptr[i] == '\\') {
            slash = i;
            break;
        }
    if (dot == SV_NPOS || (slash != SV_NPOS && dot < slash)) return (Str)STR_INIT;
    Str e = str_from(sv_tail(path, dot + 1));
    str_ascii_lower(&e);
    if (sv_eq_cstr(str_view(&e), "jpg")) str_set(&e, SV_LIT("jpeg"));
    return e;
}

const char *pres_mime_for_ext(StrView ext) {
    if (sv_eq_cstr(ext, "png")) return "image/png";
    if (sv_eq_cstr(ext, "jpeg")) return "image/jpeg";
    if (sv_eq_cstr(ext, "gif")) return "image/gif";
    if (sv_eq_cstr(ext, "bmp")) return "image/bmp";
    if (sv_eq_cstr(ext, "svg")) return "image/svg+xml";
    if (sv_eq_cstr(ext, "emf")) return "image/x-emf";
    if (sv_eq_cstr(ext, "wmf")) return "image/x-wmf";
    if (sv_eq_cstr(ext, "tiff") || sv_eq_cstr(ext, "tif")) return "image/tiff";
    return "application/octet-stream";
}
