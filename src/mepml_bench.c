// Persistent benchmarks for everything mepml does without a window: the
// parser, the editor's highlight spans, every exporter and importer, the
// language server's analyses and the tree-sitter grammar. Run by `just
// bench-mepml` (and `just bench`), results appended to
// bench_results/history.jsonl like the other bench binaries -- see
// plans/MEPML_PERFORMANCE_PLAN.md for what they found.
//
// Every scenario records the *median* of several runs of one operation,
// with n = the document's line count, so ops_per_sec reads as lines per
// second and scenarios at different sizes compare directly: a linear
// pass holds it flat as the document grows, a quadratic one halves it
// every time the size doubles.
//
// The corpora are generated (a *.mepml a user wrote is not something a
// benchmark can depend on), in two families: `synth_N`, N lines of a
// realistic mix of every construct test.mepml uses, and `patho_*`, one
// construct pushed hard (a huge table, thousands of footnotes, deep
// nesting, one enormous paragraph ...) to find what scales badly. The
// repo's own test.mepml runs too, as the real-document anchor.
//
//   mep-mepml-bench [--no-record] [--quick] [--only SUBSTR] [--dump CORPUS]
//
// --dump writes one corpus to stdout instead of benchmarking (for
// bisecting a slow case with another tool).
#include <tree_sitter/api.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "bench_util.h"
#include "mepml_doc.h"
#include "mepml_export.h"
#include "mepml_import.h"
#include "mepml_import_rtf.h"
#include "mepml_lsp.h"
#include "mepml_slides.h"

const TSLanguage *tree_sitter_mepml(void);

static StrView sv_of(const Str *s) { return sv_make(s->ptr, s->len); }
#define SV(lit) sv_from_cstr(lit)

static const char *const kBinary = "mepml_bench";

static const char *g_only = "";
static const char *g_dump = "";
static Str g_tmp;
static BenchSession *g_session;

static void split_lines(StrView text, StrList *lines) {
    size_t start = 0;
    while (start <= text.len) {
        const size_t nl = sv_find_char(text, '\n', start);
        if (nl == SV_NPOS) {
            if (start < text.len) strlist_push(lines, sv_tail(text, start));
            break;
        }
        strlist_push(lines, sv_sub(text, start, nl - start));
        start = nl + 1;
    }
}

static void join_lines(const StrList *lines, Str *s) {
    for (size_t i = 0; i < lines->len; i++) {
        str_append(s, sv_of(&lines->items[i]));
        str_push(s, '\n');
    }
}

// Times `fn` several times and records the median, with n = `lines`.
static void measure(const Str *corpus, const char *what, size_t lines, BenchFn fn, void *ctx) {
    Str scenario = str_from(sv_of(corpus));
    str_push(&scenario, '/');
    str_append_cstr(&scenario, what);
    if (!*g_only || sv_find(sv_of(&scenario), SV(g_only), 0) != SV_NPOS) bench_measure(g_session, str_cstr(&scenario), (long long)lines, fn, ctx);
    str_free(&scenario);
}

static void tmp_path(const char *name, Str *out) {
    str_set(out, sv_of(&g_tmp));
    if (out->len > 0 && out->ptr[out->len - 1] != '/') str_push(out, '/');
    str_append_cstr(out, name);
}

// --- Corpora ---------------------------------------------------------------

static void push_fmt(StrList *l, const char *fmt, ...) MEP_PRINTF(2, 3);
static void push_fmt(StrList *l, const char *fmt, ...) {
    Str s = STR_INIT;
    va_list ap;
    va_start(ap, fmt);
    str_vappendf(&s, fmt, ap);
    va_end(ap);
    strlist_push(l, sv_of(&s));
    str_free(&s);
}

