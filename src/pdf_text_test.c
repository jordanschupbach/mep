// PDFIUM_REMOVAL_PLAN.md Phase 11 coverage for pdf_text.h/.c: search's
// case-insensitive substring matching, its line-merged rect grouping
// (mirroring pdf_doc.h's PdfTextMatch/FPDFText_CountRects contract), and
// pdf_text_match_rects_for_page's device-pixel conversion. Synthetic
// documents built the same "compute offsets from actual string positions"
// way as pdf_document_test/pdf_content_test, using standard-14
// (Helvetica) substitution so no embedded FontFile is needed.
//
// Also accepts optional fixture paths (argv) for a real-file spot check
// -- same opt-in convention as pdf_document_test -- searching for a
// known query per fixture (checked by hand to actually appear in that
// fixture's own test/pdf_fixtures/oracle/<name>/text.txt, `pdftotext`'s
// independent extraction) and confirming search finds it.

#include "pdf_text.h"

#include "base/array.h"
#include "base/fs.h"
#include "base/str.h"
#include "pdf_document.h"
#include "pdf_xref.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static const unsigned char *B(const Str *s) { return (const unsigned char *)s->ptr; }

typedef struct DocObj {
    int num;
    StrView body;
} DocObj;

#define OBJ(n, lit) {(n), SV_LIT(lit)}
#define COUNT(arr) (sizeof(arr) / sizeof((arr)[0]))

static void xref_line(Str *doc, long long offset, int gen, char kind) {
    str_appendf(doc, "%010lld %05d %c \n", offset, gen, kind);
}

static Str build_doc(const DocObj *objects, size_t count, int root_num) {
    Str doc = str_from_cstr("%PDF-1.4\n");
    size_t *offsets = calloc(count ? count : 1, sizeof *offsets);
    if (!offsets) abort();
    int max_num = 0;
    for (size_t i = 0; i < count; ++i) {
        offsets[i] = doc.len;
        str_appendf(&doc, "%d 0 obj\n", objects[i].num);
        str_append(&doc, objects[i].body);
        str_append_cstr(&doc, "\nendobj\n");
        if (objects[i].num > max_num) max_num = objects[i].num;
    }
    size_t xref_off = doc.len;
    str_appendf(&doc, "xref\n0 %d\n", max_num + 1);
    xref_line(&doc, 0, 65535, 'f');
    for (int n = 1; n <= max_num; ++n) {
        size_t found = count;
        for (size_t i = 0; i < count; ++i) {
            if (objects[i].num == n) {
                found = i;
                break;
            }
        }
        if (found == count)
            xref_line(&doc, 0, 0, 'f');
        else
            xref_line(&doc, (long long)offsets[found], 0, 'n');
    }
    str_appendf(&doc, "trailer\n<< /Size %d /Root %d 0 R >>\n", max_num + 1, root_num);
    str_appendf(&doc, "startxref\n%zu\n%%%%EOF\n", xref_off);
    free(offsets);
    return doc;
}

// One page, MediaBox 0 0 200 100, /F1 mapped to standard-14 Helvetica,
// content stream given verbatim as object 5's own stream body.
static Str OnePageDoc(const char *content) {
    Str obj5 = str_printf("<< /Length %zu >>\nstream\n%s\nendstream", strlen(content), content);
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 200 100] "
               "/Resources << /Font << /F1 4 0 R >> >> >>"),
        OBJ(3, "<< /Type /Page /Parent 2 0 R /Contents 5 0 R >>"),
        OBJ(4, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"),
        {5, str_view(&obj5)},
    };
    Str doc = build_doc(objs, COUNT(objs), 1);
    str_free(&obj5);
    return doc;
}

// A loaded synthetic document and the bytes it was loaded from.
typedef struct Loaded {
    Str data;
    PdfDocument doc;
} Loaded;

static void loaded_init(Loaded *l, Str data) {
    l->data = data;
    pdf_document_init(&l->doc);
    pdf_document_load(&l->doc, B(&l->data), l->data.len);
}

static void loaded_free(Loaded *l) {
    pdf_document_free(&l->doc);
    str_free(&l->data);
}

// Search(B(doc), doc.size(), document, query), into a fresh list.
static PdfTextHitList search(const Loaded *l, const char *query) {
    PdfTextHitList out = {NULL, 0, 0};
    pdf_text_search_doc(B(&l->data), l->data.len, &l->doc, sv_from_cstr(query), &out);
    return out;
}

static void TestSearchFindsWordCaseInsensitively(void) {
    Loaded l;
    loaded_init(&l, OnePageDoc("BT /F1 24 Tf 10 50 Td (Hello World) Tj ET"));

    PdfTextHitList lower = search(&l, "world");
    CHECK(lower.len == 1);
    CHECK(lower.items[0].page == 0);
    CHECK(lower.items[0].rects_pt.len == 1);
    CHECK(lower.items[0].rects_pt.items[0].right > lower.items[0].rects_pt.items[0].left);
    CHECK(lower.items[0].rects_pt.items[0].top > lower.items[0].rects_pt.items[0].bottom);

    PdfTextHitList upper = search(&l, "WORLD");
    CHECK(upper.len == 1);
    CHECK(upper.items[0].rects_pt.items[0].left == lower.items[0].rects_pt.items[0].left);
    CHECK(upper.items[0].rects_pt.items[0].right == lower.items[0].rects_pt.items[0].right);
    pdf_text_hit_list_free(&upper);
    pdf_text_hit_list_free(&lower);
    loaded_free(&l);
}

static void TestSearchMultiWordQuerySpansWordGap(void) {
    // No literal space glyph needed for the match to succeed across the
    // word gap -- the page-text builder's horizontal-gap heuristic inserts its
    // own synthetic separator between "Hello" and "World" here since
    // they're two separate Tj runs positioned apart via Td, exactly like
    // TJ-kerned real-world text.
    Loaded l;
    loaded_init(&l, OnePageDoc("BT /F1 24 Tf 10 50 Td (Hello) Tj 70 0 Td (World) Tj ET"));

    PdfTextHitList m = search(&l, "hello world");
    CHECK(m.len == 1);
    CHECK(m.items[0].rects_pt.len == 1);  // still one line -> one merged rect
    pdf_text_hit_list_free(&m);
    loaded_free(&l);
}

static void TestSearchNoMatchReturnsEmpty(void) {
    Loaded l;
    loaded_init(&l, OnePageDoc("BT /F1 24 Tf 10 50 Td (Hello World) Tj ET"));
    PdfTextHitList a = search(&l, "goodbye");
    CHECK(a.len == 0);
    PdfTextHitList b = search(&l, "");
    CHECK(b.len == 0);
    pdf_text_hit_list_free(&a);
    pdf_text_hit_list_free(&b);
    loaded_free(&l);
}

static void TestSearchLineWrapProducesTwoRects(void) {
    // Two lines (T* drops to a new line per the font's own /Leading) --
    // a query spanning both must come back as ONE match with TWO rects,
    // matching PDFium's own "a match can cover more than one rect when
    // it wraps a line" contract.
    Loaded l;
    loaded_init(&l, OnePageDoc("BT /F1 24 Tf 30 TL 10 80 Td (first) Tj T* (second) Tj ET"));

    PdfTextHitList m = search(&l, "first second");
    CHECK(m.len == 1);
    CHECK(m.items[0].rects_pt.len == 2);
    // The 2nd line was placed lower on the page (T* moves down), so its
    // rect's top/bottom must sit strictly below the 1st line's.
    CHECK(m.items[0].rects_pt.items[1].top < m.items[0].rects_pt.items[0].bottom);
    pdf_text_hit_list_free(&m);
    loaded_free(&l);
}

// The index the `/` picker searches per keystroke gives the same matches
// as a one-off search, and a context snippet around each one up to the
// limit asked for, with the match's span in it.
static void TestSearchIndexContext(void) {
    Loaded l;
    loaded_init(&l, OnePageDoc("BT /F1 12 Tf 10 50 Td (alpha beta gamma beta delta) Tj ET"));
    PdfSearchIndex index;
    memset(&index, 0, sizeof index);
    pdf_text_build_search_index(B(&l.data), l.data.len, &l.doc, &index);
    CHECK(index.pages.len == 1);

    PdfTextHitList once = search(&l, "BETA");
    PdfTextHitList indexed = {NULL, 0, 0};
    pdf_text_search(&index, SV_LIT("BETA"), 1, &indexed);
    CHECK(once.len == 2);
    CHECK(indexed.len == 2);
    CHECK(indexed.items[1].rects_pt.items[0].left == once.items[1].rects_pt.items[0].left);

    const PdfTextHit *m = &indexed.items[0];
    CHECK(m->context.len != 0);
    CHECK(m->context_hl_end - m->context_hl_start == 4);
    CHECK(sv_eq_cstr(sv_sub(str_view(&m->context), (size_t)m->context_hl_start, 4), "beta"));
    CHECK(indexed.items[1].context.len == 0);  // past the limit of 1
    PdfTextHitList empty = {NULL, 0, 0};
    pdf_text_search(&index, SV_LIT(""), 0, &empty);
    CHECK(empty.len == 0);
    pdf_text_hit_list_free(&empty);
    pdf_text_hit_list_free(&indexed);
    pdf_text_hit_list_free(&once);
    pdf_search_index_free(&index);
    loaded_free(&l);
}

