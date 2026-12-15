// PDFIUM_REMOVAL_PLAN.md Phase 3 coverage for pdf_xref.h/.c (+
// pdf_filters.h/.c's FlateDecode/Predictor, landed early to support
// this phase -- see pdf_filters.h's own doc comment). Builds small,
// real-shaped PDF byte buffers by hand (computing object offsets from
// actual string positions rather than hardcoded byte counts, so the
// fixtures stay correct if edited) covering: a classic xref table +
// trailer, a PDF-1.5-style xref stream with objects compressed into an
// ObjStm (mirroring what Phase 1's tectonic_test.pdf fixture actually
// does for its /Root), PNG and TIFF predictor reversal, an incremental
// update's /Prev chain merge, cyclic-/Prev-chain protection, and
// brute-force recovery from a corrupted/missing xref section.
//
// Doesn't read test/pdf_fixtures/ at runtime (gitignored, per Phase 1 --
// a test reading from it wouldn't run in a fresh checkout/CI); accepts
// optional argv fixture paths for an opt-in real-file spot check
// instead (same "opt-in file dump" convention as image_procgen_test).

#include "pdf_xref.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/str.h"
#include "deflate.h"
#include "pdf_filters.h"
#include "pdf_object.h"

static int g_checks;

static void check(bool condition, const char *expression, int line) {
    g_checks++;
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static const unsigned char *B(const Str *s) { return (const unsigned char *)s->ptr; }

static void xref_line(Str *doc, long long offset, int gen, char kind) {
    str_appendf(doc, "%010lld %05d %c \n", offset, gen, kind);
}

// zlib-compresses `data` into a fresh Str.
static Str deflate_str(const Str *data) {
    Str out = STR_INIT;
    deflate_zlib(B(data), data->len, &out);
    return out;
}

static bool text_is(const PdfObj *o, const char *expected) {
    return sv_eq_cstr(pdf_obj_as_sv(o, SV_LIT("")), expected);
}

static void test_classic_xref_table_end_to_end(void) {
    Str doc = str_from_cstr("%PDF-1.4\n");
    size_t off1 = doc.len;
    str_append_cstr(&doc, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
    size_t off2 = doc.len;
    str_append_cstr(&doc, "2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n");
    size_t off3 = doc.len;
    str_append_cstr(&doc, "3 0 obj\n<< /Type /Page /Parent 2 0 R >>\nendobj\n");
    size_t xref_off = doc.len;
    str_append_cstr(&doc, "xref\n0 4\n");
    xref_line(&doc, 0, 65535, 'f');
    xref_line(&doc, (long long)off1, 0, 'n');
    xref_line(&doc, (long long)off2, 0, 'n');
    xref_line(&doc, (long long)off3, 0, 'n');
    str_append_cstr(&doc, "trailer\n<< /Size 4 /Root 1 0 R >>\n");
    str_appendf(&doc, "startxref\n%zu\n%%%%EOF\n", xref_off);

    PdfXref table;
    pdf_xref_init(&table);
    pdf_xref_load(&table, B(&doc), doc.len);
    CHECK(pdf_xref_count(&table) == 4);  // objects 0 (free) through 3
    CHECK(pdf_xref_find(&table, 0) != NULL && pdf_xref_find(&table, 0)->kind == PDF_XREF_FREE);

    const PdfObj *root_ref = pdf_obj_find(&table.trailer, "Root");
    CHECK(root_ref && pdf_obj_is_reference(root_ref) && root_ref->ref_val.num == 1);

    PdfObj catalog = PDF_OBJ_INIT;
    pdf_xref_resolve_object(B(&doc), doc.len, &table, 1, 0, &catalog);
    CHECK(pdf_obj_is_dict(&catalog));
    CHECK(text_is(pdf_obj_find(&catalog, "Type"), "Catalog"));
    const PdfObj *pages_ref = pdf_obj_find(&catalog, "Pages");
    CHECK(pages_ref && pages_ref->ref_val.num == 2);

    PdfObj pages = PDF_OBJ_INIT;
    pdf_xref_resolve_object(B(&doc), doc.len, &table, pages_ref->ref_val.num, 0, &pages);
    CHECK(pdf_obj_is_dict(&pages));
    CHECK(pdf_obj_as_int(pdf_obj_find(&pages, "Count"), 0) == 1);

    pdf_obj_free(&pages);
    pdf_obj_free(&catalog);
    pdf_xref_free(&table);
    str_free(&doc);
}

static void test_xref_stream_with_compressed_objects(void) {
    // ObjStm body: header "objnum offset" pairs, then the concatenated
    // object *values* (no "N G obj"/"endobj" wrapper -- object 7/8 live
    // entirely inside this compressed stream, addressed by index).
    const char *obj7_val = "<< /Type /Catalog /Pages 8 0 R >>";
    const char *obj8_val = "<< /Type /Pages /Kids [9 0 R] /Count 1 >>";
    Str objstm_header = str_printf("7 0 8 %zu", strlen(obj7_val) + 1);  // "+1" for the separating space
    Str objstm_body = str_printf("%s %s %s", objstm_header.ptr, obj7_val, obj8_val);
    long long first = (long long)objstm_header.len + 1;
    Str objstm_compressed = deflate_str(&objstm_body);

    Str doc = str_from_cstr("%PDF-1.5\n");
    size_t off_objstm = doc.len;
    str_appendf(&doc, "6 0 obj\n<< /Type /ObjStm /N 2 /First %lld /Filter /FlateDecode /Length %zu >>\nstream\n", first,
                objstm_compressed.len);
    str_append(&doc, str_view(&objstm_compressed));
    str_append_cstr(&doc, "\nendstream\nendobj\n");
    size_t off_page = doc.len;
    str_append_cstr(&doc, "9 0 obj\n<< /Type /Page /Parent 8 0 R >>\nendobj\n");
    size_t off_xref = doc.len;

    // xref stream: object 0 free, 6 in-use (ObjStm), 7/8 compressed (in
    // ObjStm 6, indices 0/1), 9 in-use (page), 10 in-use (the xref
    // stream object itself). W = [1,2,2] (small enough offsets/indices).
    typedef struct Rec {
        int type, f2, f3;
    } Rec;
    const Rec recs[] = {
        {0, 0, 65535},
        {1, (int)off_objstm, 0},
        {2, 6, 0},
        {2, 6, 1},
        {1, (int)off_page, 0},
        {1, (int)off_xref, 0},
    };
    Str xref_body = STR_INIT;
    for (size_t i = 0; i < sizeof recs / sizeof recs[0]; ++i) {
        const Rec *r = &recs[i];
        str_push(&xref_body, (char)r->type);
        str_push(&xref_body, (char)((r->f2 >> 8) & 0xFF));
        str_push(&xref_body, (char)(r->f2 & 0xFF));
        str_push(&xref_body, (char)((r->f3 >> 8) & 0xFF));
        str_push(&xref_body, (char)(r->f3 & 0xFF));
    }
    Str xref_compressed = deflate_str(&xref_body);
    // /Index [0 1 6 5]: object 0 alone (the free-list head), then
    // objects 6-10 -- the 6 records above are NOT a contiguous 0..10
    // range, so the default (absent /Index -> [0 Size]) would misalign
    // every record against the wrong object number.
    str_appendf(&doc,
                "10 0 obj\n<< /Type /XRef /Size 11 /Index [0 1 6 5] /W [1 2 2] /Root 7 0 R /Filter /FlateDecode "
                "/Length %zu >>\nstream\n",
                xref_compressed.len);
    str_append(&doc, str_view(&xref_compressed));
    str_append_cstr(&doc, "\nendstream\nendobj\n");
    str_appendf(&doc, "startxref\n%zu\n%%%%EOF\n", off_xref);

    PdfXref table;
    pdf_xref_init(&table);
    pdf_xref_load(&table, B(&doc), doc.len);
    CHECK(pdf_xref_find(&table, 7)->kind == PDF_XREF_COMPRESSED);
    CHECK(pdf_xref_find(&table, 6)->kind == PDF_XREF_IN_USE);

    PdfObj catalog = PDF_OBJ_INIT;
    pdf_xref_resolve_object(B(&doc), doc.len, &table, 7, 0, &catalog);
    CHECK(pdf_obj_is_dict(&catalog));
    CHECK(text_is(pdf_obj_find(&catalog, "Type"), "Catalog"));

    PdfObj pages = PDF_OBJ_INIT;
    pdf_xref_resolve_object(B(&doc), doc.len, &table, 8, 0, &pages);
    CHECK(pdf_obj_is_dict(&pages));
    CHECK(pdf_obj_as_int(pdf_obj_find(&pages, "Count"), 0) == 1);

    PdfObj page = PDF_OBJ_INIT;
    pdf_xref_resolve_object(B(&doc), doc.len, &table, 9, 0, &page);
    CHECK(pdf_obj_is_dict(&page));
    CHECK(text_is(pdf_obj_find(&page, "Type"), "Page"));

    pdf_obj_free(&page);
    pdf_obj_free(&pages);
    pdf_obj_free(&catalog);
    pdf_xref_free(&table);
    str_free(&xref_compressed);
    str_free(&xref_body);
    str_free(&doc);
    str_free(&objstm_compressed);
    str_free(&objstm_body);
    str_free(&objstm_header);
}

static void put_int(PdfObj *dict, const char *key, long long v) {
    PdfObj *o = pdf_dict_put(dict, sv_from_cstr(key));
    pdf_obj_free(o);
    o->type = PDF_INT;
    o->int_val = v;
}

static void test_png_predictor(void) {
    // 2 rows, columns=3, colors=1, bpc=8: row0 filter=None [10,20,30],
    // row1 filter=Up [5,5,5] (transmitted) -> actual [15,25,35] (+prior).
    Str filtered = STR_INIT;
    str_push(&filtered, (char)0);
    str_push(&filtered, (char)10);
    str_push(&filtered, (char)20);
    str_push(&filtered, (char)30);
    str_push(&filtered, (char)2);
    str_push(&filtered, (char)5);
    str_push(&filtered, (char)5);
    str_push(&filtered, (char)5);
    Str compressed = deflate_str(&filtered);

    PdfObj parms = PDF_OBJ_INIT;
    parms.type = PDF_DICT;
    put_int(&parms, "Columns", 3);
    put_int(&parms, "Colors", 1);
    put_int(&parms, "BitsPerComponent", 8);
    put_int(&parms, "Predictor", 12);

    Str out = STR_INIT;
    CHECK(pdffilter_flate_decode(str_view(&compressed), &parms, &out));
    CHECK(out.len == 6);
    unsigned char expected[6] = {10, 20, 30, 15, 25, 35};
    for (int i = 0; i < 6; ++i) CHECK((unsigned char)out.ptr[(size_t)i] == expected[i]);
    str_free(&out);
    pdf_obj_free(&parms);
    str_free(&compressed);
    str_free(&filtered);
}

static void test_tiff_predictor(void) {
    // columns=3, colors=1, bpc=8, one row of deltas [10,5,5] -> cumulative [10,15,20].
    Str filtered = STR_INIT;
    str_push(&filtered, (char)10);
    str_push(&filtered, (char)5);
    str_push(&filtered, (char)5);
    Str compressed = deflate_str(&filtered);

    PdfObj parms = PDF_OBJ_INIT;
    parms.type = PDF_DICT;
    put_int(&parms, "Columns", 3);
    put_int(&parms, "Predictor", 2);

    Str out = STR_INIT;
    CHECK(pdffilter_flate_decode(str_view(&compressed), &parms, &out));
    CHECK(out.len == 3);
    unsigned char expected[3] = {10, 15, 20};
    for (int i = 0; i < 3; ++i) CHECK((unsigned char)out.ptr[(size_t)i] == expected[i]);
    str_free(&out);
    pdf_obj_free(&parms);
    str_free(&compressed);
    str_free(&filtered);
}

static void test_no_predictor(void) {
    Str data = str_from_cstr("just plain flate data, no predictor");
    Str compressed = deflate_str(&data);
    Str out = STR_INIT;
    CHECK(pdffilter_flate_decode(str_view(&compressed), NULL, &out));
    CHECK(sv_eq(str_view(&out), str_view(&data)));
    str_free(&out);
    str_free(&compressed);
    str_free(&data);
}

static void test_incremental_update_prev_chain(void) {
    // Base revision: objects 1-2.
    Str doc = str_from_cstr("%PDF-1.4\n");
    size_t off1 = doc.len;
    str_append_cstr(&doc, "1 0 obj\n(base one)\nendobj\n");
    size_t off2_v1 = doc.len;
    str_append_cstr(&doc, "2 0 obj\n(base two)\nendobj\n");
    size_t xref1_off = doc.len;
    str_append_cstr(&doc, "xref\n0 3\n");
    xref_line(&doc, 0, 65535, 'f');
    xref_line(&doc, (long long)off1, 0, 'n');
    xref_line(&doc, (long long)off2_v1, 0, 'n');
    str_append_cstr(&doc, "trailer\n<< /Size 3 /Root 1 0 R >>\n");
    str_appendf(&doc, "startxref\n%zu\n%%%%EOF\n", xref1_off);

    // Incremental update: redefines object 2 only.
    size_t off2_v2 = doc.len;
    str_append_cstr(&doc, "2 0 obj\n(updated two)\nendobj\n");
    size_t xref2_off = doc.len;
    str_append_cstr(&doc, "xref\n2 1\n");
    xref_line(&doc, (long long)off2_v2, 0, 'n');
    str_appendf(&doc, "trailer\n<< /Size 3 /Root 1 0 R /Prev %zu >>\n", xref1_off);
    str_appendf(&doc, "startxref\n%zu\n%%%%EOF\n", xref2_off);

    PdfXref table;
    pdf_xref_init(&table);
    pdf_xref_load(&table, B(&doc), doc.len);
    PdfObj obj1 = PDF_OBJ_INIT, obj2 = PDF_OBJ_INIT;
    pdf_xref_resolve_object(B(&doc), doc.len, &table, 1, 0, &obj1);
    pdf_xref_resolve_object(B(&doc), doc.len, &table, 2, 0, &obj2);
    CHECK(sv_eq_cstr(str_view(&obj1.str_val), "base one"));     // only in the older section: still reachable via /Prev
    CHECK(sv_eq_cstr(str_view(&obj2.str_val), "updated two"));  // newer section's entry wins over the older one
    pdf_obj_free(&obj2);
    pdf_obj_free(&obj1);
    pdf_xref_free(&table);
    str_free(&doc);
}

static void test_cyclic_prev_chain_does_not_hang(void) {
    // Two xref sections whose trailers point /Prev at each other --
    // secA (first in the file) /Prev's forward to secB's offset, and
    // secB /Prev's back to secA's -- pdf_xref_load must terminate (this test
    // process exiting at all is itself the check) rather than looping
    // forever walking the cycle.
    Str doc = str_from_cstr("%PDF-1.4\n");
    str_append_cstr(&doc, "1 0 obj\n(x)\nendobj\n");
    size_t secA_off = doc.len;
    // secB's offset depends on secA's exact size, which itself depends
    // on the /Prev value's digit count -- pin that field to a fixed
    // 10-digit width (like xref_line's own offset field) so the
    // placeholder used to compute secB_off is exactly the same length
    // as the real formatted value substituted in afterward.
    Str secA_header = str_from_cstr("xref\n0 1\n");
    xref_line(&secA_header, 0, 65535, 'f');
    str_append_cstr(&secA_header, "trailer\n<< /Size 1 /Root 1 0 R /Prev ");
    const char *secA_footer = " >>\n";
    size_t secA_size = secA_header.len + 10 + strlen(secA_footer);
    size_t secB_off = secA_off + secA_size;

    Str secA = str_printf("%s%010lld%s", secA_header.ptr, (long long)secB_off, secA_footer);
    Str secB = str_printf("%s%010lld%s", secA_header.ptr, (long long)secA_off, secA_footer);
    CHECK(secA.len == secA_size);
    str_append(&doc, str_view(&secA));
    str_append(&doc, str_view(&secB));
    str_appendf(&doc, "startxref\n%zu\n%%%%EOF\n", secA_off);

    PdfXref table;
    pdf_xref_init(&table);
    pdf_xref_load(&table, B(&doc), doc.len);  // must return, not hang
    CHECK(pdf_obj_find(&table.trailer, "Root") != NULL);
    pdf_xref_free(&table);
    str_free(&secB);
    str_free(&secA);
    str_free(&secA_header);
    str_free(&doc);
}

static void test_recovery_from_missing_xref(void) {
    Str doc = str_from_cstr("%PDF-1.4\n");
    str_append_cstr(&doc, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
    str_append_cstr(&doc, "2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n");
    str_append_cstr(&doc, "3 0 obj\n<< /Type /Page /Parent 2 0 R >>\nendobj\n");
    // No xref/trailer/startxref at all -- simulates a truncated/corrupt file.

    PdfXref table;
    pdf_xref_init(&table);
    pdf_xref_load(&table, B(&doc), doc.len);
    CHECK(pdf_xref_count(&table) == 3);
    const PdfObj *root_ref = pdf_obj_find(&table.trailer, "Root");
    CHECK(root_ref && pdf_obj_is_reference(root_ref) && root_ref->ref_val.num == 1);

    PdfObj catalog = PDF_OBJ_INIT;
    pdf_xref_resolve_object(B(&doc), doc.len, &table, 1, 0, &catalog);
    CHECK(pdf_obj_is_dict(&catalog) && text_is(pdf_obj_find(&catalog, "Type"), "Catalog"));
    pdf_obj_free(&catalog);
    pdf_xref_free(&table);
    str_free(&doc);
}

static void test_recovery_prefers_latest_duplicate_object(void) {
    // Simulates a corrupted-xref file that still contains 2 definitions
    // of object 1 (e.g. from an interrupted incremental save) -- the
    // later one in file order must win.
    Str doc = str_from_cstr("%PDF-1.4\n");
    str_append_cstr(&doc, "1 0 obj\n(old version)\nendobj\n");
    str_append_cstr(&doc, "1 0 obj\n(new version)\nendobj\n");

    PdfXref table;
    pdf_xref_init(&table);
    pdf_xref_recover_by_scanning(&table, B(&doc), doc.len);
    PdfObj obj1 = PDF_OBJ_INIT;
    pdf_xref_resolve_object(B(&doc), doc.len, &table, 1, 0, &obj1);
    CHECK(sv_eq_cstr(str_view(&obj1.str_val), "new version"));
    pdf_obj_free(&obj1);
    pdf_xref_free(&table);
    str_free(&doc);
}

// Opt-in: pass a real fixture path (e.g.
// test/pdf_fixtures/tectonic_test.pdf) to spot-check this module against
// a real xdvipdfmx-produced file -- Root/Pages/first-page resolve, and
// the xref's own declared /Size roughly matches the highest object
// number actually seen.
static void check_real_fixture(const char *path) {
    FILE *in = fopen(path, "rb");
    CHECK(in != NULL);
    Str data = STR_INIT;
    char buf[16384];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) str_append_n(&data, buf, n);
    fclose(in);

    PdfXref table;
    pdf_xref_init(&table);
    pdf_xref_load(&table, B(&data), data.len);
    const PdfObj *size = pdf_obj_find(&table.trailer, "Size");
    printf("  %s: %zu xref entries, Size=%lld\n", path, pdf_xref_count(&table), size ? pdf_obj_as_int(size, 0) : -1);
    const PdfObj *root_ref = pdf_obj_find(&table.trailer, "Root");
    CHECK(root_ref != NULL);
    PdfObj catalog = PDF_OBJ_INIT;
    pdf_xref_resolve_object(B(&data), data.len, &table, root_ref->ref_val.num, 0, &catalog);
    CHECK(pdf_obj_is_dict(&catalog));
    CHECK(text_is(pdf_obj_find(&catalog, "Type"), "Catalog"));
    const PdfObj *pages_ref = pdf_obj_find(&catalog, "Pages");
    CHECK(pages_ref != NULL);
    PdfObj pages = PDF_OBJ_INIT;
    pdf_xref_resolve_object(B(&data), data.len, &table, pages_ref->ref_val.num, 0, &pages);
    CHECK(pdf_obj_is_dict(&pages));
    CHECK(text_is(pdf_obj_find(&pages, "Type"), "Pages"));
    const PdfObj *count = pdf_obj_find(&pages, "Count");
    printf("  Root -> Pages: /Count = %lld\n", count ? pdf_obj_as_int(count, 0) : -1);
    pdf_obj_free(&pages);
    pdf_obj_free(&catalog);
    pdf_xref_free(&table);
    str_free(&data);
}

int main(int argc, char **argv) {
    test_classic_xref_table_end_to_end();
    test_xref_stream_with_compressed_objects();
    test_png_predictor();
    test_tiff_predictor();
    test_no_predictor();
    test_incremental_update_prev_chain();
    test_cyclic_prev_chain_does_not_hang();
    test_recovery_from_missing_xref();
    test_recovery_prefers_latest_duplicate_object();
    printf("pdf_xref_test: all checks passed\n");

    for (int i = 1; i < argc; ++i) check_real_fixture(argv[i]);
    return 0;
}
