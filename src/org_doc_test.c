// Windowless test for org_doc.c's Todo-panel sync helpers
// (org_todo_list_items / org_todo_list_apply) -- the org side of the
// activity-bar Todo panel's TODO.org backing (mep.activity_todo_load/save,
// kBuiltinActivityBar in builtin_lua.c).
// CHECK(), never assert(): the Release build strips assert() entirely.
#define _POSIX_C_SOURCE 200809L  // setenv/unsetenv

#include "org_doc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

// A document's lines, written inline: `LINES("a", "b")` expands to the
// (array, count) pair; `L("a", "b")` is that document as a Doc.
#define LINES(...) (const char *const[]){__VA_ARGS__}, (sizeof((const char *const[]){__VA_ARGS__}) / sizeof(const char *))
#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

// Every result a helper returns lives until free_results() at the end of
// main, as the C++ temporaries lived until the end of their full
// expression -- so a check can call several helpers on the same line.
typedef struct Owned {
    void *p;
    void (*free_fn)(void *);
} Owned;
typedef ARRAY(Owned) OwnedArray;
static OwnedArray g_owned = ARRAY_INIT;

static void *keep(void *p, void (*free_fn)(void *)) {
    Owned o = {p, free_fn};
    array_push(&g_owned, o);
    return p;
}

static void free_results(void) {
    for (size_t k = g_owned.len; k-- > 0;) {
        g_owned.items[k].free_fn(g_owned.items[k].p);
        free(g_owned.items[k].p);
    }
    array_free(&g_owned);
}

static void *xcalloc1(size_t size) {
    void *p = calloc(1, size);
    if (!p) abort();
    return p;
}

typedef ARRAY(StrView) ViewArray;
typedef ARRAY(OrgDocTableCells) RowArray;

static void free_views(void *p) { array_free((ViewArray *)p); }
static void free_str(void *p) { str_free(p); }
static void free_list(void *p) { strlist_free(p); }
static void free_todo(void *p) { org_todo_items_free(p); }
static void free_clock(void *p) { org_open_clock_free(p); }
static void free_spans(void *p) { org_link_spans_free(p); }
static void free_plan(void *p) { org_table_wrap_plan_free(p); }
static void free_specs(void *p) { org_header_arg_specs_free(p); }
static void free_tangle(void *p) { org_tangle_options_free(p); }
static void free_latex(void *p) { org_latex_fragments_free(p); }
static void free_literal(void *p) { array_free((OrgLiteralSpanArray *)p); }

// --- Documents: a StrView array and its length ------------------------------

typedef struct Doc {
    const StrView *v;
    size_t n;
} Doc;

static Doc doc_of(const char *const *lines, size_t n) {
    ViewArray *v = keep(xcalloc1(sizeof *v), free_views);
    for (size_t k = 0; k < n; k++) array_push(v, sv_from_cstr(lines[k]));
    Doc d = {v->items, n};
    return d;
}
#define L(...) doc_of(LINES(__VA_ARGS__))
#define NO_DOC doc_of(NULL, 0)

static Doc dl(const StrList *l) {
    ViewArray *v = keep(xcalloc1(sizeof *v), free_views);
    for (size_t k = 0; k < l->len; k++) array_push(v, str_view(&l->items[k]));
    Doc d = {v->items, l->len};
    return d;
}

/** @brief Line-for-line equality (std::vector<std::string>::operator==). */
static bool same(Doc a, Doc b) {
    if (a.n != b.n) return false;
    for (size_t k = 0; k < a.n; k++)
        if (!sv_eq(a.v[k], b.v[k])) return false;
    return true;
}

static bool eqs(const Str *s, const char *c) { return sv_eq_cstr(str_view(s), c); }
static bool is(StrView v, const char *c) { return sv_eq_cstr(v, c); }

static StrView keep_str(Str s) {
    Str *p = keep(xcalloc1(sizeof *p), free_str);
    *p = s;
    return str_view(p);
}

static StrList *new_list(void) { return keep(xcalloc1(sizeof(StrList)), free_list); }

/** @brief std::string::compare(pos, len, lit) == 0. */
static bool substr_is(StrView s, size_t pos, size_t len, const char *lit) {
    if (pos > s.len) pos = s.len;  // (std::string would throw; never reached here)
    return sv_eq_cstr(sv_sub(s, pos, len), lit);
}

static bool contains(const StrList *l, const char *c) {
    for (size_t k = 0; k < l->len; k++)
        if (eqs(&l->items[k], c)) return true;
    return false;
}

// --- Todo list ---------------------------------------------------------------

static void todo_item_copy(OrgDocTodoItem *dst, const OrgDocTodoItem *src) {
    org_todo_item_init(dst);
    dst->done = src->done;
    dst->text = str_from(str_view(&src->text));
    dst->line = src->line;
    dst->level = src->level;
    dst->keyword = str_from(str_view(&src->keyword));
}

static OrgDocTodoItemArray *todo_items(Doc d) {
    OrgDocTodoItemArray *items = keep(xcalloc1(sizeof *items), free_todo);
    org_todo_list_items(d.v, d.n, items);
    return items;
}

static const StrList *todo_apply(Doc d, const OrgDocTodoItem *items, size_t n) {
    StrList *out = new_list();
    org_todo_list_apply(d.v, d.n, items, n, out);
    return out;
}
static const StrList *todo_apply_all(Doc d, const OrgDocTodoItemArray *items) {
    return todo_apply(d, items->items, items->len);
}

static const StrList *retitle(Doc d, int line, const char *title) {
    StrList *out = new_list();
    org_todo_list_retitle(d.v, d.n, line, sv_from_cstr(title), out);
    return out;
}

static const StrList *archive(Doc d, int line) {
    StrList *out = new_list();
    org_todo_list_archive(d.v, d.n, line, out);
    return out;
}

static const StrList *move(Doc d, int line, int delta, int *new_line) {
    StrList *out = new_list();
    org_todo_list_move(d.v, d.n, line, delta, new_line, out);
    return out;
}

// --- Clocks ------------------------------------------------------------------

static const OrgDocOpenClock *find_open_clock(Doc d) {
    OrgDocOpenClock *c = keep(xcalloc1(sizeof *c), free_clock);
    org_open_clock_init(c);
    org_find_open_clock(d.v, d.n, c);
    return c;
}

static const StrList *clock_start(Doc d, int headline_line, const char *now_ts) {
    StrList *out = new_list();
    org_clock_start_lines(d.v, d.n, headline_line, sv_from_cstr(now_ts), out);
    return out;
}

static const StrList *clock_stop(Doc d, const char *now_ts, int *minutes) {
    StrList *out = new_list();
    org_clock_stop_lines(d.v, d.n, sv_from_cstr(now_ts), minutes, out);
    return out;
}

// --- Headlines and links -------------------------------------------------------

static int level(const char *line) { return org_headline_level(sv_from_cstr(line)); }
static int hide_len(const char *line) { return org_headline_star_hide_len(sv_from_cstr(line)); }
static int indent_cols(const char *line) { return org_headline_star_indent_cols(sv_from_cstr(line)); }

static const OrgDocLinkSpanArray *spans(const char *line) {
    OrgDocLinkSpanArray *s = keep(xcalloc1(sizeof *s), free_spans);
    org_scan_link_spans(sv_from_cstr(line), s);
    return s;
}

// --- Tables ------------------------------------------------------------------

static int width_of(StrView s) { return org_table_display_width(s); }
static int width_c(const char *s) { return org_table_display_width(sv_from_cstr(s)); }

static const StrList *wrap_cell(const char *text, int width) {
    StrList *out = new_list();
    org_table_wrap_cell(sv_from_cstr(text), width, out);
    return out;
}

static OrgDocTableCells new_row(void) {
    OrgDocTableCells r;
    memset(&r, 0, sizeof r);
    return r;
}

static void push_cell(OrgDocTableCells *r, const char *c) { strlist_push_cstr(&r->cells, c); }

static void rows_free(RowArray *rows) {
    for (size_t k = 0; k < rows->len; k++) org_table_cells_free(&rows->items[k]);
    array_free(rows);
}

static const OrgDocTableWrapPlan *plan_wrap(const OrgDocTableCells *rows, size_t n, int budget, int indent) {
    OrgDocTableWrapPlan *p = keep(xcalloc1(sizeof *p), free_plan);
    org_plan_table_wrap(rows, n, budget, indent, p);
    return p;
}

static StrView cell_text(const char *cell, bool conceal, OrgDocTableCellLinkArray *links) {
    Str out = STR_INIT;
    org_table_cell_display_text(sv_from_cstr(cell), conceal, links, NULL, &out);
    return keep_str(out);
}

// --- Images ------------------------------------------------------------------

static OrgImageLayout image_layout(int px_w, int px_h, float char_width, float line_height, int avail_cols,
                                   int text_cols) {
    OrgImageLayout out = {0.0f, 0.0f, 0.0f, 1};
    org_image_layout_for(px_w, px_h, char_width, line_height, avail_cols, text_cols, &out);
    return out;
}

// --- LSP status and the play button ----------------------------------------------

static StrView lsp_status(const OrgLspStatus *st) {
    const OrgDocLspStatus c = org_lsp_status_view(st);
    Str out = STR_INIT;
    org_format_lsp_status(&c, &out);
    return keep_str(out);
}

static OrgDocLspStatusTone lsp_tone(const OrgLspStatus *st) {
    const OrgDocLspStatus c = org_lsp_status_view(st);
    return org_lsp_status_tone_of(&c);
}

static OrgDocLspState state_from(const char *name) { return org_lsp_state_from_name(sv_from_cstr(name)); }

static StrView play_hint(const OrgDocBlockPlayInput *in) {
    Str out = STR_INIT;
    org_block_play_hint(in, &out);
    return keep_str(out);
}

// --- Header arguments ----------------------------------------------------------

static bool has_settings(const char *kind) { return org_block_has_settings(sv_from_cstr(kind)); }

static const OrgDocHeaderArgSpecArray *specs_for(const char *kind, const char *lang) {
    OrgDocHeaderArgSpecArray *s = keep(xcalloc1(sizeof *s), free_specs);
    org_header_arg_specs_for(sv_from_cstr(kind), sv_from_cstr(lang), s);
    return s;
}

/**
 * @brief Finds one option's spec in a catalog.
 * @param specs the catalog to search
 * @param key the header-arg key (or switch token) wanted
 * @return a pointer to the first spec with that key, or NULL
 */
static const OrgDocHeaderArgSpec *find_spec(const OrgDocHeaderArgSpecArray *specs, const char *key) {
    for (size_t k = 0; k < specs->len; k++) {
        if (eqs(&specs->items[k].key, key)) return &specs->items[k];
    }
    return NULL;
}

static bool facet_of_is(const char *word, const char *want) {
    return strcmp(org_results_facet_of(sv_from_cstr(word)), want) == 0;
}

static StrView facet_value(const char *results, const char *facet) {
    Str out = STR_INIT;
    org_results_facet_value(sv_from_cstr(results), sv_from_cstr(facet), &out);
    return keep_str(out);
}

static StrView with_facet(const char *results, const char *facet, const char *word) {
    Str out = STR_INIT;
    org_results_with_facet(sv_from_cstr(results), sv_from_cstr(facet), sv_from_cstr(word), &out);
    return keep_str(out);
}

static StrView set_arg_on_line(const char *line, const char *key, const char *value) {
    Str out = STR_INIT;
    org_set_header_arg_on_line(sv_from_cstr(line), sv_from_cstr(key), sv_from_cstr(value), &out);
    return keep_str(out);
}

static StrView quote_value(const char *value) {
    Str out = STR_INIT;
    org_quote_header_arg_value(sv_from_cstr(value), &out);
    return keep_str(out);
}

static StrView format_number(double v) {
    Str out = STR_INIT;
    org_format_header_arg_number(v, &out);
    return keep_str(out);
}

static StrView step_number(const OrgDocHeaderArgSpec *spec, const char *value, int direction) {
    Str out = STR_INIT;
    org_step_header_arg_number(spec, sv_from_cstr(value), direction, &out);
    return keep_str(out);
}

static bool has_switch(const char *line, const char *sw) {
    return org_block_line_has_switch(sv_from_cstr(line), sv_from_cstr(sw));
}

static StrView set_switch(const char *line, const char *sw, bool on) {
    Str out = STR_INIT;
    org_set_block_switch_on_line(sv_from_cstr(line), sv_from_cstr(sw), on, &out);
    return keep_str(out);
}

static StrView arg_value(StrView args, const char *key) {
    Str out = STR_INIT;
    org_header_arg_value(args, sv_from_cstr(key), &out);
    return keep_str(out);
}
static StrView arg_value_c(const char *args, const char *key) { return arg_value(sv_from_cstr(args), key); }

static bool arg_present(StrView args, const char *key) { return org_header_arg_present(args, sv_from_cstr(key)); }

typedef struct Pairs {
    StrList keys, values;
} Pairs;
static void free_pairs(void *p) {
    strlist_free(&((Pairs *)p)->keys);
    strlist_free(&((Pairs *)p)->values);
}

static const Pairs *arg_pairs(StrView args) {
    Pairs *p = keep(xcalloc1(sizeof *p), free_pairs);
    org_header_arg_pairs(args, &p->keys, &p->values);
    return p;
}

static StrView merge_args(Doc layers) {
    Str out = STR_INIT;
    org_merge_header_args(layers.v, layers.n, &out);
    return keep_str(out);
}

static StrView expand(StrView value, OrgShellRunFn run, void *ctx) {
    Str out = STR_INIT;
    org_expand_shell_substitutions(value, run, ctx, &out);
    return keep_str(out);
}
static StrView expand_c(const char *value, OrgShellRunFn run, void *ctx) {
    return expand(sv_from_cstr(value), run, ctx);
}

static bool needs_expansion(const char *value) { return org_value_needs_shell_expansion(sv_from_cstr(value)); }

// The fake runners: lua_bind_org_babel.c supplies the real one.
static void run_fake(void *ctx, StrView cmd, Str *out) {
    StrList *ran = ctx;
    strlist_push(ran, cmd);
    if (sv_eq_cstr(cmd, "pkg-config --cflags foo")) {
        str_set(out, SV_LIT("-I/opt/foo/include\n"));
        return;
    }
    if (sv_eq_cstr(cmd, "echo a")) {
        str_set(out, SV_LIT("a\n"));
        return;
    }
    if (sv_eq_cstr(cmd, "dirname $(which cc)")) {
        str_set(out, SV_LIT("/usr/bin\n"));
        return;
    }
    Str s = STR_INIT;
    str_push(&s, '<');
    str_append(&s, cmd);
    str_push(&s, '>');
    str_set(out, str_view(&s));
    str_free(&s);
}

static void run_lines(void *ctx, StrView cmd, Str *out) {
    (void)ctx;
    (void)cmd;
    str_set(out, SV_LIT("-a\n-b\n\n"));
}

static void run_never(void *ctx, StrView cmd, Str *out) {
    (void)ctx;
    CHECK(cmd.len == 0);  // never reached
    str_set(out, SV_LIT(""));
}

// --- Results -------------------------------------------------------------------

static const StrList *results_body(Doc d, const OrgDocResultsOptions *opts) {
    StrList *out = new_list();
    org_format_results_body(d.v, d.n, opts, out);
    return out;
}

static const StrList *results_table(Doc d, const char *sep, bool colnames) {
    StrList *out = new_list();
    org_format_results_table(d.v, d.n, sv_from_cstr(sep), colnames, out);
    return out;
}

static const StrList *noweb(Doc d, const StrMap *blocks, const char *sep, int depth_limit) {
    StrList *out = new_list();
    org_noweb_expand(d.v, d.n, blocks, sv_from_cstr(sep), depth_limit, out);
    return out;
}

static bool noweb_in(const char *noweb_value, const char *context) {
    return org_noweb_expands_in(sv_from_cstr(noweb_value), sv_from_cstr(context));
}

