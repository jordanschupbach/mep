// Windowless test for the mepml language server's analysis half
// (mepml_lsp.h): diagnostics, completion, hover, definition, references,
// rename, symbols, folds, code actions and formatting, driven directly --
// no process, no JSON-RPC. Then every entry point at every position of
// randomly damaged copies of test.mepml (run it in the Sanitize build).
// CHECK(), never assert(): the Release build strips assert() entirely.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/mt19937.h"
#include "base/sort.h"
#include "base/str.h"
#include "mepml_lsp.h"

// The repository's reference document, which the build passes in; run
// from the repository root without it.
#ifndef MEPML_REFERENCE_FILE
#define MEPML_REFERENCE_FILE "test.mepml"
#endif

static void Check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

// --- Lines ------------------------------------------------------------------
// A document is a StrList of its lines. The lists a test makes are kept
// here and freed at the end (track); the API's results are freed where
// they are used.

typedef ARRAY(StrView) Views;
typedef ARRAY(StrList *) ListPool;
static ListPool g_lists = ARRAY_INIT;

static StrList *track(StrList l) {
    StrList *p = (StrList *)malloc(sizeof *p);
    if (!p) abort();
    *p = l;
    array_push(&g_lists, p);
    return p;
}

static void free_tracked(void) {
    for (size_t i = 0; i < g_lists.len; i++) {
        strlist_free(g_lists.items[i]);
        free(g_lists.items[i]);
    }
    array_free(&g_lists);
}

static StrList *lines_of(const char *const *lines, size_t n) {
    StrList l = STRLIST_INIT;
    for (size_t i = 0; i < n; i++) strlist_push_cstr(&l, lines[i]);
    return track(l);
}
// A document written out line by line: L("a", "b").
#define L(...) \
    lines_of((const char *const[]){__VA_ARGS__}, sizeof((const char *const[]){__VA_ARGS__}) / sizeof(const char *))

static StrList copy_lines(const StrList *src) {
    StrList l = STRLIST_INIT;
    for (size_t i = 0; i < src->len; i++) strlist_push(&l, str_view(&src->items[i]));
    return l;
}

static Views views_of(const StrList *lines) {
    Views v = ARRAY_INIT;
    for (size_t i = 0; i < lines->len; i++) array_push(&v, str_view(&lines->items[i]));
    return v;
}

// The lines of the file as std::getline reads them; none when it cannot be read.
static void read_lines(const char *path, StrList *out) {
    Str text = STR_INIT;
    if (fs_read_file(path, &text)) {
        size_t pos = 0;
        while (pos < text.len) {
            size_t nl = sv_find_char(str_view(&text), '\n', pos);
            if (nl == SV_NPOS) nl = text.len;
            strlist_push(out, sv_make(text.ptr + pos, nl - pos));
            pos = nl + 1;
        }
    }
    str_free(&text);
}

static bool line_is(const StrList *lines, size_t i, const char *s) { return sv_eq_cstr(str_view(&lines->items[i]), s); }
static bool contains(const Str *s, const char *needle) { return sv_find(str_view(s), sv_from_cstr(needle), 0) != SV_NPOS; }
static bool starts(const Str *s, const char *prefix) { return sv_starts_with(str_view(s), sv_from_cstr(prefix)); }

// --- The analysis, over a StrList --------------------------------------------

static MepmlLspOpts NoFiles(void) {
    MepmlLspOpts o;
    o.doc_path = sv_make(NULL, 0);
    o.check_files = false;
    return o;
}

static MepmlLspDiags Diagnostics(const StrList *lines, const MepmlLspOpts *o) {
    Views v = views_of(lines);
    MepmlLspDiags l = {NULL, 0, 0};
    mepml_lsp_diagnostics(v.items, v.len, o, &l);
    array_free(&v);
    return l;
}

static MepmlLspItems Completions(const StrList *lines, int line, int col, const MepmlLspOpts *o) {
    Views v = views_of(lines);
    MepmlLspItems l = {NULL, 0, 0};
    mepml_lsp_completions(v.items, v.len, line, col, o, &l);
    array_free(&v);
    return l;
}

static MepmlLspHoverResult Hover(const StrList *lines, int line, int col, const MepmlLspOpts *o) {
    Views v = views_of(lines);
    MepmlLspHoverResult h;
    mepml_lsp_hover_init(&h);
    mepml_lsp_hover(v.items, v.len, line, col, o, &h);
    array_free(&v);
    return h;
}

static MepmlLspLoc Definition(const StrList *lines, int line, int col, const MepmlLspOpts *o) {
    Views v = views_of(lines);
    MepmlLspLoc c;
    mepml_lsp_loc_init(&c);
    mepml_lsp_definition(v.items, v.len, line, col, o, &c);
    array_free(&v);
    return c;
}

static MepmlLspRefSet References(const StrList *lines, int line, int col, const MepmlLspOpts *o) {
    Views v = views_of(lines);
    MepmlLspRefSet c;
    mepml_lsp_ref_set_init(&c);
    mepml_lsp_references(v.items, v.len, line, col, o, &c);
    array_free(&v);
    return c;
}

// *error is only written when the rename is refused.
static MepmlLspEdits Rename(const StrList *lines, int line, int col, const char *new_name, const MepmlLspOpts *o,
                            Str *error) {
    Views v = views_of(lines);
    Str err = STR_INIT;
    MepmlLspEdits l = {NULL, 0, 0};
    mepml_lsp_rename(v.items, v.len, line, col, sv_from_cstr(new_name), o, &err, &l);
    if (l.len == 0 && error) str_set(error, str_view(&err));
    str_free(&err);
    array_free(&v);
    return l;
}

static MepmlLspSyms Symbols(const StrList *lines) {
    Views v = views_of(lines);
    MepmlLspSyms l = {NULL, 0, 0};
    mepml_lsp_symbols(v.items, v.len, &l);
    array_free(&v);
    return l;
}

static MepmlLspFoldList Folds(const StrList *lines) {
    Views v = views_of(lines);
    MepmlLspFoldList l = {NULL, 0, 0};
    mepml_lsp_folds(v.items, v.len, &l);
    array_free(&v);
    return l;
}

static MepmlLspActions CodeActions(const StrList *lines, int line, const MepmlLspOpts *o) {
    Views v = views_of(lines);
    MepmlLspActions l = {NULL, 0, 0};
    mepml_lsp_code_actions(v.items, v.len, line, o, &l);
    array_free(&v);
    return l;
}

