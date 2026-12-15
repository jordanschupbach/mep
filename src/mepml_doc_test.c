// Windowless test for mepml_doc.c: the block/inline parser, the editor
// highlight spans, HTML export, and code-result splicing -- plus a parse of
// the repo's own test.mepml reference file, which is meant to exercise
// every construct the language has.
// CHECK(), never assert(): the Release build strips assert() entirely.
#include "mepml_doc.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/str.h"

#ifndef MEPML_REFERENCE_FILE
#define MEPML_REFERENCE_FILE "test.mepml"  // (CMake names it by its absolute path)
#endif

static void Check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

// ---------------------------------------------------------------------------
// Everything a helper makes is kept alive for the whole run (and freed at
// its end), so pointers into a parse -- FindKind(P(...)) -- never dangle.

typedef void (*FreeFn)(void *);
typedef struct Kept {
    void *p;
    FreeFn fn;
} Kept;
static ARRAY(Kept) g_kept;

static void *keep(void *p, FreeFn fn) {
    Kept k;
    k.p = p;
    k.fn = fn;
    array_push(&g_kept, k);
    return p;
}
static void free_kept(void) {
    for (size_t i = g_kept.len; i-- > 0;) {
        if (g_kept.items[i].fn) g_kept.items[i].fn(g_kept.items[i].p);
        free(g_kept.items[i].p);
    }
    array_free(&g_kept);
}
static void *xcalloc(size_t n) {
    void *p = calloc(1, n);
    if (!p) abort();
    return p;
}

static void str_free_v(void *p) { str_free((Str *)p); }
static void strlist_free_v(void *p) { strlist_free((StrList *)p); }
static void doc_free_v(void *p) { mepml_document_free((MepmlDocument *)p); }
static void inlines_free_v(void *p) { mepml_inlines_free((MepmlInlines *)p); }
static void spans_free_v(void *p) { mepml_spans_free((MepmlSpans *)p); }
static void value_free_v(void *p) { mepml_value_free((MepmlValue *)p); }
static void pages_free_v(void *p) { mepml_presentation_pages_free((MepmlPresentationPages *)p); }
static void include_spec_free_v(void *p) { mepml_include_spec_free((MepmlIncludeSpec *)p); }

// A Str handed to the pool (left empty); its text.
static const char *kstr(Str *s) {
    Str *k = keep(xcalloc(sizeof *k), str_free_v);
    *k = *s;
    str_init(s);
    return str_cstr(k);
}
static StrList *new_list(void) { return keep(xcalloc(sizeof(StrList)), strlist_free_v); }

// Lines written in place: LN("a", "b") is the array and its count.
#define ARR(...) ((const char *const[]){__VA_ARGS__})
#define CNT(...) (sizeof(ARR(__VA_ARGS__)) / sizeof(const char *))
#define LN(...) ARR(__VA_ARGS__), CNT(__VA_ARGS__)
// The same as views and their count, for the C API.
#define VW(...) views_c(ARR(__VA_ARGS__), CNT(__VA_ARGS__)), CNT(__VA_ARGS__)

static const StrView *views_c(const char *const *l, size_t n) {
    StrView *v = keep(xcalloc((n ? n : 1) * sizeof *v), NULL);
    for (size_t i = 0; i < n; ++i) v[i] = sv_from_cstr(l[i]);
    return v;
}
static const StrView *views_l(const StrList *l) {
    StrView *v = keep(xcalloc((l->len ? l->len : 1) * sizeof *v), NULL);
    for (size_t i = 0; i < l->len; ++i) v[i] = str_view(&l->items[i]);
    return v;
}
static StrList *list_c(const char *const *l, size_t n) {
    StrList *out = new_list();
    for (size_t i = 0; i < n; ++i) strlist_push_cstr(out, l[i]);
    return out;
}
static StrList *list_copy(const StrList *l) {
    StrList *out = new_list();
    for (size_t i = 0; i < l->len; ++i) strlist_push(out, str_view(&l->items[i]));
    return out;
}
// Rows [first, last) of `l` become `ins`.
static void lines_splice(StrList *l, size_t first, size_t last, const StrList *ins) {
    for (size_t i = first; i < last; ++i) str_free(&l->items[i]);
    array_remove_n(l, first, last - first);
    for (size_t i = 0; i < ins->len; ++i) {
        Str s = str_from(str_view(&ins->items[i]));
        array_insert(l, first + i, s);
    }
}
static bool lines_eq(const StrList *a, const char *const *l, size_t n) {
    if (a->len != n) return false;
    for (size_t i = 0; i < n; ++i)
        if (strcmp(str_cstr(&a->items[i]), l[i]) != 0) return false;
    return true;
}
static bool lists_eq(const StrList *a, const StrList *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; ++i)
        if (!sv_eq(str_view(&a->items[i]), str_view(&b->items[i]))) return false;
    return true;
}
static bool ints_eq(const MepmlInts *a, const int *w, size_t n) {
    if (a->len != n) return false;
    for (size_t i = 0; i < n; ++i)
        if (a->items[i] != w[i]) return false;
    return true;
}
#define INTS(...) ((const int[]){__VA_ARGS__}), (sizeof((const int[]){__VA_ARGS__}) / sizeof(int))

static const char *S(const Str *s) { return str_cstr(s); }
static bool streq(const char *a, const char *b) { return strcmp(a, b) == 0; }
static bool has(const char *h, const char *n) { return strstr(h, n) != NULL; }
static bool starts(const char *h, const char *n) { return strncmp(h, n, strlen(n)) == 0; }
static size_t findpos(const char *h, const char *n) {
    const char *p = strstr(h, n);
    return p ? (size_t)(p - h) : SIZE_MAX;
}
static size_t rfindpos(const char *h, const char *n) {
    size_t at = SIZE_MAX;
    for (const char *p = strstr(h, n); p; p = strstr(p + 1, n)) at = (size_t)(p - h);
    return at;
}
static size_t count_occ(const char *h, const char *n) {
    size_t c = 0;
    for (const char *p = strstr(h, n); p; p = strstr(p + 1, n)) ++c;
    return c;
}
static StrView V(const char *s) { return sv_from_cstr(s); }

// --- Parsing ---------------------------------------------------------------

static const MepmlDocument *parse_sv(const StrView *v, size_t n, bool preserve) {
    MepmlDocument *d = keep(xcalloc(sizeof *d), doc_free_v);
    mepml_document_init(d);
    mepml_parse(v, n, preserve, d);
    return d;
}
static const MepmlDocument *parse(const char *const *l, size_t n) { return parse_sv(views_c(l, n), n, false); }
static const MepmlDocument *parse_l(const StrList *l) { return parse_sv(views_l(l), l->len, false); }
static const MepmlDocument *parse_imports(const char *file, const StrView *v, size_t n, const MepmlReader *r) {
    MepmlDocument *d = keep(xcalloc(sizeof *d), doc_free_v);
    mepml_document_init(d);
    mepml_parse_with_imports(V(file), v, n, r, d);
    return d;
}

// Files a reader serves: path -> lines.
typedef struct FileEntry {
    const char *path;
    StrList lines;
} FileEntry;
typedef struct Files {
    FileEntry *items;
    size_t len;
    size_t cap;
} Files;
static void files_add(Files *f, const char *path, const char *const *l, size_t n) {
    FileEntry *e = array_push_zeroed(f, 1);
    e->path = path;
    for (size_t i = 0; i < n; ++i) strlist_push_cstr(&e->lines, l[i]);
}
static StrList *files_get(Files *f, const char *path) {
    for (size_t i = 0; i < f->len; ++i)
        if (streq(f->items[i].path, path)) return &f->items[i].lines;
    abort();
}
static void files_free(Files *f) {
    for (size_t i = 0; i < f->len; ++i) strlist_free(&f->items[i].lines);
    array_free(f);
}
static bool files_read(void *ctx, StrView path, StrList *lines) {
    const Files *f = ctx;
    for (size_t i = 0; i < f->len; ++i)
        if (sv_eq_cstr(path, f->items[i].path)) {
            for (size_t k = 0; k < f->items[i].lines.len; ++k) strlist_push(lines, str_view(&f->items[i].lines.items[k]));
            return true;
        }
    return false;
}
static MepmlReader files_reader(Files *f) {
    MepmlReader r;
    r.fn = files_read;
    r.ctx = f;
    return r;
}
static bool no_file_read(void *ctx, StrView path, StrList *lines) {
    (void)ctx;
    (void)path;
    (void)lines;
    return false;
}
static const MepmlReader kNoFile = {no_file_read, NULL};

// A file's lines as std::getline reads them.
static bool ReadFile(const char *path, StrList *out) {
    Str text = STR_INIT;
    if (!fs_read_file(path, &text)) {
        str_free(&text);
        return false;
    }
    StrView rest = str_view(&text);
    while (rest.len) {
        size_t nl = sv_find_char(rest, '\n', 0);
        if (nl == SV_NPOS) {
            strlist_push(out, rest);
            break;
        }
        strlist_push(out, sv_sub(rest, 0, nl));
        rest = sv_tail(rest, nl + 1);
    }
    str_free(&text);
    return true;
}
static bool disk_read(void *ctx, StrView path, StrList *lines) {
    (void)ctx;
    Str p = str_from(path);
    const bool ok = ReadFile(str_cstr(&p), lines);
    str_free(&p);
    return ok;
}

// --- Inline lookups ---------------------------------------------------------

static const MepmlInline *FindKind(const MepmlInlines *ins, MepmlInlineKind k) {
    for (size_t i = 0; i < ins->len; ++i) {
        const MepmlInline *x = &ins->items[i];
        if (x->kind == k) return x;
        const MepmlInline *c = FindKind(&x->children, k);
        if (c) return c;
    }
    return NULL;
}

static const MepmlInlines *P(const char *s) {
    MepmlInlines *l = keep(xcalloc(sizeof *l), inlines_free_v);
    mepml_parse_inlines(V(s), NULL, l);
    return l;
}

static bool HasSpan(const MepmlSpans *spans, int line, int cb, int ce, uint32_t style, bool markup) {
    for (size_t i = 0; i < spans->len; ++i) {
        const MepmlSpan *s = &spans->items[i];
        if (s->line == line && s->col_start == cb && s->col_end == ce && (s->style & style) == style && s->markup == markup)
            return true;
    }
    return false;
}

// --- Thin wrappers that keep their results -----------------------------------

static const MepmlValue *value_parse(const char *raw) {
    MepmlValue *v = keep(xcalloc(sizeof *v), value_free_v);
    mepml_value_init(v);
    mepml_value_parse(V(raw), v);
    return v;
}
static const char *set_code_option(const char *line, const char *name, const char *value) {
    Str out = STR_INIT;
    mepml_set_code_option_on_line(V(line), V(name), V(value), &out);
    return kstr(&out);
}
static const MepmlOption *find_option(const MepmlDocument *d, const char *name) {
    return mepml_document_find_option(d, V(name));
}
static const MepmlBlock *block_at(const MepmlDocument *d, int line) {
    return &d->blocks.items[(size_t)mepml_document_block_at_line(d, line)];
}
static const StrList *format_results(const char *output, const char *format) {
    StrList *l = new_list();
    mepml_format_results(V(output), V(format), l);
    return l;
}
static size_t table_cells(const char *line) {
    MepmlIntPairs l = {NULL, 0, 0};
    mepml_table_cells(V(line), &l);
    const size_t n = l.len;
    free(l.items);
    return n;
}
static const char *link_target(const char *arg) {
    Str out = STR_INIT;
    mepml_link_target(V(arg), &out);
    return kstr(&out);
}
static const char *result_format_for(const MepmlBlock *b) {
    Str out = STR_INIT;
    mepml_result_format_for(b, &out);
    return kstr(&out);
}
static const char *result_format_for_output(const MepmlBlock *b, const char *output) {
    Str out = STR_INIT;
    mepml_result_format_for_output(b, V(output), &out);
    return kstr(&out);
}
static const StrList *block_labels(const MepmlDocument *d) {
    StrList *l = new_list();
    mepml_block_labels(d, l);
    return l;
}
static const char *label_at(const MepmlDocument *d, size_t i) { return S(&block_labels(d)->items[i]); }
static const char *to_html_o(const MepmlDocument *d, const MepmlHtmlOptions *o) {
    Str out = STR_INIT;
    mepml_to_html(d, o, &out);
    return kstr(&out);
}
static const char *to_html(const MepmlDocument *d) {
    const MepmlHtmlOptions o = mepml_html_options_default();
    return to_html_o(d, &o);
}
static const char *to_slides_html(const MepmlDocument *d) {
    const MepmlHtmlOptions o = mepml_html_options_default();
    Str out = STR_INIT;
    mepml_to_slides_html(d, &o, &out);
    return kstr(&out);
}
static const char *cite_label(const MepmlDocument *d, const char *key, bool parenthetical) {
    Str out = STR_INIT;
    mepml_cite_label(d, V(key), parenthetical, &out);
    return kstr(&out);
}
// citations.at(key).fields.at(name)
static const char *cite_field(const MepmlDocument *d, const char *key, const char *name) {
    const MepmlCitation *c = mepml_document_citation(d, V(key));
    if (!c) abort();
    const Str *v = mepml_fields_get(&c->fields, V(name));
    if (!v) abort();
    return S(v);
}
static const MepmlSpans *highlight(const MepmlDocument *d) {
    MepmlSpans *l = keep(xcalloc(sizeof *l), spans_free_v);
    mepml_highlight(d, NULL, NULL, NULL, l);
    return l;
}
static const char *tree_json(const MepmlDocument *d) {
    Str out = STR_INIT;
    mepml_element_tree_json(d, &out);
    return kstr(&out);
}
static const char *markup_block_tag(const char *line) {
    Str out = STR_INIT;
    mepml_markup_block_tag(V(line), &out);
    return kstr(&out);
}
static const StrList *expand(const StrView *v, size_t n, const MepmlCommands *c, const StrView *t, size_t nt, StrList *errors) {
    StrList *out = new_list();
    StrList e = STRLIST_INIT;
    mepml_expand_commands(v, n, c, t, nt, errors ? &e : NULL, out);
    if (errors)
        for (size_t i = 0; i < e.len; ++i) strlist_push(errors, str_view(&e.items[i]));
    strlist_free(&e);
    return out;
}
// {{"hi", UserCommand{"hi", {"n"}, "Hello", 0, ""}}}
static void hi_command(MepmlCommands *c) {
    MepmlUserCommand *u = mepml_commands_put(c, SV_LIT("hi"));
    strlist_push(&u->params, SV_LIT("n"));
    str_set(&u->body, SV_LIT("Hello"));
    u->line = 0;
}
static const char *plain_text(const MepmlInlines *ins) {
    Str out = STR_INIT;
    mepml_inline_plain_text(ins, &out);
    return kstr(&out);
}
static size_t abstract_paragraph_count(const MepmlBlock *b) {
    MepmlInlinesList l = {NULL, 0, 0};
    mepml_abstract_paragraphs(b, &l);
    const size_t n = l.len;
    mepml_inlines_list_free(&l);
    return n;
}
static bool kinds_eq(const MepmlDocument *d, const MepmlBlockKind *want, size_t n) {
    if (d->blocks.len != n) return false;
    for (size_t i = 0; i < n; ++i)
        if (d->blocks.items[i].kind != want[i]) return false;
    return true;
}
#define KINDS(...) ((const MepmlBlockKind[]){__VA_ARGS__}), (sizeof((const MepmlBlockKind[]){__VA_ARGS__}) / sizeof(MepmlBlockKind))
static const char *box_heading(const MepmlBlock *b) {
    Str out = STR_INIT;
    mepml_box_heading(b, &out);
    return kstr(&out);
}
static const char *box_label(const char *kind) {
    Str out = STR_INIT;
    mepml_box_label(V(kind), &out);
    return kstr(&out);
}
static const MepmlPresentationPages *presentation_pages(const char *file, const StrView *v, size_t n, const MepmlReader *r,
                                                        int wrap_cols) {
    MepmlPresentationPages *l = keep(xcalloc(sizeof *l), pages_free_v);
    mepml_presentation_pages(V(file), v, n, r, wrap_cols, l);
    return l;
}
static bool column_cols_eq(const int *percents, size_t n, int total, const int *want, size_t wn) {
    MepmlInts l = {NULL, 0, 0};
    mepml_column_cols(percents, n, total, 2, &l);
    const bool eq = ints_eq(&l, want, wn);
    free(l.items);
    return eq;
}
static bool warns(const StrView *v, size_t n, const char *what) {
    const MepmlDocument *d = parse_sv(v, n, false);
    for (size_t i = 0; i < d->diagnostics.len; ++i)
        if (has(S(&d->diagnostics.items[i].message), what)) return true;
    return false;
}
static const char *meta_value(const MepmlDocument *d, const char *key) {
    Str out = STR_INIT;
    mepml_meta_value(d, V(key), &out);
    return kstr(&out);
}
static const StrList *fill_prose(const char *text, int cols, const char *first, const char *rest) {
    StrList *l = new_list();
    mepml_fill_prose(V(text), cols, V(first), V(rest), l);
    return l;
}
static const char *resolve_path(const char *base, const char *path) {
    Str out = STR_INIT;
    mepml_resolve_path(V(base), V(path), &out);
    return kstr(&out);
}
static const MepmlIncludeSpec *include_of(const MepmlBlock *b) {
    MepmlIncludeSpec *s = keep(xcalloc(sizeof *s), include_spec_free_v);
    mepml_include_of(b, s);
    return s;
}
static const char *include_key(const MepmlBlock *b) {
    Str out = STR_INIT;
    mepml_include_key(b, &out);
    return kstr(&out);
}
static const char *include_key_at(const MepmlDocument *d, size_t block) {
    Str out = STR_INIT;
    mepml_include_key_at(d, block, &out);
    return kstr(&out);
}
static const StrList *block_lines(const MepmlBlock *b, const StrList *lines) {
    StrList *l = new_list();
    mepml_block_lines(b, views_l(lines), lines->len, l);
    return l;
}
static const StrList *include_own_lines(const MepmlBlock *b, const StrList *lines) {
    StrList *l = new_list();
    mepml_include_own_lines(b, views_l(lines), lines->len, l);
    return l;
}
// IncludeSyncEdits: *edits (freed and) replaced, the notes appended.
static void sync_edits(const MepmlDocument *d, const StrList *lines, MepmlSynced *synced, StrList *notes, MepmlLineEdits *edits) {
    mepml_line_edits_free(edits);
    StrList n = STRLIST_INIT;
    mepml_include_sync_edits(d, views_l(lines), lines->len, synced, &n, edits);
    for (size_t i = 0; i < n.len; ++i) strlist_push(notes, str_view(&n.items[i]));
    strlist_free(&n);
}
static const char *include_lines_option(const char *spec, int count) {
    Str out = STR_INIT;
    mepml_include_lines_option(V(spec), count, &out);
    return kstr(&out);
}
static const char *fence_with_option(const char *fence, const char *name, const char *value) {
    Str out = STR_INIT;
    mepml_fence_with_option(V(fence), V(name), V(value), &out);
    return kstr(&out);
}
// SelectIncludeLines: *error is set only when it fails.
static bool select_include(const StrList *lines, const MepmlIncludeSpec *spec, int *first, int *last, Str *error) {
    Str err = STR_INIT;
    const bool ok = mepml_select_include_lines(views_l(lines), lines->len, spec, first, last, &err);
    if (!ok) str_set(error, str_view(&err));
    str_free(&err);
    return ok;
}
static bool formats_match(const char *formats, const StrView *tags, size_t n) { return mepml_formats_match(V(formats), tags, n); }
static const char *html_result_fragment(const char *html) {
    Str out = STR_INIT;
    mepml_html_result_fragment(V(html), &out);
    return kstr(&out);
}
static const StrList *paragraphs(const MepmlDocument *doc) {
    StrList *out = new_list();
    for (size_t i = 0; i < doc->blocks.len; ++i)
        if (doc->blocks.items[i].kind == MEPML_BLOCK_PARAGRAPH) strlist_push_cstr(out, plain_text(&doc->blocks.items[i].inlines));
    return out;
}
static bool exports_are(const MepmlDocument *d, int line, bool code, bool results) {
    const MepmlBlock *b = block_at(d, line);
    bool c = false, r = false;
    mepml_code_exports(d, b, &c, &r, SV_LIT("both"));
    return c == code && r == results;
}

typedef struct RunOut {
    const char *code, *key, *error;
} RunOut;
static RunOut resolve(const StrList *lines) {
    const MepmlDocument *doc = parse_l(lines);
    for (size_t i = 0; i < doc->blocks.len; ++i) {
        const MepmlBlock *block = &doc->blocks.items[i];
        const MepmlOption *id = mepml_find_code_option(block, SV_LIT("id"));
        if (id && streq(S(&id->value.s), "report")) {
            MepmlCodeRunSource r = {STR_INIT, STR_INIT, STR_INIT};
            mepml_resolve_code_run_source(doc, block, &r);
            RunOut out;
            out.code = kstr(&r.code);
            out.key = kstr(&r.key);
            out.error = kstr(&r.error);
            return out;
        }
    }
    abort();
}

