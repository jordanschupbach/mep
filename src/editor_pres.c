// The presentation editor's model side: a PresSession (editor_pres.h) per
// open .pptx/.odp, its keyboard handling in PresNormal and PresInsert, and
// the edits the toolbar, the mouse (ui_pres.cpp's DrawPresPane) and Lua
// make.
//
// PresNormal works on objects:
//   j/k, PageDown/PageUp  next / previous slide       gg / G  first / last slide
//   Tab / Shift-Tab       select the next / previous shape; Esc deselects
//   arrows                nudge the selection (Shift: further); with nothing
//                         selected, previous / next slide
//   Enter, i, a           type into the selection     x, Delete  delete it
//   t r o O L             add a text box / rectangle / ellipse / rounded
//                         rectangle / line
//   n N X                 new slide / duplicate slide / delete slide
//   J K                   move the slide later / earlier
//   y p D                 copy / paste / duplicate the selected shape
//   ] [                   bring forward / send backward
//   + -                   larger / smaller text       b  bullets on / off
//   Ctrl-B/I/U            bold / italic / underline   u, Ctrl-Z  undo
//   Ctrl-Y, Ctrl-Shift-Z  redo                        P  present (Esc ends)
//   Ctrl-R                theme colours on / off (in every mode, as in the
//                         PDF and image viewers)
// PresInsert types into the selected shape: arrows, Home/End, Enter (a new
// paragraph), Backspace/Delete, Tab/Shift-Tab (list level), Ctrl-B/I/U on
// the caret's paragraph, Esc back to PresNormal.

#include "editor_pres.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/map.h"
#include "base/mem.h"
#include "editor_state.h"
#include "gfx/input.h"
#include "image_doc.h"

enum { PRES_MAX_UNDO = 200 };

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }
static long minl(long a, long b) { return a < b ? a : b; }
static long maxl(long a, long b) { return a > b ? a : b; }

// --- Sessions -----------------------------------------------------------------------

PresSession *editor_pres_find(const EditorState *editor, int buffer_id) {
    PresSession **slot = intmap_get(&editor->presdocs_, (uint64_t)buffer_id);
    return slot ? *slot : NULL;
}

size_t editor_pres_count(const EditorState *editor) { return intmap_len(&editor->presdocs_); }

const PresSession *editor_pres_at(const EditorState *editor, size_t index) {
    PresSession **slot = intmap_value_at(&editor->presdocs_, index);
    return slot ? *slot : NULL;
}

static void history_clear(EditorPresHistory *h) {
    for (size_t i = 0; i < h->len; i++) pres_deck_free(&h->items[i]);
    h->len = 0;
}

static void free_session(PresSession *s) {
    pres_deck_free(&s->doc);
    history_clear(&s->undo_stack);
    array_free(&s->undo_stack);
    history_clear(&s->redo_stack);
    array_free(&s->redo_stack);
    pres_shape_free(&s->clipboard);
    pres_shape_free(&s->drag_orig);
    free(s);
}

PresSession *editor_pres_create(EditorState *editor, int buffer_id, PresDeck *doc) {
    PresSession *s = (PresSession *)xmalloc(sizeof *s);
    memset(s, 0, sizeof *s);
    s->buffer_id = buffer_id;
    s->doc = *doc;
    pres_deck_init(doc);
    s->selected = -1;
    s->theme_colors = true;
    pres_shape_init(&s->clipboard);
    s->drag = EDITOR_PRES_DRAG_NONE;
    s->drag_handle = -1;
    pres_shape_init(&s->drag_orig);
    IntMap *map = &editor->presdocs_;
    if (!map->core.value_size) intmap_init(map, sizeof(PresSession *));
    bool added;
    PresSession **slot = intmap_put(map, (uint64_t)buffer_id, &added);
    if (!added) free_session(*slot);
    *slot = s;
    return s;
}

void editor_pres_remove(EditorState *editor, int buffer_id) {
    PresSession *s = NULL;
    if (intmap_remove(&editor->presdocs_, (uint64_t)buffer_id, &s)) free_session(s);
}

void editor_pres_free_all(EditorState *editor) {
    IntMap *map = &editor->presdocs_;
    for (size_t i = 0; i < intmap_len(map); i++) free_session(*(PresSession **)intmap_value_at(map, i));
    intmap_free(map);
}

// --- Slides and the selection -------------------------------------------------------

PresSlide *editor_pres_current_slide(PresSession *sess) {
    if (sess->doc.slides.len == 0) {
        PresSlide s;
        pres_slide_init(&s);
        array_push(&sess->doc.slides, s);
    }
    sess->slide = clampi(sess->slide, 0, (int)sess->doc.slides.len - 1);
    return &sess->doc.slides.items[sess->slide];
}

PresShape *editor_pres_selected_shape(PresSession *sess) {
    PresSlide *s = editor_pres_current_slide(sess);
    if (sess->selected < 0 || sess->selected >= (int)s->shapes.len) {
        sess->selected = -1;
        return NULL;
    }
    return &s->shapes.items[sess->selected];
}

void editor_pres_push_undo(PresSession *sess) {
    PresDeck copy;
    pres_deck_copy(&copy, &sess->doc);
    array_push(&sess->undo_stack, copy);
    if (sess->undo_stack.len > PRES_MAX_UNDO) {
        pres_deck_free(&sess->undo_stack.items[0]);
        memmove(sess->undo_stack.items, sess->undo_stack.items + 1, (sess->undo_stack.len - 1) * sizeof(PresDeck));
        sess->undo_stack.len--;
    }
    history_clear(&sess->redo_stack);
}