static void TestSearchAcrossMultiplePages(void) {
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [3 0 R 4 0 R] /MediaBox [0 0 200 100] "
               "/Resources << /Font << /F1 5 0 R >> >> >>"),
        OBJ(3, "<< /Type /Page /Parent 2 0 R /Contents 6 0 R >>"),
        OBJ(4, "<< /Type /Page /Parent 2 0 R /Contents 7 0 R >>"),
        OBJ(5, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"),
        OBJ(6, "<< /Length 10 >>\nstream\nBT /F1 24 Tf 10 50 Td (Apple) Tj ET\nendstream"),
        OBJ(7, "<< /Length 10 >>\nstream\nBT /F1 24 Tf 10 50 Td (Banana) Tj ET\nendstream"),
    };
    Loaded l;
    loaded_init(&l, build_doc(objs, COUNT(objs), 1));
    CHECK(pdf_document_page_count(&l.doc) == 2);

    PdfTextHitList apple = search(&l, "apple");
    CHECK(apple.len == 1 && apple.items[0].page == 0);
    PdfTextHitList banana = search(&l, "banana");
    CHECK(banana.len == 1 && banana.items[0].page == 1);
    pdf_text_hit_list_free(&apple);
    pdf_text_hit_list_free(&banana);
    loaded_free(&l);
}

static void TestMatchRectsForPageScalesWithPxPerPt(void) {
    Loaded l;
    loaded_init(&l, OnePageDoc("BT /F1 24 Tf 10 50 Td (Hello World) Tj ET"));
    PdfTextHitList matches = search(&l, "world");
    CHECK(matches.len == 1);

    PdfTextHighlightList at1x = {NULL, 0, 0}, at2x = {NULL, 0, 0};
    pdf_text_match_rects_for_page(&l.doc, 0, 1.0f, matches.items, matches.len, &at1x);
    pdf_text_match_rects_for_page(&l.doc, 0, 2.0f, matches.items, matches.len, &at2x);
    CHECK(at1x.len == 1 && at2x.len == 1);
    CHECK(at1x.items[0].match_index == 0 && at2x.items[0].match_index == 0);
    // 2x render scale -> 2x device-pixel rect size (page has no /Rotate,
    // so this is a plain uniform scale, no rotation-induced axis swap).
    float w1 = at1x.items[0].x1 - at1x.items[0].x0;
    float w2 = at2x.items[0].x1 - at2x.items[0].x0;
    CHECK(w2 > w1 * 1.9f && w2 < w1 * 2.1f);
    // PDF y-up "top" maps to a SMALLER device y (device is y-down,
    // origin top-left) -- confirms pdf_text_match_rects_for_page didn't just copy
    // point-space y's sign/order through unchanged.
    CHECK(at1x.items[0].y0 < at1x.items[0].y1);
    free(at1x.items);
    free(at2x.items);
    pdf_text_hit_list_free(&matches);
    loaded_free(&l);
}

static void TestExtractPageTextContainsShownWords(void) {
    Loaded l;
    Str doc = OnePageDoc("BT /F1 24 Tf 10 50 Td (Hello World) Tj ET");
    PdfXref table;
    pdf_xref_init(&table);
    pdf_xref_load(&table, B(&doc), doc.len);
    loaded_init(&l, doc);
    const PdfPage *page = pdf_document_page(&l.doc, 0);
    CHECK(page != NULL);
    Str text = STR_INIT;
    pdf_text_extract_page_text(B(&l.data), l.data.len, &table, page, &text);
    CHECK(sv_find(str_view(&text), SV_LIT("Hello"), 0) != SV_NPOS);
    CHECK(sv_find(str_view(&text), SV_LIT("World"), 0) != SV_NPOS);
    str_free(&text);
    pdf_xref_free(&table);
    loaded_free(&l);
}

static bool contains(const char *haystack, const char *needle) { return strstr(haystack, needle) != NULL; }

// Opt-in real-fixture spot check (pass e.g.
// test/pdf_fixtures/tectonic_test.pdf as argv) -- searches for a query
// known (by hand, from this fixture's own oracle/<name>/text.txt) to
// appear in that fixture, confirming search actually finds it, with a
// page index/rect that both make sense.
static void CheckRealFixture(const char *path) {
    // Fixtures that deliberately carry no text layer: a scanned page is
    // a stencil image, so there is nothing for search to find and
    // nothing here to assert. They exist for the render comparison
    // (tools/pdf_accuracy.py render), not this one.
    if (contains(path, "scan_bitonal")) {
        printf("  %s: no text layer by design, skipped\n", path);
        return;
    }
    Str data = STR_INIT;
    CHECK(fs_read_file(path, &data));

    PdfDocument document;
    pdf_document_init(&document);
    pdf_document_load(&document, B(&data), data.len);

    const char *query;
    if (contains(path, "jpeg_test")) {
        query = "plain text before the image";
    } else if (contains(path, "tectonic_test") || contains(path, "libreoffice_test")) {
        query = "quicksort";
    } else if (contains(path, "degenerate_text")) {
        // This fixture's text is deliberately nonsense (its font maps
        // every code to one of three glyphs), so the query is nonsense
        // too -- search still has to find it, which is the point: the
        // extraction machinery works, the file is lying to it.
        query = "DBBB";
    } else if (contains(path, "bullets_tagged")) {
        // Inside the item whose /ActualText spans marker and body, so it
        // only matches when that implausible span is ignored rather than
        // honoured -- otherwise the whole item reads as one bullet.
        query = "sits inside one wide span";
    } else if (contains(path, "bullets_cm")) {
        // A bulleted item's own body text, which is the thing that was
        // reaching an AI prompt as nothing but the bullet.
        query = "nested list follows this item";
    } else if (contains(path, "display_math")) {
        // Prose beside the equations; the equations themselves are
        // checked by tools/pdf_accuracy.py against the oracle, not here.
        query = "summation with limits";
    } else if (contains(path, "inline_math")) {
        query = "observation";
    } else if (contains(path, "twocolumn_header")) {
        query = "first column";
    } else if (contains(path, "ligatures_hyphen")) {
        // Spans a ligature (ffi) and so only matches if /ToUnicode's
        // multi-character text survived extraction.
        query = "difficulties";
    } else if (contains(path, "rotated")) {
        // On the landscape page, so it only matches when the page's
        // /Rotate is accounted for in row grouping.
        query = "landscape";
    } else if (contains(path, "cid_unicode")) {
        query = "Unicode engine";
    } else {
        query = "the";
    }

    PdfTextHitList matches = {NULL, 0, 0};
    pdf_text_search_doc(B(&data), data.len, &document, sv_from_cstr(query), &matches);
    printf("  %s: query \"%s\" -> %zu match(es)\n", path, query, matches.len);
    CHECK(matches.len != 0);
    for (size_t i = 0; i < matches.len; ++i) {
        const PdfTextHit *m = &matches.items[i];
        CHECK(m->page >= 0 && m->page < pdf_document_page_count(&document));
        CHECK(m->rects_pt.len != 0);
        PdfTextHighlightList hi = {NULL, 0, 0};
        pdf_text_match_rects_for_page(&document, m->page, 2.0f, m, 1, &hi);
        CHECK(hi.len != 0);
        printf("    page %d: rect (%.1f,%.1f)-(%.1f,%.1f) pt -> device (%.1f,%.1f)-(%.1f,%.1f)\n", m->page,
               m->rects_pt.items[0].left, m->rects_pt.items[0].bottom, m->rects_pt.items[0].right,
               m->rects_pt.items[0].top, (double)hi.items[0].x0, (double)hi.items[0].y0, (double)hi.items[0].x1,
               (double)hi.items[0].y1);
        free(hi.items);
    }
    pdf_text_hit_list_free(&matches);
    pdf_document_free(&document);
    str_free(&data);
}

