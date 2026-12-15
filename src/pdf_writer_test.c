// Coverage for pdf_writer.h/.c: (1) the value serializer round-trips
// every PdfObjType and formats reals/names/strings/dates per spec;
// (2) pdfwrite_build_incremental_update appends a revision that mep's OWN
// xref reader parses -- the rewritten page's /Annots grows, the new
// /Highlight and /Text objects resolve, the highlight's /AP /N is a
// Flate-decodable Form XObject, the trailer's /Prev chains to the original
// startxref, and pdf_annots_page reads the two new annotations back with
// point-space geometry matching what went in.

#include "pdf_writer.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "base/array.h"
#include "base/str.h"
#include "pdf_annots.h"
#include "pdf_document.h"
#include "pdf_filters.h"
#include "pdf_object.h"
#include "pdf_xref.h"

static int g_checks;

static void check(bool condition, const char *expression, int line) {
    g_checks++;
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static const unsigned char *B(const Str *s) { return (const unsigned char *)s->ptr; }
static bool near(double a, double b) { return fabs(a - b) < 1e-4; }

typedef struct DocObj {
    int num;
    const char *body;
} DocObj;

static void xref_line(Str *doc, long long offset, int gen, char kind) {
    str_appendf(doc, "%010lld %05d %c \n", offset, gen, kind);
}

static Str build_doc(const DocObj *objects, size_t count, int root_num, size_t *xref_off_out) {
    Str doc = str_from_cstr("%PDF-1.4\n");
    size_t *offsets = malloc((count ? count : 1) * sizeof(size_t));
    if (!offsets) abort();
    int max_num = 0;
    for (size_t i = 0; i < count; ++i) {
        offsets[i] = doc.len;
        str_appendf(&doc, "%d 0 obj\n%s\nendobj\n", objects[i].num, objects[i].body);
        if (objects[i].num > max_num) max_num = objects[i].num;
    }
    size_t xref_off = doc.len;
    if (xref_off_out) *xref_off_out = xref_off;
    str_appendf(&doc, "xref\n0 %d\n", max_num + 1);
    xref_line(&doc, 0, 65535, 'f');
    for (int n = 1; n <= max_num; ++n) {
        size_t i = 0;
        while (i < count && objects[i].num != n) ++i;
        if (i == count)
            xref_line(&doc, 0, 0, 'f');
        else
            xref_line(&doc, (long long)offsets[i], 0, 'n');
    }
    str_appendf(&doc, "trailer\n<< /Size %d /Root %d 0 R >>\n", max_num + 1, root_num);
    str_appendf(&doc, "startxref\n%zu\n%%%%EOF\n", xref_off);
    free(offsets);
    return doc;
}
#define BUILD_DOC(objs, root, off) build_doc((objs), sizeof(objs) / sizeof((objs)[0]), (root), (off))

// -- serializer unit tests -------------------------------------------

static bool real_is(double x, const char *expected) {
    Str s = STR_INIT;
    pdfwrite_format_real(x, &s);
    bool same = sv_eq_cstr(str_view(&s), expected);
    str_free(&s);
    return same;
}

static void test_format_real(void) {
    CHECK(real_is(0.0, "0"));
    CHECK(real_is(-0.0, "0"));
    CHECK(real_is(1.0, "1"));
    CHECK(real_is(1.5, "1.5"));
    CHECK(real_is(100.25, "100.25"));
    CHECK(real_is(-3.5, "-3.5"));
    // Never exponent notation.
    Str tiny = STR_INIT;
    pdfwrite_format_real(1e-5, &tiny);
    CHECK(sv_find_char(str_view(&tiny), 'e', 0) == SV_NPOS && sv_find_char(str_view(&tiny), 'E', 0) == SV_NPOS);
    str_free(&tiny);
}

static bool name_is(const char *name, const char *expected) {
    Str s = STR_INIT;
    pdfwrite_encode_name(sv_from_cstr(name), &s);
    bool same = sv_eq_cstr(str_view(&s), expected);
    str_free(&s);
    return same;
}

static bool literal_is(const char *bytes, const char *expected) {
    Str s = STR_INIT;
    pdfwrite_encode_literal_string(sv_from_cstr(bytes), &s);
    bool same = sv_eq_cstr(str_view(&s), expected);
    str_free(&s);
    return same;
}

static void test_encoders(void) {
    CHECK(name_is("Normal", "Normal"));
    CHECK(name_is("A B", "A#20B"));
    CHECK(name_is("a/b#c", "a#2Fb#23c"));
    CHECK(literal_is("hi", "(hi)"));
    CHECK(literal_is("a(b)c\\", "(a\\(b\\)c\\\\)"));
    CHECK(literal_is("x\ny", "(x\\ny)"));
    Str date = STR_INIT;
    pdfwrite_date_string(0, &date);  // epoch, UTC
    CHECK(sv_eq_cstr(str_view(&date), "D:19700101000000+00'00'"));
    str_free(&date);
}

// Serialize a value, parse it back, and compare structurally for the
// types the annotation writer emits.
static void test_round_trip_values(void) {
    PdfObj dict = PDF_OBJ_INIT;
    dict.type = PDF_DICT;
    PdfObj arr = PDF_OBJ_INIT;
    arr.type = PDF_ARRAY;
    PdfObj n = PDF_OBJ_INIT;
    n.type = PDF_REAL;
    n.real_val = 12.5;
    pdf_array_push(&arr, &n);
    PdfObj ref = PDF_OBJ_INIT;
    ref.type = PDF_REFERENCE;
    ref.ref_val.num = 7;
    ref.ref_val.gen = 0;
    pdf_array_push(&arr, &ref);
    pdf_obj_move(pdf_dict_put(&dict, SV_LIT("Nums")), &arr);
    PdfObj *name = pdf_dict_put(&dict, SV_LIT("Kind"));
    name->type = PDF_NAME;
    str_set(&name->str_val, SV_LIT("High light"));  // exercises name escaping
    PdfObj *str = pdf_dict_put(&dict, SV_LIT("Contents"));
    str->type = PDF_STRING;
    str_set(&str->str_val, SV_LIT("a (parenthetical) note"));

    Str text = STR_INIT;
    pdfwrite_serialize_value(&dict, &text);
    size_t pos = 0;
    PdfObj parsed = PDF_OBJ_INIT;
    CHECK(pdf_parse_object(B(&text), text.len, &pos, &parsed));
    CHECK(pdf_obj_is_dict(&parsed));
    CHECK(pdf_obj_find(&parsed, "Kind") && sv_eq_cstr(str_view(&pdf_obj_find(&parsed, "Kind")->str_val), "High light"));
    CHECK(pdf_obj_find(&parsed, "Contents") &&
          sv_eq_cstr(str_view(&pdf_obj_find(&parsed, "Contents")->str_val), "a (parenthetical) note"));
    const PdfObj *nums = pdf_obj_find(&parsed, "Nums");
    CHECK(nums && pdf_obj_is_array(nums) && nums->array_val.len == 2);
    CHECK(fabs(pdf_obj_as_double(&nums->array_val.items[0], 0.0) - 12.5) < 1e-9);
    CHECK(pdf_obj_is_reference(&nums->array_val.items[1]) && nums->array_val.items[1].ref_val.num == 7);
    pdf_obj_free(&parsed);
    str_free(&text);
    pdf_obj_free(&dict);
}

// -- incremental-update round trip -----------------------------------

static Str base_page_doc(size_t *xref_off) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 612 792] >>"},
        {3, "<< /Type /Page /Parent 2 0 R >>"},  // no /Annots yet
    };
    return BUILD_DOC(objs, 1, xref_off);
}

