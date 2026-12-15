#include "pdf_links.h"

#include <string.h>

#include "base/array.h"
#include "pdf_outline.h"

// Same [a b c d e f] affine transform and page-to-device derivation as
// pdf_content.h/.c's own PdfMat/pdf_render_page_to_device_matrix/pdf_render_transform
// -- duplicated rather than shared, same tradeoff as pdf_outline.c's
// own append_utf8 comment explains: pdf_content.c pulls in the font/
// rasterizer stack (pdf_font.h, gfx/rasterizer.h) for its content-stream
// interpreter, none of which a Link-annotation-rect reader needs, and
// this transform is a self-contained ~15 lines with no other
// dependents worth a new shared header over. Keep any change to the
// derivation itself in sync with pdf_content.c's own copy.
typedef struct Mat2D {
    double a, b, c, d, e, f;
} Mat2D;

static void transform(const Mat2D *m, double x, double y, double *out_x, double *out_y) {
    *out_x = m->a * x + m->c * y + m->e;
    *out_y = m->b * x + m->d * y + m->f;
}

static Mat2D make_mat(double a, double b, double c, double d, double e, double f) {
    Mat2D m = {a, b, c, d, e, f};
    return m;
}

static Mat2D page_to_device_matrix(double llx, double lly, double urx, double ury, int rotate, double px_per_pt) {
    double w = urx - llx, h = ury - lly;
    Mat2D m;
    if (rotate == 90) {
        m = make_mat(0, 1, 1, 0, 0, 0);
    } else if (rotate == 180) {
        m = make_mat(-1, 0, 0, 1, w, 0);
    } else if (rotate == 270) {
        m = make_mat(0, -1, -1, 0, h, w);
    } else {
        m = make_mat(1, 0, 0, -1, 0, h);
    }
    m.e = m.e - m.a * llx - m.c * lly;
    m.f = m.f - m.b * llx - m.d * lly;
    m.a *= px_per_pt;
    m.b *= px_per_pt;
    m.c *= px_per_pt;
    m.d *= px_per_pt;
    m.e *= px_per_pt;
    m.f *= px_per_pt;
    return m;
}

// std::min/std::max exactly: the first argument unless the second is
// strictly smaller/larger.
static double min_d(double a, double b) { return b < a ? b : a; }
static double max_d(double a, double b) { return a < b ? b : a; }

// `obj` itself, or what it references, into `*out`.
static void deref(const unsigned char *data, size_t len, const PdfXref *table, const PdfObj *obj, PdfObj *out) {
    if (!pdf_obj_is_reference(obj)) {
        pdf_obj_copy(out, obj);
        return;
    }
    pdf_xref_resolve_object(data, len, table, obj->ref_val.num, obj->ref_val.gen, out);
}

void pdf_page_link_init(PdfPageLink *link) {
    memset(link, 0, sizeof *link);
    link->target_page = -1;
}

void pdf_page_link_free(PdfPageLink *link) { str_free(&link->uri); }

void pdf_page_link_copy(PdfPageLink *dst, const PdfPageLink *src) {
    *dst = *src;
    dst->uri = str_from(str_view(&src->uri));
}

void pdf_page_link_list_free(PdfPageLinkList *list) {
    for (size_t i = 0; i < list->len; ++i) pdf_page_link_free(&list->items[i]);
    array_free(list);
}

