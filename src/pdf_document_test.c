// PDFIUM_REMOVAL_PLAN.md Phase 5 coverage for pdf_document.h/.c's
// page-tree flattening: inheritance of /Resources/MediaBox/Rotate down
// a /Pages tree, /Rotate-based width/height swapping, cycle protection,
// and tolerance of a malformed/missing /Root or /Pages. Builds small
// synthetic documents by hand (same "compute offsets from actual string
// positions" approach as pdf_xref_test.c) rather than reading
// test/pdf_fixtures/ at runtime (gitignored, per Phase 1).
//
// Also accepts optional fixture paths (argv) for a real-file spot check
// -- same opt-in convention as pdf_xref_test.c -- to confirm
// page count/width/height match `pdfinfo`'s independently
// reported values for Phase 1's 3 real fixtures.

#include "pdf_document.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/str.h"

static int g_checks;

static void check(bool condition, const char *expression, int line) {
    g_checks++;
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static const unsigned char *B(const Str *s) { return (const unsigned char *)s->ptr; }

typedef struct DocObj {
    int num;
    const char *body;
} DocObj;

static void xref_line(Str *doc, long long offset, int gen, char kind) {
    str_appendf(doc, "%010lld %05d %c \n", offset, gen, kind);
}

// Builds a minimal classic-xref PDF with a hand-specified body (the
// object definitions between the header and the xref table) and
// computes the xref table itself from the actual byte offsets of every
// "N 0 obj" occurrence found in that body -- avoids hardcoding offsets
// while staying a plain, easy-to-read classic table (matching
// pdf_xref_test.c's own approach).
static Str build_doc(const DocObj *objects, size_t count, int root_num) {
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
#define BUILD_DOC(objs, root) build_doc((objs), sizeof(objs) / sizeof((objs)[0]), (root))

// A freshly loaded document over `doc` (release with pdf_document_free).
static void load(PdfDocument *document, const Str *doc) {
    pdf_document_init(document);
    pdf_document_load(document, B(doc), doc->len);
}

static bool size_is(const PdfDocument *d, int index, double w, double h) {
    return pdf_document_page_width_pt(d, index) == w && pdf_document_page_height_pt(d, index) == h;
}

static void test_basic_page_count_and_size(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 /MediaBox [0 0 612 792] >>"},
        {3, "<< /Type /Page /Parent 2 0 R >>"},                         // inherits MediaBox
        {4, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 400] >>"},  // overrides it
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfDocument document;
    load(&document, &doc);
    CHECK(pdf_document_page_count(&document) == 2);
    CHECK(size_is(&document, 0, 612, 792));
    CHECK(size_is(&document, 1, 200, 400));
    CHECK(size_is(&document, 2, 0, 0));  // out of range: tolerant zero
    pdf_document_free(&document);
    str_free(&doc);
}

static void test_nested_inheritance_and_rotate(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R 6 0 R] /MediaBox [0 0 100 200] >>"},
        {3, "<< /Type /Pages /Kids [4 0 R 5 0 R] /Rotate 90 >>"},  // sub-tree: inherits MediaBox, adds Rotate
        {4, "<< /Type /Page /Parent 3 0 R >>"},                   // inherits both MediaBox (100x200) and Rotate 90
        {5, "<< /Type /Page /Parent 3 0 R /Rotate 0 >>"},         // overrides Rotate back to 0
        {6, "<< /Type /Page /Parent 2 0 R >>"},                   // sibling subtree: no Rotate at all
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfDocument document;
    load(&document, &doc);
    CHECK(pdf_document_page_count(&document) == 3);
    // Page 4 (object 4): Rotate 90 -> width/height swapped relative to the 100x200 MediaBox.
    CHECK(size_is(&document, 0, 200, 100));
    // Page 5 (object 5): Rotate overridden back to 0 -> not swapped.
    CHECK(size_is(&document, 1, 100, 200));
    // Page 6 (object 6): never inherited Rotate 90 (different branch) -> not swapped.
    CHECK(size_is(&document, 2, 100, 200));
    pdf_document_free(&document);
    str_free(&doc);
}

static void test_crop_box_clips_media_box(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R 4 0 R 5 0 R] /MediaBox [0 0 600 800] >>"},
        {3, "<< /Type /Page /Parent 2 0 R >>"},                             // no CropBox: effective = MediaBox
        {4, "<< /Type /Page /Parent 2 0 R /CropBox [50 50 250 350] >>"},      // smaller than MediaBox
        {5, "<< /Type /Page /Parent 2 0 R /CropBox [-100 -100 900 900] >>"},  // exceeds MediaBox: clamped
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfDocument document;
    load(&document, &doc);
    CHECK(pdf_document_page_count(&document) == 3);
    CHECK(size_is(&document, 0, 600, 800));  // no CropBox at all
    CHECK(size_is(&document, 1, 200, 300));  // 250-50, 350-50
    CHECK(size_is(&document, 2, 600, 800));  // clamped back to MediaBox
    pdf_document_free(&document);
    str_free(&doc);
}