void editor_pres_mark_modified(EditorState *editor, PresSession *sess) {
    sess->modified = true;
    editor_pres_host_mark_buffer(editor, sess->buffer_id);
}

static void set_status(EditorState *editor, const char *msg) { str_set(&editor->status_message_, sv_from_cstr(msg)); }

// Moves the newest snapshot of `from` into the document, the document onto `to`.
static void history_step(EditorState *editor, PresSession *sess, EditorPresHistory *from, EditorPresHistory *to) {
    array_push(to, sess->doc);
    sess->doc = from->items[--from->len];
    editor_pres_selected_shape(sess);
    editor_pres_mark_modified(editor, sess);
}

void editor_pres_undo(EditorState *editor, PresSession *sess) {
    if (sess->undo_stack.len == 0) {
        set_status(editor, "Already at oldest change");
        return;
    }
    history_step(editor, sess, &sess->undo_stack, &sess->redo_stack);
}

void editor_pres_redo(EditorState *editor, PresSession *sess) {
    if (sess->redo_stack.len == 0) {
        set_status(editor, "Already at newest change");
        return;
    }
    history_step(editor, sess, &sess->redo_stack, &sess->undo_stack);
}

void editor_pres_goto_slide(EditorState *editor, PresSession *sess, int slide) {
    if (editor->mode_ == EDITOR_MODE_PRES_INSERT) editor->mode_ = EDITOR_MODE_PRES_NORMAL;
    const int last = (int)sess->doc.slides.len - 1;
    sess->slide = clampi(slide, 0, last > 0 ? last : 0);
    sess->selected = -1;
    sess->drag = EDITOR_PRES_DRAG_NONE;
}

void editor_pres_select(EditorState *editor, PresSession *sess, int shape) {
    if (editor->mode_ == EDITOR_MODE_PRES_INSERT && shape != sess->selected) editor->mode_ = EDITOR_MODE_PRES_NORMAL;
    sess->selected = shape;
    editor_pres_selected_shape(sess);
}

int editor_pres_shape_at(const PresSession *sess, double x, double y) {
    if (sess->slide < 0 || sess->slide >= (int)sess->doc.slides.len) return -1;
    const PresSlide *s = &sess->doc.slides.items[sess->slide];
    const double slop = (double)sess->doc.width / 200.0;  // lines are thin
    for (size_t i = s->shapes.len; i-- > 0;) {
        const PresShape *sh = &s->shapes.items[i];
        const double x0 = (double)minl(sh->x, sh->x + sh->w), x1 = (double)maxl(sh->x, sh->x + sh->w);
        const double y0 = (double)minl(sh->y, sh->y + sh->h), y1 = (double)maxl(sh->y, sh->y + sh->h);
        if (sh->kind == PRES_SHAPE_LINE) {
            // Within reach of the segment.
            const double dx = (double)sh->w, dy = (double)sh->h;
            const double len2 = dx * dx + dy * dy;
            double t = len2 > 0 ? ((x - (double)sh->x) * dx + (y - (double)sh->y) * dy) / len2 : 0;
            t = clampd(t, 0.0, 1.0);
            const double px = (double)sh->x + t * dx - x, py = (double)sh->y + t * dy - y;
            if (px * px + py * py <= slop * slop * 4) return (int)i;
            continue;
        }
        if (x >= x0 - slop && x <= x1 + slop && y >= y0 - slop && y <= y1 + slop) return (int)i;
    }
    return -1;
}

// --- Slides and shapes ----------------------------------------------------------------

void editor_pres_add_slide(EditorState *editor, PresSession *sess, bool duplicate) {
    editor_pres_push_undo(sess);
    editor_pres_current_slide(sess);
    PresSlide s;
    if (duplicate) pres_slide_copy(&s, &sess->doc.slides.items[sess->slide]);
    else pres_new_slide(&sess->doc, true, &s);
    array_insert(&sess->doc.slides, (size_t)sess->slide + 1, s);
    editor_pres_goto_slide(editor, sess, sess->slide + 1);
    editor_pres_mark_modified(editor, sess);
    char msg[64];
    snprintf(msg, sizeof msg, "slide %d of %zu", sess->slide + 1, sess->doc.slides.len);
    set_status(editor, msg);
}

void editor_pres_delete_slide(EditorState *editor, PresSession *sess) {
    editor_pres_push_undo(sess);
    editor_pres_current_slide(sess);
    pres_slide_free(&sess->doc.slides.items[sess->slide]);
    array_remove(&sess->doc.slides, (size_t)sess->slide);
    if (sess->doc.slides.len == 0) {
        PresSlide s;
        pres_new_slide(&sess->doc, true, &s);
        array_push(&sess->doc.slides, s);
    }
    const int last = (int)sess->doc.slides.len - 1;
    editor_pres_goto_slide(editor, sess, sess->slide < last ? sess->slide : last);
    editor_pres_mark_modified(editor, sess);
}

static void swap_slides(PresSlide *a, PresSlide *b) {
    PresSlide t = *a;
    *a = *b;
    *b = t;
}

static void swap_shapes(PresShape *a, PresShape *b) {
    PresShape t = *a;
    *a = *b;
    *b = t;
}

void editor_pres_move_slide(EditorState *editor, PresSession *sess, int delta) {
    const int to = sess->slide + delta;
    if (to < 0 || to >= (int)sess->doc.slides.len) return;
    editor_pres_push_undo(sess);
    swap_slides(&sess->doc.slides.items[sess->slide], &sess->doc.slides.items[to]);
    editor_pres_goto_slide(editor, sess, to);
    editor_pres_mark_modified(editor, sess);
}