static MepmlLspEdits Format(const StrList *lines) {
    Views v = views_of(lines);
    MepmlLspEdits l = {NULL, 0, 0};
    mepml_lsp_format(v.items, v.len, &l);
    array_free(&v);
    return l;
}

static MepmlLspDiags MepssDiagnostics(const StrList *lines) {
    Views v = views_of(lines);
    MepmlLspDiags l = {NULL, 0, 0};
    mepss_lsp_diagnostics(v.items, v.len, &l);
    array_free(&v);
    return l;
}

static MepmlLspItems MepssCompletions(const StrList *lines, int line, int col) {
    Views v = views_of(lines);
    MepmlLspItems l = {NULL, 0, 0};
    mepss_lsp_completions(v.items, v.len, line, col, &l);
    array_free(&v);
    return l;
}

static MepmlLspHoverResult MepssHover(const StrList *lines, int line, int col) {
    Views v = views_of(lines);
    MepmlLspHoverResult h;
    mepml_lsp_hover_init(&h);
    mepss_lsp_hover(v.items, v.len, line, col, &h);
    array_free(&v);
    return h;
}

// --- Helpers ----------------------------------------------------------------

// `line` -1: on any line.
static bool Has(const MepmlLspDiags *ds, const char *code, int line) {
    for (size_t i = 0; i < ds->len; i++)
        if (sv_eq_cstr(str_view(&ds->items[i].code), code) && (line < 0 || ds->items[i].line == line)) return true;
    return false;
}

// The item labelled `label` in `items`, NULL when it is not offered.
static const MepmlLspItem *Item(const MepmlLspItems *items, const char *label) {
    for (size_t i = 0; i < items->len; i++)
        if (sv_eq_cstr(str_view(&items->items[i].label), label)) return &items->items[i];
    return NULL;
}

static int edit_latest_first(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const MepmlLspEdit *a = (const MepmlLspEdit *)pa, *b = (const MepmlLspEdit *)pb;
    // std::sort's comparator: a before b when it starts later.
    const bool a_first = a->start_line != b->start_line ? a->start_line > b->start_line : a->start_col > b->start_col;
    const bool b_first = b->start_line != a->start_line ? b->start_line > a->start_line : b->start_col > a->start_col;
    return a_first ? -1 : b_first ? 1 : 0;
}

// Applies edits the way mep's client does (latest first). A new list (tracked).
static StrList *Apply(const StrList *src, const MepmlLspEdits *edits_in) {
    StrList lines = copy_lines(src);
    MepmlLspEdit *edits = NULL;
    if (edits_in->len) {
        edits = (MepmlLspEdit *)malloc(edits_in->len * sizeof *edits);
        if (!edits) abort();
        memcpy(edits, edits_in->items, edits_in->len * sizeof *edits);
        sort_like_std(edits, edits_in->len, sizeof *edits, edit_latest_first, NULL);
    }
    for (size_t ei = 0; ei < edits_in->len; ei++) {
        const MepmlLspEdit *e = &edits[ei];
        const StrView first = str_view(&lines.items[(size_t)e->start_line]);
        const StrView last = str_view(&lines.items[(size_t)e->end_line]);
        const StrView prefix = sv_sub(first, 0, (size_t)e->start_col);
        const StrView suffix = sv_tail(last, (size_t)e->end_col);
        StrList repl = STRLIST_INIT;
        const StrView text = str_view(&e->new_text);
        size_t pos = 0;
        while (true) {
            const size_t nl = sv_find_char(text, '\n', pos);
            strlist_push(&repl, sv_sub(text, pos, nl == SV_NPOS ? SV_NPOS : nl - pos));
            if (nl == SV_NPOS) break;
            pos = nl + 1;
        }
        str_insert(&repl.items[0], 0, prefix);
        str_append(&repl.items[repl.len - 1], suffix);
        StrList next = STRLIST_INIT;
        for (size_t i = 0; i < (size_t)e->start_line; i++) strlist_push(&next, str_view(&lines.items[i]));
        for (size_t i = 0; i < repl.len; i++) strlist_push(&next, str_view(&repl.items[i]));
        for (size_t i = (size_t)e->end_line + 1; i < lines.len; i++) strlist_push(&next, str_view(&lines.items[i]));
        strlist_free(&repl);
        strlist_free(&lines);
        lines = next;
    }
    free(edits);
    return track(lines);
}

// A cursor position: the column of `needle` on `line` (+ offset).
static int ColOf(const StrList *lines, int line, const char *needle, int offset) {
    const size_t k = sv_find(str_view(&lines->items[(size_t)line]), sv_from_cstr(needle), 0);
    CHECK(k != SV_NPOS);
    return (int)k + offset;
}

static const char *const kDocLines[] = {
    "//? Title: Test",                            // 0
    "//? Option: A=1",                            // 1
    "",                                           // 2
    "> Intro",                                    // 3
    "",                                           // 4
    "See \\cite(knuth84) and \\citep(knuth84).",  // 5
    "Jump to [the method|#the-method].",          // 6
    "",                                           // 7
    ">> The Method",                              // 8
    "",                                           // 9
    "```{python, file=\"a.png\"}",                // 10
    "print(1)",                                   // 11
    "```",                                        // 12
    "",                                           // 13
    "| a | bb |",                                 // 14
    "|---|---:|",                                 // 15
    "| 1 | 2 |",                                  // 16
    "",                                           // 17
    "\\citation(knuth84,",                        // 18
    "  author = {Donald E. Knuth},",              // 19
    "  title = {Literate Programming},",          // 20
    "  year = 1984",                              // 21
    ")",                                          // 22
};
static const StrList *kDoc;

