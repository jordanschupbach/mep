#include "pdf_document.h"

#include <string.h>

#include "base/array.h"

// std::min/std::max exactly: the first argument unless the second is
// strictly smaller/larger (so a NaN comparison keeps the first).
static double min_d(double a, double b) { return b < a ? b : a; }
static double max_d(double a, double b) { return a < b ? b : a; }

// The inheritable page attributes (spec 7.7.3.4: /Resources, /MediaBox,
// /CropBox, /Rotate) threaded down a /Pages tree -- bundled into one
// struct so flatten_page_tree's recursion doesn't need a growing
// parameter list every time another inheritable key is added.
typedef struct InheritedAttrs {
    PdfObj resources;  // Null if none found anywhere in the ancestor chain
    double media_box[4];
    double crop_box[4];
    bool has_crop_box;  // distinguishes "no /CropBox anywhere yet" from "defaults to media_box's own value"
    int rotate;
} InheritedAttrs;

#define INHERITED_ATTRS_INIT {PDF_OBJ_INIT, {0, 0, 612, 792}, {0, 0, 612, 792}, false, 0}

static void inherited_copy(InheritedAttrs *dst, const InheritedAttrs *src) {
    PdfObj resources = dst->resources;
    *dst = *src;
    dst->resources = resources;
    pdf_obj_copy(&dst->resources, &src->resources);
}

// `obj` itself, or what it references, into `*out`.
static void deref(const unsigned char *data, size_t len, const PdfXref *table, const PdfObj *obj, PdfObj *out) {
    if (!pdf_obj_is_reference(obj)) {
        pdf_obj_copy(out, obj);
        return;
    }
    pdf_xref_resolve_object(data, len, table, obj->ref_val.num, obj->ref_val.gen, out);
}

// Reads a /MediaBox- or /CropBox-shaped array (4 numbers, each possibly
// itself an indirect reference -- rare, but tolerated) into out[4].
// Leaves out[] untouched (caller already seeded it with the inherited/
// default value) if `box` isn't a well-formed 4-element numeric array.
// Returns whether it actually read something.
static bool read_box_if_valid(const unsigned char *data, size_t len, const PdfXref *table, const PdfObj *box,
                              double out[4]) {
    if (!pdf_obj_is_array(box) || box->array_val.len != 4) return false;
    double values[4];
    for (size_t i = 0; i < 4; ++i) {
        PdfObj v = PDF_OBJ_INIT;
        deref(data, len, table, &box->array_val.items[i], &v);
        bool ok = pdf_obj_is_number(&v);
        values[i] = pdf_obj_as_double(&v, 0.0);
        pdf_obj_free(&v);
        if (!ok) return false;  // malformed element: keep the caller's existing box entirely
    }
    // Normalize so [0]/[1] are the lower-left corner regardless of the
    // order a nonconforming producer wrote them in.
    out[0] = min_d(values[0], values[2]);
    out[1] = min_d(values[1], values[3]);
    out[2] = max_d(values[0], values[2]);
    out[3] = max_d(values[1], values[3]);
    return true;
}

// Intersects `box` with `bound` in place, clamping to whatever overlap
// exists (matches PDFium's own real behavior of never letting /CropBox
// extend a page beyond its physical /MediaBox, per spec 7.7.3.3). If
// there's no overlap at all (a degenerate/nonsensical CropBox), `bound`
// wins entirely rather than producing a zero/negative-size page.
static void intersect_box(double box[4], const double bound[4]) {
    double x0 = max_d(box[0], bound[0]);
    double y0 = max_d(box[1], bound[1]);
    double x1 = min_d(box[2], bound[2]);
    double y1 = min_d(box[3], bound[3]);
    if (x1 <= x0 || y1 <= y0) {
        memcpy(box, bound, 4 * sizeof(double));
        return;
    }
    box[0] = x0;
    box[1] = y0;
    box[2] = x1;
    box[3] = y1;
}

static int normalize_rotate(long long value) {
    int r = (int)(value % 360);
    if (r < 0) r += 360;
    r = (r / 90) * 90;  // fold a non-multiple-of-90 value down rather than rejecting it
    return r % 360;
}

typedef ARRAY(int) IntArray;

