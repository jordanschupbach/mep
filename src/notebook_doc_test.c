// Windowless test for notebook_doc.c: nbformat parse/serialize round
// trips, the percent-format text view, cell re-matching after edits, the
// output display/slot helpers and the kernel wire protocol. CHECK(),
// never assert(): the Release build strips assert() entirely.
#include "notebook_doc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/str.h"
#include "json.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

// A 1x1 transparent PNG (68 bytes) -- enough for the IHDR reader.
static const char *kTinyPng =
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNkYPhfDwAChwGA60e6kgAAAABJRU5ErkJggg==";

static const char *kSample =
    "{\n"
    " \"cells\": [\n"
    "  {\n"
    "   \"cell_type\": \"markdown\",\n"
    "   \"id\": \"aaa11111\",\n"
    "   \"metadata\": {},\n"
    "   \"source\": [\n"
    "    \"# Title\\n\",\n"
    "    \"\\n\",\n"
    "    \"Some *prose*.\"\n"
    "   ]\n"
    "  },\n"
    "  {\n"
    "   \"cell_type\": \"code\",\n"
    "   \"execution_count\": 3,\n"
    "   \"id\": \"bbb22222\",\n"
    "   \"metadata\": {\n"
    "    \"tags\": [\n"
    "     \"keep\"\n"
    "    ]\n"
    "   },\n"
    "   \"outputs\": [\n"
    "    {\n"
    "     \"name\": \"stdout\",\n"
    "     \"output_type\": \"stream\",\n"
    "     \"text\": [\n"
    "      \"hello\\n\",\n"
    "      \"world\\n\"\n"
    "     ]\n"
    "    },\n"
    "    {\n"
    "     \"data\": {\n"
    "      \"text/plain\": [\n"
    "       \"42\"\n"
    "      ]\n"
    "     },\n"
    "     \"execution_count\": 3,\n"
    "     \"metadata\": {},\n"
    "     \"output_type\": \"execute_result\"\n"
    "    }\n"
    "   ],\n"
    "   \"source\": [\n"
    "    \"print('hello')\\n\",\n"
    "    \"print('world')\\n\",\n"
    "    \"42\"\n"
    "   ]\n"
    "  },\n"
    "  {\n"
    "   \"cell_type\": \"code\",\n"
    "   \"execution_count\": null,\n"
    "   \"id\": \"ccc33333\",\n"
    "   \"metadata\": {},\n"
    "   \"outputs\": [],\n"
    "   \"source\": []\n"
    "  }\n"
    " ],\n"
    " \"metadata\": {\n"
    "  \"kernelspec\": {\n"
    "   \"display_name\": \"Python 3\",\n"
    "   \"language\": \"python\",\n"
    "   \"name\": \"python3\"\n"
    "  },\n"
    "  \"language_info\": {\n"
    "   \"name\": \"python\",\n"
    "   \"version\": \"3.12.0\"\n"
    "  }\n"
    " },\n"
    " \"nbformat\": 4,\n"
    " \"nbformat_minor\": 5\n"
    "}\n";

// --- Lines: a StrList, handed to the C API as StrViews ---------------------

typedef ARRAY(StrView) ViewArray;

static ViewArray views_of(const StrList *lines) {
    ViewArray v = ARRAY_INIT;
    for (size_t k = 0; k < lines->len; k++) array_push(&v, str_view(&lines->items[k]));
    return v;
}

static void set_lines(StrList *l, const char *const *items, size_t n) {
    strlist_free(l);
    for (size_t k = 0; k < n; k++) strlist_push_cstr(l, items[k]);
}
#define LINES_N(...) (sizeof((const char *const[]){__VA_ARGS__}) / sizeof(const char *))
// Replaces `l` with the given string literals.
#define SET_LINES(l, ...) set_lines((l), (const char *const[]){__VA_ARGS__}, LINES_N(__VA_ARGS__))

static bool lines_are(const StrList *l, const char *const *items, size_t n) {
    if (l->len != n) return false;
    for (size_t k = 0; k < n; k++)
        if (!sv_eq_cstr(str_view(&l->items[k]), items[k])) return false;
    return true;
}
#define LINES_ARE(l, ...) lines_are((l), (const char *const[]){__VA_ARGS__}, LINES_N(__VA_ARGS__))

static void scan_cells(const StrList *lines, NbSpanArray *spans) {
    ViewArray v = views_of(lines);
    nb_spans_free(spans);
    nb_scan_cells(v.items, v.len, spans);
    array_free(&v);
}

static void scan_rmd(const StrList *lines, NbSpanArray *spans) {
    ViewArray v = views_of(lines);
    nb_spans_free(spans);
    nb_scan_rmd_chunks(v.items, v.len, spans);
    array_free(&v);
}

// NotebookSpanSource(lines, span) == want.
static bool span_source_is(const StrList *lines, const NbCellSpan *span, const char *want) {
    ViewArray v = views_of(lines);
    Str out = STR_INIT;
    nb_span_source(v.items, v.len, span, &out);
    const bool ok = sv_eq_cstr(str_view(&out), want);
    str_free(&out);
    array_free(&v);
    return ok;
}

static void sync_lines(NbDoc *d, const StrList *lines, const NbSpanArray *spans, int *next_uid) {
    ViewArray v = views_of(lines);
    nb_sync_from_lines(d, v.items, v.len, spans->items, spans->len, next_uid);
    array_free(&v);
}

static void to_lines(const NbDoc *d, StrList *out) {
    strlist_free(out);
    nb_to_lines(d, out);
}

// Inserts `item` at `pos`.
static void lines_insert(StrList *l, size_t pos, const char *item) {
    Str s = str_from_cstr(item);
    array_insert(l, pos, s);
}

static void lines_set(StrList *l, size_t i, const char *item) { str_set(&l->items[i], sv_from_cstr(item)); }

static bool str_is(const Str *s, const char *want) { return sv_eq_cstr(str_view(s), want); }

// The old ParseNotebook: `out` replaced only on success; `error` (may be
// NULL) set only on failure.
static bool parse_notebook(StrView text, NbDoc *out, Str *error) {
    NbDoc d;
    nb_doc_init(&d);
    Str err = STR_INIT;
    const bool ok = nb_parse(text, &d, &err);
    if (ok) {
        nb_doc_free(out);
        *out = d;
    } else {
        nb_doc_free(&d);
        if (error) str_set(error, str_view(&err));
    }
    str_free(&err);
    return ok;
}