static void load(PdfDocument *document, const Str *doc) {
    pdf_document_init(document);
    pdf_document_load(document, B(doc), doc->len);
}

// pdfwrite_build_incremental_update against `document` (loaded from
// `data`): the update into a fresh `*out`, and on failure its message
// into `*err` (left as it was on success).
static void build_update(const Str *data, const PdfDocument *document, const PdfMarkupAnnot *adds, size_t nadds,
                         const PdfMarkupAnnot *edits, size_t nedits, const PdfAnnotDelete *deletes,
                         size_t ndeletes, time_t now, Str *out, Str *err) {
    Str er = STR_INIT;
    str_init(out);
    if (!pdfwrite_build_incremental_update(B(data), data->len, &document->xref, document, adds, nadds, edits, nedits,
                                           deletes, ndeletes, now, out, &er))
        str_set(err, str_view(&er));
    str_free(&er);
}

static void set_rect(PdfMarkupAnnot *a, double x0, double y0, double x1, double y1) {
    a->rect[0] = x0;
    a->rect[1] = y0;
    a->rect[2] = x1;
    a->rect[3] = y1;
}

static void push_quad(PdfMarkupAnnot *a, double x1, double y1, double x2, double y2, double x3, double y3,
                      double x4, double y4) {
    PdfQuad q = {x1, y1, x2, y2, x3, y3, x4, y4};
    array_push(&a->quads, q);
}

