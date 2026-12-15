// Timings for page rendering, zoom changes, text extraction, visual row
// assembly, and the extraction work of a document-wide search.
#include "bench_util.h"
#include "base/fs.h"
#include "pdf_content.h"
#include "pdf_doc.h"
#include "pdf_document.h"
#include "pdf_text.h"

#include <stdio.h>

typedef struct PdfBenchInput {
    BenchSession *session;
    const char *path;
    Str name;
} PdfBenchInput;

typedef struct PdfBenchDoc {
    PdfDocument doc;
    Str data;
} PdfBenchDoc;

typedef struct SamplePages {
    int indices[4];
    size_t count;
} SamplePages;

typedef struct SampleResult {
    const char *scenario;
    long long n;
    double ms;
} SampleResult;

static const unsigned char *bytes(const PdfBenchDoc *doc) {
    return (const unsigned char *)str_cstr(&doc->data);
}

static SamplePages sample_pages(int count) {
    SamplePages pages = {0};
    if (count <= 0) return pages;
    pages.count = count < 4 ? (size_t)count : 4;
    for (size_t i = 0; i < pages.count; i++) pages.indices[i] = (int)(((int64_t)i * count) / (int64_t)pages.count);
    return pages;
}

static SampleResult render_pages(const PdfBenchDoc *doc, const SamplePages *pages, double scale, const char *scenario) {
    int64_t start = time_monotonic_ns();
    long long rendered = 0;
    for (size_t i = 0; i < pages->count; i++) {
        int index = pages->indices[i];
        const PdfPage *page = pdf_document_page(&doc->doc, index);
        if (!page) continue;
        double width = pdf_document_page_width_pt(&doc->doc, index) * scale;
        double height = pdf_document_page_height_pt(&doc->doc, index) * scale;
        if (!(width >= 1 && height >= 1 && width < 8193 && height < 8193)) continue;
        PdfCanvas canvas;
        pdf_canvas_init_white(&canvas, (int)width, (int)height);
        const double *box = page->effective_box;
        PdfMat matrix = pdf_page_to_device_matrix(box[0], box[1], box[2], box[3], page->rotate, scale);
        Str content = STR_INIT;
        pdf_page_content(bytes(doc), doc->data.len, &doc->doc.xref, page, &content, NULL);
        pdf_render_content_stream(str_view(&content), &canvas, &matrix, &page->resources,
                                  bytes(doc), doc->data.len, &doc->doc.xref, NULL);
        str_free(&content);
        pdf_canvas_free(&canvas);
        rendered++;
    }
    return (SampleResult){scenario, rendered, bench_elapsed_ms(start)};
}

static PdfFile *open_render_file(const PdfBenchDoc *doc) {
    PdfFile *file = pdf_file_new();
    pdf_file_load_from_memory(file, bytes(doc), doc->data.len);
    return file;
}

static bool render_replacing(PdfFile *file, int index, float scale, PdfCanvas *previous) {
    PdfCanvas canvas = {0};
    if (!pdf_file_render_page(file, index, scale, &canvas, NULL)) {
        pdf_canvas_free(&canvas);
        return false;
    }
    pdf_canvas_free(previous);
    *previous = canvas;
    return true;
}

// Take the fastest of three repeats for both warm and cold zoom.
static SampleResult rezoom_warm(const PdfBenchDoc *doc, const SamplePages *pages) {
    SampleResult result = {.scenario = "rezoom_warm"};
    for (int rep = 0; rep < 3; rep++) {
        PdfFile *file = open_render_file(doc);
        PdfCanvas raster = {0};
        for (size_t i = 0; i < pages->count; i++) render_replacing(file, pages->indices[i], 2.0f, &raster);
        int64_t start = time_monotonic_ns();
        long long rendered = 0;
        for (size_t i = 0; i < pages->count; i++)
            if (render_replacing(file, pages->indices[i], 2.5f, &raster)) rendered++;
        double ms = bench_elapsed_ms(start);
        if (!rep || ms < result.ms) result.ms = ms;
        result.n = rendered;
        pdf_canvas_free(&raster);
        pdf_file_free(file);
    }
    return result;
}