// One realistic section (~70 lines) using every construct test.mepml does.
static void section(int i, StrList *s) {
    push_fmt(s, "> Section %d heading", i);
    strlist_push_cstr(s, "");
    push_fmt(s, "Here, section %d has some _underlined_ text and *bold text* and `verbatim %d` and a [link|https://example.com/%d]. Also ~italic~ and ^sup^ and ,,sub,, and",
             i, i, i);
    strlist_push_cstr(s, "<small> and >big< and |mono| and =highlight= and -strike- and +insert+ and !delete!. Some");
    push_fmt(s, "\\f(Helvetica, \\fs(12, Helvetica, size 12)) text, \\color(red, red text) and a \\fn(footnote %d) with a citation \\cite(key%d) and \\citep(key%d).", i,
             i, i / 2);
    strlist_push_cstr(s, "");
    push_fmt(s, "Inline math $x_%d^2 + y^2 = r^2$ and \\(\\frac{a_%d}{b}\\) then display math:", i, i);
    strlist_push_cstr(s, "$$");
    push_fmt(s, "  \\int_0^{%d} e^{-x^2} dx = \\sum_{k=0}^{\\infty} \\frac{(-1)^k}{k!}", i);
    strlist_push_cstr(s, "$$");
    push_fmt(s, "\\alttext(An integral for section %d)", i);
    static const char *const kMid[] = {"",
                                       "- first item with *bold* inside",
                                       "- second item",
                                       "  - a nested item",
                                       "  - [ ] an open task",
                                       "  - [x] a finished task",
                                       "1. numbered",
                                       "2. and another",
                                       ""};
    for (size_t k = 0; k < sizeof kMid / sizeof kMid[0]; k++) strlist_push_cstr(s, kMid[k]);
    push_fmt(s, ">> Subsection %d.1", i);
    strlist_push_cstr(s, "");
    strlist_push_cstr(s, "| Left | Centre | Right |");
    strlist_push_cstr(s, "| :--- | :----: | ----: |");
    push_fmt(s, "| a%d | b | 1 |", i);
    strlist_push_cstr(s, "| `c` | *d* | 2.50 |");
    strlist_push_cstr(s, "| a longer cell | >big< | 100 |");
    push_fmt(s, "\\caption(Table for section %d)", i);
    strlist_push_cstr(s, "");
    strlist_push_cstr(s, "// A comment about the block to come");
    strlist_push_cstr(s, "//? Option: Option1=value1");
    strlist_push_cstr(s, "```{python, eval=true}");
    push_fmt(s, "for i in range(%d):", i);
    strlist_push_cstr(s, "    print(i * i)");
    strlist_push_cstr(s, "```");
    strlist_push_cstr(s, "// result_begin:");
    strlist_push_cstr(s, "// 0");
    strlist_push_cstr(s, "// 1");
    strlist_push_cstr(s, "// result_end");
    strlist_push_cstr(s, "");
    push_fmt(s, "// NOTE: a callout in section %d", i);
    strlist_push_cstr(s, "");
    push_fmt(s, "\\image(./figures/fig%d.png)", i);
    push_fmt(s, "\\caption(Figure for section %d)", i);
    push_fmt(s, "\\alttext(Alt text %d)", i);
    strlist_push_cstr(s, "");
    push_fmt(s, "\\glossary(Term %d, The body of definition %d, with a comma.)", i, i);
    strlist_push_cstr(s, "");
    push_fmt(s, "This paragraph is \\when(html, a web page) \\otherwise(not a web page) in section %d.", i);
    strlist_push_cstr(s, "");
    push_fmt(s, "\\citation(key%d,", i);
    push_fmt(s, "  author = Author %d,", i);
    push_fmt(s, "  title = {Title %d},", i);
    strlist_push_cstr(s, "  year = 1999");
    strlist_push_cstr(s, ")");
    strlist_push_cstr(s, "");
    strlist_push_cstr(s, "-------------------------------------------------------------------------------");
    strlist_push_cstr(s, "");
}

static void header(StrList *l) {
    static const char *const k[] = {"//? Title: A Benchmark Document",
                                    "",
                                    "\\abstract(",
                                    "This document exercises *every* construct mepml has, from ~inline markup~ and",
                                    "$e^{i\\pi} + 1 = 0$ to executable code blocks.",
                                    ")",
                                    "",
                                    "\\toc",
                                    "",
                                    "\\define(glossary(term, body),",
                                    "\\raw(html, <div class=\"definition\">)",
                                    "",
                                    "*Definition (#term).* #body",
                                    "",
                                    "\\raw(html, </div>)",
                                    ")",
                                    ""};
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) strlist_push_cstr(l, k[i]);
}

static void synth(size_t target_lines, StrList *l) {
    header(l);
    for (int i = 1; l->len < target_lines; i++) section(i, l);
    strlist_push_cstr(l, "\\bibliography");
}