void editor_pres_add_shape(EditorState *editor, PresSession *sess, PresShapeKind kind) {
    editor_pres_push_undo(sess);
    PresSlide *s = editor_pres_current_slide(sess);
    PresShape sh;
    if (kind == PRES_SHAPE_TEXT) pres_new_text_box(&sess->doc, sv_from_cstr(""), &sh);
    else pres_new_shape(&sess->doc, kind, &sh);
    // Step away from a shape just added in the same place.
    for (int guard = 0; guard < 20; ++guard) {
        bool clash = false;
        for (size_t i = 0; i < s->shapes.len; i++) clash = clash || (s->shapes.items[i].x == sh.x && s->shapes.items[i].y == sh.y);
        if (!clash) break;
        sh.x += sess->doc.width / 50;
        sh.y += sess->doc.height / 50;
    }
    array_push(&s->shapes, sh);
    sess->selected = (int)s->shapes.len - 1;
    editor_pres_mark_modified(editor, sess);
    // A new text box is for typing into.
    if (kind == PRES_SHAPE_TEXT) {
        sess->caret_para = 0;
        sess->caret_off = 0;
        editor->mode_ = EDITOR_MODE_PRES_INSERT;
    }
}

static bool read_file(StrView path, Str *out) {
    Str cpath = str_from(path);
    FILE *f = fopen(str_cstr(&cpath), "rb");
    str_free(&cpath);
    if (!f) return false;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) str_append_n(out, buf, n);
    fclose(f);
    return true;
}

bool editor_pres_insert_image(EditorState *editor, PresSession *sess, StrView path) {
    Str bytes = STR_INIT;
    if (!read_file(path, &bytes)) {
        str_free(&bytes);
        return false;
    }
    ImageData img;
    image_data_init(&img);
    if (bytes.len == 0 || !image_data_load(&img, (const unsigned char *)str_cstr(&bytes), bytes.len) || img.width <= 0 ||
        img.height <= 0) {
        image_data_free(&img);
        str_free(&bytes);
        return false;
    }
    editor_pres_push_undo(sess);
    PresShape sh;
    pres_shape_init(&sh);
    sh.kind = PRES_SHAPE_IMAGE;
    str_set(&sh.name, sv_from_cstr("Picture"));
    // As large as fits in 60% of the slide, its aspect kept.
    const double kw = (double)sess->doc.width * 0.6 / img.width, kh = (double)sess->doc.height * 0.6 / img.height;
    const double k = kh < kw ? kh : kw;
    sh.w = lround(img.width * k);
    sh.h = lround(img.height * k);
    sh.x = (sess->doc.width - sh.w) / 2;
    sh.y = (sess->doc.height - sh.h) / 2;
    size_t dot = path.len;
    while (dot > 0 && path.ptr[dot - 1] != '.') dot--;  // just past the last '.', or 0
    Str ext = str_from(sv_make(path.ptr + dot, path.len - dot));
    for (size_t i = 0; i < ext.len; i++) ext.ptr[i] = (char)tolower((unsigned char)ext.ptr[i]);
    str_set(&sh.image_ext, sv_eq_cstr(str_view(&ext), "jpg") ? sv_from_cstr("jpeg") : str_view(&ext));
    str_free(&ext);
    size_t slash = path.len;
    while (slash > 0 && path.ptr[slash - 1] != '/') slash--;
    str_set(&sh.alt, sv_make(path.ptr + slash, path.len - slash));
    sh.image = pres_blob_new(str_view(&bytes));
    str_free(&bytes);
    image_data_free(&img);
    PresSlide *s = editor_pres_current_slide(sess);
    array_push(&s->shapes, sh);
    sess->selected = (int)s->shapes.len - 1;
    editor_pres_mark_modified(editor, sess);
    return true;
}

void editor_pres_delete_shape(EditorState *editor, PresSession *sess) {
    if (!editor_pres_selected_shape(sess)) return;
    editor_pres_push_undo(sess);
    PresSlide *s = editor_pres_current_slide(sess);
    pres_shape_free(&s->shapes.items[sess->selected]);
    array_remove(&s->shapes, (size_t)sess->selected);
    sess->selected = -1;
    if (editor->mode_ == EDITOR_MODE_PRES_INSERT) editor->mode_ = EDITOR_MODE_PRES_NORMAL;
    editor_pres_mark_modified(editor, sess);
}

void editor_pres_duplicate_shape(EditorState *editor, PresSession *sess) {
    PresShape *sh = editor_pres_selected_shape(sess);
    if (!sh) return;
    editor_pres_push_undo(sess);
    PresShape copy;
    pres_shape_copy(&copy, sh);
    copy.x += sess->doc.width / 50;
    copy.y += sess->doc.height / 50;
    copy.is_title = false;
    PresSlide *s = editor_pres_current_slide(sess);
    array_push(&s->shapes, copy);
    sess->selected = (int)s->shapes.len - 1;
    editor_pres_mark_modified(editor, sess);
}

void editor_pres_copy_shape(EditorState *editor, PresSession *sess) {
    PresShape *sh = editor_pres_selected_shape(sess);
    if (!sh) return;
    PresShape copy;
    pres_shape_copy(&copy, sh);
    pres_shape_free(&sess->clipboard);
    sess->clipboard = copy;
    sess->has_clipboard = true;
    str_set(&editor->status_message_, sv_from_cstr("copied "));
    str_append(&editor->status_message_, sh->name.len ? str_view(&sh->name) : sv_from_cstr("shape"));
}