static SampleResult rezoom_cold(const PdfBenchDoc *doc, const SamplePages *pages) {
    SampleResult result = {.scenario = "rezoom_cold"};
    for (int rep = 0; rep < 3; rep++) {
        int64_t start = time_monotonic_ns();
        long long rendered = 0;
        for (size_t i = 0; i < pages->count; i++) {
            PdfFile *file = open_render_file(doc);
            PdfCanvas raster = {0};
            if (pdf_file_render_page(file, pages->indices[i], 2.5f, &raster, NULL)) rendered++;
            pdf_canvas_free(&raster);
            pdf_file_free(file);
        }
        double ms = bench_elapsed_ms(start);
        if (!rep || ms < result.ms) result.ms = ms;
        result.n = rendered;
    }
    return result;
}

static SampleResult extract_glyphs(const PdfBenchDoc *doc, const SamplePages *pages) {
    int64_t start = time_monotonic_ns();
    long long count = 0;
    for (size_t i = 0; i < pages->count; i++) {
        const PdfPage *page = pdf_document_page(&doc->doc, pages->indices[i]);
        if (!page) continue;
        PdfTextBoxList boxes = {0};
        pdf_text_page_glyph_boxes(bytes(doc), doc->data.len, &doc->doc.xref, page, &boxes);
        count += (long long)boxes.len;
        pdf_text_box_list_free(&boxes);
    }
    return (SampleResult){"extract_glyphs", count, bench_elapsed_ms(start)};
}

static SampleResult rows_and_join(const PdfBenchDoc *doc, const SamplePages *pages) {
    PdfTextBoxList cached[4] = {0};
    int rotations[4] = {0};
    for (size_t i = 0; i < pages->count; i++) {
        const PdfPage *page = pdf_document_page(&doc->doc, pages->indices[i]);
        if (!page) continue;
        pdf_text_page_glyph_boxes(bytes(doc), doc->data.len, &doc->doc.xref, page, &cached[i]);
        rotations[i] = page->rotate;
    }

    int64_t start = time_monotonic_ns();
    long long count = 0;
    for (size_t i = 0; i < pages->count; i++) {
        const PdfTextBoxList *boxes = &cached[i];
        PdfGlyphRowList rows = {0};
        pdf_text_page_rows(boxes->items, boxes->len, rotations[i], &rows);
        ARRAY(PdfTextIndices) indices = ARRAY_INIT;
        array_reserve(&indices, rows.len);
        for (size_t j = 0; j < rows.len; j++) array_push(&indices, rows.items[j].glyphs);
        Str text = STR_INIT;
        pdf_text_join_rows(boxes->items, boxes->len, indices.items, indices.len, rotations[i], &text);
        count += (long long)text.len;
        str_free(&text);
        array_free(&indices);
        pdf_glyph_row_list_free(&rows);
    }
    double ms = bench_elapsed_ms(start);
    for (size_t i = 0; i < pages->count; i++) pdf_text_box_list_free(&cached[i]);
    return (SampleResult){"rows_and_join", count, ms};
}

static SampleResult search_doc(const PdfBenchDoc *doc) {
    int limit = pdf_document_page_count(&doc->doc);
    if (limit > 8) limit = 8;
    int64_t start = time_monotonic_ns();
    long long count = 0;
    for (int i = 0; i < limit; i++) {
        const PdfPage *page = pdf_document_page(&doc->doc, i);
        if (!page) continue;
        Str text = STR_INIT;
        pdf_text_extract_page_text(bytes(doc), doc->data.len, &doc->doc.xref, page, &text);
        count += (long long)text.len;
        str_free(&text);
    }
    return (SampleResult){"search_scan", count, bench_elapsed_ms(start)};
}