// The same sections, each wrapped as a slide.
static void slides(int count, StrList *l) {
    strlist_push_cstr(l, "//? Title: A Benchmark Deck");
    strlist_push_cstr(l, "");
    for (int i = 1; i <= count; i++) {
        strlist_push_cstr(l, "\\slide(");
        push_fmt(l, ">> Slide %d", i);
        push_fmt(l, "- a point with *bold* and $x^%d$", i);
        push_fmt(l, "- another point \\fn(note %d)", i);
        strlist_push_cstr(l, "");
        strlist_push_cstr(l, "| a | b |");
        strlist_push_cstr(l, "| - | - |");
        push_fmt(l, "| %d | 2 |", i);
        strlist_push_cstr(l, ")");
        strlist_push_cstr(l, "");
    }
}

static void huge_table(int rows, StrList *l) {
    strlist_push_cstr(l, "> Big table");
    strlist_push_cstr(l, "");
    strlist_push_cstr(l, "| c1 | c2 | c3 | c4 | c5 | c6 | c7 | c8 |");
    strlist_push_cstr(l, "| --- | :---: | ---: | --- | --- | --- | --- | --- |");
    for (int r = 0; r < rows; r++) push_fmt(l, "| *%d* | `v%d` | %d.5 | $x_{%d}$ | a | b | ~c~ | d |", r, r, r, r);
    strlist_push_cstr(l, "\\caption(A very large table)");
}

static void many_notes(int count, StrList *l) {
    strlist_push_cstr(l, "> Notes");
    strlist_push_cstr(l, "");
    for (int i = 0; i < count; i++) {
        push_fmt(l, "Sentence %d with a note \\fn(note %d) and \\cite(k%d) and \\citep(k%d).", i, i, i, i / 3);
        if (i % 5 == 4) strlist_push_cstr(l, "");
    }
    strlist_push_cstr(l, "");
    for (int i = 0; i < count; i++) push_fmt(l, "\\citation(k%d, author = A%d, title = {T%d}, year = 2000)", i, i, i);
    strlist_push_cstr(l, "");
    strlist_push_cstr(l, "\\bibliography");
}

static void many_headings(int count, StrList *l) {
    strlist_push_cstr(l, "\\toc");
    strlist_push_cstr(l, "");
    for (int i = 0; i < count; i++) {
        const int level = 1 + i % 3;
        push_fmt(l, "%.*s Heading %d", level, ">>>", i);
        strlist_push_cstr(l, "");
        push_fmt(l, "Text under heading %d.", i);
        strlist_push_cstr(l, "");
    }
}

static void many_math(int count, StrList *l) {
    strlist_push_cstr(l, "> Maths");
    strlist_push_cstr(l, "");
    Str para = STR_INIT;
    for (int i = 0; i < count; i++) {
        str_appendf(&para, "term $a_{%d} = \\frac{%d}{2}$ ", i, i);
        if (i % 6 == 5) {
            strlist_push(l, sv_of(&para));
            str_clear(&para);
        }
        if (i % 30 == 29) {
            strlist_push_cstr(l, "");
            push_fmt(l, "\\[ \\sum_{k=0}^{%d} k^2 = \\frac{n(n+1)(2n+1)}{6} \\]", i);
            strlist_push_cstr(l, "");
        }
    }
    strlist_push(l, sv_of(&para));
    str_free(&para);
}

static void many_user_commands(int count, StrList *l) {
    strlist_push_cstr(l, "\\define(box(title, body), \\raw(html, <div class=\"box\">)*#title* #body\\raw(html, </div>))");
    strlist_push_cstr(l, "\\define(twice(x), \\box(#x, \\box(#x, #x)))");
    strlist_push_cstr(l, "");
    for (int i = 0; i < count; i++) {
        push_fmt(l, "Call %d: \\twice(item %d) and \\when(html, web) \\otherwise(print).", i, i);
        if (i % 4 == 3) strlist_push_cstr(l, "");
    }
}

// One paragraph of `words` words on a single line.
static void long_line(int words, StrList *l) {
    Str line = STR_INIT;
    for (int i = 0; i < words; i++) {
        if (i % 7 == 0) str_append_cstr(&line, "*bold* ");
        else if (i % 11 == 0) str_appendf(&line, "$x_%d$ ", i);
        else str_append_cstr(&line, "word ");
    }
    strlist_push_cstr(l, "> Long");
    strlist_push_cstr(l, "");
    strlist_push(l, sv_of(&line));
    str_free(&line);
}