// One glyph. The text defaults to empty for the fixtures that care
// where a glyph is and not what it says, which is most of them (pass
// NULL for either string to leave it empty).
static void Box(PdfTextBoxList *g, double left, double top, double right, double bottom, const char *text,
                const char *actual_text) {
    PdfTextBox b;
    memset(&b, 0, sizeof b);
    b.left = left;
    b.top = top;
    b.right = right;
    b.bottom = bottom;
    if (text) str_append_cstr(&b.text, text);
    if (actual_text) str_append_cstr(&b.actual_text, actual_text);
    b.artifact = false;
    array_push(g, b);
}

#define BOX4(g, l, t, r, b) Box((g), (l), (t), (r), (b), NULL, NULL)

static PdfGlyphRowList rows_of(const PdfTextBoxList *g, int rotate) {
    PdfGlyphRowList rows = {NULL, 0, 0};
    pdf_text_page_rows(g->items, g->len, rotate, &rows);
    return rows;
}

static PdfTextRectList selection_rects(const PdfTextBoxList *g, double ax, double ay, double bx, double by) {
    PdfTextRectList out = {NULL, 0, 0};
    pdf_text_selection_rects(g->items, g->len, ax, ay, bx, by, 0, &out);
    return out;
}

static PdfTextIndices selection_range(const PdfTextBoxList *g, double ax, double ay, double bx, double by) {
    PdfTextIndices out = {NULL, 0, 0};
    pdf_text_selection_range(g->items, g->len, ax, ay, bx, by, 0, &out);
    return out;
}

// JoinGlyphText(g, indices) == expected.
static bool join_is(const PdfTextBoxList *g, const int *idx, size_t n, const char *expected) {
    Str out = STR_INIT;
    pdf_text_join_glyphs(g->items, g->len, idx, n, &out);
    bool eq = sv_eq_cstr(str_view(&out), expected);
    str_free(&out);
    return eq;
}

// JoinGlyphText(g, AllOf(g)) == expected.
static bool join_all_is(const PdfTextBoxList *g, const char *expected) {
    int *idx = malloc((g->len ? g->len : 1) * sizeof *idx);
    if (!idx) abort();
    for (size_t i = 0; i < g->len; ++i) idx[i] = (int)i;
    bool eq = join_is(g, idx, g->len, expected);
    free(idx);
    return eq;
}

// JoinGlyphRowText(g, indices, rotate), into a fresh Str.
static Str join_row(const PdfTextBoxList *g, const int *idx, size_t n, int rotate) {
    Str out = STR_INIT;
    pdf_text_join_row(g->items, g->len, idx, n, rotate, &out);
    return out;
}

static bool join_row_is(const PdfTextBoxList *g, const int *idx, size_t n, int rotate, const char *expected) {
    Str out = join_row(g, idx, n, rotate);
    bool eq = sv_eq_cstr(str_view(&out), expected);
    str_free(&out);
    return eq;
}

// pdf_text_expand_ligatures(s) == expected.
static bool expand_is(const char *s, const char *expected) {
    Str out = STR_INIT;
    pdf_text_expand_ligatures(sv_from_cstr(s), &out);
    bool eq = sv_eq_cstr(str_view(&out), expected);
    str_free(&out);
    return eq;
}

// SelectionRects is a pure function over glyph boxes -- test it directly
// with a synthetic two-line layout (point space, y-up), no PDF needed.
static void TestSelectionRects(void) {
    // Line A at y[90,100], glyphs at x = 0,10,20,30 (widths 10). Line B at
    // y[70,80], glyphs at x = 0,10,20.
    PdfTextBoxList g = {NULL, 0, 0};
    BOX4(&g, 0, 100, 10, 90), BOX4(&g, 10, 100, 20, 90), BOX4(&g, 20, 100, 30, 90), BOX4(&g, 30, 100, 40, 90);  // line A: 0..3
    BOX4(&g, 0, 80, 10, 70), BOX4(&g, 10, 80, 20, 70), BOX4(&g, 20, 80, 30, 70);                                 // line B: 4..6
    // Select within line A only, from glyph 1 to glyph 2 (points inside them).
    PdfTextRectList r1 = selection_rects(&g, 12, 95, 25, 95);
    CHECK(r1.len == 1);
    CHECK(r1.items[0].left == 10 && r1.items[0].right == 30 && r1.items[0].top == 100 && r1.items[0].bottom == 90);
    // Select spanning both lines (anchor in A glyph 2, head in B glyph 1) ->
    // two line rects, split on the vertical-center jump.
    PdfTextRectList r2 = selection_rects(&g, 22, 95, 12, 75);
    CHECK(r2.len == 2);
    // Order is anchor..head by glyph index: line A tail (glyphs 2,3) then line B head (glyph 4,5).
    CHECK(r2.items[0].top == 100 && r2.items[0].bottom == 90);   // line A run
    CHECK(r2.items[1].top == 80 && r2.items[1].bottom == 70);    // line B run
    // Empty glyphs -> empty selection.
    PdfTextBoxList none = {NULL, 0, 0};
    PdfTextRectList r3 = selection_rects(&none, 0, 0, 1, 1);
    CHECK(r3.len == 0);
    free(r1.items);
    free(r2.items);
    free(r3.items);
    pdf_text_box_list_free(&g);
}

// --- pdf_text_page_rows: the visual lines a keyboard caret moves between ---
//
// Geometry throughout: 10pt text, so glyph boxes are 10 high and the
// page's own median height is 10; body lines sit 13pt apart (ordinary
// leading) and run from x=70 to x=430 (the measure).

// Body text in a content stream that emits the running header LAST --
// the shape that makes a caret following reading order teleport to the
// top of the page. Rows must come back top to bottom regardless.
static void TestGlyphRowsAreVisualOrderNotReadingOrder(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    // Two body lines, reading order first.
    for (int i = 0; i < 8; ++i) BOX4(&g, 70.0 + i * 45, 510, 110.0 + i * 45, 500);  // line at y 500
    for (int i = 0; i < 8; ++i) BOX4(&g, 70.0 + i * 45, 497, 110.0 + i * 45, 487);  // line at y 487
    // ...then the running header, way up the page.
    for (int i = 0; i < 8; ++i) BOX4(&g, 70.0 + i * 45, 710, 110.0 + i * 45, 700);  // header at y 700
    PdfGlyphRowList rows = rows_of(&g, 0);
    CHECK(rows.len == 3);
    CHECK(rows.items[0].top == 710);  // header first, because it is topmost
    CHECK(rows.items[1].top == 510);
    CHECK(rows.items[2].top == 497);
    CHECK(rows.items[0].glyphs.items[0] == 16);  // ...even though it came last in the stream
    CHECK(rows.items[1].glyphs.items[0] == 0);
    CHECK(rows.items[2].glyphs.items[0] == 8);
    // Every glyph lands in exactly one row.
    size_t total = 0;
    for (size_t i = 0; i < rows.len; ++i) total += rows.items[i].glyphs.len;
    CHECK(total == g.len);
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&g);
}

// Two ordinary lines of text do not merge, however close their boxes
// come: neither is a satellite of the other.
static void TestGlyphRowsKeepAdjacentTextLinesApart(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    for (int i = 0; i < 10; ++i) BOX4(&g, 70.0 + i * 36, 510, 106.0 + i * 36, 500);
    for (int i = 0; i < 10; ++i) BOX4(&g, 70.0 + i * 36, 497, 106.0 + i * 36, 487);
    PdfGlyphRowList rows = rows_of(&g, 0);
    CHECK(rows.len == 2);
    CHECK(rows.items[0].glyphs.len == 10 && rows.items[1].glyphs.len == 10);
    CHECK(!rows.items[0].display_math && !rows.items[1].display_math);
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&g);
}

// A subscript belongs to the line it hangs off, not to a line of its
// own -- and that line is still ordinary prose, not an equation.
static void TestGlyphRowsFoldSubscriptIntoItsLine(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    for (int i = 0; i < 10; ++i) BOX4(&g, 70.0 + i * 36, 510, 106.0 + i * 36, 500);
    BOX4(&g, 430, 507, 436, 499);  // a subscript hanging off the end: smaller, baseline 1pt lower
    for (int i = 0; i < 10; ++i) BOX4(&g, 70.0 + i * 36, 497, 106.0 + i * 36, 487);
    PdfGlyphRowList rows = rows_of(&g, 0);
    CHECK(rows.len == 2);
    CHECK(rows.items[0].glyphs.len == 11);  // the subscript joined the upper line
    CHECK(!rows.items[0].display_math);
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&g);
}

