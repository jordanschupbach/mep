// Coverage for pdf_links.h/.c's PDF Link annotation (spec 12.5.6.5)
// reader: a /Dest-carrying link resolving to a device-pixel rect and
// target page, an /A GoTo action doing the same, a /A URI action
// recovering its URI instead of a page, an annotation with neither
// shape resolving (skipped, not a crash), a non-Link annotation being
// ignored, and a page with no /Annots array at all. Builds small
// synthetic documents by hand, same "compute offsets from actual string
// positions" approach as pdf_outline_test.c (whose build_doc/xref_line
// helpers this duplicates rather than shares a header over, for the
// same "small enough, not worth a shared test-utility module" reasoning
// as pdf_outline.c's own AppendUtf8 comment).

#include "pdf_links.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include "base/str.h"
#include "pdf_document.h"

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

// A 2-page, 612x792pt document whose page 0 carries 4 Link annotations:
// a direct /Dest to page 1, an /A GoTo (also to page 1), an /A URI, and
// one with neither /Dest nor /A (unresolvable, must be skipped) -- plus
// one non-Link annotation (a /Subtype /Text "sticky note") that must be
// ignored entirely regardless of its own /Rect.
static Str build_links_doc(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R 4 0 R] /MediaBox [0 0 612 792] >>"},
        {3, "<< /Type /Page /Parent 2 0 R /Annots [5 0 R 6 0 R 7 0 R 8 0 R 9 0 R] >>"},  // page index 0
        {4, "<< /Type /Page /Parent 2 0 R >>"},                                          // page index 1
        {5, "<< /Type /Annot /Subtype /Link /Rect [100 200 150 220] /Dest [4 0 R /Fit] >>"},
        {6, "<< /Type /Annot /Subtype /Link /Rect [100 300 150 320] /A << /S /GoTo /D [4 0 R /Fit] >> >>"},
        {7, "<< /Type /Annot /Subtype /Link /Rect [100 400 150 420] "
            "/A << /S /URI /URI (https://example.com/) >> >>"},
        {8, "<< /Type /Annot /Subtype /Link /Rect [100 500 150 520] >>"},  // no /Dest or /A: unresolvable
        {9, "<< /Type /Annot /Subtype /Text /Rect [0 0 612 792] /Contents (a sticky note, not a link) >>"},
    };
    return BUILD_DOC(objs, 1);
}

static void test_dest_and_goto_and_uri_links(void) {
    Str doc = build_links_doc();
    PdfDocument document;
    pdf_document_init(&document);
    pdf_document_load(&document, B(&doc), doc.len);
    CHECK(pdf_document_page_count(&document) == 2);

    PdfPageLinkList links = {NULL, 0, 0};
    pdf_links_page(B(&doc), doc.len, &document.xref, &document, 0, 1.0f, &links);
    // The unresolvable (8) and non-Link (9) annotations are excluded --
    // only the 3 that actually resolve to something jumpable remain.
    CHECK(links.len == 3);

    const PdfPageLink *dest_link = &links.items[0];
    CHECK(dest_link->target_page == 1);
    CHECK(dest_link->uri.len == 0);
    // Device-pixel rect at px_per_pt=1.0: PDF's bottom-up [100,200]-[150,220]
    // on a 792pt-tall page flips to top-down y = 792-220=572 .. 792-200=592.
    CHECK(dest_link->x0 == 100.0f && dest_link->x1 == 150.0f);
    CHECK(dest_link->y0 == 572.0f && dest_link->y1 == 592.0f);

    const PdfPageLink *goto_link = &links.items[1];
    CHECK(goto_link->target_page == 1);
    CHECK(goto_link->uri.len == 0);

    const PdfPageLink *uri_link = &links.items[2];
    CHECK(uri_link->target_page == -1);
    CHECK(sv_eq_cstr(str_view(&uri_link->uri), "https://example.com/"));

    pdf_page_link_list_free(&links);
    pdf_document_free(&document);
    str_free(&doc);
}

static void test_no_annots_array(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 612 792] >>"},
        {3, "<< /Type /Page /Parent 2 0 R >>"},  // no /Annots entry at all
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfDocument document;
    pdf_document_init(&document);
    pdf_document_load(&document, B(&doc), doc.len);
    PdfPageLinkList links = {NULL, 0, 0};
    pdf_links_page(B(&doc), doc.len, &document.xref, &document, 0, 1.0f, &links);
    CHECK(links.len == 0);
    pdf_page_link_list_free(&links);
    pdf_document_free(&document);
    str_free(&doc);
}

static void test_out_of_range_page(void) {
    Str doc = build_links_doc();
    PdfDocument document;
    pdf_document_init(&document);
    pdf_document_load(&document, B(&doc), doc.len);
    PdfPageLinkList links = {NULL, 0, 0};
    pdf_links_page(B(&doc), doc.len, &document.xref, &document, 99, 1.0f, &links);
    CHECK(links.len == 0);
    pdf_page_link_list_free(&links);
    pdf_document_free(&document);
    str_free(&doc);
}

int main(void) {
    test_dest_and_goto_and_uri_links();
    test_no_annots_array();
    test_out_of_range_page();
    printf("pdf_links_test: all checks passed\n");
    return 0;
}