static void TestDiagnostics(void) {
    const MepmlLspOpts nf = NoFiles();
    // The clean document is clean.
    MepmlLspDiags clean = Diagnostics(kDoc, &nf);
    for (size_t i = 0; i < clean.len; i++)
        fprintf(stderr, "unexpected: %d %s %s\n", clean.items[i].line, str_cstr(&clean.items[i].code),
                str_cstr(&clean.items[i].message));
    CHECK(clean.len == 0);
    mepml_lsp_diags_free(&clean);

    const StrList *bad = L("//? Option: A=1", "//? Option: A=2", "> One", ">>> Three",
                           "\\cite(nobody) \\color(rde, x) \\fn() [go|#nowhere]", "@printbibliography", "@imgae{x.png}",
                           "| a | b |", "| 1 |", "\\citation(lonely, author = A, year = 1)", "```python", "never closed");
    MepmlLspDiags ds = Diagnostics(bad, &nf);
    CHECK(Has(&ds, "duplicate-option", 1));
    CHECK(Has(&ds, "heading-skip", 3));
    CHECK(Has(&ds, "unknown-citation", 4));
    CHECK(Has(&ds, "unknown-color", 4));
    CHECK(Has(&ds, "empty-footnote", 4));
    CHECK(Has(&ds, "unknown-anchor", 4));
    CHECK(Has(&ds, "deprecated-directive", 5));
    CHECK(Has(&ds, "unknown-directive", 6));
    CHECK(Has(&ds, "table-columns", 8));
    CHECK(Has(&ds, "unused-citation", 9));
    CHECK(Has(&ds, "unclosed-code", 10));
    // Unclosed directives, in either spelling.
    MepmlLspDiags open = Diagnostics(L("\\image(a.png", "@import{b.mepml"), &nf);
    CHECK(Has(&open, "unterminated-directive", 0) && Has(&open, "unterminated-directive", 1));
    mepml_lsp_diags_free(&open);
    // Ranges are exact: the colour's name, the anchor, the citation's key.
    for (size_t i = 0; i < ds.len; i++) {
        const MepmlLspDiag *d = &ds.items[i];
        const StrView text =
            sv_sub(str_view(&bad->items[(size_t)d->line]), (size_t)d->col_start, (size_t)(d->col_end - d->col_start));
        const StrView code = str_view(&d->code);
        if (sv_eq_cstr(code, "unknown-color")) CHECK(sv_eq_cstr(text, "rde"));
        if (sv_eq_cstr(code, "unknown-anchor")) CHECK(sv_eq_cstr(text, "#nowhere"));
        if (sv_eq_cstr(code, "unused-citation")) CHECK(sv_eq_cstr(text, "lonely"));
        if (sv_eq_cstr(code, "unknown-citation")) CHECK(sv_eq_cstr(text, "\\cite(nobody)"));
    }
    // Sorted by position.
    for (size_t i = 1; i < ds.len; ++i)
        CHECK(ds.items[i - 1].line < ds.items[i].line ||
              (ds.items[i - 1].line == ds.items[i].line && ds.items[i - 1].col_start <= ds.items[i].col_start));
    mepml_lsp_diags_free(&ds);

    // The repo's reference document has no errors.
    StrList ref = STRLIST_INIT;
    read_lines(MEPML_REFERENCE_FILE, &ref);
    CHECK(ref.len != 0);
    MepmlLspDiags rd = Diagnostics(&ref, &nf);
    for (size_t i = 0; i < rd.len; i++) {
        const MepmlLspDiag *d = &rd.items[i];
        if (d->severity == MEPML_LSP_ERROR) fprintf(stderr, "test.mepml:%d %s\n", d->line + 1, str_cstr(&d->message));
        CHECK(d->severity != MEPML_LSP_ERROR);
    }
    mepml_lsp_diags_free(&rd);
    strlist_free(&ref);
}

// `dir`/`name` as a string (std::filesystem's operator/).
static Str in_dir(const Str *dir, const char *name) { return path_join(str_view(dir), sv_from_cstr(name)); }

static void write_in(const Str *dir, const char *name, const char *text) {
    Str p = in_dir(dir, name);
    fs_write_file(str_cstr(&p), sv_from_cstr(text));
    str_free(&p);
}