// Applies `node`'s own inheritable keys on top of `attrs`.
static void apply_node_attrs(const unsigned char *data, size_t len, const PdfXref *table, const PdfObj *node,
                             InheritedAttrs *attrs) {
    const PdfObj *r = pdf_obj_find(node, "Resources");
    if (r) deref(data, len, table, r, &attrs->resources);
    const PdfObj *mb = pdf_obj_find(node, "MediaBox");
    if (mb) read_box_if_valid(data, len, table, mb, attrs->media_box);
    const PdfObj *cb = pdf_obj_find(node, "CropBox");
    if (cb) {
        if (read_box_if_valid(data, len, table, cb, attrs->crop_box)) attrs->has_crop_box = true;
    }
    const PdfObj *rot = pdf_obj_find(node, "Rotate");
    if (rot) attrs->rotate = normalize_rotate(pdf_obj_as_int(rot, 0));
}

// Resolves the page-tree node at `ref` (a /Kids entry, or the initial
// /Pages reference) and recurses: a /Type /Pages node (or one with
// /Kids but no /Type, tolerated the same way) descends into its /Kids;
// anything else is treated as a leaf /Page. `visited` guards against a
// malformed circular /Kids chain.
static void flatten_page_tree(PdfDocument *doc, const unsigned char *data, size_t len, PdfRef ref,
                              const InheritedAttrs *inherited, IntArray *visited) {
    for (size_t i = 0; i < visited->len; ++i)
        if (visited->items[i] == ref.num) return;  // cyclic /Kids: stop
    array_push(visited, ref.num);
    if (visited->len > 100000) return;  // pathological tree depth/breadth: bail rather than hang

    const PdfXref *table = &doc->xref;
    PdfObj node = PDF_OBJ_INIT;
    pdf_xref_resolve_object(data, len, table, ref.num, ref.gen, &node);
    if (!pdf_obj_is_dict(&node)) {
        pdf_obj_free(&node);
        return;
    }

    InheritedAttrs attrs = INHERITED_ATTRS_INIT;
    inherited_copy(&attrs, inherited);
    apply_node_attrs(data, len, table, &node, &attrs);

    const PdfObj *kids = pdf_obj_find(&node, "Kids");
    const PdfObj *type = pdf_obj_find(&node, "Type");
    bool is_pages_node = (type && pdf_obj_text_is(type, "Pages")) || (!type && kids && pdf_obj_is_array(kids));

    if (is_pages_node && kids && pdf_obj_is_array(kids)) {
        for (size_t i = 0; i < kids->array_val.len; ++i) {
            const PdfObj *kid = &kids->array_val.items[i];
            if (pdf_obj_is_reference(kid)) flatten_page_tree(doc, data, len, kid->ref_val, &attrs, visited);
        }
        pdf_obj_free(&attrs.resources);
        pdf_obj_free(&node);
        return;
    }

    // Leaf /Page (or something tolerated as one -- no /Kids means it
    // can't be descended into further regardless of what /Type claims).
    PdfPage page = PDF_PAGE_INIT;
    page.object_num = ref.num;
    pdf_obj_move(&page.dict, &node);
    pdf_obj_move(&page.resources, &attrs.resources);
    memcpy(page.media_box, attrs.media_box, sizeof page.media_box);
    page.rotate = attrs.rotate;
    if (attrs.has_crop_box) {
        memcpy(page.effective_box, attrs.crop_box, sizeof page.effective_box);
        intersect_box(page.effective_box, attrs.media_box);
    } else {
        memcpy(page.effective_box, attrs.media_box, sizeof page.effective_box);
    }
    array_push(&doc->pages, page);
}

void pdf_page_free(PdfPage *page) {
    pdf_obj_free(&page->dict);
    pdf_obj_free(&page->resources);
}

void pdf_document_init(PdfDocument *doc) {
    pdf_xref_init(&doc->xref);
    doc->pages.items = NULL;
    doc->pages.len = doc->pages.cap = 0;
}

static void clear_pages(PdfDocument *doc) {
    for (size_t i = 0; i < doc->pages.len; ++i) pdf_page_free(&doc->pages.items[i]);
    array_free(&doc->pages);
}

