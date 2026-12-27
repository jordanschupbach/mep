// Document workloads for the headless benchmark suite.
#include "bench/fixtures.h"
#include "bench/register.h"

#include "html_doc.h"
#include "org_doc.h"
#include "svg_raster.h"

#include <stdio.h>

static Str read_fixture(const char *relative) {
    Str path = bench_repo_path(sv_from_cstr(relative));
    Str text = bench_read_file_or_empty(str_cstr(&path));
    str_free(&path);
    return text;
}

typedef ARRAY(StrView) LineViews;

static void measure_outline(void *context) {
    const LineViews *lines = context;
    OrgDocOutline outline;
    org_outline_init(&outline);
    org_parse_outline(lines->items, lines->len, &outline);
    org_outline_free(&outline);
}

static void bench_org(void *context) {
    BenchSession *session = context;
    Str text = read_fixture("src/bench/data/sample.org.txt");
    StrList split = bench_split_lines(str_view(&text));
    LineViews source = ARRAY_INIT;
    array_reserve(&source, split.len);
    for (size_t i = 0; i < split.len; i++) array_push(&source, str_view(&split.items[i]));

    const size_t counts[] = {2000, 20000};
    for (size_t i = 0; i < sizeof counts / sizeof counts[0]; i++) {
        size_t count = counts[i];
        StrList grown = bench_grow_lines(source.items, source.len, count);
        LineViews views = ARRAY_INIT;
        array_reserve(&views, grown.len);
        for (size_t j = 0; j < grown.len; j++) array_push(&views, str_view(&grown.items[j]));
        char scenario[32];
        snprintf(scenario, sizeof scenario, "outline_%zu", count);
        bench_measure(session, scenario, (long long)count, measure_outline, &views);
        array_free(&views);
        strlist_free(&grown);
    }
    array_free(&source);
    strlist_free(&split);
    str_free(&text);
}

typedef struct HtmlWorkload {
    StrView text;
    bool style;
} HtmlWorkload;

static void measure_html(void *context) {
    const HtmlWorkload *workload = context;
    HtmlDoc doc;
    html_doc_init(&doc);
    html_parse(workload->text, &doc, true, workload->style);
    html_doc_free(&doc);
}

static void bench_html(void *context) {
    BenchSession *session = context;
    Str html = read_fixture("examples/language/orgmode_example.html");
    if (html.len) {
        HtmlWorkload workload = {str_view(&html), true};
        long long kb = (long long)(html.len / 1024);
        bench_measure(session, "parse_and_style_page", kb, measure_html, &workload);
        workload.style = false;
        bench_measure(session, "parse_only_page", kb, measure_html, &workload);
    }
    str_free(&html);
}

static void measure_svg(void *context) {
    const Str *svg = context;
    unsigned char *rgba = NULL;
    int w = 0, h = 0;
    Str err = STR_INIT;
    svg_raster_rasterize((const unsigned char *)svg->ptr, svg->len, &rgba, &w, &h, &err, NULL, 0, 4096, 0);
    free(rgba);
    str_free(&err);
}

static void bench_svg(void *context) {
    Str svg = str_from(SV_LIT("<svg xmlns='http://www.w3.org/2000/svg' width='1600' height='1000' viewBox='0 0 1600 1000'>"));
    BenchRng rng = BENCH_RNG_INIT;
    for (int i = 0; i < 2000; i++) {
        size_t x = bench_rng_below(&rng, 1600);
        size_t y = bench_rng_below(&rng, 1000);
        if (i % 2) {
            size_t radius = 5 + bench_rng_below(&rng, 40);
            str_appendf(&svg, "<circle cx='%zu' cy='%zu' r='%zu' fill='#3a7' fill-opacity='0.5' stroke='#123'/>",
                        x, y, radius);
        } else {
            size_t coordinates[6];
            for (size_t j = 0; j < 6; j++) coordinates[j] = bench_rng_below(&rng, j % 2 ? 1000 : 1600);
            str_appendf(&svg, "<path d='M%zu %zu C %zu %zu %zu %zu %zu %zu' stroke='#a33' stroke-width='3' fill='none'/>",
                        x, y, coordinates[0], coordinates[1], coordinates[2], coordinates[3], coordinates[4], coordinates[5]);
        }
    }
    str_append_cstr(&svg, "</svg>");
    bench_measure(context, "raster_2000_shapes", 2000, measure_svg, &svg);
    str_free(&svg);
}

void bench_register_docs(BenchSession *session) {
    bench_add(session, "docs/org", bench_org, session);
    bench_add(session, "docs/html", bench_html, session);
    bench_add(session, "docs/svg", bench_svg, session);
}