static void deep_nesting(int depth, StrList *l) {
    Str s = STR_INIT;
    for (int i = 0; i < depth; i++) str_append_cstr(&s, "\\color(red, *");
    str_append_cstr(&s, "core");
    for (int i = 0; i < depth; i++) str_append_cstr(&s, "*)");
    strlist_push_cstr(l, "> Deep");
    strlist_push_cstr(l, "");
    strlist_push(l, sv_of(&s));
    str_free(&s);
}

// Unclosed constructs: the recovery path a document mid-edit is always in.
static void unclosed(size_t target_lines, StrList *l) {
    synth(target_lines, l);
    for (size_t i = 0; i < l->len; i += 97) str_append_cstr(&l->items[i], " *unclosed \\fn(open $x^2");
}

typedef struct Corpus {
    Str name;
    StrList lines;
    StrView *views;
} Corpus;

static Corpus *corpus_new(const char *name) {
    Corpus *c = calloc(1, sizeof *c);
    c->name = str_from_cstr(name);
    return c;
}

static void corpus_done(Corpus *c) {
    c->views = calloc(c->lines.len ? c->lines.len : 1, sizeof *c->views);
    for (size_t i = 0; i < c->lines.len; i++) c->views[i] = sv_of(&c->lines.items[i]);
}

static void corpus_free(Corpus *c) {
    str_free(&c->name);
    strlist_free(&c->lines);
    free(c->views);
    free(c);
}

// --- Scenario groups -------------------------------------------------------

typedef struct Work {
    const Corpus *c;
    const MepmlDocument *doc;
    StrView text, path;
    bool flag;
    int line, col;
    TSParser *parser;
} Work;

static bool read_lines(void *ctx, StrView path, StrList *out) {
    (void)ctx;
    Str p = str_from(path);
    Str text = STR_INIT;
    const bool ok = fs_read_file(str_cstr(&p), &text);
    if (ok) {
        StrView rest = sv_of(&text);
        while (rest.len > 0) {
            const size_t nl = sv_find_char(rest, '\n', 0);
            if (nl == SV_NPOS) {
                strlist_push(out, rest);
                break;
            }
            strlist_push(out, sv_sub(rest, 0, nl));
            rest = sv_tail(rest, nl + 1);
        }
    }
    str_free(&text);
    str_free(&p);
    return ok;
}

static bool read_nothing(void *ctx, StrView path, StrList *out) {
    (void)ctx;
    (void)path;
    (void)out;
    return false;
}

static void op_parse(void *ctx) {
    const Work *w = ctx;
    MepmlDocument d;
    mepml_document_init(&d);
    mepml_parse(w->c->views, w->c->lines.len, false, &d);
    mepml_document_free(&d);
}

static void op_parse_with_imports(void *ctx) {
    const Work *w = ctx;
    const MepmlReader r = {read_lines, NULL};
    MepmlDocument d;
    mepml_document_init(&d);
    mepml_parse_with_imports(w->path, w->c->views, w->c->lines.len, &r, &d);
    mepml_document_free(&d);
}

static void highlight(const MepmlDocument *doc) {
    MepmlSpans spans;
    memset(&spans, 0, sizeof spans);
    mepml_highlight(doc, NULL, NULL, NULL, &spans);
    mepml_spans_free(&spans);
}

static void op_highlight(void *ctx) { highlight(((const Work *)ctx)->doc); }

static void op_parse_plus_highlight(void *ctx) {
    const Work *w = ctx;
    MepmlDocument d;
    mepml_document_init(&d);
    mepml_parse(w->c->views, w->c->lines.len, false, &d);
    highlight(&d);
    mepml_document_free(&d);
}

static void op_block_labels(void *ctx) {
    StrList l = STRLIST_INIT;
    mepml_block_labels(((const Work *)ctx)->doc, &l);
    strlist_free(&l);
}

static void op_render_toc(void *ctx) {
    MepmlRenderedLines l = {NULL, 0, 0};
    mepml_render_toc(((const Work *)ctx)->doc, 80, &l);
    mepml_rendered_lines_free(&l);
}

static void op_render_bibliography(void *ctx) {
    MepmlRenderedLines l = {NULL, 0, 0};
    mepml_render_bibliography(((const Work *)ctx)->doc, 80, &l);
    mepml_rendered_lines_free(&l);
}