void pdf_document_free(PdfDocument *doc) {
    clear_pages(doc);
    pdf_xref_free(&doc->xref);
}

void pdf_document_load(PdfDocument *doc, const unsigned char *data, size_t len) {
    clear_pages(doc);
    pdf_xref_free(&doc->xref);
    pdf_xref_init(&doc->xref);
    pdf_xref_load(&doc->xref, data, len);
    const PdfXref *table = &doc->xref;

    // PDFIUM_REMOVAL_PLAN.md Phase 12: a document that's encrypted but
    // couldn't be unlocked with an empty password (a real, non-empty
    // user password is required, or it uses an unsupported encryption
    // scheme) can't safely resolve anything past its own trailer --
    // every string/stream would come back as still-encrypted garbage.
    // Leaving the page list empty here (page count 0) matches PDFium's
    // own FPDF_ERR_PASSWORD outcome; a caller that needs to distinguish
    // this from "just an empty/malformed document" checks
    // pdf_xref_is_encrypted && !pdf_xref_encryption directly.
    if (pdf_xref_is_encrypted(table) && !pdf_xref_encryption(table)) return;

    const PdfObj *root_ref = pdf_obj_find(&table->trailer, "Root");
    if (!root_ref) return;
    PdfObj catalog = PDF_OBJ_INIT;
    deref(data, len, table, root_ref, &catalog);
    const PdfObj *pages_entry = pdf_obj_is_dict(&catalog) ? pdf_obj_find(&catalog, "Pages") : NULL;
    if (!pages_entry) {
        pdf_obj_free(&catalog);
        return;
    }

    InheritedAttrs root_attrs = INHERITED_ATTRS_INIT;
    IntArray visited = ARRAY_INIT;

    if (pdf_obj_is_reference(pages_entry)) {
        flatten_page_tree(doc, data, len, pages_entry->ref_val, &root_attrs, &visited);
    } else if (pdf_obj_is_dict(pages_entry)) {
        // Directly-embedded /Pages node (no indirection) -- rare but
        // tolerated; recurse by hand into its /Kids since
        // flatten_page_tree expects to resolve a reference itself.
        const PdfObj *node = pages_entry;
        const PdfObj *kids = pdf_obj_find(node, "Kids");
        if (kids && pdf_obj_is_array(kids)) {
            InheritedAttrs attrs = INHERITED_ATTRS_INIT;
            inherited_copy(&attrs, &root_attrs);
            apply_node_attrs(data, len, table, node, &attrs);
            for (size_t i = 0; i < kids->array_val.len; ++i) {
                const PdfObj *kid = &kids->array_val.items[i];
                if (pdf_obj_is_reference(kid)) flatten_page_tree(doc, data, len, kid->ref_val, &attrs, &visited);
            }
            pdf_obj_free(&attrs.resources);
        }
    }
    array_free(&visited);
    pdf_obj_free(&root_attrs.resources);
    pdf_obj_free(&catalog);
}

int pdf_document_page_count(const PdfDocument *doc) { return (int)doc->pages.len; }

const PdfPage *pdf_document_page(const PdfDocument *doc, int index) {
    if (index < 0 || index >= (int)doc->pages.len) return NULL;
    return &doc->pages.items[index];
}

double pdf_document_page_width_pt(const PdfDocument *doc, int index) {
    const PdfPage *page = pdf_document_page(doc, index);
    if (!page) return 0;
    double w = page->effective_box[2] - page->effective_box[0];
    double h = page->effective_box[3] - page->effective_box[1];
    return (page->rotate == 90 || page->rotate == 270) ? h : w;
}

double pdf_document_page_height_pt(const PdfDocument *doc, int index) {
    const PdfPage *page = pdf_document_page(doc, index);
    if (!page) return 0;
    double w = page->effective_box[2] - page->effective_box[0];
    double h = page->effective_box[3] - page->effective_box[1];
    return (page->rotate == 90 || page->rotate == 270) ? w : h;
}

int pdf_document_page_index_for_object_num(const PdfDocument *doc, int object_num) {
    for (size_t i = 0; i < doc->pages.len; ++i) {
        if (doc->pages.items[i].object_num == object_num) return (int)i;
    }
    return -1;
}
