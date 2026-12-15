#include "a11y_test_convert.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "a11y_doc.h"
#include "a11y_file.h"
#include "a11y_html.h"
#include "a11y_pdf.h"
#include "base/array.h"
#include "base/fs.h"
#include "base/mem.h"
#include "math_speech.h"
#include "mepml_a11y.h"
#include "pdf_struct.h"
#include "png_codec.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static bool has(const Str *text, const char *part) {
    return sv_find(str_view(text), sv_from_cstr(part), 0) != SV_NPOS;
}

static int issue_line(const A11yDocument *doc, const char *code) {
    A11yIssues issues = {0};
    a11y_check(doc, &issues);
    int line = -2;
    for (size_t i = 0; i < issues.len; ++i) {
        if (!strcmp(issues.items[i].code, code)) {
            line = issues.items[i].line;
            break;
        }
    }
    a11y_issues_free(&issues);
    return line;
}

static bool has_issue(const A11yDocument *doc, const char *code) { return issue_line(doc, code) != -2; }

static A11yNode *node(A11yNode *parent, A11yRole role) {
    A11yNode *result = a11y_node_push(parent);
    result->role = role;
    return result;
}

static A11yNode *with_text(A11yNode *parent, A11yRole role, const char *text) {
    A11yNode *result = node(parent, role);
    str_set(&node(result, A11Y_TEXT)->text, sv_from_cstr(text));
    return result;
}

static void add_text(A11yNode *parent, const char *text) {
    str_set(&node(parent, A11Y_TEXT)->text, sv_from_cstr(text));
}

static void test_model(void) {
    A11yDocument doc;
    a11y_document_init(&doc);
    str_set(&doc.title, SV_LIT("Report"));
    str_set(&doc.lang, SV_LIT("en"));
    with_text(&doc.root, A11Y_HEADING, "Results")->level = 1;
    A11yNode *para = node(&doc.root, A11Y_PARAGRAPH);
    add_text(para, "Take ");
    A11yNode *formula = with_text(para, A11Y_FORMULA, "x^2");
    formula->has_alt = true;
    str_set(&formula->alt, SV_LIT("x squared"));
    add_text(para, " as given.");
    A11yNode *figure = node(&doc.root, A11Y_FIGURE);
    figure->has_alt = true;
    str_set(&figure->alt, SV_LIT("A rising line"));
    A11yNode *decoration = node(&doc.root, A11Y_FIGURE);
    decoration->has_alt = decoration->decorative = true;
    node(&doc.root, A11Y_FIGURE);
    A11yNode *table = node(&doc.root, A11Y_TABLE);
    str_set(&table->summary, SV_LIT("One value"));
    with_text(table, A11Y_CAPTION, "Table 1: Values");
    A11yNode *row = node(table, A11Y_ROW);
    with_text(row, A11Y_HEADER_CELL, "Name");
    with_text(row, A11Y_HEADER_CELL, "Value");
    row = node(table, A11Y_ROW);
    with_text(row, A11Y_CELL, "a");
    with_text(row, A11Y_CELL, "1");
    A11yNode *item = node(node(&doc.root, A11Y_LIST), A11Y_LIST_ITEM);
    with_text(item, A11Y_LABEL, "1.");
    add_text(item, "first");
    A11yNode *inner = node(node(item, A11Y_LIST), A11Y_LIST_ITEM);
    with_text(inner, A11Y_LABEL, "-");
    add_text(inner, "inner");

    Str read = STR_INIT;
    a11y_report(&doc, SV_LIT("read"), &read);
    CHECK(has(&read, "Document: Report\nLanguage: en\n"));
    CHECK(has(&read, "Heading level 1: Results\n"));
    CHECK(has(&read, "Take x squared as given.\n"));
    CHECK(has(&read, "Figure: A rising line\n"));
    CHECK(has(&read, "Figure with no description.\n"));
    size_t count = 0;
    for (size_t i = 0; i < read.len; ++i) count += read.ptr[i] == '\n';
    CHECK(count == 14);
    CHECK(has(&read, "Table: 2 rows, 2 columns. One value\n  Caption: Table 1: Values\n  Columns: Name, Value\n  Row 1: Name: a; Value: 1\n"));
    CHECK(has(&read, "List of 1 item\n  1. first\n    List of 1 item\n      - inner\n"));

    A11yIssues issues = {0};
    a11y_check(&doc, &issues);
    CHECK(issues.len == 1 && !strcmp(issues.items[0].code, "figure-alt") && issues.items[0].severity == A11Y_ERROR);
    a11y_issues_free(&issues);

    A11yDocument poor;
    a11y_document_init(&poor);
    with_text(&poor.root, A11Y_HEADING, "A")->level = 1;
    with_text(&poor.root, A11Y_HEADING, "B")->level = 3;
    with_text(node(node(&poor.root, A11Y_TABLE), A11Y_ROW), A11Y_CELL, "x");
    with_text(&poor.root, A11Y_FORMULA, "a");
    with_text(&poor.root, A11Y_FORMULA, "b");
    node(&poor.root, A11Y_LINK);
    static const char *const codes[] = {
        "doc-title", "doc-lang", "heading-skip", "table-header", "table-summary", "formula-alt", "link-text"
    };
    for (size_t i = 0; i < COUNT(codes); ++i) CHECK(has_issue(&poor, codes[i]));
    a11y_check(&poor, &issues);
    size_t notes = 0;
    for (size_t i = 0; i < issues.len; ++i) notes += !strcmp(issues.items[i].code, "formula-alt");
    CHECK(notes == 1);
    a11y_issues_free(&issues);
    poor.tagged = false;
    CHECK(has_issue(&poor, "doc-untagged"));
    str_clear(&read);
    a11y_report(&poor, SV_LIT("check"), &read);
    CHECK(has(&read, "error: The document has no structure"));
    str_clear(&read);
    a11y_report(&doc, SV_LIT("tree"), &read);
    CHECK(has(&read, "Figure alt=\"A rising line\"") && has(&read, "Figure (decorative)"));

    A11yDocument glyphs;
    a11y_document_init(&glyphs);
    glyphs.spaced = false;
    para = node(&glyphs.root, A11Y_PARAGRAPH);
    add_text(para, "see");
    with_text(para, A11Y_LINK, "here");
    add_text(para, ".");
    str_clear(&read);
    a11y_report(&glyphs, SV_LIT("read"), &read);
    CHECK(has(&read, "see here.\n"));
    str_free(&read);
    a11y_document_free(&glyphs);
    a11y_document_free(&poor);
    a11y_document_free(&doc);
}