static void TestFiles(void) {
    Str tmp = STR_INIT;
    fs_temp_dir(&tmp);
    uint32_t r = 0;
    os_random_bytes(&r, sizeof r);
    char leaf[64];
    snprintf(leaf, sizeof leaf, "mep-mepml-lsp-%u", (unsigned)r);
    Str dir = path_join(str_view(&tmp), sv_from_cstr(leaf));
    str_free(&tmp);
    Str img_dir = in_dir(&dir, "img");
    fs_mkdir_p(str_cstr(&img_dir));
    str_free(&img_dir);
    write_in(&dir, "img/here.png", "x");
    write_in(&dir, "refs.mepml", "\\citation(imp, author = Ada, title = {Notes}, year = 1843)\n");
    Str doc_path = in_dir(&dir, "doc.mepml");
    MepmlLspOpts opts;
    opts.doc_path = str_view(&doc_path);
    opts.check_files = true;
    const StrList *doc = L("\\import(refs.mepml)", "\\image(img/here.png)",
                           "@image{img/gone.png}",  // the older spelling
                           "As \\cite(imp) says, see [the notes|notes.pdf].", "\\image(im", "\\video(img/gone.mp4)");
    // Style sheets the header names: a missing one, a faulty one, a good one.
    write_in(&dir, "good.mepss", "bold { color: red; }\n");
    write_in(&dir, "bad.mepss", "bold { colr: red; }\nitalic { color: nope }\n");
    {
        const StrList *styled = L("//? Style: good.mepss", "//? Style: gone.mepss", "//? Style: bad.mepss", "", "text");
        MepmlLspDiags sd = Diagnostics(styled, &opts);
        CHECK(!Has(&sd, "style-missing", 0) && !Has(&sd, "style-error", 0));
        CHECK(Has(&sd, "style-missing", 1));
        CHECK(Has(&sd, "style-error", 2));
        int errors = 0;
        for (size_t i = 0; i < sd.len; i++) {
            const MepmlLspDiag *d = &sd.items[i];
            if (sv_eq_cstr(str_view(&d->code), "style-error")) {
                ++errors;
                CHECK(d->col_start == 11 && starts(&d->message, "bad.mepss:"));
            }
        }
        CHECK(errors == 2);
        mepml_lsp_diags_free(&sd);
    }
    MepmlLspDiags ds = Diagnostics(doc, &opts);
    CHECK(!Has(&ds, "image-missing", 1));
    CHECK(Has(&ds, "image-missing", 2));
    CHECK(Has(&ds, "video-missing", 5) && !Has(&ds, "image-missing", 5));
    CHECK(!Has(&ds, "unknown-citation", -1));  // defined in the import
    CHECK(Has(&ds, "missing-file", 3));
    mepml_lsp_diags_free(&ds);
    // Definition of an imported citation: the other file.
    MepmlLspLoc loc = Definition(doc, 3, ColOf(doc, 3, "imp", 0), &opts);
    CHECK(loc.found && contains(&loc.path, "refs.mepml") && loc.line == 0);
    mepml_lsp_loc_free(&loc);
    // ...which cannot be renamed from here.
    Str err = STR_INIT;
    MepmlLspEdits re = Rename(doc, 3, ColOf(doc, 3, "imp", 0), "ada", &opts, &err);
    CHECK(re.len == 0);
    mepml_lsp_edits_free(&re);
    CHECK(contains(&err, "refs.mepml"));
    str_free(&err);
    // \import's path goes to the file.
    MepmlLspLoc imp = Definition(doc, 0, 3, &opts);
    Str refs_path = in_dir(&dir, "refs.mepml");
    CHECK(imp.found && sv_eq(str_view(&imp.path), str_view(&refs_path)));
    str_free(&refs_path);
    mepml_lsp_loc_free(&imp);
    // Path completion: `\image(im` offers the directory, then its image.
    MepmlLspItems c1 = Completions(doc, 4, 9, &opts);
    const MepmlLspItem *img = Item(&c1, "img/");
    CHECK(img && sv_eq_cstr(str_view(&img->insert_text), "img/") && img->replace_start == 7);
    mepml_lsp_items_free(&c1);
    const StrList *doc2 = L("\\image(img/he");
    MepmlLspItems c2 = Completions(doc2, 0, 13, &opts);
    const MepmlLspItem *here = Item(&c2, "here.png");
    CHECK(here && sv_eq_cstr(str_view(&here->insert_text), "here.png") && here->replace_start == 11);
    mepml_lsp_items_free(&c2);
    // Header imports: `//? Import: file` completes, goes to the file, and
    // says in hover what it brings; its options are not "set twice".
    write_in(&dir, "opts.mepml", "//? Option: speed=3\n//? Option: name=\"x\"\n\nIntro text.\n");
    const StrList *head = L("//? Import: opts.mepml", "//? Option: speed=5", "//? Import: refs.mepml",
                            "\\import(refs.mepml)", "", "\\cite(imp)", "//? Import: op");
    MepmlLspDiags hd = Diagnostics(head, &opts);
    CHECK(!Has(&hd, "duplicate-option", -1));
    CHECK(!Has(&hd, "unknown-citation", -1));  // refs.mepml came in through the header
    CHECK(Has(&hd, "duplicate-import", 3));
    mepml_lsp_diags_free(&hd);
    MepmlLspLoc to = Definition(head, 0, 14, &opts);
    Str opts_path = in_dir(&dir, "opts.mepml");
    CHECK(to.found && sv_eq(str_view(&to.path), str_view(&opts_path)));
    str_free(&opts_path);
    mepml_lsp_loc_free(&to);
    MepmlLspHoverResult hv = Hover(head, 0, 5, &opts);
    CHECK(hv.found && contains(&hv.text, "speed = 3 (overridden here)") && contains(&hv.text, "1 block"));
    mepml_lsp_hover_free(&hv);
    MepmlLspItems c3 = Completions(head, 6, 14, &opts);
    const MepmlLspItem *op = Item(&c3, "opts.mepml");
    CHECK(op && sv_eq_cstr(str_view(&op->insert_text), "opts.mepml") && op->replace_start == 12);
    mepml_lsp_items_free(&c3);
    fs_remove_all(str_cstr(&dir));
    str_free(&doc_path);
    str_free(&dir);
}

// The completion item `label` for kDoc with `line` added and the cursor at
// its end, NULL when it is not offered. Points into *keep, which this
// replaces.
static const MepmlLspItem *at(MepmlLspItems *keep, const char *line, const char *label) {
    const MepmlLspOpts o = NoFiles();
    mepml_lsp_items_free(keep);
    StrList doc = copy_lines(kDoc);
    strlist_push_cstr(&doc, line);
    *keep = Completions(&doc, (int)doc.len - 1, (int)strlen(line), &o);
    strlist_free(&doc);
    return Item(keep, label);
}

static bool ins_is(const MepmlLspItem *it, const char *s) { return sv_eq_cstr(str_view(&it->insert_text), s); }

static void TestCompletion(void) {
    const MepmlLspOpts o = NoFiles();
    MepmlLspItems keep = {NULL, 0, 0};
    const MepmlLspItem *d = at(&keep, "\\im", "\\image");
    CHECK(d && ins_is(d, "image(") && d->replace_start == 1);
    const MepmlLspItem *vid = at(&keep, "\\vi", "\\video");
    CHECK(vid && ins_is(vid, "video(") && vid->replace_start == 1);
    CHECK(at(&keep, "\\to", "\\toc") && ins_is(at(&keep, "\\to", "\\toc"), "toc"));
    CHECK(!at(&keep, "text \\im", "\\image"));  // a directive starts its line
    // The older `@` spelling completes to the new one, `@` and all.
    const MepmlLspItem *old = at(&keep, "@im", "\\image");
    CHECK(old && ins_is(old, "\\image(") && old->replace_start == 0);
    const MepmlLspItem *c = at(&keep, "text \\ci", "\\citep");
    CHECK(c && ins_is(c, "citep("));
    const MepmlLspItem *k = at(&keep, "x \\cite(kn", "knuth84");
    CHECK(k && ins_is(k, "knuth84") && contains(&k->detail, "Knuth"));
    CHECK(at(&keep, "x \\cite{kn", "knuth84") != NULL);
    const MepmlLspItem *red = at(&keep, "x \\color(re", "red");
    CHECK(red && ins_is(red, "red, "));  // on to the text
    CHECK(!at(&keep, "x \\color(red, re", "red"));  // after the comma is text
    CHECK(!at(&keep, "x \\fs(12, (a \\color(red, re", "red"));
    CHECK(at(&keep, "x \\fn(note (a \\ci", "\\cite") != NULL);  // a command inside text
    CHECK(at(&keep, "x \\color{re", "red") != NULL);
    CHECK(!at(&keep, "x \\color{red}{re", "red"));  // the second group is text
    const MepmlLspItem *a = at(&keep, "see [it|#the-me", "#the-method");
    CHECK(a && ins_is(a, "method"));  // only the word being typed is replaced
    CHECK(at(&keep, "```pyt", "python") != NULL);
    CHECK(at(&keep, "```exec-", "exec-gui") != NULL);
    const MepmlLspItem *opt = at(&keep, "```{r, fi", "file");
    CHECK(opt && ins_is(opt, "file="));
    CHECK(at(&keep, "```{r, cmd", "cmdline") != NULL);  // a babel header argument
    const MepmlLspItem *m = at(&keep, "//? Ti", "Title");
    CHECK(m && ins_is(m, "Title: "));
    // The value of `//? Export:` and `//? Type:`.
    const MepmlLspItem *ex = at(&keep, "//? Export: bea", "beamer");
    CHECK(ex && ins_is(ex, "beamer") && ex->replace_start == 12);
    CHECK(at(&keep, "//? Type: pre", "presentation") != NULL);
    CHECK(!at(&keep, "//? Title: bea", "beamer"));
    CHECK(at(&keep, "// WAR", "WARNING") != NULL);
    CHECK(!at(&keep, "// the", "THE"));
    mepml_lsp_items_free(&keep);
    // Nothing inside a code block's body.
    MepmlLspItems body = Completions(kDoc, 11, 3, &o);
    CHECK(body.len == 0);
    mepml_lsp_items_free(&body);
}

