// Document formats, scripting, media and codec workloads for the headless benchmark suite.
#include "bench/fixtures.h"
#include "bench/register.h"

#include "base/fs.h"
#include "blend_file.h"
#include "gfx/truetype.h"
#include "git/sha1.h"
#include "h264_decoder.h"
#include "html_doc.h"
#include "image_procgen.h"
#include "js_engine.h"
#include "mail.h"
#include "math_tex.h"
#include "mp4_demux.h"
#include "notebook_doc.h"
#include "office_doc.h"
#include "pres_doc.h"
#include "sheet_doc.h"
#include "text_diff.h"
#include "zip_archive.h"
#include "zstd_decode.h"

#include <stdio.h>

typedef ARRAY(StrView) LineViews;

static Str read_fixture(const char *relative) {
    Str path = bench_repo_path(sv_from_cstr(relative));
    Str text = bench_read_file_or_empty(str_cstr(&path));
    if (!text.len) fprintf(stderr, "bench: %s is missing or empty\n", str_cstr(&path));
    str_free(&path);
    return text;
}

static LineViews views_of(const StrList *lines) {
    LineViews views = ARRAY_INIT;
    array_reserve(&views, lines->len);
    for (size_t i = 0; i < lines->len; i++) array_push(&views, str_view(&lines->items[i]));
    return views;
}

static const unsigned char *bytes_of(const Str *s) { return (const unsigned char *)s->ptr; }

// A fixture that does not load would be timed as a very fast no-op.
static bool usable(bool ok, const char *what, Str *error) {
    if (!ok) fprintf(stderr, "bench: %s failed (%s); not measured\n", what, error ? str_cstr(error) : "");
    return ok;
}

// ---- digests, archives, diffs ----------------------------------------------

static void sha1_work(void *context) {
    const Str *data = context;
    uint8_t digest[20];
    git_sha1_hash(data->ptr, data->len, digest);
    volatile uint8_t sink = digest[0];
    (void)sink;
}

static void bench_sha1(void *context) {
    Str data = STR_INIT;
    while (data.len < 16u << 20) str_append(&data, SV_LIT("the quick brown fox jumps over the lazy dog 0123456789\n"));
    bench_measure(context, "hash_16mb", 16384, sha1_work, &data);
    str_free(&data);
}


static void zstd_work(void *context) {
    const Str *packed = context;
    Str out = STR_INIT, error = STR_INIT;
    zstd_decompress(bytes_of(packed), packed->len, &out, &error, (size_t)1 << 30);
    str_free(&out);
    str_free(&error);
}

static void bench_zstd(void *context) {
    // The largest packed parser: what the first use of a grammar unpacks.
    Str path = bench_repo_path(SV_LIT("grammars"));
    Str best = STR_INIT;
    uint64_t best_size = 0;
    StrList grammars = STRLIST_INIT;
    fs_list_dir(str_cstr(&path), &grammars);
    for (size_t i = 0; i < grammars.len; i++) {
        Str candidate = str_from(str_view(&path));
        str_appendf(&candidate, "/%s/src/parser.c.zst", str_cstr(&grammars.items[i]));
        uint64_t size = 0;
        if (fs_file_size(str_cstr(&candidate), &size) && size > best_size) {
            best_size = size;
            str_set(&best, str_view(&candidate));
        }
        str_free(&candidate);
    }
    if (best.len) {
        Str packed = bench_read_file_or_empty(str_cstr(&best));
        bench_measure(context, "largest_grammar", (long long)(packed.len / 1024), zstd_work, &packed);
        str_free(&packed);
    }
    strlist_free(&grammars);
    str_free(&best);
    str_free(&path);
}

static void zip_build_work(void *context) {
    const ZipEntries *entries = context;
    Str out = STR_INIT;
    zip_build_archive(entries->items, entries->len, &out);
    str_free(&out);
}

static void zip_list_work(void *context) {
    const Str *zip = context;
    ZipEntries out = {0};
    Str error = STR_INIT;
    zip_list_all(bytes_of(zip), zip->len, &out, &error);
    zip_entries_free(&out);
    str_free(&error);
}