static bool speaks(const char *source, const char *expected) {
    Str speech = math_speak(sv_from_cstr(source));
    const bool same = sv_eq_cstr(str_view(&speech), expected);
    str_free(&speech);
    return same;
}

static void parse(const char *const *source, size_t count, MepmlDocument *doc) {
    StrView *lines = xcalloc(count, sizeof(*lines));
    for (size_t i = 0; i < count; ++i) lines[i] = sv_from_cstr(source[i]);
    mepml_document_init(doc);
    mepml_parse(lines, count, false, doc);
    free(lines);
}

static A11yDocument accessible(const char *const *source, size_t count) {
    MepmlDocument parsed;
    parse(source, count, &parsed);
    A11yDocument doc;
    mepml_accessibility(&parsed, &doc);
    mepml_document_free(&parsed);
    return doc;
}

static const char *const a11y_test_sample[] = {
    "//? Title: Accessible sample",
    "//? Lang: en-GB",
    "",
    "> Introduction",
    "",
    "Text with \\(x^2\\)\\alttext(x squared) and a [link|https://example.org].",
    "",
    "$$",
    "\\frac{a}{b}",
    "$$",
    "\\alttext(a over b)",
    "",
    "\\image(plot.png)",
    "\\caption(A plot)",
    "\\alttext(A blue rectangle)",
    "",
    "\\image(rule.png)",
    "\\alttext()",
    "",
    "\\image(plot.png)",
    "",
    "| Name | Value |",
    "|------|-------|",
    "| a    | 1     |",
    "\\caption(Values)",
    "\\alttext(One name and its value)",
    "",
    "- first",
    "  1. nested",
};
static const size_t a11y_test_sample_count = COUNT(a11y_test_sample);

static void test_speech(void) {
    CHECK(speaks("\\hat{\\boldsymbol{\\theta}}_1 = \\frac{a}{b}", "theta hat 1 equals a over b"));
    CHECK(speaks("(\\mathbf{X}^\\top \\mathbf{X})^{-1} \\mathbf{X}^\\top \\mathbf{y}", "the quantity X transpose X, inverse X transpose y"));
    CHECK(speaks("\\sum_{i=1}^{n} \\mathbf{x}_i^2", "the sum from i equals 1 to n of x i squared"));
    CHECK(speaks("\\| \\mathbf{y} - \\mathbf{X}\\boldsymbol{\\theta} \\|^2", "the norm of y minus X theta, squared"));
    CHECK(speaks("E[\\mathbf{Y} \\mid \\mathbf{x}] = \\boldsymbol{\\theta}_0 + \\boldsymbol{\\theta}_1 \\mathbf{x}", "E of Y given x, equals theta 0 plus theta 1 x"));
    CHECK(speaks("\\boldsymbol{\\varepsilon}_i \\overset{\\text{iid}}{\\sim} N(0, \\sigma^2)", "epsilon i is distributed as, iid, N of 0, sigma squared"));
    CHECK(speaks("\\frac{\\partial \\mathrm{SSE}}{\\partial \\boldsymbol{\\theta}_0}", "the fraction partial SSE, over partial theta 0"));
    CHECK(speaks("\\begin{pmatrix} 2 & 1 \\\\ 1 & 2 \\end{pmatrix}", "the matrix with rows 2, 1; 1, 2"));
    CHECK(speaks("\\begin{pmatrix} 16 \\\\ 47 \\end{pmatrix}", "the vector 16, 47"));
    CHECK(speaks("\\operatorname{tr}(\\mathbf{H}) = p + 1", "the trace of H equals p plus 1"));
    CHECK(speaks("8(0.5) + 20(1.4) = 32", "8 times 0.5 plus 20 times 1.4 equals 32"));
    CHECK(speaks("\\underbrace{0.2}_{\\mathrm{SSE}} / \\underbrace{4}_{n} = 0.05", "0.2, which is SSE, over 4, which is n, equals 0.05"));
    CHECK(speaks("\\sqrt{\\mathbf{a}^\\top \\mathbf{a}}", "the square root of a transpose a"));
    CHECK(speaks("\\boldsymbol{\\theta}^{(t+1)}", "theta superscript t plus 1"));
    CHECK(speaks("31^\\circ", "31 degrees") && speaks("x^2 + y^2", "x squared plus y squared"));
    CHECK(speaks("\\begin{aligned} a &= b \\\\ c &= d \\end{aligned}", "a equals b; c equals d"));
    CHECK(speaks("a } b \\unknowncmd{x} ^", "a b unknowncmd x"));
    CHECK(speaks("", "") && speaks("{{{{", "") && !speaks("\\frac{", ""));
    Str deep = STR_INIT;
    for (int shape = 0; shape < 4; ++shape) {
        str_clear(&deep);
        if (shape < 2) {
            for (int i = 0; i < 4000; ++i) str_push(&deep, shape == 0 ? '{' : '(');
            str_push(&deep, 'x');
        } else if (shape == 2) {
            for (int i = 0; i < 2000; ++i) str_append(&deep, SV_LIT("\\begin{pmatrix}"));
            str_push(&deep, 'x');
        } else {
            for (int i = 0; i < 3000; ++i) str_push(&deep, '^');
            for (int i = 0; i < 3000; ++i) str_push(&deep, '_');
        }
        Str speech = math_speak(str_view(&deep));
        str_free(&speech);
    }
    str_free(&deep);
    const char *const slope[] = {"The slope $\\hat{\\boldsymbol{\\theta}}_1$ is positive."};
    A11yDocument doc = accessible(slope, COUNT(slope));
    Str read = STR_INIT;
    a11y_report(&doc, SV_LIT("read"), &read);
    CHECK(has(&read, "The slope theta hat 1 is positive.\n"));
    CHECK(has_issue(&doc, "formula-alt"));
    str_free(&read);
    a11y_document_free(&doc);
}

