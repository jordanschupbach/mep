// Coverage for pdf_outline.h/.c's PDF /Outlines (bookmarks) tree
// reader: nesting via depth, /Dest and /A GoTo destination resolution
// (direct-array forms and String-keyed named destinations resolved
// through /Root/Names/Dests's name tree, spec 7.9.6), UTF-16BE title
// decoding (with a surrogate-pair codepoint), tolerance of a legacy
// Name-object destination and of a name-tree lookup miss (page stays
// -1, title still listed), a missing /Outlines dict entirely, and cycle
// protection against a malformed /Next chain. Builds small
// synthetic documents by hand (same "compute offsets from actual string
// positions" approach as pdf_document_test.c/pdf_xref_test.c)
// rather than reading test/pdf_fixtures/ (gitignored, and none of the 3
// real fixtures happen to have a real /Outlines dict at all, since none
// of tectonic/LibreOffice's default output enables bookmarks/hyperref).

#include "pdf_outline.h"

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

// Loads `doc` and reads its outline into `*items` (freed by the caller
// with pdf_outline_list_free); `*document` freed by the caller too.
static void load_outline(const Str *doc, PdfDocument *document, PdfOutlineList *items) {
    pdf_document_init(document);
    pdf_document_load(document, B(doc), doc->len);
    items->items = NULL;
    items->len = items->cap = 0;
    pdf_outline_read(B(doc), doc->len, &document->xref, document, items);
}

static bool title_is(const PdfOutlineEntry *e, const char *text) { return sv_eq_cstr(str_view(&e->title), text); }

static void release(Str *doc, PdfDocument *document, PdfOutlineList *items) {
    pdf_outline_list_free(items);
    pdf_document_free(document);
    str_free(doc);
}

// A 2-page document whose outline tree is:
//   Chapter 1 (page 0)
//     Section 1.1 (page 0, via /A GoTo instead of a direct /Dest)
//   Chapter 2 (page 1)
static Str build_outline_doc(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R /Outlines 6 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R 4 0 R] /MediaBox [0 0 612 792] >>"},
        {3, "<< /Type /Page /Parent 2 0 R >>"},  // page index 0
        {4, "<< /Type /Page /Parent 2 0 R >>"},  // page index 1
        {5, "<< /Title (Section 1.1) /Parent 7 0 R /A << /S /GoTo /D [3 0 R /Fit] >> >>"},
        {6, "<< /Type /Outlines /First 7 0 R /Last 8 0 R /Count 2 >>"},
        {7, "<< /Title (Chapter 1) /Parent 6 0 R /Next 8 0 R /First 5 0 R /Last 5 0 R /Count 1 "
            "/Dest [3 0 R /Fit] >>"},
        {8, "<< /Title (Chapter 2) /Parent 6 0 R /Prev 7 0 R /Dest [4 0 R /Fit] >>"},
    };
    return BUILD_DOC(objs, 1);
}

static void test_basic_nested_outline(void) {
    Str doc = build_outline_doc();
    PdfDocument document;
    PdfOutlineList items;
    pdf_document_init(&document);
    pdf_document_load(&document, B(&doc), doc.len);
    CHECK(pdf_document_page_count(&document) == 2);

    items.items = NULL;
    items.len = items.cap = 0;
    pdf_outline_read(B(&doc), doc.len, &document.xref, &document, &items);
    CHECK(items.len == 3);
    CHECK(title_is(&items.items[0], "Chapter 1") && items.items[0].depth == 0 && items.items[0].page == 0);
    CHECK(title_is(&items.items[1], "Section 1.1") && items.items[1].depth == 1 &&
          items.items[1].page == 0);  // via /A GoTo
    CHECK(title_is(&items.items[2], "Chapter 2") && items.items[2].depth == 0 && items.items[2].page == 1);
    release(&doc, &document, &items);
}

static void test_no_outlines_dict(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R >>"},  // no /Outlines entry at all
        {2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 612 792] >>"},
        {3, "<< /Type /Page /Parent 2 0 R >>"},
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfDocument document;
    PdfOutlineList items;
    load_outline(&doc, &document, &items);
    CHECK(items.len == 0);
    release(&doc, &document, &items);
}

// "café" as UTF-16BE (00 63 00 61 00 66 00 E9), BOM-prefixed (FE FF), as
// a PDF hex string -- also exercises a supplementary-plane codepoint
// (U+1F600, surrogate pair D83D DE00) appended after it, to confirm
// surrogate-pair decoding produces the correct 4-byte UTF-8 sequence.
static void test_utf16be_title_with_surrogate_pair(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R /Outlines 4 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 612 792] >>"},
        {3, "<< /Type /Page /Parent 2 0 R >>"},
        {4, "<< /Type /Outlines /First 5 0 R /Last 5 0 R /Count 1 >>"},
        {5, "<< /Title <FEFF00630061006600E9D83DDE00> /Parent 4 0 R /Dest [3 0 R /Fit] >>"},
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfDocument document;
    PdfOutlineList items;
    load_outline(&doc, &document, &items);
    CHECK(items.len == 1);
    CHECK(title_is(&items.items[0], "caf\xC3\xA9\xF0\x9F\x98\x80"));  // "café\xF0\x9F\x98\x80" (U+00E9, U+1F600) in UTF-8
    CHECK(items.items[0].page == 0);
    release(&doc, &document, &items);
}