// Whether the hover at (line, col) holds `needle`.
static bool hover_has(const StrList *lines, int line, int col, const MepmlLspOpts *o, const char *needle) {
    MepmlLspHoverResult h = Hover(lines, line, col, o);
    const bool found = contains(&h.text, needle);
    mepml_lsp_hover_free(&h);
    return found;
}

static void TestHoverAndDefinition(void) {
    const MepmlLspOpts o = NoFiles();
    MepmlLspHoverResult h = Hover(kDoc, 5, ColOf(kDoc, 5, "knuth84", 0), &o);
    CHECK(h.found && contains(&h.text, "Literate Programming") && contains(&h.text, "Knuth (1984)"));
    mepml_lsp_hover_free(&h);
    h = Hover(kDoc, 6, ColOf(kDoc, 6, "#the", 0), &o);
    CHECK(h.found && contains(&h.text, "The Method"));
    mepml_lsp_hover_free(&h);
    h = Hover(kDoc, 8, 4, &o);
    CHECK(h.found && contains(&h.text, "#the-method") && contains(&h.text, "Links to it: 1"));
    mepml_lsp_hover_free(&h);
    h = Hover(kDoc, 10, 4, &o);
    CHECK(h.found && contains(&h.text, "python") && contains(&h.text, "file"));
    mepml_lsp_hover_free(&h);
    h = Hover(kDoc, 11, 2, &o);
    CHECK(!h.found);  // code is its language's business
    mepml_lsp_hover_free(&h);
    h = Hover(kDoc, 18, 3, &o);
    CHECK(h.found && contains(&h.text, "Cited 2 times"));
    mepml_lsp_hover_free(&h);
    const StrList *colours = L("a \\color(red, b) \\fn(a note)");
    CHECK(hover_has(colours, 0, 5, &o, "#e06c75"));
    CHECK(hover_has(colours, 0, 20, &o, "a note"));
    // results=exec: a program of any language, run in a terminal.
    const StrList *exec_block = L("```{c, results=exec}", "int main(void) { return 0; }", "```");
    h = Hover(exec_block, 0, 2, &o);
    CHECK(h.found && contains(&h.text, "in a terminal") && contains(&h.text, "C-c C-k"));
    mepml_lsp_hover_free(&h);
    CHECK(!hover_has(kDoc, 10, 4, &o, "in a terminal"));
    // exec-gui: a program's window in the results.
    const StrList *gui_block = L("```{exec-gui, rows=12}", "xclock", "```");
    h = Hover(gui_block, 0, 2, &o);
    CHECK(h.found && contains(&h.text, "shows its window") && contains(&h.text, "Ctrl-\\"));
    mepml_lsp_hover_free(&h);
    const StrList *gui_results = L("```{python, results=exec-gui}", "import tkinter", "```");
    CHECK(hover_has(gui_results, 0, 2, &o, "shows its window"));

    MepmlLspLoc loc = Definition(kDoc, 5, ColOf(kDoc, 5, "knuth84", 0), &o);
    CHECK(loc.found && loc.path.len == 0 && loc.line == 18 && loc.col_start == 10 && loc.col_end == 17);
    mepml_lsp_loc_free(&loc);
    loc = Definition(kDoc, 6, ColOf(kDoc, 6, "#the", 0), &o);
    CHECK(loc.found && loc.line == 8 && loc.col_start == 3);
    mepml_lsp_loc_free(&loc);
}

// Whether `lines` has no diagnostics.
static bool no_diagnostics(const StrList *lines, const MepmlLspOpts *o) {
    MepmlLspDiags ds = Diagnostics(lines, o);
    const bool none = ds.len == 0;
    mepml_lsp_diags_free(&ds);
    return none;
}

static bool has_diagnostic(const StrList *lines, const MepmlLspOpts *o, const char *code) {
    MepmlLspDiags ds = Diagnostics(lines, o);
    const bool has = Has(&ds, code, -1);
    mepml_lsp_diags_free(&ds);
    return has;
}

// The edits of a rename applied to `lines`.
static StrList *apply_rename(const StrList *lines, int line, int col, const char *new_name, const MepmlLspOpts *o,
                             Str *err) {
    MepmlLspEdits e = Rename(lines, line, col, new_name, o, err);
    StrList *out = Apply(lines, &e);
    mepml_lsp_edits_free(&e);
    return out;
}

static void TestReferencesAndRename(void) {
    const MepmlLspOpts o = NoFiles();
    MepmlLspRefSet refs = References(kDoc, 5, ColOf(kDoc, 5, "knuth84", 0), &o);
    CHECK(refs.found && refs.refs.len == 3);
    CHECK(refs.refs.items[refs.refs.len - 1].is_definition && refs.refs.items[refs.refs.len - 1].line == 18);
    mepml_lsp_ref_set_free(&refs);
    Str err = STR_INIT;
    StrList *renamed = apply_rename(kDoc, 18, 12, "knuth1984", &o, &err);
    CHECK(line_is(renamed, 5, "See \\cite(knuth1984) and \\citep(knuth1984)."));
    CHECK(line_is(renamed, 18, "\\citation(knuth1984,"));
    CHECK(no_diagnostics(renamed, &o));
    MepmlLspEdits refused = Rename(kDoc, 18, 12, "two words", &o, &err);
    CHECK(refused.len == 0 && err.len != 0);
    mepml_lsp_edits_free(&refused);

    // A heading: its title and every link to its anchor.
    refs = References(kDoc, 8, 5, &o);
    CHECK(refs.found && refs.is_heading && refs.refs.len == 2);
    mepml_lsp_ref_set_free(&refs);
    renamed = apply_rename(kDoc, 6, ColOf(kDoc, 6, "#the", 0), "Our Approach", &o, &err);
    CHECK(line_is(renamed, 8, ">> Our Approach"));
    CHECK(line_is(renamed, 6, "Jump to [the method|#our-approach]."));
    CHECK(no_diagnostics(renamed, &o));
    refs = References(kDoc, 13, 0, &o);
    CHECK(!refs.found);
    mepml_lsp_ref_set_free(&refs);
    str_free(&err);
}