// Json::get(key) of an object (NULL when absent or not an object).
static const JsonValue *jget(const JsonValue *v, const char *key) { return v ? json_object_get(v, sv_from_cstr(key)) : NULL; }

// Json::as_string(): the string, or "" for anything else.
static StrView jstr(const JsonValue *v) { return v && v->type == JSON_STRING ? str_view(&v->string) : SV_LIT(""); }

// Json::as_int(): static_cast<int> of a number, 0 for anything else.
static int jint(const JsonValue *v) { return v && v->type == JSON_NUMBER ? (int)v->number : 0; }

static NbOutput output_of(NbOutputKind kind) {
    NbOutput o;
    nb_output_init(&o);
    o.kind = kind;
    return o;
}

static NbOutput output_copy(const NbOutput *src) {
    NbOutput o;
    nb_output_copy(&o, src);
    return o;
}

// NotebookAppendOutput(cell, out): appends a copy.
static void append_output(NbCell *cell, const NbOutput *out) {
    NbOutput copy = output_copy(out);
    nb_append_output(cell, &copy);
    nb_output_free(&copy);
}

// nb_output_display_lines(out) as a fresh list in `lines`.
static void display_lines(const NbOutput *out, StrList *lines) {
    strlist_free(lines);
    nb_output_display_lines(out, lines);
}

static void content_key(const char *data, char buf[17]) { nb_content_key(sv_from_cstr(data), buf); }

// The old ParseNotebookKernelMessage: `out` replaced only on success.
static bool parse_kernel_message(const char *line, NbKernelMessage *out) {
    NbKernelMessage m;
    nb_kernel_message_init(&m);
    const bool ok = nb_parse_kernel_message(sv_from_cstr(line), &m);
    if (ok) {
        nb_kernel_message_free(out);
        *out = m;
    } else {
        nb_kernel_message_free(&m);
    }
    return ok;
}

// The old ParseRmdChunkHeader: `out` replaced only on success.
static bool parse_rmd_header(const char *line, NbRmdChunkHeader *out, int *fence_len) {
    NbRmdChunkHeader h;
    nb_rmd_header_init(&h);
    const bool ok = nb_parse_rmd_chunk_header(sv_from_cstr(line), &h, fence_len);
    if (ok) {
        nb_rmd_header_free(out);
        *out = h;
    } else {
        nb_rmd_header_free(&h);
    }
    return ok;
}

static NbKernelSpec kernel_spec(const char *name, const char *display, const char *language, const char *const *command,
                                size_t ncommand, NbKernelMode mode) {
    NbKernelSpec s;
    s.name = str_from_cstr(name);
    s.display_name = str_from_cstr(display);
    s.language = str_from_cstr(language);
    s.command = (StrList)STRLIST_INIT;
    for (size_t k = 0; k < ncommand; k++) strlist_push_cstr(&s.command, command[k]);
    s.mode = mode;
    return s;
}

static void kernel_spec_free(NbKernelSpec *s) {
    str_free(&s->name);
    str_free(&s->display_name);
    str_free(&s->language);
    strlist_free(&s->command);
}

// NotebookDefaultKernel(d, specs) == want.
static bool default_kernel_is(const NbDoc *d, const NbKernelSpec *specs, size_t n, const char *want) {
    Str k = nb_default_kernel(&d->metadata, specs, n);
    const bool ok = str_is(&k, want);
    str_free(&k);
    return ok;
}

// The R Markdown code chunks' (header row, close row) pairs are exactly
// `want` (2*n ints). Matched against knitr 1.51's own splitter
// (knitr:::group_indices).
static bool code_spans_are(const StrList *ls, const int *want, size_t n) {
    NbSpanArray spans = ARRAY_INIT;
    scan_rmd(ls, &spans);
    size_t got = 0;
    bool ok = true;
    for (size_t k = 0; k < spans.len; k++) {
        const NbCellSpan *sp = &spans.items[k];
        if (sp->type != NB_CELL_CODE) continue;
        if (got >= n || sp->marker_row != want[2 * got] || sp->close_row != want[2 * got + 1]) ok = false;
        got++;
    }
    nb_spans_free(&spans);
    return ok && got == n;
}