// A legacy Name-object destination (pre-PDF-1.2's own named-destination
// mechanism -- a Catalog-level /Dests dictionary keyed by Name, not the
// /Root/Names/Dests *name tree* keyed by String that named-destination
// resolution actually walks) still lists the bookmark's title; its page can't be
// resolved since there's no such legacy /Dests dict here at all, so it
// stays -1 rather than crashing or being silently dropped. Real-world
// bookmark-generating tools (hyperref included) use the String-keyed
// name tree instead -- see test_named_destination_via_name_tree below.
static void test_named_destination_unresolved(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R /Outlines 4 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 612 792] >>"},
        {3, "<< /Type /Page /Parent 2 0 R >>"},
        {4, "<< /Type /Outlines /First 5 0 R /Last 5 0 R /Count 1 >>"},
        {5, "<< /Title (Somewhere) /Parent 4 0 R /Dest /SomeNamedDest >>"},
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfDocument document;
    PdfOutlineList items;
    load_outline(&doc, &document, &items);
    CHECK(items.len == 1);
    CHECK(title_is(&items.items[0], "Somewhere"));
    CHECK(items.items[0].page == -1);
    release(&doc, &document, &items);
}

// A String-keyed named destination resolved through /Root/Names/Dests's
// name tree (spec 7.9.6) -- exactly what hyperref/xdvipdfmx emits for
// every LaTeX \section/\chapter bookmark by default, making this the
// common case for a tectonic/pdflatex-produced PDF, not the rare one.
// Exercises both an intermediate /Kids-splitting node (rather than the
// Dests root being a leaf itself) and a lookup miss (a name absent from
// the tree, which must still resolve to -1 rather than erroring).
static void test_named_destination_via_name_tree(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R /Outlines 6 0 R /Names 9 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R 4 0 R] /MediaBox [0 0 612 792] >>"},
        {3, "<< /Type /Page /Parent 2 0 R >>"},  // page index 0
        {4, "<< /Type /Page /Parent 2 0 R >>"},  // page index 1
        {6, "<< /Type /Outlines /First 7 0 R /Last 8 0 R /Count 2 >>"},
        {7, "<< /Title (Chapter 2) /Parent 6 0 R /Next 8 0 R /Dest (chapter.2) >>"},
        {8, "<< /Title (Nowhere) /Parent 6 0 R /Prev 7 0 R /A << /S /GoTo /D (does.not.exist) >> >>"},
        {9, "<< /Dests 10 0 R >>"},
        {10, "<< /Kids [11 0 R] >>"},
        {11, "<< /Limits [(chapter.2)(chapter.2)] /Names [(chapter.2) [4 0 R /Fit]] >>"},
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfDocument document;
    PdfOutlineList items;
    load_outline(&doc, &document, &items);
    CHECK(items.len == 2);
    CHECK(title_is(&items.items[0], "Chapter 2") &&
          items.items[0].page == 1);  // resolved via the name tree to page object 4
    CHECK(title_is(&items.items[1], "Nowhere") &&
          items.items[1].page == -1);  // name tree lookup miss: tolerated, not an error
    release(&doc, &document, &items);
}

// A malformed circular /Next chain (5 -> 6 -> 5 -> ...) must not hang --
// same cycle-protection convention as pdf_document_test's own
// test_cyclic_kids_does_not_hang.
static void test_cyclic_next_chain_does_not_hang(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R /Outlines 4 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 612 792] >>"},
        {3, "<< /Type /Page /Parent 2 0 R >>"},
        {4, "<< /Type /Outlines /First 5 0 R /Last 6 0 R /Count 2 >>"},
        {5, "<< /Title (A) /Parent 4 0 R /Next 6 0 R >>"},
        {6, "<< /Title (B) /Parent 4 0 R /Next 5 0 R >>"},  // cycles back to 5
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfDocument document;
    PdfOutlineList items;
    load_outline(&doc, &document, &items);  // must return, not hang
    CHECK(items.len == 2);
    CHECK(title_is(&items.items[0], "A"));
    CHECK(title_is(&items.items[1], "B"));
    release(&doc, &document, &items);
}

// A missing/malformed /Root or /Outlines target (points at something
// that isn't a dict) is tolerated the same "return empty" way as an
// absent /Outlines entry -- no crash, no bogus entries.
static void test_malformed_outlines_target(void) {
    static const DocObj objs[] = {
        {1, "<< /Type /Catalog /Pages 2 0 R /Outlines 4 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 612 792] >>"},
        {3, "<< /Type /Page /Parent 2 0 R >>"},
        {4, "42"},  // malformed: /Outlines points at a bare integer, not a dict
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfDocument document;
    PdfOutlineList items;
    load_outline(&doc, &document, &items);
    CHECK(items.len == 0);
    release(&doc, &document, &items);
}

int main(void) {
    test_basic_nested_outline();
    test_no_outlines_dict();
    test_utf16be_title_with_surrogate_pair();
    test_named_destination_unresolved();
    test_named_destination_via_name_tree();
    test_cyclic_next_chain_does_not_hang();
    test_malformed_outlines_target();
    printf("pdf_outline_test: all checks passed\n");
    return 0;
}