// A dedicated equation line: indented, short of the measure, and with
// glyphs on three baselines (the main one, a summation, and indices
// under it). That is what gets flagged.
static void TestGlyphRowsFlagDisplayEquation(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    // Body text above and below, establishing the measure and the
    // page's own text height.
    for (int line = 0; line < 6; ++line) {
        const double y = 600.0 - line * 13;
        for (int i = 0; i < 10; ++i) BOX4(&g, 70.0 + i * 36, y + 10, 106.0 + i * 36, y);
    }
    // The equation, indented to x=150 and stopping at x=320.
    for (int i = 0; i < 8; ++i) BOX4(&g, 150.0 + i * 20, 510, 168.0 + i * 20, 500);   // main baseline
    BOX4(&g, 200, 512, 212, 498);                                                      // a tall summation
    BOX4(&g, 202, 499, 210, 491);                                                      // its index, 9pt lower
    BOX4(&g, 240, 499, 248, 491);                                                      // and another
    PdfGlyphRowList rows = rows_of(&g, 0);
    const PdfGlyphRow *eq = NULL;
    int flagged = 0;
    for (size_t i = 0; i < rows.len; ++i) {
        const PdfGlyphRow *r = &rows.items[i];
        if (!r->display_math) continue;
        ++flagged;
        eq = r;
    }
    CHECK(flagged == 1);
    CHECK(eq != NULL && eq->glyphs.len == 11);  // the indices folded in with it
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&g);
}

// The same vertical structure, but running margin to margin as prose
// does: ordinary text with inline maths in it, which the caret must
// keep. This is the case the measure test exists for.
static void TestGlyphRowsKeepProseWithInlineMath(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    for (int line = 0; line < 6; ++line) {
        const double y = 600.0 - line * 13;
        for (int i = 0; i < 10; ++i) BOX4(&g, 70.0 + i * 36, y + 10, 106.0 + i * 36, y);
    }
    for (int i = 0; i < 10; ++i) BOX4(&g, 70.0 + i * 36, 510, 106.0 + i * 36, 500);  // full measure
    BOX4(&g, 200, 512, 212, 498);
    BOX4(&g, 202, 499, 210, 491);
    BOX4(&g, 240, 499, 248, 491);
    PdfGlyphRowList rows = rows_of(&g, 0);
    for (size_t i = 0; i < rows.len; ++i) CHECK(!rows.items[i].display_math);
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&g);
}

static void TestGlyphRowsEmptyInput(void) {
    PdfTextBoxList none = {NULL, 0, 0};
    PdfGlyphRowList rows = rows_of(&none, 0);
    CHECK(rows.len == 0);
    pdf_glyph_row_list_free(&rows);
}

// --- pdf_text_join_glyphs: a selection as copyable, quotable text -----------
//
// Same 10pt geometry as the row tests above: boxes 10 high, body lines
// 13pt apart, a word gap anything wider than 2.5pt.

// Builds one line of glyphs left to right, each `w` wide with `gap`
// between them, so a test says what it means rather than counting
// coordinates.
static void PushWordWG(PdfTextBoxList *g, const char *text, double x, double y, double w, double gap) {
    for (const char *c = text; *c; ++c) {
        // One box per BYTE would split a multi-byte character, so the
        // caller passes whole pieces instead; this is the ASCII path.
        char one[2] = {*c, '\0'};
        Box(g, x, y + 10, x + w, y, one, "");
        x += w + gap;
    }
}
static void PushWord(PdfTextBoxList *g, const char *text, double x, double y) { PushWordWG(g, text, x, y, 5, 0); }

static void TestJoinGlyphTextWordsAndGaps(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    PushWord(&g, "one", 0, 500);     // x 0..15
    PushWord(&g, "two", 20, 500);    // 5pt gap -> a word break
    CHECK(join_all_is(&g, "one two"));
    // A gap under a quarter of the glyph height is just letter spacing.
    PdfTextBoxList tight = {NULL, 0, 0};
    PushWord(&tight, "one", 0, 500);
    PushWord(&tight, "two", 17, 500);  // 2pt gap, under 2.5
    CHECK(join_all_is(&tight, "onetwo"));
    pdf_text_box_list_free(&tight);
    pdf_text_box_list_free(&g);
}

static void TestJoinGlyphTextLineBreak(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    PushWord(&g, "one", 0, 500);
    PushWord(&g, "two", 0, 487);  // next line down
    CHECK(join_all_is(&g, "one\ntwo"));
    pdf_text_box_list_free(&g);
}

// A word broken over a line end is put back together -- the single
// biggest difference between a quotable passage and raw extraction.
static void TestJoinGlyphTextRejoinsHyphenatedWord(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    PushWord(&g, "dia-", 0, 500);
    PushWord(&g, "gram", 0, 487);
    CHECK(join_all_is(&g, "diagram"));
    // A real hyphenated compound keeps its hyphen: the next line starts
    // upper-case, so it was not a break mid-word.
    PdfTextBoxList compound = {NULL, 0, 0};
    PushWord(&compound, "Anglo-", 0, 500);
    PushWord(&compound, "Saxon", 0, 487);
    CHECK(join_all_is(&compound, "Anglo-\nSaxon"));
    pdf_text_box_list_free(&compound);
    pdf_text_box_list_free(&g);
}

static void TestJoinGlyphTextExpandsLigatures(void) {
    CHECK(expand_is("signi\xEF\xAC\x81" "es", "signifies"));
    CHECK(expand_is("su\xEF\xAC\x83" "cient", "sufficient"));
    CHECK(expand_is("plain", "plain"));
    PdfTextBoxList g = {NULL, 0, 0};
    Box(&g, 0, 510, 5, 500, "\xEF\xAC\x81", "");  // a single "fi" glyph
    Box(&g, 5, 510, 10, 500, "n", "");
    CHECK(join_all_is(&g, "fin"));
    pdf_text_box_list_free(&g);
}

// /ActualText replaces the glyphs of its whole sequence, once -- every
// glyph in the run carries the same string.
static void TestJoinGlyphTextActualTextReadOnce(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    Box(&g, 0, 510, 5, 500, "1", "one half");
    Box(&g, 5, 510, 10, 500, "/", "one half");
    Box(&g, 10, 510, 15, 500, "2", "one half");
    CHECK(join_all_is(&g, "one half"));
    pdf_text_box_list_free(&g);
}

// Only the glyphs asked for, in the order asked for: a visual selection
// hands over row-ordered indices that need not be contiguous.
static void TestJoinGlyphTextHonoursIndices(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    PushWord(&g, "abc", 0, 500);
    static const int bc[] = {1, 2};
    CHECK(join_is(&g, bc, 2, "bc"));
    CHECK(join_is(&g, NULL, 0, ""));
    // Out-of-range indices are skipped, not read past the end.
    static const int oob[] = {-1, 0, 99};
    CHECK(join_is(&g, oob, 3, "a"));
    pdf_text_box_list_free(&g);
}

static void TestEndsWithLetterHyphen(void) {
    CHECK(pdf_text_ends_with_letter_hyphen(SV_LIT("dia-")));
    CHECK(!pdf_text_ends_with_letter_hyphen(SV_LIT("dia")));
    CHECK(!pdf_text_ends_with_letter_hyphen(SV_LIT("-")));
    CHECK(!pdf_text_ends_with_letter_hyphen(SV_LIT("")));
    CHECK(!pdf_text_ends_with_letter_hyphen(SV_LIT("2-")));  // a number, not a broken word
}

// pdf_text_selection_range is what both the drawn quads and the copied text
// are built from, so they can never disagree about what is selected.
static void TestSelectionGlyphRangeMatchesRects(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    PushWordWG(&g, "abcd", 0, 500, 10, 0);
    PdfTextIndices range = selection_range(&g, 12, 505, 35, 505);
    CHECK(range.len == 3);
    CHECK(range.items[0] == 1 && range.items[range.len - 1] == 3);
    CHECK(join_is(&g, range.items, range.len, "bcd"));
    PdfTextBoxList none = {NULL, 0, 0};
    PdfTextIndices empty = selection_range(&none, 0, 0, 1, 1);
    CHECK(empty.len == 0);
    free(empty.items);
    free(range.items);
    pdf_text_box_list_free(&g);
}