static void bench_zip(void *context) {
    Str text = read_fixture("src/bench/data/sample.c.txt");
    ZipEntries entries = {0};
    for (int i = 0; i < 500; i++) {
        char name[32];
        snprintf(name, sizeof name, "dir/file_%d.c", i);
        const size_t from = (size_t)i * 150 % (text.len / 2);
        zip_entries_push(&entries, sv_from_cstr(name), sv_make(text.ptr + from, 8192), false);
    }
    Str zip = STR_INIT;
    zip_build_archive(entries.items, entries.len, &zip);
    bench_measure(context, "build_500_files", 500, zip_build_work, &entries);
    bench_measure(context, "extract_500_files", 500, zip_list_work, &zip);
    str_free(&zip);
    zip_entries_free(&entries);
    str_free(&text);
}

typedef struct DiffWork {
    LineViews a, b;
} DiffWork;

static void diff_work(void *context) {
    const DiffWork *work = context;
    TextDiffHunks hunks = {0};
    text_diff_myers(work->a.items, work->a.len, work->b.items, work->b.len, &hunks);
    free(hunks.items);
}

static void bench_diff(void *context) {
    Str text = read_fixture("src/bench/data/sample.c.txt");
    StrList split = bench_split_lines(str_view(&text));
    LineViews once = views_of(&split);
    StrList grown = bench_grow_lines(once.items, once.len, 20000);
    DiffWork work = {views_of(&grown), ARRAY_INIT};
    const struct {
        const char *name;
        size_t every;  // one changed line in this many
    } cases[] = {{"identical_20k", 0}, {"few_edits_20k", 2000}, {"many_edits_20k", 40}};
    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        array_clear(&work.b);
        for (size_t i = 0; i < work.a.len; i++)
            array_push(&work.b, cases[c].every && i % cases[c].every == 7 ? SV_LIT("a changed line") : work.a.items[i]);
        bench_measure(context, cases[c].name, 20000, diff_work, &work);
    }
    array_free(&work.a);
    array_free(&work.b);
    strlist_free(&grown);
    array_free(&once);
    strlist_free(&split);
    str_free(&text);
}

// ---- JavaScript and HTML -----------------------------------------------------

static int js_errors;
static void js_error(void *context, StrView line) {
    (void)context;
    js_errors++;
    fprintf(stderr, "core/js: %.*s\n", (int)line.len, line.ptr);
}

static void js_work(void *context) {
    const Str *page = context;
    HtmlDoc doc;
    html_doc_init(&doc);
    html_parse(str_view(page), &doc, true, false);
    js_run_scripts(&doc, NULL, NULL, js_error, NULL);
    html_doc_free(&doc);
}