static bool has_fold(const MepmlLspFoldList *folds, int a, int b) {
    for (size_t i = 0; i < folds->len; i++)
        if (folds->items[i].start_line == a && folds->items[i].end_line == b) return true;
    return false;
}

static void TestStructure(void) {
    MepmlLspSyms syms = Symbols(kDoc);
    // Intro, The Method (under Intro), its code block and table, the citation.
    CHECK(syms.len == 5);
    CHECK(sv_eq_cstr(str_view(&syms.items[0].name), "Intro") && syms.items[0].parent == -1 &&
          syms.items[0].line_end == 22);
    CHECK(sv_eq_cstr(str_view(&syms.items[1].name), "The Method") && syms.items[1].parent == 0);
    CHECK(syms.items[2].kind == MEPML_LSP_SYM_FUNCTION && syms.items[2].parent == 1 && syms.items[2].sel_line == 10);
    CHECK(syms.items[3].kind == MEPML_LSP_SYM_ARRAY && syms.items[3].parent == 1);
    CHECK(syms.items[4].kind == MEPML_LSP_SYM_KEY && sv_eq_cstr(str_view(&syms.items[4].name), "knuth84"));
    mepml_lsp_syms_free(&syms);

    MepmlLspFoldList folds = Folds(kDoc);
    CHECK(has_fold(&folds, 0, 1));    // the document header
    CHECK(has_fold(&folds, 3, 22));   // Intro's section
    CHECK(has_fold(&folds, 10, 12));  // the code block
    CHECK(has_fold(&folds, 14, 16));  // the table
    CHECK(has_fold(&folds, 18, 22));  // the citation
    free(folds.items);
    // A block with results: the code and the results fold separately.
    const StrList *with_results =
        L("```python", "print(1)", "print(2)", "```", "// result_begin:", "// 1", "// 2", "// result_end");
    MepmlLspFoldList rf = Folds(with_results);
    CHECK(has_fold(&rf, 0, 3));  // the code, fences included
    CHECK(has_fold(&rf, 4, 7));  // the results
    CHECK(!has_fold(&rf, 0, 7));
    free(rf.items);
}

// Whether formatting `lines` changes nothing; the number of edits otherwise.
static size_t format_edits(const StrList *lines) {
    MepmlLspEdits e = Format(lines);
    const size_t n = e.len;
    mepml_lsp_edits_free(&e);
    return n;
}

// Misspellings: the first fix offered for `line` applied, and that line of the result.
static const Str *first_fix(const StrList *d, int line, const MepmlLspOpts *o) {
    MepmlLspActions a = CodeActions(d, line, o);
    CHECK(a.len != 0);
    const StrList *out = Apply(d, &a.items[0].edits);
    mepml_lsp_actions_free(&a);
    return &out->items[(size_t)line];
}

static bool str_eq(const Str *s, const char *c) { return sv_eq_cstr(str_view(s), c); }

static void TestActionsAndFormat(void) {
    const MepmlLspOpts o = NoFiles();
    // Formatting lines a table up, honouring its alignment, and is idempotent.
    const StrList *table = L("| name | n |", "|:--|--:|", "| alpha | 1 |", "| b | 22 |");
    MepmlLspEdits fmt = Format(table);
    CHECK(fmt.len == 1);
    const StrList *formatted = Apply(table, &fmt);
    mepml_lsp_edits_free(&fmt);
    CHECK(line_is(formatted, 0, "| name  |   n |"));
    CHECK(line_is(formatted, 1, "| :---- | --: |"));
    CHECK(line_is(formatted, 2, "| alpha |   1 |"));
    CHECK(line_is(formatted, 3, "| b     |  22 |"));
    CHECK(format_edits(formatted) == 0);
    CHECK(format_edits(kDoc) == 1);  // kDoc's own table is unaligned

    // An unknown citation: add an entry (which then resolves), or pick the near one.
    StrList *doc = track(copy_lines(kDoc));
    str_set(&doc->items[5], SV_LIT("See \\cite(knuth48)."));
    MepmlLspActions acts = CodeActions(doc, 5, &o);
    const MepmlLspAction *add = NULL, *change = NULL;
    for (size_t i = 0; i < acts.len; i++) {
        const MepmlLspAction *a = &acts.items[i];
        if (contains(&a->title, "Add a \\citation(knuth48)")) add = a;
        if (str_eq(&a->title, "Change to \\cite(knuth84)")) change = a;
    }
    CHECK(add && change);
    CHECK(!has_diagnostic(Apply(doc, &add->edits), &o, "unknown-citation"));
    CHECK(line_is(Apply(doc, &change->edits), 5, "See \\cite(knuth84)."));
    mepml_lsp_actions_free(&acts);

    // Misspellings: directive, anchor, colour.
    CHECK(str_eq(first_fix(L("@imgae{x.png}"), 0, &o), "@image{x.png}"));
    CHECK(str_eq(first_fix(L("@printbibliography"), 0, &o), "\\bibliography"));
    CHECK(str_eq(first_fix(L("> The Method", "[m|#the-methd]"), 1, &o), "[m|#the-method]"));
    CHECK(str_eq(first_fix(L("\\color(gren, x)"), 0, &o), "\\color(green, x)"));
    CHECK(str_eq(first_fix(L("\\color{gren}{x}"), 0, &o), "\\color{green}{x}"));
    // The old @abstract{...}: rewritten, its closing brace too.
    const StrList *old_abstract = L("@abstract{", "Some {braced} text.", "} // end", "", "After.");
    MepmlLspActions fixes = CodeActions(old_abstract, 0, &o);
    CHECK(fixes.len != 0 && str_eq(&fixes.items[0].fixes, "deprecated-directive"));
    const StrList *new_abstract = Apply(old_abstract, &fixes.items[0].edits);
    mepml_lsp_actions_free(&fixes);
    CHECK(line_is(new_abstract, 0, "\\abstract(") && line_is(new_abstract, 1, "Some {braced} text.") &&
          line_is(new_abstract, 2, ") // end"));
    CHECK(no_diagnostics(new_abstract, &o));
    // A slide never closed: its `)` goes under its last line of content.
    const StrList *open_slide = L("\\slide(", "> Title", "- a point", "", "\\slide{", "Next", "}");
    CHECK(has_diagnostic(open_slide, &o, "unclosed-slide"));
    MepmlLspActions close = CodeActions(open_slide, 0, &o);
    CHECK(close.len != 0 && str_eq(&close.items[0].fixes, "unclosed-slide"));
    const StrList *closed = Apply(open_slide, &close.items[0].edits);
    mepml_lsp_actions_free(&close);
    CHECK(closed->len == 8 && line_is(closed, 2, "- a point") && line_is(closed, 3, ")") && closed->items[4].len == 0);
    CHECK(no_diagnostics(closed, &o));
    // Slides: a symbol each (titled by their first heading), a fold, a hover.
    bool slide_symbol = false;
    MepmlLspSyms syms = Symbols(closed);
    for (size_t i = 0; i < syms.len; i++) {
        const MepmlLspSym *sy = &syms.items[i];
        if (str_eq(&sy->name, "Slide 1: Title") && sy->line_start == 0 && sy->line_end == 3) slide_symbol = true;
    }
    mepml_lsp_syms_free(&syms);
    CHECK(slide_symbol);
    bool slide_fold = false;
    MepmlLspFoldList folds = Folds(closed);
    for (size_t i = 0; i < folds.len; i++)
        slide_fold = slide_fold || (folds.items[i].start_line == 0 && folds.items[i].end_line == 3);
    free(folds.items);
    CHECK(slide_fold);
    MepmlLspHoverResult slide_hover = Hover(closed, 3, 0, &o);
    CHECK(slide_hover.found && starts(&slide_hover.text, "Slide 1: Title"));
    mepml_lsp_hover_free(&slide_hover);

    // A ragged table: pad it.
    const StrList *ragged = L("| a | b |", "| 1 |");
    MepmlLspActions pad = CodeActions(ragged, 1, &o);
    const StrList *padded = Apply(ragged, &pad.items[0].edits);
    mepml_lsp_actions_free(&pad);
    CHECK(line_is(padded, 1, "| 1   |     |"));
    CHECK(!has_diagnostic(padded, &o, "table-columns"));
}