// An /ActualText span is honoured when it is a plausible replacement
// for its glyphs, and ignored when it is not.
//
// The case that matters: real tagged-PDF producers wrap a whole list
// item -- marker and body together -- in one marked-content sequence
// whose /ActualText is just the bullet. Taking that at its word erases
// the item, which is where "I highlighted a bulleted item and the model
// only knew it was bulleted" came from. poppler erases it too.
static void TestJoinGlyphTextIgnoresImplausibleActualText(void) {
    // Twelve glyphs of real text, all claiming an /ActualText of one
    // bullet character. The bullet is a label, not a transcription.
    PdfTextBoxList g = {NULL, 0, 0};
    static const char *const words[] = {"Se", "cond", " ", "item", " ", "body", " ", "text", " ", "in", "a", "span"};
    double x = 0;
    for (size_t i = 0; i < COUNT(words); ++i) {
        Box(&g, x, 100, x + 10, 90, words[i], "·");
        x += 10;
    }
    static const int all12[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    Str out = STR_INIT;
    pdf_text_join_glyphs(g.items, g.len, all12, 12, &out);
    // The glyphs' own text survives; the bullet does not stand in for it.
    CHECK(sv_find(str_view(&out), SV_LIT("Second"), 0) != SV_NPOS);
    CHECK(sv_find(str_view(&out), SV_LIT("span"), 0) != SV_NPOS);
    // ...and that holds for the last glyph of the span too: deciding per
    // glyph rather than per span made the tail look short and honoured
    // it, turning the final word back into the bullet.
    CHECK(out.len > 20);
    str_free(&out);

    // A short span, which is what /ActualText is actually for (a
    // ligature, a decorative glyph), is still honoured -- same contract
    // TestJoinGlyphTextActualTextReadOnce asserts.
    PdfTextBoxList lig = {NULL, 0, 0};
    Box(&lig, 0, 100, 10, 90, "1", "one half");
    Box(&lig, 10, 100, 20, 90, "/", "one half");
    Box(&lig, 20, 100, 30, 90, "2", "one half");
    static const int idx3[] = {0, 1, 2};
    CHECK(join_is(&lig, idx3, 3, "one half"));
    pdf_text_box_list_free(&lig);
    pdf_text_box_list_free(&g);
}

// A drag must select what was dragged over, not whatever the producer
// emitted in between.
//
// The failing case, which is the normal case on a typeset page: the
// content stream emits the body text first and the running header
// afterwards, so the header's glyphs have HIGHER indices than body text
// below them on the page. Taking the contiguous run of indices between
// two points in the body therefore swept the header in -- on one real
// book, 451 of 485 pages order their content this way.
static void TestSelectionGlyphRangeIsVisualNotStreamOrder(void) {
    // Two body lines (emitted first), then a header ABOVE them on the
    // page (emitted last, so highest indices).
    PdfTextBoxList g = {NULL, 0, 0};
    // Body line 1 at y[90,100]: indices 0..3
    for (int i = 0; i < 4; ++i) {
        char one[2] = {(char)('a' + i), '\0'};
        Box(&g, 70 + i * 10, 100, 80 + i * 10, 90, one, NULL);
    }
    // Body line 2 at y[70,80]: indices 4..7
    for (int i = 0; i < 4; ++i) {
        char one[2] = {(char)('e' + i), '\0'};
        Box(&g, 70 + i * 10, 80, 80 + i * 10, 70, one, NULL);
    }
    // The running header at y[130,140] -- above both, emitted last:
    // indices 8..11.
    for (int i = 0; i < 4; ++i) Box(&g, 70 + i * 10, 140, 80 + i * 10, 130, "H", NULL);

    // Drag from the first body glyph to the last one. In stream order
    // that is 0..7 and happens to be right; the header is outside.
    PdfTextIndices r = selection_range(&g, 72, 95, 112, 75);
    CHECK(r.len == 8);
    for (size_t i = 0; i < r.len; ++i) CHECK(r.items[i] < 8);  // no header
    free(r.items);

    // Now the case that used to break: drag from the HEADER down into
    // the body. Visually that covers the header and body line 1; in
    // stream order the indices run 0..11, which is the whole page.
    r = selection_range(&g, 72, 135, 112, 95);
    CHECK(r.len != 0);
    // Every selected glyph must be one a reader dragged over: the
    // header, or body line 1. Body line 2 sits below the drag's end.
    for (size_t i = 0; i < r.len; ++i) {
        const PdfTextBox *b = &g.items[(size_t)r.items[i]];
        CHECK(b->bottom >= 90.0);  // header (130) or body line 1 (90)
    }
    // ...and it really did include both of those rows, so this is not
    // passing by selecting nothing.
    bool saw_header = false, saw_body = false;
    for (size_t i = 0; i < r.len; ++i) {
        if (g.items[(size_t)r.items[i]].bottom > 120) saw_header = true;
        if (g.items[(size_t)r.items[i]].bottom < 120) saw_body = true;
    }
    CHECK(saw_header && saw_body);
    free(r.items);
    pdf_text_box_list_free(&g);
}

// --- intra-row glyph order, and joining a row as one line -----------
//
// The defect these cover: a row holding more than one baseline used to
// be sorted purely by x, interleaving the baselines, and the text
// assembled from that order broke a line wherever the vertical position
// jumped. A real thesis page's "lim" with its own limit beneath came out
// as "∆ / li / t / m / →0" -- five lines for one operator.

// "lim" on the main baseline with "dt" centred underneath it, the shape
// of \lim_{\Delta t \to 0}. Sorted by x the two baselines interleave;
// the row must instead read as the operator followed by its limit.
static void TestGlyphRowsOrderLimitAfterItsOperator(void) {
    // Geometry copied from pdflatex's own output for \lim_{\Delta t \to 0}
    // (test/pdf_fixtures/display_math.pdf), rounded: the operator on a
    // 10.36-high baseline at y=339.42, the limit 6.68 below it at 7.57
    // high, and -- the part that matters -- the limit CENTRED under the
    // operator, so it starts to the left of "l" and ends to the right of
    // "m". Invented geometry would not reproduce either the fold that
    // puts them in one row or the x overlap that marks the limit as a
    // separate structure.
    PdfTextBoxList g = {NULL, 0, 0};
    Box(&g, 225.68, 349.78, 228.71, 339.42, "l", NULL);
    Box(&g, 228.71, 349.78, 231.74, 339.42, "i", NULL);
    Box(&g, 231.74, 349.78, 240.83, 339.42, "m", NULL);
    Box(&g, 221.85, 340.31, 228.91, 332.74, "d", NULL);
    Box(&g, 228.91, 340.31, 244.67, 332.74, "t", NULL);
    PdfGlyphRowList rows = rows_of(&g, 0);
    CHECK(rows.len == 1);
    // The three main-baseline glyphs come first, in x order, then the
    // limit's own two -- not d,l,i,t,m as x order alone would give.
    const PdfTextIndices *r0 = &rows.items[0].glyphs;
    CHECK(r0->len == 5);
    CHECK(r0->items[0] == 0 && r0->items[1] == 1 && r0->items[2] == 2);
    CHECK(r0->items[3] == 3 && r0->items[4] == 4);
    // And the row reads as one line: the operator, then its limit as a
    // separate word, with no line break anywhere.
    Str line = join_row(&g, r0->items, r0->len, 0);
    CHECK(sv_find_char(str_view(&line), '\n', 0) == SV_NPOS);
    CHECK(sv_eq_cstr(str_view(&line), "lim dt"));
    str_free(&line);
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&g);
}

// An inline subscript must NOT be split off: "x_i" is the single word
// "xi", which is how poppler reads it too. The separating rule is how
// far below the baseline the satellite sits -- a displayed limit a full
// glyph height, an inline subscript about a third of one.
static void TestJoinGlyphRowTextKeepsInlineSubscriptAttached(void) {
    // Again pdflatex's own geometry, from the "S_t" in the same fixture:
    // the base 10.36 high on its baseline, the subscript 7.57 high and
    // only 1.10 below it, sitting immediately to the right of the base
    // rather than under it.
    PdfTextBoxList g = {NULL, 0, 0};
    Box(&g, 263.64, 349.78, 270.33, 339.42, "x", NULL);
    Box(&g, 270.32, 345.89, 273.38, 338.32, "i", NULL);
    PdfGlyphRowList rows = rows_of(&g, 0);
    CHECK(rows.len == 1);
    CHECK(join_row_is(&g, rows.items[0].glyphs.items, rows.items[0].glyphs.len, 0, "xi"));
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&g);
}

// A row is one line however many baselines it holds, so joining one
// never emits a newline -- that is the whole difference from
// pdf_text_join_glyphs, which has to guess.
static void TestJoinGlyphRowTextNeverBreaksALine(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    Box(&g, 0, 100, 10, 90, "a", NULL), Box(&g, 10, 84, 20, 76, "b", NULL), Box(&g, 20, 100, 30, 90, "c", NULL);
    static const int idx[] = {0, 1, 2};
    Str line = join_row(&g, idx, 3, 0);
    CHECK(sv_find_char(str_view(&line), '\n', 0) == SV_NPOS);
    str_free(&line);
    pdf_text_box_list_free(&g);
}