static void bench_js(void *context) {
    const struct {
        const char *name;
        long long n;
        const char *script;
    } cases[] = {
        {"fib_22", 22, "function fib(n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); } var r = fib(22);"},
        {"loop_sum_200k", 200000, "var s = 0; for (var i = 0; i < 200000; i++) { s = (s + i * 3) % 1000003; }"},
        {"array_push_sort_10k", 10000,
         "var a = []; for (let i = 0; i < 10000; i++) a.push((i * 7919) % 10007); a.sort((x, y) => x - y);"
         " var b = a.map(x => x * 2).filter(x => x % 3 == 0).reduce((x, y) => x + y, 0);"},
        {"string_build_20k", 20000, "var s = ''; for (let i = 0; i < 20000; i++) s += 'ab'; var n = s.length;"},
        {"char_code_scan_20k", 20000,
         "var s = 'abcdefghij'.repeat(2000), h = 0; for (let i = 0; i < s.length; i++) h = (h * 31 + s.charCodeAt(i)) % 65521;"},
        {"map_set_get_10k", 10000,
         "const m = new Map(); for (let i = 0; i < 10000; i++) m.set('k' + i, i); let t = 0;"
         " for (let i = 0; i < 10000; i++) t += m.get('k' + i);"},
        {"object_props_10k", 10000,
         "const o = {}; for (let i = 0; i < 10000; i++) o['k' + i] = i; let t = 0; for (const k in o) t += o[k];"},
        {"dom_build_2k", 2000,
         "const root = document.getElementById('root'); for (let i = 0; i < 2000; i++) { const d ="
         " document.createElement('div'); d.className = 'row r' + (i % 7); d.textContent = 'row ' + i; root.appendChild(d); }"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Str page = STR_INIT;
        str_appendf(&page, "<html><body><div id='root'></div><script>%s</script></body></html>", cases[i].script);
        js_errors = 0;
        js_work(&page);
        if (js_errors) fprintf(stderr, "core/js: %s does not run; not measured\n", cases[i].name);
        else bench_measure(context, cases[i].name, cases[i].n, js_work, &page);
        str_free(&page);
    }
}

typedef struct HtmlWork {
    Str text;
    HtmlDoc doc;
} HtmlWork;

static void html_parse_work(void *context) {
    const HtmlWork *work = context;
    HtmlDoc doc;
    html_doc_init(&doc);
    html_parse(str_view(&work->text), &doc, true, true);
    html_doc_free(&doc);
}

static void html_style_work(void *context) { html_compute_styles(&((HtmlWork *)context)->doc); }

static void bench_html_big(void *context) {
    HtmlWork work = {.text = str_from(SV_LIT("<html><head><style>"))};
    for (int i = 0; i < 300; i++)
        str_appendf(&work.text, ".c%d { color: #%03x; margin: %dpx } div.c%d > p.t%d { font-weight: bold }\n", i, i, i % 9, i, i % 20);
    str_append(&work.text, SV_LIT("</style></head><body>"));
    for (int i = 0; i < 5000; i++)
        str_appendf(&work.text, "<div class='c%d'><p class='t%d'>Paragraph <b>%d</b> &amp; <a href='#%d'>a link</a></p></div>\n",
                    i % 300, i % 20, i, i);
    str_append(&work.text, SV_LIT("</body></html>"));
    html_doc_init(&work.doc);
    html_parse(str_view(&work.text), &work.doc, true, true);
    bench_measure(context, "parse_and_style_5k_blocks", 5000, html_parse_work, &work);
    bench_measure(context, "restyle_5k_blocks_300_rules", 5000, html_style_work, &work);
    html_doc_free(&work.doc);
    str_free(&work.text);
}

// ---- office formats ------------------------------------------------------------

typedef bool (*SheetLoad)(const unsigned char *, size_t, Workbook *, Str *);
// The smallest package each writer accepts as the original it rewrites.
static Str template_package(const char *const (*parts)[2], size_t count) {
    ZipEntries entries = {0};
    for (size_t i = 0; i < count; i++) zip_entries_push(&entries, sv_from_cstr(parts[i][0]), sv_from_cstr(parts[i][1]), false);
    Str zip = STR_INIT;
    zip_build_archive(entries.items, entries.len, &zip);
    zip_entries_free(&entries);
    return zip;
}

#define XML "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
#define ODF_NS " xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\"" \
               " xmlns:text=\"urn:oasis:names:tc:opendocument:xmlns:text:1.0\"" \
               " xmlns:table=\"urn:oasis:names:tc:opendocument:xmlns:table:1.0\"" \
               " xmlns:style=\"urn:oasis:names:tc:opendocument:xmlns:style:1.0\""
static const char *const xlsx_parts[][2] = {
    {"xl/workbook.xml", XML "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\""
                            " xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
                            "<sheets><sheet name=\"S\" sheetId=\"1\" r:id=\"rId1\"/></sheets></workbook>"},
    {"xl/_rels/workbook.xml.rels", XML "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
                                       "<Relationship Id=\"rId1\" Type=\"worksheet\" Target=\"worksheets/sheet1.xml\"/></Relationships>"},
    {"xl/worksheets/sheet1.xml", XML "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><sheetData/></worksheet>"},
};
static const char *const ods_parts[][2] = {
    {"content.xml", XML "<office:document-content" ODF_NS "><office:body><office:spreadsheet><table:table table:name=\"S\"/>"
                        "</office:spreadsheet></office:body></office:document-content>"},
};
static const char *const docx_parts[][2] = {
    {"word/document.xml", XML "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"><w:body>"
                              "<w:p/></w:body></w:document>"},
};
static const char *const odt_parts[][2] = {
    {"content.xml", XML "<office:document-content" ODF_NS "><office:automatic-styles/><office:body><office:text><text:p/>"
                        "</office:text></office:body></office:document-content>"},
};
#define TEMPLATE(parts) template_package((parts), sizeof(parts) / sizeof (parts)[0])

typedef struct SheetWork {
    Str bytes, original;
    SheetLoad load;
    Workbook book;
    int format;
} SheetWork;

static void sheet_load_work(void *context) {
    const SheetWork *work = context;
    Workbook book;
    sheet_workbook_init(&book);
    Str error = STR_INIT;
    work->load(bytes_of(&work->bytes), work->bytes.len, &book, &error);
    sheet_workbook_free(&book);
    str_free(&error);
}

static void sheet_save_work(void *context) {
    SheetWork *work = context;
    Str out = STR_INIT, error = STR_INIT;
    if (work->format == 0) sheet_save_csv(&work->book, &out, &error);
    else if (work->format == 1) sheet_save_xlsx(&work->book, bytes_of(&work->original), work->original.len, &out, &error);
    else sheet_save_ods(&work->book, bytes_of(&work->original), work->original.len, &out, &error);
    str_free(&out);
    str_free(&error);
}

enum { formula_rows = 2000 };
static void sheet_formula_work(void *context) {
    Workbook *book = context;
    sheet_set_cell_raw(book, 0, 0, 0, SV_LIT("2"));  // everything depends on this cell
    SheetValue value;
    sheet_value_init(&value);
    for (int row = 0; row < formula_rows; row++) sheet_evaluate_cell(book, 0, row, 1, &value);
    sheet_value_free(&value);
}

static void bench_sheet(void *context) {
    BenchSession *session = context;
    SheetWork csv = {.load = sheet_load_csv};
    BenchRng rng = BENCH_RNG_INIT;
    for (int row = 0; row < 20000; row++)
        str_appendf(&csv.bytes, "%d,item %zu,%zu.%zu,\"a, quoted\",2026-01-%02zu\n", row, bench_rng_below(&rng, 5000),
                    bench_rng_below(&rng, 1000), bench_rng_below(&rng, 100), 1 + bench_rng_below(&rng, 28));
    sheet_workbook_init(&csv.book);
    Str error = STR_INIT;
    if (usable(sheet_load_csv(bytes_of(&csv.bytes), csv.bytes.len, &csv.book, &error), "csv", &error)) {
        bench_measure(session, "csv_load_20k_rows", 20000, sheet_load_work, &csv);
        bench_measure(session, "csv_save_20k_rows", 20000, sheet_save_work, &csv);
        const struct {
            const char *load, *save;
            SheetLoad fn;
        } formats[] = {{"xlsx_load_20k_rows", "xlsx_save_20k_rows", sheet_load_xlsx},
                       {"ods_load_20k_rows", "ods_save_20k_rows", sheet_load_ods}};
        for (int f = 0; f < 2; f++) {
            // The CSV's cells, put into a workbook that came from the format's own file.
            SheetWork work = {.format = f + 1, .load = formats[f].fn, .original = f == 0 ? TEMPLATE(xlsx_parts) : TEMPLATE(ods_parts)};
            sheet_workbook_init(&work.book);
            if (usable(formats[f].fn(bytes_of(&work.original), work.original.len, &work.book, &error), formats[f].load, &error)) {
                for (int row = 0; row < 20000; row++) {
                    for (int col = 0; col < 5; col++) {
                        Str cell = sheet_csv_cell_text(&csv.book, 0, row, col);
                        sheet_set_cell_raw(&work.book, 0, row, col, str_view(&cell));
                        str_free(&cell);
                    }
                }
                const bool ok = f == 0 ? sheet_save_xlsx(&work.book, bytes_of(&work.original), work.original.len, &work.bytes, &error)
                                       : sheet_save_ods(&work.book, bytes_of(&work.original), work.original.len, &work.bytes, &error);
                if (usable(ok && work.bytes.len > 100000, formats[f].save, &error)) {
                    bench_measure(session, formats[f].save, 20000, sheet_save_work, &work);
                    bench_measure(session, formats[f].load, 20000, sheet_load_work, &work);
                }
            }
            sheet_workbook_free(&work.book);
            str_free(&work.original);
            str_free(&work.bytes);
        }
    }
    sheet_workbook_free(&csv.book);
    str_free(&csv.bytes);

    Workbook formulas;
    sheet_workbook_init(&formulas);
    sheet_workbook_add_sheet(&formulas, SV_LIT("Sheet1"));
    for (int row = 0; row < formula_rows; row++) {
        char text[96];
        sheet_set_cell_raw(&formulas, 0, row, 0, SV_LIT("3"));
        if (row == 0) snprintf(text, sizeof text, "=A1*2");
        else snprintf(text, sizeof text, "=B%d+SUM(A1:A20)+IF(A%d>2,1,0)", row, row + 1);
        sheet_set_cell_raw(&formulas, 0, row, 1, sv_from_cstr(text));
    }
    bench_measure(session, "recalculate_chain_2k", formula_rows, sheet_formula_work, &formulas);
    sheet_workbook_free(&formulas);
    str_free(&error);
}

typedef struct OfficeWork {
    OfficeDocument doc;
    Str bytes, original;
    int format;
} OfficeWork;

static bool office_save(const OfficeWork *work, Str *out, Str *error) {
    if (work->format == 0) return office_save_docx(&work->doc, bytes_of(&work->original), work->original.len, out, error);
    if (work->format == 1) return office_save_odt(&work->doc, bytes_of(&work->original), work->original.len, out, error);
    return office_save_rtf(&work->doc, out, error);
}

static bool office_load(const OfficeWork *work, OfficeDocument *out, Str *error) {
    if (work->format == 0) return office_load_docx(bytes_of(&work->bytes), work->bytes.len, out, error);
    if (work->format == 1) return office_load_odt(bytes_of(&work->bytes), work->bytes.len, out, error);
    return office_load_rtf(bytes_of(&work->bytes), work->bytes.len, out, error);
}

static void office_save_work(void *context) {
    Str out = STR_INIT, error = STR_INIT;
    office_save(context, &out, &error);
    str_free(&out);
    str_free(&error);
}

static void office_load_work(void *context) {
    OfficeDocument doc;
    office_doc_init(&doc);
    Str error = STR_INIT;
    office_load(context, &doc, &error);
    office_doc_free(&doc);
    str_free(&error);
}

static void bench_office(void *context) {
    OfficeWork work = {0};
    office_doc_init(&work.doc);
    StrList prose = bench_prose_lines(5000);
    for (size_t i = 0; i < prose.len; i++) {
        OfficePara para;
        office_para_init(&para);
        str_set(&para.text, str_view(&prose.items[i]));
        para.heading_level = i % 50 == 0 ? 1 : 0;
        array_push(&work.doc.paragraphs, para);
    }
    static const char *const names[3][2] = {{"docx_save_5k_paras", "docx_load_5k_paras"},
                                            {"odt_save_5k_paras", "odt_load_5k_paras"},
                                            {"rtf_save_5k_paras", "rtf_load_5k_paras"}};
    for (work.format = 0; work.format < 3; work.format++) {
        Str error = STR_INIT;
        str_clear(&work.bytes);
        str_free(&work.original);
        if (work.format < 2) work.original = work.format == 0 ? TEMPLATE(docx_parts) : TEMPLATE(odt_parts);
        if (usable(office_save(&work, &work.bytes, &error), names[work.format][0], &error)) {
            bench_measure(context, names[work.format][0], 5000, office_save_work, &work);
            bench_measure(context, names[work.format][1], 5000, office_load_work, &work);
        }
        str_free(&error);
    }
    str_free(&work.bytes);
    str_free(&work.original);
    office_doc_free(&work.doc);
    strlist_free(&prose);
}

typedef struct DeckWork {
    PresDeck deck;
    Str path;
} DeckWork;

static void deck_save_work(void *context) {
    const DeckWork *work = context;
    Str error = STR_INIT;
    pres_save(&work->deck, str_view(&work->path), &error);
    str_free(&error);
}

static void deck_load_work(void *context) {
    const DeckWork *work = context;
    PresDeck deck;
    pres_deck_init(&deck);
    Str error = STR_INIT;
    pres_load(str_view(&work->path), &deck, &error);
    pres_deck_free(&deck);
    str_free(&error);
}

static void bench_slides(void *context) {
    DeckWork work = {.path = STR_INIT};
    pres_new_presentation(&work.deck);
    for (int i = 0; i < 100; i++) {
        PresSlide slide;
        pres_new_slide(&work.deck, true, &slide);
        for (int j = 0; j < 8; j++) {
            PresShape box;
            pres_new_text_box(&work.deck, SV_LIT("A text box with a sentence in it, as slides have."), &box);
            array_push(&slide.shapes, box);
        }
        array_push(&work.deck.slides, slide);
    }
    static const char *const names[2][3] = {{"pptx", "pptx_save_100_slides", "pptx_load_100_slides"},
                                            {"odp", "odp_save_100_slides", "odp_load_100_slides"}};
    for (int f = 0; f < 2; f++) {
        str_clear(&work.path);
        fs_temp_dir(&work.path);
        str_appendf(&work.path, "/mep-bench-deck.%s", names[f][0]);
        Str error = STR_INIT;
        if (usable(pres_save(&work.deck, str_view(&work.path), &error), names[f][1], &error)) {
            bench_measure(context, names[f][1], 100, deck_save_work, &work);
            bench_measure(context, names[f][2], 100, deck_load_work, &work);
        }
        fs_remove(str_cstr(&work.path));
        str_free(&error);
    }
    pres_deck_free(&work.deck);
    str_free(&work.path);
}

static void notebook_parse_work(void *context) {
    const Str *text = context;
    NbDoc doc;
    nb_doc_init(&doc);
    Str error = STR_INIT;
    nb_parse(str_view(text), &doc, &error);
    nb_doc_free(&doc);
    str_free(&error);
}

static void notebook_serialize_work(void *context) {
    Str out = STR_INIT;
    nb_serialize(context, &out);
    str_free(&out);
}

static void bench_notebook(void *context) {
    Str text = str_from(SV_LIT("{\"cells\":["));
    for (int i = 0; i < 1000; i++)
        str_appendf(&text, "%s{\"cell_type\":\"code\",\"id\":\"c%d\",\"execution_count\":%d,\"metadata\":{},"
                           "\"source\":[\"import math\\n\",\"x = %d\\n\",\"print(math.sqrt(x))\"],"
                           "\"outputs\":[{\"output_type\":\"stream\",\"name\":\"stdout\",\"text\":[\"%d.0\\n\"]}]}",
                    i ? "," : "", i, i, i, i);
    str_append(&text, SV_LIT("],\"metadata\":{},\"nbformat\":4,\"nbformat_minor\":5}"));
    NbDoc doc;
    nb_doc_init(&doc);
    Str error = STR_INIT;
    if (usable(nb_parse(str_view(&text), &doc, &error), "notebook", &error)) {
        bench_measure(context, "parse_1k_cells", 1000, notebook_parse_work, &text);
        bench_measure(context, "serialize_1k_cells", 1000, notebook_serialize_work, &doc);
    }
    nb_doc_free(&doc);
    str_free(&error);
    str_free(&text);
}

static void mail_work(void *context) {
    const Str *raw = context;
    MailMessage message;
    mail_message_init(&message);
    mail_parse_message(str_view(raw), &message);
    mail_message_free(&message);
}

static void bench_mail(void *context) {
    Str html = STR_INIT;
    for (int i = 0; i < 1500; i++)
        str_appendf(&html, "<p>Paragraph %d with <b>bold</b>, a <a href=\"https://example.com/%d\">link</a> &amp; text.</p>\r\n", i, i);
    Str attachment = STR_INIT;
    BenchRng rng = BENCH_RNG_INIT;
    for (size_t i = 0; i < 2u << 20; i++) str_push(&attachment, (char)bench_rng_next(&rng));
    Str encoded = mail_base64_encode(str_view(&attachment), 76);
    Str raw = STR_INIT;
    str_append(&raw, SV_LIT("From: A Sender <a@example.com>\r\nTo: b@example.com\r\nSubject: =?utf-8?B?w5xiZXI=?=\r\n"
                            "MIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=\"xx\"\r\n\r\n--xx\r\n"
                            "Content-Type: text/html; charset=utf-8\r\n\r\n"));
    str_append(&raw, str_view(&html));
    str_append(&raw, SV_LIT("\r\n--xx\r\nContent-Type: application/octet-stream; name=\"a.bin\"\r\n"
                            "Content-Transfer-Encoding: base64\r\nContent-Disposition: attachment; filename=\"a.bin\"\r\n\r\n"));
    str_append(&raw, str_view(&encoded));
    str_append(&raw, SV_LIT("\r\n--xx--\r\n"));
    bench_measure(context, "parse_html_and_2mb_attachment", (long long)(raw.len / 1024), mail_work, &raw);
    str_free(&raw);
    str_free(&encoded);
    str_free(&attachment);
    str_free(&html);
}

static void math_work(void *context) {
    (void)context;
    for (int i = 0; i < 1000; i++) {
        TexMathNode node = tex_math_parse(SV_LIT("\\int_0^\\infty \\frac{x^{2n+1}}{\\sqrt{1 + e^{-x}}}\\,dx = "
                                                 "\\sum_{k=1}^{n} \\left( \\begin{matrix} a & b \\\\ c & d \\end{matrix} \\right)_k"));
        tex_math_node_free(&node);
    }
}

static void bench_math(void *context) { bench_measure(context, "parse_x1000", 1000, math_work, NULL); }

// ---- pictures, fonts, video ------------------------------------------------------

static void noise_work(void *context) {
    procgen_fill_noise(context, 512, 512, (ProcgenRgba8){0, 0, 0, 255}, (ProcgenRgba8){255, 255, 255, 255}, 16.0f, 5, 7);
}
static void blur_work(void *context) { procgen_box_blur(context, 512, 512, 8); }

static void bench_procgen(void *context) {
    unsigned char *pixels = calloc(512 * 512, 4);
    if (!pixels) return;
    bench_measure(context, "noise_512", 512, noise_work, pixels);
    bench_measure(context, "box_blur_512_r8", 512, blur_work, pixels);
    free(pixels);
}

typedef struct FontWork {
    TtFontInfo info;
    float scale;
} FontWork;

static void glyph_work(void *context) {
    const FontWork *work = context;
    for (int cp = 33; cp < 127; cp++) {
        int w, h, x, y;
        free(tt_get_codepoint_bitmap(&work->info, work->scale, work->scale, cp, &w, &h, &x, &y));
    }
}

static void bench_font(void *context) {
    Str data = read_fixture("assets/fonts/JetBrainsMono-Regular.ttf");
    FontWork work;
    if (data.len && tt_init_font(&work.info, bytes_of(&data), (int)data.len, 0)) {
        work.scale = tt_scale_for_pixel_height(&work.info, 18);
        bench_measure(context, "rasterize_ascii_18px", 94, glyph_work, &work);
        work.scale = tt_scale_for_pixel_height(&work.info, 96);
        bench_measure(context, "rasterize_ascii_96px", 94, glyph_work, &work);
    }
    str_free(&data);
}

typedef struct MemorySource {
    Mp4Source base;
    const Str *data;
    uint64_t pos;
} MemorySource;

static bool memory_read(Mp4Source *s, uint8_t *dst, size_t n) {
    MemorySource *m = (MemorySource *)s;
    if (n > m->data->len - m->pos) return false;
    memcpy(dst, m->data->ptr + m->pos, n);
    m->pos += n;
    return true;
}
static bool memory_seek(Mp4Source *s, uint64_t offset) {
    MemorySource *m = (MemorySource *)s;
    if (offset > m->data->len) return false;
    m->pos = offset;
    return true;
}
static uint64_t memory_offset(const Mp4Source *s) { return ((const MemorySource *)s)->pos; }
static const Mp4SourceOps memory_ops = {memory_read, memory_seek, memory_offset, NULL, NULL, NULL};

static int video_frames;
static void video_work(void *context) {
    MemorySource source = {{&memory_ops}, context, 0};
    Mp4Reader *reader = mp4_reader_new();
    H264Decoder *decoder = h264_decoder_new();
    Str error = STR_INIT;
    video_frames = 0;
    if (mp4_reader_open(reader, &source.base, &error)) {
        const Mp4Movie *movie = mp4_reader_movie(reader);
        const int video = mp4_movie_video_track(movie);
        if (video >= 0 && h264_decoder_configure(decoder, movie->tracks[video].config, movie->tracks[video].config_len, &error)) {
            Mp4Packet packet;
            mp4_packet_init(&packet);
            H264Picture picture = {0};
            while (mp4_reader_next(reader, &packet, &error)) {
                if (packet.track == video) h264_decoder_decode(decoder, packet.data, packet.len, 0, &error);
                while (h264_decoder_get_picture(decoder, &picture)) video_frames++;
            }
            h264_decoder_flush(decoder);
            while (h264_decoder_get_picture(decoder, &picture)) video_frames++;
            h264_picture_free(&picture);
            mp4_packet_free(&packet);
        }
    }
    str_free(&error);
    h264_decoder_free(decoder);
    mp4_reader_free(reader);
}

static void bench_video(void *context) {
    Str data = read_fixture("orbit.mp4");
    if (data.len) {
        video_work(&data);
        if (video_frames) bench_measure(context, "h264_decode_orbit", video_frames, video_work, &data);
        else fprintf(stderr, "media/video: orbit.mp4 decodes to no frames; not measured\n");
    }
    str_free(&data);
}

static void blend_work(void *context) {
    const Str *data = context;
    BlendFile file;
    blend_file_init(&file);
    Str error = STR_INIT;
    blend_file_parse(&file, str_view(data), &error);
    blend_file_free(&file);
    str_free(&error);
}

static void bench_blend(void *context) {
    Str data = read_fixture("test/fixtures/blend/cube_v502_zstd.blend");
    if (data.len) bench_measure(context, "parse_v502_zstd", (long long)(data.len / 1024), blend_work, &data);
    str_free(&data);
}

void bench_register_libs(BenchSession *session) {
    bench_add(session, "core/sha1", bench_sha1, session);
    bench_add(session, "core/zstd", bench_zstd, session);
    bench_add(session, "core/zip", bench_zip, session);
    bench_add(session, "core/diff", bench_diff, session);
    bench_add(session, "core/js", bench_js, session);
    bench_add(session, "core/math_tex", bench_math, session);
    bench_add(session, "docs/html_big", bench_html_big, session);
    bench_add(session, "docs/sheet", bench_sheet, session);
    bench_add(session, "docs/office", bench_office, session);
    bench_add(session, "docs/slides", bench_slides, session);
    bench_add(session, "docs/notebook", bench_notebook, session);
    bench_add(session, "docs/mail", bench_mail, session);
    bench_add(session, "media/procgen", bench_procgen, session);
    bench_add(session, "media/font", bench_font, session);
    bench_add(session, "media/video", bench_video, session);
    bench_add(session, "media/blend", bench_blend, session);
}