void editor_pres_paste_shape(EditorState *editor, PresSession *sess) {
    if (!sess->has_clipboard) return;
    editor_pres_push_undo(sess);
    PresShape copy;
    pres_shape_copy(&copy, &sess->clipboard);
    copy.is_title = false;
    PresSlide *s = editor_pres_current_slide(sess);
    for (size_t i = 0; i < s->shapes.len; i++)
        if (s->shapes.items[i].x == copy.x && s->shapes.items[i].y == copy.y) {
            copy.x += sess->doc.width / 50;
            copy.y += sess->doc.height / 50;
        }
    array_push(&s->shapes, copy);
    sess->selected = (int)s->shapes.len - 1;
    editor_pres_mark_modified(editor, sess);
}

void editor_pres_restack(EditorState *editor, PresSession *sess, int delta) {
    if (!editor_pres_selected_shape(sess)) return;
    PresSlide *s = editor_pres_current_slide(sess);
    const int to = clampi(sess->selected + delta, 0, (int)s->shapes.len - 1);
    if (to == sess->selected) return;
    editor_pres_push_undo(sess);
    swap_shapes(&s->shapes.items[sess->selected], &s->shapes.items[to]);
    sess->selected = to;
    editor_pres_mark_modified(editor, sess);
}

// --- Formatting -----------------------------------------------------------------------

// The paragraphs formatting applies to: the caret's while typing, else all
// (as a [first, last) index range into sh->paras).
static void targets(PresShape *sh, bool typing, int para, size_t *first, size_t *last) {
    if (sh->paras.len == 0) {
        PresPara p;
        pres_para_init(&p);
        array_push(&sh->paras, p);
    }
    if (typing && para >= 0 && para < (int)sh->paras.len) {
        *first = (size_t)para;
        *last = (size_t)para + 1;
    } else {
        *first = 0;
        *last = sh->paras.len;
    }
}

static bool *flag(PresRun *r, char which) {
    switch (which) {
        case 'b': return &r->bold;
        case 'i': return &r->italic;
        case 'u': return &r->underline;
        default: return &r->strike;
    }
}

static bool typing(const EditorState *editor) { return editor->mode_ == EDITOR_MODE_PRES_INSERT; }

void editor_pres_toggle_style(EditorState *editor, PresSession *sess, char which) {
    PresShape *sh = editor_pres_selected_shape(sess);
    if (!sh || !pres_shape_has_text(sh)) return;
    if (!typing(editor)) editor_pres_push_undo(sess);
    size_t first, last;
    targets(sh, typing(editor), sess->caret_para, &first, &last);
    bool all = true, any = false;
    for (size_t i = first; i < last; i++) {
        PresPara *p = &sh->paras.items[i];
        if (p->runs.len == 0) {
            PresRun r;
            pres_run_init(&r);
            array_push(&p->runs, r);
        }
        for (size_t j = 0; j < p->runs.len; j++) {
            all = all && *flag(&p->runs.items[j], which);
            any = true;
        }
    }
    for (size_t i = first; i < last; i++) {
        PresPara *p = &sh->paras.items[i];
        for (size_t j = 0; j < p->runs.len; j++) *flag(&p->runs.items[j], which) = !(all && any);
    }
    editor_pres_mark_modified(editor, sess);
}

static double step_size(double pt, double factor) { return clampd(round(pt * factor * 2) / 2, 6.0, 200.0); }

void editor_pres_step_font_size(EditorState *editor, PresSession *sess, double factor) {
    PresShape *sh = editor_pres_selected_shape(sess);
    if (!sh || !pres_shape_has_text(sh)) return;
    if (!typing(editor)) editor_pres_push_undo(sess);
    if (typing(editor)) {
        size_t first, last;
        targets(sh, true, sess->caret_para, &first, &last);
        for (size_t i = first; i < last; i++) {
            PresPara *p = &sh->paras.items[i];
            for (size_t j = 0; j < p->runs.len; j++) {
                PresRun *r = &p->runs.items[j];
                r->size_pt = step_size(r->size_pt > 0 ? r->size_pt : sh->font_pt, factor);
            }
        }
    } else {
        sh->font_pt = step_size(sh->font_pt, factor);
        for (size_t i = 0; i < sh->paras.len; i++) {
            PresPara *p = &sh->paras.items[i];
            for (size_t j = 0; j < p->runs.len; j++)
                if (p->runs.items[j].size_pt > 0) p->runs.items[j].size_pt = step_size(p->runs.items[j].size_pt, factor);
        }
    }
    editor_pres_mark_modified(editor, sess);
    char msg[64];
    snprintf(msg, sizeof msg, "text size %dpt", (int)lround(sh->font_pt));
    set_status(editor, msg);
}

void editor_pres_set_align(EditorState *editor, PresSession *sess, PresAlign align) {
    PresShape *sh = editor_pres_selected_shape(sess);
    if (!sh || !pres_shape_has_text(sh)) return;
    if (!typing(editor)) editor_pres_push_undo(sess);
    size_t first, last;
    targets(sh, typing(editor), sess->caret_para, &first, &last);
    for (size_t i = first; i < last; i++) sh->paras.items[i].align = align;
    editor_pres_mark_modified(editor, sess);
}

void editor_pres_toggle_bullets(EditorState *editor, PresSession *sess) {
    PresShape *sh = editor_pres_selected_shape(sess);
    if (!sh || !pres_shape_has_text(sh)) return;
    if (!typing(editor)) editor_pres_push_undo(sess);
    size_t first, last;
    targets(sh, typing(editor), sess->caret_para, &first, &last);
    bool all = true;
    for (size_t i = first; i < last; i++) all = all && sh->paras.items[i].bullet;
    for (size_t i = first; i < last; i++) {
        sh->paras.items[i].bullet = !all;
        sh->paras.items[i].numbered = false;
    }
    editor_pres_mark_modified(editor, sess);
}

