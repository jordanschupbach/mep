#include "pdf_annots.h"

#include <string.h>

#include "base/array.h"

// std::min/std::max exactly: the first argument unless the second is
// strictly smaller/larger.
static double min_d(double a, double b) { return b < a ? b : a; }
static double max_d(double a, double b) { return a < b ? b : a; }

// Resolves an indirect reference to its target object; copies any other
// object through unchanged. Same helper shape pdf_links.c/pdf_content.c
// use.
static void deref(const unsigned char *data, size_t len, const PdfXref *table, const PdfObj *obj, PdfObj *out) {
    if (!pdf_obj_is_reference(obj)) {
        pdf_obj_copy(out, obj);
        return;
    }
    pdf_xref_resolve_object(data, len, table, obj->ref_val.num, obj->ref_val.gen, out);
}

// A PDF /C colour array is 0 (transparent), 1 (gray), 3 (RGB) or 4
// (CMYK) numbers (spec 12.5.6.3). Normalises to RGB 0..1; leaves the
// caller's default in place for the 0-length ("no colour") case.
static bool read_color(const PdfObj *c, double out_rgb[3]) {
    if (!pdf_obj_is_array(c)) return false;
    const PdfObj *a = c->array_val.items;
    if (c->array_val.len == 1) {
        double g = pdf_obj_as_double(&a[0], 0.0);
        out_rgb[0] = out_rgb[1] = out_rgb[2] = g;
        return true;
    }
    if (c->array_val.len == 3) {
        out_rgb[0] = pdf_obj_as_double(&a[0], 0.0);
        out_rgb[1] = pdf_obj_as_double(&a[1], 0.0);
        out_rgb[2] = pdf_obj_as_double(&a[2], 0.0);
        return true;
    }
    if (c->array_val.len == 4) {
        double cy = pdf_obj_as_double(&a[0], 0.0), m = pdf_obj_as_double(&a[1], 0.0),
               ye = pdf_obj_as_double(&a[2], 0.0), k = pdf_obj_as_double(&a[3], 0.0);
        out_rgb[0] = (1.0 - cy) * (1.0 - k);
        out_rgb[1] = (1.0 - m) * (1.0 - k);
        out_rgb[2] = (1.0 - ye) * (1.0 - k);
        return true;
    }
    return false;
}

void pdf_markup_annot_init(PdfMarkupAnnot *a) {
    memset(a, 0, sizeof *a);
    a->kind = PDF_ANNOT_HIGHLIGHT;
    a->color[0] = 1;
    a->color[1] = 1;
    a->color[2] = 0;
    a->opacity = 0.4;
    a->icon = str_from_cstr("Note");
}

void pdf_markup_annot_free(PdfMarkupAnnot *a) {
    array_free(&a->quads);
    str_free(&a->contents);
    str_free(&a->author);
    str_free(&a->modified);
    str_free(&a->icon);
}

void pdf_markup_annot_copy(PdfMarkupAnnot *dst, const PdfMarkupAnnot *src) {
    if (dst == src) return;
    pdf_markup_annot_free(dst);
    *dst = *src;
    dst->quads.items = NULL;
    dst->quads.len = dst->quads.cap = 0;
    for (size_t i = 0; i < src->quads.len; ++i) array_push(&dst->quads, src->quads.items[i]);
    dst->contents = str_from(str_view(&src->contents));
    dst->author = str_from(str_view(&src->author));
    dst->modified = str_from(str_view(&src->modified));
    dst->icon = str_from(str_view(&src->icon));
}

void pdf_markup_annot_list_free(PdfMarkupAnnotList *list) {
    for (size_t i = 0; i < list->len; ++i) pdf_markup_annot_free(&list->items[i]);
    array_free(list);
}