// pdf_text_join_rows puts exactly one newline between rows, and rejoins a
// word broken over a row end.
static void TestJoinGlyphRowsSeparatesRowsAndRejoinsHyphen(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    Box(&g, 0, 100, 10, 90, "dia", NULL), Box(&g, 10, 100, 20, 90, "-", NULL);   // row 0: "dia-"
    Box(&g, 0, 80, 10, 70, "gram", NULL);                                      // row 1: "gram"
    Box(&g, 0, 60, 10, 50, "Next", NULL);                                      // row 2
    int row0[] = {0, 1}, row1[] = {2}, row2[] = {3};
    const PdfTextIndices rows[] = {{row0, 2, 2}, {row1, 1, 1}, {row2, 1, 1}};
    Str joined = STR_INIT;
    pdf_text_join_rows(g.items, g.len, rows, 3, 0, &joined);
    CHECK(sv_eq_cstr(str_view(&joined), "diagram\nNext"));
    str_free(&joined);
    pdf_text_box_list_free(&g);
}

// An accent drawn over a letter becomes one character with it.
//
// A font built without precomposed glyphs -- one Type 1 program holding
// `e` and `acute` and no `eacute` at all -- draws the accent as its own
// glyph positioned over the letter. Read glyph by glyph that is
// "FRE´DE´RIC": not a word any search will find, and not what a
// reader copying the name wants.
static void TestJoinGlyphRowTextComposesAccents(void) {
    // Geometry from a real page: the acute sits inside the E's own
    // horizontal span and about 2pt higher. Note the accent is EMITTED
    // first in the content stream, so after the left-to-right sort it
    // lands just after its base.
    PdfTextBoxList g = {NULL, 0, 0};
    Box(&g, 161.12, 720.41, 166.64, 712.84, "F", NULL);
    Box(&g, 166.64, 720.41, 172.88, 712.84, "R", NULL);
    Box(&g, 172.87, 720.41, 178.63, 712.84, "E", NULL);
    Box(&g, 173.63, 722.43, 177.86, 714.86, "´", NULL);
    Box(&g, 178.63, 720.41, 185.09, 712.84, "D", NULL);
    PdfGlyphRowList rows = rows_of(&g, 0);
    CHECK(rows.len == 1);
    CHECK(join_row_is(&g, rows.items[0].glyphs.items, rows.items[0].glyphs.len, 0, "FRÉD"));

    // A quote or prime that merely FOLLOWS a letter, sitting beside it
    // rather than over it, must be left alone.
    PdfTextBoxList q = {NULL, 0, 0};
    Box(&q, 100, 110, 108, 100, "q", NULL);
    Box(&q, 108, 112, 112, 104, "´", NULL);  // beyond the q's right edge
    PdfGlyphRowList qrows = rows_of(&q, 0);
    CHECK(join_row_is(&q, qrows.items[0].glyphs.items, qrows.items[0].glyphs.len, 0, "q´"));

    // A pair with no single-character form stays as it was.
    PdfTextBoxList z = {NULL, 0, 0};
    Box(&z, 100, 110, 108, 100, "q", NULL);
    Box(&z, 101, 112, 107, 104, "´", NULL);  // over it, but there is no q-acute
    PdfGlyphRowList zrows = rows_of(&z, 0);
    CHECK(join_row_is(&z, zrows.items[0].glyphs.items, zrows.items[0].glyphs.len, 0, "q´"));
    pdf_glyph_row_list_free(&zrows);
    pdf_glyph_row_list_free(&qrows);
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&z);
    pdf_text_box_list_free(&q);
    pdf_text_box_list_free(&g);
}

// Character-sized boxes for one list row starting at `left`: the marker
// glyph, a real gap, then one 5pt glyph per byte of `rest`. The row's
// glyph indices go to `*row` (freed by the caller).
static void row_at(PdfTextBoxList *g, double left, double bottom, const char *first, const char *rest,
                   PdfTextIndices *row) {
    const int start = (int)g->len;
    Box(g, left, bottom + 10, left + 8, bottom, first, NULL);
    double x = left + 16;  // a real gap after the marker
    for (const char *ch = rest; *ch; ++ch) {
        char one[2] = {*ch, '\0'};
        Box(g, x, bottom + 10, x + 5, bottom, one, NULL);
        x += 5;
    }
    row->items = NULL;
    row->len = row->cap = 0;
    for (int i = start; i < (int)g->len; ++i) array_push(row, i);
}

// A nested list keeps its nesting when copied out.
//
// Which item sits under which is the structure of a list, and it is
// carried only by the indentation. A paragraph's own first-line indent
// is NOT structure, so it must not be reproduced -- otherwise ordinary
// prose comes out with stray spaces down its left edge.
static void TestJoinGlyphRowsKeepsListIndentation(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    // Character-sized boxes, not one wide box holding a whole phrase:
    // the word-gap unit is the larger of the glyphs' height and width,
    // so a single 50pt-wide "glyph" would set the threshold far above
    // any real gap and nothing would ever be spaced.
    // Two outer items at x=70, one nested at x=90 (just over one step
    // for 10pt text), and an indented paragraph line that is not a list.
    PdfTextIndices rows[4];
    row_at(&g, 70, 200, "•", "outer one", &rows[0]);
    row_at(&g, 90, 185, "–", "nested", &rows[1]);
    row_at(&g, 70, 170, "•", "outer two", &rows[2]);
    row_at(&g, 90, 155, "Indented", "prose line", &rows[3]);

    Str out = STR_INIT;
    pdf_text_join_rows(g.items, g.len, rows, 4, 0, &out);
    CHECK(sv_find(str_view(&out), SV_LIT("• outer one\n"), 0) != SV_NPOS);
    // The nested item is indented...
    CHECK(sv_find(str_view(&out), SV_LIT("\n  – nested\n"), 0) != SV_NPOS);
    // ...the outer ones are not...
    CHECK(sv_find(str_view(&out), SV_LIT("\n• outer two\n"), 0) != SV_NPOS);
    // ...and the indented prose line is left alone, marker-less.
    CHECK(sv_find(str_view(&out), SV_LIT("\nIndented prose line"), 0) != SV_NPOS);
    str_free(&out);
    for (int i = 0; i < 4; ++i) free(rows[i].items);
    pdf_text_box_list_free(&g);
}

// A font that reports a nonsense glyph height must not have every
// letter spaced apart.
//
// The word-gap test needs the em, and the glyph box's height normally
// is it. A Type 3 font defines its glyph space with /FontMatrix rather
// than the usual 1/1000 em, which the vertical estimate does not
// account for: one real book's glyphs measured 5.5pt wide and 0.114pt
// tall, putting the threshold at 0.023pt so the ordinary 0.24pt gap
// between two letters read as a word break -- "number" came out as
// "numb er", "code" as "co de".
static void TestJoinGlyphRowTextSurvivesDegenerateHeights(void) {
    // Geometry straight off that page: real widths, collapsed heights,
    // and the inter-letter gaps it actually had.
    PdfTextBoxList g = {NULL, 0, 0};
    Box(&g, 111.120, 0.114, 116.640, 0.0, "n", NULL);
    Box(&g, 116.400, 0.114, 121.920, 0.0, "u", NULL);
    Box(&g, 121.920, 0.114, 130.200, 0.0, "m", NULL);
    Box(&g, 129.960, 0.114, 135.480, 0.0, "b", NULL);
    Box(&g, 135.720, 0.114, 140.160, 0.0, "e", NULL);   // the 0.24pt gap that split it
    Box(&g, 140.160, 0.114, 144.120, 0.0, "r", NULL);
    int all[6];
    for (int i = 0; i < (int)g.len; ++i) all[i] = i;
    CHECK(join_row_is(&g, all, g.len, 0, "number"));

    // A genuine word space in the same font -- several points, far wider
    // than any letter gap -- must still register.
    PdfTextBoxList two = {NULL, 0, 0};
    Box(&two, 100.0, 0.114, 105.5, 0.0, "a", NULL);
    Box(&two, 112.0, 0.114, 117.5, 0.0, "b", NULL);  // 6.5pt apart
    static const int ab[] = {0, 1};
    CHECK(join_row_is(&two, ab, 2, 0, "a b"));
    pdf_text_box_list_free(&two);
    pdf_text_box_list_free(&g);
}

