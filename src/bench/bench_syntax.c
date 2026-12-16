// Tree-sitter highlighting, editing, and folding workloads.
#include "bench/register.h"
#include "bench/fixtures.h"
#include "treesitter_row_cache.h"

#include <stdio.h>

typedef struct SyntaxFixture {
    const char *id, *filetype, *source;
    size_t lines;
} SyntaxFixture;

static const SyntaxFixture fixtures[] = {
    {"syntax/cpp", "cpp", "examples/language/cpp_example.cpp", 40000},
    {"syntax/py", "py", "tools/mepml_editor_bench.py", 20000},
    {"syntax/lua", "lua", "tools/mepml_editor_bench.lua", 20000},
    {"syntax/md", "md", "plans/CAD_FEM_PLAN.md", 20000},
    {"syntax/org", "org", "README.org", 20000},
    {"syntax/mepml", "mepml", "test.mepml", 20000},
};

typedef ARRAY(StrView) LineViews;

typedef struct SyntaxWork {
    StrView filetype, text, edited, other;
    LineViews lines;
    size_t cold_index;
    bool flip;
    char row_key[64], full_key[64], shared_key[64], first_key[64], second_key[64];
} SyntaxWork;

static LineViews line_views(const StrList *lines) {
    LineViews views = ARRAY_INIT;
    array_reserve(&views, lines->len);
    for (size_t i = 0; i < lines->len; i++) array_push(&views, str_view(&lines->items[i]));
    return views;
}

static void highlight_full(StrView filetype, StrView text, const char *key) {
    MepTsHighlightSpans spans = mep_ts_highlight(filetype, text, sv_from_cstr(key));
    mep_ts_highlight_spans_free(&spans);
}

static void highlight_rows(StrView filetype, StrView text, const char *key) {
    mep_ts_highlight_rows(filetype, text, sv_from_cstr(key));
}

static void cold_highlight(void *context) {
    SyntaxWork *work = context;
    char key[64];
    snprintf(key, sizeof key, "bench-cold-%s%zu", work->filetype.ptr, work->cold_index++);
    highlight_full(work->filetype, work->text, key);
}

static void edit_rows(void *context) {
    SyntaxWork *work = context;
    work->flip = !work->flip;
    highlight_rows(work->filetype, work->flip ? work->edited : work->text, work->row_key);
}

static void edit_full(void *context) {
    SyntaxWork *work = context;
    work->flip = !work->flip;
    highlight_full(work->filetype, work->flip ? work->edited : work->text, work->full_key);
}

static void unchanged(void *context) {
    SyntaxWork *work = context;
    highlight_rows(work->filetype, work->text, work->row_key);
}

static void switch_shared(void *context) {
    SyntaxWork *work = context;
    work->flip = !work->flip;
    highlight_rows(work->filetype, work->flip ? work->other : work->text, work->shared_key);
}

static void switch_own(void *context) {
    SyntaxWork *work = context;
    work->flip = !work->flip;
    highlight_rows(work->filetype, work->flip ? work->other : work->text,
                   work->flip ? work->first_key : work->second_key);
}

static void join_buffer(void *context) {
    const SyntaxWork *work = context;
    Str joined = bench_join_lines(work->lines.items, work->lines.len);
    str_free(&joined);
}

static void fold_ranges(void *context) {
    SyntaxWork *work = context;
    work->flip = !work->flip;
    MepTsFoldRanges ranges = mep_ts_fold_ranges_collect(work->filetype, work->flip ? work->edited : work->text);
    mep_ts_fold_ranges_free(&ranges);
}

static Str join_edited(LineViews *views) {
    size_t midpoint = views->len / 2;
    StrView original = views->items[midpoint];
    Str edit = str_from(original);
    str_push(&edit, 'x');
    views->items[midpoint] = str_view(&edit);
    Str text = bench_join_lines(views->items, views->len);
    views->items[midpoint] = original;
    str_free(&edit);
    return text;
}

static Str join_rotated(const LineViews *views) {
    size_t start = views->len / 3;
    LineViews rotated = ARRAY_INIT;
    array_reserve(&rotated, views->len);
    for (size_t i = 0; i < views->len; i++)
        array_push(&rotated, views->items[(start + i) % views->len]);
    Str text = bench_join_lines(rotated.items, rotated.len);
    array_free(&rotated);
    return text;
}

static void bench_language(BenchSession *session, const SyntaxFixture *fixture) {
    StrView ft = sv_from_cstr(fixture->filetype);
    if (!mep_ts_has_grammar(ft)) {
        fprintf(stderr, "syntax: no grammar for %s, skipped\n", fixture->filetype);
        return;
    }
    Str path = bench_repo_path(sv_from_cstr(fixture->source));
    Str source = bench_read_file_or_empty(str_cstr(&path));
    StrList split = bench_split_lines(str_view(&source));
    LineViews initial = line_views(&split);
    StrList grown = bench_grow_lines(initial.items, initial.len, fixture->lines);
    array_free(&initial);
    strlist_free(&split);
    str_free(&source);
    str_free(&path);
    if (!grown.len) {
        strlist_free(&grown);
        return;
    }

    SyntaxWork work = {.filetype = ft, .lines = line_views(&grown)};
    Str text = bench_join_lines(work.lines.items, work.lines.len);
    Str edited = join_edited(&work.lines);
    Str other = join_rotated(&work.lines);
    work.text = str_view(&text);
    work.edited = str_view(&edited);
    work.other = str_view(&other);
    snprintf(work.row_key, sizeof work.row_key, "bench-edit-%s", fixture->filetype);
    snprintf(work.full_key, sizeof work.full_key, "bench-edit2-%s", fixture->filetype);
    snprintf(work.shared_key, sizeof work.shared_key, "bench-shared-%s", fixture->filetype);
    snprintf(work.first_key, sizeof work.first_key, "buf:9001:%s", fixture->filetype);
    snprintf(work.second_key, sizeof work.second_key, "buf:9002:%s", fixture->filetype);

    long long n = (long long)grown.len;
    bench_measure(session, "highlight_cold", n, cold_highlight, &work);
    highlight_rows(ft, work.text, work.row_key);
    bench_measure(session, "highlight_rows_keystroke", n, edit_rows, &work);
    highlight_full(ft, work.text, work.full_key);
    bench_measure(session, "highlight_full_keystroke", n, edit_full, &work);
    bench_measure(session, "highlight_rows_unchanged", n, unchanged, &work);
    bench_measure(session, "switch_files_shared_key", n, switch_shared, &work);
    bench_measure(session, "switch_files_own_keys", n, switch_own, &work);
    bench_measure(session, "join_buffer_text", n, join_buffer, &work);
    if (ts_fold_query(ft)) bench_measure(session, "fold_ranges", n, fold_ranges, &work);

    str_free(&other);
    str_free(&edited);
    str_free(&text);
    array_free(&work.lines);
    strlist_free(&grown);
}

static void bench_syntax(void *context) {
    BenchSession *session = context;
    for (size_t i = 0; i < sizeof fixtures / sizeof fixtures[0]; i++) {
        if (strcmp(session->entry, fixtures[i].id) == 0) {
            bench_language(session, &fixtures[i]);
            return;
        }
    }
}

void bench_register_syntax(BenchSession *session) {
    for (size_t i = 0; i < sizeof fixtures / sizeof fixtures[0]; i++)
        bench_add(session, fixtures[i].id, bench_syntax, session);
}