static void test_mepml(void) {
    MepmlDocument parsed;
    parse(a11y_test_sample, a11y_test_sample_count, &parsed);
    Str lang = STR_INIT;
    mepml_document_language(&parsed, &lang);
    CHECK(sv_eq_cstr(str_view(&lang), "en-GB"));
    A11yDocument doc;
    mepml_accessibility(&parsed, &doc);
    mepml_document_free(&parsed);
    const char *const brazil[] = {"//? Language: pt_BR (Brazil)"};
    parse(brazil, COUNT(brazil), &parsed);
    str_clear(&lang);
    mepml_document_language(&parsed, &lang);
    CHECK(sv_eq_cstr(str_view(&lang), "pt-BR"));
    str_free(&lang);
    mepml_document_free(&parsed);

    CHECK(sv_eq_cstr(str_view(&doc.format), "mepml") && sv_eq_cstr(str_view(&doc.title), "Accessible sample") &&
          sv_eq_cstr(str_view(&doc.lang), "en-GB") && doc.tagged);
    Str read = STR_INIT;
    a11y_report(&doc, SV_LIT("read"), &read);
    CHECK(has(&read, "Heading level 1: Introduction\n"));
    CHECK(has(&read, "Text with x squared and a link.\n"));
    CHECK(has(&read, "Formula: a over b\n"));
    CHECK(has(&read, "Figure: A blue rectangle\n  Caption: Figure 1: A plot\n"));
    CHECK(has(&read, "Figure with no description.\n"));
    CHECK(!has(&read, "rule.png"));
    CHECK(has(&read, "Table: 2 rows, 2 columns. One name and its value\n  Caption: Table 1: Values\n  Columns: Name, Value\n  Row 1: Name: a; Value: 1\n"));
    CHECK(has(&read, "List of 1 item\n"));
    CHECK(has(&read, "1. nested\n"));
    A11yIssues issues = {0};
    a11y_check(&doc, &issues);
    CHECK(issues.len == 1 && !strcmp(issues.items[0].code, "figure-alt") && issues.items[0].line == 19);
    a11y_issues_free(&issues);
    a11y_document_free(&doc);
    const char *const decorative[] = {"//? Title: T", "//? Lang: en", "", "\\image(a.png)", "\\alttext()"};
    doc = accessible(decorative, COUNT(decorative));
    CHECK(!has_issue(&doc, "figure-alt"));
    a11y_document_free(&doc);
    const char *const image[] = {"\\image(a.png)"}, *const video[] = {"\\video(a.mp4)"};
    doc = accessible(image, COUNT(image));
    CHECK(issue_line(&doc, "figure-alt") == 0);
    a11y_document_free(&doc);
    doc = accessible(video, COUNT(video));
    CHECK(issue_line(&doc, "figure-alt") == 0);
    a11y_document_free(&doc);
    const char *const orbit[] = {"//? Title: T", "//? Lang: en", "", "\\video(a.mp4)", "\\alttext(An orbit)"};
    doc = accessible(orbit, COUNT(orbit));
    CHECK(!has_issue(&doc, "figure-alt"));
    a11y_document_free(&doc);
    const char *const no_header[] = {"| a | b |", "| c | d |"};
    doc = accessible(no_header, COUNT(no_header));
    CHECK(has_issue(&doc, "table-header"));
    a11y_document_free(&doc);
    const char *const plot[] = {
        "```{r, file=\"p.png\"}", "plot(1)", "```", "// result_begin:", "// \\image(p.png)", "// result_end",
        "\\alttext(A single point)"
    };
    doc = accessible(plot, COUNT(plot));
    str_clear(&read);
    a11y_report(&doc, SV_LIT("read"), &read);
    CHECK(has(&read, "Code:\n  plot(1)\nFigure: A single point\n"));
    str_free(&read);
    a11y_document_free(&doc);
}

typedef struct FixtureObject {
    int number;
    const char *body;
} FixtureObject;

static Str build_pdf(const FixtureObject *objects, size_t count, const char *trailer) {
    Str doc = str_from_cstr("%PDF-1.7\n");
    int max_number = 0;
    for (size_t i = 0; i < count; ++i)
        if (objects[i].number > max_number) max_number = objects[i].number;
    size_t *offsets = xcalloc((size_t)max_number + 1, sizeof(*offsets));
    for (size_t i = 0; i < count; ++i) {
        offsets[objects[i].number] = doc.len;
        str_appendf(&doc, "%d 0 obj\n%s\nendobj\n", objects[i].number, objects[i].body);
    }
    const size_t xref = doc.len;
    str_appendf(&doc, "xref\n0 %d\n0000000000 65535 f \n", max_number + 1);
    for (int n = 1; n <= max_number; ++n)
        str_appendf(&doc, "%010zu 00000 %c \n", offsets[n], offsets[n] ? 'n' : 'f');
    str_appendf(&doc, "trailer\n<< /Size %d /Root 1 0 R %s >>\nstartxref\n%zu\n%%%%EOF\n",
                max_number + 1, trailer, xref);
    free(offsets);
    return doc;
}

static Str pdf_stream(const char *text) {
    return str_printf("<< /Length %zu >>\nstream\n%s\nendstream", strlen(text), text);
}