void editor_pres_set_color(EditorState *editor, PresSession *sess, int which, StrView rgb) {
    PresShape *sh = editor_pres_selected_shape(sess);
    if (!sh) return;
    if (!typing(editor)) editor_pres_push_undo(sess);
    if (which == 1) {
        str_set(&sh->fill, rgb);
        // A text box given a fill becomes a shape (and loses it back).
        if (sh->kind == PRES_SHAPE_TEXT && rgb.len) sh->kind = PRES_SHAPE_RECT;
    } else if (which == 3) {
        str_set(&sh->line, rgb);
        if (rgb.len && sh->line_pt <= 0) sh->line_pt = 1.5;
    } else if (typing(editor)) {
        size_t first, last;
        targets(sh, true, sess->caret_para, &first, &last);
        for (size_t i = first; i < last; i++)
            for (size_t j = 0; j < sh->paras.items[i].runs.len; j++) str_set(&sh->paras.items[i].runs.items[j].color, rgb);
    } else {
        str_set(&sh->text_color, rgb);
        for (size_t i = 0; i < sh->paras.len; i++)
            for (size_t j = 0; j < sh->paras.items[i].runs.len; j++) str_clear(&sh->paras.items[i].runs.items[j].color);
    }
    editor_pres_mark_modified(editor, sess);
}

void editor_pres_set_background(EditorState *editor, PresSession *sess, StrView rgb) {
    editor_pres_push_undo(sess);
    str_set(&editor_pres_current_slide(sess)->background, rgb);
    editor_pres_mark_modified(editor, sess);
}

// --- Text -------------------------------------------------------------------------------

static int para_text_len(const PresPara *p) {
    size_t n = 0;
    for (size_t i = 0; i < p->runs.len; i++) n += p->runs.items[i].text.len;
    return (int)n;
}

void editor_pres_begin_text(EditorState *editor, PresSession *sess, int para, int off) {
    PresShape *sh = editor_pres_selected_shape(sess);
    if (!sh || !pres_shape_has_text(sh)) return;
    editor_pres_push_undo(sess);
    if (sh->paras.len == 0) {
        PresPara p;
        pres_para_init(&p);
        array_push(&sh->paras, p);
    }
    if (para < 0 || para >= (int)sh->paras.len) para = (int)sh->paras.len - 1;
    const int len = para_text_len(&sh->paras.items[para]);
    sess->caret_para = para;
    sess->caret_off = off < 0 || off > len ? len : off;
    editor->mode_ = EDITOR_MODE_PRES_INSERT;
}

void editor_pres_math(EditorState *editor, PresSession *sess, StrView tex) {
    if (tex.len == 0) {
        set_status(editor, "E: :PresMath needs TeX, e.g. :PresMath \\frac{a}{b}");
        return;
    }
    PresShape *sh = editor_pres_selected_shape(sess);
    if (sh && (typing(editor) || sess->math_from_typing) && pres_shape_has_text(sh)) {
        sess->math_from_typing = false;
        pres_insert_math(sh, &sess->caret_para, &sess->caret_off, tex);
        editor_pres_mark_modified(editor, sess);
        editor->mode_ = EDITOR_MODE_PRES_INSERT;
        return;
    }
    editor_pres_push_undo(sess);
    sh = editor_pres_selected_shape(sess);
    if (sh && pres_is_equation_shape(sh)) {
        // The box follows the equation, about the same centre.
        PresRun *run = &sh->paras.items[0].runs.items[0];
        PresShape fresh;
        pres_new_equation(&sess->doc, tex, run->size_pt > 0 ? run->size_pt : sh->font_pt, &fresh);
        const long cx = sh->x + sh->w / 2, cy = sh->y + sh->h / 2;
        sh->w = fresh.w;
        sh->h = fresh.h;
        sh->x = cx - sh->w / 2;
        sh->y = cy - sh->h / 2;
        str_set(&run->tex, tex);
        pres_shape_free(&fresh);
    } else {
        PresSlide *s = editor_pres_current_slide(sess);
        PresShape eq;
        pres_new_equation(&sess->doc, tex, 32, &eq);
        array_push(&s->shapes, eq);
        sess->selected = (int)s->shapes.len - 1;
    }
    editor_pres_mark_modified(editor, sess);
}

void editor_pres_edit_equation(EditorState *editor, PresSession *sess) {
    PresShape *sh = editor_pres_selected_shape(sess);
    if (!sh || !pres_is_equation_shape(sh)) return;
    Str cmd = str_from(sv_from_cstr("PresMath "));
    str_append(&cmd, str_view(&sh->paras.items[0].runs.items[0].tex));
    editor_pres_host_begin_command(editor, str_cstr(&cmd));
    str_free(&cmd);
}

void editor_pres_end_text(EditorState *editor, PresSession *sess) {
    if (typing(editor) && editor_pres_find(editor, editor_pres_host_current_buffer(editor)) == sess)
        editor->mode_ = EDITOR_MODE_PRES_NORMAL;
}

