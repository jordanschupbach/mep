// Coverage for pdf_annots.h/.c's markup-annotation reader: a /Highlight
// with QuadPoints/colour/contents and a /Text sticky note, read back into
// the point-space model (geometry NOT device-transformed, unlike the Link
// reader), a non-markup annotation ignored, and a page with no /Annots.
// Same "compute offsets from actual string positions" build_doc helper as
// pdf_links_test.c / pdf_outline_test.c.

#include "pdf_annots.h"

#include <math.h>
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

static bool near(double a, double b) { return fabs(a - b) < 1e-6; }

// Page 0 carries a /Highlight (2 quads, yellow, a comment + author) and a
// /Text sticky note (red, /Name /Comment, /Open true), plus one /Link that
// the markup reader must ignore.
static Str build_annots_doc(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 612 792] >>"},
        {3, "<< /Type /Page /Parent 2 0 R /Annots [4 0 R 5 0 R 6 0 R] >>"},
        {4, "<< /Type /Annot /Subtype /Highlight /Rect [100 700 260 740] "
            "/QuadPoints [100 740 200 740 100 720 200 720  100 720 260 720 100 700 260 700] "
            "/C [1 1 0] /CA 0.4 /Contents (great point) /T (reader) >>"},
        {5, "<< /Type /Annot /Subtype /Text /Rect [300 700 318 718] /Contents (a marginal note) "
            "/Name /Comment /Open true /C [1 0 0] >>"},
        {6, "<< /Type /Annot /Subtype /Link /Rect [0 0 10 10] /A << /S /URI /URI (x) >> >>"},
    };
    return BUILD_DOC(objs, 1);
}

static void test_read_highlight_and_text(void) {
    Str doc = build_annots_doc();
    PdfDocument document;
    pdf_document_init(&document);
    pdf_document_load(&document, B(&doc), doc.len);
    CHECK(pdf_document_page_count(&document) == 1);

    PdfMarkupAnnotList annots = {NULL, 0, 0};
    pdf_annots_page(B(&doc), doc.len, &document.xref, &document, 0, &annots);
    CHECK(annots.len == 2);  // Link (obj 6) ignored

    const PdfMarkupAnnot *h = &annots.items[0];
    CHECK(h->kind == PDF_ANNOT_HIGHLIGHT);
    CHECK(h->from_file && h->src_obj == 4);
    CHECK(h->quads.len == 2);
    // First quad, spec order UL,UR,LL,LR -- preserved verbatim, point space.
    CHECK(near(h->quads.items[0].x1, 100) && near(h->quads.items[0].y1, 740));
    CHECK(near(h->quads.items[0].x2, 200) && near(h->quads.items[0].y2, 740));
    CHECK(near(h->quads.items[0].x3, 100) && near(h->quads.items[0].y3, 720));
    CHECK(near(h->quads.items[0].x4, 200) && near(h->quads.items[0].y4, 720));
    CHECK(near(h->rect[0], 100) && near(h->rect[1], 700) && near(h->rect[2], 260) && near(h->rect[3], 740));
    CHECK(near(h->color[0], 1) && near(h->color[1], 1) && near(h->color[2], 0));
    CHECK(near(h->opacity, 0.4));
    CHECK(sv_eq_cstr(str_view(&h->contents), "great point"));
    CHECK(sv_eq_cstr(str_view(&h->author), "reader"));

    const PdfMarkupAnnot *t = &annots.items[1];
    CHECK(t->kind == PDF_ANNOT_TEXT);
    CHECK(t->from_file && t->src_obj == 5);
    CHECK(sv_eq_cstr(str_view(&t->contents), "a marginal note"));
    CHECK(sv_eq_cstr(str_view(&t->icon), "Comment"));
    CHECK(t->open == true);
    CHECK(near(t->color[0], 1) && near(t->color[1], 0) && near(t->color[2], 0));
    // Point space, NOT device-flipped (contrast pdf_links_test).
    CHECK(near(t->rect[0], 300) && near(t->rect[1], 700) && near(t->rect[2], 318) && near(t->rect[3], 718));

    pdf_markup_annot_list_free(&annots);
    pdf_document_free(&document);
    str_free(&doc);
}

static void test_no_annots(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 612 792] >>"},
        {3, "<< /Type /Page /Parent 2 0 R >>"},
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfDocument document;
    pdf_document_init(&document);
    pdf_document_load(&document, B(&doc), doc.len);
    PdfMarkupAnnotList annots = {NULL, 0, 0};
    pdf_annots_page(B(&doc), doc.len, &document.xref, &document, 0, &annots);
    CHECK(annots.len == 0);
    pdf_markup_annot_list_free(&annots);
    pdf_document_free(&document);
    str_free(&doc);
}

int main(void) {
    test_read_highlight_and_text();
    test_no_annots();
    printf("pdf_annots_test: all checks passed\n");
    return 0;
}