// --- rotated pages ---------------------------------------------------
//
// Glyph boxes stay in the page's unrotated point space, because
// annotation quads round-trip through it. On a /Rotate 90 page that
// means text advances along the axis the row grouper would otherwise
// take for the line-advance axis, and a landscape page came back one
// character per line. pdf_text_page_rows is told the rotation instead.
static void TestGlyphRowsHandleRotatedPage(void) {
    // A /Rotate 90 page: in unrotated point space the line advances
    // along +y at a constant x, and successive lines step along +x.
    // Two lines of three glyphs each.
    PdfTextBoxList g = {NULL, 0, 0};
    // line 1 at x[100,114], advancing y 200->230
    Box(&g, 100, 210, 114, 200, "A", NULL), Box(&g, 100, 220, 114, 210, "B", NULL), Box(&g, 100, 230, 114, 220, "C", NULL);
    // line 2 at x[120,134], same y range
    Box(&g, 120, 210, 134, 200, "D", NULL), Box(&g, 120, 220, 134, 210, "E", NULL), Box(&g, 120, 230, 134, 220, "F", NULL);
    // Told the page is upright, the grouper buckets by `bottom` -- the
    // axis text advances along here -- and gets this wrong.
    PdfGlyphRowList upright = rows_of(&g, 0);
    CHECK(upright.len == 3);  // one "row" per advance step: the bug

    // Told the truth, it finds the two real lines, each reading A,B,C.
    PdfGlyphRowList rows = rows_of(&g, 90);
    CHECK(rows.len == 2);
    CHECK(rows.items[0].glyphs.len == 3 && rows.items[1].glyphs.len == 3);
    CHECK(join_row_is(&g, rows.items[0].glyphs.items, rows.items[0].glyphs.len, 90, "ABC"));
    CHECK(join_row_is(&g, rows.items[1].glyphs.items, rows.items[1].glyphs.len, 90, "DEF"));
    // Row extents come back in the caller's own (unrotated) space.
    CHECK(rows.items[0].top == 230 && rows.items[0].bottom == 200);
    pdf_glyph_row_list_free(&rows);
    pdf_glyph_row_list_free(&upright);
    pdf_text_box_list_free(&g);
}

// --- pdf_text_page_rows on a two-column page ---
//
// 10pt text. Left column x 70..290, right column x 310..530 (a 20pt
// gutter); each column line is 11 glyphs 20pt apart. Lines 13pt apart.

// One column line: 11 glyphs from x0, baseline `base`.
static void AddColumnLine(PdfTextBoxList *g, double x0, double base) {
    for (int i = 0; i < 11; ++i) BOX4(g, x0 + i * 20, base + 10, x0 + i * 20 + 18, base);
}

static bool RowWithin(const PdfTextBoxList *g, const PdfGlyphRow *r, double lo, double hi) {
    for (size_t k = 0; k < r->glyphs.len; k++) {
        const PdfTextBox *b = &g->items[r->glyphs.items[k]];
        if (b->left < lo || b->right > hi) return false;
    }
    return true;
}

// The two columns share baselines, emitted line by line across the page
// (left line, then the right line beside it) -- the content-stream order
// that welded them into one row each. Rows must come back as the whole
// left column, top to bottom, then the whole right column.
static void TestGlyphRowsReadTwoColumnsInOrder(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    for (int l = 0; l < 10; ++l) {
        AddColumnLine(&g, 70, 700 - l * 13);
        AddColumnLine(&g, 310, 700 - l * 13);
    }
    PdfGlyphRowList rows = rows_of(&g, 0);
    CHECK(rows.len == 20);
    for (size_t i = 0; i < rows.len; ++i) {
        CHECK(rows.items[i].glyphs.len == 11);
        if (i < 10) CHECK(RowWithin(&g, &rows.items[i], 70, 290));
        else CHECK(RowWithin(&g, &rows.items[i], 310, 530));
    }
    CHECK(rows.items[0].top == 710 && rows.items[9].top == 710 - 9 * 13);    // left column, top to bottom
    CHECK(rows.items[10].top == 710 && rows.items[19].top == 710 - 9 * 13);  // then the right one
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&g);
}

// The right column's baselines sit 4pt off the left's (a heading at the
// top of one column does that). Close enough that grouping by baseline
// would fold one into the other; they still must not mix.
static void TestGlyphRowsTwoColumnsWithOffsetBaselines(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    for (int l = 0; l < 10; ++l) AddColumnLine(&g, 70, 700 - l * 13);
    for (int l = 0; l < 10; ++l) AddColumnLine(&g, 310, 696 - l * 13);
    PdfGlyphRowList rows = rows_of(&g, 0);
    CHECK(rows.len == 20);
    for (size_t i = 0; i < rows.len; ++i) {
        CHECK(rows.items[i].glyphs.len == 11);
        CHECK(RowWithin(&g, &rows.items[i], i < 10 ? 70 : 310, i < 10 ? 290 : 530));
    }
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&g);
}

// A running header across both columns comes first, the centred page
// number last -- not spliced into either column.
static void TestGlyphRowsTwoColumnsWithHeaderAndFooter(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    for (int l = 0; l < 10; ++l) {
        AddColumnLine(&g, 70, 700 - l * 13);
        AddColumnLine(&g, 310, 700 - l * 13);
    }
    const size_t header = g.len;
    for (int i = 0; i < 23; ++i) BOX4(&g, 70.0 + i * 20, 750, 88.0 + i * 20, 740);  // 70..528
    const size_t footer = g.len;
    BOX4(&g, 294, 560, 300, 550);  // "1" of a page number centred on the gutter
    BOX4(&g, 300, 560, 306, 550);  // "2"
    PdfGlyphRowList rows = rows_of(&g, 0);
    CHECK(rows.len == 22);
    CHECK(rows.items[0].glyphs.len == 23);
    CHECK(rows.items[0].glyphs.items[0] == (int)header);
    CHECK(array_last(&rows).glyphs.len == 2);
    CHECK(array_last(&rows).glyphs.items[0] == (int)footer);
    for (size_t i = 1; i + 1 < rows.len; ++i) CHECK(rows.items[i].glyphs.len == 11);
    CHECK(RowWithin(&g, &rows.items[1], 70, 290) && RowWithin(&g, &rows.items[11], 310, 530));
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&g);
}

// LaTeX's default gutter is 10pt -- one text height, not much wider
// than a loose word space. Still two columns.
static void TestGlyphRowsNarrowGutter(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    for (int l = 0; l < 10; ++l) {
        AddColumnLine(&g, 70, 700 - l * 13);   // ends at 288
        AddColumnLine(&g, 296, 700 - l * 13);  // starts 8pt later
    }
    PdfGlyphRowList rows = rows_of(&g, 0);
    CHECK(rows.len == 20);
    CHECK(RowWithin(&g, &rows.items[0], 70, 290) && RowWithin(&g, &rows.items[10], 296, 520));
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&g);
}

// A single-column page is left alone: full-measure prose interleaved
// with short centred equations whose numbers sit at the right margin --
// lines stopping short of the middle, but nothing starting after it.
static void TestGlyphRowsSingleColumnNotSplit(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    double base = 700;
    for (int k = 0; k < 6; ++k) {
        for (int i = 0; i < 20; ++i) BOX4(&g, 70.0 + i * 16, base + 10, 84.0 + i * 16, base);  // prose to 388
        base -= 20;
        for (int i = 0; i < 5; ++i) BOX4(&g, 250.0 + i * 12, base + 10, 260.0 + i * 12, base);  // equation
        BOX4(&g, 520, base + 10, 530, base);  // its number
        base -= 20;
    }
    PdfGlyphRowList rows = rows_of(&g, 0);
    CHECK(rows.len == 12);
    for (size_t i = 0; i < rows.len; ++i) CHECK(rows.items[i].glyphs.len == (i % 2 == 0 ? 20u : 6u));
    for (size_t i = 1; i < rows.len; ++i) CHECK(rows.items[i].top < rows.items[i - 1].top);
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&g);
}

// A glyph the font gives no advance starts exactly where the next one
// does; ties on x keep content-stream order ("RPM", not "PRM").
static void TestGlyphRowsZeroWidthGlyphKeepsStreamOrder(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    for (int i = 0; i < 6; ++i) BOX4(&g, 70.0 + i * 10, 710, 78.0 + i * 10, 700);
    Box(&g, 130, 710, 130, 700, "R", NULL);  // zero width
    Box(&g, 130, 710, 136, 700, "P", NULL);
    Box(&g, 136, 710, 144, 700, "M", NULL);
    for (int rep = 0; rep < 20; ++rep) {
        PdfGlyphRowList rows = rows_of(&g, 0);
        CHECK(rows.len == 1);
        CHECK(rows.items[0].glyphs.items[6] == 6 && rows.items[0].glyphs.items[7] == 7);
        pdf_glyph_row_list_free(&rows);
    }
    pdf_text_box_list_free(&g);
}

// --- character-level fixes from the NixOS paper ---

// One word of single-character glyphs from `*x`, 6pt each, then a 3pt
// word space.
static void AddWord(PdfTextBoxList *g, double *x, const char *w, double base) {
    for (const char *c = w; *c; ++c) {
        const char s[2] = {*c, '\0'};
        Box(g, *x, base + 10, *x + 6, base, s, NULL);
        *x += 6;
    }
    *x += 3;  // a word space
}