void editor_pres_set_shape_text(EditorState *editor, PresSession *sess, StrView text) {
    PresShape *sh = editor_pres_selected_shape(sess);
    if (!sh || !pres_shape_has_text(sh)) return;
    if (!typing(editor)) editor_pres_push_undo(sess);
    // Each line a paragraph, styled like the shape's first.
    PresPara proto;
    if (sh->paras.len == 0) pres_para_init(&proto);
    else pres_para_copy(&proto, &sh->paras.items[0]);
    PresRun run;
    if (proto.runs.len == 0) pres_run_init(&run);
    else pres_run_copy(&run, &proto.runs.items[0]);
    for (size_t i = 0; i < proto.runs.len; i++) pres_run_free(&proto.runs.items[i]);
    proto.runs.len = 0;
    for (size_t i = 0; i < sh->paras.len; i++) pres_para_free(&sh->paras.items[i]);
    sh->paras.len = 0;
    // As std::getline splits: a trailing newline ends the last line rather
    // than starting an empty one.
    size_t at = 0;
    while (at < text.len) {
        size_t end = at;
        while (end < text.len && text.ptr[end] != '\n') end++;
        PresPara p;
        pres_para_copy(&p, &proto);
        if (end > at) {
            str_set(&run.text, sv_make(text.ptr + at, end - at));
            PresRun r;
            pres_run_copy(&r, &run);
            array_push(&p.runs, r);
        }
        array_push(&sh->paras, p);
        at = end + 1;
    }
    if (sh->paras.len == 0) {
        PresPara p;
        pres_para_copy(&p, &proto);
        array_push(&sh->paras, p);
    }
    pres_run_free(&run);
    pres_para_free(&proto);
    sess->caret_para = 0;
    sess->caret_off = 0;
    editor_pres_mark_modified(editor, sess);
}

void editor_pres_insert_text(EditorState *editor, PresSession *sess, StrView text) {
    PresShape *sh = editor_pres_selected_shape(sess);
    if (!sh) return;
    pres_insert_text(sh, &sess->caret_para, &sess->caret_off, text);
    editor_pres_mark_modified(editor, sess);
}

void editor_pres_backspace(EditorState *editor, PresSession *sess, bool forward) {
    PresShape *sh = editor_pres_selected_shape(sess);
    if (sh && pres_delete_char(sh, &sess->caret_para, &sess->caret_off, forward)) editor_pres_mark_modified(editor, sess);
}

void editor_pres_split_paragraph(EditorState *editor, PresSession *sess) {
    PresShape *sh = editor_pres_selected_shape(sess);
    if (!sh) return;
    pres_split_paragraph(sh, &sess->caret_para, &sess->caret_off);
    editor_pres_mark_modified(editor, sess);
}

bool editor_pres_export(PresSession *sess, StrView path, Str *error) {
    if (path.len == 0) {
        if (error) str_set(error, sv_from_cstr("export to where? (:PresExport name.pptx or name.odp)"));
        return false;
    }
    return pres_save(&sess->doc, path, error);
}

void editor_pres_toggle_presenting(EditorState *editor, PresSession *sess) {
    sess->presenting = !sess->presenting;
    if (typing(editor)) editor->mode_ = EDITOR_MODE_PRES_NORMAL;
    sess->selected = -1;
    set_status(editor, sess->presenting ? "presenting -- j/k or arrows to move, Esc to stop" : "");
}

void editor_pres_wheel(EditorState *editor, float dy) {
    PresSession *sess = editor_pres_find(editor, editor_pres_host_current_buffer(editor));
    if (!sess) return;
    editor->wheel_accum_pres_ += dy;
    // One slide a notch.
    while (editor->wheel_accum_pres_ >= 1.0f) {
        editor->wheel_accum_pres_ -= 1.0f;
        editor_pres_goto_slide(editor, sess, sess->slide - 1);
    }
    while (editor->wheel_accum_pres_ <= -1.0f) {
        editor->wheel_accum_pres_ += 1.0f;
        editor_pres_goto_slide(editor, sess, sess->slide + 1);
    }
}

// --- Keys -------------------------------------------------------------------------------

static bool shift_down(void) { return gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT); }
static bool ctrl_down(void) { return gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL); }
static bool held(GfxKey k) { return gfx_is_key_pressed(k) || gfx_is_key_pressed_repeat(k); }
static void drain_chars(void) {
    while (gfx_get_char_pressed() > 0) {
    }
}
static void drain_keys(void) {
    while (gfx_get_key_pressed() != GFX_KEY_NONE) {
    }
}