// Reads one /Annots entry into *link; false if it isn't a usable link.
static bool read_link(const unsigned char *data, size_t len, const PdfXref *table, const PdfDocument *document,
                      const PdfObj *annot_ref, const Mat2D *m, PdfPageLink *link) {
    PdfObj annot = PDF_OBJ_INIT;
    bool ok = false;
    deref(data, len, table, annot_ref, &annot);
    if (!pdf_obj_is_dict(&annot)) goto done;
    const PdfObj *subtype = pdf_obj_find(&annot, "Subtype");
    if (!subtype || !pdf_obj_is_name(subtype) || !sv_eq_cstr(str_view(&subtype->str_val), "Link")) goto done;

    const PdfObj *rect = pdf_obj_find(&annot, "Rect");
    if (!rect || !pdf_obj_is_array(rect) || rect->array_val.len != 4) goto done;
    double rx0 = pdf_obj_as_double(&rect->array_val.items[0], 0.0);
    double ry0 = pdf_obj_as_double(&rect->array_val.items[1], 0.0);
    double rx1 = pdf_obj_as_double(&rect->array_val.items[2], 0.0);
    double ry1 = pdf_obj_as_double(&rect->array_val.items[3], 0.0);

    double dx0, dy0, dx1, dy1;
    transform(m, rx0, ry0, &dx0, &dy0);
    transform(m, rx1, ry1, &dx1, &dy1);

    link->x0 = (float)min_d(dx0, dx1);
    link->x1 = (float)max_d(dx0, dx1);
    link->y0 = (float)min_d(dy0, dy1);
    link->y1 = (float)max_d(dy0, dy1);

        // A Link annotation's target is either its own /Dest, or an /A
        // action -- exactly the same two shapes walk_outline checks for an
        // outline item (pdf_outline.c), except a Link's /A can also be
        // a /URI action rather than only /GoTo, checked for first since
        // pdf_outline_resolve_dest_page has nothing useful to do with one (its /S is
        // "URI", not "GoTo", so it looks up a /D a key that doesn't exist
        // and correctly returns -1 anyway -- checking explicitly here
        // just avoids that pointless call and actually recovers the URI).
    const PdfObj *action = pdf_obj_find(&annot, "A");
    const PdfObj *dest = action ? NULL : pdf_obj_find(&annot, "Dest");
    if (action) {
        PdfObj resolved_action = PDF_OBJ_INIT;
        deref(data, len, table, action, &resolved_action);
        const PdfObj *subtype_s = pdf_obj_is_dict(&resolved_action) ? pdf_obj_find(&resolved_action, "S") : NULL;
        if (subtype_s && pdf_obj_is_name(subtype_s) && sv_eq_cstr(str_view(&subtype_s->str_val), "URI")) {
            const PdfObj *uri = pdf_obj_find(&resolved_action, "URI");
            if (uri && pdf_obj_is_string(uri)) str_set(&link->uri, str_view(&uri->str_val));
        } else {
            link->target_page = pdf_outline_resolve_dest_page(data, len, table, document, action);
        }
        pdf_obj_free(&resolved_action);
    } else if (dest) {
        link->target_page = pdf_outline_resolve_dest_page(data, len, table, document, dest);
    }

    ok = !(link->target_page < 0 && link->uri.len == 0);  // neither shape resolved: nothing to jump to
done:
    pdf_obj_free(&annot);
    return ok;
}

void pdf_links_page(const unsigned char *data, size_t len, const PdfXref *table, const PdfDocument *document,
                    int page_index, float px_per_pt, PdfPageLinkList *out) {
    const PdfPage *page = pdf_document_page(document, page_index);
    if (!page) return;

    const PdfObj *annots_ref = pdf_obj_find(&page->dict, "Annots");
    if (!annots_ref) return;
    PdfObj annots = PDF_OBJ_INIT;
    deref(data, len, table, annots_ref, &annots);
    if (pdf_obj_is_array(&annots)) {
        Mat2D m = page_to_device_matrix(page->effective_box[0], page->effective_box[1], page->effective_box[2],
                                        page->effective_box[3], page->rotate, (double)px_per_pt);
        for (size_t i = 0; i < annots.array_val.len; ++i) {
            PdfPageLink link = {0, 0, 0, 0, -1, STR_INIT};
            if (read_link(data, len, table, document, &annots.array_val.items[i], &m, &link)) {
                array_push(out, link);
            } else {
                str_free(&link.uri);
            }
        }
    }
    pdf_obj_free(&annots);
}