static void op_slides(void *ctx) {
    const Work *w = ctx;
    MepmlSlides l = {NULL, 0, 0};
    mepml_slides(w->doc, (int)w->c->lines.len, &l);
    mepml_slides_free(&l);
}

static void op_export_hidden(void *ctx) {
    MepmlBools l = {NULL, 0, 0};
    mepml_export_hidden(((const Work *)ctx)->doc, &l);
    free(l.items);
}

static void bench_core(const Corpus *c) {
    const size_t n = c->lines.len;
    MepmlDocument doc;
    mepml_document_init(&doc);
    mepml_parse(c->views, n, false, &doc);
    Str file = STR_INIT;
    tmp_path("doc.mepml", &file);
    Work w = {c, &doc, {0}, sv_of(&file), false, 0, 0, NULL};
    measure(&c->name, "parse", n, op_parse, &w);
    // The same document through the \import path the editor scan takes.
    measure(&c->name, "parse_with_imports", n, op_parse_with_imports, &w);
    measure(&c->name, "highlight", n, op_highlight, &w);
    // What the editor does on one keystroke: parse + highlight spans.
    measure(&c->name, "parse_plus_highlight", n, op_parse_plus_highlight, &w);
    measure(&c->name, "block_labels", n, op_block_labels, &w);
    measure(&c->name, "render_toc", n, op_render_toc, &w);
    measure(&c->name, "render_bibliography", n, op_render_bibliography, &w);
    measure(&c->name, "slides", n, op_slides, &w);
    measure(&c->name, "export_hidden", n, op_export_hidden, &w);
    str_free(&file);
    mepml_document_free(&doc);
}

static void parse_for_html(const Work *w, MepmlDocument *d) {
    const MepmlReader r = {read_nothing, NULL};
    const StrView tags[] = {SV("html")};
    mepml_parse_for_export(w->path, w->c->views, w->c->lines.len, &r, tags, 1, d);
}

static void op_parse_for_export(void *ctx) {
    MepmlDocument d;
    mepml_document_init(&d);
    parse_for_html(ctx, &d);
    mepml_document_free(&d);
}

typedef void (*TextOp)(const MepmlDocument *, Str *);
typedef void (*TextInOp)(const MepmlDocument *, StrView, Str *);

static void html_default(const MepmlDocument *doc, Str *out) {
    const MepmlHtmlOptions o = mepml_html_options_default();
    mepml_to_html(doc, &o, out);
}
static void slides_html_default(const MepmlDocument *doc, Str *out) {
    const MepmlHtmlOptions o = mepml_html_options_default();
    mepml_to_slides_html(doc, &o, out);
}

#define TEXT_OP(name, fn)                     \
    static void name(void *ctx) {             \
        Str out = STR_INIT;                   \
        fn(((const Work *)ctx)->doc, &out);   \
        str_free(&out);                       \
    }
#define TEXT_IN_OP(name, fn)                                         \
    static void name(void *ctx) {                                    \
        Str out = STR_INIT;                                          \
        fn(((const Work *)ctx)->doc, sv_of(&g_tmp), &out);           \
        str_free(&out);                                              \
    }
TEXT_OP(op_to_html, html_default)
TEXT_OP(op_to_slides_html, slides_html_default)
TEXT_IN_OP(op_to_latex, mepml_to_latex)
TEXT_OP(op_to_markdown, mepml_to_markdown)
TEXT_OP(op_to_org, mepml_to_org)
TEXT_IN_OP(op_to_rtf, mepml_to_rtf)
TEXT_OP(op_to_text, mepml_to_plain_text)

static void write_package(const Work *w, const char *name, bool (*fn)(const MepmlDocument *, const char *, StrView, Str *)) {
    Str path = STR_INIT, err = STR_INIT;
    tmp_path(name, &path);
    (void)fn(w->doc, str_cstr(&path), sv_of(&g_tmp), &err);
    str_free(&err);
    str_free(&path);
}

static void op_write_docx(void *ctx) { write_package(ctx, "o.docx", mepml_write_docx); }
static void op_write_odt(void *ctx) { write_package(ctx, "o.odt", mepml_write_odt); }