void editor_pres_handle_normal_input(EditorState *editor) {
    PresSession *s = editor_pres_find(editor, editor_pres_host_current_buffer(editor));
    if (!s) {
        editor->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    s->math_from_typing = false;  // (a maths command line abandoned with Esc)
    const int slides = (int)s->doc.slides.len;
    const bool ctrl = ctrl_down(), shift = shift_down();
    PresShape *sel = editor_pres_selected_shape(s);

    if (ctrl && gfx_is_key_pressed(GFX_KEY_R)) s->theme_colors = !s->theme_colors;
    if (s->presenting) {
        if (gfx_is_key_pressed(GFX_KEY_ESCAPE)) editor_pres_toggle_presenting(editor, s);
        if (held(GFX_KEY_RIGHT) || held(GFX_KEY_DOWN) || held(GFX_KEY_PAGE_DOWN) || held(GFX_KEY_ENTER) || held(GFX_KEY_J))
            editor_pres_goto_slide(editor, s, s->slide + 1);
        if (held(GFX_KEY_LEFT) || held(GFX_KEY_UP) || held(GFX_KEY_PAGE_UP) || held(GFX_KEY_BACKSPACE) || held(GFX_KEY_K))
            editor_pres_goto_slide(editor, s, s->slide - 1);
        drain_chars();
        return;
    }

    if (ctrl) {
        if (gfx_is_key_pressed(GFX_KEY_Z)) {
            if (shift) editor_pres_redo(editor, s);
            else editor_pres_undo(editor, s);
        }
        if (gfx_is_key_pressed(GFX_KEY_Y)) editor_pres_redo(editor, s);
        if (gfx_is_key_pressed(GFX_KEY_B)) editor_pres_toggle_style(editor, s, 'b');
        if (gfx_is_key_pressed(GFX_KEY_I)) editor_pres_toggle_style(editor, s, 'i');
        if (gfx_is_key_pressed(GFX_KEY_U)) editor_pres_toggle_style(editor, s, 'u');
        if (gfx_is_key_pressed(GFX_KEY_C)) editor_pres_copy_shape(editor, s);
        if (gfx_is_key_pressed(GFX_KEY_V)) editor_pres_paste_shape(editor, s);
        if (gfx_is_key_pressed(GFX_KEY_D)) editor_pres_duplicate_shape(editor, s);
        drain_chars();
        return;
    }
    if (held(GFX_KEY_PAGE_DOWN)) editor_pres_goto_slide(editor, s, s->slide + 1);
    if (held(GFX_KEY_PAGE_UP)) editor_pres_goto_slide(editor, s, s->slide - 1);
    if (gfx_is_key_pressed(GFX_KEY_ESCAPE)) editor_pres_select(editor, s, -1);
    if (gfx_is_key_pressed(GFX_KEY_TAB)) {
        const int n = (int)editor_pres_current_slide(s)->shapes.len;
        if (n > 0) editor_pres_select(editor, s, ((s->selected < 0 ? (shift ? 0 : -1) : s->selected) + (shift ? n - 1 : 1)) % n);
    }
    if (sel) {
        // Nudge: a hundredth of the slide, a twentieth with Shift.
        const long step = shift ? s->doc.width / 20 : s->doc.width / 100;
        long dx = 0, dy = 0;
        if (held(GFX_KEY_LEFT)) dx -= step;
        if (held(GFX_KEY_RIGHT)) dx += step;
        if (held(GFX_KEY_UP)) dy -= step;
        if (held(GFX_KEY_DOWN)) dy += step;
        if (dx != 0 || dy != 0) {
            editor_pres_push_undo(s);
            sel = editor_pres_selected_shape(s);
            sel->x += dx;
            sel->y += dy;
            editor_pres_mark_modified(editor, s);
        }
        if (held(GFX_KEY_DELETE) || held(GFX_KEY_BACKSPACE)) editor_pres_delete_shape(editor, s);
        if (gfx_is_key_pressed(GFX_KEY_ENTER)) {
            // An equation is edited as TeX, on the command line. (A delete
            // above in the same frame clears the selection, and then both
            // branches do nothing; the C++ read the erased shape's slot
            // here only to pick between those two no-ops.)
            sel = editor_pres_selected_shape(s);
            if (sel && pres_is_equation_shape(sel)) editor_pres_edit_equation(editor, s);
            else editor_pres_begin_text(editor, s, -1, -1);
            // The Enter that started typing must not also split a paragraph
            // on PresInsert's first frame.
            drain_keys();
            drain_chars();
            return;
        }
    } else {
        if (held(GFX_KEY_LEFT) || held(GFX_KEY_UP)) editor_pres_goto_slide(editor, s, s->slide - 1);
        if (held(GFX_KEY_RIGHT) || held(GFX_KEY_DOWN)) editor_pres_goto_slide(editor, s, s->slide + 1);
    }

    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        if (cp == ':') {
            editor_pres_host_enter_command(editor);
            return;
        }
        if (cp == (int)editor->leader_key_ && editor_pres_host_leader(editor)) return;
        if (cp == 'g') {
            if (editor->pending_g_) {
                editor->pending_g_ = false;
                editor_pres_goto_slide(editor, s, 0);
            } else {
                editor->pending_g_ = true;
            }
            continue;
        }
        editor->pending_g_ = false;
        switch (cp) {
            case 'G': editor_pres_goto_slide(editor, s, slides - 1); break;
            case 'j': editor_pres_goto_slide(editor, s, s->slide + 1); break;
            case 'k': editor_pres_goto_slide(editor, s, s->slide - 1); break;
            case 'J': editor_pres_move_slide(editor, s, 1); break;
            case 'K': editor_pres_move_slide(editor, s, -1); break;
            case 'n': editor_pres_add_slide(editor, s, false); break;
            case 'N': editor_pres_add_slide(editor, s, true); break;
            case 'X': editor_pres_delete_slide(editor, s); break;
            case 't': editor_pres_add_shape(editor, s, PRES_SHAPE_TEXT); return;
            case 'r': editor_pres_add_shape(editor, s, PRES_SHAPE_RECT); break;
            case 'o': editor_pres_add_shape(editor, s, PRES_SHAPE_ELLIPSE); break;
            case 'O': editor_pres_add_shape(editor, s, PRES_SHAPE_ROUND_RECT); break;
            case 'L': editor_pres_add_shape(editor, s, PRES_SHAPE_LINE); break;
            case 'x': editor_pres_delete_shape(editor, s); break;
            case 'y': editor_pres_copy_shape(editor, s); break;
            case 'p': editor_pres_paste_shape(editor, s); break;
            case 'D': editor_pres_duplicate_shape(editor, s); break;
            case ']': editor_pres_restack(editor, s, 1); break;
            case '[': editor_pres_restack(editor, s, -1); break;
            case '+':
            case '=': editor_pres_step_font_size(editor, s, 1.1); break;
            case '-': editor_pres_step_font_size(editor, s, 1 / 1.1); break;
            case 'b': editor_pres_toggle_bullets(editor, s); break;
            case 'u': editor_pres_undo(editor, s); break;
            case 'P': editor_pres_toggle_presenting(editor, s); break;
            case 'i':
            case 'a':
                if (editor_pres_selected_shape(s)) {
                    editor_pres_begin_text(editor, s, -1, -1);
                    drain_keys();
                    drain_chars();
                    return;
                }
                break;
            default: break;
        }
    }
}

