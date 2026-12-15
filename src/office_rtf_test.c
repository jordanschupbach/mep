// mep-office-rtf-test: the office editor's RTF loader and saver
// (src/office_rtf.c). A hand-written, Word-shaped RTF must load into the
// paragraph/span model with its headings, runs, list markers and table,
// and what the saver writes must load back as the same document.
// CHECK(), never assert(): the Release build strips assert() entirely.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/str.h"
#include "office_doc.h"

static void check(bool ok, const char *expression, int line) {
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    exit(1);
}
#define CHECK(condition) check((condition), #condition, __LINE__)

// Loads `rtf` into `doc` (already initialised); `doc` is replaced only on
// success, like the old std::string loader.
static bool load(StrView rtf, OfficeDocument *doc) {
    Str err = STR_INIT;
    OfficeDocument d;
    office_doc_init(&d);
    const bool ok = office_load_rtf((const unsigned char *)rtf.ptr, rtf.len, &d, &err);
    if (ok) {
        office_doc_free(doc);
        *doc = d;
    } else {
        office_doc_free(&d);
    }
    str_free(&err);
    return ok;
}

static const DocSpan *span_at(const OfficePara *p, int col) {
    for (size_t k = 0; k < p->spans.len; k++) {
        const DocSpan *s = &p->spans.items[k];
        if (s->start <= col && col < s->end) return s;
    }
    return NULL;
}

static bool text_is(const Str *s, const char *want) { return sv_eq_cstr(str_view(s), want); }

// The column `needle` first occurs at in `p`'s text (-1 when absent, as
// static_cast<int>(npos) was).
static int find_col(const OfficePara *p, const char *needle) {
    return (int)sv_find(str_view(&p->text), sv_from_cstr(needle), 0);
}

static bool cell_is(const OfficeTable *t, int r, int c, const char *want) {
    return text_is(office_table_cell(t, r, c), want);
}

static const char *kSample =
    "{\\rtf1\\ansi\\ansicpg1252\\deff0\n"
    "{\\fonttbl{\\f0\\fswiss Arial;}{\\f1\\froman Times New Roman;}{\\f2\\fmodern Courier New;}}\n"
    "{\\colortbl;\\red255\\green0\\blue0;\\red255\\green255\\blue0;}\n"
    "{\\stylesheet{\\s0\\fs24 Normal;}{\\s1\\b\\fs36 heading 1;}{\\s2\\b\\fs32 heading 2;}}\n"
    "{\\info{\\title Not body text}}\n"
    "\\pard\\plain\\s1\\b\\fs36 A title\\par\n"
    "\\pard\\plain\\fs24 Plain, {\\b bold}, {\\i italic}, {\\f2 mono}, {\\f1 serif}, {\\cf1 red}, {\\highlight2 marked}, "
    "{\\fs36 big}, caf\\'e9 and \\u8212?dash\\u20320?.\\par\n"
    "\\pard\\plain\\qc Centred\\par\n"
    "\\pard\\plain\\s2\\b\\fs32 Second\\outlinelevel1\\par\n"
    "\\pard\\plain{\\*\\pn\\pnlvlblt{\\pntxtb\\bullet}}\\fi-360\\li720{\\pntext\\bullet\\tab}First item\\par\n"
    "\\pard\\plain\\fi-360\\li720{\\listtext 1.\\tab}Numbered\\par\n"
    "\\trowd\\trgaph108\\cellx4320\\cellx8640\n"
    "\\pard\\plain\\intbl a\\cell\\pard\\plain\\intbl b\\cell\\row\n"
    "\\trowd\\trgaph108\\cellx4320\\cellx8640\n"
    "\\pard\\plain\\intbl c\\cell\\pard\\plain\\intbl d\\cell\\row\n"
    "\\pard\\plain After the table, a line\\line break and a\\tab tab.\\par\n"
    "{\\header Not body text either\\par}\n"
    "}\n";