static bool sv_is(const Str *s, const char *text) { return sv_eq_cstr(str_view(s), text); }

static void test_incremental_add_annots(void) {
    size_t base_xref_off = 0;
    Str base = base_page_doc(&base_xref_off);
    PdfDocument document;
    load(&document, &base);
    CHECK(pdf_document_page_count(&document) == 1);

    PdfMarkupAnnot adds[2];
    PdfMarkupAnnot *hi = &adds[0];
    pdf_markup_annot_init(hi);
    hi->page = 0;
    hi->kind = PDF_ANNOT_HIGHLIGHT;
    set_rect(hi, 100, 720, 200, 740);
    push_quad(hi, 100, 740, 200, 740, 100, 720, 200, 720);
    hi->color[0] = 1; hi->color[1] = 1; hi->color[2] = 0;
    str_set(&hi->contents, SV_LIT("great point"));
    str_set(&hi->author, SV_LIT("me"));

    PdfMarkupAnnot *note = &adds[1];
    pdf_markup_annot_init(note);
    note->page = 0;
    note->kind = PDF_ANNOT_TEXT;
    set_rect(note, 300, 700, 318, 718);
    str_set(&note->contents, SV_LIT("a marginal note"));
    str_set(&note->icon, SV_LIT("Comment"));

    Str err = STR_INIT;
    Str updated;
    build_update(&base, &document, adds, 2, NULL, 0, NULL, 0, /*now=*/0, &updated, &err);
    CHECK(err.len == 0);
    CHECK(updated.len != 0);
    // Original bytes preserved verbatim (incremental update only appends).
    CHECK(sv_starts_with(str_view(&updated), str_view(&base)));

    // Re-parse the whole updated file with mep's own reader.
    PdfDocument doc2;
    load(&doc2, &updated);
    CHECK(pdf_document_page_count(&doc2) == 1);

    // Trailer: /Size grew, /Prev chains to the base's startxref.
    const PdfObj *tr = &doc2.xref.trailer;
    CHECK(pdf_obj_find(tr, "Size") && pdf_obj_as_int(pdf_obj_find(tr, "Size"), 0) >= 7);
    CHECK(pdf_obj_find(tr, "Prev") && (size_t)pdf_obj_as_int(pdf_obj_find(tr, "Prev"), 0) == base_xref_off);

    // The page's /Annots now has two entries and resolves at its new offset.
    const PdfPage *page = pdf_document_page(&doc2, 0);
    CHECK(page && page->object_num == 3);
    const PdfObj *annots = pdf_obj_find(&page->dict, "Annots");
    CHECK(annots && pdf_obj_is_array(annots) && annots->array_val.len == 2);

    // Read them back through the annots reader with point-space geometry.
    PdfMarkupAnnotList read = {NULL, 0, 0};
    pdf_annots_page(B(&updated), updated.len, &doc2.xref, &doc2, 0, &read);
    CHECK(read.len == 2);
    const PdfMarkupAnnot *rh = &read.items[0];
    CHECK(rh->kind == PDF_ANNOT_HIGHLIGHT);
    CHECK(rh->quads.len == 1);
    CHECK(near(rh->quads.items[0].x1, 100) && near(rh->quads.items[0].y1, 740));
    CHECK(near(rh->quads.items[0].x4, 200) && near(rh->quads.items[0].y4, 720));
    CHECK(near(rh->rect[0], 100) && near(rh->rect[3], 740));
    CHECK(sv_is(&rh->contents, "great point") && sv_is(&rh->author, "me"));
    CHECK(sv_is(&rh->modified, "D:19700101000000+00'00'"));
    const PdfMarkupAnnot *rt = &read.items[1];
    CHECK(rt->kind == PDF_ANNOT_TEXT);
    CHECK(sv_is(&rt->contents, "a marginal note") && sv_is(&rt->icon, "Comment"));

    // The highlight carries a Flate-decodable /AP /N Form XObject.
    PdfObj hobj = PDF_OBJ_INIT;
    pdf_xref_resolve_object(B(&updated), updated.len, &doc2.xref, rh->src_obj, rh->src_gen, &hobj);
    const PdfObj *ap = pdf_obj_find(&hobj, "AP");
    CHECK(ap && pdf_obj_is_dict(ap));
    const PdfObj *apn = pdf_obj_find(ap, "N");
    CHECK(apn && pdf_obj_is_reference(apn));
    PdfObj ap_dict = PDF_OBJ_INIT;
    Str ap_raw = STR_INIT, ap_dec = STR_INIT;
    CHECK(pdf_xref_resolve_stream(B(&updated), updated.len, &doc2.xref, apn->ref_val.num, apn->ref_val.gen, &ap_dict,
                                  &ap_raw));
    CHECK(pdffilter_decode_stream(str_view(&ap_raw), &ap_dict, &ap_dec));
    CHECK(ap_dec.len != 0);
    CHECK(sv_find(str_view(&ap_dec), SV_LIT("re"), 0) != SV_NPOS && sv_find_char(str_view(&ap_dec), 'f', 0) != SV_NPOS);
    const PdfObj *st = pdf_obj_find(&ap_dict, "Subtype");
    CHECK(st && sv_is(&st->str_val, "Form"));

    str_free(&ap_dec);
    str_free(&ap_raw);
    pdf_obj_free(&ap_dict);
    pdf_obj_free(&hobj);
    pdf_markup_annot_list_free(&read);
    pdf_document_free(&doc2);
    str_free(&updated);
    str_free(&err);
    pdf_markup_annot_free(note);
    pdf_markup_annot_free(hi);
    pdf_document_free(&document);
    str_free(&base);
}