// Every entry point at every position of damaged copies of the reference
// document: nothing may crash or read out of bounds.
static void TestFuzz(void) {
    StrList ref = STRLIST_INIT;
    read_lines(MEPML_REFERENCE_FILE, &ref);
    Mt19937 rng;
    mt19937_seed(&rng, 42);
    const MepmlLspOpts o = NoFiles();
    const char noise[] = "{}[]|#@\\`$*_~^<>-=+!,:/ \t";
    const size_t noise_len = sizeof noise - 1;
    for (int round = 0; round < 12; ++round) {
        StrList doc = copy_lines(&ref);
        for (int k = 0; k < 6; ++k) {
            Str *line = &doc.items[mt19937_next(&rng) % doc.len];
            const size_t at_ = line->len == 0 ? 0 : mt19937_next(&rng) % (line->len + 1);
            if (mt19937_next(&rng) % 2 && line->len != 0 && at_ < line->len) {
                str_erase(line, at_, 1 + mt19937_next(&rng) % 3);
            } else {
                const char c = noise[mt19937_next(&rng) % noise_len];
                str_insert(line, at_, sv_make(&c, 1));
            }
        }
        MepmlLspDiags dg = Diagnostics(&doc, &o);
        mepml_lsp_diags_free(&dg);
        MepmlLspSyms sy = Symbols(&doc);
        mepml_lsp_syms_free(&sy);
        MepmlLspFoldList fl = Folds(&doc);
        free(fl.items);
        MepmlLspEdits fe = Format(&doc);
        const StrList *formatted = Apply(&doc, &fe);
        mepml_lsp_edits_free(&fe);
        CHECK(format_edits(formatted) == 0);
        for (int line = 0; line < (int)doc.len; line += 1 + (int)(mt19937_next(&rng) % 3)) {
            const int len = (int)doc.items[(size_t)line].len;
            for (int col = 0; col <= len; col += 1 + (int)(mt19937_next(&rng) % 4)) {
                MepmlLspItems ci = Completions(&doc, line, col, &o);
                mepml_lsp_items_free(&ci);
                MepmlLspHoverResult h = Hover(&doc, line, col, &o);
                mepml_lsp_hover_free(&h);
                MepmlLspLoc lc = Definition(&doc, line, col, &o);
                mepml_lsp_loc_free(&lc);
                MepmlLspRefSet rs = References(&doc, line, col, &o);
                mepml_lsp_ref_set_free(&rs);
                Str err = STR_INIT;
                apply_rename(&doc, line, col, "renamed", &o, &err);
                str_free(&err);
            }
            MepmlLspActions acts = CodeActions(&doc, line, &o);
            for (size_t i = 0; i < acts.len; i++) Apply(&doc, &acts.items[i].edits);
            mepml_lsp_actions_free(&acts);
        }
        strlist_free(&doc);
        // (The copies Apply made this round are not needed again.)
        free_tracked();
    }
    strlist_free(&ref);
}

// User commands: completion of the ones defined, export names in \when( and
// \raw(, hover on a call, and the checks on calls.
static void TestCommands(void) {
    const MepmlLspOpts o = NoFiles();
    const StrList *doc = L("\\define(glossary(term, body), *#term.* #body)", "", "\\glossary(Word, meaning)", "",
                           "See \\glos", "\\when(ht", "\\raw(tex|p", "\\nosuch(x) and \\glossary(only)");
    MepmlLspItems items = Completions(doc, 4, 10, &o);
    const MepmlLspItem *c = Item(&items, "\\glossary");
    CHECK(c && ins_is(c, "glossary(") && str_eq(&c->detail, "\\glossary(term, body)"));
    mepml_lsp_items_free(&items);
    items = Completions(doc, 5, 9, &o);
    CHECK(Item(&items, "html") != NULL);
    mepml_lsp_items_free(&items);
    items = Completions(doc, 6, 11, &o);
    CHECK(Item(&items, "pdf") != NULL);  // after the `|`
    mepml_lsp_items_free(&items);
    MepmlLspHoverResult h = Hover(doc, 2, 3, &o);
    CHECK(h.found && starts(&h.text, "\\glossary(term, body)") && contains(&h.text, "*#term.* #body"));
    mepml_lsp_hover_free(&h);
    int unknown = 0, missing = 0;
    MepmlLspDiags ds = Diagnostics(doc, &o);
    for (size_t i = 0; i < ds.len; i++) {
        unknown += starts(&ds.items[i].message, "unknown command \\nosuch");
        missing += starts(&ds.items[i].message, "missing argument: \\glossary");
    }
    mepml_lsp_diags_free(&ds);
    CHECK(unknown == 1 && missing == 1);
}