static void test_crop_box_inherited_then_overridden(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 600 800] /CropBox [0 0 300 400] >>"},
        {3, "<< /Type /Pages /Kids [4 0 R 5 0 R] >>"},                  // no own CropBox: inherits [0 0 300 400]
        {4, "<< /Type /Page /Parent 3 0 R >>"},                         // inherits inherited CropBox
        {5, "<< /Type /Page /Parent 3 0 R /CropBox [0 0 100 150] >>"},  // overrides it
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfDocument document;
    load(&document, &doc);
    CHECK(pdf_document_page_count(&document) == 2);
    CHECK(size_is(&document, 0, 300, 400));
    CHECK(size_is(&document, 1, 100, 150));
    pdf_document_free(&document);
    str_free(&doc);
}

static void test_resources_inheritance(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R 4 0 R] /Resources << /Font << /F1 5 0 R >> >> >>"},
        {3, "<< /Type /Page /Parent 2 0 R >>"},                                         // inherits Resources
        {4, "<< /Type /Page /Parent 2 0 R /Resources << /Font << /F2 6 0 R >> >> >>"},  // own Resources
        {5, "<< /Type /Font /BaseFont /Helvetica >>"},
        {6, "<< /Type /Font /BaseFont /Times-Roman >>"},
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfDocument document;
    load(&document, &doc);
    CHECK(pdf_document_page_count(&document) == 2);
    const PdfPage *page0 = pdf_document_page(&document, 0);
    const PdfPage *page1 = pdf_document_page(&document, 1);
    CHECK(pdf_obj_is_dict(&page0->resources));
    const PdfObj *fonts0 = pdf_obj_find(&page0->resources, "Font");
    CHECK(fonts0 && pdf_obj_find(fonts0, "F1") != NULL);
    const PdfObj *fonts1 = pdf_obj_find(&page1->resources, "Font");
    CHECK(fonts1 && pdf_obj_find(fonts1, "F2") != NULL && pdf_obj_find(fonts1, "F1") == NULL);
    pdf_document_free(&document);
    str_free(&doc);
}

static void test_resources_as_indirect_reference(void) {
    // Real-world PDFs overwhelmingly put /Resources behind its own
    // indirect reference rather than embedding it inline (confirmed via
    // a real fixture during Phase 8 verification: xdvipdfmx's own
    // jpeg_test.pdf does exactly this) -- catches a real bug found
    // there: FlattenPageTree originally stored the raw (unresolved)
    // Reference object in the page's resources instead of dereferencing it,
    // so `pdf_obj_is_dict(&resources)` silently came back false for every real
    // PDF shaped this way, breaking every Resources-dependent operator
    // (color space lookups, XObject Do) without any error.
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R] >>"},
        {3, "<< /Type /Page /Parent 2 0 R /Resources 4 0 R >>"},
        {4, "<< /Font << /F1 5 0 R >> >>"},
        {5, "<< /Type /Font /BaseFont /Helvetica >>"},
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfDocument document;
    load(&document, &doc);
    const PdfPage *page = pdf_document_page(&document, 0);
    CHECK(pdf_obj_is_dict(&page->resources));
    const PdfObj *fonts = pdf_obj_find(&page->resources, "Font");
    CHECK(fonts && pdf_obj_find(fonts, "F1") != NULL);
    pdf_document_free(&document);
    str_free(&doc);
}