static void pres_utf8_encode(int cp, Str *out) {
    if (cp < 0x80) {
        str_push(out, (char)cp);
    } else if (cp < 0x800) {
        str_push(out, (char)(0xC0 | (cp >> 6)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        str_push(out, (char)(0xE0 | (cp >> 12)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else {
        str_push(out, (char)(0xF0 | (cp >> 18)));
        str_push(out, (char)(0x80 | ((cp >> 12) & 0x3F)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    }
}

// The UTF-8 character boundaries around a byte offset.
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

static void caret_para_text(const PresShape *sh, const PresSession *s, Str *out) {
    str_clear(out);
    pres_para_plain_text(&sh->paras.items[s->caret_para], out);
}

// After moving between paragraphs: the caret no further than the end, on a
// character boundary.
static void clamp_off(const PresShape *sh, PresSession *s) {
    Str t = STR_INIT;
    caret_para_text(sh, s, &t);
    if (s->caret_off > (int)t.len) s->caret_off = (int)t.len;
    while (s->caret_off > 0 && s->caret_off < (int)t.len && ((unsigned char)t.ptr[s->caret_off] & 0xC0) == 0x80) --s->caret_off;
    str_free(&t);
}

void editor_pres_handle_insert_input(EditorState *editor) {
    PresSession *s = editor_pres_find(editor, editor_pres_host_current_buffer(editor));
    if (!s) {
        editor->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    PresShape *sh = editor_pres_selected_shape(s);
    if (!sh || !pres_shape_has_text(sh)) {
        editor->mode_ = EDITOR_MODE_PRES_NORMAL;
        return;
    }
    if (sh->paras.len == 0) {
        PresPara p;
        pres_para_init(&p);
        array_push(&sh->paras, p);
    }
    const bool ctrl = ctrl_down(), shift = shift_down();
    bool escape = false, enter = false;
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) escape = true;
        else if (key == GFX_KEY_ENTER || key == GFX_KEY_KP_ENTER) enter = true;
    }
    if (escape) {
        editor->mode_ = EDITOR_MODE_PRES_NORMAL;
        drain_chars();
        return;
    }
    if (ctrl) {
        if (gfx_is_key_pressed(GFX_KEY_B)) editor_pres_toggle_style(editor, s, 'b');
        if (gfx_is_key_pressed(GFX_KEY_I)) editor_pres_toggle_style(editor, s, 'i');
        if (gfx_is_key_pressed(GFX_KEY_U)) editor_pres_toggle_style(editor, s, 'u');
        if (gfx_is_key_pressed(GFX_KEY_R)) s->theme_colors = !s->theme_colors;
        drain_chars();
        // Ctrl-M: maths at the caret (:PresMath, typing resumes after it).
        if (gfx_is_key_pressed(GFX_KEY_M)) {
            s->math_from_typing = true;
            editor_pres_host_begin_command(editor, "PresMath ");
        }
        return;
    }
    if (enter) editor_pres_split_paragraph(editor, s);
    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed())
        if (cp >= 32) {
            Str ch = STR_INIT;
            pres_utf8_encode(cp, &ch);
            editor_pres_insert_text(editor, s, str_view(&ch));
            str_free(&ch);
        }
    if (held(GFX_KEY_BACKSPACE)) editor_pres_backspace(editor, s, false);
    if (held(GFX_KEY_DELETE)) editor_pres_backspace(editor, s, true);
    if (gfx_is_key_pressed(GFX_KEY_TAB)) {
        PresPara *p = &sh->paras.items[clampi(s->caret_para, 0, (int)sh->paras.len - 1)];
        p->level = clampi(p->level + (shift ? -1 : 1), 0, 8);
        editor_pres_mark_modified(editor, s);
    }
    sh = editor_pres_selected_shape(s);
    if (!sh || sh->paras.len == 0) return;
    s->caret_para = clampi(s->caret_para, 0, (int)sh->paras.len - 1);
    Str text = STR_INIT;
    caret_para_text(sh, s, &text);
    s->caret_off = clampi(s->caret_off, 0, (int)text.len);
    if (held(GFX_KEY_LEFT)) {
        if (s->caret_off > 0) s->caret_off = prev_utf8(str_view(&text), s->caret_off);
        else if (s->caret_para > 0) {
            s->caret_para--;
            s->caret_off = para_text_len(&sh->paras.items[s->caret_para]);
        }
    }
    if (held(GFX_KEY_RIGHT)) {
        if (s->caret_off < (int)text.len) s->caret_off = next_utf8(str_view(&text), s->caret_off);
        else if (s->caret_para + 1 < (int)sh->paras.len) {
            s->caret_para++;
            s->caret_off = 0;
        }
    }
    str_free(&text);
    if (held(GFX_KEY_UP) && s->caret_para > 0) {
        s->caret_para--;
        clamp_off(sh, s);
    }
    if (held(GFX_KEY_DOWN) && s->caret_para + 1 < (int)sh->paras.len) {
        s->caret_para++;
        clamp_off(sh, s);
    }
    if (gfx_is_key_pressed(GFX_KEY_HOME)) s->caret_off = 0;
    if (gfx_is_key_pressed(GFX_KEY_END)) s->caret_off = para_text_len(&sh->paras.items[s->caret_para]);
}