// Whether the sheet completions at (line, col) offer `label`.
static bool has(const StrList *l, int line, int col, const char *label) {
    MepmlLspItems items = MepssCompletions(l, line, col);
    const bool found = Item(&items, label) != NULL;
    mepml_lsp_items_free(&items);
    return found;
}

static size_t label_count(const StrList *l, int line, int col) {
    MepmlLspItems items = MepssCompletions(l, line, col);
    const size_t n = items.len;
    mepml_lsp_items_free(&items);
    return n;
}

static bool mepss_hover_has(const StrList *l, int line, int col, const char *needle) {
    MepmlLspHoverResult h = MepssHover(l, line, col);
    const bool found = contains(&h.text, needle);
    mepml_lsp_hover_free(&h);
    return found;
}

// A style sheet (.mepss): what is wrong in it, and what can be typed where.
static void TestStyleSheets(void) {
    const StrList *sheet = L("heading[level=1] { color: theme(Blue, #123); font-wieght: bold; }",  // 0
                             "bold::marker, headin { color: red }",                                // 1
                             "box::lable { content: \"x\" }",                                      // 2
                             "@media present {",                                                   // 3
                             "  slide { background: nope; }",                                      // 4
                             "}");
    MepmlLspDiags ds = MepssDiagnostics(sheet);
    CHECK(Has(&ds, "style-error", 0));      // font-wieght
    CHECK(Has(&ds, "unknown-element", 1));  // headin
    CHECK(Has(&ds, "unknown-part", 2));     // ::lable
    CHECK(Has(&ds, "style-error", 4));      // nope
    for (size_t i = 0; i < ds.len; i++) {
        const MepmlLspDiag *d = &ds.items[i];
        if (str_eq(&d->code, "unknown-element")) CHECK(contains(&d->message, "heading") && d->col_start == 14);
    }
    mepml_lsp_diags_free(&ds);
    MepmlLspDiags fine = MepssDiagnostics(L("bold { color: red; }", "", "/* fine */"));
    CHECK(fine.len == 0);
    mepml_lsp_diags_free(&fine);

    // Elements in a selector; parts after `::`; attributes and their values.
    CHECK(has(L("hea"), 0, 3, "heading") && !has(L("hea"), 0, 3, "bold"));
    CHECK(has(L("box::"), 0, 5, "label") && has(L("box::la"), 0, 7, "label") && !has(L("box::la"), 0, 7, "end"));
    CHECK(has(L("heading["), 0, 8, "level") && has(L("heading[level="), 0, 14, "3"));
    CHECK(has(L("box[kind="), 0, 9, "definition") && has(L("callout[kind=w"), 0, 14, "warning"));
    CHECK(has(L("code:"), 0, 5, "active"));
    // Properties inside a rule, values after the colon.
    CHECK(has(L("bold { "), 0, 7, "font-weight") && has(L("bold { col"), 0, 10, "color"));
    CHECK(has(L("bold { font-weight: "), 0, 20, "bold") && !has(L("bold { font-weight: "), 0, 20, "italic"));
    CHECK(has(L("bold { color: "), 0, 14, "theme(") && has(L("bold { color: re"), 0, 16, "red"));
    CHECK(has(L("bold { color: theme("), 0, 20, "Blue") && !has(L("bold { color: theme("), 0, 20, "red"));
    CHECK(has(L("bold {", "  color: red;", "  text-"), 2, 7, "text-decoration"));
    // The client replaces the letters at the cursor: after `font-`, only what follows it is inserted.
    MepmlLspItems fw = MepssCompletions(L("bold { font-w"), 0, 13);
    for (size_t i = 0; i < fw.len; i++) {
        const MepmlLspItem *it = &fw.items[i];
        if (str_eq(&it->label, "font-weight"))
            CHECK(ins_is(it, "weight: ") && it->replace_start == 12 && it->replace_end == 13);
    }
    mepml_lsp_items_free(&fw);
    // Media tags after @media, rules inside it.
    CHECK(has(L("@me"), 0, 3, "media") && has(L("@media pr"), 0, 9, "present") &&
          has(L("@media html, "), 0, 13, "print"));
    CHECK(has(L("@media present {", "  sli"), 1, 5, "slide"));
    CHECK(has(L("@media present {", "  slide { back"), 1, 14, "background"));
    // Nothing in a comment or a string.
    CHECK(label_count(L("/* hea"), 0, 6) == 0 && label_count(L("a { content: \"hea"), 0, 17) == 0);

    CHECK(mepss_hover_has(L("bold { font-weight: bold }"), 0, 9, "normal or bold"));
    CHECK(mepss_hover_has(L("box::label { }"), 0, 6, "Generated text"));
    CHECK(mepss_hover_has(L("a { color: theme(Blue) }"), 0, 12, "theme(Group"));
    CHECK(mepss_hover_has(L("heading { }"), 0, 3, "level"));
    MepmlLspHoverResult none = MepssHover(L("a { color: red }"), 0, 12);
    CHECK(!none.found);
    mepml_lsp_hover_free(&none);
}

int main(void) {
    kDoc = lines_of(kDocLines, sizeof kDocLines / sizeof kDocLines[0]);
    TestStyleSheets();
    TestDiagnostics();
    TestCommands();
    TestFiles();
    TestCompletion();
    TestHoverAndDefinition();
    TestReferencesAndRename();
    TestStructure();
    TestActionsAndFormat();
    // TestFuzz frees what the tests above kept; kDoc is no longer needed.
    TestFuzz();
    free_tracked();
    printf("mepml_lsp_test: all checks passed\n");
    return 0;
}