static void bench_document(void *context) {
    const PdfBenchInput *input = context;
    PdfBenchDoc doc = {.data = STR_INIT};
    if (!fs_read_file(input->path, &doc.data)) {
        fprintf(stderr, "cannot read %s\n", input->path);
        str_free(&doc.data);
        return;
    }
    pdf_document_init(&doc.doc);
    pdf_document_load(&doc.doc, bytes(&doc), doc.data.len);
    int count = pdf_document_page_count(&doc.doc);
    if (count == 0) {
        fprintf(stderr, "cannot parse %s\n", input->path);
    } else {
        SamplePages pages = sample_pages(count);
        printf("== %s (%d pages, timing %zu)\n", str_cstr(&input->name), count, pages.count);
        SampleResult results[7];
        results[0] = render_pages(&doc, &pages, 2.0, "render_2x");
        results[1] = render_pages(&doc, &pages, 4.0, "render_4x");
        results[2] = rezoom_warm(&doc, &pages);
        results[3] = rezoom_cold(&doc, &pages);
        results[4] = extract_glyphs(&doc, &pages);
        results[5] = rows_and_join(&doc, &pages);
        results[6] = search_doc(&doc);
        for (size_t i = 0; i < sizeof results / sizeof results[0]; i++) {
            SampleResult result = results[i];
            Str scenario = STR_INIT;
            str_appendf(&scenario, "%s/%s", str_cstr(&input->name), result.scenario);
            bench_record(input->session, input->session->binary, "",
                         (BenchResult){.scenario = str_cstr(&scenario), .n = result.n, .ms = result.ms});
            str_free(&scenario);
        }
    }
    pdf_document_free(&doc.doc);
    str_free(&doc.data);
}

static StrView file_extension(StrView name) {
    size_t dot = sv_rfind_char(name, '.');
    if (!dot || dot == SV_NPOS || sv_eq_cstr(name, "..")) return sv_make(NULL, 0);
    return sv_tail(name, dot);
}

static void default_paths(StrList *paths) {
    const char *dir = "test/pdf_fixtures";
    StrList names = STRLIST_INIT;
    fs_list_dir(dir, &names);
    for (size_t i = 0; i < names.len; i++) {
        StrView name = str_view(&names.items[i]);
        if (sv_eq_cstr(file_extension(name), ".pdf")) {
            Str path = path_join(sv_from_cstr(dir), name);
            array_push(paths, path);
        }
    }
    strlist_free(&names);
    if (!paths->len) {
        fprintf(stderr, "no fixtures in %s and no files given.\n"
                        "Run tools/pdf_make_fixtures.sh first (just pdf-fixtures), or pass PDF paths.\n", dir);
    }
}

int main(int argc, char **argv) {
    BenchSession session;
    bench_session_init(&session, argc, argv, "pdf_bench");
    StrList paths = STRLIST_INIT;
    for (size_t i = 0; i < session.rest.len; i++) strlist_push_cstr(&paths, session.rest.items[i]);
    if (!paths.len) default_paths(&paths);

    ARRAY(PdfBenchInput) inputs = ARRAY_INIT;
    array_reserve(&inputs, paths.len);
    for (size_t i = 0; i < paths.len; i++) {
        StrView name = path_basename(str_view(&paths.items[i]));
        StrView stem = sv_sub(name, 0, name.len - file_extension(name).len);
        PdfBenchInput input = {.session = &session, .path = str_cstr(&paths.items[i]), .name = str_from(stem)};
        array_push(&inputs, input);
        Str id = str_from(SV_LIT("pdf/"));
        str_append(&id, stem);
        bench_add(&session, str_cstr(&id), bench_document, &inputs.items[i]);
        str_free(&id);
    }
    int status = bench_run(&session);
    bench_session_free(&session);
    for (size_t i = 0; i < inputs.len; i++) str_free(&inputs.items[i].name);
    array_free(&inputs);
    strlist_free(&paths);
    return status;
}