static void walk_kinds(const MepmlInlines *ins, int *kinds) {
    for (size_t i = 0; i < ins->len; ++i) {
        ++kinds[ins->items[i].kind];
        walk_kinds(&ins->items[i].children, kinds);
    }
}

int main(void) {
    // --- Values: int, double, string, quoted string.
    {
        CHECK(value_parse("10")->kind == MEPML_VALUE_INT && value_parse("10")->i == 10);
        CHECK(value_parse(" 1.1 ")->kind == MEPML_VALUE_DOUBLE && value_parse("1.1")->d == 1.1);
        const MepmlValue *s = value_parse("\"asdf\\\"x\"");
        CHECK(s->kind == MEPML_VALUE_STRING && streq(S(&s->s), "asdf\"x"));
        CHECK(value_parse("\"10\"")->kind == MEPML_VALUE_STRING);
        CHECK(value_parse("value1")->kind == MEPML_VALUE_STRING && streq(S(&value_parse("value1")->s), "value1"));
    }

    // Block settings write decoded values back through MEPML's syntax,
    // without treating commas or option names inside strings as options.
    {
        const char *value = "a, b/\\folder/\"quoted\"\nnext";
        const char *const fences[] = {"```python", "```{python}", "```python {eval=false}"};
        for (size_t f = 0; f < 3; ++f) {
            const char *updated = set_code_option(fences[f], "file", value);
            const MepmlDocument *doc = parse(LN(updated, "pass", "```"));
            CHECK(doc->diagnostics.len == 0 && doc->blocks.len == 1);
            CHECK(streq(S(&doc->blocks.items[0].lang), "python"));
            const MepmlOptions *o = &doc->blocks.items[0].options;
            CHECK(streq(S(&o->items[o->len - 1].name), "file") && streq(S(&o->items[o->len - 1].value.s), value));
            CHECK(!has(set_code_option(updated, "file", ""), "file="));
        }
        CHECK(streq(set_code_option("```{python, dedent, keep=1}", "dedent", "false"), "```{python, dedent=false, keep=1}"));
        CHECK(streq(set_code_option("```{cpp, eval=false, EVAL=true}", "eval", "true"), "```{cpp, eval=true}"));
        CHECK(streq(set_code_option("```{cpp, flags=\"-Dx,eval=false\", eval=false}", "eval", "true"),
                    "```{cpp, flags=\"-Dx,eval=false\", eval=true}"));
        CHECK(streq(set_code_option("  ```{cpp, keep=1}", "keep", ""), "  ```cpp"));
        CHECK(streq(set_code_option("//? Option: file=old.png", "file", "new figure.png"), "//? Option: file=\"new figure.png\""));
        CHECK(streq(set_code_option("//? file: old.png", "file", "new.png"), "//? file: new.png"));
        CHECK(set_code_option("//? Option: file=old.png", "file", "")[0] == '\0');
        CHECK(set_code_option("//? file: old.png", "file", "")[0] == '\0');
        CHECK(streq(set_code_option("//? Option: keep=1", "file", ""), "//? Option: keep=1"));
    }

    // --- Inline emphasis: each marker, and their boundary rules.
    {
        struct Case {
            const char *src;
            MepmlInlineKind kind;
            const char *inner;
        } cases[] = {
            {"a *bold* b", MEPML_INLINE_BOLD, "bold"},       {"a ~it~ b", MEPML_INLINE_ITALIC, "it"},
            {"a _u_ b", MEPML_INLINE_UNDERLINE, "u"},        {"x^2^ b", MEPML_INLINE_SUPERSCRIPT, "2"},
            {"H,,2,,O", MEPML_INLINE_SUBSCRIPT, "2"},        {"a <small> b", MEPML_INLINE_SMALL, "small"},
            {"a >big< b", MEPML_INLINE_BIG, "big"},          {"a |mono| b", MEPML_INLINE_MONO, "mono"},
            {"a =hi= b", MEPML_INLINE_HIGHLIGHT, "hi"},      {"a -gone- b", MEPML_INLINE_STRIKE, "gone"},
            {"a +new+ b", MEPML_INLINE_INSERT, "new"},       {"a !del! b", MEPML_INLINE_DELETE, "del"},
        };
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            const struct Case *c = &cases[i];
            const MepmlInlines *ins = P(c->src);
            const MepmlInline *x = FindKind(ins, c->kind);
            CHECK(x != NULL);
            CHECK(x->children.len == 1 && streq(S(&x->children.items[0].text), c->inner));
        }
        // Not emphasis: identifiers, arithmetic, spaced markers, hyphenated words.
        CHECK(!FindKind(P("snake_case_name"), MEPML_INLINE_UNDERLINE));
        CHECK(!FindKind(P("1 + 2 + 3"), MEPML_INLINE_INSERT));
        CHECK(!FindKind(P("a * b * c"), MEPML_INLINE_BOLD));
        CHECK(!FindKind(P("well-known-thing"), MEPML_INLINE_STRIKE));
        CHECK(!FindKind(P("a == b"), MEPML_INLINE_HIGHLIGHT));
        CHECK(!FindKind(P("if a < b and c > d"), MEPML_INLINE_SMALL));
        // Nesting and multi-line spans.
        const MepmlInline *b = FindKind(P("*bold ~and italic~*"), MEPML_INLINE_BOLD);
        CHECK(b && FindKind(&b->children, MEPML_INLINE_ITALIC));
        CHECK(FindKind(P("!deleted\ntext!."), MEPML_INLINE_DELETE));
    }

    // --- Verbatim, escapes, math, links, commands, comments.
    {
        const MepmlInlines *v = P("`*not bold*` ok");
        CHECK(v->items[0].kind == MEPML_INLINE_VERBATIM && streq(S(&v->items[0].text), "*not bold*"));
        const MepmlInlines *e = P("\\*lit\\*");
        CHECK(!FindKind(e, MEPML_INLINE_BOLD) && streq(S(&e->items[0].text), "*") && e->items[0].start == 0 &&
              e->items[0].inner_start == 1);

        const MepmlInline *m = FindKind(P("inline $E=mc^2$ here"), MEPML_INLINE_MATH);
        CHECK(m && streq(S(&m->text), "E=mc^2"));
        CHECK(!FindKind(P("costs $5 and $6"), MEPML_INLINE_MATH));
        const MepmlInline *m2 = FindKind(P("x \\(\\frac{a}{b}\\)@alttext{More alt text} y"), MEPML_INLINE_MATH);
        CHECK(m2 && streq(S(&m2->text), "\\frac{a}{b}") && streq(S(&m2->alt), "More alt text"));

        const MepmlInline *l = FindKind(P("see [my website|https://yabla.com]."), MEPML_INLINE_LINK);
        CHECK(l && streq(S(&l->arg), "https://yabla.com") && streq(S(&l->children.items[0].text), "my website"));
        const MepmlInline *l2 = FindKind(P("[https://x.org/a]"), MEPML_INLINE_LINK);
        CHECK(l2 && streq(S(&l2->arg), "https://x.org/a"));
        CHECK(!FindKind(P("an [aside] here"), MEPML_INLINE_LINK));

        const MepmlInlines *f = P("\\f{Helvetica}{\\fs{12}{Helvetica 12}} and \\color{red}{red}");
        const MepmlInline *font = FindKind(f, MEPML_INLINE_FONT);
        CHECK(font && streq(S(&font->arg), "Helvetica"));
        const MepmlInline *fs = FindKind(&font->children, MEPML_INLINE_FONT_SIZE);
        CHECK(fs && streq(S(&fs->arg), "12") && streq(S(&fs->children.items[0].text), "Helvetica 12"));
        const MepmlInline *col = FindKind(f, MEPML_INLINE_COLOR);
        CHECK(col && streq(S(&col->arg), "red"));

        int fn = 0;
        MepmlInlines n = {NULL, 0, 0};
        mepml_parse_inlines(SV_LIT("a\\fn{one} b\\fn{two}"), &fn, &n);
        mepml_inlines_free(&n);
        CHECK(fn == 2);
        const MepmlInline *cite = FindKind(P("\\cite{k1} \\citep{k2}"), MEPML_INLINE_CITE);
        CHECK(cite && streq(S(&cite->text), "k1"));
        CHECK(streq(S(&FindKind(P("\\citep{k2}"), MEPML_INLINE_CITEP)->text), "k2"));

        const MepmlInlines *c = P("text // hidden *x*\nnext");
        const MepmlInline *cm = FindKind(c, MEPML_INLINE_COMMENT);
        CHECK(cm && streq(S(&cm->text), "hidden *x*"));
        CHECK(!FindKind(c, MEPML_INLINE_BOLD));
        CHECK(!FindKind(P("see https://example.com/a"), MEPML_INLINE_COMMENT));
    }

    // --- Blocks: meta, headings, comments/callouts, code with options/results.
    {
        const StrList *src = list_c(LN("//? Title: Some title",            // 0
                                       "//? Option: OptionA=10",           // 1
                                       "//? Option: OptionC=\"x\"",        // 2
                                       "",                                 // 3
                                       "// plain comment",                 // 4
                                       "// NOTE: a note",                  // 5
                                       "// that continues",                // 6
                                       "> Heading *one*",                  // 7
                                       ">> Two",                           // 8
                                       ">big< is not a heading",           // 9
                                       "",                                 // 10
                                       "//? Option: Option1=value1",       // 11
                                       "```{bash, Option3=\"value3\"}",    // 12
                                       "echo \"Hello, world\"",            // 13
                                       "```",                              // 14
                                       "// result_begin:",                 // 15
                                       "// Hello, world",                  // 16
                                       "// result_end"));                  // 17
        const MepmlDocument *d = parse_l(src);
        CHECK(streq(S(&d->title), "Some title"));
        CHECK(find_option(d, "OptionA") && find_option(d, "OptionA")->value.i == 10);
        CHECK(streq(S(&find_option(d, "OptionC")->value.s), "x"));
        CHECK(!find_option(d, "Option1"));  // belongs to the code block
        int count[64] = {0};
        for (size_t i = 0; i < d->blocks.len; ++i) ++count[d->blocks.items[i].kind];
        CHECK(count[MEPML_BLOCK_META] == 3 && count[MEPML_BLOCK_COMMENT] == 1 && count[MEPML_BLOCK_CALLOUT] == 1);
        CHECK(count[MEPML_BLOCK_HEADING] == 2 && count[MEPML_BLOCK_PARAGRAPH] == 1 && count[MEPML_BLOCK_CODE] == 1);
        const MepmlBlock *callout = block_at(d, 6);
        CHECK(callout->kind == MEPML_BLOCK_CALLOUT && streq(S(&callout->keyword), "NOTE") && callout->line_end == 6);
        const MepmlBlock *h = block_at(d, 7);
        CHECK(h->level == 1 && FindKind(&h->inlines, MEPML_INLINE_BOLD));
        CHECK(block_at(d, 9)->kind == MEPML_BLOCK_PARAGRAPH);
        const MepmlBlock *code = block_at(d, 13);
        CHECK(code->kind == MEPML_BLOCK_CODE && streq(S(&code->lang), "bash") && code->line_start == 11 && code->line_end == 17);
        CHECK(code->options.len == 2 && streq(S(&code->options.items[0].name), "Option1") &&
              streq(S(&code->options.items[1].value.s), "value3"));
        CHECK(streq(S(&code->code), "echo \"Hello, world\""));
        CHECK(code->result_line_start == 15 && code->result_line_end == 17);
    {
        // A callout's body is one run across its lines: maths and emphasis
        // wrapped onto a continuation line (as gq leaves them) still close,
        // and the continuation lines' `//` is not part of what they hold.
        const MepmlDocument *cd = parse(LN("// EXAMPLE: $a +", "// b$ and *one", "// two* end."));
        CHECK(cd->blocks.len == 1 && cd->blocks.items[0].kind == MEPML_BLOCK_CALLOUT && cd->blocks.items[0].line_end == 2);
        const MepmlInline *math = FindKind(&cd->blocks.items[0].inlines, MEPML_INLINE_MATH);
        CHECK(math != NULL && has(S(&math->text), "a") && has(S(&math->text), "b"));
        CHECK(math != NULL && !has(S(&math->text), "//"));
        CHECK(FindKind(&cd->blocks.items[0].inlines, MEPML_INLINE_BOLD) || FindKind(&cd->blocks.items[0].inlines, MEPML_INLINE_ITALIC));
    }
        CHECK(code->result_lines.len == 1 && streq(S(&code->result_lines.items[0]), "Hello, world"));

        int first = 0, last = 0;
        mepml_results_replace_range(code, &first, &last);
        CHECK(first == 15 && last == 18);
        const StrList *r = format_results("a\n\nb\n", "");
        CHECK(lines_eq(r, LN("// result_begin:", "// a", "//", "// b", "// result_end")));
        // Splicing fresh results and re-parsing round-trips the output.
        StrList *spliced = list_copy(src);
        lines_splice(spliced, (size_t)first, (size_t)last, r);
        const MepmlDocument *d2 = parse_l(spliced);
        const MepmlBlock *code2 = block_at(d2, 13);
        CHECK(lines_eq(&code2->result_lines, LN("a", "", "b")));
        // A block without results inserts right after its closing fence.
        const MepmlDocument *d3 = parse(LN("```sh", "ls", "```", "after"));
        mepml_results_replace_range(&d3->blocks.items[0], &first, &last);
        CHECK(first == 3 && last == 3 && streq(S(&d3->blocks.items[0].lang), "sh"));
    }

    // --- GitHub-flavoured Markdown tables: outer pipes optional after a
    // header and a delimiter row; pipes in prose or list items are no table.
    {
        const MepmlDocument *d = parse(LN("Before it.",                  // 0 (a paragraph the header ends)
                                          "Name | Value",                // 1
                                          ":-- | --:",                   // 2
                                          "a \\| b | 1",                 // 3
                                          "| c | 2 |",                   // 4
                                          "short",                       // 5 (no pipe: ends the table)
                                          "",                            // 6
                                          "prose | with a pipe",         // 7
                                          "",                            // 8
                                          "- a | b",                     // 9
                                          "- | -",                       // 10
                                          "",                            // 11
                                          "x | y",                       // 12
                                          "- | -"));                     // 13 (a list item, not a delimiter)
        CHECK(d->blocks.len >= 5);
        CHECK(d->blocks.items[0].kind == MEPML_BLOCK_PARAGRAPH && d->blocks.items[0].line_end == 0);
        const MepmlBlock *t = &d->blocks.items[1];
        CHECK(t->kind == MEPML_BLOCK_TABLE && t->line_start == 1 && t->line_end == 4 && t->rows_end == 4);
        CHECK(t->header_rows == 1 && t->separator_line == 2 && t->rows.len == 3);
        CHECK(t->aligns.len == 2 && t->aligns.items[0] == MEPML_ALIGN_LEFT && t->aligns.items[1] == MEPML_ALIGN_RIGHT);
        CHECK(t->rows.items[1].len == 2 && t->rows.items[2].len == 2);
        const MepmlTableCell *esc = &t->rows.items[1].items[0];
        CHECK(sv_eq_cstr(sv_sub(str_view(&t->text), (size_t)esc->start, (size_t)(esc->end - esc->start)), "a \\| b"));
        CHECK(d->blocks.items[2].kind == MEPML_BLOCK_PARAGRAPH && d->blocks.items[2].line_start == 5);
        CHECK(d->blocks.items[3].kind == MEPML_BLOCK_PARAGRAPH && d->blocks.items[3].line_start == 7);
        CHECK(d->blocks.items[4].kind == MEPML_BLOCK_LIST);
        for (size_t i = 0; i < d->blocks.len; ++i)
            CHECK(d->blocks.items[i].kind != MEPML_BLOCK_TABLE || d->blocks.items[i].line_start == 1);
        // TableCells: outer pipes optional, escapes and `verbatim` respected.
        CHECK(table_cells("a | b") == 2 && table_cells("| a | b |") == 2);
        CHECK(table_cells("| a | b") == 2 && table_cells("a | `x|y` | c \\| d") == 3);
        CHECK(table_cells("no pipe") == 0 && table_cells("|") == 0);
        // A link's own `|` is the cell's, not a separator; an unclosed `[` is nothing special.
        CHECK(table_cells("| a | see [the docs|docs/web.org] | c |") == 3);
        CHECK(table_cells("| a [ | b |") == 2);
        {
            const MepmlDocument *linked =
                parse(LN("| Open | And get |", "| --- | --- |", "| `.html` | a browser ([more|file:docs/web.org]) |"));
            CHECK(linked->blocks.len == 1 && linked->blocks.items[0].kind == MEPML_BLOCK_TABLE && linked->blocks.items[0].rows.len == 2);
            CHECK(linked->blocks.items[0].rows.items[1].len == 2);
            bool link = false;
            const MepmlInlines *content = &linked->blocks.items[0].rows.items[1].items[1].content;
            for (size_t i = 0; i < content->len; ++i)
                link = link || (content->items[i].kind == MEPML_INLINE_LINK && streq(S(&content->items[i].arg), "file:docs/web.org"));
            CHECK(link);
            // The exports a reader opens beside the document get the plain
            // path: `file:` is Org's spelling, not a browser's.
            CHECK(has(to_html(linked), "<a href=\"docs/web.org\">more</a>"));
        }
        CHECK(streq(link_target("file:docs/web.org"), "docs/web.org") && streq(link_target("file:docs/web.org#top"), "docs/web.org#top"));
        CHECK(streq(link_target("file:///tmp/a.org"), "file:///tmp/a.org") &&
              streq(link_target("file://localhost/tmp/a.org"), "file:///tmp/a.org"));
        CHECK(streq(link_target("https://x.org/file:y"), "https://x.org/file:y") && streq(link_target("#top"), "#top") &&
              streq(link_target("docs/a.md"), "docs/a.md"));
    }

    // --- results=markdown: output written raw and read as the document's own.
    {
        const StrList *r = format_results("\n\n|a|b|\n|-|-|\n|1|2|\n\n", "markdown");
        CHECK(lines_eq(r, LN("// result_begin: markdown", "|a|b|", "|-|-|", "|1|2|", "// result_end")));
        const MepmlDocument *opts = parse(LN("```{r, results=markdown}", "x", "```"));
        CHECK(streq(result_format_for(&opts->blocks.items[0]), "markdown"));
        CHECK(streq(result_format_for(&parse(LN("```{r, results=asis}", "x", "```"))->blocks.items[0]), "markdown"));
        CHECK(streq(result_format_for(&parse(LN("```{r, results=md}", "x", "```"))->blocks.items[0]), "markdown"));
        CHECK(streq(result_format_for(&parse(LN("```{r, results=html}", "x", "```"))->blocks.items[0]), "html"));
        CHECK(result_format_for(&parse(LN("```{r, results=output}", "x", "```"))->blocks.items[0])[0] == '\0');
        const MepmlDocument *d = parse(LN("```{r, results=markdown}",    // 0
                                          "kable(x)",                    // 1
                                          "```",                         // 2
                                          "// result_begin: md",         // 3
                                          "| A | B |",                   // 4
                                          "|--:|:--|",                   // 5
                                          "| 1 | 2 |",                   // 6
                                          "// result_end",               // 7
                                          "@caption{Printed}",           // 8
                                          "",                            // 9
                                          "| typed | table |"));         // 10
        CHECK(d->blocks.len == 3);
        const MepmlBlock *code = &d->blocks.items[0];
        CHECK(code->kind == MEPML_BLOCK_CODE && streq(S(&code->result_format), "markdown"));
        CHECK(code->line_end == 3 && code->result_line_start == 3 && code->result_line_end == 7);
        CHECK(code->result_lines.len == 3 && streq(S(&code->result_lines.items[0]), "| A | B |"));
        const MepmlBlock *t = &d->blocks.items[1];
        CHECK(t->kind == MEPML_BLOCK_TABLE && t->line_start == 4 && t->rows_end == 6 && t->line_end == 8);
        CHECK(streq(S(&t->caption), "Printed") && t->rows.len == 2);
        // Printed tables are numbered with typed ones.
        const StrList *labels = block_labels(d);
        CHECK(labels->items[0].len == 0 && streq(S(&labels->items[1]), "Table 1") && streq(S(&labels->items[2]), "Table 2"));
        // Re-running replaces the whole region, table included.
        int first = 0, last = 0;
        mepml_results_replace_range(code, &first, &last);
        CHECK(first == 3 && last == 8);
        // The HTML export draws the table once, as a table.
        const char *html = to_html(d);
        CHECK(!has(html, "results") || !has(html, "<pre class=\"results\">"));
        CHECK(has(html, "Table 1:"));
        // No diagnostics for a well-formed region; one for an unclosed one.
        CHECK(d->diagnostics.len == 0);
        const MepmlDocument *bad = parse(LN("```{r, results=markdown}", "x", "```", "// result_begin: markdown", "| a |"));
        CHECK(bad->diagnostics.len != 0);
    }

    // --- What the exports show: the header's Exports:, a block's exports= or echo=.
    {
        const MepmlDocument *d = parse(LN("//? Exports: results",            // 0
                                          "```{r}",                          // 1
                                          "1",                               // 2
                                          "```",                             // 3
                                          "```{r, echo=false, file=\"a.png\"}", // 4
                                          "plot(1)",                         // 5
                                          "```",                             // 6
                                          "// result_begin:",                // 7
                                          "// @image{a.png}",                // 8
                                          "// result_end",                   // 9
                                          "```{r, results=markdown, exports=code}", // 10
                                          "kable(x)",                        // 11
                                          "```",                             // 12
                                          "// result_begin: markdown",       // 13
                                          "| a | b |",                       // 14
                                          "|---|---|",                       // 15
                                          "| 1 | 2 |",                       // 16
                                          "// result_end",                   // 17
                                          "@caption{Hidden}",                // 18
                                          "",                                // 19
                                          "| c | d |",                       // 20
                                          "@caption{Shown}",                 // 21
                                          "```{r, exports=both}",            // 22
                                          "2",                               // 23
                                          "```",                             // 24
                                          "```{r, exports=none}",            // 25
                                          "3",                               // 26
                                          "```"));                           // 27
        CHECK(exports_are(d, 2, false, true));   // the header's default
        CHECK(exports_are(d, 5, false, true));   // echo=false
        CHECK(exports_are(d, 11, true, false));  // exports=code
        CHECK(exports_are(d, 23, true, true));   // exports=both
        CHECK(exports_are(d, 26, false, false)); // exports=none
        MepmlBools hidden = {NULL, 0, 0};
        mepml_export_hidden(d, &hidden);
        const StrList *labels = block_labels(d);
        int hidden_tables = 0;
        for (size_t i = 0; i < d->blocks.len; ++i) {
            if (d->blocks.items[i].kind != MEPML_BLOCK_TABLE) continue;
            if (hidden.items[i]) {
                ++hidden_tables;
                CHECK(labels->items[i].len == 0);  // not numbered
            } else {
                CHECK(streq(S(&labels->items[i]), "Table 1") && streq(S(&d->blocks.items[i].caption), "Shown"));
            }
        }
        free(hidden.items);
        CHECK(hidden_tables == 1);
        CHECK(streq(S(&labels->items[(size_t)mepml_document_block_at_line(d, 5)]), "Figure 1"));
        const char *html = to_html(d);
        CHECK(has(html, "kable(x)") && !has(html, ">1</code>"));
        CHECK(!has(html, "plot(1)") && has(html, "a.png"));
        CHECK(!has(html, "Hidden") && has(html, "Table 1: "));
        CHECK(!has(html, ">3</code>") && has(html, ">2</code>"));
    }

    {
        const char *source = "\\citation(paper, title = {{GPU} scheduling (draft}, file = {/tmp/Two  Spaces (draft.txt})";
        const MepmlDocument *rendered = parse(LN(source));
        const MepmlDocument *library = parse_sv(views_c(LN(source)), 1, true);
        CHECK(library->blocks.len == 1 && library->blocks.items[0].kind == MEPML_BLOCK_CITATION);
        CHECK(streq(cite_field(library, "paper", "title"), "{GPU} scheduling (draft"));
        CHECK(streq(cite_field(rendered, "paper", "title"), "GPU scheduling (draft"));
        CHECK(streq(cite_field(rendered, "paper", "file"), "/tmp/Two  Spaces (draft.txt"));
    }

    // --- Display math, images, captions, tables, lists, rules, citations.
    {
        const MepmlDocument *d = parse(LN("$$",                                         // 0
                                          "  \\int_0^1 x dx",                           // 1
                                          "$$",                                         // 2
                                          "@alttext{area}",                             // 3
                                          "\\[ a^2 \\]",                                // 4
                                          "",                                           // 5
                                          "@image{./img.png} // NOTE: optional",        // 6
                                          "@caption{A *caption*}",                      // 7
                                          "",                                           // 8
                                          "| A | B |",                                  // 9
                                          "| :-- | --: |",                              // 10
                                          "| 1 | `x|y` |",                              // 11
                                          "@caption{Tab}",                              // 12
                                          "",                                           // 13
                                          "- one",                                      // 14
                                          "  - [x] done",                               // 15
                                          "2. two",                                     // 16
                                          "",                                           // 17
                                          "-----",                                      // 18
                                          "@citation{asdf1}{",                          // 19
                                          "  author = author1,",                        // 20
                                          "  title = {The title},",                     // 21
                                          "  year = 1999",                              // 22
                                          "}",                                          // 23
                                          "Cite \\cite{asdf1} and \\citep{nope}.",      // 24
                                          "@bibliography",                              // 25
                                          "@caption{orphan}"));                         // 26
        const MepmlBlock *m = &d->blocks.items[0];
        CHECK(m->kind == MEPML_BLOCK_MATH_BLOCK && streq(S(&m->code), "\\int_0^1 x dx") && streq(S(&m->alt), "area") && m->line_end == 3);
        const MepmlBlock *m2 = &d->blocks.items[1];
        CHECK(m2->kind == MEPML_BLOCK_MATH_BLOCK && streq(S(&m2->code), "a^2") && m2->line_start == 4 && m2->line_end == 4);
        const MepmlBlock *img = &d->blocks.items[2];
        CHECK(img->kind == MEPML_BLOCK_IMAGE && streq(S(&img->value), "./img.png") && streq(S(&img->caption), "A *caption*"));
        CHECK(FindKind(&img->caption_inlines, MEPML_INLINE_BOLD));
        const MepmlBlock *t = &d->blocks.items[3];
        CHECK(t->kind == MEPML_BLOCK_TABLE && t->header_rows == 1 && t->rows.len == 2 && streq(S(&t->caption), "Tab"));
        CHECK(t->aligns.len == 2 && t->aligns.items[0] == MEPML_ALIGN_LEFT && t->aligns.items[1] == MEPML_ALIGN_RIGHT);
        CHECK(t->rows.items[1].len == 2 && FindKind(&t->rows.items[1].items[1].content, MEPML_INLINE_VERBATIM));
        const MepmlBlock *l = &d->blocks.items[4];
        CHECK(l->kind == MEPML_BLOCK_LIST && l->items.len == 3);
        CHECK(l->items.items[1].indent == 2 && l->items.items[1].checkbox == 1 && l->items.items[2].ordered &&
              l->items.items[2].number == 2);
        CHECK(d->blocks.items[5].kind == MEPML_BLOCK_RULE);
        CHECK(mepml_document_citation(d, SV_LIT("asdf1")) && streq(cite_field(d, "asdf1", "title"), "The title"));
        CHECK(streq(cite_field(d, "asdf1", "year"), "1999"));
        CHECK(d->cite_order.len == 1 && streq(S(&d->cite_order.items[0]), "asdf1"));
        CHECK(streq(cite_label(d, "asdf1", false), "author1 (1999)") && streq(cite_label(d, "asdf1", true), "(author1, 1999)"));
        int unknown = 0, orphan = 0;
        for (size_t i = 0; i < d->diagnostics.len; ++i) {
            const MepmlDiagnostic *dg = &d->diagnostics.items[i];
            if (has(S(&dg->message), "nope") && dg->line == 24) ++unknown;
            if (has(S(&dg->message), "must directly follow") && dg->line == 26) ++orphan;
        }
        CHECK(unknown == 1 && orphan == 1);

        // Highlight: markup is split out so the editor can conceal it.
        const MepmlSpans *spans = highlight(d);
        CHECK(HasSpan(spans, 24, 5, 17, MEPML_STYLE_CITE, true));
        CHECK(HasSpan(spans, 18, 0, 5, MEPML_STYLE_RULE, true));
        CHECK(HasSpan(spans, 9, 0, 1, MEPML_STYLE_TABLE, true));
        CHECK(HasSpan(spans, 6, 18, 35, MEPML_STYLE_COMMENT | MEPML_STYLE_CALLOUT, false));

        const char *html = to_html(d);
        CHECK(has(html, "<figcaption>Figure 1: A <strong>caption</strong></figcaption>"));
        CHECK(has(html, "<th scope=\"col\" style=\"text-align:left\">A</th>"));
        CHECK(has(html, "<code>x|y</code>"));
        CHECK(has(html, "aria-label=\"area\""));
        CHECK(has(html, "id=\"cite-asdf1\""));
        CHECK(has(html, "<input type=\"checkbox\" disabled checked>"));
        // "- one" then "2. two" at the same depth are two lists, not one.
        CHECK(has(html, "</li></ul><ol start=\"2\"><li>two"));
    }

    // --- SVG and HTML: markup at a line's start, up to where its element closes.
    {
        // An SVG runs to its </svg>, blank lines and all, and takes a
        // caption and alt text like an image: a figure.
        const MepmlDocument *d = parse(LN("Text before.", "<svg width=\"10\" height=\"10\">", "  <rect width=\"10\" height=\"10\"/>", "",
                                          "  <text>a > b</text>", "</svg>", "\\caption(A box)", "\\alttext(A square)", "", "After."));
        CHECK(d->blocks.len == 3);
        CHECK(d->blocks.items[0].kind == MEPML_BLOCK_PARAGRAPH && d->blocks.items[0].line_end == 0);  // (the markup ends the paragraph)
        const MepmlBlock *svg = &d->blocks.items[1];
        CHECK(svg->kind == MEPML_BLOCK_SVG && streq(S(&svg->keyword), "svg"));
        CHECK(svg->line_start == 1 && svg->code_line_end == 5 && svg->line_end == 7);
        CHECK(has(S(&svg->code), "<rect") && rfindpos(S(&svg->code), "</svg>") == svg->code.len - 6);
        CHECK(streq(S(&svg->caption), "A box") && streq(S(&svg->alt), "A square"));
        CHECK(mepml_is_figure(svg) && streq(label_at(d, 1), "Figure 1"));
        CHECK(d->diagnostics.len == 0);
        const char *html = to_html(d);
        CHECK(has(html, "<figure><div class=\"mepml-svg\" role=\"img\" aria-label=\"A square\">\n<svg"));
        CHECK(has(html, "<figcaption>Figure 1: A box</figcaption>"));
        CHECK(has(tree_json(d), "{\"name\":\"svg\""));

        // Nested elements of the same name balance; comments and quoted
        // attribute values are skipped. HTML names its tag.
        d = parse(LN("<div class=\"a\">", "<div title=\"</div>\">x</div>", "<!-- </div> -->", "", "</DIV> tail", "next"));
        CHECK(d->blocks.len == 2);
        CHECK(d->blocks.items[0].kind == MEPML_BLOCK_HTML && streq(S(&d->blocks.items[0].keyword), "div") && d->blocks.items[0].line_end == 4);
        CHECK(!mepml_is_figure(&d->blocks.items[0]));
        CHECK(has(tree_json(d), "{\"name\":\"html\",\"attrs\":{\"tag\":\"div\"}"));
        CHECK(d->blocks.items[1].kind == MEPML_BLOCK_PARAGRAPH && d->blocks.items[1].line_start == 5);

        // Closed on its own line: an `<x/>`, a void element, an element
        // opened and closed there; a doctype opens an html block.
        CHECK(parse(LN("<svg/>", "x"))->blocks.items[0].line_end == 0);
        CHECK(parse(LN("<hr>", "x"))->blocks.items[0].kind == MEPML_BLOCK_HTML);
        CHECK(parse(LN("<hr>", "x"))->blocks.items[0].line_end == 0);
        CHECK(parse(LN("<p>one</p>", "x"))->blocks.items[0].line_end == 0);
        d = parse(LN("<!DOCTYPE html>", "<html>", "<body>hi</body>", "</html>"));
        CHECK(d->blocks.len == 1 && d->blocks.items[0].kind == MEPML_BLOCK_HTML && streq(S(&d->blocks.items[0].keyword), "html") &&
              d->blocks.items[0].line_end == 3);

        // Never closed: it ends before the blank line, with a warning.
        d = parse(LN("<details>", "<summary>s</summary>", "", "Prose."));
        CHECK(d->blocks.len == 2 && d->blocks.items[0].kind == MEPML_BLOCK_HTML && d->blocks.items[0].line_end == 1);
        CHECK(d->diagnostics.len == 1 && has(S(&d->diagnostics.items[0].message), "never closed"));

        // Only a block tag at a line's start: `<x>` is small text, an
        // inline tag is prose, and so is a tag after text, or an escaped one.
        const char *const prose[] = {"<small text> here", "<span>x</span>", "<b>bold</b>", "a <div>b</div>", "\\<div>x</div>",
                                     "<divx>y", "<svgfoo>"};
        for (size_t i = 0; i < sizeof prose / sizeof prose[0]; ++i)
            CHECK(parse(&prose[i], 1)->blocks.items[0].kind == MEPML_BLOCK_PARAGRAPH);
        CHECK(streq(markup_block_tag("  <TABLE border=1>"), "table") && streq(markup_block_tag("<svg"), "svg") &&
              markup_block_tag("<em>")[0] == '\0');
        CHECK(mepml_markup_block_close(VW("<ul>", "<li>a</li>", "</ul>"), 0) == 2 && mepml_markup_block_close(VW("<ul>"), 0) == -1);

        // HTML with a caption is a figure, numbered with the others.
        d = parse(LN("\\image(a.png)", "", "<figure>", "<p>x</p>", "</figure>", "\\caption(Made in HTML)"));
        CHECK(mepml_is_figure(&d->blocks.items[1]) && streq(label_at(d, 1), "Figure 2"));

        // Its lines are code to the highlighter (no prose markup inside),
        // as the `svg`/`html` element.
        d = parse(LN("<div>", "*not bold*", "</div>"));
        MepmlElementPaths paths;
        mepml_element_paths_init(&paths);
        MepmlSpans sp = {NULL, 0, 0};
        mepml_highlight(d, &paths, NULL, NULL, &sp);
        bool any_bold = false, all_code = true;
        for (size_t i = 0; i < sp.len; ++i) {
            const MepmlSpan *s = &sp.items[i];
            any_bold = any_bold || (s->style & MEPML_STYLE_BOLD);
            all_code = all_code && (s->style & MEPML_STYLE_CODE) && streq(S(&paths.nodes.items[(size_t)s->path].element.name), "html");
        }
        mepml_spans_free(&sp);
        mepml_element_paths_free(&paths);
        CHECK(!any_bold && all_code);
        // Markup is not mepml: commands in it are not expanded.
        MepmlCommands hi = {NULL, 0, 0};
        hi_command(&hi);
        const StrList *expanded = expand(VW("<div>", "\\hi(x)", "</div>"), &hi, VW("html"), NULL);
        CHECK(streq(S(&expanded->items[1]), "\\hi(x)"));
        CHECK(streq(S(&expand(VW("\\hi(x)"), &hi, VW("html"), NULL)->items[0]), "Hello"));
        mepml_commands_free(&hi);
    }

    // --- Pictures in table cells: a cell of nothing but `@image{path}`.
    {
        const MepmlDocument *d = parse(LN("| name | @image{a_b_c.png} |",       // 0
                                          "| x @image{no.png} | @image{} |"));  // 1
        CHECK(d->blocks.len == 1 && d->blocks.items[0].kind == MEPML_BLOCK_TABLE && d->blocks.items[0].rows.len == 2);
        const MepmlBlock *t = &d->blocks.items[0];
        CHECK(t->rows.items[0].items[0].image.len == 0 && streq(S(&t->rows.items[0].items[1].image), "a_b_c.png"));
        // Text around it, or no path, is an ordinary cell.
        CHECK(t->rows.items[1].items[0].image.len == 0 && t->rows.items[1].items[1].image.len == 0);
        // One directive span over the cell -- no underline markup read out
        // of the path's underscores.
        const MepmlSpans *spans = highlight(d);
        bool directive = false, underline = false;
        for (size_t i = 0; i < spans->len; ++i) {
            const MepmlSpan *sp = &spans->items[i];
            if (sp->line != 0) continue;
            if ((sp->style & MEPML_STYLE_DIRECTIVE) && streq(S(&sp->target), "a_b_c.png") && sp->col_start == 9 && sp->col_end == 26)
                directive = true;
            if (sp->style & MEPML_STYLE_UNDERLINE) underline = true;
        }
        CHECK(directive && !underline);
        const char *html = to_html(d);
        CHECK(has(html, "<td><img src=\"a_b_c.png\" alt=\"\"></td>"));
        CHECK(has(html, "<td>x @image{no.png}</td>"));
    }

    // --- Captions and alt text over several lines: the braces on lines of
    //     their own, the text read as one line, the export unchanged.
    {
        const MepmlDocument *d = parse(LN("@image{a.png}",                 // 0
                                          "@caption{",                     // 1
                                          "  A *long* caption that",       // 2
                                          "  wraps",                       // 3
                                          "}",                             // 4
                                          "@alttext{A plot",               // 5
                                          "of x}  // note",                // 6
                                          "",                              // 7
                                          "$$",                            // 8
                                          "x^2",                           // 9
                                          "$$",                            // 10
                                          "@alttext{",                     // 11
                                          "Squared",                       // 12
                                          "}",                             // 13
                                          "@caption{never closed",         // 14
                                          "",                              // 15
                                          "Para.",                         // 16
                                          "",                              // 17
                                          "@caption{orphan",               // 18
                                          "over two}",                     // 19
                                          "After."));                      // 20
        const MepmlBlock *img = &d->blocks.items[0];
        CHECK(img->kind == MEPML_BLOCK_IMAGE && img->line_end == 6);
        CHECK(streq(S(&img->caption), "A *long* caption that wraps"));
        CHECK(img->caption_line == 1 && img->caption_line_end == 4 && img->caption_close_col == 0);
        CHECK(FindKind(&img->caption_inlines, MEPML_INLINE_BOLD));
        CHECK(streq(S(&img->alt), "A plot of x") && img->alt_line == 5 && img->alt_line_end == 6 && img->alt_close_col == 4);
        const MepmlBlock *math = &d->blocks.items[1];
        CHECK(math->kind == MEPML_BLOCK_MATH_BLOCK && streq(S(&math->alt), "Squared") && math->alt_line_end == 13);
        bool unterminated = false, misplaced = false;
        for (size_t i = 0; i < d->diagnostics.len; ++i) {
            const MepmlDiagnostic *dg = &d->diagnostics.items[i];
            if (dg->line == 14 && has(S(&dg->message), "unterminated")) unterminated = true;
            if (dg->line == 14 && has(S(&dg->message), "must directly follow")) misplaced = true;
        }
        CHECK(unterminated && !misplaced);
        // An orphan still covers its whole group, so its second line is no paragraph.
        bool orphan = false, stray = false;
        for (size_t i = 0; i < d->blocks.len; ++i) {
            const MepmlBlock *b = &d->blocks.items[i];
            if (b->kind == MEPML_BLOCK_COMMENT && b->line_start == 18 && b->line_end == 19) orphan = true;
            if (b->kind == MEPML_BLOCK_PARAGRAPH && b->line_start == 19) stray = true;
        }
        CHECK(orphan && !stray);
        // Opener and closing brace are markup; the caption's text is styled.
        bool open = false, close = false, bold = false;
        const MepmlSpans *spans = highlight(d);
        for (size_t i = 0; i < spans->len; ++i) {
            const MepmlSpan *sp = &spans->items[i];
            if (sp->line == 1 && sp->markup && streq(S(&sp->replace), "Caption: ")) open = true;
            if (sp->line == 4 && sp->markup && sp->col_start == 0 && sp->col_end == 1) close = true;
            if (sp->line == 2 && (sp->style & MEPML_STYLE_BOLD) && !sp->markup) bold = true;
        }
        CHECK(open && close && bold);
        const char *html = to_html(d);
        CHECK(has(html, "<figcaption>Figure 1: A <strong>long</strong> caption that wraps</figcaption>"));
        CHECK(has(html, "alt=\"A plot of x\""));
        // Rendered for the editor: wrapped to the width, centred, the label
        // and the caption's own styling carried as spans.
        MepmlRenderedLines cap = {NULL, 0, 0};
        mepml_render_caption(d, img, SV_LIT("Figure 1"), 20, true, &cap);
        CHECK(cap.len == 2);
        CHECK(streq(S(&cap.items[0].text), "  Figure 1: A long") && streq(S(&cap.items[1].text), " caption that wraps"));
        bool label = false, bolded = false;
        for (size_t i = 0; i < cap.items[0].spans.len; ++i) {
            const MepmlRenderedSpan *sp = &cap.items[0].spans.items[i];
            const StrView t = sv_sub(str_view(&cap.items[0].text), (size_t)sp->col_start, (size_t)(sp->col_end - sp->col_start));
            if (sv_eq_cstr(t, "Figure 1:") && (sp->style & MEPML_STYLE_BOLD) && (sp->style & MEPML_STYLE_DIRECTIVE)) label = true;
            if (sv_eq_cstr(t, "long") && (sp->style & MEPML_STYLE_BOLD) && (sp->style & MEPML_STYLE_ITALIC)) bolded = true;
        }
        CHECK(label && bolded);
        for (size_t i = 0; i < cap.len; ++i) CHECK((int)cap.items[i].text.len <= 20);
        mepml_rendered_lines_free(&cap);
        MepmlRenderedLines alt = {NULL, 0, 0};
        mepml_render_alt_text(str_view(&img->alt), 8, false, &alt);
        CHECK(alt.len == 2 && streq(S(&alt.items[0].text), "A plot") && streq(S(&alt.items[1].text), "of x"));
        CHECK(alt.items[0].spans.len == 1 && (alt.items[0].spans.items[0].style & MEPML_STYLE_COMMENT) &&
              alt.items[0].spans.items[0].col_end == 6);
        mepml_rendered_lines_free(&alt);
    }

    // --- Figures: a code block's `@image{}` result line, shared numbering
    //     with @image figures, tables numbered apart, and the export.
    {
        const MepmlDocument *d = parse(LN("@image{a.png}",                         // 0
                                          "@caption{First}",                        // 1
                                          "```{r, file=\"plot.png\"}",             // 2
                                          "plot(1:3)",                              // 3
                                          "```",                                    // 4
                                          "// result_begin:",                       // 5
                                          "// [1] done",                            // 6
                                          "// @image{plot.png}",                    // 7
                                          "// result_end",                          // 8
                                          "@caption{Second}",                       // 9
                                          "",                                       // 10
                                          "| a |",                                  // 11
                                          "@caption{Tab}"));                        // 12
        const MepmlBlock *code = &d->blocks.items[1];
        CHECK(code->kind == MEPML_BLOCK_CODE && code->result_images.len == 1);
        CHECK(code->result_images.items[0].line == 7 && streq(S(&code->result_images.items[0].text), "plot.png"));
        CHECK(streq(S(&code->caption), "Second") && code->line_end == 9);
        Str p = STR_INIT;
        CHECK(mepml_result_image_path(SV_LIT("  @image{ x/y.png } "), &p, NULL) && streq(S(&p), "x/y.png"));
        CHECK(!mepml_result_image_path(SV_LIT("@image{}"), &p, NULL) && !mepml_result_image_path(SV_LIT("text @image{x}"), &p, NULL));
        // A `\video(path)` result line is a figure too, told apart by the flag (and its path).
        bool video = false;
        CHECK(mepml_result_image_path(SV_LIT("\\video(figs/orbit.mp4)"), &p, &video) && streq(S(&p), "figs/orbit.mp4") && video);
        CHECK(mepml_result_image_path(SV_LIT("\\image(a.png)"), &p, &video) && !video);
        str_free(&p);
        CHECK(mepml_is_video_path(SV_LIT("figs/orbit.mp4")) && mepml_is_video_path(SV_LIT("a/b.MOV")) &&
              mepml_is_video_path(SV_LIT("x.webm?v=1")) && !mepml_is_video_path(SV_LIT("plot.png")) &&
              !mepml_is_video_path(SV_LIT("dir.mp4/plot.png")) && !mepml_is_video_path(SV_LIT("noext")));
        const StrList *labels = block_labels(d);
        CHECK(streq(S(&labels->items[0]), "Figure 1") && streq(S(&labels->items[1]), "Figure 2") && streq(S(&labels->items[2]), "Table 1"));
        const MepmlSpans *spans = highlight(d);
        bool target = false;
        for (size_t i = 0; i < spans->len; ++i) {
            const MepmlSpan *sp = &spans->items[i];
            if (sp->line == 7 && streq(S(&sp->target), "plot.png") && (sp->style & MEPML_STYLE_DIRECTIVE)) target = true;
        }
        CHECK(target);
        const char *html = to_html(d);
        CHECK(has(html, "<pre class=\"results\">[1] done</pre>"));
        CHECK(has(html, "<img src=\"plot.png\""));
        CHECK(has(html, "<figcaption>Figure 2: Second</figcaption>"));
        CHECK(has(html, "<caption>Table 1: Tab</caption>"));
        CHECK(!has(html, "@image{plot.png}"));
        // --- A video: `\video(path)` is a figure that plays -- numbered with
        //     the pictures, captioned and described like one, a <video> in
        //     HTML; a block's `// \video(path)` result the same.
        {
            const MepmlDocument *v = parse(LN("\\video(figs/orbit.mp4)", "\\caption(An orbit)", "\\alttext(A dot going round)", "",
                                              "```{python, file=\"anim.mp4\"}", "save()", "```", "// result_begin:", "// \\video(anim.mp4)",
                                              "// result_end", "", "\\image(still.png)", "\\alttext()"));
            CHECK(v->blocks.len == 3 && v->blocks.items[0].kind == MEPML_BLOCK_VIDEO && streq(S(&v->blocks.items[0].value), "figs/orbit.mp4"));
            CHECK(streq(S(&v->blocks.items[0].caption), "An orbit") && streq(S(&v->blocks.items[0].alt), "A dot going round") &&
                  mepml_is_figure(&v->blocks.items[0]));
            CHECK(v->blocks.items[1].result_images.len == 1 && streq(S(&v->blocks.items[1].result_images.items[0].text), "anim.mp4"));
            const StrList *vl = block_labels(v);
            CHECK(streq(S(&vl->items[0]), "Figure 1") && streq(S(&vl->items[1]), "Figure 2") && streq(S(&vl->items[2]), "Figure 3"));
            const char *vh = to_html(v);
            CHECK(has(vh, "<figure><video controls preload=\"metadata\" src=\"figs/orbit.mp4\" aria-label=\"A dot going round\"></video>"
                          "<figcaption>Figure 1: An orbit</figcaption></figure>"));
            CHECK(has(vh, "<figure class=\"result-images\"><video controls preload=\"metadata\" src=\"anim.mp4\"></video>"));
            CHECK(has(vh, "<img src=\"still.png\" alt=\"\" role=\"presentation\">"));
            // (`\video(` is mepml's own, not a call of a user command.)
            CHECK(parse(LN("\\video(x.mp4)"))->blocks.items[0].kind != MEPML_BLOCK_COMMAND);
        }
        // A table scrolls in its own box rather than past the margin; the
        // page is sized for a phone's width.
        CHECK(has(html, "<div class=\"table-wrap\"><table><caption>Table 1: Tab</caption>"));
        CHECK(has(html, "<meta name=\"viewport\""));
        // Light by default, whatever the reader's system theme.
        CHECK(!has(html, "prefers-color-scheme") && has(html, "color-scheme: light"));
        // Written into a build directory (MepmlHtmlOptions::out_dir), the page
        // names the document's file: links from there, and a picture that
        // leaves the document's directory; a picture inside it keeps its
        // path, which the export mirrors into the build directory. URLs,
        // anchors and absolute paths are kept, as is everything when the
        // directories are unknown (the editor's own views).
        {
            const MepmlDocument *r = parse(LN("\\image(assets/logo.png)", "", "See [docs|file:docs/web.org#intro], [home|https://x.y/a.png],",
                                              "[abs|file:/tmp/a.md], [uri|file:///tmp/b.md], [top|#intro], [bare|docs/web.org].",
                                              "", "| @image{t.png} | x |", "", "\\image(../shared/up.png)", "", "\\image(./assets/../dot.png)"));
            MepmlHtmlOptions o = mepml_html_options_default();
            o.standalone = false;
            o.base_dir = SV_LIT("/proj");
            o.out_dir = SV_LIT("/proj/build");
            const char *page = to_html_o(r, &o);
            CHECK(has(page, "<img src=\"assets/logo.png\""));
            CHECK(has(page, "href=\"../docs/web.org#intro\""));
            CHECK(has(page, "href=\"https://x.y/a.png\""));
            CHECK(has(page, "href=\"/tmp/a.md\""));
            CHECK(has(page, "href=\"file:///tmp/b.md\""));
            CHECK(has(page, "href=\"#intro\""));
            CHECK(has(page, "href=\"docs/web.org\""));
            CHECK(has(page, "<img src=\"t.png\" alt=\"\">"));
            CHECK(has(page, "<img src=\"../../shared/up.png\""));
            CHECK(has(page, "<img src=\"./assets/../dot.png\""));
            o.out_dir = SV_LIT("/proj/out/html");
            CHECK(has(to_html_o(r, &o), "<img src=\"assets/logo.png\""));
            CHECK(has(to_html_o(r, &o), "<img src=\"../../../shared/up.png\""));
            o.out_dir = SV_LIT("/proj");
            CHECK(has(to_html_o(r, &o), "<img src=\"assets/logo.png\""));
            CHECK(has(to_html_o(r, &o), "<img src=\"../shared/up.png\""));
            CHECK(has(to_html(r), "<img src=\"assets/logo.png\""));
            CHECK(has(to_html(r), "href=\"docs/web.org#intro\""));
        }
        // Source lines (MepmlHtmlOptions::source_lines, what `=` lines the page up
        // by): each block's first element names its 1-based lines, a
        // one-line block without an end; off by default.
        {
            const MepmlDocument *r = parse(LN("> Title", "", "A paragraph", "over two lines.", "", "- one", "- two", "- three"));
            MepmlHtmlOptions o = mepml_html_options_default();
            o.standalone = false;
            CHECK(!has(to_html_o(r, &o), "data-line"));
            o.source_lines = true;
            const char *page = to_html_o(r, &o);
            CHECK(has(page, "<h1 data-line=\"1\" id="));
            CHECK(has(page, "<p data-line=\"3\" data-line-end=\"4\">"));
            CHECK(has(page, "<ul data-line=\"6\" data-line-end=\"8\">"));
        }
        // Several plots from one block: one figure, every figure closed.
        const MepmlDocument *two = parse(LN("```r", "x", "```", "// result_begin:", "// @image{a.png}", "// @image{b.png}", "// result_end",
                                            "@caption{Two}"));
        CHECK(two->blocks.items[0].result_images.len == 2);
        const char *html2 = to_html(two);
        CHECK(has(html2, "<figure class=\"result-images\"><img src=\"a.png\"><img src=\"b.png\"><figcaption>"));
        const size_t opened = count_occ(html2, "<figure"), closed = count_occ(html2, "</figure>");
        CHECK(opened == closed);
        // The HTML importer finds code results by this class's text, so
        // the stylesheet must not spell it.
        CHECK(!has(html2, "results-html"));
    }

    // --- \abstract: prose over lines, paragraphs split by blank lines.
    {
        const MepmlDocument *d = parse(LN("\\abstract(",                         // 0
                                          "We show *this*",                      // 1
                                          "- across lines \\fn(a note).",        // 2  (not a list inside an abstract)
                                          "",                                    // 3
                                          "  ",                                  // 4
                                          "Second (bracketed) part.",            // 5
                                          ") // done",                           // 6
                                          "After.",                              // 7
                                          "\\abstract(One line.)",               // 8
                                          "\\abstract(never closed"));           // 9
        const MepmlBlock *a = &d->blocks.items[0];
        CHECK(a->kind == MEPML_BLOCK_ABSTRACT && a->line_start == 0 && a->line_end == 6);
        MepmlInlinesList paras = {NULL, 0, 0};
        mepml_abstract_paragraphs(a, &paras);
        CHECK(paras.len == 2);
        CHECK(streq(plain_text(&paras.items[0]), "We show this\n- across lines ."));
        CHECK(streq(plain_text(&paras.items[1]), "Second (bracketed) part."));
        mepml_inlines_list_free(&paras);
        CHECK(d->footnote_count == 1);
        CHECK(d->blocks.items[1].kind == MEPML_BLOCK_PARAGRAPH && d->blocks.items[1].line_start == 7);
        CHECK(d->blocks.items[2].kind == MEPML_BLOCK_ABSTRACT && abstract_paragraph_count(&d->blocks.items[2]) == 1);
        CHECK(d->blocks.items[3].kind == MEPML_BLOCK_ABSTRACT && d->blocks.items[3].line_end == 9);
        bool second = false, unclosed = false, trailing = false;
        for (size_t i = 0; i < d->diagnostics.len; ++i) {
            const MepmlDiagnostic *dg = &d->diagnostics.items[i];
            if (dg->line == 8 && has(S(&dg->message), "second")) second = true;
            if (dg->line == 9 && has(S(&dg->message), "never closed")) unclosed = true;
            if (dg->line == 6) trailing = true;
        }
        CHECK(second && unclosed && !trailing);
        // The editor's spans: the opener reads as a label, the closer goes.
        bool label = false, closer = false;
        const MepmlSpans *spans = highlight(d);
        for (size_t i = 0; i < spans->len; ++i) {
            const MepmlSpan *sp = &spans->items[i];
            if (sp->line == 0 && sp->markup && (sp->style & MEPML_STYLE_ABSTRACT) && streq(S(&sp->replace), "Abstract")) label = true;
            if (sp->line == 6 && sp->markup && (sp->style & MEPML_STYLE_ABSTRACT) && sp->col_start == 0 && sp->col_end == 1) closer = true;
        }
        CHECK(label && closer);
        const char *html = to_html(d);
        CHECK(has(html, "<section class=\"abstract\"><p class=\"abstract-title\">Abstract</p><p>We show <strong>this</strong>"));
        CHECK(has(html, "<p>Second (bracketed) part.</p></section>"));
    }

    // --- \slide( ... ): markers around ordinary blocks.
    {
        const char *const src[] = {
            "\\slide(",                  // 0
            "> Results",                  // 1
            "- one",                      // 2
            "- two",                      // 3
            ") // end",                   // 4
            "",                           // 5
            "\\slide{",                  // 6
            "Prose that",                 // 7
            "runs on",                    // 8
            "}",                          // 9
            "@slide{",                    // 10
            "  )",                        // 11 (not this slide's bracket: prose)
            "  }",                        // 12
            ")",                          // 13 (closes nothing: prose)
            "\\slide( text here",        // 14
            "\\slide(",                  // 15 (ends the one above, reported)
            "Last",                       // 16
        };
        const size_t nsrc = sizeof src / sizeof src[0];
        const MepmlDocument *d = parse(src, nsrc);
        CHECK(kinds_eq(d, KINDS(MEPML_BLOCK_SLIDE_BEGIN, MEPML_BLOCK_HEADING, MEPML_BLOCK_LIST, MEPML_BLOCK_SLIDE_END,
                                MEPML_BLOCK_SLIDE_BEGIN, MEPML_BLOCK_PARAGRAPH, MEPML_BLOCK_SLIDE_END,
                                MEPML_BLOCK_SLIDE_BEGIN, MEPML_BLOCK_PARAGRAPH, MEPML_BLOCK_SLIDE_END,
                                MEPML_BLOCK_PARAGRAPH,
                                MEPML_BLOCK_SLIDE_BEGIN, MEPML_BLOCK_SLIDE_BEGIN, MEPML_BLOCK_PARAGRAPH)));
        CHECK(d->blocks.items[2].line_end == 3);  // the list stops at the closer
        CHECK(d->blocks.items[3].line_start == 4 && d->blocks.items[3].level == 1);
        CHECK(d->blocks.items[5].line_start == 7 && d->blocks.items[5].line_end == 8);
        CHECK(d->blocks.items[8].line_start == 11 && d->blocks.items[8].line_end == 11);
        CHECK(d->blocks.items[9].line_start == 12 && d->blocks.items[9].level == 3);
        CHECK(d->blocks.items[10].line_start == 13);
        CHECK(d->blocks.items[11].level == 4 && d->blocks.items[12].level == 5);
        int never_closed = 0;
        bool trailing = false, comment_ok = true;
        for (size_t i = 0; i < d->diagnostics.len; ++i) {
            const MepmlDiagnostic *dg = &d->diagnostics.items[i];
            if (has(S(&dg->message), "never closed")) {
                CHECK(dg->line == 14 || dg->line == 15);
                ++never_closed;
            }
            if (dg->line == 14 && has(S(&dg->message), "content goes on the lines after")) trailing = true;
            if (dg->line == 4) comment_ok = false;
        }
        CHECK(never_closed == 2 && trailing && comment_ok);

        MepmlSlides slides = {NULL, 0, 0};
        mepml_slides(d, (int)nsrc, &slides);
        CHECK(slides.len == 5);
        CHECK(slides.items[0].line_start == 0 && slides.items[0].line_end == 4 && slides.items[0].closed &&
              streq(S(&slides.items[0].title), "Results"));
        CHECK(slides.items[0].first_block == 0 && slides.items[0].last_block == 4);
        CHECK(slides.items[1].title.len == 0 && slides.items[1].line_end == 9);
        CHECK(slides.items[3].line_start == 14 && slides.items[3].line_end == 14 && !slides.items[3].closed);
        CHECK(slides.items[4].line_end == 16 && !slides.items[4].closed && slides.items[4].last_block == d->blocks.len);
        mepml_slides_free(&slides);

        // The editor's spans: "Slide N" on the opener, the closer's bracket.
        bool label = false, closer = false;
        const MepmlSpans *spans = highlight(d);
        for (size_t i = 0; i < spans->len; ++i) {
            const MepmlSpan *sp = &spans->items[i];
            if (sp->line == 0 && sp->markup && (sp->style & MEPML_STYLE_SLIDE) && streq(S(&sp->replace), "Slide 1") && sp->col_end == 7)
                label = true;
            if (sp->line == 4 && sp->markup && (sp->style & MEPML_STYLE_SLIDE) && sp->col_start == 0 && sp->col_end == 1) closer = true;
        }
        CHECK(label && closer);

        // HTML: one section per slide, a slide left open closed for it.
        const char *html = to_html(d);
        CHECK(has(html, "<section class=\"slide\" id=\"slide-1\">\n<h1 id=\"results\">Results</h1>"));
        const size_t opens = count_occ(html, "<section class=\"slide\""), closes = count_occ(html, "</section>");
        CHECK(opens == 5 && closes == 5);
    }

    // --- Boxes: \definition( ... ) and its kin, markers around ordinary blocks.
    {
        const char *const src[] = {
            "\\definition(Odds and *log*-odds,",                // 0
            "The odds are $\\pi / (1 - \\pi)$.",               // 1
            "",                                                // 2
            "$$",                                              // 3
            "x",                                               // 4
            "$$",                                              // 5
            ") // end",                                        // 6
            "\\theorem(Pythagoras, If $a \\perp b$ then",      // 7
            "the lengths add.",                                // 8
            ")",                                               // 9
            "\\remark(Short, with a comma.)",                  // 10
            "\\proof(",                                       // 11
            "\\lemma(Inner\\, with a comma, text",             // 12
            "that ends here.)",                                // 13
            ")",                                               // 14
            "\\example(All text and no title)",                 // 15
            "\\example(f(x) is fine)",                         // 16
            "\\fact(Never closed,",                           // 17
            "Text.",                                           // 18
        };
        const MepmlDocument *d = parse(src, sizeof src / sizeof src[0]);
        CHECK(kinds_eq(d, KINDS(MEPML_BLOCK_BOX_BEGIN, MEPML_BLOCK_PARAGRAPH, MEPML_BLOCK_MATH_BLOCK, MEPML_BLOCK_BOX_END,
                                MEPML_BLOCK_BOX_BEGIN, MEPML_BLOCK_BOX_END,
                                MEPML_BLOCK_BOX_BEGIN,
                                MEPML_BLOCK_BOX_BEGIN, MEPML_BLOCK_BOX_BEGIN, MEPML_BLOCK_BOX_END,
                                MEPML_BLOCK_BOX_BEGIN, MEPML_BLOCK_BOX_BEGIN,
                                MEPML_BLOCK_BOX_BEGIN, MEPML_BLOCK_PARAGRAPH)));
        const MepmlBlock *def = &d->blocks.items[0];
        CHECK(streq(S(&def->keyword), "definition") && streq(S(&def->caption), "Odds and *log*-odds") && def->inlines.len == 0 &&
              !def->box_closed);
        CHECK(streq(plain_text(&def->caption_inlines), "Odds and log-odds") && def->level == 1);
        CHECK(streq(box_heading(def), "Definition: Odds and log-odds"));
        CHECK(streq(S(&d->blocks.items[3].keyword), "definition") && d->blocks.items[3].line_start == 6);
        // Text after the title runs on as the box's first paragraph.
        const MepmlBlock *thm = &d->blocks.items[4];
        CHECK(thm->line_start == 7 && thm->line_end == 8 && streq(S(&thm->caption), "Pythagoras") && !thm->box_closed);
        CHECK(streq(plain_text(&thm->inlines), "If a \\perp b then\nthe lengths add."));
        CHECK(d->blocks.items[5].line_start == 9);
        // Closed where its text ends.
        CHECK(d->blocks.items[6].box_closed && streq(S(&d->blocks.items[6].caption), "Short") &&
              streq(plain_text(&d->blocks.items[6].inlines), "with a comma."));
        // Nested: the inner one closes at the end of its paragraph, an
        // escaped comma stays in its title.
        CHECK(streq(S(&d->blocks.items[7].keyword), "proof") && d->blocks.items[7].caption.len == 0 && d->blocks.items[7].level == 1);
        CHECK(streq(S(&d->blocks.items[8].keyword), "lemma") && d->blocks.items[8].level == 2 && d->blocks.items[8].box_closed &&
              d->blocks.items[8].line_end == 13);
        CHECK(streq(plain_text(&d->blocks.items[8].caption_inlines), "Inner, with a comma"));
        CHECK(streq(plain_text(&d->blocks.items[8].inlines), "text\nthat ends here."));
        CHECK(streq(S(&d->blocks.items[9].keyword), "proof") && d->blocks.items[9].line_start == 14);
        // No comma: one closed on its line is all text, parentheses balance.
        CHECK(d->blocks.items[10].caption.len == 0 && streq(plain_text(&d->blocks.items[10].inlines), "All text and no title"));
        CHECK(d->blocks.items[11].box_closed && streq(plain_text(&d->blocks.items[11].inlines), "f(x) is fine"));
        int never = 0;
        for (size_t i = 0; i < d->diagnostics.len; ++i) {
            const MepmlDiagnostic *dg = &d->diagnostics.items[i];
            if (starts(S(&dg->message), "\\fact is never closed")) {
                CHECK(dg->line == 17);
                ++never;
            } else if (dg->severity != MEPML_SEVERITY_INFO) {
                fprintf(stderr, "diag %d: %s\n", dg->line + 1, S(&dg->message));
                CHECK(false);
            }
        }
        CHECK(never == 1);
        // A box's name is built in: no \define may take it, and a call of
        // it mid-paragraph is plain text.
        CHECK(parse(LN("\\define(definition(a), x)"))->commands.len == 0);
        CHECK(parse(LN("See \\definition(x) here."))->blocks.items[0].kind == MEPML_BLOCK_PARAGRAPH);

        // The editor's spans: the label in place of `\definition(`, the title
        // bold, the comma and the `)` concealed.
        const MepmlSpans *spans = highlight(d);
        bool label = false, title = false, comma = false, closer = false, run_in = false;
        for (size_t i = 0; i < spans->len; ++i) {
            const MepmlSpan *sp = &spans->items[i];
            if (!(sp->style & MEPML_STYLE_BOX)) continue;
            if (sp->line == 0 && sp->markup && sp->col_start == 0 && sp->col_end == 12 && streq(S(&sp->replace), "Definition: ") &&
                streq(S(&sp->target), "definition"))
                label = true;
            if (sp->line == 0 && !sp->markup && (sp->style & MEPML_STYLE_BOLD) && sp->col_start == 12) title = true;
            if (sp->line == 0 && sp->markup && sp->col_start == (int)strlen(src[0]) - 1 && sp->replace.len == 0) comma = true;
            if (sp->line == 6 && sp->markup && sp->col_start == 0 && sp->col_end == 1) closer = true;
            if (sp->line == 7 && sp->markup && streq(S(&sp->replace), ".")) run_in = true;  // the comma before text on its line (its space stays)
        }
        CHECK(label && title && comma && closer && run_in);

        // HTML: a div per box, nested ones inside, the one left open closed.
        const char *html = to_html(d);
        CHECK(has(html, "<div class=\"mbox mbox-definition\" data-kind=\"definition\"><p class=\"mbox-title\"><span class=\"mbox-label\">Definition</span> "
                        "<span class=\"mbox-name\">Odds and <strong>log</strong>-odds</span></p>"));
        CHECK(has(html, "<span class=\"mbox-label\">Proof</span></p>\n<div class=\"mbox mbox-lemma\""));
        CHECK(has(html, ".mbox-theorem { --c: #6a51a3; }"));
        const size_t opens = count_occ(html, "<div class=\"mbox "), closes = count_occ(html, "</div>");
        CHECK(opens == 8 && closes >= 8);

        // On a slide: a box closes before the slide, and one left open is
        // closed by the slide's end.
        const MepmlDocument *sd = parse(LN("\\slide(", "\\definition(T,", "x", ")", "\\fact(U,", "y", ")"));
        CHECK(kinds_eq(sd, KINDS(MEPML_BLOCK_SLIDE_BEGIN, MEPML_BLOCK_BOX_BEGIN, MEPML_BLOCK_PARAGRAPH, MEPML_BLOCK_BOX_END,
                                 MEPML_BLOCK_BOX_BEGIN, MEPML_BLOCK_PARAGRAPH, MEPML_BLOCK_BOX_END)));
        {
            MepmlSlideHtmls frags = {NULL, 0, 0};
            const MepmlHtmlOptions o = mepml_html_options_default();
            mepml_slide_fragments(sd, &o, &frags);
            CHECK(frags.len == 1 && has(S(&frags.items[0].body), "</div>\n<div class=\"mbox mbox-fact\""));
            mepml_slide_htmls_free(&frags);
        }

        // \important: the one thing not to miss, a box like the others in
        // a red of its own (around display maths, as a deck sets a result).
        const MepmlDocument *imp = parse(LN("\\important(Gradient,", "$$", "\\nabla f = 0", "$$", ")", "\\important(One line.)"));
        CHECK(kinds_eq(imp, KINDS(MEPML_BLOCK_BOX_BEGIN, MEPML_BLOCK_MATH_BLOCK, MEPML_BLOCK_BOX_END, MEPML_BLOCK_BOX_BEGIN)));
        CHECK(streq(S(&imp->blocks.items[0].keyword), "important") && imp->diagnostics.len == 0 && streq(box_label("important"), "Important"));
        const char *imp_html = to_html(imp);
        CHECK(has(imp_html, "<div class=\"mbox mbox-important\" data-kind=\"important\"><p class=\"mbox-title\"><span class=\"mbox-label\">Important</span> "
                            "<span class=\"mbox-name\">Gradient</span></p>"));
        CHECK(has(imp_html, ".mbox-important { --c: #c62828; }"));

        // Commands expand in a box's title and text; its lines stay.
        const StrList *with_cmd = list_c(LN("\\define(R, $\\mathbb{R}$)", "\\definition(Reals \\R(),", "In \\R().", ")"));
        const StrList *ex = expand(views_l(with_cmd), with_cmd->len, &parse_l(with_cmd)->commands, VW("html"), NULL);
        CHECK(ex->len == 3 && streq(S(&ex->items[0]), "\\definition(Reals $\\mathbb{R}$,") && streq(S(&ex->items[1]), "In $\\mathbb{R}$.") &&
              streq(S(&ex->items[2]), ")"));
    }

    // --- Columns: \\columns( holding \\column( ... ) blocks, markers around
    // ordinary blocks as a box's are.
    {
        const StrList *src = list_c(LN("\\slide(",            // 0
                                       "> Title",              // 1
                                       "\\columns(",          // 2
                                       "\\column(",           // 3
                                       "- one",                // 4
                                       "- two",                // 5
                                       ")",                    // 6
                                       "\\column(40%,  // w", // 7
                                       "\\image(a.png)",      // 8
                                       ")",                    // 9
                                       ")",                    // 10
                                       "After.",               // 11
                                       ")"));                  // 12
        const MepmlDocument *d = parse_l(src);
        CHECK(kinds_eq(d, KINDS(MEPML_BLOCK_SLIDE_BEGIN, MEPML_BLOCK_HEADING, MEPML_BLOCK_LAYOUT_BEGIN, MEPML_BLOCK_LAYOUT_BEGIN,
                                MEPML_BLOCK_LIST, MEPML_BLOCK_LAYOUT_END, MEPML_BLOCK_LAYOUT_BEGIN, MEPML_BLOCK_IMAGE,
                                MEPML_BLOCK_LAYOUT_END, MEPML_BLOCK_LAYOUT_END, MEPML_BLOCK_PARAGRAPH, MEPML_BLOCK_SLIDE_END)));
        CHECK(streq(S(&d->blocks.items[2].keyword), "columns") && d->blocks.items[2].level == 1);
        CHECK(streq(S(&d->blocks.items[3].keyword), "column") && d->blocks.items[3].level == 2 && mepml_column_percent(&d->blocks.items[3]) == 0);
        CHECK(streq(S(&d->blocks.items[5].keyword), "column") && streq(S(&d->blocks.items[9].keyword), "columns"));
        CHECK(streq(S(&d->blocks.items[6].value), "40%") && mepml_column_percent(&d->blocks.items[6]) == 40);
        for (size_t i = 0; i < d->diagnostics.len; ++i) CHECK(d->diagnostics.items[i].severity == MEPML_SEVERITY_INFO);

        // The markers are markup with nothing in their place.
        int markers = 0;
        const MepmlSpans *spans = highlight(d);
        for (size_t i = 0; i < spans->len; ++i) {
            const MepmlSpan *sp = &spans->items[i];
            if (sp->markup && sp->replace.len == 0 && (streq(S(&sp->target), "columns") || streq(S(&sp->target), "column"))) ++markers;
        }
        CHECK(markers == 6);

        // HTML: a flex row, a column naming its width, and all of it closed
        // before what follows.
        {
            MepmlSlideHtmls frags = {NULL, 0, 0};
            const MepmlHtmlOptions o = mepml_html_options_default();
            mepml_slide_fragments(d, &o, &frags);
            CHECK(frags.len == 1);
            const char *body = S(&frags.items[0].body);
            const size_t row = findpos(body, "<div class=\"mcols\">\n<div class=\"mcol\">\n<ul>");
            const size_t second = findpos(body, "</div>\n<div class=\"mcol\" data-width=\"40\"");
            const size_t after = findpos(body, "</div>\n</div>\n<p>After.</p>");
            CHECK(row != SIZE_MAX && second != SIZE_MAX && after != SIZE_MAX && row < second && second < after);
            mepml_slide_htmls_free(&frags);
        }
        CHECK(has(to_html(d), ".mcols { display: flex;"));

        // The element tree: columns > column > list.
        const char *tree = tree_json(d);
        CHECK(has(tree, "{\"name\":\"columns\",\"lines\":[2,2],\"children\":[{\"name\":\"column\",\"lines\":[3,3],\"children\":[{\"name\":\"list\""));
        CHECK(has(tree, "{\"name\":\"column\",\"attrs\":{\"width\":\"40%\"}"));

        // The presentation view keeps the markers (the editor sets the
        // columns side by side from them) and fills what is in a column
        // to the column's width.
        const MepmlPresentationPages *pages = presentation_pages("t.mepml", views_l(src), src->len, &kNoFile, 0);
        CHECK(pages->len == 1);
        CHECK(lines_eq(&pages->items[0].lines, LN("> Title", "\\columns(", "\\column(", "- one", "- two", ")", "\\column(40%,  // w",
                                                  "\\image(a.png)", ")", ")", "After.")));
        CHECK(column_cols_eq(INTS(0, 0), 62, INTS(30, 30)));
        CHECK(column_cols_eq(INTS(0, 40), 62, INTS(36, 24)));
        CHECK(column_cols_eq(INTS(25, 0, 0), 64, INTS(15, 22, 22)));
        const MepmlPresentationPages *filled =
            presentation_pages("t.mepml", VW("\\slide(", "\\columns(", "\\column(", "one two three four five six seven eight", ")", "\\column(",
                                             "- nine ten eleven twelve thirteen fourteen", ")", ")", "one two three four five six seven eight", ")"),
                               &kNoFile, 42);
        CHECK(filled->len == 1);
        CHECK(lines_eq(&filled->items[0].lines, LN("\\columns(", "\\column(", "one two three four", "five six seven eight", ")", "\\column(",
                                                   "- nine ten eleven", "  twelve thirteen", "  fourteen", ")", ")",
                                                   "one two three four five six seven eight")));

        // A column outside a row, a width that is not one, text on the
        // opener, a row left open; the names are built in.
        CHECK(warns(VW("\\column(", "x", ")"), "outside \\columns"));
        CHECK(warns(VW("\\columns(", "\\column(wide,", "x", ")", ")"), "a column's width is a percentage"));
        CHECK(warns(VW("\\columns(text", ")"), "\\columns holds"));
        CHECK(warns(VW("\\columns(", "\\column(", "x", ")"), "\\columns is never closed"));
        CHECK(parse(LN("\\define(column(a), x)"))->commands.len == 0);
        CHECK(parse(LN("See \\columns(x) here."))->blocks.items[0].kind == MEPML_BLOCK_PARAGRAPH);
    }

    // --- Tabs: \\tabs( holding \\tab(Title, ... ) blocks, markers around
    // ordinary blocks as columns' are; HTML draws a strip of them.
    {
        const MepmlDocument *d = parse(LN("\\tabs(",              // 0
                                          "\\tab(C++,",           // 1
                                          "```{cpp}",              // 2
                                          "int main() {}",         // 3
                                          "```",                   // 4
                                          ")",                     // 5
                                          "\\tab(*R*,  // note",  // 6
                                          "x <- 1",                // 7
                                          ")",                     // 8
                                          ")",                     // 9
                                          "After."));              // 10
        CHECK(kinds_eq(d, KINDS(MEPML_BLOCK_LAYOUT_BEGIN, MEPML_BLOCK_LAYOUT_BEGIN, MEPML_BLOCK_CODE, MEPML_BLOCK_LAYOUT_END,
                                MEPML_BLOCK_LAYOUT_BEGIN, MEPML_BLOCK_PARAGRAPH, MEPML_BLOCK_LAYOUT_END, MEPML_BLOCK_LAYOUT_END,
                                MEPML_BLOCK_PARAGRAPH)));
        CHECK(streq(S(&d->blocks.items[0].keyword), "tabs") && streq(S(&d->blocks.items[1].keyword), "tab") && d->blocks.items[1].level == 2);
        CHECK(streq(S(&d->blocks.items[1].caption), "C++") && streq(S(&d->blocks.items[4].caption), "*R*"));
        CHECK(d->blocks.items[4].caption_inlines.len == 1 && d->blocks.items[4].caption_inlines.items[0].kind == MEPML_INLINE_BOLD);
        CHECK(streq(S(&d->blocks.items[3].keyword), "tab") && streq(S(&d->blocks.items[7].keyword), "tabs"));
        for (size_t i = 0; i < d->diagnostics.len; ++i) CHECK(d->diagnostics.items[i].severity == MEPML_SEVERITY_INFO);

        // The titles stay on screen, bold; `\tab(` and the comma are markup.
        int titles = 0;
        const MepmlSpans *spans = highlight(d);
        for (size_t i = 0; i < spans->len; ++i) {
            const MepmlSpan *sp = &spans->items[i];
            if (!sp->markup && (sp->style & MEPML_STYLE_BOLD) && sp->line == 1) ++titles;
        }
        CHECK(titles >= 1);

        // HTML: one radio group, the first tab checked, each label before
        // its panel, all closed before what follows.
        const char *html = to_html(d);
        const size_t strip = findpos(html, "<div class=\"mtabs\">\n<input type=\"radio\" class=\"mtab-radio\" name=\"mtabs-1\" id=\"mtabs-1-1\" checked>"
                                           "<label class=\"mtab-label\" for=\"mtabs-1-1\">C++</label>\n<div class=\"mtab\" data-title=\"C++\">");
        const size_t second = findpos(html, "<input type=\"radio\" class=\"mtab-radio\" name=\"mtabs-1\" id=\"mtabs-1-2\">"
                                            "<label class=\"mtab-label\" for=\"mtabs-1-2\"><strong>R</strong></label>");
        const size_t after = findpos(html, "</div>\n</div>\n<p>After.</p>");
        CHECK(strip != SIZE_MAX && second != SIZE_MAX && after != SIZE_MAX && strip < second && second < after);
        CHECK(has(html, ".mtab-radio:checked + .mtab-label + .mtab { display: block; }"));
        // A second set is a radio group of its own.
        const MepmlDocument *two = parse(LN("\\tabs(", "\\tab(A,", "a", ")", ")", "", "\\tabs(", "\\tab(B,", "b", ")", ")"));
        CHECK(has(to_html(two), "name=\"mtabs-2\" id=\"mtabs-2-1\" checked"));

        // The element tree: tabs > tab (titled) > code.
        const char *tree = tree_json(d);
        CHECK(has(tree, "{\"name\":\"tabs\",\"lines\":[0,0],\"children\":[{\"name\":\"tab\",\"attrs\":{\"title\":\"C++\"}"));

        CHECK(warns(VW("\\tab(A,", "x", ")"), "outside \\tabs"));
        CHECK(warns(VW("\\tabs(", "\\tab(", "x", ")", ")"), "a tab needs a title"));
        CHECK(warns(VW("\\tabs(text", ")"), "\\tabs holds"));
        CHECK(warns(VW("\\tabs(", "\\tab(A,", "x", ")"), "\\tabs is never closed"));
        CHECK(parse(LN("\\define(tab(a), x)"))->commands.len == 0);
        CHECK(parse(LN("See \\tabs(x) here."))->blocks.items[0].kind == MEPML_BLOCK_PARAGRAPH);
    }

    // --- //? Type: presentation, and what its slide exports leave out.
    {
        const MepmlDocument *d = parse(LN("//? Type: Presentation", "", "Off the slides.", "", "// a comment is fine", "\\slide(", "> T", "On.", ")"));
        CHECK(mepml_is_presentation(d) && streq(meta_value(d, "TYPE"), "Presentation"));
        int off = 0;
        for (size_t i = 0; i < d->diagnostics.len; ++i) {
            const MepmlDiagnostic *dg = &d->diagnostics.items[i];
            off += has(S(&dg->message), "not on any slide") ? (dg->line == 2 ? 1 : 100) : 0;
        }
        CHECK(off == 1);
        const MepmlDocument *none = parse(LN("//? Type: slides", "", "Text."));
        CHECK(mepml_is_presentation(none));
        bool empty = false;
        for (size_t i = 0; i < none->diagnostics.len; ++i) empty = empty || has(S(&none->diagnostics.items[i].message), "no \\slide");
        CHECK(empty);
        // `//? Export:` names a known format; beamer needs a slide.
        CHECK(parse(LN("//? Export: pdf"))->diagnostics.len == 0 && parse(LN("//? Export: .HTML"))->diagnostics.len == 0);
        const MepmlDocument *bad_export = parse(LN("//? Export: pfd"));
        CHECK(bad_export->diagnostics.len == 1 && starts(S(&bad_export->diagnostics.items[0].message), "unknown export format 'pfd'"));
        const MepmlDocument *no_deck = parse(LN("//? Export: beamer", "", "Text."));
        CHECK(no_deck->diagnostics.len == 1 && starts(S(&no_deck->diagnostics.items[0].message), "a Beamer export with no"));
        CHECK(parse(LN("//? Export: beamer", "\\slide(", "One.", ")"))->diagnostics.len == 0);
        const MepmlDocument *odd = parse(LN("//? Type: poster"));
        CHECK(!mepml_is_presentation(odd) && odd->diagnostics.len == 1 && starts(S(&odd->diagnostics.items[0].message), "unknown document type"));
        CHECK(parse(LN("//? Type: document", "", "Text."))->diagnostics.len == 0);
        // The slideshow: a title slide from the header, then the slides.
        const MepmlDocument *deck = parse(LN("//? Title: Deck", "//? Type: presentation", "\\slide(", "> One", "Text.", ")", "\\slide(", "Two.", ")"));
        const char *html = to_slides_html(deck);
        CHECK(has(html, "<section class=\"slide title-slide\" id=\"slide-1\"><h1>Deck</h1>"));
        CHECK(has(html, "id=\"slide-2\"><h2 class=\"slide-title\">One</h2>"));
        CHECK(has(html, "id=\"slide-3\"><div class=\"slide-body\">"));
        // Previous/next buttons in the bottom strip, and h/l to step.
        CHECK(has(html, "<nav class=\"nav\"><button class=\"prev\""));
        CHECK(has(html, "k === 'l'") && has(html, "k === 'h'"));
        MepmlSlideHtmls frags = {NULL, 0, 0};
        const MepmlHtmlOptions o = mepml_html_options_default();
        mepml_slide_fragments(deck, &o, &frags);
        CHECK(frags.len == 2 && streq(S(&frags.items[0].title), "One") && streq(S(&frags.items[0].body), "<p>Text.</p>\n") &&
              frags.items[1].title.len == 0);
        mepml_slide_htmls_free(&frags);
    }

    // --- The presentation view's pages (mepml_presentation_pages).
    {
        Files files = {NULL, 0, 0};
        files_add(&files, "/d/style.mepml",
                  LN("\\define(claim(name, body), \\when(html, \\raw(html, <b>#name</b>) #body)\\otherwise(*#name.* #body))",
                     "\\citation(knuth, author = Donald Knuth, title = Literate Programming, year = 1984)"));
        const MepmlReader read = files_reader(&files);
        const StrList *src = list_c(LN("//? Title: Deck",                        // 0
                                       "//? Subtitle: A *test*",                 // 1
                                       "//? Author: Ada",                        // 2
                                       "//? Type: presentation",                 // 3
                                       "",                                       // 4
                                       "\\import(style.mepml)",                  // 5
                                       "",                                       // 6
                                       "\\slide(",                               // 7
                                       "> First",                                // 8
                                       "// a note to self",                      // 9
                                       "",                                       // 10
                                       "",                                       // 11
                                       "\\claim(Big, Things grow) as \\citep(knuth).",  // 12
                                       "",                                       // 13
                                       "```{r, fig=1}",                          // 14
                                       "plot(1)",                                // 15
                                       "```",                                    // 16
                                       "// result_begin:",                       // 17
                                       "// [1] 42",                              // 18
                                       "// \\image(a.png)",                      // 19
                                       "// result_end",                          // 20
                                       "\\caption(A plot)",                      // 21
                                       ")",                                      // 22
                                       "\\slide(",                               // 23
                                       "```{python, exports=both}",              // 24
                                       "print(1)",                               // 25
                                       "```",                                    // 26
                                       "// result_begin:",                       // 27
                                       "// 1",                                   // 28
                                       "// result_end",                          // 29
                                       "",                                       // 30
                                       "```{r}",                                 // 31
                                       "never_run()",                            // 32
                                       "```",                                    // 33
                                       "",                                       // 34
                                       "```{r, exports=none}",                   // 35
                                       "hidden()",                               // 36
                                       "```",                                    // 37
                                       "\\bibliography",                         // 38
                                       ")"));                                    // 39
        {
            // A box's title line and its closing `)` are its own edges: no
            // blank line is set between them and what the box holds.
            const MepmlPresentationPages *bp = presentation_pages(
                "/d/main.mepml", VW("\\slide(", "Before.", "\\definition(Term,", "", "What it means.", "", ")", "After.", ")"), &read, 0);
            CHECK(bp->len != 0);
            if (bp->len != 0) {
                CHECK(lines_eq(&bp->items[bp->len - 1].lines, LN("Before.", "\\definition(Term,", "What it means.", ")", "After.")));
            }
        }
        const MepmlPresentationPages *pages = presentation_pages("/d/main.mepml", views_l(src), src->len, &read, 0);
        CHECK(pages->len == 3);
        if (pages->len == 3) {
            const MepmlPresentationPage *pg = pages->items;
            // The title page, from the header.
            CHECK(pg[0].number == 0 && pg[0].source_line == -1 && streq(S(&pg[0].title), "Deck"));
            CHECK(lines_eq(&pg[0].lines, LN("> Deck", "", ">A \\*test\\*<", "", "Ada")));
            // Commands expanded (\otherwise: not html), citations rendered,
            // comments and code options gone, results only by default.
            CHECK(pg[1].number == 1 && pg[1].source_line == 7 && pg[1].source_end == 22 && streq(S(&pg[1].title), "First"));
            // (An output's fences are drawn as empty rows -- it has no
            // card -- so no blank line is beside them.)
            CHECK(lines_eq(&pg[1].lines, LN("> First", "", "*Big.* Things grow as (Knuth, 1984).", "```", "[1] 42",
                                            "```", "\\image(a.png)", "\\caption(A plot)")));
            CHECK(ints_eq(&pg[1].outputs, INTS(3)));
            // exports=both keeps both; a block never run shows its code;
            // exports=none nothing; the bibliography is its entries.
            CHECK(pg[2].number == 2 && pg[2].source_line == 23 && pg[2].source_end == 39 && pg[2].title.len == 0);
            CHECK(lines_eq(&pg[2].lines, LN("```python", "print(1)", "```", "```", "1", "```", "```r", "never_run()", "```", "",
                                            "1. Donald Knuth (1984). ~Literate Programming~.")));
            CHECK(ints_eq(&pg[2].outputs, INTS(3)));
            // The code blocks each page shows, to run from it: the fence's
            // line on the page and in the document (results-only code has
            // none, nor does exports=none).
            CHECK(pg[1].code_blocks.len == 0);
            CHECK(pg[2].code_blocks.len == 2 && pg[2].code_blocks.items[0].first == 0 && pg[2].code_blocks.items[0].second == 24 &&
                  pg[2].code_blocks.items[1].first == 6 && pg[2].code_blocks.items[1].second == 31);
            // Every page parses clean as mepml of its own.
            for (size_t k = 0; k < pages->len; ++k) {
                const MepmlDocument *d = parse_l(&pg[k].lines);
                for (size_t i = 0; i < d->diagnostics.len; ++i)
                    fprintf(stderr, "page %d: line %d: %s\n", pg[k].number, d->diagnostics.items[i].line, S(&d->diagnostics.items[i].message));
                CHECK(d->diagnostics.len == 0);
            }
        }
        // An alt text is not on the page; what it says is kept beside it,
        // with the page line that ends what it describes.
        {
            const MepmlPresentationPages *alt = presentation_pages(
                "/d/x.mepml",
                VW("\\slide(", "> Fig", "\\image(a.png)", "\\caption(A plot)", "\\alttext(A line", "going up)", "", "$$", "x^2", "$$",
                   "\\alttext()", ")"),
                &kNoFile, 0);
            CHECK(alt->len == 1);
            if (alt->len == 1) {
                CHECK(lines_eq(&alt->items[0].lines, LN("> Fig", "\\image(a.png)", "\\caption(A plot)", "", "$$", "x^2", "$$")));
                const MepmlLineTexts *a = &alt->items[0].alts;
                CHECK(a->len == 2 && a->items[0].line == 2 && streq(S(&a->items[0].text), "A line going up") && a->items[1].line == 6 &&
                      a->items[1].text.len == 0);
            }
        }
        // A document header saying Exports: code shows the code instead,
        // and a document that isn't a presentation has no title page.
        const MepmlPresentationPages *code = presentation_pages(
            "/d/x.mepml", VW("//? Title: T", "//? Exports: code", "\\slide(", "```r", "x", "```", "// result_begin:", "// 1", "// result_end", ")"),
            &read, 0);
        CHECK(code->len == 1 && lines_eq(&code->items[0].lines, LN("```r", "x", "```")));
        files_free(&files);
    }

    // --- Live output (results=web): the page in an HTML export, the slide's
    // block extents and its running window's fence.
    {
        const StrList *src = list_c(LN("//? Type: presentation",                       // 0
                                       "//? Exports: results",                         // 1
                                       "\\slide(",                                     // 2
                                       "```{html, results=web, rows=10}",              // 3
                                       "<p id=\"x\">d3 goes here</p>",                 // 4
                                       "```",                                          // 5
                                       "// result_begin:",                             // 6
                                       "// \\image(shot.png)",                         // 7
                                       "// result_end",                                // 8
                                       ")",                                            // 9
                                       "\\slide(",                                     // 10
                                       "```{r, results=web}",                          // 11
                                       "shiny::runApp()",                              // 12
                                       "```",                                          // 13
                                       "// result_begin: gui",                         // 14
                                       "// [running] r program",                       // 15
                                       "// result_end",                                // 16
                                       "",                                             // 17
                                       "```{r, results=web}",                          // 18
                                       "never_run()",                                  // 19
                                       "```",                                          // 20
                                       ")"));                                          // 21
        const MepmlDocument *d = parse_l(src);
        const char *html = to_html(d);
        CHECK(has(html, "<iframe class=\"web-page\" srcdoc=\"&lt;p id=&quot;x&quot;&gt;d3 goes here&lt;/p&gt;\" style=\"width:100%;height:240px"));
        CHECK(!has(html, "shot.png"));  // the page, not its picture
        // A Beamer deck (made from this HTML) takes the picture instead.
        MepmlDocument *beamer = keep(xcalloc(sizeof *beamer), doc_free_v);
        mepml_document_init(beamer);
        mepml_document_copy(beamer, d);
        strlist_free(&beamer->export_tags);
        strlist_push_cstr(&beamer->export_tags, "beamer");
        strlist_push_cstr(&beamer->export_tags, "tex");
        strlist_push_cstr(&beamer->export_tags, "latex");
        strlist_push_cstr(&beamer->export_tags, "slides");
        CHECK(!has(to_html(beamer), "<iframe") && has(to_html(beamer), "shot.png"));

        const MepmlPresentationPages *pages = presentation_pages("/d/x.mepml", views_l(src), src->len, &kNoFile, 0);
        CHECK(pages->len == 2);
        if (pages->len == 2) {
            const MepmlPresentationPage *pg = pages->items;
            CHECK(lines_eq(&pg[0].lines, LN("\\image(shot.png)")));
            CHECK(pg[0].blocks.len == 1 && pg[0].blocks.items[0].first == 0 && pg[0].blocks.items[0].last == 0 &&
                  pg[0].blocks.items[0].source_fence == 3 && !pg[0].blocks.items[0].code && pg[0].blocks.items[0].live &&
                  pg[0].blocks.items[0].live_fence == -1);
            // Running: its window goes under the output fence. Never run: a
            // line saying how to start it.
            CHECK(lines_eq(&pg[1].lines, LN("```", "[running] r program", "```", "```", "(not running -- C-c C-c starts it)", "```")));
            CHECK(ints_eq(&pg[1].outputs, INTS(0, 3)));
            CHECK(pg[1].blocks.len == 2 && pg[1].blocks.items[0].live_fence == 0 && pg[1].blocks.items[0].source_fence == 11 &&
                  pg[1].blocks.items[1].first == 3 && pg[1].blocks.items[1].last == 5 && pg[1].blocks.items[1].source_fence == 18);
        }
    }
    // A program in a terminal is live too (the slide starts it); a block
    // that just computes its results is not.
    {
        const MepmlPresentationPages *pages = presentation_pages("/d/x.mepml",
                                                                 VW("//? Type: presentation",       // 0
                                                                    "\\slide(",                     // 1
                                                                    "```{exec}",                    // 2
                                                                    "xeyes",                        // 3
                                                                    "```",                          // 4
                                                                    "```{sh, results=terminal}",    // 5
                                                                    "top",                          // 6
                                                                    "```",                          // 7
                                                                    "```{c, results=exec}",         // 8
                                                                    "int main() { return 0; }",     // 9
                                                                    "```",                          // 10
                                                                    "```{r}",                       // 11
                                                                    "1 + 1",                        // 12
                                                                    "```",                          // 13
                                                                    ")"),                           // 14
                                                                 &kNoFile, 0);
        CHECK(pages->len == 1 && pages->items[0].blocks.len == 4);
        if (pages->len == 1 && pages->items[0].blocks.len == 4) {
            const MepmlShown *b = pages->items[0].blocks.items;
            CHECK(b[0].live && b[0].source_fence == 2);
            CHECK(b[1].live && b[1].source_fence == 5);
            CHECK(b[2].live && b[2].source_fence == 8);
            CHECK(!b[3].live);
        }
    }

    // --- mepml_fill_prose: fills by the width drawn, not the bytes written.
    {
        CHECK(lines_eq(fill_prose("one two three four", 9, "", ""), LN("one two", "three", "four")));
        // Markup is concealed: `*two*` is three columns wide, not five.
        CHECK(lines_eq(fill_prose("one *two* six", 10, "", ""), LN("one *two*", "six")));
        CHECK(lines_eq(fill_prose("one *two* six", 11, "", ""), LN("one *two* six")));
        CHECK(lines_eq(fill_prose("one *two* x", 11, "", ""), LN("one *two* x")));
        // Maths is as wide as it typesets, and never broken.
        CHECK(lines_eq(fill_prose("a $\\hat{\\beta}_1 + x$ b", 14, "", ""), LN("a $\\hat{\\beta}_1 + x$ b")));
        CHECK(lines_eq(fill_prose("a $\\hat{\\beta}_1 + x$ b", 8, "", ""), LN("a", "$\\hat{\\beta}_1 + x$", "b")));
        CHECK(lines_eq(fill_prose("aaaa bbbb $x + y$ c", 10, "", ""), LN("aaaa bbbb", "$x + y$ c")));
        // A list item's marker leads, the indent under it follows; an
        // overlong word runs over rather than being cut.
        CHECK(lines_eq(fill_prose("alpha beta gamma", 10, "- ", "  "), LN("- alpha", "  beta", "  gamma")));
        CHECK(lines_eq(fill_prose("abcdefghijklmnop q", 10, "", ""), LN("abcdefghijklmnop", "q")));
        CHECK(lines_eq(fill_prose("", 10, "- ", ""), LN("- ")));
        // Pages filled to a width: the source's line breaks and comments go.
        const MepmlPresentationPages *pages = presentation_pages(
            "/d/x.mepml",
            VW("\\slide(", "> Title", "Some prose that was", "broken by hand. // a comment", "", "- item one that is", "  long", "- two", ")"),
            &kNoFile, 20);
        CHECK(pages->len == 1 && lines_eq(&pages->items[0].lines, LN("> Title", "", "Some prose that was", "broken by hand.", "",
                                                                     "- item one that is", "  long", "- two")));
        const MepmlPresentationPages *wide =
            presentation_pages("/d/x.mepml", VW("\\slide(", "Some prose that was", "broken by hand.", ")"), &kNoFile, 80);
        CHECK(wide->len == 1 && lines_eq(&wide->items[0].lines, LN("Some prose that was broken by hand.")));
        // Plain header text stays as written; a paragraph with maths over
        // several lines keeps its lines.
        const MepmlPresentationPages *plain = presentation_pages(
            "/d/x.mepml",
            VW("//? Type: presentation", "//? Title: Fitting, a straight-line model", "\\slide(", "Then", "\\(", "x", "\\)", "end.", ")"),
            &kNoFile, 80);
        CHECK(plain->len == 2 && lines_eq(&plain->items[0].lines, LN("> Fitting, a straight-line model")) &&
              lines_eq(&plain->items[1].lines, LN("Then", "\\(", "x", "\\)", "end.")));
    }

    // --- The old @abstract{...} no longer makes an abstract: it says so.
    {
        const MepmlDocument *d = parse(LN("@abstract{Old.}", "", "text"));
        CHECK(d->blocks.items[0].kind == MEPML_BLOCK_PARAGRAPH);
        bool moved = false;
        for (size_t i = 0; i < d->diagnostics.len; ++i)
            if (d->diagnostics.items[i].line == 0 && has(S(&d->diagnostics.items[i].message), "now \\abstract(")) moved = true;
        CHECK(moved);
    }

    // --- \name(...) directives, the new spelling of @name{...}.
    {
        const MepmlDocument *d = parse(LN("\\image(./a.png)",                                  // 0
                                          "\\caption(A (small) caption, with a comma)",        // 1
                                          "\\alttext(",                                        // 2
                                          "  Alt, over lines",                                 // 3
                                          ")",                                                 // 4
                                          "",                                                  // 5
                                          "\\import(refs.mepml) // a comment",                 // 6
                                          "\\toc",                                             // 7
                                          "\\bibliography",                                    // 8
                                          "\\citation(k1, author = Ada Lovelace, title = {A, B}, year = 1843)",  // 9
                                          "\\citation(k2,",                                    // 10
                                          "  author = Alan Turing,",                           // 11
                                          "  year = 1936",                                     // 12
                                          ")",                                                 // 13
                                          "\\fs(24, big) starts a paragraph \\cite(k1)."));    // 14
        CHECK(d->blocks.items[0].kind == MEPML_BLOCK_IMAGE && streq(S(&d->blocks.items[0].value), "./a.png"));
        CHECK(streq(S(&d->blocks.items[0].caption), "A (small) caption, with a comma"));
        CHECK(streq(S(&d->blocks.items[0].alt), "Alt, over lines") && d->blocks.items[0].line_end == 4);
        CHECK(d->blocks.items[1].kind == MEPML_BLOCK_IMPORT && streq(S(&d->blocks.items[1].value), "refs.mepml"));
        CHECK(d->blocks.items[2].kind == MEPML_BLOCK_TABLE_OF_CONTENTS && d->blocks.items[3].kind == MEPML_BLOCK_BIBLIOGRAPHY);
        CHECK(d->blocks.items[4].kind == MEPML_BLOCK_CITATION && streq(S(&d->blocks.items[4].value), "k1"));
        CHECK(streq(cite_field(d, "k1", "title"), "A, B"));
        CHECK(streq(cite_field(d, "k1", "year"), "1843"));
        CHECK(d->blocks.items[5].kind == MEPML_BLOCK_CITATION && d->blocks.items[5].line_end == 13);
        CHECK(streq(cite_field(d, "k2", "author"), "Alan Turing"));
        CHECK(d->blocks.items[6].kind == MEPML_BLOCK_PARAGRAPH && d->blocks.items[6].line_start == 14);
        CHECK(d->cite_order.len == 1 && streq(S(&d->cite_order.items[0]), "k1"));
        for (size_t i = 0; i < d->diagnostics.len; ++i) CHECK(d->diagnostics.items[i].line == 1000);  // none
        // The editor's spans: the directive's `\caption(` opener is markup
        // relabelled, its `)` is markup.
        bool cap_open = false, cap_close = false, image = false;
        const MepmlSpans *spans = highlight(d);
        for (size_t i = 0; i < spans->len; ++i) {
            const MepmlSpan *sp = &spans->items[i];
            if (sp->line == 1 && sp->markup && sp->col_start == 0 && sp->col_end == 9 && streq(S(&sp->replace), "Caption: ")) cap_open = true;
            if (sp->line == 1 && sp->markup && sp->col_start == 40 && sp->col_end == 41) cap_close = true;
            if (sp->line == 0 && (sp->style & MEPML_STYLE_DIRECTIVE) && sp->col_start == 0 && sp->col_end == 15) image = true;
        }
        CHECK(cap_open && cap_close && image);
        Str path = STR_INIT;
        CHECK(mepml_result_image_path(SV_LIT("  \\image(out.png) "), &path, NULL) && streq(S(&path), "out.png"));
        CHECK(mepml_result_image_path(SV_LIT("@image{old.png}"), &path, NULL) && streq(S(&path), "old.png"));
        CHECK(!mepml_result_image_path(SV_LIT("\\image{mixed.png)"), &path, NULL));
        str_free(&path);
    }

    // --- \name(arg, text) inline commands, and the old \name{arg}{text}.
    {
        const MepmlDocument *d = parse(LN("a \\f(Helvetica, \\fs(12, b, c)) \\color(#ff0000, *r*) \\fs{9}{old} \\fn(n (1)) \\citep(x)"));
        const MepmlInlines *in = &d->blocks.items[0].inlines;
        const MepmlInline *x = in->items;
        CHECK(in->len == 10);
        CHECK(x[1].kind == MEPML_INLINE_FONT && streq(S(&x[1].arg), "Helvetica"));
        CHECK(x[1].children.len == 1 && x[1].children.items[0].kind == MEPML_INLINE_FONT_SIZE);
        CHECK(streq(S(&x[1].children.items[0].arg), "12") && streq(plain_text(&x[1].children.items[0].children), "b, c"));
        CHECK(x[3].kind == MEPML_INLINE_COLOR && streq(S(&x[3].arg), "#ff0000") && x[3].children.items[0].kind == MEPML_INLINE_BOLD);
        CHECK(x[5].kind == MEPML_INLINE_FONT_SIZE && streq(S(&x[5].arg), "9") && streq(plain_text(&x[5].children), "old"));
        CHECK(x[7].kind == MEPML_INLINE_FOOTNOTE && streq(plain_text(&x[7].children), "n (1)"));
        CHECK(x[9].kind == MEPML_INLINE_CITEP && streq(S(&x[9].text), "x"));
        // No comma: not a two-argument command, so the text stays literal.
        const MepmlDocument *lit = parse(LN("\\fs(12) and \\) and \\( too"));
        CHECK(lit->blocks.items[0].inlines.len >= 1 && lit->blocks.items[0].inlines.items[0].kind == MEPML_INLINE_TEXT);
        CHECK(streq(plain_text(&lit->blocks.items[0].inlines), "\\fs(12) and ) and ( too"));
        // An emphasis marker inside a command's parentheses stays inside it.
        const MepmlDocument *em = parse(LN("*see \\fs(12, a*b) here*"));
        CHECK(em->blocks.items[0].inlines.len == 1 && em->blocks.items[0].inlines.items[0].kind == MEPML_INLINE_BOLD);
        // Maths with the new alt text.
        const MepmlDocument *m = parse(LN("x \\(\\frac{a}{b}\\)\\alttext(a over b) y"));
        CHECK(m->blocks.items[0].inlines.items[1].kind == MEPML_INLINE_MATH && streq(S(&m->blocks.items[0].inlines.items[1].alt), "a over b"));
    }

    // --- Generated content: table of contents and bibliography.
    {
        const MepmlDocument *d = parse(LN("> One *bold*",                                   // 0
                                          ">> Two",                                         // 1
                                          "See \\citep{b} then \\cite{a}.",                  // 2
                                          "@citation{a}{author = Ada Lovelace, title = {Notes on the Analytical Engine}, journal = {Taylor}, year = 1843}",
                                          "@citation{b}{author = Alan Turing, year = 1936}",  // 4
                                          "@toc",                                            // 5
                                          "@bibliography",                                   // 6
                                          "@printbibliography"));                            // 7
        CHECK(d->blocks.items[5].kind == MEPML_BLOCK_TABLE_OF_CONTENTS && d->blocks.items[6].kind == MEPML_BLOCK_BIBLIOGRAPHY);
        CHECK(d->blocks.items[7].kind == MEPML_BLOCK_BIBLIOGRAPHY);  // the old name still works...
        bool renamed = false;
        for (size_t i = 0; i < d->diagnostics.len; ++i)
            if (d->diagnostics.items[i].line == 7 && has(S(&d->diagnostics.items[i].message), "now \\bibliography")) renamed = true;
        CHECK(renamed);  // ...with a note

        MepmlRenderedLines toc = {NULL, 0, 0};
        mepml_render_toc(d, 80, &toc);
        CHECK(toc.len == 3 && streq(S(&toc.items[0].text), "Contents"));
        CHECK(streq(S(&toc.items[1].text), "  One bold") && toc.items[1].target_line == 0);
        CHECK(streq(S(&toc.items[2].text), "    Two") && toc.items[2].target_line == 1 && toc.items[2].spans.items[0].heading_level == 2);
        mepml_rendered_lines_free(&toc);

        MepmlRenderedLines bib = {NULL, 0, 0};
        mepml_render_bibliography(d, 80, &bib);
        CHECK(streq(S(&bib.items[0].text), "References"));
        CHECK(streq(S(&bib.items[1].text), "  [1] Alan Turing (1936)."));  // first cited first
        CHECK(starts(S(&bib.items[2].text), "  [2] Ada Lovelace (1843). Notes on the Analytical Engine, Taylor."));
        bool italic = false;
        for (size_t i = 0; i < bib.items[2].spans.len; ++i) {
            const MepmlRenderedSpan *sp = &bib.items[2].spans.items[i];
            if ((sp->style & MEPML_STYLE_ITALIC) &&
                sv_eq_cstr(sv_sub(str_view(&bib.items[2].text), (size_t)sp->col_start, (size_t)(sp->col_end - sp->col_start)),
                           "Notes on the Analytical Engine"))
                italic = true;
        }
        CHECK(italic);  // the title, and only the title, is italic
        // Narrow: wrapped with a hanging indent under the entry's text.
        MepmlRenderedLines narrow = {NULL, 0, 0};
        mepml_render_bibliography(d, 30, &narrow);
        CHECK(narrow.len > bib.len);
        for (size_t i = 0; i < narrow.len; ++i) CHECK(narrow.items[i].text.len <= 30);
        CHECK(starts(S(&narrow.items[3].text), "      "));
        mepml_rendered_lines_free(&narrow);
        mepml_rendered_lines_free(&bib);
        MepmlBibEntryParts e = {STR_INIT, STR_INIT, STR_INIT};
        mepml_bib_entry(mepml_document_citation(d, SV_LIT("b")), &e);
        CHECK(streq(S(&e.lead), "Alan Turing (1936).") && e.title.len == 0 && e.rest.len == 0);
        mepml_bib_entry_parts_free(&e);
        const char *html = to_html(d);
        // The entry, and its fields as data-bib-* attributes (so an HTML
        // import can rebuild the @citation).
        CHECK(has(html, "<li id=\"cite-a\" data-key=\"a\""));
        CHECK(has(html, "data-bib-journal=\"Taylor\""));
        CHECK(has(html, ">Ada Lovelace (1843). <em>Notes on the Analytical Engine</em>, Taylor.</li>"));
    }

    // --- Highlight positions across lines for a multi-line inline construct.
    {
        const MepmlDocument *d = parse(LN("some \\fs{24}{font size", "24} text"));
        const MepmlSpans *spans = highlight(d);
        CHECK(HasSpan(spans, 0, 5, 13, 0, true));   // "\fs{24}{"
        CHECK(HasSpan(spans, 0, 13, 22, 0, false)); // "font size"
        CHECK(HasSpan(spans, 1, 0, 2, 0, false));   // "24"
        CHECK(HasSpan(spans, 1, 2, 3, 0, true));    // "}"
        bool sized = false;
        for (size_t i = 0; i < spans->len; ++i)
            if (spans->items[i].line == 1 && spans->items[i].col_start == 0 && spans->items[i].font_size == 24.0f) sized = true;
        CHECK(sized);
    }

    // --- Imports: expansion, bibtex from an imported file, cycles, missing.
    {
        Files files = {NULL, 0, 0};
        files_add(&files, "/d/refs.bib", LN("@book{b1,", "  author = {Ada Lovelace and Charles Babbage},", "  year = {1843}", "}"));
        files_add(&files, "/d/loop.mepml", LN("@import{main.mepml}"));
        const MepmlReader read = files_reader(&files);
        const MepmlDocument *d = parse_imports("/d/main.mepml",
                                               VW("@import{refs.bib}", "@import{./missing.mepml}", "@import{loop.mepml}", "See \\citep{b1}."), &read);
        CHECK(mepml_document_citation(d, SV_LIT("b1")) && streq(cite_label(d, "b1", true), "(Lovelace and Babbage, 1843)"));
        int missing = 0, cycle = 0;
        for (size_t i = 0; i < d->diagnostics.len; ++i) {
            const MepmlDiagnostic *dg = &d->diagnostics.items[i];
            if (has(S(&dg->message), "cannot read") && dg->line == 1) ++missing;
            if (has(S(&dg->message), "circular") && dg->line == 2) ++cycle;
            CHECK(!has(S(&dg->message), "unknown citation"));
        }
        // The cycle closes inside loop.mepml, and is reported on the line
        // here that leads into it ("in loop.mepml: circular import ...").
        CHECK(missing == 1 && cycle == 1);
        CHECK(streq(resolve_path("/a/b/c.mepml", "./x/y.png"), "/a/b/x/y.png"));
        files_free(&files);
    }

    // --- Code from a file: include=, lines=, region=, dedent.
    {
        const StrList *fit = list_c(LN("import numpy as np", "",      "# region model",          "class Model:",
                                       "    def fit(self, x):", "        return np.mean(x)", "# endregion", "",
                                       "print('done')"));
        Files files = {NULL, 0, 0};
        files_add(&files, "/d/src/fit.py", NULL, 0);
        for (size_t i = 0; i < fit->len; ++i) strlist_push(files_get(&files, "/d/src/fit.py"), str_view(&fit->items[i]));
        const MepmlReader read = files_reader(&files);
        const StrList *src = list_c(LN("```{python, include=\"src/fit.py\"}",
                                       "```",
                                       "",
                                       "```{python, include=\"src/fit.py\", lines=\"5-6\", dedent}",
                                       "```",
                                       "",
                                       "```{python, include=\"src/fit.py\", region=model, lines=2-3}",
                                       "```",
                                       "",
                                       "```{python, include=\"src/fit.py\", lines=\"40-\"}",
                                       "```",
                                       "",
                                       "```{python, include=\"nope.py\"}",
                                       "```",
                                       "",
                                       "```{python, include=\"src/fit.py\", region=nothing}",
                                       "```",
                                       "",
                                       "```{python, include=\"src/fit.py\"}",
                                       "x = 1",
                                       "```"));
        // mepml_parse alone knows the block includes something but not what.
        const MepmlDocument *plain = parse_l(src);
        CHECK(mepml_uses_files(plain));
        CHECK(!mepml_uses_files(parse(LN("```python", "x = 1", "```"))));
        CHECK(plain->blocks.items[0].kind == MEPML_BLOCK_CODE && plain->blocks.items[0].code.len == 0 && plain->blocks.items[0].include.len == 0);
        CHECK(streq(S(&include_of(&plain->blocks.items[0])->path), "src/fit.py") && include_of(&plain->blocks.items[0])->lines.len == 0);
        CHECK(streq(S(&include_of(&plain->blocks.items[1])->lines), "5-6") && include_of(&plain->blocks.items[1])->dedent);
        CHECK(streq(S(&include_of(&plain->blocks.items[2])->region), "model") && streq(S(&include_of(&plain->blocks.items[2])->lines), "2-3"));
        const MepmlDocument *d = parse_imports("/d/main.mepml", views_l(src), src->len, &read);
        ARRAY(const MepmlBlock *) code = ARRAY_INIT;
        for (size_t i = 0; i < d->blocks.len; ++i)
            if (d->blocks.items[i].kind == MEPML_BLOCK_CODE) array_push(&code, &d->blocks.items[i]);
        CHECK(code.len == 7);
        Str whole_s = STR_INIT;
        for (size_t k = 0; k < fit->len; ++k) {
            if (k) str_push(&whole_s, '\n');
            str_append(&whole_s, str_view(&fit->items[k]));
        }
        const char *whole = kstr(&whole_s);
        const MepmlBlock *const *c = code.items;
        CHECK(streq(S(&c[0]->code), whole) && streq(S(&c[0]->include), "/d/src/fit.py"));
        CHECK(c[0]->include_first == 1 && c[0]->include_last == 9);
        CHECK(c[0]->code_line_end < c[0]->code_line_start);  // (the fences still hold nothing)
        CHECK(streq(S(&c[1]->code), "def fit(self, x):\n    return np.mean(x)"));
        CHECK(c[1]->include_first == 5 && c[1]->include_last == 6);
        CHECK(streq(S(&c[2]->code), "    def fit(self, x):\n        return np.mean(x)"));
        CHECK(c[2]->include_first == 5 && c[2]->include_last == 6);
        CHECK(c[3]->code.len == 0 && c[3]->include.len == 0);
        CHECK(c[4]->code.len == 0 && c[5]->code.len == 0);
        // The lines written in the block are its code (the file's fill
        // empty fences); a note says they differ from the file's.
        CHECK(streq(S(&c[6]->code), "x = 1") && streq(S(&c[6]->include_code), whole) && streq(S(&c[6]->include), "/d/src/fit.py"));
        CHECK(streq(S(&c[1]->include_indent), "    ") && c[0]->include_indent.len == 0);
        array_free(&code);
        int beyond = 0, missing = 0, no_region = 0, differs = 0, errors = 0;
        for (size_t i = 0; i < d->diagnostics.len; ++i) {
            const MepmlDiagnostic *dg = &d->diagnostics.items[i];
            const char *msg = S(&dg->message);
            if (dg->severity == MEPML_SEVERITY_ERROR) ++errors;
            if (streq(msg, "include src/fit.py has 9 lines; lines=40- is beyond it") && dg->line == 9) ++beyond;
            if (streq(msg, "cannot read include nope.py") && dg->line == 12) ++missing;
            if (streq(msg, "include src/fit.py has no region nothing") && dg->line == 15) ++no_region;
            if (starts(msg, "the block's lines differ from src/fit.py (lines 1-9)") && dg->line == 18 && dg->severity == MEPML_SEVERITY_INFO)
                ++differs;
        }
        CHECK(beyond == 1 && missing == 1 && no_region == 1 && differs == 1 && errors == 3);

        // Keeping the blocks and the file together (what mep does around
        // open, reload and save).
        {
            StrList *doc_lines = list_copy(src);
            MepmlSynced synced = {NULL, 0, 0};
            StrList notes = STRLIST_INIT;
            MepmlLineEdits edits = {NULL, 0, 0};
            // Empty fences take the file's lines; the block with its own
            // keeps them; the ones that failed have nothing to take.
            sync_edits(d, doc_lines, &synced, &notes, &edits);
            CHECK(edits.len == 3 && notes.len == 0);
            CHECK(edits.items[0].row == 7 && edits.items[0].row_end == 7 && edits.items[0].lines.len == 2);  // (last row first)
            CHECK(edits.items[2].row == 1 && edits.items[2].row_end == 1 && lists_eq(&edits.items[2].lines, fit));
            for (size_t i = 0; i < edits.len; ++i)
                lines_splice(doc_lines, (size_t)edits.items[i].row, (size_t)edits.items[i].row_end, &edits.items[i].lines);
            CHECK(doc_lines->len == src->len + 9 + 2 + 2);
            CHECK(streq(S(&doc_lines->items[1]), "import numpy as np") && streq(S(&doc_lines->items[10]), "```"));
            CHECK(synced.len == 4);  // (the two whole-file blocks: one key each)
            {
                Str key6 = str_from(V(include_key(&d->blocks.items[6])));
                str_append(&key6, SV_LIT("\n1"));
                CHECK(streq(include_key_at(d, 0), include_key(&d->blocks.items[0])) && streq(include_key_at(d, 6), kstr(&key6)));
            }
            // Parsed again, the blocks hold the file's lines: nothing to do.
            const MepmlDocument *d2 = parse_imports("/d/main.mepml", views_l(doc_lines), doc_lines->len, &read);
            sync_edits(d2, doc_lines, &synced, &notes, &edits);
            CHECK(edits.len == 0 && notes.len == 0);
            const StrList *fit_lines = block_lines(&d2->blocks.items[0], doc_lines);
            CHECK(lists_eq(fit_lines, fit));
            // The file changes under an unedited block: the block follows.
            str_set(&files_get(&files, "/d/src/fit.py")->items[8], SV_LIT("print('changed')"));
            const MepmlDocument *d3 = parse_imports("/d/main.mepml", views_l(doc_lines), doc_lines->len, &read);
            sync_edits(d3, doc_lines, &synced, &notes, &edits);
            CHECK(edits.len == 1 && edits.items[0].row == 1 && edits.items[0].row_end == 10 &&
                  streq(S(&edits.items[0].lines.items[8]), "print('changed')"));
            // (the last block, with its own `x = 1`, is the edited one: noted first)
            CHECK(notes.len == 2 && streq(S(&notes.items[1]), "block updated from src/fit.py") && has(S(&notes.items[0]), "changed on disk"));
            // ... and under an edited one: the block keeps its lines, noted.
            strlist_free(&notes);
            str_set(&doc_lines->items[9], SV_LIT("print('mine')"));
            str_set(&files_get(&files, "/d/src/fit.py")->items[8], SV_LIT("print('theirs')"));
            const MepmlDocument *d4 = parse_imports("/d/main.mepml", views_l(doc_lines), doc_lines->len, &read);
            sync_edits(d4, doc_lines, &synced, &notes, &edits);
            CHECK(edits.len == 0 && notes.len == 2 && has(S(&notes.items[1]), "changed on disk"));
            // A dedented block whose lines are all indented: the indentation
            // they share is the file's to put back, not part of the code.
            {
                const StrList *dd = list_c(LN("```{python, include=\"src/fit.py\", lines=\"5-6\", dedent}", "  def fit(self, x):", "      return x", "```"));
                const MepmlDocument *d5 = parse_imports("/d/main.mepml", views_l(dd), dd->len, &read);
                const StrList *own = include_own_lines(&d5->blocks.items[0], dd);
                CHECK(own->len == 2 && streq(S(&own->items[0]), "def fit(self, x):") && streq(S(&own->items[1]), "    return x"));
                CHECK(streq(S(&block_lines(&d5->blocks.items[0], dd)->items[0]), "  def fit(self, x):"));
            }
            // Written back: the block's lines over the file's, indented as
            // the file had them.
            StrList *file = list_copy(files_get(&files, "/d/src/fit.py"));
            const StrList *bl = block_lines(&d4->blocks.items[0], doc_lines);
            mepml_include_write_back(&d4->blocks.items[0], views_l(bl), bl->len, file);
            CHECK(file->len == 9 && streq(S(&file->items[8]), "print('mine')"));
            // The dedented method, with one line more, goes back under its
            // class; its `lines=` then covers one more line.
            const MepmlBlock *method = NULL;
            for (size_t i = 0; i < d4->blocks.len; ++i) {
                const MepmlBlock *b = &d4->blocks.items[i];
                if (b->kind == MEPML_BLOCK_CODE && streq(S(&include_of(b)->lines), "5-6")) method = b;
            }
            CHECK(method && streq(S(&method->include_indent), "    "));
            mepml_include_write_back(method, VW("def fit(self, x):", "    y = np.mean(x)", "", "    return y"), file);
            CHECK(file->len == 11 && streq(S(&file->items[4]), "    def fit(self, x):") && streq(S(&file->items[5]), "        y = np.mean(x)") &&
                  file->items[6].len == 0 && streq(S(&file->items[7]), "        return y"));
            CHECK(streq(include_lines_option("5-6", 4), "5-8") && include_lines_option("5-6", 2)[0] == '\0');
            CHECK(include_lines_option("5", 1)[0] == '\0' && streq(include_lines_option("5", 3), "5-7") && streq(include_lines_option("5-7", 1), "5"));
            CHECK(streq(include_lines_option("-6", 8), "-8") && include_lines_option("-6", 6)[0] == '\0');
            CHECK(include_lines_option("5-", 40)[0] == '\0' && include_lines_option("", 3)[0] == '\0' && streq(include_lines_option("4:5", 3), "4:6"));
            CHECK(streq(fence_with_option("```{python, include=\"src/fit.py\", lines=\"5-6\", dedent}", "lines", "5-8"),
                        "```{python, include=\"src/fit.py\", lines=\"5-8\", dedent}"));
            CHECK(streq(fence_with_option("```{python, include=\"src/fit.py\", Lines = 5-6}", "lines", "5-8"),
                        "```{python, include=\"src/fit.py\", Lines = 5-8}"));
            CHECK(streq(fence_with_option("```{python, include=\"lines.py\", outlines=1}", "lines", "2"),
                        "```{python, include=\"lines.py\", outlines=1}"));
            mepml_line_edits_free(&edits);
            strlist_free(&notes);
            mepml_synced_free(&synced);
        }
        // The fence is what the diagnostic underlines.
        for (size_t i = 0; i < d->diagnostics.len; ++i) {
            const MepmlDiagnostic *dg = &d->diagnostics.items[i];
            if (dg->line == 12) CHECK(dg->col_start == 0 && dg->col_end == (int)src->items[12].len);
        }

        // The selection on its own: open ranges, `:`, nested and unclosed
        // regions, a region's blank edges.
        int first = 0, last = 0;
        Str err = STR_INIT;
        MepmlIncludeSpec s = {STR_INIT, STR_INIT, STR_INIT, false};
        str_set(&s.path, SV_LIT("x"));
        str_set(&s.lines, SV_LIT("-2"));
        CHECK(select_include(fit, &s, &first, &last, &err) && first == 0 && last == 1);
        str_set(&s.lines, SV_LIT("8-"));
        CHECK(select_include(fit, &s, &first, &last, &err) && first == 7 && last == 8);
        str_set(&s.lines, SV_LIT("4:5"));
        CHECK(select_include(fit, &s, &first, &last, &err) && first == 3 && last == 4);
        str_set(&s.lines, SV_LIT("9"));
        CHECK(select_include(fit, &s, &first, &last, &err) && first == 8 && last == 8);
        str_set(&s.lines, SV_LIT("10"));
        CHECK(!select_include(fit, &s, &first, &last, &err) && has(S(&err), "beyond"));
        str_set(&s.lines, SV_LIT("b-c"));
        CHECK(!select_include(fit, &s, &first, &last, &err) && has(S(&err), "not a line"));
        str_clear(&s.lines);
        str_set(&s.region, SV_LIT("model"));
        CHECK(select_include(fit, &s, &first, &last, &err) && first == 3 && last == 5);
        const StrList *nested = list_c(LN("// region outer", "", "a", "/* region inner */", "b", "/* endregion */", "c", "", "// end region outer",
                                          "d", "-- region tail", "e"));
        str_set(&s.region, SV_LIT("outer"));
        CHECK(select_include(nested, &s, &first, &last, &err) && first == 2 && last == 6);
        str_set(&s.region, SV_LIT("inner"));
        CHECK(select_include(nested, &s, &first, &last, &err) && first == 4 && last == 4);
        str_set(&s.region, SV_LIT("tail"));  // (unclosed: to the end of the file)
        CHECK(select_include(nested, &s, &first, &last, &err) && first == 11 && last == 11);
        str_set(&s.region, SV_LIT("outer"));
        str_set(&s.lines, SV_LIT("2-9"));
        CHECK(!select_include(nested, &s, &first, &last, &err) && streq(S(&err), "region outer has 5 lines; lines=2-9 is beyond it"));
        CHECK(streq(resolve_path("/a/b/c.mepml", "/abs"), "/abs"));
        mepml_include_spec_free(&s);
        str_free(&err);
        files_free(&files);
    }

    // --- Colors.
    {
        uint32_t rgb = 0;
        CHECK(mepml_parse_color(SV_LIT("red"), &rgb) && rgb == 0xe06c75);
        CHECK(mepml_parse_color(SV_LIT("#0f0"), &rgb) && rgb == 0x00ff00);
        CHECK(mepml_parse_color(SV_LIT("#123456"), &rgb) && rgb == 0x123456);
        CHECK(!mepml_parse_color(SV_LIT("notacolor"), &rgb));
    }

    // --- User commands: \define, calls, \when/\otherwise, \raw.
    {
        const StrList *src = list_c(LN("\\define(box(title, body),",       // 0
                                       "\\when(html, <b>#title</b>: #body)",  // 1
                                       "\\otherwise(#{title}!: #body)",     // 2
                                       ")",                                 // 3
                                       "",                                  // 4
                                       "\\define(today, 29 September 2026)",  // 5
                                       "",                                  // 6
                                       "\\box(Note, one, two, three)",      // 7  a block of its own
                                       "",                                  // 8
                                       "Written \\today() by \\who(me) \\raw(html, <kbd>k</kbd>).",  // 9
                                       "\\raw(tex|pdf,",                    // 10
                                       "\\newpage",                         // 11
                                       ")",                                 // 12
                                       "\\box(only)"));                     // 13
        const MepmlDocument *d = parse_l(src);
        CHECK(d->blocks.len == 6);
        CHECK(d->blocks.items[0].kind == MEPML_BLOCK_DEFINE && streq(S(&d->blocks.items[0].keyword), "box") && d->blocks.items[0].line_end == 3);
        CHECK(lines_eq(&d->blocks.items[0].field_order, LN("title", "body")));
        CHECK(streq(S(&d->blocks.items[0].code), "\\when(html, <b>#title</b>: #body)\n\\otherwise(#{title}!: #body)"));
        CHECK(d->blocks.items[0].code_line_start == 1 && d->blocks.items[0].code_line_end == 2);
        const MepmlUserCommand *today_cmd = mepml_commands_get(&d->commands, SV_LIT("today"));
        if (d->commands.len == 2 && !today_cmd) abort();  // (std::map::at)
        CHECK(d->commands.len == 2 && today_cmd->params.len == 0 && streq(S(&today_cmd->body), "29 September 2026"));
        CHECK(d->blocks.items[2].kind == MEPML_BLOCK_COMMAND && streq(S(&d->blocks.items[2].keyword), "box") &&
              streq(S(&d->blocks.items[2].value), "Note, one, two, three"));
        // A paragraph holds inline calls and raw text.
        const MepmlBlock *para = &d->blocks.items[3];
        CHECK(para->kind == MEPML_BLOCK_PARAGRAPH);
        const MepmlInline *today = FindKind(&para->inlines, MEPML_INLINE_COMMAND);
        CHECK(today && streq(S(&today->arg), "today") && today->text.len == 0);
        const MepmlInline *raw = FindKind(&para->inlines, MEPML_INLINE_RAW);
        CHECK(raw && streq(S(&raw->arg), "html") && streq(S(&raw->text), "<kbd>k</kbd>"));
        CHECK(d->blocks.items[4].kind == MEPML_BLOCK_RAW && streq(S(&d->blocks.items[4].lang), "tex|pdf") &&
              streq(S(&d->blocks.items[4].code), "\\newpage"));
        // An unknown command and a missing argument are flagged; \today() is fine.
        int unknown = 0, missing = 0;
        for (size_t i = 0; i < d->diagnostics.len; ++i) {
            const MepmlDiagnostic *g = &d->diagnostics.items[i];
            unknown += starts(S(&g->message), "unknown command \\who") && g->line == 9;
            missing += starts(S(&g->message), "missing argument: \\box") && g->line == 13;
        }
        CHECK(unknown == 1 && missing == 1 && d->diagnostics.len == 2);
        // Highlighting: the call's name is a directive; the define's body code.
        const MepmlSpans *spans = highlight(d);
        CHECK(HasSpan(spans, 7, 0, 5, MEPML_STYLE_DIRECTIVE, false));
        CHECK(HasSpan(spans, 1, 0, 33, MEPML_STYLE_CODE, false));

        // Expansion, per export.
        const StrList *html = expand(views_l(src), src->len, &d->commands, VW("html"), NULL);
        CHECK(lines_eq(html, LN("", "", "<b>Note</b>: one, two, three", "",
                                "Written 29 September 2026 by \\who(me) \\raw(html, <kbd>k</kbd>).", "<b>only</b>:")));
        const StrList *pdf = expand(views_l(src), src->len, &d->commands, VW("pdf", "tex", "latex"), NULL);
        CHECK(lines_eq(pdf, LN("", "", "Note!: one, two, three", "", "Written 29 September 2026 by \\who(me).", "\\raw(tex|pdf,",
                               "\\newpage", ")", "only!:")));
        // Formats: lists, `|`, negation, `*`.
        CHECK(formats_match("html tex", VW("tex", "latex")) && formats_match("html|slides", VW("html", "slides")));
        CHECK(!formats_match("!html", VW("html")) && formats_match("!html", VW("md")) && formats_match("*", VW("docx")));
        CHECK(!formats_match("", VW("html")) && !formats_match("beamer", VW("tex", "latex")));
        // Parameters: #name, #{name}, #1; ## is #; a colour is not a parameter.
        const StrList *p = list_c(LN("\\define(c(x), ## #x #{x}y #1 #1a #2c7fb8 #nope)", "\\c(v)"));
        CHECK(lines_eq(expand(views_l(p), p->len, &parse_l(p)->commands, VW("html"), NULL), LN("# v vy v #1a #2c7fb8 #nope")));
        // Commands call commands; one calling itself stops, with a message.
        const StrList *nest = list_c(LN("\\define(a(x), [\\b(#x)])", "\\define(b(y), <#y>)", "\\a(z)", "", "\\define(loop, \\loop())", "\\loop()"));
        StrList *errors = new_list();
        const StrList *out = expand(views_l(nest), nest->len, &parse_l(nest)->commands, VW("md"), errors);
        CHECK(out->len >= 1 && streq(S(&out->items[0]), "[<z>]"));
        CHECK(errors->len == 1 && has(S(&errors->items[0]), "64 deep"));
        // Code, maths and verbatim are left alone.
        const StrList *lit = list_c(LN("\\define(x, X)", "`\\x()` $\\x()$ \\x()", "```", "\\x()", "```"));
        CHECK(lines_eq(expand(views_l(lit), lit->len, &parse_l(lit)->commands, VW("md"), NULL), LN("`\\x()` $\\x()$ X", "```", "\\x()", "```")));
        // mepml_parse_for_export picks up commands from an import.
        Files files = {NULL, 0, 0};
        files_add(&files, "/d/defs.mepml", LN("\\define(hi(n), Hello, #n.)"));
        const MepmlReader read = files_reader(&files);
        MepmlDocument *ex = keep(xcalloc(sizeof *ex), doc_free_v);
        mepml_document_init(ex);
        mepml_parse_for_export(SV_LIT("/d/m.mepml"), VW("//? Import: defs.mepml", "", "\\hi(you)"), &read, VW("html"), ex);
        CHECK(lines_eq(&ex->export_tags, LN("html")));
        bool hello = false;
        for (size_t i = 0; i < ex->blocks.len; ++i)
            hello = hello || (ex->blocks.items[i].kind == MEPML_BLOCK_PARAGRAPH && streq(plain_text(&ex->blocks.items[i].inlines), "Hello, you."));
        CHECK(hello);
        files_free(&files);
        // Built-in names cannot be redefined.
        CHECK(parse(LN("\\define(image(p), x)"))->commands.len == 0);
    }

    // --- The reference file parses without surprises.
    {
        StrList *src = new_list();
        CHECK(ReadFile(MEPML_REFERENCE_FILE, src));
        // Its options and citations live in the files its header imports
        // (opts.mepml, refs.mepml, beside it).
        const MepmlReader disk = {disk_read, NULL};
        const MepmlDocument *d = parse_imports(MEPML_REFERENCE_FILE, views_l(src), src->len, &disk);
        CHECK(streq(S(&d->title), "A Test Document"));
        CHECK(find_option(d, "asdf") && find_option(d, "asdf")->value.kind == MEPML_VALUE_INT);
        CHECK(find_option(d, "fdsa") && find_option(d, "fdsa")->value.kind == MEPML_VALUE_DOUBLE);
        CHECK(find_option(d, "qwer") && find_option(d, "qwer")->value.kind == MEPML_VALUE_STRING);
        // opts.mepml's content comes right after the header line naming it.
        for (size_t i = 0; i + 1 < d->blocks.len; ++i) {
            if (d->blocks.items[i].kind == MEPML_BLOCK_META && streq(S(&d->blocks.items[i].value), "opts.mepml")) {
                CHECK(has(S(&d->blocks.items[i + 1].origin), "opts.mepml"));
                break;
            }
        }
        int count[64] = {0};
        for (size_t i = 0; i < d->blocks.len; ++i) ++count[d->blocks.items[i].kind];
        CHECK(count[MEPML_BLOCK_HEADING] >= 4);
        CHECK(count[MEPML_BLOCK_CODE] >= 4);
        CHECK(count[MEPML_BLOCK_IMAGE] == 3);
        // (Its video is a Python block's file= result: a `// \video(orbit.mp4)` line.)
        bool orbit = false;
        for (size_t i = 0; i < d->blocks.len; ++i) {
            const MepmlBlock *b = &d->blocks.items[i];
            for (size_t k = 0; k < b->result_images.len; ++k)
                if (b->kind == MEPML_BLOCK_CODE && streq(S(&b->result_images.items[k].text), "orbit.mp4") &&
                    mepml_is_video_path(str_view(&b->result_images.items[k].text)))
                    orbit = true;
        }
        CHECK(orbit);
        CHECK(count[MEPML_BLOCK_TABLE] == 4);  // two typed, one GFM, one printed by a block
        CHECK(count[MEPML_BLOCK_MATH_BLOCK] == 3);
        CHECK(count[MEPML_BLOCK_BOX_BEGIN] == 9 && count[MEPML_BLOCK_BOX_END] == 6);  // (the last two: the style sheets' remark and axiom)
        CHECK(d->styles.len == 1 && streq(S(&d->styles.items[0].path), "test.mepss"));
        CHECK(count[MEPML_BLOCK_CITATION] == 2);
        CHECK(count[MEPML_BLOCK_CALLOUT] >= 3);
        CHECK(count[MEPML_BLOCK_LIST] >= 1);
        CHECK(count[MEPML_BLOCK_BIBLIOGRAPHY] == 1);
        CHECK(count[MEPML_BLOCK_ABSTRACT] == 1);
        CHECK(count[MEPML_BLOCK_SLIDE_BEGIN] == 2 && count[MEPML_BLOCK_SLIDE_END] == 2);
        CHECK(count[MEPML_BLOCK_DEFINE] >= 1 && count[MEPML_BLOCK_RAW] >= 1 && count[MEPML_BLOCK_COMMAND] >= 1);
        CHECK(d->footnote_count == 1);
        CHECK(d->cite_order.len == 2);
        // Every inline kind appears somewhere.
        int kinds[64] = {0};
        for (size_t i = 0; i < d->blocks.len; ++i) {
            const MepmlBlock *b = &d->blocks.items[i];
            walk_kinds(&b->inlines, kinds);
            for (size_t k = 0; k < b->items.len; ++k) walk_kinds(&b->items.items[k].content, kinds);
        }
        const MepmlInlineKind wanted[] = {
            MEPML_INLINE_BOLD,      MEPML_INLINE_ITALIC,    MEPML_INLINE_UNDERLINE, MEPML_INLINE_SUPERSCRIPT,
            MEPML_INLINE_SUBSCRIPT, MEPML_INLINE_SMALL,     MEPML_INLINE_BIG,       MEPML_INLINE_MONO,
            MEPML_INLINE_HIGHLIGHT, MEPML_INLINE_STRIKE,    MEPML_INLINE_INSERT,    MEPML_INLINE_DELETE,
            MEPML_INLINE_VERBATIM,  MEPML_INLINE_LINK,      MEPML_INLINE_FONT,      MEPML_INLINE_FONT_SIZE,
            MEPML_INLINE_COLOR,     MEPML_INLINE_FOOTNOTE,  MEPML_INLINE_CITE,      MEPML_INLINE_CITEP,
            MEPML_INLINE_MATH,      MEPML_INLINE_COMMENT,   MEPML_INLINE_RAW,       MEPML_INLINE_COMMAND,
            MEPML_INLINE_CLASS};
        for (size_t i = 0; i < sizeof wanted / sizeof wanted[0]; ++i) {
            const MepmlInlineKind k = wanted[i];
            if (!kinds[k]) fprintf(stderr, "reference file lacks inline kind %d\n", (int)k);
            CHECK(kinds[k] > 0);
        }
        // Nothing is wrong with it; refs.mepml, imported by the header and
        // again in the body, is included once (a note on the second).
        for (size_t i = 0; i < d->diagnostics.len; ++i) {
            const MepmlDiagnostic *dg = &d->diagnostics.items[i];
            if (dg->severity == MEPML_SEVERITY_INFO) continue;
            fprintf(stderr, "diag %d: %s\n", dg->line + 1, S(&dg->message));
            CHECK(false);
        }
        const char *html = to_html(d);
        CHECK(has(html, "<title>A Test Document</title>"));
        CHECK(has(html, "<sub>subscript</sub>"));
        // A callout is a comment (no export writes it); a note for the reader is a box.
        CHECK(!has(html, "class=\"callout") && !has(html, "this doesnt need to be a mepml file"));
        CHECK(has(html, "data-kind=\"note\"") && has(html, "data-kind=\"warning\""));
    }

    // --- Header imports: `//? Import: file` inherits the file's header and
    // includes its content, in the order the header lists them.
    {
        Files files = {NULL, 0, 0};
        files_add(&files, "/d/a.mepml", LN("//? Option: shared=2", "//? Option: only_a=3", "//? Title: From A", "//? Author: Ada", "Content of a."));
        files_add(&files, "/d/b.mepml", LN("//? Import: c.mepml", "Content of b."));
        files_add(&files, "/d/c.mepml", LN("//? Option: from_c=\"deep\"", "Content of c."));
        files_add(&files, "/d/loop.mepml", LN("//? Import: main.mepml", "Loops."));
        const MepmlReader read = files_reader(&files);
        const StrList *main_src = list_c(LN("//? Option: shared=1", "//? Import: a.mepml", "//? Import: b.mepml", "", "Own content."));
        const MepmlDocument *d = parse_imports("/d/main.mepml", views_l(main_src), main_src->len, &read);
        CHECK(d->diagnostics.len == 0);
        // This document's option wins; the rest are inherited, nested ones too.
        CHECK(find_option(d, "shared")->value.i == 1);
        CHECK(find_option(d, "only_a")->value.i == 3);
        CHECK(find_option(d, "from_c") && streq(S(&find_option(d, "from_c")->value.s), "deep"));
        // No title of its own: the import's; other keys fill gaps.
        CHECK(streq(S(&d->title), "From A"));
        bool author = false;
        for (size_t i = 0; i < d->meta.len; ++i)
            author = author || (streq(S(&d->meta.items[i].name), "Author") && streq(S(&d->meta.items[i].value), "Ada"));
        CHECK(author);
        // Content in header order (a, then b with c inside it), then its own.
        const StrList *paras = paragraphs(d);
        CHECK(paras->len == 4);
        CHECK(streq(S(&paras->items[0]), "Content of a.") && streq(S(&paras->items[1]), "Content of c.") &&
              streq(S(&paras->items[2]), "Content of b.") && streq(S(&paras->items[3]), "Own content."));
        // Its own title stays.
        StrList *titled = list_copy(main_src);
        {
            Str t = str_from(SV_LIT("//? Title: Mine"));
            array_insert(titled, 0, t);
        }
        CHECK(streq(S(&parse_imports("/d/main.mepml", views_l(titled), titled->len, &read)->title), "Mine"));
        // Imported twice: included once, with a note.
        const MepmlDocument *twice = parse_imports("/d/main.mepml", VW("//? Import: a.mepml", "@import{a.mepml}"), &read);
        CHECK(paragraphs(twice)->len == 1);
        CHECK(twice->diagnostics.len == 1 && twice->diagnostics.items[0].severity == MEPML_SEVERITY_INFO && twice->diagnostics.items[0].line == 1);
        // Missing, circular, empty.
        const MepmlDocument *bad = parse_imports("/d/main.mepml", VW("//? Import: nope.mepml", "//? Import: loop.mepml", "//? Import:"), &read);
        CHECK(bad->diagnostics.len == 3);
        CHECK(parse(LN("//? Import:"))->diagnostics.len == 1);
        files_free(&files);
    }

    // --- results=html: the results' kind rides on the opening marker.
    {
        const MepmlDocument *d = parse(LN("```{python, results=html}", "print('<b>x</b>')", "```", "// result_begin: html", "// <b>x</b>",
                                          "// result_end", "", "```r", "1", "```", "// result_begin:", "// [1] 1", "// result_end"));
        CHECK(d->diagnostics.len == 0);
        CHECK(d->blocks.items[0].kind == MEPML_BLOCK_CODE && streq(S(&d->blocks.items[0].result_format), "html"));
        CHECK(d->blocks.items[0].result_lines.len == 1 && streq(S(&d->blocks.items[0].result_lines.items[0]), "<b>x</b>"));
        CHECK(streq(result_format_for(&d->blocks.items[0]), "html"));
        CHECK(d->blocks.items[1].result_format.len == 0 && result_format_for(&d->blocks.items[1])[0] == '\0');
        CHECK(streq(S(&format_results("<p>a</p>", "html")->items[0]), "// result_begin: html"));
        CHECK(streq(S(&format_results("a", "")->items[0]), "// result_begin:"));
        // A terminal's final screen: another results kind on the marker.
        const MepmlDocument *t = parse(LN("```exec", "top", "```", "// result_begin: terminal", "// load 0.5", "// result_end"));
        CHECK(t->diagnostics.len == 0 && streq(S(&t->blocks.items[0].result_format), "terminal") && t->blocks.items[0].result_lines.len == 1);
        // Exported as the page's own markup, not as escaped text.
        const char *html = to_html(d);
        CHECK(has(html, "<div class=\"results results-html\">\n<b>x</b>"));
        CHECK(!has(html, "&lt;b&gt;") || has(html, "<pre class=\"results\">[1] 1</pre>"));
        // A whole document becomes its body (with its head's styles).
        const char *whole = html_result_fragment(
            "<!DOCTYPE html><html><head><title>t</title><style>td{color:red}</style></head><body><table></table></body></html>");
        CHECK(has(whole, "<style>td{color:red}</style>") && has(whole, "<table></table>"));
        CHECK(!has(whole, "<title>") && !has(whole, "<body"));
        CHECK(streq(html_result_fragment("<p>just a fragment</p>"), "<p>just a fragment</p>"));
        // SVG output: results=svg asks for it; a block that prints an SVG
        // image (prolog or not) gets it unasked, unless it asked for text.
        const char *svg = "<?xml version=\"1.0\"?>\n<svg width=\"10\" height=\"10\">\n<circle r=\"4\"/>\n</svg>\n";
        CHECK(streq(result_format_for(&parse(LN("```{r, results=svg}", "x", "```"))->blocks.items[0]), "html"));
        CHECK(streq(result_format_for_output(&parse(LN("```cpp", "x", "```"))->blocks.items[0], svg), "html"));
        CHECK(streq(result_format_for_output(&parse(LN("```{cpp, results=\"output\"}", "x", "```"))->blocks.items[0], svg), "html"));
        CHECK(result_format_for_output(&parse(LN("```{cpp, results=verbatim}", "x", "```"))->blocks.items[0], svg)[0] == '\0');
        CHECK(result_format_for_output(&parse(LN("```cpp", "x", "```"))->blocks.items[0], "<svgx/>")[0] == '\0');
        Str a_svg = str_from(SV_LIT("a\n"));
        str_append_cstr(&a_svg, svg);
        CHECK(result_format_for_output(&parse(LN("```cpp", "x", "```"))->blocks.items[0], kstr(&a_svg))[0] == '\0');
        CHECK(!has(html_result_fragment(svg), "<?xml"));
        CHECK(has(html_result_fragment(svg), "<svg width"));
    }

    // Shared source is expanded depth-first, with a common dependency
    // included once. The key survives a move but changes with the source.
    {
        StrList *src = list_c(LN("```{bash, id=report, use=\"left, right\", cache=yes}", "report", "```",
                                 "```{bash, id=left, use=base}", "left", "```",
                                 "```{bash, id=right, use=base}", "right", "```",
                                 "```{bash, id=base, eval=no}", "base", "```"));
        const RunOut run = resolve(src);
        CHECK(run.error[0] == '\0' && streq(run.code, "base\nleft\nright\nreport"));
        {
            // The first three lines move to the end.
            Str moved[3];
            for (size_t i = 0; i < 3; ++i) moved[i] = src->items[i];
            array_remove_n(src, 0, 3);
            for (size_t i = 0; i < 3; ++i) array_push(src, moved[i]);
        }
        CHECK(streq(resolve(src).key, run.key));
        str_set(&src->items[7], SV_LIT("new base"));
        CHECK(!streq(resolve(src).key, run.key));
        str_set(&src->items[6], SV_LIT("```{bash, id=base, use=report}"));
        CHECK(has(resolve(src).error, "cycle"));
        str_set(&src->items[6], SV_LIT("```{python, id=base}"));
        CHECK(has(resolve(src).error, "language mismatch"));
        str_set(&src->items[6], SV_LIT("```{bash, id=missing}"));
        CHECK(has(resolve(src).error, "unknown code block"));
        str_set(&src->items[6], SV_LIT("```{bash, id=base}"));
        {
            const char *const ins[] = {"```{bash, id=base}", "another base", "```"};
            for (size_t i = 0; i < 3; ++i) {
                Str s = str_from_cstr(ins[i]);
                array_insert(src, i, s);
            }
        }
        CHECK(has(resolve(src).error, "duplicate"));
    }

    printf("mepml_doc_test: all checks passed\n");
    free_kept();
    return 0;
}