static void put_block(StrMap *m, const char *name, const char *body) {
    *(StrView *)strmap_put(m, sv_from_cstr(name), NULL) = sv_from_cstr(body);
}

static OrgBlockSwitches parse_switches(const char *line) {
    OrgBlockSwitches sw;
    org_block_switches_init(&sw);
    org_parse_block_switches(sv_from_cstr(line), &sw);
    return sw;
}

static const StrList *apply_switches(Doc d, OrgBlockSwitches sw, int *counter) {
    StrList *out = new_list();
    org_apply_block_switches(d.v, d.n, &sw, counter, out);
    return out;
}

static const OrgDocTangleOptions *tangle_from(const char *args) {
    OrgDocTangleOptions *o = keep(xcalloc1(sizeof *o), free_tangle);
    org_tangle_options_init(o);
    org_tangle_options_from(sv_from_cstr(args), o);
    return o;
}

static int tangle_mode(const char *mode) { return org_parse_tangle_mode(sv_from_cstr(mode)); }

static const StrList *tangle_comment(const char *comments, const char *prefix, const char *org_file, const char *name,
                                     int start_row, bool opening) {
    StrList *out = new_list();
    org_tangle_comment(sv_from_cstr(comments), sv_from_cstr(prefix), sv_from_cstr(org_file), sv_from_cstr(name),
                       start_row, opening, out);
    return out;
}

static bool exports_code(const char *e) { return org_exports_code(sv_from_cstr(e)); }
static bool exports_results(const char *e) { return org_exports_results(sv_from_cstr(e)); }

static bool find_results(Doc d, int after_row, int *start, int *end, bool raw_body) {
    return org_find_results_block(d.v, d.n, after_row, start, end, raw_body);
}

static const StrList *splice(Doc d, int after_row, Doc block, const char *handling, bool raw_body) {
    StrList *out = new_list();
    org_splice_results_block(d.v, d.n, after_row, block.v, block.n, sv_from_cstr(handling), raw_body, out);
    return out;
}

static const StrList *export_gates(Doc d) {
    StrList *out = new_list();
    org_apply_export_gates(d.v, d.n, out);
    return out;
}

// --- LaTeX and literal spans ------------------------------------------------------

static const OrgDocLatexFragments *latex(Doc d) {
    OrgDocLatexFragments *f = keep(xcalloc1(sizeof *f), free_latex);
    org_latex_scan(d.v, d.n, f);
    return f;
}

// Helpers: a fragment's body by the row it starts on, so a check reads as
// "this row previews this TeX" rather than as index arithmetic over two
// arrays.
static const OrgDocLatexBlock *block_at(const OrgDocLatexFragments *f, int row) {
    for (size_t k = 0; k < f->blocks.len; k++) {
        if (f->blocks.items[k].start_row == row) return &f->blocks.items[k];
    }
    return NULL;
}

static const OrgDocLatexInline *inline_at(const OrgDocLatexFragments *f, int row, int col) {
    for (size_t k = 0; k < f->inlines.len; k++) {
        const OrgDocLatexInline *s = &f->inlines.items[k];
        if (s->parts.len > 0 && s->parts.items[0].row == row && s->parts.items[0].col_start == col) return s;
    }
    return NULL;
}

static const OrgLiteralSpanArray *literal_spans(Doc d) {
    OrgLiteralSpanArray *s = keep(xcalloc1(sizeof *s), free_literal);
    org_literal_spans(d.v, d.n, s);
    return s;
}

// `covers` asks the question the callers ask: is this word's column range
// literal?
static bool covers(Doc doc, int row, int col_start, int col_end) {
    const OrgLiteralSpanArray *spans_ = literal_spans(doc);
    for (size_t k = 0; k < spans_->len; k++) {
        const OrgLiteralSpan sp = spans_->items[k];
        if (sp.row == row && col_start < sp.col_end && col_end > sp.col_start) return true;
    }
    return false;
}

static const char *const kSample[] = {
    "#+TITLE: Project",
    "",
    "* DONE Ship the tab bar",
    " - notes under the done item",
    "** TODO Follow-up from the tab bar",
    "   child body",
    "* Plain section header",
    "  prose that is not a task",
    "* TODO Some test todo",
    "",
};
#define SAMPLE doc_of(kSample, ARRAY_LEN(kSample))