static void op_write_pptx(void *ctx) {
    const Work *w = ctx;
    Str path = STR_INIT, err = STR_INIT;
    tmp_path("o.pptx", &path);
    (void)mepml_write_pptx(w->doc, sv_of(&path), sv_of(&g_tmp), &err);
    str_free(&err);
    str_free(&path);
}

static void op_to_beamer(void *ctx) {
    Str out = STR_INIT, err = STR_INIT;
    (void)mepml_to_beamer(((const Work *)ctx)->doc, sv_of(&g_tmp), &out, &err);
    str_free(&out);
    str_free(&err);
}

static void bench_export(const Corpus *c) {
    const size_t n = c->lines.len;
    Str file = STR_INIT;
    tmp_path("doc.mepml", &file);
    Work w = {c, NULL, {0}, sv_of(&file), false, 0, 0, NULL};
    measure(&c->name, "parse_for_export_html", n, op_parse_for_export, &w);
    MepmlDocument doc;
    mepml_document_init(&doc);
    parse_for_html(&w, &doc);
    w.doc = &doc;
    measure(&c->name, "to_html", n, op_to_html, &w);
    measure(&c->name, "to_slides_html", n, op_to_slides_html, &w);
    measure(&c->name, "to_latex", n, op_to_latex, &w);
    measure(&c->name, "to_markdown", n, op_to_markdown, &w);
    measure(&c->name, "to_org", n, op_to_org, &w);
    measure(&c->name, "to_rtf", n, op_to_rtf, &w);
    measure(&c->name, "to_text", n, op_to_text, &w);
    measure(&c->name, "write_docx", n, op_write_docx, &w);
    measure(&c->name, "write_odt", n, op_write_odt, &w);
    if (mepml_is_presentation(&doc)) {
        measure(&c->name, "write_pptx", n, op_write_pptx, &w);
        measure(&c->name, "to_beamer", n, op_to_beamer, &w);
    }
    mepml_document_free(&doc);
    str_free(&file);
}

#define FROM_OP(name, fn)                       \
    static void name(void *ctx) {               \
        Str out = STR_INIT;                     \
        fn(((const Work *)ctx)->text, &out);    \
        str_free(&out);                         \
    }
FROM_OP(op_from_markdown, mepml_from_markdown)
FROM_OP(op_from_org, mepml_from_org)
FROM_OP(op_from_html, mepml_from_html)

static void op_from_rtf(void *ctx) {
    Str out = STR_INIT;
    mepml_rtf_import(((const Work *)ctx)->text, sv_make(NULL, 0), sv_make(NULL, 0), &out);
    str_free(&out);
}

static void op_from_docx(void *ctx) {
    Str out = STR_INIT, err = STR_INIT, media = STR_INIT;
    tmp_path("media", &media);
    (void)mepml_from_office(((const Work *)ctx)->text, false, sv_of(&media), SV("media"), &out, &err);
    str_free(&media);
    str_free(&out);
    str_free(&err);
}

static void bench_import(const Corpus *c) {
    const size_t n = c->lines.len;
    MepmlDocument doc;
    mepml_document_init(&doc);
    mepml_parse(c->views, n, false, &doc);
    Str md = STR_INIT, org = STR_INIT, html = STR_INIT, rtf = STR_INIT;
    mepml_to_markdown(&doc, &md);
    mepml_to_org(&doc, &org);
    html_default(&doc, &html);
    mepml_to_rtf(&doc, sv_of(&g_tmp), &rtf);
    Work w = {c, &doc, sv_of(&md), {0}, false, 0, 0, NULL};
    measure(&c->name, "from_markdown", n, op_from_markdown, &w);
    w.text = sv_of(&org);
    measure(&c->name, "from_org", n, op_from_org, &w);
    w.text = sv_of(&html);
    measure(&c->name, "from_html", n, op_from_html, &w);
    w.text = sv_of(&rtf);
    measure(&c->name, "from_rtf", n, op_from_rtf, &w);
    Str docx = STR_INIT, err = STR_INIT;
    tmp_path("rt.docx", &docx);
    if (mepml_write_docx(&doc, str_cstr(&docx), sv_of(&g_tmp), &err)) {
        Str bytes = STR_INIT;
        fs_read_file(str_cstr(&docx), &bytes);
        w.text = sv_of(&bytes);
        measure(&c->name, "from_docx", n, op_from_docx, &w);
        str_free(&bytes);
    }
    str_free(&docx);
    str_free(&err);
    str_free(&md);
    str_free(&org);
    str_free(&html);
    str_free(&rtf);
    mepml_document_free(&doc);
}