static void test_load(void) {
    OfficeDocument doc;
    office_doc_init(&doc);
    CHECK(load(sv_from_cstr(kSample), &doc));
    CHECK(text_is(&doc.source_format, "rtf"));
    // Title, runs, centred, heading 2, bullet, numbered, table anchor, after.
    CHECK(doc.paragraphs.len >= 8);
    const OfficePara *h1 = &doc.paragraphs.items[0];
    CHECK(text_is(&h1->text, "A title"));
    CHECK(h1->heading_level == 1);
    CHECK(h1->spans.len == 0);  // the heading's bold and size are the style's
    const OfficePara *runs = &doc.paragraphs.items[1];
    CHECK(runs->heading_level == 0);
    const char *want_runs = "Plain, bold, italic, mono, serif, red, marked, big, caf\xc3\xa9 and \xe2\x80\x94" "dash\xe4\xbd\xa0.";
    if (!text_is(&runs->text, want_runs)) fprintf(stderr, "runs: [%s]\n", str_cstr(&runs->text));
    CHECK(text_is(&runs->text, want_runs));
    CHECK(span_at(runs, 0) == NULL);
    const DocSpan *b = span_at(runs, find_col(runs, "bold"));
    CHECK(b && b->fmt.bold && !b->fmt.italic);
    const DocSpan *i = span_at(runs, find_col(runs, "italic"));
    CHECK(i && i->fmt.italic && !i->fmt.bold);
    const DocSpan *mono = span_at(runs, find_col(runs, "mono"));
    CHECK(mono && mono->fmt.font_family == DOC_FONT_MONO);
    const DocSpan *serif = span_at(runs, find_col(runs, "serif"));
    CHECK(serif && serif->fmt.font_family == DOC_FONT_SERIF);
    const DocSpan *red = span_at(runs, find_col(runs, "red"));
    CHECK(red && red->fmt.has_color && red->fmt.color_r == 255 && red->fmt.color_g == 0 && red->fmt.color_b == 0);
    const DocSpan *mark = span_at(runs, find_col(runs, "marked"));
    CHECK(mark && mark->fmt.has_highlight && mark->fmt.highlight_r == 255 && mark->fmt.highlight_g == 255 && mark->fmt.highlight_b == 0);
    const DocSpan *big = span_at(runs, find_col(runs, "big"));
    CHECK(big && big->fmt.font_size_pt == 18.0f);
    CHECK(text_is(&doc.paragraphs.items[2].text, "Centred") && doc.paragraphs.items[2].align == DOC_ALIGN_CENTER);
    CHECK(text_is(&doc.paragraphs.items[3].text, "Second") && doc.paragraphs.items[3].heading_level == 2);
    CHECK(text_is(&doc.paragraphs.items[4].text, "First item") && doc.paragraphs.items[4].list_kind == DOC_LIST_BULLET);
    CHECK(text_is(&doc.paragraphs.items[5].text, "Numbered") && doc.paragraphs.items[5].list_kind == DOC_LIST_NUMBERED);
    CHECK(doc.tables.len == 1);
    CHECK(doc.tables.items[0].rows == 2 && doc.tables.items[0].cols == 2);
    CHECK(cell_is(&doc.tables.items[0], 0, 0, "a") && cell_is(&doc.tables.items[0], 0, 1, "b") && cell_is(&doc.tables.items[0], 1, 0, "c") && cell_is(&doc.tables.items[0], 1, 1, "d"));
    CHECK(doc.paragraphs.items[6].table_ref == 0 && doc.paragraphs.items[6].text.len == 0);
    CHECK(text_is(&doc.paragraphs.items[7].text, "After the table, a line\nbreak and a\ttab."));
    for (size_t k = 0; k < doc.paragraphs.len; k++) CHECK(sv_find(str_view(&doc.paragraphs.items[k].text), SV_LIT("Not body text"), 0) == SV_NPOS);
    // Not RTF at all.
    OfficeDocument not_rtf;
    office_doc_init(&not_rtf);
    Str err = STR_INIT;
    CHECK(!office_load_rtf((const unsigned char *)"hello", 5, &not_rtf, &err));
    CHECK(err.len != 0);
    str_free(&err);
    office_doc_free(&not_rtf);
    office_doc_free(&doc);
}