int main(void) {
    // --- Extension check
    {
        CHECK(nb_is_ipynb_path(SV_LIT("a/b/notebook.ipynb")));
        CHECK(nb_is_ipynb_path(SV_LIT("X.IPYNB")));
        CHECK(!nb_is_ipynb_path(SV_LIT("notebook.py")));
        CHECK(!nb_is_ipynb_path(SV_LIT("dir.ipynb/file")));
    }

    // --- Parse: cell types, sources, execution counts, outputs, metadata
    NbDoc doc;
    nb_doc_init(&doc);
    {
        Str err = STR_INIT;
        CHECK(parse_notebook(sv_from_cstr(kSample), &doc, &err));
        CHECK(doc.cells.len == 3);
        CHECK(doc.nbformat == 4 && doc.nbformat_minor == 5);
        CHECK(doc.cells.items[0].type == NB_CELL_MARKDOWN);
        CHECK(str_is(&doc.cells.items[0].id, "aaa11111"));
        CHECK(str_is(&doc.cells.items[0].source, "# Title\n\nSome *prose*."));
        CHECK(doc.cells.items[1].type == NB_CELL_CODE);
        CHECK(doc.cells.items[1].execution_count == 3);
        CHECK(str_is(&doc.cells.items[1].source, "print('hello')\nprint('world')\n42"));
        CHECK(doc.cells.items[1].outputs.len == 2);
        CHECK(doc.cells.items[1].outputs.items[0].kind == NB_OUT_STREAM);
        CHECK(str_is(&doc.cells.items[1].outputs.items[0].name, "stdout"));
        CHECK(str_is(&doc.cells.items[1].outputs.items[0].text, "hello\nworld\n"));
        CHECK(doc.cells.items[1].outputs.items[1].kind == NB_OUT_EXECUTE_RESULT);
        CHECK(str_is(&doc.cells.items[1].outputs.items[1].text, "42"));
        CHECK(doc.cells.items[1].outputs.items[1].execution_count == 3);
        CHECK(doc.cells.items[1].outputs.items[1].raw.type != JSON_NULL);
        CHECK(jget(&doc.cells.items[1].metadata, "tags") && jget(&doc.cells.items[1].metadata, "tags")->type == JSON_ARRAY);
        CHECK(doc.cells.items[2].execution_count == -1);
        CHECK(doc.cells.items[2].source.len == 0);
        CHECK(sv_eq_cstr(jstr(jget(jget(&doc.metadata, "kernelspec"), "name")), "python3"));

        NbDoc bad;
        nb_doc_init(&bad);
        CHECK(!parse_notebook(SV_LIT("{\"nbformat\": 4}"), &bad, &err));
        CHECK(err.len != 0);
        CHECK(!parse_notebook(SV_LIT("not json"), &bad, &err));
        nb_doc_free(&bad);
        str_free(&err);
    }

    // --- Serialize: byte-identical round trip of Jupyter's own layout
    {
        Str out = STR_INIT;
        nb_serialize(&doc, &out);
        CHECK(str_is(&out, kSample));
        NbDoc again;
        nb_doc_init(&again);
        CHECK(parse_notebook(str_view(&out), &again, NULL));
        CHECK(again.cells.len == 3);
        CHECK(str_is(&again.cells.items[1].outputs.items[0].text, "hello\nworld\n"));
        nb_doc_free(&again);
        str_free(&out);
    }

    // --- Text view: markers + sources, blank separator, raw markdown
    {
        StrList lines = STRLIST_INIT;
        to_lines(&doc, &lines);
        CHECK(LINES_ARE(&lines,
            "# %% [markdown]", "# Title", "", "Some *prose*.", "",
            "# %%", "print('hello')", "print('world')", "42", "",
            "# %%"));

        NbCellType t = NB_CELL_RAW;
        CHECK(nb_parse_marker(SV_LIT("# %%"), &t) && t == NB_CELL_CODE);
        CHECK(nb_parse_marker(SV_LIT("  # %% [markdown] Title"), &t) && t == NB_CELL_MARKDOWN);
        CHECK(nb_parse_marker(SV_LIT("# %% [md]"), &t) && t == NB_CELL_MARKDOWN);
        CHECK(nb_parse_marker(SV_LIT("# %% [raw]"), &t) && t == NB_CELL_RAW);
        CHECK(!nb_parse_marker(SV_LIT("# %%%"), &t));
        CHECK(!nb_parse_marker(SV_LIT("x = 1  # %%"), &t));
        CHECK(!nb_parse_marker(SV_LIT("#%%"), &t));

        NbSpanArray spans = ARRAY_INIT;
        scan_cells(&lines, &spans);
        CHECK(spans.len == 3);
        CHECK(spans.items[0].marker_row == 0 && spans.items[0].first_row == 1 && spans.items[0].end_row == 5);
        CHECK(spans.items[0].type == NB_CELL_MARKDOWN);
        CHECK(spans.items[1].marker_row == 5 && spans.items[1].first_row == 6 && spans.items[1].end_row == 10);
        CHECK(spans.items[2].marker_row == 10 && spans.items[2].first_row == 11 && spans.items[2].end_row == 11);
        CHECK(span_source_is(&lines, &spans.items[0], "# Title\n\nSome *prose*."));
        CHECK(span_source_is(&lines, &spans.items[1], "print('hello')\nprint('world')\n42"));
        CHECK(span_source_is(&lines, &spans.items[2], ""));
        CHECK(nb_span_at_row(spans.items, spans.len, 0) == 0);
        CHECK(nb_span_at_row(spans.items, spans.len, 4) == 0);
        CHECK(nb_span_at_row(spans.items, spans.len, 5) == 1);
        CHECK(nb_span_at_row(spans.items, spans.len, 10) == 2);
        CHECK(nb_span_at_row(spans.items, spans.len, 11) == -1);

        // Implicit leading cell only when there's real content up front.
        StrList lead = STRLIST_INIT;
        SET_LINES(&lead, "", "x = 1", "# %%", "y");
        NbSpanArray lead_spans = ARRAY_INIT;
        scan_cells(&lead, &lead_spans);
        CHECK(lead_spans.len == 2);
        CHECK(lead_spans.items[0].marker_row == -1 && lead_spans.items[0].first_row == 0 && lead_spans.items[0].end_row == 2);
        CHECK(span_source_is(&lead, &lead_spans.items[0], "\nx = 1"));
        StrList blank_lead = STRLIST_INIT;
        SET_LINES(&blank_lead, "", "  ", "# %%", "y");
        NbSpanArray blank_spans = ARRAY_INIT;
        scan_cells(&blank_lead, &blank_spans);
        CHECK(blank_spans.len == 1);
        StrList none = STRLIST_INIT;
        NbSpanArray none_spans = ARRAY_INIT;
        scan_cells(&none, &none_spans);
        CHECK(none_spans.len == 0);

        NbDoc empty;
        nb_doc_init(&empty);
        StrList empty_lines = STRLIST_INIT;
        to_lines(&empty, &empty_lines);
        CHECK(LINES_ARE(&empty_lines, "# %%"));
        strlist_free(&empty_lines);
        nb_doc_free(&empty);
        nb_spans_free(&none_spans);
        nb_spans_free(&blank_spans);
        strlist_free(&blank_lead);
        nb_spans_free(&lead_spans);
        strlist_free(&lead);
        nb_spans_free(&spans);
        strlist_free(&lines);
    }

    // --- Sync, same cell count: in-place edit keeps outputs; type change drops them
    {
        NbDoc d;
        nb_doc_copy(&d, &doc);
        int next_uid = 1;
        StrList lines = STRLIST_INIT;
        to_lines(&d, &lines);
        lines_set(&lines, 6, "print('HELLO')");
        NbSpanArray spans = ARRAY_INIT;
        scan_cells(&lines, &spans);
        sync_lines(&d, &lines, &spans, &next_uid);
        CHECK(d.cells.len == 3);
        CHECK(str_is(&d.cells.items[1].source, "print('HELLO')\nprint('world')\n42"));
        CHECK(d.cells.items[1].outputs.len == 2);
        CHECK(str_is(&d.cells.items[1].id, "bbb22222"));
        CHECK(d.cells.items[0].uid == 1 && d.cells.items[1].uid == 2 && d.cells.items[2].uid == 3);

        lines_set(&lines, 5, "# %% [markdown]");
        scan_cells(&lines, &spans);
        sync_lines(&d, &lines, &spans, &next_uid);
        CHECK(d.cells.items[1].type == NB_CELL_MARKDOWN);
        CHECK(d.cells.items[1].outputs.len == 0);
        CHECK(d.cells.items[1].execution_count == -1);
        nb_spans_free(&spans);
        strlist_free(&lines);
        nb_doc_free(&d);
    }

    // --- Sync, cell count changed: match by source, fresh cells for the rest
    {
        NbDoc d;
        nb_doc_copy(&d, &doc);
        int next_uid = 10;
        StrList lines = STRLIST_INIT;
        to_lines(&d, &lines);
        NbSpanArray spans = ARRAY_INIT;
        scan_cells(&lines, &spans);
        sync_lines(&d, &lines, &spans, &next_uid);
        // Insert a new cell between the markdown and the code cell.
        lines_insert(&lines, 5, "# %%");
        lines_insert(&lines, 6, "z = 0");
        lines_insert(&lines, 7, "");
        scan_cells(&lines, &spans);
        CHECK(spans.len == 4);
        sync_lines(&d, &lines, &spans, &next_uid);
        CHECK(d.cells.len == 4);
        CHECK(str_is(&d.cells.items[0].id, "aaa11111"));
        CHECK(str_is(&d.cells.items[1].source, "z = 0"));
        CHECK(d.cells.items[1].outputs.len == 0);
        CHECK(d.cells.items[1].uid == 13);
        CHECK(d.cells.items[1].id.len != 0 && d.cells.items[1].id.len == 8);
        CHECK(str_is(&d.cells.items[2].id, "bbb22222"));
        CHECK(d.cells.items[2].outputs.len == 2);
        CHECK(d.cells.items[2].uid == 11);
        CHECK(str_is(&d.cells.items[3].id, "ccc33333"));

        // Delete the first (markdown) cell: everything else keeps identity.
        for (size_t k = 0; k < 5; k++) str_free(&lines.items[k]);
        array_remove_n(&lines, 0, 5);
        scan_cells(&lines, &spans);
        sync_lines(&d, &lines, &spans, &next_uid);
        CHECK(d.cells.len == 3);
        CHECK(str_is(&d.cells.items[0].source, "z = 0"));
        CHECK(str_is(&d.cells.items[1].id, "bbb22222") && d.cells.items[1].outputs.len == 2);
        CHECK(str_is(&d.cells.items[2].id, "ccc33333"));
        nb_spans_free(&spans);
        strlist_free(&lines);
        nb_doc_free(&d);
    }

    // --- Output display: ANSI stripping, trailing newline, truncation, slots
    {
        Str stripped = STR_INIT;
        nb_strip_ansi(SV_LIT("\x1b[31mred\x1b[0m plain\r\n"), &stripped);
        CHECK(str_is(&stripped, "red plain\n"));
        str_free(&stripped);
        NbOutput s = output_of(NB_OUT_STREAM);
        str_set(&s.name, SV_LIT("stdout"));
        str_set(&s.text, SV_LIT("a\nb\n"));
        StrList shown = STRLIST_INIT;
        display_lines(&s, &shown);
        CHECK(LINES_ARE(&shown, "a", "b"));
        CHECK(nb_output_slots(&s, 0.52) == 2);

        NbOutput blank;
        nb_output_init(&blank);
        display_lines(&blank, &shown);
        CHECK(shown.len == 0);
        CHECK(nb_output_slots(&blank, 0.52) == 0);

        NbOutput big = output_of(NB_OUT_STREAM);
        for (int i = 0; i < 100; i++) str_append_cstr(&big.text, "line\n");
        display_lines(&big, &shown);
        CHECK((int)shown.len == NB_MAX_OUTPUT_LINES + 1);
        CHECK(str_is(&shown.items[shown.len - 1], "... (60 more lines)"));

        NbOutput err = output_of(NB_OUT_ERROR);
        str_set(&err.text, SV_LIT("Traceback\nValueError: x"));
        CHECK(nb_output_slots(&err, 0.52) == 2);

        int w = 0, h = 0;
        CHECK(nb_png_dimensions_from_base64(sv_from_cstr(kTinyPng), &w, &h));
        CHECK(w == 1 && h == 1);
        CHECK(!nb_png_dimensions_from_base64(SV_LIT("aGVsbG8="), &w, &h));
        CHECK(nb_image_slots(640, 480, 0.52) == 29);
        CHECK(nb_image_slots(640, 480, 0.38) == 21);
        CHECK(nb_image_slots(640, 480, 0.0) == 29);
        CHECK(nb_image_slots(1000, 100, 0.52) == 4);
        CHECK(nb_image_slots(100, 1000, 0.52) == NB_IMAGE_MAX_SLOTS);
        CHECK(nb_image_slots(0, 0, 0.52) == 20);

        NbOutput img = output_of(NB_OUT_DISPLAY_DATA);
        str_set(&img.image_png, sv_from_cstr(kTinyPng));
        img.image_width = 640;
        img.image_height = 480;
        str_set(&img.text, SV_LIT("<Figure>"));
        display_lines(&img, &shown);
        CHECK(shown.len == 0);
        CHECK(nb_output_slots(&img, 0.52) == 29);

        NbCell cell;
        nb_cell_init(&cell);
        cell.type = NB_CELL_CODE;
        array_push(&cell.outputs, output_copy(&s));
        array_push(&cell.outputs, output_copy(&img));
        array_push(&cell.outputs, output_copy(&err));
        CHECK(nb_cell_output_slots(&cell, 0.52) == 2 + 29 + 2);
        cell.type = NB_CELL_MARKDOWN;
        CHECK(nb_cell_output_slots(&cell, 0.52) == 0);

        char k1[17], k2[17];
        content_key("abc", k1);
        content_key("abc", k2);
        CHECK(strcmp(k1, k2) == 0);
        content_key("abd", k2);
        CHECK(strcmp(k1, k2) != 0);
        content_key("", k1);
        CHECK(strlen(k1) == 16);
        nb_cell_free(&cell);
        nb_output_free(&img);
        nb_output_free(&err);
        nb_output_free(&big);
        nb_output_free(&blank);
        strlist_free(&shown);
        nb_output_free(&s);
    }

    // --- Append: consecutive same-name streams merge, others don't
    {
        NbCell cell;
        nb_cell_init(&cell);
        NbOutput a = output_of(NB_OUT_STREAM);
        str_set(&a.name, SV_LIT("stdout"));
        str_set(&a.text, SV_LIT("1\n"));
        NbOutput b = output_copy(&a);
        str_set(&b.text, SV_LIT("2\n"));
        NbOutput e = output_copy(&a);
        str_set(&e.name, SV_LIT("stderr"));
        str_set(&e.text, SV_LIT("oops\n"));
        append_output(&cell, &a);
        append_output(&cell, &b);
        append_output(&cell, &e);
        append_output(&cell, &b);
        CHECK(cell.outputs.len == 3);
        CHECK(str_is(&cell.outputs.items[0].text, "1\n2\n"));
        CHECK(str_is(&cell.outputs.items[1].name, "stderr"));
        CHECK(str_is(&cell.outputs.items[2].text, "2\n"));

        NbCell flood;
        nb_cell_init(&flood);
        NbOutput chunk = output_copy(&a);
        str_clear(&chunk.text);
        for (size_t k = 0; k < NB_MAX_STREAM_BYTES / 2 + 10; k++) str_push(&chunk.text, 'x');
        append_output(&flood, &chunk);
        append_output(&flood, &chunk);
        append_output(&flood, &chunk);
        CHECK(flood.outputs.len == 1);
        CHECK(flood.outputs.items[0].text.len < NB_MAX_STREAM_BYTES + 64);
        CHECK(sv_find(str_view(&flood.outputs.items[0].text), SV_LIT("[output truncated]"), 0) != SV_NPOS);
        nb_output_free(&chunk);
        nb_cell_free(&flood);
        nb_output_free(&e);
        nb_output_free(&b);
        nb_output_free(&a);
        nb_cell_free(&cell);
    }

    // --- Serialize kernel-produced outputs (no raw JSON) in nbformat shape
    {
        NbDoc d;
        nb_doc_init(&d);
        NbCell c;
        nb_cell_init(&c);
        c.type = NB_CELL_CODE;
        str_set(&c.id, SV_LIT("deadbeef"));
        str_set(&c.source, SV_LIT("print(1)\n1"));
        c.execution_count = 7;
        json_set_object(&c.metadata);
        NbOutput s = output_of(NB_OUT_STREAM);
        str_set(&s.name, SV_LIT("stdout"));
        str_set(&s.text, SV_LIT("1\n"));
        NbOutput r = output_of(NB_OUT_EXECUTE_RESULT);
        str_set(&r.text, SV_LIT("1"));
        r.execution_count = 7;
        NbOutput img = output_of(NB_OUT_DISPLAY_DATA);
        str_set(&img.image_png, sv_from_cstr(kTinyPng));
        NbOutput err = output_of(NB_OUT_ERROR);
        str_set(&err.ename, SV_LIT("E"));
        str_set(&err.evalue, SV_LIT("v"));
        str_set(&err.text, SV_LIT("Traceback\nE: v"));
        array_push(&c.outputs, s);
        array_push(&c.outputs, r);
        array_push(&c.outputs, img);
        array_push(&c.outputs, err);
        array_push(&d.cells, c);
        json_set_object(&d.metadata);
        Str out = STR_INIT;
        nb_serialize(&d, &out);
        NbDoc back;
        nb_doc_init(&back);
        CHECK(parse_notebook(str_view(&out), &back, NULL));
        CHECK(back.cells.len == 1);
        const NbCell *bc = &back.cells.items[0];
        CHECK(str_is(&bc->id, "deadbeef"));
        CHECK(bc->execution_count == 7);
        CHECK(str_is(&bc->source, "print(1)\n1"));
        CHECK(bc->outputs.len == 4);
        CHECK(str_is(&bc->outputs.items[0].text, "1\n"));
        CHECK(bc->outputs.items[1].kind == NB_OUT_EXECUTE_RESULT);
        CHECK(bc->outputs.items[1].execution_count == 7);
        CHECK(str_is(&bc->outputs.items[2].image_png, kTinyPng));
        CHECK(bc->outputs.items[2].image_width == 1);
        CHECK(bc->outputs.items[3].kind == NB_OUT_ERROR);
        CHECK(str_is(&bc->outputs.items[3].text, "Traceback\nE: v"));
        CHECK(sv_find(str_view(&out), SV_LIT("\"nbformat_minor\": 5"), 0) != SV_NPOS);
        CHECK(sv_find(str_view(&out), SV_LIT("\"image/png\": \""), 0) != SV_NPOS);
        nb_doc_free(&back);
        str_free(&out);
        nb_doc_free(&d);
    }

    // --- Kernel protocol
    {
        Str req = STR_INIT;
        nb_kernel_execute_request(3, SV_LIT("print(\"x\")\n"), &req);
        JsonValue j;
        json_init(&j);
        CHECK(json_parse(str_view(&req), &j));
        CHECK(sv_eq_cstr(jstr(jget(&j, "op")), "execute"));
        CHECK(jint(jget(&j, "id")) == 3);
        CHECK(sv_eq_cstr(jstr(jget(&j, "code")), "print(\"x\")\n"));
        CHECK(req.ptr[req.len - 1] == '\n');
        CHECK(strcmp(nb_kernel_shutdown_request(), "{\"op\":\"shutdown\"}\n") == 0);

        NbKernelMessage m;
        nb_kernel_message_init(&m);
        CHECK(parse_kernel_message("{\"type\":\"stream\",\"id\":2,\"name\":\"stdout\",\"text\":\"hi\\n\"}", &m));
        CHECK(str_is(&m.type, "stream") && m.id == 2 && str_is(&m.name, "stdout") && str_is(&m.text, "hi\n"));
        CHECK(parse_kernel_message(
            "{\"type\":\"error\",\"id\":2,\"ename\":\"ValueError\",\"evalue\":\"boom\",\"traceback\":[\"a\",\"b\"]}", &m));
        CHECK(str_is(&m.ename, "ValueError") && m.traceback.len == 2 && str_is(&m.traceback.items[1], "b"));
        CHECK(parse_kernel_message("{\"type\":\"done\",\"id\":2,\"execution_count\":9}", &m));
        CHECK(m.execution_count == 9);
        CHECK(parse_kernel_message("{\"type\":\"ready\",\"python\":\"3.12.0\"}", &m));
        CHECK(str_is(&m.python, "3.12.0") && m.id == -1);
        CHECK(parse_kernel_message("{\"type\":\"execute_result\",\"id\":1,\"text\":\"42\",\"png\":null}", &m));
        CHECK(m.png.len == 0 && str_is(&m.text, "42"));
        CHECK(!parse_kernel_message("garbage", &m));
        CHECK(!parse_kernel_message("{\"id\":1}", &m));

        const char *script = nb_kernel_script();
        CHECK(strstr(script, "\"type\": \"ready\"") != NULL);
        CHECK(strstr(script, "mep_nb_backend") != NULL);
        nb_kernel_message_free(&m);
        json_free(&j);
        str_free(&req);
    }

    // --- Per-cell kernels
    {
        static const char *const r_cmd[] = {"R", "--slave"};
        static const char *const node_cmd[] = {"node"};
        NbKernelSpec specs[3];
        specs[0] = kernel_spec("python3", "Python 3", "py", NULL, 0, NB_KERNEL_PYTHON);
        specs[1] = kernel_spec("ir", "R", "r", r_cmd, 2, NB_KERNEL_SCRIPT);
        specs[2] = kernel_spec("javascript", "JavaScript", "js", node_cmd, 1, NB_KERNEL_SCRIPT);
        CHECK(nb_find_kernel(specs, 3, SV_LIT("ir")) >= 0);
        CHECK(str_is(&specs[nb_find_kernel(specs, 3, SV_LIT("ir"))].language, "r"));
        CHECK(nb_find_kernel(specs, 3, SV_LIT("nope")) < 0);

        NbCell cell;
        nb_cell_init(&cell);
        CHECK(nb_cell_kernel(&cell).len == 0);
        nb_set_cell_kernel(&cell, SV_LIT("ir"));
        CHECK(sv_eq_cstr(nb_cell_kernel(&cell), "ir"));
        CHECK(sv_eq_cstr(jstr(jget(&cell.metadata, "kernel")), "ir"));
        nb_set_cell_kernel(&cell, SV_LIT(""));
        CHECK(sv_eq_cstr(jstr(jget(&cell.metadata, "kernel")), ""));

        // Default kernel: kernelspec.name wins when registered.
        NbDoc d;
        nb_doc_init(&d);
        json_set_object(&d.metadata);
        json_set_object(json_object_set(&d.metadata, SV_LIT("kernelspec")));
        json_set_string(json_object_set(json_object_set(&d.metadata, SV_LIT("kernelspec")), SV_LIT("name")), SV_LIT("ir"));
        CHECK(default_kernel_is(&d, specs, 3, "ir"));
        // An unregistered kernelspec.name falls to a language match...
        json_set_string(json_object_set(json_object_set(&d.metadata, SV_LIT("kernelspec")), SV_LIT("name")), SV_LIT("ir64"));
        json_set_string(json_object_set(json_object_set(&d.metadata, SV_LIT("kernelspec")), SV_LIT("language")), SV_LIT("javascript"));
        CHECK(default_kernel_is(&d, specs, 3, "javascript"));
        // ...then to the first registered kernel.
        json_set_object(&d.metadata);
        CHECK(default_kernel_is(&d, specs, 3, "python3"));
        // Empty registry: the built-in python3 name.
        CHECK(default_kernel_is(&d, NULL, 0, "python3"));

        CHECK(sv_eq_cstr(nb_kernel_language_name(&specs[0]), "python"));
        CHECK(sv_eq_cstr(nb_kernel_language_name(&specs[1]), "r"));

        // Script exit folding.
        NbCell sc;
        nb_cell_init(&sc);
        nb_append_script_exit(&sc, 0, SV_LIT("node"));  // success: no output
        CHECK(sc.outputs.len == 0);
        nb_append_script_exit(&sc, 3, SV_LIT("node"));
        CHECK(sc.outputs.len == 1 && sc.outputs.items[0].kind == NB_OUT_ERROR);
        CHECK(sv_find(str_view(&sc.outputs.items[0].evalue), SV_LIT("status 3"), 0) != SV_NPOS);
        NbCell sc2;
        nb_cell_init(&sc2);
        nb_append_script_exit(&sc2, -1, SV_LIT("R"));
        CHECK(sv_find(str_view(&sc2.outputs.items[0].evalue), SV_LIT("could not start R"), 0) != SV_NPOS);
        nb_cell_free(&sc2);
        nb_cell_free(&sc);
        nb_doc_free(&d);
        nb_cell_free(&cell);
        for (size_t k = 0; k < 3; k++) kernel_spec_free(&specs[k]);
    }

    // --- Kernel inheritance: a hand-typed new marker keeps the previous cell's kernel
    {
        NbDoc d;
        nb_doc_init(&d);
        StrList lines = STRLIST_INIT;
        SET_LINES(&lines, "# %%", "a = 1");
        NbSpanArray spans = ARRAY_INIT;
        scan_cells(&lines, &spans);
        int uid = 1;
        sync_lines(&d, &lines, &spans, &uid);
        CHECK(d.cells.len == 1);
        nb_set_cell_kernel(&d.cells.items[0], SV_LIT("ir"));

        // Append a second cell in the text; it should inherit "ir".
        SET_LINES(&lines, "# %%", "a = 1", "", "# %%", "b = 2");
        scan_cells(&lines, &spans);
        sync_lines(&d, &lines, &spans, &uid);
        CHECK(d.cells.len == 2);
        CHECK(sv_eq_cstr(nb_cell_kernel(&d.cells.items[0]), "ir"));
        CHECK(sv_eq_cstr(nb_cell_kernel(&d.cells.items[1]), "ir"));
        nb_spans_free(&spans);
        strlist_free(&lines);
        nb_doc_free(&d);
    }

    // --- R Markdown: extension, chunk headers
    {
        CHECK(nb_is_rmd_path(SV_LIT("report.Rmd")));
        CHECK(nb_is_rmd_path(SV_LIT("a/b/x.rmd")));
        CHECK(!nb_is_rmd_path(SV_LIT("x.md")));
        CHECK(!nb_is_rmd_path(SV_LIT("x.R")));

        NbRmdChunkHeader h;
        nb_rmd_header_init(&h);
        int fence = 0;
        CHECK(parse_rmd_header("```{r}", &h, &fence));
        CHECK(str_is(&h.engine, "r") && h.label.len == 0 && h.eval && fence == 3);
        CHECK(parse_rmd_header("```{r setup}", &h, NULL));
        CHECK(str_is(&h.engine, "r") && str_is(&h.label, "setup"));
        CHECK(parse_rmd_header("```{r, setup}", &h, NULL));
        CHECK(str_is(&h.label, "setup"));
        CHECK(parse_rmd_header("```{r lab, echo=FALSE, fig.dim=c(5, 3)}", &h, NULL));
        CHECK(str_is(&h.label, "lab"));
        CHECK(h.options.len == 2);
        CHECK(str_is(&h.options.items[0].key, "echo") && str_is(&h.options.items[0].value, "FALSE"));
        CHECK(str_is(&h.options.items[1].key, "fig.dim") && str_is(&h.options.items[1].value, "c(5, 3)"));
        CHECK(parse_rmd_header("```{r eval=F}", &h, NULL));
        CHECK(!h.eval && h.label.len == 0);
        CHECK(parse_rmd_header("```{r, eval = FALSE, label='named'}", &h, NULL));
        CHECK(!h.eval && str_is(&h.label, "named"));
        CHECK(parse_rmd_header("  ````{python}  ", &h, &fence));
        CHECK(str_is(&h.engine, "python") && fence == 4);
        CHECK(parse_rmd_header("``` {r}", &h, NULL));
        CHECK(parse_rmd_header("```{r fig.cap=\"a, b\"}", &h, NULL));
        CHECK(h.options.len == 1 && str_is(&h.options.items[0].value, "\"a, b\""));
        CHECK(!parse_rmd_header("```r", &h, NULL));
        CHECK(!parse_rmd_header("```", &h, NULL));
        CHECK(!parse_rmd_header("``{r}", &h, NULL));
        CHECK(!parse_rmd_header("```{r} trailing", &h, NULL));
        CHECK(!parse_rmd_header("text ```{r}", &h, NULL));
        // knitr's engine is [A-Za-z0-9_]+, then a space, a comma or `}`.
        CHECK(!parse_rmd_header("```{r.lab}", &h, NULL));
        CHECK(!parse_rmd_header("```{r-1}", &h, NULL));
        CHECK(!parse_rmd_header("```{=html}", &h, NULL));
        CHECK(parse_rmd_header("> ```{r}", &h, NULL));
        CHECK(str_is(&h.indent, "> ") && str_is(&h.fence, "> ```"));
        nb_rmd_header_free(&h);
    }

    // --- R Markdown: scanning chunks and prose
    {
        StrList lines = STRLIST_INIT;
        SET_LINES(&lines,
            "---",              // 0
            "title: x",         // 1
            "---",              // 2
            "",                 // 3
            "```{r setup}",     // 4
            "x <- 1",           // 5
            "",                 // 6
            "```",              // 7
            "Prose with ```r",  // 8
            "```r",             // 9  display fence, not a chunk
            "```{r}",           // 10 inside it -- still a chunk: knitr runs it
            "```",              // 11
            "```{r, eval=FALSE}",  // 12
            "y",                // 13
            "````",             // 14 no exact close follows: knitr errors; we close
            "```{python}",      // 15 unclosed: runs to EOF
            "print(1)");        // 16
        NbSpanArray spans = ARRAY_INIT;
        scan_rmd(&lines, &spans);
        const NbCellSpan *sp = spans.items;
        CHECK(spans.len == 6);
        CHECK(sp[0].type == NB_CELL_MARKDOWN && sp[0].first_row == 0 && sp[0].end_row == 4);
        CHECK(sp[1].type == NB_CELL_CODE);
        CHECK(sp[1].marker_row == 4 && sp[1].first_row == 5 && sp[1].end_row == 7 && sp[1].close_row == 7);
        CHECK(str_is(&sp[1].engine, "r") && str_is(&sp[1].label, "setup") && sp[1].eval);
        CHECK(span_source_is(&lines, &sp[1], "x <- 1"));
        CHECK(sp[2].type == NB_CELL_MARKDOWN && sp[2].first_row == 8 && sp[2].end_row == 10);
        CHECK(sp[3].type == NB_CELL_CODE && sp[3].marker_row == 10 && sp[3].close_row == 11);
        CHECK(sp[4].marker_row == 12 && sp[4].close_row == 14 && !sp[4].eval);
        CHECK(str_is(&sp[5].engine, "python") && sp[5].end_row == 17 && sp[5].close_row == 16);
        CHECK(nb_span_at_row(spans.items, spans.len, 7) == 1);  // closing fence belongs to the chunk
        CHECK(nb_span_at_row(spans.items, spans.len, 4) == 1);
        CHECK(nb_span_at_row(spans.items, spans.len, 8) == 2);
        CHECK(nb_span_last_row(&sp[1]) == 7);
        CHECK(nb_span_last_row(&sp[0]) == 3);

        // Matched against knitr 1.51's own splitter (knitr:::group_indices).
        StrList ls = STRLIST_INIT;
        // A chunk quoted in a 4-backtick or ~~~ block runs.
        SET_LINES(&ls, "a", "````markdown", "```{r}", "x", "```", "````");
        CHECK(code_spans_are(&ls, (const int[]){2, 4}, 1));
        SET_LINES(&ls, "a", "~~~", "```{r}", "x", "```", "~~~");
        CHECK(code_spans_are(&ls, (const int[]){2, 4}, 1));
        // A fence that doesn't repeat the opener exactly is code when an
        // exact close follows.
        SET_LINES(&ls, "```{r}", "x", "````", "y", "```");
        CHECK(code_spans_are(&ls, (const int[]){0, 4}, 1));
        SET_LINES(&ls, "```{r}", "x", "  ```", "y", "```");
        CHECK(code_spans_are(&ls, (const int[]){0, 4}, 1));
        SET_LINES(&ls, "````{r}", "cat('```')", "```", "x", "````");
        CHECK(code_spans_are(&ls, (const int[]){0, 4}, 1));
        // A new opener inside a chunk starts a new one.
        SET_LINES(&ls, "```{r}", "x", "```{r}", "y", "```");
        CHECK(code_spans_are(&ls, (const int[]){0, 1, 2, 4}, 2));
        // Indented and blockquoted chunks lose their prefix, as knitr strips it.
        StrList quoted = STRLIST_INIT;
        SET_LINES(&quoted, "> ```{r}", "> 1 + 1", ">", "> ```");
        NbSpanArray qs = ARRAY_INIT;
        scan_rmd(&quoted, &qs);
        CHECK(qs.len == 1 && qs.items[0].close_row == 3);
        CHECK(span_source_is(&quoted, &qs.items[0], "1 + 1"));
        StrList listed = STRLIST_INIT;
        SET_LINES(&listed, "1. item", "", "    ```{python}", "    if True:", "        print(1)", "    ```");
        NbSpanArray lsp = ARRAY_INIT;
        scan_rmd(&listed, &lsp);
        CHECK(lsp.len == 2 && lsp.items[1].close_row == 5);
        CHECK(span_source_is(&listed, &lsp.items[1], "if True:\n    print(1)"));

        // The LaTeX preview's view of an .Rmd: prose only.
        StrList rmd_doc = STRLIST_INIT;
        SET_LINES(&rmd_doc, "---", "title: \"$x$\"", "---", "Cost $a_i$ in `r x$y` and `df$z`.", "```{r}", "df$a",
                  "```", "```", "p$q", "```", "$$", "\\sum_k d_k", "$$");
        StrList masked = STRLIST_INIT;
        {
            ViewArray v = views_of(&rmd_doc);
            nb_mask_rmd_for_math(v.items, v.len, &masked);
            array_free(&v);
        }
        CHECK(masked.len == rmd_doc.len);
        for (size_t i = 0; i < rmd_doc.len; i++) CHECK(masked.items[i].len == rmd_doc.items[i].len);
        CHECK(sv_find_char(str_view(&masked.items[1]), '$', 0) == SV_NPOS);
        CHECK(str_is(&masked.items[3], "Cost $a_i$ in         and       ."));
        CHECK(sv_find_char(str_view(&masked.items[5]), '$', 0) == SV_NPOS && sv_find_char(str_view(&masked.items[8]), '$', 0) == SV_NPOS);
        CHECK(str_is(&masked.items[10], "$$") && str_is(&masked.items[11], "\\sum_k d_k") && str_is(&masked.items[12], "$$"));

        // Blank-only gaps between chunks are not prose cells.
        StrList tight = STRLIST_INIT;
        SET_LINES(&tight, "```{r}", "1", "```", "", "```{r}", "2", "```");
        NbSpanArray t = ARRAY_INIT;
        scan_rmd(&tight, &t);
        CHECK(t.len == 2);
        CHECK(t.items[0].type == NB_CELL_CODE && t.items[1].type == NB_CELL_CODE);

        // Percent-format spans keep their old last row.
        StrList pct = STRLIST_INIT;
        SET_LINES(&pct, "# %%", "a", "b", "", "# %%");
        NbSpanArray p = ARRAY_INIT;
        scan_cells(&pct, &p);
        CHECK(nb_span_last_row(&p.items[0]) == 3);
        CHECK(nb_span_last_row(&p.items[1]) == 4);
        nb_spans_free(&p);
        strlist_free(&pct);
        nb_spans_free(&t);
        strlist_free(&tight);
        strlist_free(&masked);
        strlist_free(&rmd_doc);
        nb_spans_free(&lsp);
        strlist_free(&listed);
        nb_spans_free(&qs);
        strlist_free(&quoted);
        strlist_free(&ls);
        nb_spans_free(&spans);
        strlist_free(&lines);
    }

    // --- R Markdown: outputs survive edits, and the cache round trip
    {
        StrList lines = STRLIST_INIT;
        SET_LINES(&lines, "Intro", "```{r a}", "x <- 1", "```", "```{r b}", "x + 1", "```");
        NbDoc d;
        nb_doc_init(&d);
        int uid = 1;
        NbSpanArray spans = ARRAY_INIT;
        scan_rmd(&lines, &spans);
        sync_lines(&d, &lines, &spans, &uid);
        CHECK(d.cells.len == 3);
        NbOutput o = output_of(NB_OUT_STREAM);
        str_set(&o.name, SV_LIT("stdout"));
        str_set(&o.text, SV_LIT("[1] 2\n"));
        append_output(&d.cells.items[2], &o);
        d.cells.items[2].execution_count = 2;
        NbOutput img = output_of(NB_OUT_DISPLAY_DATA);
        str_set(&img.image_png, sv_from_cstr(kTinyPng));
        {
            char key[17];
            nb_content_key(str_view(&img.image_png), key);
            str_set(&img.image_key, sv_from_cstr(key));
        }
        append_output(&d.cells.items[2], &img);

        // Edit the prose and add a new chunk above: chunk b keeps its outputs.
        SET_LINES(&lines, "Intro, longer", "", "```{r new}", "z", "```", "```{r a}", "x <- 1", "```", "```{r b}", "x + 1", "```");
        scan_rmd(&lines, &spans);
        sync_lines(&d, &lines, &spans, &uid);
        CHECK(d.cells.len == 4);
        CHECK(str_is(&d.cells.items[3].source, "x + 1"));
        CHECK(d.cells.items[3].outputs.len == 2);

        Str cache = STR_INIT;
        nb_serialize_output_cache(&d, spans.items, spans.len, &cache);
        NbDoc fresh;
        nb_doc_init(&fresh);
        int uid2 = 1;
        sync_lines(&fresh, &lines, &spans, &uid2);
        CHECK(nb_apply_output_cache(&fresh, str_view(&cache)) == 1);
        CHECK(fresh.cells.items[3].outputs.len == 2);
        CHECK(fresh.cells.items[3].execution_count == 2);
        CHECK(str_is(&fresh.cells.items[3].outputs.items[0].text, "[1] 2\n"));
        CHECK(str_is(&fresh.cells.items[3].outputs.items[1].image_png, kTinyPng));
        CHECK(fresh.cells.items[3].outputs.items[1].image_width == 1);

        // A chunk edited while closed comes back without its stale output.
        StrList edited = STRLIST_INIT;
        for (size_t k = 0; k < lines.len; k++) strlist_push(&edited, str_view(&lines.items[k]));
        lines_set(&edited, 9, "x + 2");
        NbSpanArray es = ARRAY_INIT;
        scan_rmd(&edited, &es);
        NbDoc again;
        nb_doc_init(&again);
        int uid3 = 1;
        sync_lines(&again, &edited, &es, &uid3);
        CHECK(nb_apply_output_cache(&again, str_view(&cache)) == 0);
        CHECK(again.cells.items[3].outputs.len == 0);
        CHECK(nb_apply_output_cache(&again, SV_LIT("not json")) == 0);
        CHECK(nb_apply_output_cache(&again, SV_LIT("")) == 0);
        nb_doc_free(&again);
        nb_spans_free(&es);
        strlist_free(&edited);
        nb_doc_free(&fresh);
        str_free(&cache);
        nb_output_free(&img);
        nb_output_free(&o);
        nb_spans_free(&spans);
        nb_doc_free(&d);
        strlist_free(&lines);
    }

    nb_doc_free(&doc);
    printf("notebook_doc tests passed\n");
    return 0;
}