// Reads one /Annots entry; false if it isn't a markup annotation this
// reader handles (or is malformed), leaving `*a` to be freed.
static bool read_annot(const unsigned char *data, size_t len, const PdfXref *table, const PdfObj *annot_ref,
                       int page_index, PdfMarkupAnnot *a) {
    PdfObj annot = PDF_OBJ_INIT;
    bool ok = false;
    deref(data, len, table, annot_ref, &annot);
    if (!pdf_obj_is_dict(&annot)) goto done;
    const PdfObj *subtype = pdf_obj_find(&annot, "Subtype");
    if (!subtype || !pdf_obj_is_name(subtype)) goto done;

    a->page = page_index;
    a->from_file = true;
    if (pdf_obj_is_reference(annot_ref)) {
        a->src_obj = annot_ref->ref_val.num;
        a->src_gen = annot_ref->ref_val.gen;
    }

    if (sv_eq_cstr(str_view(&subtype->str_val), "Highlight")) {
        a->kind = PDF_ANNOT_HIGHLIGHT;
    } else if (sv_eq_cstr(str_view(&subtype->str_val), "Text")) {
        a->kind = PDF_ANNOT_TEXT;
    } else {
        goto done;  // not a markup annotation this reader handles
    }

    const PdfObj *rect = pdf_obj_find(&annot, "Rect");
    if (!rect || !pdf_obj_is_array(rect) || rect->array_val.len != 4) goto done;
    double rx0 = pdf_obj_as_double(&rect->array_val.items[0], 0.0), ry0 = pdf_obj_as_double(&rect->array_val.items[1], 0.0);
    double rx1 = pdf_obj_as_double(&rect->array_val.items[2], 0.0), ry1 = pdf_obj_as_double(&rect->array_val.items[3], 0.0);
    a->rect[0] = min_d(rx0, rx1);
    a->rect[1] = min_d(ry0, ry1);
    a->rect[2] = max_d(rx0, rx1);
    a->rect[3] = max_d(ry0, ry1);

    const PdfObj *c = pdf_obj_find(&annot, "C");
    if (c) read_color(c, a->color);
    const PdfObj *ca = pdf_obj_find(&annot, "CA");
    if (ca) a->opacity = pdf_obj_as_double(ca, a->opacity);
    const PdfObj *contents = pdf_obj_find(&annot, "Contents");
    if (contents && pdf_obj_is_string(contents)) str_set(&a->contents, str_view(&contents->str_val));
    const PdfObj *t = pdf_obj_find(&annot, "T");
    if (t && pdf_obj_is_string(t)) str_set(&a->author, str_view(&t->str_val));
    const PdfObj *m = pdf_obj_find(&annot, "M");
    if (m && pdf_obj_is_string(m)) str_set(&a->modified, str_view(&m->str_val));

    if (a->kind == PDF_ANNOT_HIGHLIGHT) {
        const PdfObj *qp = pdf_obj_find(&annot, "QuadPoints");
        if (!qp || !pdf_obj_is_array(qp) || qp->array_val.len < 8) goto done;
        const PdfObj *q = qp->array_val.items;
        size_t nquads = qp->array_val.len / 8;
        for (size_t i = 0; i < nquads; ++i) {
            PdfQuad quad;
            const size_t b = i * 8;
            quad.x1 = pdf_obj_as_double(&q[b + 0], 0.0);
            quad.y1 = pdf_obj_as_double(&q[b + 1], 0.0);
            quad.x2 = pdf_obj_as_double(&q[b + 2], 0.0);
            quad.y2 = pdf_obj_as_double(&q[b + 3], 0.0);
            quad.x3 = pdf_obj_as_double(&q[b + 4], 0.0);
            quad.y3 = pdf_obj_as_double(&q[b + 5], 0.0);
            quad.x4 = pdf_obj_as_double(&q[b + 6], 0.0);
            quad.y4 = pdf_obj_as_double(&q[b + 7], 0.0);
            array_push(&a->quads, quad);
        }
        if (a->quads.len == 0) goto done;
    } else {  // Text
        const PdfObj *name = pdf_obj_find(&annot, "Name");
        if (name && pdf_obj_is_name(name)) str_set(&a->icon, str_view(&name->str_val));
        const PdfObj *open = pdf_obj_find(&annot, "Open");
        if (open && open->type == PDF_BOOL) a->open = open->bool_val;
    }
    ok = true;
done:
    pdf_obj_free(&annot);
    return ok;
}

void pdf_annots_page(const unsigned char *data, size_t len, const PdfXref *table, const PdfDocument *document,
                     int page_index, PdfMarkupAnnotList *out) {
    const PdfPage *page = pdf_document_page(document, page_index);
    if (!page) return;

    const PdfObj *annots_ref = pdf_obj_find(&page->dict, "Annots");
    if (!annots_ref) return;
    PdfObj annots = PDF_OBJ_INIT;
    deref(data, len, table, annots_ref, &annots);
    if (pdf_obj_is_array(&annots)) {
        for (size_t i = 0; i < annots.array_val.len; ++i) {
            PdfMarkupAnnot a;
            pdf_markup_annot_init(&a);
            if (read_annot(data, len, table, &annots.array_val.items[i], page_index, &a)) {
                array_push(out, a);
            } else {
                pdf_markup_annot_free(&a);
            }
        }
    }
    pdf_obj_free(&annots);
}