// "deriva-" / "tions. A derivation ..." is one word: the second row is
// not a list item ("tions." is not a marker), so it is neither indented
// nor kept apart from the hyphenated word it completes.
static void TestJoinGlyphRowsHyphenatedWordEndingSentence(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    double x = 70;
    AddWord(&g, &x, "called", 700);
    AddWord(&g, &x, "deriva-", 700);
    x = 100;  // the next row starts further right than the first
    AddWord(&g, &x, "tions.", 687);
    AddWord(&g, &x, "A", 687);
    int row0[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}, row1[] = {13, 14, 15, 16, 17, 18, 19};
    const PdfTextIndices rows[] = {{row0, COUNT(row0), COUNT(row0)}, {row1, COUNT(row1), COUNT(row1)}};
    Str out = STR_INIT;
    pdf_text_join_rows(g.items, g.len, rows, 2, 0, &out);
    CHECK(sv_eq_cstr(str_view(&out), "called derivations. A"));
    str_free(&out);
    pdf_text_box_list_free(&g);
}

// A tightly justified space -- 0.17 of the glyph box -- is still a space.
static void TestJoinGlyphRowTextTightSpace(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    Box(&g, 70, 710, 75, 700, "i", NULL), Box(&g, 75, 710, 80, 700, "s", NULL);
    Box(&g, 81.7, 710, 86.7, 700, "d", NULL), Box(&g, 86.7, 710, 91.7, 700, "o", NULL);
    const int idx[] = {0, 1, 2, 3};
    CHECK(join_row_is(&g, idx, 4, 0, "is do"));
    pdf_text_box_list_free(&g);
}

// A footnote's superscript number leads its footnote: "1 Revision",
// not "R 1 evision".
static void TestGlyphRowsFootnoteMarkLeads(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    Box(&g, 70, 714, 73, 707, "1", NULL);  // superscript, script size
    const char *word = "Revision";
    for (int i = 0; word[i]; ++i) {
        const char s[2] = {word[i], '\0'};
        Box(&g, 74.0 + i * 6, 710, 80.0 + i * 6, 700, s, NULL);
    }
    PdfGlyphRowList rows = rows_of(&g, 0);
    CHECK(rows.len == 1);
    CHECK(join_row_is(&g, rows.items[0].glyphs.items, rows.items[0].glyphs.len, 0, "1Revision"));
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&g);
}

// A combining mark (\vec's arrow, U+20D7) drawn over the letter after it
// in x follows that letter: "{x⃗}", not "{⃗x}".
static void TestGlyphRowsCombiningMarkFollowsBase(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    Box(&g, 100, 710, 105, 700, "{", NULL), Box(&g, 104.2, 710, 108.8, 700, "⃗", NULL);
    Box(&g, 105, 710, 109.3, 700, "x", NULL), Box(&g, 109.3, 710, 114, 700, "}", NULL);
    PdfGlyphRowList rows = rows_of(&g, 0);
    CHECK(rows.len == 1);
    CHECK(join_row_is(&g, rows.items[0].glyphs.items, rows.items[0].glyphs.len, 0, "{x⃗}"));
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&g);
}

// One run of single-character glyphs `w` from x0, each `adv` wide and
// `h` tall, on baseline `base`.
static void AddRun(PdfTextBoxList *g, const char *w, double x0, double base, double adv, double h) {
    for (size_t i = 0; w[i]; ++i) {
        const char s[2] = {w[i], '\0'};
        Box(g, x0 + (double)i * adv, base + h, x0 + (double)i * adv + adv, base, s, NULL);
    }
}

// An inference rule: premise, its label centred between the lines far to
// the right, conclusion. Three rows -- the label must not bridge premise
// and conclusion into one row, nor swallow the premise when it has more
// glyphs than it.
static void TestGlyphRowsInferenceRuleStaysApart(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    AddRun(&g, "x=e:bb~x>b", 94, 501.4, 5, 8.5);        // premise, 10 glyphs
    AddRun(&g, "(matchnonempty)", 189, 495.6, 5, 8.5);  // label, 15 glyphs, 5.8pt below
    AddRun(&g, "b~x,x>x=e;b", 98, 487.7, 5, 8.5);       // conclusion, 7.9pt below the label
    // Plenty of ordinary text elsewhere, so the page's text height is 8.5.
    for (int l = 0; l < 6; ++l) AddRun(&g, "ordinary text line here", 70, 400 - l * 12, 5, 8.5);
    PdfGlyphRowList rows = rows_of(&g, 0);
    CHECK(rows.len == 9);
    CHECK(join_row_is(&g, rows.items[0].glyphs.items, rows.items[0].glyphs.len, 0, "x=e:bb~x>b"));
    CHECK(join_row_is(&g, rows.items[1].glyphs.items, rows.items[1].glyphs.len, 0, "(matchnonempty)"));
    CHECK(join_row_is(&g, rows.items[2].glyphs.items, rows.items[2].glyphs.len, 0, "b~x,x>x=e;b"));
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&g);
}

// A short full-size line in a code listing ("};") is a line, not an
// index to fold into the line above.
static void TestGlyphRowsShortCodeLineStaysALine(void) {
    PdfTextBoxList g = {NULL, 0, 0};
    for (int l = 0; l < 6; ++l) AddRun(&g, "ordinary listing line", 70, 700 - l * 9, 4.7, 7.6);
    AddRun(&g, "sha256=\"cfcc\";", 80, 646, 4.7, 7.6);
    AddRun(&g, "};", 75, 637, 4.7, 7.6);
    PdfGlyphRowList rows = rows_of(&g, 0);
    CHECK(rows.len == 8);
    CHECK(join_row_is(&g, array_last(&rows).glyphs.items, array_last(&rows).glyphs.len, 0, "};"));
    pdf_glyph_row_list_free(&rows);
    pdf_text_box_list_free(&g);
}

int main(int argc, char **argv) {
    TestSearchFindsWordCaseInsensitively();
    TestSearchMultiWordQuerySpansWordGap();
    TestSearchNoMatchReturnsEmpty();
    TestSearchLineWrapProducesTwoRects();
    TestSearchAcrossMultiplePages();
    TestSearchIndexContext();
    TestMatchRectsForPageScalesWithPxPerPt();
    TestExtractPageTextContainsShownWords();
    TestSelectionRects();
    TestGlyphRowsAreVisualOrderNotReadingOrder();
    TestGlyphRowsKeepAdjacentTextLinesApart();
    TestGlyphRowsFoldSubscriptIntoItsLine();
    TestGlyphRowsFlagDisplayEquation();
    TestGlyphRowsKeepProseWithInlineMath();
    TestGlyphRowsEmptyInput();
    TestJoinGlyphTextWordsAndGaps();
    TestJoinGlyphTextLineBreak();
    TestJoinGlyphTextRejoinsHyphenatedWord();
    TestJoinGlyphTextExpandsLigatures();
    TestJoinGlyphTextActualTextReadOnce();
    TestJoinGlyphTextHonoursIndices();
    TestEndsWithLetterHyphen();
    TestSelectionGlyphRangeMatchesRects();
    TestGlyphRowsOrderLimitAfterItsOperator();
    TestJoinGlyphRowTextKeepsInlineSubscriptAttached();
    TestJoinGlyphRowTextNeverBreaksALine();
    TestJoinGlyphRowsSeparatesRowsAndRejoinsHyphen();
    TestGlyphRowsHandleRotatedPage();
    TestGlyphRowsReadTwoColumnsInOrder();
    TestGlyphRowsTwoColumnsWithOffsetBaselines();
    TestGlyphRowsTwoColumnsWithHeaderAndFooter();
    TestGlyphRowsNarrowGutter();
    TestGlyphRowsSingleColumnNotSplit();
    TestGlyphRowsZeroWidthGlyphKeepsStreamOrder();
    TestJoinGlyphRowsHyphenatedWordEndingSentence();
    TestJoinGlyphRowTextTightSpace();
    TestGlyphRowsFootnoteMarkLeads();
    TestGlyphRowsCombiningMarkFollowsBase();
    TestGlyphRowsInferenceRuleStaysApart();
    TestGlyphRowsShortCodeLineStaysALine();
    TestJoinGlyphRowTextComposesAccents();
    TestJoinGlyphRowsKeepsListIndentation();
    TestJoinGlyphRowTextSurvivesDegenerateHeights();
    TestJoinGlyphTextIgnoresImplausibleActualText();
    TestSelectionGlyphRangeIsVisualNotStreamOrder();
    printf("pdf_text_test: all checks passed\n");

    for (int i = 1; i < argc; ++i) CheckRealFixture(argv[i]);
    return 0;
}