static void test_round_trip(void) {
    OfficeDocument doc;
    office_doc_init(&doc);
    CHECK(load(sv_from_cstr(kSample), &doc));
    // Edits the editor makes: a justified paragraph, a struck run, a
    // second table column's text.
    doc.paragraphs.items[7].align = DOC_ALIGN_JUSTIFY;
    DocFormat strike;
    doc_format_init(&strike);
    strike.strike = true;
    strike.underline = true;
    DocSpan struck = {0, 5, strike};
    array_push(&doc.paragraphs.items[7].spans, struck);
    str_set(office_table_cell(&doc.tables.items[0], 1, 1), SV_LIT("dee {braces} \\slash"));
    Str rtf = STR_INIT;
    Str err = STR_INIT;
    CHECK(office_save_rtf(&doc, &rtf, &err));
    CHECK(sv_starts_with(str_view(&rtf), SV_LIT("{\\rtf1")));
    CHECK(sv_find(str_view(&rtf), SV_LIT("heading 1;"), 0) != SV_NPOS);  // the style sheet names the headings
    OfficeDocument back;
    office_doc_init(&back);
    CHECK(load(str_view(&rtf), &back));
    CHECK(back.paragraphs.len == doc.paragraphs.len);
    for (size_t k = 0; k < doc.paragraphs.len; ++k) {
        const OfficePara *a = &doc.paragraphs.items[k], *pb = &back.paragraphs.items[k];
        if (!sv_eq(str_view(&a->text), str_view(&pb->text))) fprintf(stderr, "paragraph %zu: [%s] -> [%s]\n", k, str_cstr(&a->text), str_cstr(&pb->text));
        CHECK(sv_eq(str_view(&a->text), str_view(&pb->text)));
        CHECK(a->heading_level == pb->heading_level);
        CHECK(a->align == pb->align);
        CHECK(a->list_kind == pb->list_kind);
        CHECK((a->table_ref >= 0) == (pb->table_ref >= 0));
        // Every character's look survives (spans may be split differently).
        for (int col = 0; col < (int)a->text.len; ++col) {
            const DocSpan *sa = span_at(a, col), *sb = span_at(pb, col);
            DocFormat fa, fb;
            if (sa) fa = sa->fmt; else doc_format_init(&fa);
            if (sb) fb = sb->fmt; else doc_format_init(&fb);
            if (!doc_format_eq(&fa, &fb)) fprintf(stderr, "paragraph %zu col %d: look differs\n", k, col);
            CHECK(doc_format_eq(&fa, &fb));
        }
    }
    CHECK(back.tables.len == 1 && back.tables.items[0].rows == 2 && back.tables.items[0].cols == 2);
    CHECK(cell_is(&back.tables.items[0], 1, 1, "dee {braces} \\slash"));
    office_doc_free(&back);
    str_free(&err);
    str_free(&rtf);
    office_doc_free(&doc);
}

static void test_empty_and_edges(void) {
    // An empty document is one empty paragraph, and saves as RTF that loads.
    OfficeDocument doc;
    office_doc_init(&doc);
    CHECK(load(SV_LIT("{\\rtf1\\ansi }"), &doc));
    CHECK(doc.paragraphs.len == 1 && doc.paragraphs.items[0].text.len == 0);
    Str bytes = STR_INIT;
    Str err = STR_INIT;
    CHECK(office_save_rtf(&doc, &bytes, &err));
    OfficeDocument back;
    office_doc_init(&back);
    CHECK(load(str_view(&bytes), &back));
    CHECK(back.paragraphs.len == 1);
    // Text after the last \par is a paragraph of its own; an unknown {\*
    // destination and a field's instruction are skipped, its result kept.
    OfficeDocument two;
    office_doc_init(&two);
    CHECK(load(SV_LIT("{\\rtf1\\ansi one\\par {\\*\\mystery hidden}{\\field{\\*\\fldinst HYPERLINK \"x\"}{\\fldrslt shown}} two}"), &two));
    CHECK(two.paragraphs.len == 2);
    CHECK(text_is(&two.paragraphs.items[0].text, "one"));
    CHECK(text_is(&two.paragraphs.items[1].text, "shown two"));
    office_doc_free(&two);
    office_doc_free(&back);
    str_free(&err);
    str_free(&bytes);
    office_doc_free(&doc);
}

int main(int argc, char **argv) {
    // `mep-office-rtf-test IN.rtf OUT.rtf`: one file through the loader and
    // saver, for looking at what a save makes of a real document.
    if (argc == 3) {
        FILE *in = fopen(argv[1], "rb");
        if (!in) return 1;
        Str bytes = STR_INIT;
        char buf[4096];
        for (size_t n; (n = fread(buf, 1, sizeof buf, in)) > 0;) str_append_n(&bytes, buf, n);
        fclose(in);
        OfficeDocument doc;
        office_doc_init(&doc);
        Str err = STR_INIT;
        if (!office_load_rtf((const unsigned char *)bytes.ptr, bytes.len, &doc, &err)) {
            fprintf(stderr, "%s\n", str_cstr(&err));
            str_free(&err);
            office_doc_free(&doc);
            str_free(&bytes);
            return 1;
        }
        for (size_t k = 0; k < doc.paragraphs.len; k++) {
            const OfficePara *p = &doc.paragraphs.items[k];
            printf("%d%s| %s\n", p->heading_level, p->table_ref >= 0 ? " [table]" : p->image_ref >= 0 ? " [image]" : "", str_cstr(&p->text));
        }
        Str out = STR_INIT;
        int rc = 0;
        if (!office_save_rtf(&doc, &out, &err)) {
            rc = 1;
        } else {
            FILE *o = fopen(argv[2], "wb");
            if (!o) {
                rc = 1;
            } else {
                if (out.len) fwrite(out.ptr, 1, out.len, o);
                fclose(o);
            }
        }
        str_free(&out);
        str_free(&err);
        office_doc_free(&doc);
        str_free(&bytes);
        return rc;
    }
    test_load();
    test_round_trip();
    test_empty_and_edges();
    printf("office rtf tests passed\n");
    return 0;
}