// Add two annots, then in a SECOND incremental revision edit the highlight's
// text (re-emitted at its own object number) and delete the note (ref removed
// from /Annots) -- both re-parsed by mep's own reader.
static void test_incremental_edit_delete(void) {
    size_t off = 0;
    Str base = base_page_doc(&off);
    PdfDocument d0;
    load(&d0, &base);

    PdfMarkupAnnot adds[2];
    PdfMarkupAnnot *hi = &adds[0];
    pdf_markup_annot_init(hi);
    hi->page = 0; hi->kind = PDF_ANNOT_HIGHLIGHT;
    set_rect(hi, 100, 720, 200, 740);
    push_quad(hi, 100, 740, 200, 740, 100, 720, 200, 720);
    str_set(&hi->contents, SV_LIT("orig"));
    PdfMarkupAnnot *note = &adds[1];
    pdf_markup_annot_init(note);
    note->page = 0; note->kind = PDF_ANNOT_TEXT;
    set_rect(note, 300, 700, 318, 718);
    str_set(&note->contents, SV_LIT("to be deleted"));

    Str err = STR_INIT;
    Str v1;
    build_update(&base, &d0, adds, 2, NULL, 0, NULL, 0, 0, &v1, &err);
    CHECK(err.len == 0 && v1.len != 0);
    PdfDocument d1;
    load(&d1, &v1);
    PdfMarkupAnnotList a1 = {NULL, 0, 0};
    pdf_annots_page(B(&v1), v1.len, &d1.xref, &d1, 0, &a1);
    CHECK(a1.len == 2);
    // Identify highlight vs note object numbers.
    int h_obj = 0, n_obj = 0;
    PdfMarkupAnnot h_full;
    pdf_markup_annot_init(&h_full);
    for (size_t i = 0; i < a1.len; ++i) {
        const PdfMarkupAnnot *a = &a1.items[i];
        if (a->kind == PDF_ANNOT_HIGHLIGHT) { h_obj = a->src_obj; pdf_markup_annot_copy(&h_full, a); }
        else n_obj = a->src_obj;
    }
    CHECK(h_obj > 0 && n_obj > 0);

    // Edit the highlight's contents (re-emit at its own object number);
    // delete the note.
    PdfMarkupAnnot edit;
    pdf_markup_annot_init(&edit);
    pdf_markup_annot_copy(&edit, &h_full);  // keeps geometry/colour/provenance
    str_set(&edit.contents, SV_LIT("edited note"));
    edit.from_file = true;                  // (already true from the reader)
    PdfAnnotDelete dels[] = {{0, n_obj}};
    Str v2;
    build_update(&v1, &d1, NULL, 0, &edit, 1, dels, 1, 0, &v2, &err);
    CHECK(err.len == 0 && v2.len != 0);
    CHECK(sv_starts_with(str_view(&v2), str_view(&v1)));  // v1 preserved verbatim

    PdfDocument d2;
    load(&d2, &v2);
    const PdfPage *p = pdf_document_page(&d2, 0);
    const PdfObj *annots = pdf_obj_find(&p->dict, "Annots");
    CHECK(annots && pdf_obj_is_array(annots) && annots->array_val.len == 1);  // note ref removed
    PdfMarkupAnnotList a2 = {NULL, 0, 0};
    pdf_annots_page(B(&v2), v2.len, &d2.xref, &d2, 0, &a2);
    CHECK(a2.len == 1);
    CHECK(a2.items[0].kind == PDF_ANNOT_HIGHLIGHT);
    CHECK(a2.items[0].src_obj == h_obj);                  // edited in place (same object number)
    CHECK(sv_is(&a2.items[0].contents, "edited note"));   // new text
    CHECK(near(a2.items[0].quads.items[0].x1, 100));      // geometry preserved

    pdf_markup_annot_list_free(&a2);
    pdf_document_free(&d2);
    str_free(&v2);
    pdf_markup_annot_free(&edit);
    pdf_markup_annot_free(&h_full);
    pdf_markup_annot_list_free(&a1);
    pdf_document_free(&d1);
    str_free(&v1);
    str_free(&err);
    pdf_markup_annot_free(note);
    pdf_markup_annot_free(hi);
    pdf_document_free(&d0);
    str_free(&base);
}