static MepmlLspOpts lsp_opts(void) {
    MepmlLspOpts o;
    memset(&o, 0, sizeof o);
    o.check_files = false;
    return o;
}

static void op_lsp_diagnostics(void *ctx) {
    const Work *w = ctx;
    const MepmlLspOpts o = lsp_opts();
    MepmlLspDiags l = {NULL, 0, 0};
    mepml_lsp_diagnostics(w->c->views, w->c->lines.len, &o, &l);
    mepml_lsp_diags_free(&l);
}

static void op_lsp_symbols(void *ctx) {
    const Work *w = ctx;
    MepmlLspSyms l = {NULL, 0, 0};
    mepml_lsp_symbols(w->c->views, w->c->lines.len, &l);
    mepml_lsp_syms_free(&l);
}

static void op_lsp_folds(void *ctx) {
    const Work *w = ctx;
    MepmlLspFoldList l = {NULL, 0, 0};
    mepml_lsp_folds(w->c->views, w->c->lines.len, &l);
    free(l.items);
}

static void op_lsp_format(void *ctx) {
    const Work *w = ctx;
    MepmlLspEdits l = {NULL, 0, 0};
    mepml_lsp_format(w->c->views, w->c->lines.len, &l);
    mepml_lsp_edits_free(&l);
}

static void op_lsp_completion(void *ctx) {
    const Work *w = ctx;
    const MepmlLspOpts o = lsp_opts();
    MepmlLspItems l = {NULL, 0, 0};
    mepml_lsp_completions(w->c->views, w->c->lines.len, w->line, w->col, &o, &l);
    mepml_lsp_items_free(&l);
}

static void op_lsp_hover(void *ctx) {
    const Work *w = ctx;
    const MepmlLspOpts o = lsp_opts();
    MepmlLspHoverResult h;
    mepml_lsp_hover_init(&h);
    mepml_lsp_hover(w->c->views, w->c->lines.len, w->line, w->col, &o, &h);
    mepml_lsp_hover_free(&h);
}

static void bench_lsp(const Corpus *c) {
    const size_t n = c->lines.len;
    const int mid = (int)(n / 2);
    const size_t mid_len = c->lines.items[mid].len;
    Work w = {c, NULL, {0}, {0}, false, mid, (int)(mid_len < 10 ? mid_len : 10), NULL};
    measure(&c->name, "lsp_diagnostics", n, op_lsp_diagnostics, &w);
    measure(&c->name, "lsp_symbols", n, op_lsp_symbols, &w);
    measure(&c->name, "lsp_folds", n, op_lsp_folds, &w);
    measure(&c->name, "lsp_format", n, op_lsp_format, &w);
    measure(&c->name, "lsp_completion", n, op_lsp_completion, &w);
    measure(&c->name, "lsp_hover", n, op_lsp_hover, &w);
}

static void op_ts_parse(void *ctx) {
    const Work *w = ctx;
    TSTree *tree = ts_parser_parse_string(w->parser, NULL, w->text.ptr, (uint32_t)w->text.len);
    ts_tree_delete(tree);
}

static void bench_tree_sitter(const Corpus *c) {
    Str text = STR_INIT;
    join_lines(&c->lines, &text);
    TSParser *parser = ts_parser_new();
    ts_parser_set_language(parser, tree_sitter_mepml());
    Work w = {c, NULL, sv_of(&text), {0}, false, 0, 0, parser};
    measure(&c->name, "ts_parse", c->lines.len, op_ts_parse, &w);
    ts_parser_delete(parser);
    str_free(&text);
}

static void run_scaling(void *ctx) {
    const Corpus *c = ctx;
    bench_core(c);
    bench_tree_sitter(c);
    bench_lsp(c);
    bench_export(c);
    bench_import(c);
}

static void run_patho(void *ctx) {
    const Corpus *c = ctx;
    bench_core(c);
    bench_tree_sitter(c);
    bench_lsp(c);
    bench_export(c);
}