int main(void) {
    // --- Load: every keyworded headline, any level, in document order.
    {
        const OrgDocTodoItemArray *items = todo_items(SAMPLE);
        CHECK(items->len == 3);
        CHECK(items->items[0].done && eqs(&items->items[0].text, "Ship the tab bar") && items->items[0].line == 2 &&
              items->items[0].level == 1);
        CHECK(eqs(&items->items[0].keyword, "DONE"));
        CHECK(!items->items[1].done && eqs(&items->items[1].text, "Follow-up from the tab bar") &&
              items->items[1].line == 4 && items->items[1].level == 2);
        CHECK(!items->items[2].done && eqs(&items->items[2].text, "Some test todo") && items->items[2].line == 8);
        CHECK(eqs(&items->items[2].keyword, "TODO"));
    }

    // --- Apply with no changes is the identity.
    {
        const StrList *out = todo_apply_all(SAMPLE, todo_items(SAMPLE));
        CHECK(same(dl(out), SAMPLE));
    }

    // --- Toggling done rewrites only that headline's keyword token.
    {
        OrgDocTodoItemArray *items = todo_items(SAMPLE);
        items->items[2].done = true;
        items->items[0].done = false;
        const StrList *out = todo_apply_all(SAMPLE, items);
        CHECK(out->len == ARRAY_LEN(kSample));
        CHECK(eqs(&out->items[8], "* DONE Some test todo"));
        CHECK(eqs(&out->items[2], "* TODO Ship the tab bar"));
        CHECK(eqs(&out->items[3], kSample[3]));  // body untouched
        CHECK(eqs(&out->items[4], kSample[4]));
        CHECK(eqs(&out->items[6], kSample[6]));
        // Toggling back round-trips exactly.
        OrgDocTodoItemArray *again = todo_items(dl(out));
        again->items[2].done = false;
        again->items[0].done = true;
        CHECK(same(dl(todo_apply_all(dl(out), again)), SAMPLE));
    }

    // --- Clear done: an unreferenced headline goes with its whole subtree
    //     (child headline + body), everything else keeps its text.
    {
        const OrgDocTodoItemArray *items = todo_items(SAMPLE);
        OrgDocTodoItemArray *kept = keep(xcalloc1(sizeof *kept), free_todo);
        for (size_t k = 0; k < items->len; k++) {
            if (!items->items[k].done) {
                OrgDocTodoItem copy;
                todo_item_copy(&copy, &items->items[k]);
                array_push(kept, copy);
            }
        }
        const StrList *out = todo_apply_all(SAMPLE, kept);
        CHECK(same(dl(out), L("#+TITLE: Project", "", "* Plain section header", "  prose that is not a task",
                              "* TODO Some test todo", "")));
    }

    // --- Removing a child leaves its parent and siblings alone.
    {
        OrgDocTodoItemArray *items = todo_items(SAMPLE);
        org_todo_item_free(&items->items[1]);
        array_remove(items, 1);
        const StrList *out = todo_apply_all(SAMPLE, items);
        CHECK(same(dl(out), L("#+TITLE: Project", "", "* DONE Ship the tab bar", " - notes under the done item",
                              "* Plain section header", "  prose that is not a task", "* TODO Some test todo", "")));
    }

    // --- New items (line == -1) append as "* TODO text" at the end.
    {
        OrgDocTodoItemArray *items = todo_items(SAMPLE);
        OrgDocTodoItem fresh;
        org_todo_item_init(&fresh);
        str_set(&fresh.text, SV_LIT("Write the docs"));
        array_push(items, fresh);  // (moved in: the array owns it now)
        const StrList *out = todo_apply_all(SAMPLE, items);
        CHECK(out->len == ARRAY_LEN(kSample) + 1);
        CHECK(eqs(&array_last(out), "* TODO Write the docs"));
        const OrgDocTodoItemArray *reloaded = todo_items(dl(out));
        CHECK(reloaded->len == 4 && eqs(&reloaded->items[3].text, "Write the docs") && !reloaded->items[3].done);
        CHECK(reloaded->items[3].line == (int)out->len - 1);
    }

    // --- Appending to an empty buffer doesn't leave a stray blank first line;
    //     appending to a missing file (no lines at all) works too.
    {
        OrgDocTodoItem fresh;
        org_todo_item_init(&fresh);
        str_set(&fresh.text, SV_LIT("First"));
        const StrList *out = todo_apply(L(""), &fresh, 1);
        CHECK((same(dl(out), L("* TODO First"))));
        const StrList *out2 = todo_apply(NO_DOC, &fresh, 1);
        CHECK((same(dl(out2), L("* TODO First"))));
        fresh.done = true;
        const StrList *out3 = todo_apply(NO_DOC, &fresh, 1);
        CHECK((same(dl(out3), L("* DONE First"))));
        org_todo_item_free(&fresh);
    }

    // --- A custom "#+TODO:" sequence: the first keyword on each side of the
    //     split is what toggling/appending uses; a mid-pipeline keyword
    //     already on the right side is left alone.
    {
        const Doc custom = L("#+TODO: NEXT DOING | FINISHED CANCELLED", "* DOING In flight", "* FINISHED Old",
                             "* CANCELLED Nope");
        OrgDocTodoItemArray *items = todo_items(custom);
        CHECK(items->len == 3);
        CHECK(!items->items[0].done && items->items[1].done && items->items[2].done);
        // No-op toggle-to-same-side keeps DOING.
        const StrList *same_ = todo_apply_all(custom, items);
        CHECK(same(dl(same_), custom));
        items->items[0].done = true;
        items->items[2].done = false;
        OrgDocTodoItem fresh;
        org_todo_item_init(&fresh);
        str_set(&fresh.text, SV_LIT("Brand new"));
        array_push(items, fresh);
        const StrList *out = todo_apply_all(custom, items);
        CHECK(eqs(&out->items[1], "* FINISHED In flight"));
        CHECK(eqs(&out->items[2], "* FINISHED Old"));
        CHECK(eqs(&out->items[3], "* NEXT Nope"));
        CHECK(eqs(&out->items[4], "* NEXT Brand new"));
    }

    // --- Stale references (line no longer a keyworded headline) are ignored,
    //     never re-appended as duplicates; a duplicate reference to the same
    //     line only counts once.
    {
        OrgDocTodoItemArray *items = todo_items(SAMPLE);
        OrgDocTodoItem stale;
        todo_item_copy(&stale, &items->items[2]);
        stale.line = 6;  // "* Plain section header" -- no keyword
        array_push(items, stale);
        OrgDocTodoItem out_of_range;
        todo_item_copy(&out_of_range, &items->items[2]);
        out_of_range.line = 999;
        array_push(items, out_of_range);
        OrgDocTodoItem dup;
        todo_item_copy(&dup, &items->items[2]);
        dup.done = true;  // second reference to the same line: ignored
        array_push(items, dup);
        const StrList *out = todo_apply_all(SAMPLE, items);
        CHECK(same(dl(out), SAMPLE));
    }

    // --- Priority cookies and tags survive a keyword toggle.
    {
        const Doc tagged = L("* TODO [#A] Important thing :work:urgent:");
        OrgDocTodoItemArray *items = todo_items(tagged);
        CHECK(items->len == 1 && eqs(&items->items[0].text, "Important thing"));
        items->items[0].done = true;
        const StrList *out = todo_apply_all(tagged, items);
        CHECK((same(dl(out), L("* DONE [#A] Important thing :work:urgent:"))));
    }

    // --- Retitle (the sidebar's 'e' key): stars, keyword, priority and
    //     tags survive; a plain headline, a stale line or an empty title
    //     is a no-op.
    {
        const Doc tagged = L("#+TODO: TODO DOING | DONE", "* Plain", "** DOING [#B] Old title :work:", "   body");
        const StrList *out = retitle(tagged, 2, "New title");
        const Doc expect = L("#+TODO: TODO DOING | DONE", "* Plain", "** DOING [#B] New title :work:", "   body");
        CHECK(same(dl(out), expect));
        CHECK(same(dl(retitle(tagged, 1, "Nope")), tagged));   // plain headline, no keyword
        CHECK(same(dl(retitle(tagged, 3, "Nope")), tagged));   // body text
        CHECK(same(dl(retitle(tagged, 99, "Nope")), tagged));  // out of range
        CHECK(same(dl(retitle(tagged, 2, "")), tagged));       // empty title
    }

    // --- Archive (the sidebar's 'A' key): the tag goes after any existing
    //     tags, and the whole tagged subtree (headline + body + children)
    //     relocates to the end of the file, sinking below every other
    //     headline; the archived headline and its subtree also vanish from
    //     the checklist, but a save of that checklist leaves them in the
    //     file (they're never "unreferenced" -- see org_todo_list_apply). A
    //     plain headline, a stale line or an already-archived one is a
    //     no-op.
    {
        const Doc doc = L("#+TODO: TODO | DONE", "* TODO [#A] Parent :work:", "** TODO Child", "   body",
                          "* DONE Sibling", "* TODO Other");
        const StrList *out = archive(doc, 1);
        const Doc expect_out = L("#+TODO: TODO | DONE", "* DONE Sibling", "* TODO Other",
                                 "* TODO [#A] Parent :work:ARCHIVE:", "** TODO Child", "   body");
        CHECK(same(dl(out), expect_out));  // Parent's subtree moved below Sibling and Other
        OrgDocTodoItemArray *items = todo_items(dl(out));
        CHECK(items->len == 2);  // Parent (and Child with it) is hidden
        CHECK(eqs(&items->items[0].text, "Sibling") && items->items[0].line == 1);
        CHECK(eqs(&items->items[1].text, "Other") && items->items[1].line == 2);
        // Saving the (archived-free) checklist back must not drop the
        // archived subtree; toggling a visible sibling still works.
        items->items[1].done = true;
        const StrList *saved = todo_apply_all(dl(out), items);
        CHECK(saved->len == out->len);
        CHECK(eqs(&saved->items[2], "* DONE Other"));
        CHECK(eqs(&saved->items[3], "* TODO [#A] Parent :work:ARCHIVE:"));
        CHECK(eqs(&saved->items[4], "** TODO Child"));
        CHECK(eqs(&saved->items[5], "   body"));
        // Retitling the visible sibling doesn't disturb the archived rows either.
        CHECK(eqs(&retitle(dl(saved), 2, "Renamed")->items[3], "* TODO [#A] Parent :work:ARCHIVE:"));
        // No-ops.
        CHECK(same(dl(archive(dl(out), 3)), dl(out)));  // already archived (Parent, now at line 3)
        CHECK(same(dl(archive(doc, 0)), doc));          // "#+TODO:" line, not a headline
        CHECK(same(dl(archive(doc, 3)), doc));          // body text
        CHECK(same(dl(archive(doc, 99)), doc));         // out of range
        CHECK(same(dl(archive(doc, -1)), doc));         // negative
        const Doc plain = L("* Plain header", "* TODO Task");
        CHECK(same(dl(archive(plain, 0)), plain));  // keywordless headline
        const Doc plain_archived = L("* Plain header", "* TODO Task :ARCHIVE:");
        CHECK(same(dl(archive(plain, 1)), plain_archived));
        // An inherited tag: a keyworded child under an archived *plain*
        // header is hidden too.
        const Doc nested = L("* Old stuff :ARCHIVE:", "** TODO Buried", "* TODO Live");
        const OrgDocTodoItemArray *vis = todo_items(nested);
        CHECK(vis->len == 1 && eqs(&vis->items[0].text, "Live"));
        CHECK(same(dl(todo_apply_all(nested, vis)), nested));
    }

    // --- Move (the sidebar's Ctrl-j/Ctrl-k): swaps a headline's whole
    //     subtree with its previous/next sibling; a no-op at either end of
    //     the sibling run, or when a would-be sibling belongs to a
    //     different parent.
    {
        const Doc doc = L("#+TODO: TODO | DONE", "* TODO First", "* TODO Second", "* TODO Third",
                          "** TODO Child of Third", "* TODO Fourth");
        int new_line = -1;
        const StrList *out = move(doc, 2, 1, &new_line);  // Second, down
        const Doc expect = L("#+TODO: TODO | DONE", "* TODO First", "* TODO Third", "** TODO Child of Third",
                             "* TODO Second", "* TODO Fourth");
        CHECK(same(dl(out), expect));
        CHECK(new_line == 4);

        new_line = -1;
        CHECK(same(dl(move(doc, 1, -1, &new_line)), doc));  // First, up: no previous sibling
        CHECK(new_line == 1);

        new_line = -1;
        CHECK(same(dl(move(doc, 5, 1, &new_line)), doc));  // Fourth, down: no next sibling
        CHECK(new_line == 5);

        new_line = -1;
        CHECK(same(dl(move(doc, 4, -1, &new_line)), doc));  // Child of Third, up: only child
        CHECK(new_line == 4);

        // Two children: the second moves past the first, staying under
        // the same parent -- the third-party sibling boundary is never
        // crossed.
        const Doc two_kids = L("#+TODO: TODO | DONE", "* TODO First", "* TODO Third", "** TODO Child A",
                               "** TODO Child B", "* TODO Fourth");
        new_line = -1;
        const StrList *kids_out = move(two_kids, 4, -1, &new_line);
        const Doc kids_expect = L("#+TODO: TODO | DONE", "* TODO First", "* TODO Third", "** TODO Child B",
                                  "** TODO Child A", "* TODO Fourth");
        CHECK(same(dl(kids_out), kids_expect));
        CHECK(new_line == 3);

        // No-ops: stale/non-headline lines, bad delta.
        CHECK(same(dl(move(doc, 0, 1, &new_line)), doc));   // "#+TODO:" line
        CHECK(same(dl(move(doc, 99, 1, &new_line)), doc));  // out of range
        CHECK(same(dl(move(doc, -1, 1, &new_line)), doc));  // negative
        CHECK(same(dl(move(doc, 2, 0, &new_line)), doc));   // bad delta
    }

    // --- Clock line matching and timestamp parsing.
    {
        Str ts = STR_INIT;
        CHECK(org_match_open_clock_line(SV_LIT("  CLOCK: [2026-09-05 Sat 10:00]"), &ts) &&
              eqs(&ts, "2026-09-05 Sat 10:00"));
        CHECK(org_match_open_clock_line(SV_LIT("CLOCK:[2026-09-05 Sat 10:00]   "), NULL));
        CHECK(!org_match_open_clock_line(SV_LIT("  CLOCK: [2026-09-05 Sat 10:00]--[2026-09-05 Sat 11:30] =>  1:30"),
                                         NULL));
        CHECK(!org_match_open_clock_line(SV_LIT("  :LOGBOOK:"), NULL));
        CHECK(!org_match_open_clock_line(SV_LIT("  CLOCK: 2026-09-05 Sat 10:00"), NULL));
        str_free(&ts);
        int y = 0, mo = 0, d = 0, hh = 0, mm = 0;
        CHECK(org_parse_clock_timestamp(SV_LIT("2026-09-05 Sat 10:07"), &y, &mo, &d, &hh, &mm));
        CHECK(y == 2026 && mo == 9 && d == 5 && hh == 10 && mm == 7);
        CHECK(org_parse_clock_timestamp(SV_LIT("[2026-01-31 Samstag 23:59]"), &y, &mo, &d, &hh, &mm) && d == 31 &&
              mm == 59);
        CHECK(!org_parse_clock_timestamp(SV_LIT("2026-09-05 Sat"), &y, &mo, &d, &hh, &mm));
        CHECK(!org_parse_clock_timestamp(SV_LIT("2026-09-05 10:07"), &y, &mo, &d, &hh, &mm));
    }

    // --- Clock start: a fresh drawer goes after the planning line and
    //     :PROPERTIES: drawer; an existing :LOGBOOK: gets the new entry at
    //     its top; a second start while one is open is refused; a non-
    //     headline line is refused.
    {
        const Doc file = L("* TODO Task A",
                           "  SCHEDULED: <2026-09-06 Sun>",
                           "  :PROPERTIES:",
                           "  :ID: a",
                           "  :END:",
                           "  some body text",
                           "* TODO Task B",
                           "  :LOGBOOK:",
                           "  CLOCK: [2026-09-01 Tue 09:00]--[2026-09-01 Tue 09:30] =>  0:30",
                           "  :END:");
        CHECK(find_open_clock(file)->line == -1);
        const StrList *a = clock_start(file, 0, "2026-09-05 Sat 10:00");
        CHECK(a->len == file.n + 3);
        CHECK(eqs(&a->items[5], "  :LOGBOOK:") && eqs(&a->items[6], "  CLOCK: [2026-09-05 Sat 10:00]") &&
              eqs(&a->items[7], "  :END:"));
        CHECK(eqs(&a->items[8], "  some body text"));
        const OrgDocOpenClock *open = find_open_clock(dl(a));
        CHECK(open->line == 6 && open->headline_line == 0 && eqs(&open->start_ts, "2026-09-05 Sat 10:00"));
        CHECK(same(dl(clock_start(dl(a), 9, "2026-09-05 Sat 10:01")), dl(a)));  // already running

        const StrList *b = clock_start(file, 6, "2026-09-05 Sat 10:00");
        CHECK(b->len == file.n + 1);
        CHECK(eqs(&b->items[7], "  :LOGBOOK:") && eqs(&b->items[8], "  CLOCK: [2026-09-05 Sat 10:00]"));
        CHECK(eqs(&b->items[9], "  CLOCK: [2026-09-01 Tue 09:00]--[2026-09-01 Tue 09:30] =>  0:30"));
        CHECK(find_open_clock(dl(b))->headline_line == 6);

        CHECK(same(dl(clock_start(file, 5, "2026-09-05 Sat 10:00")), file));   // body text, not a headline
        CHECK(same(dl(clock_start(file, 42, "2026-09-05 Sat 10:00")), file));  // out of range

        // A subtree's LOGBOOK belongs to the child, not the parent: the
        // parent gets its own drawer.
        const Doc nested = L("* TODO Parent", "** TODO Child", "   :LOGBOOK:", "   :END:");
        const StrList *n = clock_start(nested, 0, "2026-09-05 Sat 10:00");
        CHECK(n->len == nested.n + 3 && eqs(&n->items[2], "  CLOCK: [2026-09-05 Sat 10:00]") &&
              eqs(&n->items[4], "** TODO Child"));
    }

    // --- Clock stop: closes the open line with the duration (across
    //     midnight too), reports minutes, and is a no-op when none is open.
    {
        const Doc running = L("* TODO Task", "  :LOGBOOK:", "  CLOCK: [2026-09-05 Sat 23:50]", "  :END:");
        int mins = 0;
        const StrList *out = clock_stop(running, "2026-09-06 Sun 01:05", &mins);
        CHECK(mins == 75);
        CHECK(eqs(&out->items[2], "  CLOCK: [2026-09-05 Sat 23:50]--[2026-09-06 Sun 01:05] =>  1:15"));
        CHECK(find_open_clock(dl(out))->line == -1);
        int none = 0;
        CHECK(same(dl(clock_stop(dl(out), "2026-09-06 Sun 01:06", &none)), dl(out)) && none == -1);
        // The clock's own end can't precede its start.
        const StrList *back = clock_stop(running, "2026-09-05 Sat 23:40", &mins);
        CHECK(mins == 0 && eqs(&back->items[2], "  CLOCK: [2026-09-05 Sat 23:50]--[2026-09-05 Sat 23:40] =>  0:00"));
    }

    // --- Headline depth: strict about what a headline is, since DrawPane
    //     draws one at a larger size and on a wider column grid.
    {
        CHECK(level("* Top") == 1);
        CHECK(level("*** Third") == 3);
        CHECK(level("* ") == 1);                      // an empty title is still a headline
        CHECK(level("*bold* opening a line") == 0);   // no space after the stars
        CHECK(level("**bold** opening a line") == 0);
        CHECK(level("  * an indented list bullet") == 0);  // stars must be at column 0
        CHECK(level("*") == 0);  // nothing after the stars at all
        CHECK(level("") == 0);
        CHECK(level("plain prose") == 0);
    }

    // --- The leading stars the render hides, and the indent it draws in
    //     their place. Both renderers that hide them (DrawPane's row loop
    //     and its closed-fold summary) rely on the difference being 2 at
    //     every depth: that is how far left a title slides.
    {
        CHECK(hide_len("* Top") == 2);     // the star and its space
        CHECK(indent_cols("* Top") == 0);  // level 1 sits at the margin
        CHECK(hide_len("** Sub") == 3);
        CHECK(indent_cols("** Sub") == 1);
        CHECK(hide_len("***** Deep") == 6);
        CHECK(indent_cols("***** Deep") == 4);
        static const char *const heads[] = {"* a", "** a", "*** a", "**** a", "***** a"};
        for (size_t k = 0; k < ARRAY_LEN(heads); k++) {
            const char *h = heads[k];
            CHECK(hide_len(h) - indent_cols(h) == 2);
        }
        // Only the one separating space is eaten -- the rest of the line,
        // extra spaces included, is drawn exactly as stored.
        CHECK(hide_len("*   padded") == 2);
        // Everything org_headline_level rejects has nothing to hide.
        CHECK(hide_len("*bold* opening a line") == 0);
        CHECK(indent_cols("*bold* opening a line") == 0);
        CHECK(hide_len("  * an indented list bullet") == 0);
        CHECK(hide_len("plain prose") == 0);
        CHECK(hide_len("") == 0);
        // An empty-titled headline hides its stars and draws nothing else.
        CHECK(hide_len("* ") == 2);
    }

    // --- Link spans: what gets drawn in place of the markup, and what
    //     columns a click has to hit. The edge cases are the point.
    {
        // A described link displays its description; the span covers the
        // whole `[[...]]`, not just the description inside it.
        const OrgDocLinkSpanArray *one = spans("see [[file:notes.org][Notes]] please");
        CHECK(one->len == 1);
        CHECK(one->items[0].col_start == 4 && one->items[0].col_end == 29);
        CHECK(eqs(&one->items[0].target, "file:notes.org"));
        CHECK(eqs(&one->items[0].display, "Notes"));
        CHECK(one->items[0].bracketed);

        // Undescribed links drop the scheme noise org also drops.
        CHECK(eqs(&spans("[[file:a/b.org]]")->items[0].display, "a/b.org"));
        CHECK(eqs(&spans("[[id:9f3c]]")->items[0].display, "9f3c"));
        CHECK(eqs(&spans("[[*Some heading]]")->items[0].display, "Some heading"));
        CHECK(eqs(&spans("[[#custom-id]]")->items[0].display, "custom-id"));
        CHECK(eqs(&spans("[[https://example.org]]")->items[0].display, "https://example.org"));

        // Two links on one line, reported in column order.
        const OrgDocLinkSpanArray *two = spans("[[a][A]] and [[b][B]]");
        CHECK(two->len == 2);
        CHECK(two->items[0].col_start == 0 && eqs(&two->items[0].display, "A"));
        CHECK(two->items[1].col_start == 13 && eqs(&two->items[1].display, "B"));

        // A `]` that isn't followed by `[` belongs to the target.
        CHECK(eqs(&spans("[[a]b][c]]")->items[0].target, "a]b"));

        // Nothing to follow, nothing to conceal.
        CHECK(spans("[[]]")->len == 0);
        CHECK(spans("[[][desc]]")->len == 0);
        CHECK(spans("[[unterminated")->len == 0);
        CHECK(spans("no links here at all")->len == 0);
    }

    // --- Bare URLs: recognized in prose, but never reported twice when
    //     one is already inside a bracket link.
    {
        const OrgDocLinkSpanArray *bare = spans("go to https://example.org/a?b=1 now");
        CHECK(bare->len == 1);
        CHECK(bare->items[0].col_start == 6 && bare->items[0].col_end == 31);
        CHECK(eqs(&bare->items[0].target, "https://example.org/a?b=1"));
        CHECK(sv_eq(str_view(&bare->items[0].display), str_view(&bare->items[0].target)));
        CHECK(!bare->items[0].bracketed);

        // The URL inside a bracket link is the bracket link, once.
        const OrgDocLinkSpanArray *inside = spans("[[https://example.org][Site]]");
        CHECK(inside->len == 1 && inside->items[0].bracketed && eqs(&inside->items[0].display, "Site"));

        // A bracket link and a separate bare URL on the same line: both,
        // in column order.
        const OrgDocLinkSpanArray *mixed = spans("[[https://a.org][A]] vs https://b.org");
        CHECK(mixed->len == 2);
        CHECK(mixed->items[0].bracketed && mixed->items[0].col_start == 0);
        CHECK(!mixed->items[1].bracketed && eqs(&mixed->items[1].target, "https://b.org"));

        CHECK(spans("http://x.test")->len == 1);
        CHECK(spans("https://")->len == 0);  // scheme with no body
        CHECK(spans("httpx://example.org")->len == 0);
        CHECK(spans("mailto:me@example.org")->len == 0);  // documented: brackets required
        CHECK(spans("www.example.org")->len == 0);        // ditto
    }

    // --- Verbatim/code runs are literal: a help page showing link syntax
    //     must not end up with a live link in the middle of its prose.
    {
        CHECK(spans("write =[[file:notes.org]]= to link")->len == 0);
        CHECK(spans("write ~[[a][B]]~ to link")->len == 0);
        CHECK(spans("the =https://example.org= scheme")->len == 0);
        // ...but only what's actually inside the run.
        const OrgDocLinkSpanArray *after = spans("=verbatim= then [[file:x][X]]");
        CHECK(after->len == 1 && eqs(&after->items[0].display, "X"));
        // An unterminated marker isn't a run, so the link still counts.
        CHECK(spans("= [[file:x][X]]")->len == 1);
        // `snake_case=value` doesn't open a run (no word boundary).
        CHECK(spans("k=v [[file:x][X]]")->len == 1);
        // A marker can only *open* after org's own PRE set, so the `=` in
        // a URL's query string never starts a verbatim run that swallows
        // the link that follows it (org_emphasis_pre_ok, org_doc.h).
        CHECK(spans("https://a.test/?q=1 [[file:x][X]] =v= ")->len == 2);
    }

    // --- Emphasis marker boundaries: org's own PRE/POST classes, not
    //     "any non-word character". The `/` in `//` is the case that
    //     mattered -- see org_emphasis_pre_ok's own comment (org_doc.h).
    {
        CHECK(org_emphasis_pre_ok('\0'));  // start of line
        CHECK(org_emphasis_pre_ok(' ') && org_emphasis_pre_ok('\t'));
        CHECK((org_emphasis_pre_ok('-') && org_emphasis_pre_ok('(') && org_emphasis_pre_ok('{')));
        CHECK(org_emphasis_pre_ok('\'') && org_emphasis_pre_ok('"'));
        CHECK(!org_emphasis_pre_ok('/'));  // the `https://` case
        CHECK(!org_emphasis_pre_ok(':') && !org_emphasis_pre_ok('$') && !org_emphasis_pre_ok('='));
        CHECK(!org_emphasis_pre_ok('a') && !org_emphasis_pre_ok('7') && !org_emphasis_pre_ok(')'));

        CHECK(org_emphasis_post_ok('\0'));  // end of line
        CHECK(org_emphasis_post_ok(' ') && org_emphasis_post_ok('.') && org_emphasis_post_ok(','));
        CHECK(org_emphasis_post_ok(')') && org_emphasis_post_ok('}') && org_emphasis_post_ok('['));
        CHECK(!org_emphasis_post_ok('/') && !org_emphasis_post_ok('a') && !org_emphasis_post_ok('('));

        CHECK(org_emphasis_border_blank(' ') && org_emphasis_border_blank('\t'));
        CHECK(!org_emphasis_border_blank('x') && !org_emphasis_border_blank('\0'));
    }

    // --- Table wrap layout (org_plan_table_wrap): the display-only
    //     re-budgeting of a table too wide for `:set textwidth`.
    {
        // Codepoint widths, not bytes -- an em dash is one column wide.
        CHECK(width_c("abc") == 3);
        CHECK(width_c("a\xe2\x80\x94" "b") == 3);
        CHECK(width_c("") == 0);

        // Word wrap breaks on spaces and keeps every line inside width.
        const StrList *wrapped = wrap_cell("the quick brown fox jumps", 10);
        CHECK(wrapped->len == 3);
        CHECK(eqs(&wrapped->items[0], "the quick"));
        CHECK(eqs(&wrapped->items[1], "brown fox"));
        CHECK(eqs(&wrapped->items[2], "jumps"));
        for (size_t k = 0; k < wrapped->len; k++) CHECK(width_of(str_view(&wrapped->items[k])) <= 10);

        // A word wider than the column is hard-split rather than left to
        // overflow; a blank cell still yields one (empty) line.
        const StrList *split = wrap_cell("aaaaaaaaaaaa", 5);
        CHECK(split->len == 3);
        CHECK(eqs(&split->items[0], "aaaaa") && eqs(&split->items[1], "aaaaa") && eqs(&split->items[2], "aa"));
        CHECK(wrap_cell("", 8)->len == 1);
        CHECK(wrap_cell("", 8)->items[0].len == 0);
    }
    {
        // A table that already fits is reported unwrapped, and its
        // widths are exactly the natural (align-time) ones.
        RowArray rows = ARRAY_INIT;
        OrgDocTableCells head = new_row();
        push_cell(&head, "Key");
        push_cell(&head, "Value");
        array_push(&rows, head);
        OrgDocTableCells sep = new_row();
        sep.is_sep = true;
        array_push(&rows, sep);
        OrgDocTableCells body = new_row();
        push_cell(&body, "a");
        push_cell(&body, "b");
        array_push(&rows, body);

        const OrgDocTableWrapPlan *plan = plan_wrap(rows.items, rows.len, 80, 0);
        CHECK(!plan->wrapped);
        CHECK(plan->col_widths.len == 2);
        CHECK(plan->col_widths.items[0] == 3 && plan->col_widths.items[1] == 5);
        CHECK(plan->rows.len == 3);
        CHECK(plan->rows.items[0].len == 1);
        CHECK(eqs(&plan->rows.items[0].items[0].text, "| Key | Value |"));
        CHECK(eqs(&plan->rows.items[1].items[0].text, "|-----+-------|"));
        CHECK(eqs(&plan->rows.items[2].items[0].text, "| a   | b     |"));
        rows_free(&rows);
    }
    {
        // A wide prose column: the short column keeps its natural width
        // and the prose column gives up the columns, and every rendered
        // line lands inside the budget.
        RowArray rows = ARRAY_INIT;
        OrgDocTableCells head = new_row();
        push_cell(&head, "Feature");
        push_cell(&head, "Notes");
        array_push(&rows, head);
        OrgDocTableCells sep = new_row();
        sep.is_sep = true;
        array_push(&rows, sep);
        OrgDocTableCells body = new_row();
        push_cell(&body, "wrapping");
        push_cell(&body,
                  "a very long description that runs well past eighty columns in total and has to be "
                  "wrapped onto several rendered lines to fit");
        array_push(&rows, body);

        const OrgDocTableWrapPlan *plan = plan_wrap(rows.items, rows.len, 80, 0);
        CHECK(plan->wrapped);
        CHECK(plan->col_widths.len == 2);
        CHECK(plan->col_widths.items[0] == 8);  // natural width of "wrapping"/"Feature"
        // Total rendered width is exactly the budget: 2 columns cost
        // 3 `|` plus 4 padding spaces of chrome.
        CHECK(plan->col_widths.items[0] + plan->col_widths.items[1] + 7 == 80);
        CHECK(plan->rows.items[2].len > 1);  // the prose row draws as several lines
        for (size_t r = 0; r < plan->rows.len; r++) {
            const OrgDocTableWrapLineArray *row_lines = &plan->rows.items[r];
            for (size_t k = 0; k < row_lines->len; k++) CHECK(width_of(str_view(&row_lines->items[k].text)) == 80);
        }
        // The first line carries the first cell, the continuation lines
        // leave its column blank -- and every line keeps its `|` in the
        // same display columns, which is what lets the grid draw rules.
        CHECK(!substr_is(str_view(&plan->rows.items[2].items[0].text), 0, 12, "| wrapping | ") ||
              substr_is(str_view(&plan->rows.items[2].items[1].text), 0, 12, "|          |"));
        const Str *first = &plan->rows.items[2].items[0].text;
        for (size_t k = 0; k < plan->rows.items[2].len; k++) {
            const OrgDocTableWrapLine *l = &plan->rows.items[2].items[k];
            CHECK(l->text.len == first->len);
            for (size_t c = 0; c < first->len; c++) {
                if (first->ptr[c] == '|') CHECK(l->text.ptr[c] == '|');
            }
        }
        rows_free(&rows);
    }
    {
        // An indent is spent out of the same budget, so a nested table
        // still renders inside the margin.
        RowArray rows = ARRAY_INIT;
        OrgDocTableCells body = new_row();
        push_cell(&body, "some reasonably long cell text here");
        push_cell(&body, "and a second column of prose as well");
        array_push(&rows, body);

        const OrgDocTableWrapPlan *plan = plan_wrap(rows.items, rows.len, 40, 4);
        CHECK(plan->wrapped);
        for (size_t r = 0; r < plan->rows.len; r++) {
            const OrgDocTableWrapLineArray *row_lines = &plan->rows.items[r];
            for (size_t k = 0; k < row_lines->len; k++) {
                const OrgDocTableWrapLine *l = &row_lines->items[k];
                CHECK(width_of(str_view(&l->text)) == 40);
                CHECK(substr_is(str_view(&l->text), 0, 4, "    "));
            }
        }
        // Both columns had to give, and neither fell below the floor.
        CHECK(plan->col_widths.items[0] >= ORG_TABLE_MIN_COL_WIDTH);
        CHECK(plan->col_widths.items[1] >= ORG_TABLE_MIN_COL_WIDTH);
        rows_free(&rows);
    }
    {
        // Ragged rows: a row with fewer cells than the widest one pads
        // out to the full column count rather than drawing short.
        RowArray rows = ARRAY_INIT;
        OrgDocTableCells wide = new_row();
        push_cell(&wide, "a");
        push_cell(&wide, "b");
        push_cell(&wide, "c");
        array_push(&rows, wide);
        OrgDocTableCells narrow = new_row();
        push_cell(&narrow, "x");
        array_push(&rows, narrow);

        const OrgDocTableWrapPlan *plan = plan_wrap(rows.items, rows.len, 80, 0);
        CHECK(plan->col_widths.len == 3);
        CHECK(eqs(&plan->rows.items[1].items[0].text, "| x |   |   |"));
        // An empty table is a no-op rather than a crash.
        CHECK(plan_wrap(NULL, 0, 80, 0)->col_widths.len == 0);
        rows_free(&rows);
    }
    {
        // A budget too small to hold even the chrome must still produce
        // renderable lines (never a negative width or an empty row).
        RowArray rows = ARRAY_INIT;
        OrgDocTableCells body = new_row();
        push_cell(&body, "hello there");
        push_cell(&body, "world");
        array_push(&rows, body);

        const OrgDocTableWrapPlan *plan = plan_wrap(rows.items, rows.len, 4, 0);
        CHECK(plan->col_widths.len == 2);
        for (size_t k = 0; k < plan->col_widths.len; k++) {
            const int wv = plan->col_widths.items[k];
            CHECK(wv >= 1);
        }
        CHECK(plan->rows.items[0].len != 0);
        rows_free(&rows);
    }

    {
        // One row laid out on its own at fixed widths (the cursor's row
        // of a wrapped table), with where each byte of a cell is drawn.
        OrgDocTableCells row = new_row();
        push_cell(&row, "k");
        push_cell(&row, "alpha beta  gamma");
        int widths[2];
        widths[0] = 1;
        widths[1] = 6;
        OrgDocTableWrapPosLists pos = ARRAY_INIT;
        OrgDocTableWrapLineArray lines = ARRAY_INIT;
        org_layout_table_row(&row, widths, 2, 2, &lines, &pos);
        CHECK(lines.len == 3);
        CHECK(eqs(&lines.items[0].text, "  | k | alpha  |"));
        CHECK(eqs(&lines.items[1].text, "  |   | beta   |"));
        CHECK(eqs(&lines.items[2].text, "  |   | gamma  |"));
        CHECK(pos.len == 2);
        CHECK(pos.items[1].len == row.cells.items[1].len + 1);
        CHECK(pos.items[0].items[0].line == 0 && pos.items[0].items[0].col == 4);
        CHECK(pos.items[1].items[0].line == 0 && pos.items[1].items[0].col == 8);    // 'a'
        CHECK(pos.items[1].items[6].line == 1 && pos.items[1].items[6].col == 8);    // 'b'
        CHECK(pos.items[1].items[12].line == 2 && pos.items[1].items[12].col == 8);  // 'g'
        // A space the wrap broke on, and a collapsed run, sit just past
        // the word before them.
        CHECK(pos.items[1].items[5].line == 0 && pos.items[1].items[5].col == 13);
        CHECK(pos.items[1].items[10].line == 1 && pos.items[1].items[10].col == 12);
        CHECK(pos.items[1].items[11].line == 1 && pos.items[1].items[11].col == 12);
        CHECK(pos.items[1].items[17].line == 2 && pos.items[1].items[17].col == 13);  // past the end
        // The same lines org_plan_table_wrap produces for that row.
        CHECK(sv_eq(str_view(&plan_wrap(&row, 1, 16, 2)->rows.items[0].items[1].text), str_view(&lines.items[1].text)));
        org_table_wrap_pos_lists_free(&pos);
        org_table_wrap_lines_free(&lines);
        org_table_cells_free(&row);
    }

    // --- Links in a table (org_table_cell_display_text + the planner's
    //     carry-through): the cell is measured, wrapped and drawn as the
    //     description it renders to, not as its markup.
    {
        OrgDocTableCellLinkArray links = ARRAY_INIT;
        CHECK(is(cell_text("[[file:docs/lua-api.org][Lua API]]", true, &links), "Lua API"));
        CHECK(links.len == 1);
        CHECK(links.items[0].start == 0 && links.items[0].end == 7);
        CHECK(eqs(&links.items[0].target, "file:docs/lua-api.org"));
        CHECK(links.items[0].concealed);  // a description: Blue face, no underline
        // With concealment off the markup is what draws, so it is what
        // the columns have to be budgeted for -- but it is still a link.
        CHECK(is(cell_text("[[file:docs/lua-api.org][Lua API]]", false, &links),
                 "[[file:docs/lua-api.org][Lua API]]"));
        CHECK(links.len == 1 && links.items[0].start == 0 && links.items[0].end == 34);
        CHECK(!links.items[0].concealed);  // raw markup drawn: underlined in place
        // A bare URL is its own display text either way, and prose
        // around a link survives intact.
        CHECK(is(cell_text("see https://example.org/x now", true, &links), "see https://example.org/x now"));
        CHECK(links.len == 1 && links.items[0].start == 4 && links.items[0].end == 25);
        CHECK(!links.items[0].concealed);
        CHECK(is(cell_text("plain text", true, &links), "plain text"));
        CHECK(links.len == 0);
        CHECK(is(cell_text("a [[x][one]] b [[y][two]] c", true, &links), "a one b two c"));
        CHECK(links.len == 2);
        CHECK(links.items[0].start == 2 && links.items[0].end == 5 && eqs(&links.items[0].target, "x"));
        CHECK(links.items[1].start == 8 && links.items[1].end == 11 && eqs(&links.items[1].target, "y"));
        org_table_cell_links_free(&links);
    }
    {
        // The bug this section exists for: a table of link cells whose
        // *descriptions* fit inside the budget must not wrap at all. The
        // same rows measured as raw markup ran to 109 columns and got
        // re-budgeted, hard-splitting the URL inside the markup.
        RowArray rows = ARRAY_INIT;
        const char *targets[] = {"file:docs/keybindings.org", "file:docs/lua-api.org"};
        const char *descs[] = {"Keybindings and commands", "Lua API"};
        const char *notes[] = {"every key and =:= command", "the =mep.*= table"};
        for (size_t i = 0; i < 2; i++) {
            OrgDocTableCells body = new_row();
            array_resize(&body.links, 2);
            Str markup = str_printf("[[%s][%s]]", targets[i], descs[i]);
            strlist_push(&body.cells, cell_text(str_cstr(&markup), true, &body.links.items[0]));
            str_free(&markup);
            strlist_push(&body.cells, cell_text(notes[i], true, &body.links.items[1]));
            array_push(&rows, body);
        }
        const OrgDocTableWrapPlan *plan = plan_wrap(rows.items, rows.len, 80, 0);
        CHECK(!plan->wrapped);
        CHECK(plan->col_widths.items[0] == 24);  // "Keybindings and commands", not the 55-column markup
        CHECK(plan->rows.items[0].len == 1);
        const OrgDocTableWrapLine *line0 = &plan->rows.items[0].items[0];
        CHECK(eqs(&line0->text, "| Keybindings and commands | every key and =:= command |"));
        // The link comes back in the *rendered* line's columns, as one
        // run over the whole description rather than one span per word.
        CHECK(line0->links.len == 1);
        CHECK(line0->links.items[0].col_start == 2);
        CHECK(line0->links.items[0].col_end == 26);
        CHECK(eqs(&line0->links.items[0].target, "file:docs/keybindings.org"));
        CHECK(substr_is(str_view(&line0->text), 2, 24, "Keybindings and commands"));
        // `wrapped` is false here, but the layout is still complete and
        // still narrower than the stored rows -- which is the signal
        // OrgTableWrapScan draws it by, to close the gutter the file's
        // markup-width padding leaves in the link column.
        const char *stored = "| [[file:docs/keybindings.org][Keybindings and commands]] | every key and =:= command |";
        CHECK(width_of(str_view(&line0->text)) == 56);
        CHECK(width_of(str_view(&line0->text)) < width_c(stored));
        rows_free(&rows);
    }
    {
        // The other side of that signal: an aligned table with no links
        // lays out to exactly what is already stored, so
        // OrgTableWrapScan leaves it drawing its own text and nothing
        // about a link-free table changes.
        RowArray rows = ARRAY_INIT;
        OrgDocTableCells head = new_row();
        push_cell(&head, "Key");
        push_cell(&head, "Value");
        array_push(&rows, head);
        OrgDocTableCells body = new_row();
        push_cell(&body, "a");
        push_cell(&body, "bb");
        array_push(&rows, body);

        const OrgDocTableWrapPlan *plan = plan_wrap(rows.items, rows.len, 80, 0);
        CHECK(!plan->wrapped);
        CHECK(eqs(&plan->rows.items[0].items[0].text, "| Key | Value |"));
        CHECK(width_of(str_view(&plan->rows.items[0].items[0].text)) == width_c("| Key | Value |"));
        for (size_t r = 0; r < plan->rows.len; r++) {
            const OrgDocTableWrapLineArray *row_lines = &plan->rows.items[r];
            for (size_t k = 0; k < row_lines->len; k++) CHECK(row_lines->items[k].links.len == 0);
        }
        rows_free(&rows);
    }
    {
        // A description that has to wrap: each line reports only the
        // part of the link that landed on it, and both parts point at
        // the same target.
        RowArray rows = ARRAY_INIT;
        OrgDocTableCells body = new_row();
        array_resize(&body.links, 2);
        strlist_push(&body.cells, cell_text("[[file:a.org][alpha beta gamma delta]]", true, &body.links.items[0]));
        strlist_push(&body.cells,
                     cell_text("a second column of prose long enough to force the first one to give up columns", true,
                               &body.links.items[1]));
        array_push(&rows, body);

        const OrgDocTableWrapPlan *plan = plan_wrap(rows.items, rows.len, 40, 0);
        CHECK(plan->wrapped);
        CHECK(plan->rows.items[0].len > 1);
        int link_lines = 0;
        for (size_t k = 0; k < plan->rows.items[0].len; k++) {
            const OrgDocTableWrapLine *l = &plan->rows.items[0].items[k];
            for (size_t q = 0; q < l->links.len; q++) {
                const OrgDocTableWrapLink *lk = &l->links.items[q];
                CHECK(eqs(&lk->target, "file:a.org"));
                CHECK(lk->col_start >= 0 && lk->col_end <= (int)l->text.len);
                CHECK(lk->col_end > lk->col_start);
                // Every column the span claims is text the link put
                // there, never the cell's padding or a `|`.
                for (int c = lk->col_start; c < lk->col_end; c++) CHECK(l->text.ptr[(size_t)c] != '|');
            }
            if (l->links.len != 0) link_lines++;
        }
        CHECK(link_lines > 1);  // the description really did span lines
        rows_free(&rows);
    }

    // --- Org inline images: the drawn figure's geometry (org_image_layout_for).
    {
        // The default metrics of the built-in font: a 22px line height
        // with a ~0.52 advance ratio, and a pane wider than org's own
        // 80-column text width.
        const float cw = 11.44f, lh = 22.0f;
        const float text_w = 80.0f * cw;
        const float target_w = 80.0f * ORG_IMAGE_WIDTH_FRACTION * cw;

        // A figure wider than the target is scaled down to exactly it,
        // and centered in the 80-column text column -- so the gaps on
        // either side are equal, and the one on the left is real.
        OrgImageLayout wide = image_layout(1600, 900, cw, lh, 120, 80);
        CHECK(wide.width > target_w - 0.5f && wide.width < target_w + 0.5f);
        CHECK(wide.height > 0.0f);
        // Aspect preserved.
        CHECK(wide.height > wide.width * 900.0f / 1600.0f - 0.5f);
        CHECK(wide.height < wide.width * 900.0f / 1600.0f + 0.5f);
        const float expect_off = (text_w - wide.width) * 0.5f;
        CHECK(wide.offset_x > expect_off - 0.5f && wide.offset_x < expect_off + 0.5f);
        // No dead space: the reserved band is the drawn height rounded
        // up to whole line-heights, never more.
        CHECK((float)wide.slots * lh >= wide.height);
        CHECK((float)(wide.slots - 1) * lh < wide.height);
    }
    {
        const float cw = 11.44f, lh = 22.0f;
        // A figure already narrower than the target keeps its own size
        // rather than being stretched up to fill the column.
        OrgImageLayout small = image_layout(64, 64, cw, lh, 120, 80);
        CHECK(small.width > 63.5f && small.width < 64.5f);
        CHECK(small.height > 63.5f && small.height < 64.5f);
        CHECK(small.slots == 3);  // ceil(64 / 22)
        CHECK(small.offset_x > 0.0f);
    }
    {
        const float cw = 11.44f, lh = 22.0f;
        // A very tall portrait shrinks to the height ceiling instead of
        // claiming screenfuls -- and still reserves exactly what it draws.
        OrgImageLayout tall = image_layout(100, 100000, cw, lh, 120, 80);
        CHECK(tall.slots == ORG_IMAGE_MAX_SLOTS);
        CHECK((float)tall.slots * lh >= tall.height);
        CHECK(tall.width < 100.0f);  // scaled down together with the height
    }
    {
        const float cw = 11.44f, lh = 22.0f;
        // A pane narrower than org's text width clamps both the target
        // width and the column the figure is centered in, so nothing
        // overflows and the offset stays non-negative.
        OrgImageLayout narrow = image_layout(1600, 900, cw, lh, 20, 80);
        CHECK(narrow.width <= 20.0f * cw + 0.5f);
        CHECK(narrow.offset_x >= 0.0f);
        CHECK(narrow.offset_x + narrow.width <= 20.0f * cw + 0.5f);
    }
    {
        const float cw = 11.44f, lh = 22.0f;
        // Unknown dimensions (a header that couldn't be sniffed) fall
        // back to a fixed, modest band rather than 0 or a screenful.
        OrgImageLayout unknown = image_layout(0, 0, cw, lh, 120, 80);
        CHECK(unknown.slots == ORG_IMAGE_UNKNOWN_SLOTS);
        // `:set textwidth` is what the figure is measured against, and
        // `textwidth=0` falls back to org's conventional 80.
        OrgImageLayout tw60 = image_layout(1600, 900, cw, lh, 200, 60);
        CHECK(tw60.width < image_layout(1600, 900, cw, lh, 200, 80).width);
        OrgImageLayout tw0 = image_layout(1600, 900, cw, lh, 200, 0);
        CHECK(tw0.width > image_layout(1600, 900, cw, lh, 200, 80).width - 0.5f);
        CHECK(tw0.width < image_layout(1600, 900, cw, lh, 200, 80).width + 0.5f);
        // Degenerate metrics must not divide by zero or go negative.
        OrgImageLayout degenerate = image_layout(100, 100, 0.0f, 0.0f, 0, 0);
        CHECK(degenerate.slots >= 1);
        CHECK(degenerate.width > 0.0f);
        CHECK(degenerate.offset_x >= 0.0f);
    }


    // --- Per-src-block LSP status line (<leader>ots): the wording and
    // the severity ranking DrawPane draws along a src card's bottom edge,
    // from the facts Lua's mep.org_lsp_status_scan reports for the block.
    {
        // Nothing will ever attach: say why, and name the language, since
        // the card's title bar is the only other place it appears.
        OrgLspStatus none;
        org_lsp_status_init(&none);
        str_set(&none.lang, SV_LIT("sh"));
        CHECK(is(lsp_status(&none), "LSP: no server for sh"));
        CHECK(lsp_tone(&none) == ORG_LSP_TONE_MUTED);
        // A `#+begin_src` with no language tag at all.
        OrgLspStatus bare;
        org_lsp_status_init(&bare);
        CHECK(is(lsp_status(&bare), "LSP: no language set"));
        // A server that resolved but a state that says otherwise is still
        // an "unsupported" line -- the two facts can't disagree.
        OrgLspStatus stale;
        org_lsp_status_init(&stale);
        stale.state = ORG_LSP_READY;
        str_set(&stale.lang, SV_LIT("python"));
        CHECK(is(lsp_status(&stale), "LSP: no server for python"));
        org_lsp_status_free(&stale);
        org_lsp_status_free(&bare);
        org_lsp_status_free(&none);
    }
    {
        OrgLspStatus st;
        org_lsp_status_init(&st);
        str_set(&st.lang, SV_LIT("python"));
        str_set(&st.server, SV_LIT("pyright"));
        st.state = ORG_LSP_IDLE;
        // Idle is the resting state of a block no LSP feature has run
        // in yet -- not a fault, and the line says what would attach it.
        CHECK(is(lsp_status(&st), "pyright: idle (attaches on first use)"));
        CHECK(lsp_tone(&st) == ORG_LSP_TONE_MUTED);
        st.state = ORG_LSP_STARTING;
        CHECK(is(lsp_status(&st), "pyright: starting..."));
        CHECK(lsp_tone(&st) == ORG_LSP_TONE_MUTED);
        // A client that was started and is gone is a real fault.
        st.state = ORG_LSP_EXITED;
        CHECK(is(lsp_status(&st), "pyright: not running"));
        CHECK(lsp_tone(&st) == ORG_LSP_TONE_WARN);
        org_lsp_status_free(&st);
    }
    {
        OrgLspStatus st;
        org_lsp_status_init(&st);
        str_set(&st.lang, SV_LIT("python"));
        str_set(&st.server, SV_LIT("pyright"));
        st.state = ORG_LSP_READY;
        CHECK(is(lsp_status(&st), "pyright: ready, no diagnostics"));
        CHECK(lsp_tone(&st) == ORG_LSP_TONE_OK);
        // Singular/plural, and only the categories that actually have
        // findings -- a clean category must not print "0 warnings".
        st.errors = 1;
        CHECK(is(lsp_status(&st), "pyright: ready, 1 error"));
        CHECK(lsp_tone(&st) == ORG_LSP_TONE_ERROR);
        st.errors = 2;
        st.warnings = 1;
        st.hints = 3;
        CHECK(is(lsp_status(&st), "pyright: ready, 2 errors, 1 warning, 3 hints"));
        CHECK(lsp_tone(&st) == ORG_LSP_TONE_ERROR);
        // Warnings alone rank below errors but above a healthy line.
        st.errors = 0;
        CHECK(is(lsp_status(&st), "pyright: ready, 1 warning, 3 hints"));
        CHECK(lsp_tone(&st) == ORG_LSP_TONE_WARN);
        // Hints alone never raise the tone: they are information, not a
        // problem, and a page of blocks shouldn't glow for them.
        st.warnings = 0;
        CHECK(is(lsp_status(&st), "pyright: ready, 3 hints"));
        CHECK(lsp_tone(&st) == ORG_LSP_TONE_OK);
        st.hints = 1;
        CHECK(is(lsp_status(&st), "pyright: ready, 1 hint"));
        org_lsp_status_free(&st);
    }
    {
        // The Lua bridge's state names, and the fallback for anything
        // this side doesn't know -- an unrecognized name must degrade to
        // "nothing is attached here", never to a confident "ready".
        CHECK(state_from("idle") == ORG_LSP_IDLE);
        CHECK(state_from("starting") == ORG_LSP_STARTING);
        CHECK(state_from("ready") == ORG_LSP_READY);
        CHECK(state_from("exited") == ORG_LSP_EXITED);
        CHECK(state_from("unsupported") == ORG_LSP_UNSUPPORTED);
        CHECK(state_from("") == ORG_LSP_UNSUPPORTED);
        CHECK(state_from("Ready") == ORG_LSP_UNSUPPORTED);
    }
    {
        // The card play button (DrawPane's own control): what it decides,
        // and the wording of the tooltip that explains it.
        OrgDocBlockPlayInput in;
        in.is_src = true;
        in.closed = true;
        in.lang = SV_LIT("python");
        in.eval_arg = SV_LIT("");
        CHECK(org_block_play_for(&in) == ORG_BLOCK_PLAY_READY);
        CHECK(is(play_hint(&in), "Run this python block (C-c C-c)"));
        // A block still being typed has no body to run yet.
        in.closed = false;
        CHECK(org_block_play_for(&in) == ORG_BLOCK_PLAY_HIDDEN);
        CHECK(play_hint(&in).len == 0);
        // Nothing but src runs -- `quote`/`example`/`export` get a card,
        // not a button.
        in.closed = true;
        in.is_src = false;
        CHECK(org_block_play_for(&in) == ORG_BLOCK_PLAY_HIDDEN);
        in.is_src = true;
        // No language tag: mep_org_babel_resolve_lang has nothing to look
        // up, so the button must not offer a run it can't make.
        in.lang = SV_LIT("");
        CHECK(org_block_play_for(&in) == ORG_BLOCK_PLAY_DISABLED);
        CHECK(is(play_hint(&in), "No language on this block -- nothing to run"));
        // The `:eval` gate, exactly as mep.org_babel_execute reads it:
        // `no`/`never` refuse, and every other value (`no-export`,
        // `query`, ...) still runs on an explicit request.
        in.lang = SV_LIT("sh");
        in.eval_arg = SV_LIT("no");
        CHECK(org_block_play_for(&in) == ORG_BLOCK_PLAY_DISABLED);
        CHECK(is(play_hint(&in), "Blocked by :eval no"));
        in.eval_arg = SV_LIT("never");
        CHECK(org_block_play_for(&in) == ORG_BLOCK_PLAY_DISABLED);
        CHECK(is(play_hint(&in), "Blocked by :eval never"));
        in.eval_arg = SV_LIT("no-export");
        CHECK(org_block_play_for(&in) == ORG_BLOCK_PLAY_READY);
        in.eval_arg = SV_LIT("query");
        CHECK(org_block_play_for(&in) == ORG_BLOCK_PLAY_READY);
        // Deliberately literal: the execution path matches these two
        // words verbatim, so a case-folding button here would claim a
        // block is blocked while C-c C-c happily ran it.
        in.eval_arg = SV_LIT("NO");
        CHECK(org_block_play_for(&in) == ORG_BLOCK_PLAY_READY);
    }

    {
        // --- Block settings: which kinds get a gear at all. `src` takes
        // the whole header-arg vocabulary, `example` takes the same line
        // switches, and nothing else has options to set.
        CHECK(has_settings("src"));
        CHECK(has_settings("example"));
        CHECK(!has_settings("quote"));
        CHECK(!has_settings("export"));
        CHECK(!has_settings(""));
        CHECK(specs_for("quote", "")->len == 0);
        // An example block's whole list is the four switches.
        const OrgDocHeaderArgSpecArray *ex = specs_for("example", "");
        CHECK(ex->len == 4);
        CHECK(eqs(&ex->items[0].key, "-n"));
        CHECK(ex->items[0].kind == ORG_HEADER_ARG_SWITCH);
        CHECK(eqs(&ex->items[0].section, "Display"));
        CHECK(ex->items[1].section.len == 0);  // continues the same section
    }
    {
        // The catalog is common-args-then-language: the same core list
        // for every src block, plus only the family's own options.
        // (find_spec, above, finds one option's spec in a catalog.)
        const OrgDocHeaderArgSpecArray *py = specs_for("src", "python");
        CHECK(find_spec(py, "results") != NULL);
        CHECK(find_spec(py, "exports") != NULL);
        CHECK(find_spec(py, "tangle") != NULL);
        CHECK(find_spec(py, "return") != NULL);  // ob-python's own
        CHECK(find_spec(py, "width") == NULL);   // R's, not python's
        CHECK(find_spec(py, "-n") != NULL);      // the switches come last
        CHECK(eqs(&py->items[0].facet, "collection"));
        // The four `:results` rows are one key split four ways, so a
        // popup row can own a facet instead of the whole value.
        CHECK(eqs(&py->items[0].key, "results") && eqs(&py->items[1].key, "results") &&
              eqs(&py->items[2].key, "results") && eqs(&py->items[3].key, "results"));
        CHECK(eqs(&py->items[1].facet, "type") && eqs(&py->items[2].facet, "format") &&
              eqs(&py->items[3].facet, "handling"));
        // Language families, including the aliases that share a backend.
        CHECK(find_spec(specs_for("src", "R"), "width") != NULL);
        CHECK(find_spec(specs_for("src", "C++"), "namespaces") != NULL);
        CHECK(find_spec(specs_for("src", "bash"), "cmdline") != NULL);
        CHECK(find_spec(specs_for("src", "sqlite"), "engine") != NULL);
        CHECK(find_spec(specs_for("src", "maxima"), "display2d") != NULL);
        // `:width`/`:height` are R's *and* maxima's, sized in different
        // units by different graphics devices -- one key, two families.
        CHECK(find_spec(specs_for("src", "maxima"), "width") != NULL);
        CHECK(find_spec(specs_for("src", "maxima"), "units") == NULL);
        CHECK(find_spec(specs_for("src", "gap"), "screen-width") != NULL);
        CHECK(find_spec(specs_for("src", "gap"), "packages") != NULL);
        // GAP's own display width, not maxima's -- neither family sees the
        // other's spelling of "how wide is the output".
        CHECK(find_spec(specs_for("src", "gap"), "linel") == NULL);
        CHECK(find_spec(specs_for("src", "maxima"), "screen-width") == NULL);
        // A language with no backend-specific args still gets the common
        // list rather than an invented one.
        const OrgDocHeaderArgSpecArray *lua_specs = specs_for("src", "lua");
        CHECK(find_spec(lua_specs, "exports") != NULL);
        CHECK(find_spec(lua_specs, "includes") == NULL);
        // A numeric option carries the range j/k moves in.
        const OrgDocHeaderArgSpec *width = find_spec(specs_for("src", "r"), "width");
        CHECK(width != NULL);
        CHECK(width->kind == ORG_HEADER_ARG_NUMBER);
        CHECK(width->default_value == 7.0);
        CHECK(width->min_value == 1.0);
    }
    {
        // --- `:results` facets: four independent word classes in one value.
        CHECK(facet_of_is("output", "collection"));
        CHECK(facet_of_is("table", "type"));
        CHECK(facet_of_is("raw", "format"));
        CHECK(facet_of_is("silent", "handling"));
        CHECK(facet_of_is("OUTPUT", "collection"));  // org itself is case-insensitive here
        CHECK(facet_of_is("nonsense", ""));
        CHECK(is(facet_value("output table replace", "type"), "table"));
        CHECK(facet_value("output table replace", "format").len == 0);
        CHECK(facet_value("", "collection").len == 0);
        // Writing one facet leaves the others exactly where they were.
        CHECK(is(with_facet("output table", "type", "list"), "output list"));
        CHECK(is(with_facet("output table", "format", "raw"), "output table raw"));
        CHECK(is(with_facet("", "collection", "value"), "value"));
        // Clearing a facet drops just that word.
        CHECK(is(with_facet("output table", "type", ""), "output"));
        CHECK(with_facet("output", "collection", "").len == 0);
        // A word from no class at all is kept: this rewrite owns one
        // facet, not the whole value.
        CHECK(is(with_facet("output mystery", "collection", "value"), "value mystery"));
    }
    {
        // --- Writing one argument back into the line it lives on.
        // Appended when the block doesn't have it yet.
        CHECK(is(set_arg_on_line("#+begin_src python", "results", "output"), "#+begin_src python :results output"));
        // Replaced where it sits, with everything after it left alone.
        CHECK(is(set_arg_on_line("#+begin_src python :results value :exports both", "results", "output"),
                 "#+begin_src python :results output :exports both"));
        // An empty value removes the argument -- from the middle...
        CHECK(is(set_arg_on_line("#+begin_src python :results value :exports both", "results", ""),
                 "#+begin_src python :exports both"));
        // ...and from the end, without leaving the separator behind.
        CHECK(is(set_arg_on_line("#+begin_src python :exports both", "exports", ""), "#+begin_src python"));
        // Removing something that was never there changes nothing.
        CHECK(is(set_arg_on_line("#+begin_src python", "exports", ""), "#+begin_src python"));
        // Keys match without regard to case, the way org reads them.
        CHECK(is(set_arg_on_line("#+begin_src python :RESULTS value", "results", "output"),
                 "#+begin_src python :results output"));
        // The language tag and any switches sit before the arguments and
        // are never mistaken for one.
        CHECK(is(set_arg_on_line("#+begin_src python -n", "eval", "no"), "#+begin_src python -n :eval no"));
        // A quoted value holding a colon is one value, not two arguments.
        CHECK(is(set_arg_on_line("#+begin_src sh :dir \"a :b\" :eval yes", "eval", "no"),
                 "#+begin_src sh :dir \"a :b\" :eval no"));
        // Indentation is preserved (a block nested under a list item).
        CHECK(is(set_arg_on_line("  #+begin_src python", "cache", "yes"), "  #+begin_src python :cache yes"));
        // A `#+HEADER:` line is the other place an argument lives, and
        // its own colon is part of the keyword, not an argument.
        CHECK(is(set_arg_on_line("#+HEADER: :var x=1", "var", "y=2"), "#+HEADER: :var y=2"));
        CHECK(is(set_arg_on_line("#+HEADER: :var x=1", "cache", "yes"), "#+HEADER: :var x=1 :cache yes"));
        // Anything that is neither is left alone rather than guessed at.
        CHECK(is(set_arg_on_line("print('hello')", "eval", "no"), "print('hello')"));
        CHECK(is(set_arg_on_line("#+begin_src python", "", "x"), "#+begin_src python"));
    }
    {
        // --- Values that would be reparsed as two arguments get quoted;
        // multi-word values that org reads as one must not be.
        CHECK(is(quote_value("out.png"), "out.png"));
        CHECK(is(quote_value("my plot.png"), "my plot.png"));
        CHECK(is(quote_value("output table"), "output table"));
        CHECK(is(quote_value("a :b"), "\"a :b\""));
        CHECK(is(quote_value(":x"), "\":x\""));
        CHECK(is(quote_value("\"a :b\""), "\"a :b\""));  // already quoted
        CHECK(quote_value("").len == 0);
        CHECK(is(quote_value("http://example.com"), "http://example.com"));
    }
    {
        // --- Numbers: j/k stepping, clamped, and what an unset option does.
        CHECK(is(format_number(7.0), "7"));
        CHECK(is(format_number(6.5), "6.5"));
        OrgDocHeaderArgSpec spec;
        org_header_arg_spec_init(&spec);
        spec.kind = ORG_HEADER_ARG_NUMBER;
        spec.min_value = 1.0;
        spec.max_value = 10.0;
        spec.step = 1.0;
        spec.default_value = 7.0;
        // The first press on an unset option lands *on* the default, in
        // either direction -- it is the value someone opening this row
        // most likely wants, and one more press moves off it.
        CHECK(is(step_number(&spec, "", 1), "7"));
        CHECK(is(step_number(&spec, "", -1), "7"));
        CHECK(is(step_number(&spec, "7", 1), "8"));
        CHECK(is(step_number(&spec, "7", -1), "6"));
        CHECK(is(step_number(&spec, "10", 1), "10"));  // clamped
        CHECK(is(step_number(&spec, "1", -1), "1"));
        // A value that isn't wholly a number (an elisp form, a typo) is
        // treated as unset rather than half-parsed and mangled.
        CHECK(is(step_number(&spec, "(fig-width)", 1), "7"));
        CHECK(is(step_number(&spec, "7in", 1), "7"));
        org_header_arg_spec_free(&spec);
    }
    {
        // --- Bare line switches, which live before the first `:key`.
        CHECK(!has_switch("#+begin_src python", "-n"));
        CHECK(has_switch("#+begin_src python -n", "-n"));
        CHECK(!has_switch("#+begin_src python -n", "+n"));
        CHECK(is(set_switch("#+begin_src python", "-n", true), "#+begin_src python -n"));
        // Added at the end of the switch region: after the language,
        // before the arguments, which is where org reads them.
        CHECK(is(set_switch("#+begin_src python :results output", "-n", true),
                 "#+begin_src python -n :results output"));
        CHECK(is(set_switch("#+begin_example", "-n", true), "#+begin_example -n"));
        // Removed with one separator, from the middle of a run...
        CHECK(is(set_switch("#+begin_src python -n -r :eval no", "-n", false), "#+begin_src python -r :eval no"));
        // ...and from the end of the line.
        CHECK(is(set_switch("#+begin_src python -n", "-n", false), "#+begin_src python"));
        // Setting what is already set (or clearing what isn't) is a no-op.
        CHECK(is(set_switch("#+begin_src python -n", "-n", true), "#+begin_src python -n"));
        CHECK(is(set_switch("#+begin_src python", "-n", false), "#+begin_src python"));
        // A `#+HEADER:` line has no switch region at all.
        CHECK(!has_switch("#+HEADER: -n", "-n"));
        CHECK(is(set_switch("#+HEADER: :var x=1", "-n", true), "#+HEADER: :var x=1"));
    }

    {
        // --- Header-arg reading: the whole value, not just its first word.
        const StrView args = SV_LIT(":dir ~/my notes :flags -O2 -Wall :eval no");
        CHECK(is(arg_value(args, "dir"), "~/my notes"));
        CHECK(is(arg_value(args, "flags"), "-O2 -Wall"));
        CHECK(is(arg_value(args, "eval"), "no"));
        CHECK(arg_value(args, "session").len == 0);
        CHECK(arg_present(args, "eval"));
        CHECK(!arg_present(args, "session"));
        // A quoted value keeps its interior colon, and loses its quotes.
        CHECK(is(arg_value_c(":file \"a: b.png\" :eval yes", "file"), "a: b.png"));
        // `:file` must not be answered by `:file-ext`, nor the reverse.
        CHECK(arg_value_c(":file-ext png", "file").len == 0);
        CHECK(is(arg_value_c(":file-ext png", "file-ext"), "png"));
        // Key matching ignores case; a bare key has an empty value but is
        // still present.
        CHECK(is(arg_value_c(":EVAL never", "eval"), "never"));
        CHECK(arg_present(SV_LIT(":no-expand"), "no-expand"));
        CHECK(arg_value_c(":no-expand", "no-expand").len == 0);
        // A colon that does not start a token is part of the value.
        CHECK(is(arg_value_c(":var url=https://example.com/x :eval yes", "var"), "url=https://example.com/x"));
        const Pairs *pairs = arg_pairs(SV_LIT(":var a=1 :var b=2 :eval yes"));
        CHECK(pairs->keys.len == 3);
        CHECK(eqs(&pairs->keys.items[0], "var") && eqs(&pairs->values.items[0], "a=1"));
        CHECK(eqs(&pairs->values.items[1], "b=2"));
        CHECK(eqs(&pairs->keys.items[2], "eval"));
    }
    {
        // --- Shell expansion inside a header argument's value: what makes
        // `:flags $(pkg-config --cflags foo)` reach the compiler as real
        // flags. The runner is faked here (run_fake above); lua_bind_org_babel.c
        // supplies the real one (a `/bin/sh -c` capture).
        StrList ran = STRLIST_INIT;
        CHECK(is(expand_c("$(pkg-config --cflags foo)", run_fake, &ran), "-I/opt/foo/include"));
        // Surrounding literal text is kept, and the trailing newline is not.
        CHECK(is(expand_c("-O2 $(echo a) -Wall", run_fake, &ran), "-O2 a -Wall"));
        // Backticks are the same substitution, and nested `$(...)` closes on
        // its own parenthesis rather than the inner one.
        CHECK(is(expand_c("`echo a`", run_fake, &ran), "a"));
        // The nested command is handed over whole -- the shell does its own
        // nesting -- so that is one run, not two.
        CHECK(is(expand_c("$(dirname $(which cc))", run_fake, &ran), "/usr/bin"));
        CHECK(ran.len == 4);
        // Interior newlines fold to spaces so a multi-line output still
        // splits into plain words; trailing ones are dropped outright.
        CHECK(is(expand_c("$(x)", run_lines, NULL), "-a -b"));
        // Environment variables, braced and bare, with no command run at all
        // (run_never CHECKs it is never reached).
        setenv("MEP_TEST_EXPAND", "/opt/mep", 1);
        CHECK(is(expand_c("-I${MEP_TEST_EXPAND}/include", run_never, NULL), "-I/opt/mep/include"));
        CHECK(is(expand_c("-I$MEP_TEST_EXPAND/include", run_never, NULL), "-I/opt/mep/include"));
        // An unset variable expands to nothing, the way the shell does.
        unsetenv("MEP_TEST_UNSET");
        CHECK(is(expand_c("$MEP_TEST_UNSET-x", run_never, NULL), "-x"));
        // A backslash escapes the next `$`/backtick/backslash and nothing
        // else, so ordinary flags carrying either survive untouched.
        CHECK(is(expand_c("\\$(echo a)", run_never, NULL), "$(echo a)"));
        CHECK(is(expand_c("-DPATH=C:\\tmp", run_never, NULL), "-DPATH=C:\\tmp"));
        // A `$` that opens nothing, and an unterminated substitution, stay
        // literal rather than swallowing the rest of the value.
        CHECK(is(expand_c("-Wl,-z,$ -O2", run_never, NULL), "-Wl,-z,$ -O2"));
        CHECK(is(expand_c("$(echo a", run_never, NULL), "$(echo a"));
        CHECK(is(expand_c("`echo a", run_never, NULL), "`echo a"));
        // The cheap pre-check the caller uses to skip the whole pass.
        CHECK(needs_expansion("$(pkg-config --libs foo)"));
        CHECK(needs_expansion("`uname`"));
        CHECK(needs_expansion("$HOME/x"));
        CHECK(!needs_expansion("-O2 -Wall -lm"));
        CHECK(!needs_expansion("\\$(echo a)"));
        // The value as org_header_arg_value hands it over: quotes already gone.
        CHECK(is(expand(arg_value_c(":flags $(pkg-config --cflags foo) :eval yes", "flags"), run_fake, &ran),
                 "-I/opt/foo/include"));
        strlist_free(&ran);
    }
    {
        // --- Merging the layers a block's arguments come from: a
        // file-wide `#+PROPERTY:`, then `#+HEADER:` lines, then the
        // `#+begin_src` line itself. Later wins, except `:var`, which
        // accumulates by name.
        const StrView merged = merge_args(L(":results output :var base=1", ":var x=2", ":results value"));
        CHECK(is(arg_value(merged, "results"), "value"));
        CHECK(arg_pairs(merged)->keys.len == 3);
        StrView base = SV_LIT(""), x = SV_LIT("");
        const Pairs *mp = arg_pairs(merged);
        for (size_t k = 0; k < mp->keys.len; k++) {
            const StrView second = str_view(&mp->values.items[k]);
            if (substr_is(second, 0, 5, "base=")) base = second;
            if (substr_is(second, 0, 2, "x=")) x = second;
        }
        CHECK(is(base, "base=1"));
        CHECK(is(x, "x=2"));
        // Same variable in two layers: the later one wins rather than
        // binding twice.
        const StrView rebound = merge_args(L(":var x=1", ":var x=9"));
        CHECK(arg_pairs(rebound)->keys.len == 1);
        CHECK(is(arg_value(rebound, "var"), "x=9"));
        // A key written with no value survives the round trip as one.
        CHECK((is(merge_args(L(":eval no")), ":eval no")));
    }
    {
        // --- Results bodies: every `:results` word, and `:wrap`.
        const Doc out = L("a", "b");
        OrgDocResultsOptions opts;
        org_results_options_init(&opts);
        // Unset: one line becomes `: x`, several become an example block.
        CHECK((same(dl(results_body(L("only"), &opts)), L(": only"))));
        CHECK((same(dl(results_body(out, &opts)), L("#+begin_example", "a", "b", "#+end_example"))));
        CHECK(!org_results_body_is_raw(&opts));
        // `raw`/`org`: inserted exactly as they stand.
        str_set(&opts.format, SV_LIT("raw"));
        CHECK(same(dl(results_body(out, &opts)), out));
        CHECK(org_results_body_is_raw(&opts));
        // `drawer`, `html`, `latex`, `code`.
        str_set(&opts.format, SV_LIT("drawer"));
        CHECK((same(dl(results_body(out, &opts)), L(":results:", "a", "b", ":end:"))));
        str_set(&opts.format, SV_LIT("html"));
        CHECK((same(dl(results_body(out, &opts)), L("#+begin_export html", "a", "b", "#+end_export"))));
        str_set(&opts.format, SV_LIT("latex"));
        CHECK((same(dl(results_body(out, &opts)), L("#+begin_export latex", "a", "b", "#+end_export"))));
        str_set(&opts.format, SV_LIT("code"));
        str_set(&opts.lang, SV_LIT("python"));
        CHECK((same(dl(results_body(out, &opts)), L("#+begin_src python", "a", "b", "#+end_src"))));
        // `:wrap` beats `:results format`, and closes on the block word
        // alone even when it opened with arguments.
        str_set(&opts.wrap, SV_LIT("src html"));
        CHECK((same(dl(results_body(out, &opts)), L("#+begin_src html", "a", "b", "#+end_src"))));
        str_set(&opts.wrap, SV_LIT("example"));
        CHECK((same(dl(results_body(out, &opts)), L("#+begin_example", "a", "b", "#+end_example"))));
        org_results_options_free(&opts);
    }
    {
        // --- `:results` types.
        OrgDocResultsOptions opts;
        org_results_options_init(&opts);
        str_set(&opts.type, SV_LIT("list"));
        CHECK((same(dl(results_body(L("x", "y"), &opts)), L("- x", "- y"))));
        // `scalar` refuses every interpretation, including the example
        // fence a multi-line result would otherwise get.
        str_set(&opts.type, SV_LIT("scalar"));
        CHECK((same(dl(results_body(L("a,b", "c,d"), &opts)), L(": a,b", ": c,d"))));
        CHECK((same(dl(results_body(L("1"), &opts)), L(": 1"))));
        // `verbatim` refuses the interpretation *and* the quoting: the
        // output lands exactly as the block wrote it, which is what gets
        // a maxima block's own `$$...$$` into the buffer as math.
        str_set(&opts.type, SV_LIT("verbatim"));
        CHECK((same(dl(results_body(L("a,b", "c,d"), &opts)), L("a,b", "c,d"))));
        CHECK(org_results_body_is_raw(&opts));
        // A `:file` link is inserted untouched whatever else is set.
        str_set(&opts.type, SV_LIT(""));
        str_set(&opts.format, SV_LIT("raw"));
        opts.file_link = true;
        CHECK((same(dl(results_body(L("[[file:p.png]]"), &opts)), L("[[file:p.png]]"))));
        org_results_options_free(&opts);
    }
    {
        // --- Tables: auto-detected separator, `:sep`, `:colnames no`.
        CHECK((same(dl(results_table(L("a,b", "c,d"), "", true)), L("| a | b |", "|---+---|", "| c | d |"))));
        CHECK((same(dl(results_table(L("a,b", "c,d"), "", false)), L("| a | b |", "| c | d |"))));
        CHECK((same(dl(results_table(L("a|b"), "|", true)), L("| a | b |"))));
        CHECK((same(dl(results_table(L("a\tb"), "\\t", true)), L("| a | b |"))));
        // A tab anywhere wins over a comma, and output with neither is
        // left alone rather than forced into a one-column table.
        CHECK((same(dl(results_table(L("a,b\tc"), "", true)), L("| a,b | c |"))));
        CHECK((same(dl(results_table(L("plain"), "", true)), L("plain"))));
        // Reached through the full options path too.
        OrgDocResultsOptions opts;
        org_results_options_init(&opts);
        str_set(&opts.type, SV_LIT("table"));
        str_set(&opts.sep, SV_LIT(","));
        opts.colnames = false;
        CHECK((same(dl(results_body(L("1,2"), &opts)), L("| 1 | 2 |"))));
        org_results_options_free(&opts);
    }
    {
        // --- Reading the options off a header-args string.
        OrgDocResultsOptions opts;
        org_results_options_init(&opts);
        org_results_options_from(SV_LIT(":results output table replace :sep , :colnames no"), SV_LIT("R"), &opts);
        CHECK(eqs(&opts.collection, "output"));
        CHECK(eqs(&opts.type, "table"));
        CHECK(eqs(&opts.handling, "replace"));
        CHECK(eqs(&opts.sep, ","));
        CHECK(!opts.colnames);
        CHECK(eqs(&opts.lang, "R"));
        CHECK(opts.format.len == 0);
        org_results_options_free(&opts);
    }
    {
        // --- Noweb: when it expands, and what it expands to.
        CHECK(!noweb_in("", "eval"));
        CHECK(!noweb_in("no", "eval"));
        CHECK(noweb_in("yes", "eval"));
        CHECK(noweb_in("yes", "tangle"));
        CHECK(noweb_in("tangle", "tangle"));
        CHECK(!noweb_in("tangle", "eval"));
        CHECK(noweb_in("eval", "eval"));
        CHECK(!noweb_in("eval", "tangle"));
        CHECK(noweb_in("no-export", "eval"));
        CHECK(!noweb_in("no-export", "export"));

        StrMap blocks;
        strmap_init(&blocks, sizeof(StrView));
        put_block(&blocks, "helper", "def helper():\n    return 1");
        // A reference on its own line carries its indentation onto every
        // expanded line -- the whole point in Python.
        CHECK((same(dl(noweb(L("class C:", "    <<helper>>"), &blocks, "", 8)),
                    L("class C:", "    def helper():", "        return 1"))));
        // Unresolved references are left exactly as written.
        CHECK((same(dl(noweb(L("<<missing>>"), &blocks, "", 8)), L("<<missing>>"))));
        // References nest.
        put_block(&blocks, "outer", "<<helper>>");
        CHECK((same(dl(noweb(L("<<outer>>"), &blocks, "", 8)), L("def helper():", "    return 1"))));
        // A self-reference terminates at the depth limit instead of hanging.
        put_block(&blocks, "loop", "<<loop>>");
        CHECK((same(dl(noweb(L("<<loop>>"), &blocks, "", 4)), L("<<loop>>"))));
        // Arguments are accepted so the reference still resolves.
        CHECK((same(dl(noweb(L("<<helper(1)>>"), &blocks, "", 8)), L("def helper():", "    return 1"))));
        strmap_free(&blocks);
    }
    {
        // --- Display switches.
        OrgBlockSwitches sw = parse_switches("#+begin_src python");
        CHECK(!sw.number);
        CHECK(sw.strip_refs);
        sw = parse_switches("#+begin_src python -n :results output");
        CHECK(sw.number && !sw.continue_numbers && sw.start == 1);
        sw = parse_switches("#+begin_src python -n 12");
        CHECK(sw.number && sw.start == 12);
        sw = parse_switches("#+begin_example +n");
        CHECK(sw.number && sw.continue_numbers);
        CHECK(!parse_switches("#+begin_src c -k").strip_refs);
        // A `:key` value that happens to read like a switch is not one.
        CHECK(!parse_switches("#+begin_src sh :cmdline -n").number);

        int counter = 1;
        const StrList *numbered = apply_switches(L("a", "b"), parse_switches("#+begin_src c -n"), &counter);
        CHECK((same(dl(numbered), L("1:  a", "2:  b"))));
        CHECK(counter == 3);
        // `+n` picks the count up where the last numbered block left it,
        // across an unnumbered block in between.
        apply_switches(L("plain"), parse_switches("#+begin_src c"), &counter);
        numbered = apply_switches(L("c"), parse_switches("#+begin_src c +n"), &counter);
        CHECK((same(dl(numbered), L("3:  c"))));
        // Numbers are right-aligned to the block's widest.
        counter = 1;
        const StrList *wide = apply_switches(L("a", "b", "c", "d", "e", "f", "g", "h", "i", "j"),
                                             parse_switches("#+begin_src c -n"), &counter);
        CHECK(eqs(&wide->items[0], " 1:  a"));
        CHECK(eqs(&wide->items[9], "10:  j"));
        // `(ref:)` labels go unless `-k` keeps them.
        counter = 1;
        CHECK((same(dl(apply_switches(L("x = 1  (ref:one)"), parse_switches("#+begin_src c"), &counter)),
                    L("x = 1"))));
        counter = 1;
        CHECK((same(dl(apply_switches(L("x = 1  (ref:one)"), parse_switches("#+begin_src c -k"), &counter)),
                    L("x = 1  (ref:one)"))));
        // A `(ref:` that isn't a trailing label stays put.
        counter = 1;
        CHECK((same(dl(apply_switches(L("f((ref:x)) + 1"), parse_switches("#+begin_src c"), &counter)),
                    L("f((ref:x)) + 1"))));
    }
    {
        // --- Tangle options.
        const OrgDocTangleOptions *opts = tangle_from(":tangle out.sh :shebang #!/bin/sh :mkdirp yes :padline no");
        CHECK(eqs(&opts->shebang, "#!/bin/sh"));
        CHECK(opts->mkdirp);
        CHECK(!opts->padline);
        CHECK(opts->comments.len == 0);
        CHECK(tangle_from(":comments no")->comments.len == 0);
        CHECK(eqs(&tangle_from(":comments link")->comments, "link"));
        CHECK(tangle_from("")->padline);

        CHECK(tangle_mode("o755") == 0755);
        CHECK(tangle_mode("#o644") == 0644);
        CHECK(tangle_mode("755") == 0755);
        CHECK(tangle_mode("") == -1);
        CHECK(tangle_mode("o799") == -1);
        CHECK(tangle_mode("rwxr-xr-x") == -1);

        const StrList *open_comment = tangle_comment("link", "# ", "notes.org", "setup", 12, true);
        CHECK(open_comment->len == 1);
        CHECK(eqs(&open_comment->items[0], "# [[file:notes.org::setup][setup]]"));
        const StrList *close_comment = tangle_comment("link", "# ", "notes.org", "setup", 12, false);
        CHECK(eqs(&close_comment->items[0], "# [[file:notes.org::setup][setup]] ends here"));
        // An unnamed block falls back to its row.
        CHECK(eqs(&tangle_comment("link", "// ", "notes.org", "", 12, true)->items[0],
                  "// [[file:notes.org::12][notes.org]]"));
        CHECK(tangle_comment("", "# ", "notes.org", "setup", 1, true)->len == 0);
        CHECK(tangle_comment("no", "# ", "notes.org", "setup", 1, true)->len == 0);
    }
    {
        // --- `:exports`, which defaults to code.
        CHECK(exports_code(""));
        CHECK(!exports_results(""));
        CHECK(exports_code("both") && exports_results("both"));
        CHECK(!exports_code("results") && exports_results("results"));
        CHECK(!exports_code("none") && !exports_results("none"));
    }

    {
        // --- Finding and replacing the results block already under a run.
        const Doc doc = L("#+begin_src sh", "echo hi", "#+end_src", "#+RESULTS:", ": hi", "", "after");
        int start = 0, end = 0;
        CHECK(find_results(doc, 3, &start, &end, false));
        CHECK(start == 4 && end == 5);
        // A named `#+RESULTS: plot` keyword counts, which the old
        // `%s*$`-anchored matcher refused.
        const Doc named = L("#+end_src", "#+RESULTS: plot", "| a | b |", "x");
        CHECK(find_results(named, 1, &start, &end, false));
        CHECK(start == 2 && end == 3);
        // Fenced bodies run to their own closer, whatever `:wrap` named.
        const Doc wrapped = L("#+end_src", "#+RESULTS:", "#+begin_export html", "<b>x</b>", "#+end_export", "tail");
        CHECK(find_results(wrapped, 1, &start, &end, false));
        CHECK(start == 2 && end == 5);
        const Doc drawer = L("#+end_src", "#+RESULTS:", ":results:", "x", ":end:");
        CHECK(find_results(drawer, 1, &start, &end, false));
        CHECK(start == 2 && end == 5);
        // A keyword with nothing under it is just itself.
        const Doc bare = L("#+end_src", "#+RESULTS:", "", "prose");
        CHECK(find_results(bare, 1, &start, &end, false));
        CHECK(start == 2 && end == 2);
        // An unquoted body (`:results raw`/`org`/`verbatim`) has no marker
        // of its own, so it runs to the blank line the way org's own
        // paragraph does -- otherwise a re-run stacks a second copy under
        // the first.
        const Doc raw = L("#+end_src", "#+RESULTS:", "$$x^2$$", "more", "", "after");
        CHECK(find_results(raw, 1, &start, &end, true));
        CHECK(start == 2 && end == 4);
        // ... and stops at the next element even with no blank line.
        const Doc upto = L("#+end_src", "#+RESULTS:", "$$x^2$$", "* Heading");
        CHECK(find_results(upto, 1, &start, &end, true));
        CHECK(start == 2 && end == 3);
        // Without that flag the same lines are prose that happens to sit
        // under an empty keyword, and stay untouched.
        CHECK(find_results(raw, 1, &start, &end, false));
        CHECK(start == 2 && end == 2);
        // A re-run replaces the unquoted body rather than stacking on it.
        CHECK((same(dl(splice(raw, 1, L("#+RESULTS:", "$$y^2$$"), "replace", true)),
                    L("#+end_src", "#+RESULTS:", "$$y^2$$", "", "after"))));
        // Nothing there at all.
        CHECK(!find_results(L("#+end_src", "prose"), 1, &start, &end, false));
    }
    {
        // --- Splicing: replace/append/prepend/none.
        const Doc doc = L("#+end_src", "#+RESULTS:", ": old", "after");
        const Doc block = L("#+RESULTS:", ": new");
        CHECK((same(dl(splice(doc, 1, block, "replace", false)), L("#+end_src", "#+RESULTS:", ": new", "after"))));
        CHECK((same(dl(splice(doc, 1, block, "append", false)),
                    L("#+end_src", "#+RESULTS:", ": old", ": new", "after"))));
        CHECK((same(dl(splice(doc, 1, block, "prepend", false)),
                    L("#+end_src", "#+RESULTS:", ": new", ": old", "after"))));
        CHECK(same(dl(splice(doc, 1, block, "none", false)), doc));
        CHECK(same(dl(splice(doc, 1, block, "silent", false)), doc));
        // With nothing there yet, every writing handling inserts.
        const Doc empty = L("#+end_src", "after");
        CHECK((same(dl(splice(empty, 1, block, "append", false)), L("#+end_src", "#+RESULTS:", ": new", "after"))));
        // Appending to a bare keyword keeps the new body in order.
        const Doc bare = L("#+end_src", "#+RESULTS:", "after");
        CHECK((same(dl(splice(bare, 1, L("#+RESULTS:", ": a", ": b"), "append", false)),
                    L("#+end_src", "#+RESULTS:", ": a", ": b", "after"))));
    }

    {
        // --- `:exports`, over a whole document.
        const Doc doc = L("#+TITLE: t",                           // 1
                          "* one",                                // 2
                          "#+begin_src python",                   // 3
                          "print(1)",                             // 4
                          "#+end_src",                            // 5
                          "#+RESULTS:",                           // 6
                          ": 1",                                  // 7
                          "* two",                                // 8
                          "#+NAME: hidden",                       // 9
                          "#+begin_src python :exports results",  // 10
                          "print(2)",                             // 11
                          "#+end_src",                            // 12
                          "#+RESULTS: hidden",                    // 13
                          ": 2",                                  // 14
                          "* three",                              // 15
                          "#+begin_src python :exports none",     // 16
                          "print(3)",                             // 17
                          "#+end_src",                            // 18
                          "#+RESULTS:",                           // 19
                          ": 3",                                  // 20
                          "tail");                                // 21
        const StrList *gated = export_gates(doc);
        // Default (`code`): the block stays, its results go.
        CHECK((contains(gated, "print(1)")));
        CHECK((!contains(gated, ": 1")));
        // `results`: the results stay, and the code goes along with the
        // `#+NAME:` affiliated with it.
        CHECK((!contains(gated, "print(2)")));
        CHECK((!contains(gated, "#+NAME: hidden")));
        CHECK((contains(gated, ": 2")));
        // `none`: neither.
        CHECK((!contains(gated, "print(3)")));
        CHECK((!contains(gated, ": 3")));
        // Everything that is not a block is untouched.
        CHECK(eqs(&gated->items[0], "#+TITLE: t"));
        CHECK(eqs(&array_last(gated), "tail"));
        CHECK((contains(gated, "* three")));

        // A file-wide `#+PROPERTY:` reaches a block that sets nothing...
        const Doc prop = L("#+PROPERTY: header-args :exports none", "#+begin_src sh", "echo hi", "#+end_src");
        CHECK(export_gates(prop)->len == 1);
        // ...and the block's own value still beats it.
        const Doc override = L("#+PROPERTY: header-args :exports none", "#+begin_src sh :exports code", "echo hi",
                               "#+end_src");
        CHECK(export_gates(override)->len == 4);
        // As does a `#+HEADER:` line between them.
        const Doc hdr = L("#+PROPERTY: header-args :exports none", "#+HEADER: :exports code", "#+begin_src sh",
                          "echo hi", "#+end_src");
        CHECK(export_gates(hdr)->len == 5);
        // A language-scoped property only applies to that language.
        const Doc scoped = L("#+PROPERTY: header-args:python :exports none", "#+begin_src sh", "echo hi",
                             "#+end_src");
        CHECK(export_gates(scoped)->len == 4);
        // An unterminated block is left exactly as it stands.
        const Doc open_block = L("#+begin_src sh :exports none", "echo hi");
        CHECK(same(dl(export_gates(open_block)), open_block));
    }

    {
        // --- LaTeX/math fragments (org_latex_scan) ----------------------
        // (block_at / inline_at, above: a fragment by the row it starts on.)

        // A fragment alone on its line is a block: the preview replaces
        // the row rather than drawing into it.
        const Doc whole = L("$$x = 1$$", "\\[y = 2\\]", "\\(z = 3\\)", "$w = 4$");
        const OrgDocLatexFragments *wf = latex(whole);
        CHECK(wf->blocks.len == 4);
        CHECK(wf->inlines.len == 0);
        CHECK(eqs(&block_at(wf, 1)->body, "$$x = 1$$"));
        CHECK(eqs(&block_at(wf, 2)->body, "\\[y = 2\\]"));
        CHECK(eqs(&block_at(wf, 4)->body, "$w = 4$"));
        CHECK(block_at(wf, 4)->end_row == 4);

        // Indentation does not change that, and the body is the fragment
        // itself, not the row.
        const OrgDocLatexFragments *indented = latex(L("    $$x = 1$$   "));
        CHECK(indented->blocks.len == 1);
        CHECK(eqs(&indented->blocks.items[0].body, "$$x = 1$$"));

        // A `#+begin_pseudocode` block is one display, set the way the
        // wiki's exporter sets it: a left-aligned array of its non-blank
        // lines, any trailing `\\` dropped. It used to be skipped as a
        // literal block, so it showed as raw TeX.
        const OrgDocLatexFragments *pc = latex(L("#+begin_pseudocode", "\\textbf{Repeat} \\\\", "",
                                                 "\\quad x \\gets 1", "#+end_pseudocode", "after $y$ here"));
        CHECK(pc->blocks.len == 1);
        CHECK(block_at(pc, 1) != NULL);
        CHECK(block_at(pc, 1)->end_row == 5);
        CHECK(eqs(&block_at(pc, 1)->body,
                  "\\[\\begin{array}{l}\n\\textbf{Repeat} \\\\\n\\quad x \\gets 1\n\\end{array}\\]"));
        CHECK(pc->inlines.len == 1);
        // Unterminated or empty, it previews nothing -- and its `$` is still not prose.
        CHECK(latex(L("#+begin_pseudocode", "$a$ b"))->blocks.len == 0);
        CHECK(latex(L("#+begin_pseudocode", "$a$ b"))->inlines.len == 0);
        CHECK(latex(L("#+begin_pseudocode", "", "#+end_pseudocode"))->blocks.len == 0);

        // A fragment sharing its row with prose is inline, with the
        // columns the render is drawn into.
        const OrgDocLatexFragments *mid = latex(L("the value $x^2$ matters"));
        CHECK(mid->blocks.len == 0);
        CHECK(mid->inlines.len == 1);
        CHECK(eqs(&mid->inlines.items[0].body, "$x^2$"));
        CHECK(mid->inlines.items[0].parts.len == 1);
        CHECK(mid->inlines.items[0].parts.items[0].row == 1);
        CHECK(mid->inlines.items[0].parts.items[0].col_start == 11);
        CHECK(mid->inlines.items[0].parts.items[0].col_end == 16);

        // The regression this scanner was rewritten for: display math
        // whose `$$` delimiters carry content on their own lines. Org
        // previews it; mep used to require the `$$` to be alone on a line
        // and so showed the whole equation as raw source.
        const Doc display = L("Bayes' theorem:", "", "$$p(\\theta \\mid y) = \\frac{a}{b}",
                              "\\propto p(y \\mid \\theta)$$", "", "and so on");
        const OrgDocLatexFragments *df = latex(display);
        CHECK(df->blocks.len == 1);
        CHECK(df->blocks.items[0].start_row == 3);
        CHECK(df->blocks.items[0].end_row == 4);
        CHECK(eqs(&df->blocks.items[0].body, "$$p(\\theta \\mid y) = \\frac{a}{b}\n\\propto p(y \\mid \\theta)$$"));
        CHECK(df->inlines.len == 0);

        // The `$$` alone on its own line still works, which is what it
        // did before.
        const OrgDocLatexFragments *fenced = latex(L("$$", "x = 1", "$$"));
        CHECK(fenced->blocks.len == 1);
        CHECK(fenced->blocks.items[0].end_row == 3);
        CHECK(eqs(&fenced->blocks.items[0].body, "$$\nx = 1\n$$"));

        // An inline fragment that wraps across a line break gets one part
        // per row: the first is where the single render is drawn, the rest
        // exist so their source can be concealed instead of showing as
        // leftover TeX.
        const Doc wrapped = L("points \\(x_i \\in", "\\mathbb{R}^4\\) in the plane");
        const OrgDocLatexFragments *wr = latex(wrapped);
        CHECK(wr->blocks.len == 0);
        CHECK(wr->inlines.len == 1);
        CHECK(eqs(&wr->inlines.items[0].body, "\\(x_i \\in\n\\mathbb{R}^4\\)"));
        CHECK(wr->inlines.items[0].parts.len == 2);
        CHECK(wr->inlines.items[0].parts.items[0].row == 1);
        CHECK(wr->inlines.items[0].parts.items[0].col_start == 8);
        CHECK(wr->inlines.items[0].parts.items[0].col_end == 17);  // through the row's end
        CHECK(wr->inlines.items[0].parts.items[1].row == 2);
        CHECK(wr->inlines.items[0].parts.items[1].col_start == 1);
        CHECK(wr->inlines.items[0].parts.items[1].col_end == 15);

        // `$..$` wraps the same way, and -- the reason it used to render
        // *wrongly* rather than not at all -- the closing `$` on the
        // second row is no longer free to pair with the next `$` after
        // it, which put a little rendered ", " in the middle of the prose
        // and left the real formula as text.
        const Doc dollar_wrap = L("damping $x \\leftarrow x +", "\\eta v$, $y = 1$ throughout");
        const OrgDocLatexFragments *dw = latex(dollar_wrap);
        CHECK(dw->inlines.len == 2);
        CHECK(eqs(&dw->inlines.items[0].body, "$x \\leftarrow x +\n\\eta v$"));
        CHECK(dw->inlines.items[0].parts.len == 2);
        CHECK(eqs(&dw->inlines.items[1].body, "$y = 1$"));
        CHECK(dw->inlines.items[1].parts.len == 1);

        // Two line breaks inside a `$..$` is where the guess stops being
        // about a formula, so that one is left alone (org's own limit).
        const OrgDocLatexFragments *three = latex(L("a $x +", "y +", "z$ b"));
        CHECK(three->inlines.len == 0);
        CHECK(three->blocks.len == 0);

        // No fragment crosses a paragraph break, which is what stops one
        // unbalanced `$$` from swallowing the rest of the document.
        const OrgDocLatexFragments *unbalanced = latex(L("$$x = 1", "", "prose", "", "more $$ prose"));
        CHECK(unbalanced->blocks.len == 0);
        CHECK(unbalanced->inlines.len == 0);
        // A headline is the same kind of wall.
        const OrgDocLatexFragments *across_head = latex(L("text \\(x", "* Heading", "y\\) text"));
        CHECK(across_head->blocks.len == 0);
        CHECK(across_head->inlines.len == 0);

        // Money is not maths: the disambiguation rules for bare `$`.
        CHECK(latex(L("it cost $5 and then $10 more"))->inlines.len == 0);
        CHECK(latex(L("pay $ x $ now"))->inlines.len == 0);

        // A `$` inside a non-LaTeX block is source code, not maths -- an R
        // block's `iris$Sepal.Length` used to be typeset over the code.
        const Doc src = L("#+begin_src R", "plot(iris$Sepal.Length, iris$Sepal.Width)", "#+end_src");
        CHECK(latex(src)->inlines.len == 0);
        CHECK(latex(src)->blocks.len == 0);
        // A `latex` src block, by contrast, is the fragment.
        const Doc tex_src = L("#+begin_src latex", "\\frac{a}{b}", "#+end_src");
        const OrgDocLatexFragments *ts = latex(tex_src);
        CHECK(ts->blocks.len == 1);
        CHECK(eqs(&ts->blocks.items[0].body, "\\frac{a}{b}"));
        CHECK(ts->blocks.items[0].end_row == 3);
        const Doc latex_block = L("#+BEGIN_LATEX", "\\alpha", "#+END_LATEX");
        CHECK(latex(latex_block)->blocks.len == 1);

        // Display-math environments are whole fragments, `\begin`/`\end`
        // lines included, over however many rows they take.
        const Doc env = L("\\begin{align}", "a &= b \\\\", "c &= d", "\\end{align}");
        const OrgDocLatexFragments *ef = latex(env);
        CHECK(ef->blocks.len == 1);
        CHECK(ef->blocks.items[0].start_row == 1);
        CHECK(ef->blocks.items[0].end_row == 4);
        CHECK(sv_find(str_view(&ef->blocks.items[0].body), SV_LIT("\\end{align}"), 0) != SV_NPOS);
        // A starred one too, and an environment that is not display maths
        // is not a fragment at all.
        CHECK(latex(L("\\begin{equation*}", "x", "\\end{equation*}"))->blocks.len == 1);
        CHECK(latex(L("\\begin{itemize}", "\\item x", "\\end{itemize}"))->blocks.len == 0);

        // Blocks come back in document order even though the two kinds are
        // found in separate passes.
        const Doc mixed = L("$$a$$", "\\begin{equation}", "b", "\\end{equation}", "$$c$$");
        const OrgDocLatexFragments *mf = latex(mixed);
        CHECK(mf->blocks.len == 3);
        CHECK(mf->blocks.items[0].start_row == 1);
        CHECK(mf->blocks.items[1].start_row == 2);
        CHECK(mf->blocks.items[2].start_row == 5);

        // Several fragments on one row, in column order, and an unclosed
        // delimiter between them does not eat them.
        const OrgDocLatexFragments *many = latex(L("$a$ and \\(b\\) and $c$"));
        CHECK(many->inlines.len == 3);
        CHECK(many->inlines.items[0].parts.items[0].col_start == 1);
        CHECK(eqs(&many->inlines.items[1].body, "\\(b\\)"));
        CHECK(eqs(&many->inlines.items[2].body, "$c$"));
        CHECK(inline_at(many, 1, 19) != NULL);
        CHECK(latex(L("an unclosed \\( and $x$ after"))->inlines.len == 1);

        // An empty document, one whose fragment is never closed, and
        // delimiters with nothing between them to typeset.
        CHECK(latex(NO_DOC)->blocks.len == 0);
        CHECK(latex(L("$$"))->blocks.len == 0);
        CHECK(latex(L("$"))->inlines.len == 0);
        CHECK(latex(L("$$$$"))->blocks.len == 0);
        CHECK(latex(L("a \\[\\] b"))->inlines.len == 0);
        // `#+begin_srclatex` is not a latex block.
        CHECK(latex(L("#+begin_srclatex", "\\alpha", "#+end_src"))->blocks.len == 0);
        CHECK(latex(L("#+BEGIN_SRC LaTeX", "\\alpha", "#+END_SRC"))->blocks.len == 1);
    }

    {
        // --- Literal (non-prose) regions (org_literal_spans) ------------
        // What spell checking has to leave alone. `covers` (above) asks the
        // question the callers ask: is this word's column range literal?

        // A src block is literal from its `#+begin_src` through its
        // `#+end_src`, both markers included -- the header line carries a
        // language and arguments, not prose.
        const Doc src = L("Prose above.", "#+begin_src R :results output", "plot(iris$Sepal.Length, iris$Sepal.Width)",
                          "#+end_src", "Prose below.");
        CHECK(!covers(src, 1, 1, 13));
        CHECK(covers(src, 2, 1, 10));
        CHECK(covers(src, 3, 1, 42));
        CHECK(covers(src, 4, 1, 10));
        CHECK(!covers(src, 5, 1, 13));

        // `example` and `export` blocks are literal too.
        CHECK(covers(L("#+begin_example", "Iteration 3", "#+end_example"), 2, 1, 12));
        CHECK(covers(L("#+begin_export html", "<hr>", "#+end_export"), 2, 1, 5));
        // A `quote`, `verse` or any other block is prose and stays checked:
        // fencing text does not stop it being text.
        CHECK(!covers(L("#+begin_quote", "Teh quoted sentance.", "#+end_quote"), 2, 1, 21));
        CHECK(!covers(L("#+begin_abstract", "Teh abstract.", "#+end_abstract"), 2, 1, 14));
        CHECK(!covers(L("#+begin_verse", "Teh verse.", "#+end_verse"), 2, 1, 11));
        // Case and indentation do not matter.
        CHECK(covers(L("  #+BEGIN_SRC python", "  x = 1", "  #+END_SRC"), 2, 3, 8));
        // An unterminated block runs to the end of the document, which is
        // also what it looks like on screen.
        CHECK(covers(L("#+begin_src sh", "echo hi", "echo there"), 3, 1, 11));

        // Fixed-width rows: org's literal output, the shape a `#+RESULTS:`
        // takes. The `#+RESULTS:` keyword itself is not one.
        const Doc res = L("#+RESULTS:", ": posteriro mean 2.07", ":", "after");
        CHECK(covers(res, 2, 3, 12));
        CHECK(covers(res, 3, 1, 2));
        CHECK(!covers(res, 4, 1, 6));
        // A drawer line is not a fixed-width row -- no space after the colon.
        CHECK(!covers(L(":PROPERTIES:"), 1, 1, 13));

        // Inline code objects: org's `=verbatim=` and `~code~`.
        const Doc inl = L("the =weighted_mean_of()= helper and ~iris$Sepal~ too");
        CHECK(covers(inl, 1, 5, 25));
        CHECK(covers(inl, 1, 37, 49));
        CHECK(!covers(inl, 1, 1, 4));    // "the"
        CHECK(!covers(inl, 1, 26, 32));  // "helper"
        // The markers have to look like markup: a bare `=` in prose or
        // maths, and a `~` in a path, are not code.
        CHECK(!covers(L("set x = y and z = w here"), 1, 1, 25));
        CHECK(!covers(L("it lives in ~/src and ~/bin"), 1, 1, 28));
        CHECK(!covers(L("a = b"), 1, 1, 6));
        // An unclosed marker opens nothing.
        CHECK(!covers(L("the =unclosed marker here"), 1, 1, 26));
        // Adjacent spans on one row are found separately.
        const OrgLiteralSpanArray *two = literal_spans(L("=a= and =b="));
        CHECK(two->len == 2);
        CHECK(two->items[0].col_start == 1);
        CHECK(two->items[1].col_start == 9);

        // Inline markup inside a src block is not double-counted as its own
        // span -- the whole row is already literal.
        const OrgLiteralSpanArray *nested = literal_spans(L("#+begin_src sh", "x = ~a~", "#+end_src"));
        CHECK(nested->len == 3);

        // An empty document, and a document with nothing literal in it.
        CHECK(literal_spans(NO_DOC)->len == 0);
        CHECK(literal_spans(L("Just prose.", "", "More prose."))->len == 0);
    }

    // --- The outline skips a block's lines, as org (and the tree-sitter
    //     grammar) do: an example block showing a headline holds no
    //     headline; only `#+end_` with the block's own name closes it, so a
    //     block may hold another; an unclosed `#+begin_` is not a block.
    {
        const Doc doc = L("* One",
                          "#+begin_example",
                          "* Not a headline",
                          "#+end_example",
                          "#+BEGIN_details",
                          "#+begin_summary",
                          "** Still not one",
                          "#+end_summary",
                          "#+End_Details",
                          "** Two",
                          "#+begin_quote",
                          "* Three");
        OrgDocOutline outline;
        org_outline_init(&outline);
        org_parse_outline(doc.v, doc.n, &outline);
        CHECK(outline.headlines.len == 3);
        CHECK(outline.headlines.items[0].line_start == 0);
        CHECK(outline.headlines.items[1].line_start == 9 && outline.headlines.items[1].level == 2);
        CHECK(outline.headlines.items[2].line_start == 11);
        CHECK(outline.headlines.items[0].line_end == 10);
        org_outline_free(&outline);
    }

    free_results();
    printf("org_doc_test: all checks passed\n");
    return 0;
}