static void test_encrypted_refused(void) {
    // A minimal doc whose trailer declares /Encrypt -> pdf_xref_is_encrypted().
    size_t off = 0;
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 612 792] >>"},
        {3, "<< /Type /Page /Parent 2 0 R >>"},
        {4, "<< /Filter /Standard /V 1 /R 2 /O <00> /U <00> /P -4 >>"},
    };
    Str base = BUILD_DOC(objs, 1, &off);
    // Inject /Encrypt into the trailer (build_doc doesn't add one).
    StrView needle = SV_LIT("/Root 1 0 R");
    size_t p = sv_find(str_view(&base), needle, 0);
    str_erase(&base, p, needle.len);
    str_insert(&base, p, SV_LIT("/Root 1 0 R /Encrypt 4 0 R /ID [<00><00>]"));
    PdfDocument document;
    load(&document, &base);

    PdfMarkupAnnot note;
    pdf_markup_annot_init(&note);
    note.page = 0;
    note.kind = PDF_ANNOT_TEXT;
    str_set(&note.contents, SV_LIT("x"));
    Str err = STR_INIT;
    Str updated;
    build_update(&base, &document, &note, 1, NULL, 0, NULL, 0, 0, &updated, &err);
    CHECK(updated.len == 0);
    CHECK(err.len != 0);

    str_free(&updated);
    str_free(&err);
    pdf_markup_annot_free(&note);
    pdf_document_free(&document);
    str_free(&base);
}

int main(void) {
    test_format_real();
    test_encoders();
    test_round_trip_values();
    test_incremental_add_annots();
    test_incremental_edit_delete();
    test_encrypted_refused();
    printf("pdf_writer_test: all checks passed\n");
    return 0;
}