static Str tagged_pdf(const char *parent_tree) {
    // Two pages. Page 1: a heading, a paragraph that holds a formula, a
    // figure (a filled rectangle), a page number marked as an artifact.
    // Page 2: the paragraph's last words (it runs over the page), and a
    // table whose header cell names its properties through /Properties.
    static const char page1[] =
        "/H1 <</MCID 0>> BDC BT /F1 14 Tf 20 170 Td (Results) Tj ET EMC\n"
        "/P <</MCID 1>> BDC BT /F1 10 Tf 20 150 Td (The value) Tj ET EMC\n"
        "/Formula <</MCID 2>> BDC BT /F1 10 Tf 70 150 Td (x2) Tj ET EMC\n"
        "/P <</MCID 3>> BDC BT /F1 10 Tf 85 150 Td (grows over) Tj ET EMC\n"
        "/Figure <</MCID 4>> BDC 20 60 100 50 re f EMC\n"
        "/Artifact <</Type /Pagination>> BDC BT /F1 8 Tf 95 10 Td (1) Tj ET EMC\n"
        "BT /F1 8 Tf 20 30 Td (untagged) Tj ET\n";
    static const char page2[] =
        "/P <</MCID 0>> BDC BT /F1 10 Tf 20 170 Td (time.) Tj ET EMC\n"
        "/TH /Cell BDC BT /F1 10 Tf 20 140 Td (Name) Tj ET EMC\n"
        "/TD <</MCID 2>> BDC BT /F1 10 Tf 20 125 Td (alpha) Tj ET EMC\n"
        "/Span <</MCID 3 /ActualText (fi)>> BDC BT /F1 10 Tf 20 100 Td (\\256) Tj ET EMC\n";
    Str first = pdf_stream(page1), second = pdf_stream(page2);
    Str root = str_printf("<< /Type /StructTreeRoot /K 11 0 R /RoleMap << /Heading1 /H1 /Chart /Figure >> %s >>", parent_tree);
    const FixtureObject objects[] = {
            {1, "<< /Type /Catalog /Pages 2 0 R /StructTreeRoot 10 0 R /MarkInfo << /Marked true >> /Lang (en-GB) "
                "/ViewerPreferences << /DisplayDocTitle true >> >>"},
            {2, "<< /Type /Pages /Kids [3 0 R 6 0 R] /Count 2 /MediaBox [0 0 200 200] /Resources << /Font << /F1 4 0 R >> "
                "/Properties << /Cell << /MCID 1 >> >> >> >>"},
            {3, "<< /Type /Page /Parent 2 0 R /Contents 5 0 R /StructParents 0 >>"},
            {4, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"},
            {5, str_cstr(&first)},
            {6, "<< /Type /Page /Parent 2 0 R /Contents 7 0 R /StructParents 1 >>"},
            {7, str_cstr(&second)},
            {8, "<< /Title <FEFF00540068006500200072006500730075006C0074> >>"},
            {10, str_cstr(&root)},
            {11, "<< /Type /StructElem /S /Document /P 10 0 R /K [12 0 R 13 0 R 15 0 R 16 0 R 20 0 R] >>"},
            // (An integer kid is an MCID on the element's own page.)
            {12, "<< /Type /StructElem /S /Heading1 /P 11 0 R /Pg 3 0 R /K 0 >>"},
            {13, "<< /Type /StructElem /S /P /P 11 0 R /Pg 3 0 R /K [1 14 0 R 3 << /Type /MCR /Pg 6 0 R /MCID 0 >>] >>"},
            {14, "<< /Type /StructElem /S /Formula /P 13 0 R /Pg 3 0 R /K 2 /Alt (x squared) >>"},
            {15, "<< /Type /StructElem /S /Chart /P 11 0 R /Pg 3 0 R /K 4 /Alt <FEFF0041002000620061007200200063006800610072007400200028201400290020> >>"},
            {16, "<< /Type /StructElem /S /Table /P 11 0 R /K [17 0 R] /A << /O /Table /Summary (Names) >> >>"},
            {17, "<< /Type /StructElem /S /TR /P 16 0 R /K [18 0 R 19 0 R] >>"},
            {18, "<< /Type /StructElem /S /TH /P 17 0 R /Pg 6 0 R /K 1 /A [<< /O /Table /Scope /Column >>] >>"},
            {19, "<< /Type /StructElem /S /TD /P 17 0 R /Pg 6 0 R /K 2 >>"},
            {20, "<< /Type /StructElem /S /P /P 11 0 R /Pg 6 0 R /K 3 >>"},
        };
    Str doc = build_pdf(objects, COUNT(objects), "/Info 8 0 R");
    str_free(&first);
    str_free(&second);
    str_free(&root);
    return doc;
}

static Str untagged_pdf(void) {
    Str stream = pdf_stream("BT /F1 10 Tf 20 170 Td (First line) Tj 0 -12 Td (second line.) Tj 0 -40 Td (Another block) Tj ET");
    const FixtureObject objects[] = {
            {1, "<< /Type /Catalog /Pages 2 0 R >>"},
            {2, "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 200 200] /Resources << /Font << /F1 4 0 R >> >> >>"},
            {3, "<< /Type /Page /Parent 2 0 R /Contents 5 0 R >>"},
            {4, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"},
            {5, str_cstr(&stream)},
        };
    Str doc = build_pdf(objects, COUNT(objects), "");
    str_free(&stream);
    return doc;
}

static void load_tree(const Str *bytes, PdfDocument *document, PdfStructTree *tree) {
    pdf_document_init(document);
    pdf_document_load(document, (const unsigned char *)bytes->ptr, bytes->len);
    pdf_struct_tree_init(tree);
    pdf_struct_read((const unsigned char *)bytes->ptr, bytes->len, &document->xref, document, tree);
}

static bool text_string_is(StrView raw, const char *expected) {
    Str text = STR_INIT;
    pdf_text_string_to_utf8(raw, &text);
    const bool same = sv_eq_cstr(str_view(&text), expected);
    str_free(&text);
    return same;
}

static void test_pdf(void) {
    Str bytes = tagged_pdf("/ParentTree << /Nums [] >>");
    PdfDocument document;
    PdfStructTree tree;
    load_tree(&bytes, &document, &tree);
    CHECK(pdf_document_page_count(&document) == 2);
    CHECK(tree.present && tree.marked && tree.parent_tree && tree.display_title);
    CHECK(sv_eq_cstr(str_view(&tree.lang), "en-GB") && sv_eq_cstr(str_view(&tree.title), "The result"));
    CHECK(!pdf_struct_tree_parents_consistent(&tree));
    CHECK(tree.roots.len == 1 && tree.elements.len == 10);
    const PdfStructElement *heading = &tree.elements.items[1];
    CHECK(sv_eq_cstr(str_view(&heading->type), "Heading1") && sv_eq_cstr(str_view(&heading->role), "H1") && heading->page == 0);
    CHECK(heading->kids.len == 1 && heading->kids.items[0].kind == PDF_STRUCT_KID_CONTENT && heading->kids.items[0].mcid == 0);
    const PdfStructElement *para = &tree.elements.items[2];
    CHECK(para->kids.len == 4 && para->kids.items[1].kind == PDF_STRUCT_KID_ELEMENT);
    CHECK(para->kids.items[3].kind == PDF_STRUCT_KID_CONTENT && para->kids.items[3].page == 1 && para->kids.items[3].mcid == 0);
    const PdfStructElement *chart = &tree.elements.items[4];
    CHECK(sv_eq_cstr(str_view(&chart->role), "Figure") && chart->has_alt &&
          sv_eq_cstr(str_view(&chart->alt), "A bar chart (\xE2\x80\x94) "));
    CHECK(sv_eq_cstr(str_view(&tree.elements.items[5].summary), "Names") &&
          sv_eq_cstr(str_view(&tree.elements.items[7].scope), "Column"));
    pdf_struct_tree_free(&tree);

    for (int wrong = 0; wrong < 2; ++wrong) {
        Str parents = str_printf("/ParentTree << /Nums [0 [12 0 R 13 0 R 14 0 R 13 0 R 15 0 R] 1 [13 0 R 18 0 R 19 0 R %d 0 R]] >>",
                                 wrong ? 19 : 20);
        Str filled = tagged_pdf(str_cstr(&parents));
        PdfDocument second;
        load_tree(&filled, &second, &tree);
        CHECK(tree.page_parents.len == 2 && tree.page_parents.items[0].len == 5 &&
              pdf_struct_tree_parents_consistent(&tree) == !wrong);
        pdf_struct_tree_free(&tree);
        pdf_document_free(&second);
        str_free(&filled);
        str_free(&parents);
    }

    A11yDocument doc;
    a11y_document_init(&doc);
    a11y_from_pdf((const unsigned char *)bytes.ptr, bytes.len, &document, &doc);
    CHECK(sv_eq_cstr(str_view(&doc.format), "pdf") && doc.tagged &&
          sv_eq_cstr(str_view(&doc.title), "The result") && sv_eq_cstr(str_view(&doc.lang), "en-GB"));
    Str read = STR_INIT;
    a11y_report(&doc, SV_LIT("read"), &read);
    CHECK(has(&read, "Heading level 1: Results\n"));
    CHECK(has(&read, "The value x squared grows over time.\n"));
    CHECK(has(&read, "Figure: A bar chart"));
    CHECK(has(&read, "Table: 1 row, 2 columns. Names\n"));
    CHECK(has(&read, "Name") && has(&read, "alpha"));
    CHECK(!has(&read, "untagged") && !has(&read, "\n1\n"));
    CHECK(has(&read, "\nfi\n"));
    CHECK(doc.root.nchildren > 2);
    const A11yNode *figure = &doc.root.children[2];
    CHECK(figure->role == A11Y_FIGURE && figure->page == 0 && figure->has_box);
    CHECK(figure->box[0] == 20 && figure->box[1] == 60 && figure->box[2] == 120 && figure->box[3] == 110);
    A11yIssues issues = {0};
    a11y_check(&doc, &issues);
    CHECK(issues.len == 0);
    a11y_issues_free(&issues);
    a11y_document_free(&doc);
    pdf_document_free(&document);
    str_free(&bytes);

    bytes = untagged_pdf();
    Str error = STR_INIT;
    CHECK(a11y_from_pdf_bytes((const unsigned char *)bytes.ptr, bytes.len, &doc, &error));
    CHECK(!doc.tagged && has_issue(&doc, "doc-untagged"));
    str_clear(&read);
    a11y_report(&doc, SV_LIT("read"), &read);
    CHECK(has(&read, "First line second line.\n") && has(&read, "Another block\n"));
    a11y_document_free(&doc);
    CHECK(!a11y_from_pdf_bytes((const unsigned char *)"not a pdf", 9, &doc, &error) && error.len);
    str_free(&error);
    str_free(&read);
    str_free(&bytes);

    CHECK(text_string_is(SV_LIT("plain"), "plain"));
    CHECK(text_string_is(SV_LIT("\xFE\xFF\x00\x41\xD8\x3D\xDE\x00"), "A\xF0\x9F\x98\x80"));
    CHECK(text_string_is(SV_LIT("caf\xE9"), "caf\xC3\xA9"));
}

static bool reject_import(void *context, StrView path, StrList *lines) {
    (void)context;
    (void)path;
    (void)lines;
    return false;
}

static void test_presentation(void) {
    const StrView lines[] = {
        SV_LIT("\\slide("), SV_LIT("> One"), SV_LIT("$$"), SV_LIT("x^2"), SV_LIT("$$"),
        SV_LIT("\\alttext(x squared)"), SV_LIT(""), SV_LIT("\\image(a.png)"), SV_LIT("\\caption(A plot)"),
        SV_LIT("\\alttext(A curve)"), SV_LIT(""), SV_LIT("| a | b |"), SV_LIT("|---|---|"), SV_LIT("| 1 | 2 |"),
        SV_LIT("\\alttext(One row)"), SV_LIT(")")
    };
    const MepmlReader reader = {reject_import, NULL};
    MepmlPresentationPages pages = {0};
    mepml_presentation_pages(SV_LIT("deck.mepml"), lines, COUNT(lines), &reader, 0, &pages);
    CHECK(pages.len == 1);
    bool caption = false;
    for (size_t i = 0; i < pages.items[0].lines.len; ++i) {
        const Str *line = &pages.items[0].lines.items[i];
        CHECK(!has(line, "\\alttext"));
        caption = caption || has(line, "\\caption(A plot)");
    }
    CHECK(caption);
    mepml_presentation_pages_free(&pages);
}

static void test_html(Str *html) {
    MepmlDocument parsed;
    parse(a11y_test_sample, a11y_test_sample_count, &parsed);
    const MepmlHtmlOptions options = mepml_html_options_default();
    mepml_to_html(&parsed, &options, html);
    mepml_document_free(&parsed);
    CHECK(has(html, "<html lang=\"en-GB\">"));
    CHECK(has(html, "<img src=\"plot.png\" alt=\"A blue rectangle\">"));
    CHECK(has(html, "<img src=\"rule.png\" alt=\"\" role=\"presentation\">"));
    CHECK(has(html, "<img src=\"plot.png\"></figure>"));
    CHECK(has(html, "<table aria-description=\"One name and its value\">"));
    CHECK(has(html, "<th scope=\"col\">Name</th>"));
    CHECK(has(html, "role=\"math\" aria-label=\"a over b\""));

    A11yDocument doc;
    a11y_from_html(str_view(html), &doc);
    CHECK(sv_eq_cstr(str_view(&doc.format), "html") && sv_eq_cstr(str_view(&doc.title), "Accessible sample") &&
          sv_eq_cstr(str_view(&doc.lang), "en-GB"));
    Str read = STR_INIT;
    a11y_report(&doc, SV_LIT("read"), &read);
    CHECK(has(&read, "Text with x squared and a link.\n"));
    CHECK(has(&read, "Formula: a over b\n"));
    CHECK(has(&read, "Figure: A blue rectangle\n"));
    CHECK(has(&read, "Table: 2 rows, 2 columns. One name and its value\n"));
    CHECK(has(&read, "  Columns: Name, Value\n  Row 1: Name: a; Value: 1\n"));
    A11yIssues issues = {0};
    a11y_check(&doc, &issues);
    CHECK(issues.len == 1 && !strcmp(issues.items[0].code, "figure-alt"));
    a11y_issues_free(&issues);
    a11y_document_free(&doc);

    a11y_from_html(SV_LIT(
        "<html><head><title>T</title></head><body><h2>Head</h2><p>One <span aria-hidden=\"true\">hidden</span>two</p>"
        "<div role=\"img\" aria-label=\"A chart\"></div><ol><li>a</li><li>b</li></ol></body></html>"), &doc);
    str_clear(&read);
    a11y_report(&doc, SV_LIT("read"), &read);
    CHECK(has(&read, "Heading level 2: Head\n") && has(&read, "One two\n") && !has(&read, "hidden"));
    CHECK(has(&read, "Figure: A chart\n") && has(&read, "List of 2 items\n  1. a\n  2. b\n"));
    CHECK(has_issue(&doc, "doc-lang") && !has_issue(&doc, "doc-title"));
    a11y_document_free(&doc);
    str_free(&read);
}

static void a11y_test_native(Str *html) {
    test_model();
    test_speech();
    test_mepml();
    test_presentation();
    test_html(html);
    test_pdf();
}

static A11yDocument read_file(const char *path, A11yImportFileFn *convert) {
    A11yDocument doc;
    Str error = STR_INIT;
    const bool ok = a11y_from_file(path, &doc, &error, convert, NULL);
    if (!ok) fprintf(stderr, "%s: %s\n", path, str_cstr(&error));
    CHECK(ok);
    str_free(&error);
    return doc;
}

static void a11y_test_office_document(const char *path, A11yImportFileFn *convert) {
    A11yDocument doc = read_file(path, convert);
    CHECK(sv_eq_cstr(str_view(&doc.lang), "en-GB") && sv_eq_cstr(str_view(&doc.title), "Accessible sample"));
    Str read = STR_INIT;
    a11y_report(&doc, SV_LIT("read"), &read);
    CHECK(has(&read, "Figure: A blue rectangle\n"));
    CHECK(has(&read, "Table: 2 rows, 2 columns. One name and its value\n"));
    CHECK(has(&read, "  Columns: Name, Value\n"));
    A11yIssues issues = {0};
    a11y_check(&doc, &issues);
    size_t figure_problems = 0;
    for (size_t i = 0; i < issues.len; ++i) figure_problems += !strcmp(issues.items[i].code, "figure-alt");
    CHECK(figure_problems == 1);
    a11y_issues_free(&issues);
    str_free(&read);
    a11y_document_free(&doc);
}

static int compare_mcid(const void *left, const void *right) {
    const int a = *(const int *)left, b = *(const int *)right;
    return (a > b) - (a < b);
}

static void a11y_test_round_pdf(const char *path) {
    A11yDocument doc = read_file(path, NULL);
    CHECK(doc.tagged && sv_eq_cstr(str_view(&doc.lang), "en-GB") && sv_eq_cstr(str_view(&doc.title), "Accessible sample"));
    Str read = STR_INIT;
    a11y_report(&doc, SV_LIT("read"), &read);
    CHECK(has(&read, "Title: Accessible sample\n"));
    CHECK(has(&read, "Heading level 1: 1 Introduction\n"));
    CHECK(has(&read, "Text with x squared and a link.\n"));
    CHECK(has(&read, "Formula: a over b\n"));
    CHECK(has(&read, "Figure: A blue rectangle\n"));
    CHECK(has(&read, "Caption: Figure 1: A plot\n"));
    CHECK(has(&read, "Table: 2 rows, 2 columns. One name and its value\n"));
    CHECK(has(&read, "  Columns: Name, Value\n  Row 1: Name: a; Value: 1\n"));
    CHECK(has(&read, "List of 1 item\n") && has(&read, "1. nested\n"));
    A11yIssues issues = {0};
    a11y_check(&doc, &issues);
    CHECK(issues.len == 1 && !strcmp(issues.items[0].code, "figure-alt"));
    a11y_issues_free(&issues);
    a11y_document_free(&doc);

    bool long_para = false, long_box = false;
    for (size_t at = 0; at < read.len;) {
        const size_t nl = sv_find_char(str_view(&read), '\n', at);
        const size_t end = nl == SV_NPOS ? read.len : nl;
        const StrView line = sv_sub(str_view(&read), at, end - at);
        if (sv_find(line, SV_LIT("Start. Lorem"), 0) != SV_NPOS &&
            sv_find(line, SV_LIT("End of the long paragraph."), 0) != SV_NPOS) long_para = true;
        if (sv_find(line, SV_LIT("Boxed start. Lorem"), 0) != SV_NPOS &&
            sv_find(line, SV_LIT("End of the box."), 0) != SV_NPOS) long_box = true;
        at = end + 1;
    }
    CHECK(long_para && long_box);
    str_free(&read);

    Str bytes = STR_INIT;
    CHECK(fs_read_file(path, &bytes));
    PdfDocument document;
    PdfStructTree tree;
    load_tree(&bytes, &document, &tree);
    const int pages = pdf_document_page_count(&document);
    CHECK(pages >= 4);
    CHECK(tree.present && tree.marked && tree.parent_tree && tree.display_title);
    CHECK(pdf_struct_tree_parents_consistent(&tree));
    typedef ARRAY(int) Mcids;
    Mcids *mcids = xcalloc((size_t)pages, sizeof(*mcids));
    for (size_t i = 0; i < tree.elements.len; ++i) {
        const PdfStructElement *element = &tree.elements.items[i];
        for (size_t j = 0; j < element->kids.len; ++j) {
            const PdfStructKid *kid = &element->kids.items[j];
            if (kid->kind != PDF_STRUCT_KID_CONTENT || kid->page < 0) continue;
            CHECK(kid->page < pages);
            array_push(&mcids[kid->page], kid->mcid);
        }
    }
    for (int p = 0; p < pages; ++p) {
        Mcids *page = &mcids[p];
        if (page->len) qsort(page->items, page->len, sizeof(*page->items), compare_mcid);
        for (size_t i = 0; i < page->len; ++i) CHECK(page->items[i] >= 0 && (size_t)page->items[i] == i);
        array_free(page);
    }
    free(mcids);
    pdf_struct_tree_free(&tree);
    pdf_document_free(&document);
    str_free(&bytes);
}

static void a11y_test_deck_pdf(const char *path) {
    A11yDocument doc = read_file(path, NULL);
    A11yIssues issues = {0};
    a11y_check(&doc, &issues);
    CHECK(doc.tagged && sv_eq_cstr(str_view(&doc.title), "A deck") && !issues.len);
    Str read = STR_INIT;
    a11y_report(&doc, SV_LIT("read"), &read);
    const size_t heading = sv_find(str_view(&read), SV_LIT("Heading level 1: First slide\n"), 0);
    const size_t list = sv_find(str_view(&read), SV_LIT("List of 1 item\n"), 0);
    CHECK(heading != SV_NPOS && list != SV_NPOS && heading < list);
    CHECK(has(&read, "Title: A deck\n") && has(&read, "Figure: A blue rectangle\n"));
    str_free(&read);
    a11y_issues_free(&issues);
    a11y_document_free(&doc);
}

static void a11y_test_org_pdf(const char *path) {
    A11yDocument doc = read_file(path, NULL);
    CHECK(doc.tagged && sv_eq_cstr(str_view(&doc.lang), "de") && sv_eq_cstr(str_view(&doc.title), "Aus Org"));
    Str read = STR_INIT;
    a11y_report(&doc, SV_LIT("read"), &read);
    CHECK(has(&read, "Heading level 1: 1 Kapitel\n") && has(&read, "Text fett.\n"));
    CHECK(has(&read, "Code:\n  def f(): pass\n  f()\n"));
    CHECK(has(&read, "Code:\n  plain one\n  plain two\n"));
    CHECK(has(&read, "Quote:\n  Quoted.\n") && has(&read, "After.\n"));
    A11yIssues issues = {0};
    a11y_check(&doc, &issues);
    CHECK(!issues.len);
    a11y_issues_free(&issues);
    str_free(&read);
    a11y_document_free(&doc);
}


static Str export_text(MepmlConvertFormat format, const char *const *lines, size_t count, const char *dir) {
    Str result = STR_INIT;
    a11y_test_export_text(format, lines, count, dir, &result);
    return result;
}

static size_t occurrences(StrView text, StrView needle) {
    size_t count = 0, pos = 0;
    while ((pos = sv_find(text, needle, pos)) != SV_NPOS) {
        ++count;
        ++pos;
    }
    return count;
}

static void test_latex(const char *dir) {
    const char *const slope[] = {"The slope $\\hat{\\boldsymbol{\\theta}}_1$ is positive."};
    Str speech = export_text(MEPML_CONVERT_LATEX, slope, COUNT(slope), ".");
    CHECK(has(&speech, "{Formula}{/Alt <FEFF007400680065007400610020006800610074002000310>") ||
          has(&speech, "{Formula}{/Alt <FEFF00740068006500740061002000680061007400200031>"));
    str_free(&speech);

    Str tex = export_text(MEPML_CONVERT_LATEX, a11y_test_sample, a11y_test_sample_count, dir);
    // The document: its language and title where a reader looks for them.
    CHECK(has(&tex, "\\mepDoc{/Lang (en-GB) /ViewerPreferences << /DisplayDocTitle true >>}{\\special{pdf:docinfo << /Title <FEFF0041"));
    CHECK(has(&tex, "\\special{pdf:stream @mepxmp <") && has(&tex, "/Type /Metadata /Subtype /XML"));
    // A heading's content starts at its number; the contents line takes plain text.
    CHECK(has(&tex, "{H1}{}\\mepH{") && has(&tex, "\\section[{Introduction}]{\\mepHs{}Introduction\\mepE{}}"));
    // Inline maths: a Formula inside the paragraph, read as its \alttext ("x squared" in UTF-16).
    CHECK(has(&tex, "{Formula}{/Alt <FEFF007800200073007100750061007200650064>}"));
    CHECK(has(&tex, "{Formula}$x^2$\\mepE{}"));
    // Display maths is marked inside its display.
    CHECK(has(&tex, "\\[\\mepMb{") && has(&tex, "\\mepEb{}\\]"));
    // The described figure, the decoration (an artifact), and the one with no alt text.
    CHECK(has(&tex, "{Figure}{/Alt <FEFF004100200062006C00750065002000720065006300740061006E0067006C0065>}"));
    CHECK(has(&tex, "\\mepA{\\includegraphics"));
    CHECK(has(&tex, "{Figure}{}\\mepMb{"));
    CHECK(has(&tex, "\\begin{figure}[H]"));
    // The table: its summary, a caption, header cells with their scope.
    CHECK(has(&tex, "{Table}{/A << /O /Table /Summary <FEFF004F006E0065"));
    CHECK(has(&tex, "{TH}{/A << /O /Table /Scope /Column >>}") && has(&tex, "{TD}{}\\mepMb{"));
    CHECK(has(&tex, "{Caption}{}"));
    // A list: each item its label and its body.
    CHECK(has(&tex, "{L}{/A << /O /List /ListNumbering /Disc >>}\\begin{itemize}\\mepLfix{}"));
    CHECK(has(&tex, "{Lbl}{}\\mepLbl{") && has(&tex, "{LBody}{}"));
    const StrView text = str_view(&tex);
    const size_t body = sv_find(text, SV_LIT("\\begin{document}"), 0);
    CHECK(body != SV_NPOS);
    const size_t begins = occurrences(text, SV_LIT("\\mepM{"));
    const size_t ends = occurrences(text, SV_LIT("\\mepE{}"));
    const StrView content = sv_sub(text, body, text.len - body);
    const size_t body_begins = occurrences(content, SV_LIT("\\mepM{"));
    CHECK(body_begins > 4 && begins >= body_begins && ends >= body_begins);
    const size_t boxed_begins = occurrences(content, SV_LIT("\\mepMb{"));
    CHECK(boxed_begins == occurrences(content, SV_LIT("\\mepEb{}")) && boxed_begins >= 5);
    str_free(&tex);

    const char *const deck[] = {"//? Title: Deck", "//? Type: presentation", "//? Lang: fr", "", "\\slide(", "> One", "", "Text.", ")"};
    Str beamer = export_text(MEPML_CONVERT_LATEX, deck, COUNT(deck), dir);
    CHECK(has(&beamer, "\\mepDoc{/Lang (fr)") && has(&beamer, "{Sect}{}\\begin{frame}[fragile]{") && has(&beamer, "{H1}One\\mepEb{}}"));
    str_free(&beamer);
}

static void test_office(StrView dir, StrView html) {
    Str back = STR_INIT;
    a11y_test_import_text(MEPML_CONVERT_HTML, html, &back);
    CHECK(has(&back, "//? Lang: en-GB"));
    CHECK(has(&back, "\\alttext(One name and its value)"));
    CHECK(has(&back, "\\image(rule.png)\n\\alttext()"));

    const char *const files[] = {"sample.docx", "sample.odt"};
    for (size_t i = 0; i < COUNT(files); ++i) {
        Str path = path_join(dir, sv_from_cstr(files[i]));
        Str error = STR_INIT;
        const bool ok = a11y_test_export_file(a11y_test_sample, a11y_test_sample_count, str_cstr(&path), dir.ptr, &error);
        if (!ok) fprintf(stderr, "%s: %s\n", str_cstr(&path), str_cstr(&error));
        CHECK(ok);
        a11y_test_office_document(str_cstr(&path), a11y_test_import_file);
        str_free(&error);
        str_free(&path);
    }

    Str md = export_text(MEPML_CONVERT_MARKDOWN, a11y_test_sample, a11y_test_sample_count, dir.ptr);
    str_clear(&back);
    a11y_test_import_text(MEPML_CONVERT_MARKDOWN, str_view(&md), &back);
    CHECK(has(&back, "//? Lang: en-GB") && has(&md, "![A blue rectangle](plot.png)"));
    str_free(&md);
    Str org = export_text(MEPML_CONVERT_ORG, a11y_test_sample, a11y_test_sample_count, dir.ptr);
    CHECK(has(&org, "#+ATTR_HTML: :alt A blue rectangle\n[[file:plot.png]]"));
    str_clear(&back);
    a11y_test_import_text(MEPML_CONVERT_ORG, str_view(&org), &back);
    CHECK(has(&back, "//? Lang: en-GB") && has(&back, "\\alttext(A blue rectangle)") && has(&back, "\\image(rule.png)\n\\alttext()"));
    str_free(&org);
    str_free(&back);
}

static void shell_arg(Str *command, StrView value) {
    str_push(command, '\'');
    for (size_t i = 0; i < value.len; ++i) {
        if (value.ptr[i] == '\'') str_append(command, SV_LIT("'\\''"));
        else str_push(command, value.ptr[i]);
    }
    str_push(command, '\'');
}

static Str tex_launcher(const char *program) {
    Str executable = STR_INIT, launcher = STR_INIT;
    if (fs_realpath("/proc/self/exe", &executable) || fs_realpath(program, &executable)) {
        Str sibling = path_join(path_dirname(str_view(&executable)), SV_LIT("mep-tex"));
        if (fs_is_file(str_cstr(&sibling))) {
            shell_arg(&launcher, str_view(&sibling));
            str_append(&launcher, SV_LIT(" compile "));
        }
        str_free(&sibling);
    }
    str_free(&executable);
    if (!launcher.len && system("command -v tectonic >/dev/null 2>&1") == 0)
        str_set(&launcher, SV_LIT("tectonic -X compile "));
    return launcher;
}

static bool tex_compile(StrView launcher, StrView dir, const char *name, StrView source) {
    Str path = path_join(dir, sv_from_cstr(name));
    CHECK(fs_write_file(str_cstr(&path), source));
    Str log = path_join(dir, SV_LIT("tex.log"));
    Str command = str_from(launcher);
    shell_arg(&command, str_view(&path));
    str_append(&command, SV_LIT(" --outdir "));
    shell_arg(&command, dir);
    str_append(&command, SV_LIT(" >"));
    shell_arg(&command, str_view(&log));
    str_append(&command, SV_LIT(" 2>&1"));
    const bool ok = system(str_cstr(&command)) == 0;
    if (!ok) {
        Str failure = STR_INIT;
        if (fs_read_file(str_cstr(&log), &failure)) fprintf(stderr, "%s", str_cstr(&failure));
        str_free(&failure);
    }
    str_free(&command);
    str_free(&log);
    str_free(&path);
    return ok;
}

static void test_round_trip(const char *program, StrView dir) {
    Str launcher = tex_launcher(program);
    if (!launcher.len) {
        printf("a11y_test: neither mep-tex nor tectonic found, PDF round trip skipped\n");
        return;
    }
    Str filler = STR_INIT;
    for (int i = 0; i < 260; ++i) str_append(&filler, SV_LIT("Lorem ipsum dolor sit amet consectetur. "));
    Str long_para = str_printf("Start. %sEnd of the long paragraph.", str_cstr(&filler));
    Str long_box = str_printf("Boxed start. %sEnd of the box.", str_cstr(&filler));
    const char *lines[COUNT(a11y_test_sample) + 6];
    memcpy(lines, a11y_test_sample, sizeof(a11y_test_sample));
    size_t n = COUNT(a11y_test_sample);
    lines[n++] = "";
    lines[n++] = str_cstr(&long_para);
    lines[n++] = "";
    lines[n++] = "\\definition(Long,";
    lines[n++] = str_cstr(&long_box);
    lines[n++] = ")";
    Str tex = export_text(MEPML_CONVERT_LATEX, lines, n, dir.ptr);
    const bool compiled = tex_compile(str_view(&launcher), dir, "round.tex", str_view(&tex));
    str_free(&tex);
    str_free(&long_box);
    str_free(&long_para);
    str_free(&filler);
    if (!compiled) {
        printf("a11y_test: could not compile, PDF round trip skipped\n");
        str_free(&launcher);
        return;
    }
    Str path = path_join(dir, SV_LIT("round.pdf"));
    a11y_test_round_pdf(str_cstr(&path));
    str_free(&path);
    const char *const deck[] = {"//? Title: A deck", "//? Type: presentation", "//? Lang: en", "", "\\slide(",
                                "> First slide", "", "- a point", "", "\\image(plot.png)", "\\alttext(A blue rectangle)", ")"};
    tex = export_text(MEPML_CONVERT_LATEX, deck, COUNT(deck), dir.ptr);
    CHECK(tex_compile(str_view(&launcher), dir, "deck.tex", str_view(&tex)));
    str_free(&tex);
    path = path_join(dir, SV_LIT("deck.pdf"));
    a11y_test_deck_pdf(str_cstr(&path));
    str_free(&path);

    const StrView org = SV_LIT(
        "<html lang=\"de\"><body><h1>Kapitel</h1><p>Text <b>fett</b>.</p>"
        "<div class=\"org-code-block\"><pre><code data-lang=\"python\">\n<span class=\"tok-purple\">def</span> f(): pass\nf()\n</code></pre></div>"
        "<pre>plain one\nplain two</pre><blockquote><p>Quoted.</p></blockquote><hr><p>After.</p></body></html>");
    a11y_test_export_org_latex(org, dir.ptr, &tex);
    CHECK(tex_compile(str_view(&launcher), dir, "org.tex", str_view(&tex)));
    str_free(&tex);
    str_free(&launcher);
    path = path_join(dir, SV_LIT("org.pdf"));
    a11y_test_org_pdf(str_cstr(&path));
    str_free(&path);
}

static void write_png(StrView dir, const char *name, int width, int height) {
    const size_t size = (size_t)width * (size_t)height * 4;
    unsigned char *pixels = xmalloc(size);
    memset(pixels, 200, size);
    Str png = STR_INIT;
    png_encode(width, height, 4, pixels, width * 4, &png);
    Str path = path_join(dir, sv_from_cstr(name));
    CHECK(fs_write_file(str_cstr(&path), str_view(&png)));
    str_free(&path);
    str_free(&png);
    free(pixels);
}

int main(int argc, char **argv) {
    CHECK(argc > 0);
    Str temp = STR_INIT;
    fs_temp_dir(&temp);
    uint64_t nonce;
    CHECK(os_random_bytes(&nonce, sizeof(nonce)));
    Str name = str_printf("mep-a11y-test-%016" PRIx64, nonce);
    Str dir = path_join(str_view(&temp), str_view(&name));
    str_free(&name);
    str_free(&temp);
    CHECK(fs_mkdir(str_cstr(&dir)));

    write_png(str_view(&dir), "plot.png", 120, 60);
    write_png(str_view(&dir), "rule.png", 200, 6);
    Str html = STR_INIT;
    a11y_test_native(&html);
    test_latex(str_cstr(&dir));
    test_office(str_view(&dir), str_view(&html));
    str_free(&html);
    test_round_trip(argv[0], str_view(&dir));
    CHECK(fs_remove_all(str_cstr(&dir)));
    str_free(&dir);
    printf("a11y_test: all checks passed\n");
    return 0;
}