static void test_rotate_normalization(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R 4 0 R 5 0 R] /MediaBox [0 0 100 200] >>"},
        {3, "<< /Type /Page /Parent 2 0 R /Rotate 450 >>"},  // 450 mod 360 = 90
        {4, "<< /Type /Page /Parent 2 0 R /Rotate -90 >>"},  // -90 -> 270
        {5, "<< /Type /Page /Parent 2 0 R /Rotate 180 >>"},
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfDocument document;
    load(&document, &doc);
    CHECK(size_is(&document, 0, 200, 100));  // 450 -> 90: swapped
    CHECK(size_is(&document, 1, 200, 100));  // -90 -> 270: swapped
    CHECK(size_is(&document, 2, 100, 200));  // 180: not swapped
    pdf_document_free(&document);
    str_free(&doc);
}

static void test_cyclic_kids_does_not_hang(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R] >>"},
        {3, "<< /Type /Pages /Kids [2 0 R] >>"},  // cycle: 3's child is 2, an ancestor
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfDocument document;
    load(&document, &doc);                          // must return, not hang
    CHECK(pdf_document_page_count(&document) == 0);  // the cycle never reaches a real leaf /Page
    pdf_document_free(&document);
    str_free(&doc);
}

static void test_missing_or_malformed_root(void) {
    {
        // No /Root at all in the trailer.
        Str doc = str_from_cstr("%PDF-1.4\n1 0 obj\n<< /Foo /Bar >>\nendobj\n");
        str_append_cstr(&doc, "xref\n0 2\n");
        xref_line(&doc, 0, 65535, 'f');
        xref_line(&doc, 9, 0, 'n');
        str_appendf(&doc, "trailer\n<< /Size 2 >>\nstartxref\n%zu\n%%%%EOF\n",
                    sv_find(str_view(&doc), SV_LIT("xref\n0 2"), 0));
        PdfDocument document;
        load(&document, &doc);
        CHECK(pdf_document_page_count(&document) == 0);
        pdf_document_free(&document);
        str_free(&doc);
    }
    {
        // /Root present but the Catalog has no /Pages entry.
        static const DocObj objs[] = {{1, "<< /Type /Catalog >>"}};
        Str doc = BUILD_DOC(objs, 1);
        PdfDocument document;
        load(&document, &doc);
        CHECK(pdf_document_page_count(&document) == 0);
        pdf_document_free(&document);
        str_free(&doc);
    }
    {
        // A /Kids entry that resolves to something that isn't a dict at
        // all (e.g. a stray integer) -- skipped, not a crash.
        static const DocObj objs[] = {
            {1, "<< /Type /Catalog /Pages 2 0 R >>"},
            {2, "<< /Type /Pages /Kids [3 0 R 4 0 R] >>"},
            {3, "42"},  // malformed: not a dict
            {4, "<< /Type /Page /Parent 2 0 R >>"},
        };
        Str doc = BUILD_DOC(objs, 1);
        PdfDocument document;
        load(&document, &doc);
        CHECK(pdf_document_page_count(&document) == 1);
        pdf_document_free(&document);
        str_free(&doc);
    }
}

// Opt-in real-fixture spot check (pass e.g.
// test/pdf_fixtures/tectonic_test.pdf as argv) -- confirms page count/
// width/height match `pdfinfo`'s independently reported
// values for a real xdvipdfmx/LibreOffice-produced file.
static void check_real_fixture(const char *path) {
    FILE *in = fopen(path, "rb");
    CHECK(in != NULL);
    Str data = STR_INIT;
    char buf[16384];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) str_append_n(&data, buf, n);
    fclose(in);

    PdfDocument document;
    load(&document, &data);
    printf("  %s: %d pages, page 0 = %.3f x %.3f pt\n", path, pdf_document_page_count(&document),
           pdf_document_page_width_pt(&document, 0), pdf_document_page_height_pt(&document, 0));
    pdf_document_free(&document);
    str_free(&data);
}

int main(int argc, char **argv) {
    test_basic_page_count_and_size();
    test_nested_inheritance_and_rotate();
    test_crop_box_clips_media_box();
    test_crop_box_inherited_then_overridden();
    test_resources_inheritance();
    test_resources_as_indirect_reference();
    test_rotate_normalization();
    test_cyclic_kids_does_not_hang();
    test_missing_or_malformed_root();
    printf("pdf_document_test: all checks passed\n");

    for (int i = 1; i < argc; ++i) check_real_fixture(argv[i]);
    return 0;
}