int main(int argc, char **argv) {
    BenchSession session;
    bench_session_init(&session, argc, argv, kBinary);
    g_session = &session;
    for (size_t i = 0; i < session.rest.len; i++) {
        if (strcmp(session.rest.items[i], "--only") == 0 && i + 1 < session.rest.len) g_only = session.rest.items[++i];
        else if (strcmp(session.rest.items[i], "--dump") == 0 && i + 1 < session.rest.len) g_dump = session.rest.items[++i];
    }
    const bool quick = session.quick;
    fs_temp_dir(&g_tmp);
    if (g_tmp.len > 0 && g_tmp.ptr[g_tmp.len - 1] != '/') str_push(&g_tmp, '/');
    str_append_cstr(&g_tmp, "mep-mepml-bench");
    {
        Str media = STR_INIT;
        tmp_path("media", &media);
        fs_mkdir_p(str_cstr(&media));
        str_free(&media);
    }

    ARRAY(Corpus *) all = ARRAY_INIT;
    size_t scaling_count = 0;
    {
        Str text = STR_INIT;
        if (fs_read_file(MEPML_REFERENCE_FILE, &text) && text.len > 0) {
            Corpus *c = corpus_new("test_mepml");
            split_lines(sv_of(&text), &c->lines);
            array_push(&all, c);
        }
        str_free(&text);
    }
    const size_t sizes[] = {1000, 4000, 16000};
    for (size_t s = 0; s < (quick ? 2u : 3u); s++) {
        char name[32];
        snprintf(name, sizeof name, "synth_%zu", sizes[s]);
        Corpus *c = corpus_new(name);
        synth(sizes[s], &c->lines);
        array_push(&all, c);
    }
    scaling_count = all.len;
    // Pathological shapes, each at two sizes so the growth shows.
#define PATHO(nm, call)              \
    do {                             \
        Corpus *c = corpus_new(nm);  \
        call;                        \
        array_push(&all, c);         \
    } while (0)
    PATHO("patho_table_500", huge_table(500, &c->lines));
    PATHO("patho_table_2000", huge_table(2000, &c->lines));
    PATHO("patho_notes_500", many_notes(500, &c->lines));
    PATHO("patho_notes_2000", many_notes(2000, &c->lines));
    PATHO("patho_headings_500", many_headings(500, &c->lines));
    PATHO("patho_headings_2000", many_headings(2000, &c->lines));
    PATHO("patho_math_1000", many_math(1000, &c->lines));
    PATHO("patho_math_4000", many_math(4000, &c->lines));
    PATHO("patho_usercmd_250", many_user_commands(250, &c->lines));
    PATHO("patho_usercmd_1000", many_user_commands(1000, &c->lines));
    PATHO("patho_longline_5k", long_line(5000, &c->lines));
    PATHO("patho_longline_20k", long_line(20000, &c->lines));
    PATHO("patho_nesting_50", deep_nesting(50, &c->lines));
    PATHO("patho_nesting_200", deep_nesting(200, &c->lines));
    PATHO("patho_unclosed_4000", unclosed(4000, &c->lines));
    PATHO("patho_slides_100", slides(100, &c->lines));
    PATHO("patho_slides_400", slides(400, &c->lines));
#undef PATHO
    for (size_t i = 0; i < all.len; i++) corpus_done(all.items[i]);
    int status = 0;
    if (*g_dump) {
        status = 1;
        for (size_t i = 0; i < all.len; i++) {
            if (!sv_eq_cstr(sv_of(&all.items[i]->name), g_dump)) continue;
            Str text = STR_INIT;
            join_lines(&all.items[i]->lines, &text);
            fputs(str_cstr(&text), stdout);
            str_free(&text);
            status = 0;
            break;
        }
        if (status) fprintf(stderr, "no corpus named %s\n", g_dump);
    } else {
        // Entry ids are mepml/<corpus>; the recorded scenario names stay
        // <corpus>/<path> as they always were, so history keeps comparing.
        for (size_t i = 0; i < all.len; i++) {
            Str id = str_from_cstr("mepml/");
            str_append(&id, sv_of(&all.items[i]->name));
            bench_add(&session, str_cstr(&id), i < scaling_count ? run_scaling : run_patho, all.items[i]);
            str_free(&id);
        }
        status = bench_run(&session);
        fs_remove_all(str_cstr(&g_tmp));
    }
    for (size_t i = 0; i < all.len; i++) corpus_free(all.items[i]);
    array_free(&all);
    str_free(&g_tmp);
    bench_session_free(&session);
    return status;
}
