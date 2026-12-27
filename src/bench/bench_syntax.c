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
    {"syntax/c", "c", "src/bench/data/sample.c.txt", 40000},
    {"syntax/cpp", "cpp", "src/bench/data/sample.c.txt", 40000},
    {"syntax/py", "py", "src/bench/data/sample.py.txt", 20000},
    {"syntax/lua", "lua", "src/bench/data/sample.lua.txt", 20000},
    {"syntax/md", "md", "src/bench/data/sample.md.txt", 20000},
    {"syntax/org", "org", "src/bench/data/sample.org.txt", 20000},
    {"syntax/mepml", "mepml", "src/bench/data/sample.mepml.txt", 20000},
    // Every other bundled grammar, at the size of a large hand-written file.
    {"syntax/clojure", "clj", "examples/language/clojure_example.clj", 5000},
    {"syntax/lisp", "lisp", "examples/language/common_lisp_example.lisp", 5000},
    {"syntax/bash", "sh", "examples/language/bash_example.sh", 5000},
    {"syntax/crystal", "cr", "examples/language/crystal_example.cr", 5000},
    {"syntax/csharp", "cs", "examples/language/csharp_example.cs", 5000},
    {"syntax/d", "d", "examples/language/d_example.d", 5000},
    {"syntax/fish", "fish", "examples/language/fish_example.fish", 5000},
    {"syntax/fortran", "f90", "examples/language/fortran_example.f90", 5000},
    {"syntax/gap", "gap", "examples/language/gap_example.g", 5000},
    {"syntax/go", "go", "examples/language/go_example.go", 5000},
    {"syntax/java", "java", "examples/language/java_example.java", 5000},
    {"syntax/javascript", "js", "examples/language/javascript_example.js", 5000},
    {"syntax/julia", "jl", "examples/language/julia_example.jl", 5000},
    {"syntax/kotlin", "kt", "examples/language/kotlin_example.kt", 5000},
    {"syntax/maxima", "mac", "examples/language/maxima_example.mac", 5000},
    {"syntax/nim", "nim", "examples/language/nim_example.nim", 5000},
    {"syntax/nix", "nix", "examples/language/nix_example.nix", 5000},
    {"syntax/perl", "pl", "examples/language/perl_example.pl", 5000},
    {"syntax/php", "php", "examples/language/php_example.php", 5000},
    {"syntax/r", "r", "examples/language/r_example.r", 5000},
    {"syntax/ruby", "rb", "examples/language/ruby_example.rb", 5000},
    {"syntax/rust", "rs", "examples/language/rust_example.rs", 5000},
    {"syntax/scheme", "scm", "examples/language/scheme_example.scm", 5000},
    {"syntax/sql", "sql", "examples/language/sql_example.sql", 5000},
    {"syntax/tcl", "tcl", "examples/language/tcl_example.tcl", 5000},
    {"syntax/typescript", "ts", "examples/language/typescript_example.ts", 5000},
    {"syntax/zig", "zig", "examples/language/zig_example.zig", 5000},
    {"syntax/haskell", "hs", "examples/language/haskell_example.hs", 5000},
    {"syntax/ocaml", "ml", "examples/language/ocaml_example.ml", 5000},
    {"syntax/octave", "m", "examples/language/octave_example.m", 5000},
    {"syntax/ada", "adb", "test/fixtures/ada/example.adb", 5000},
    {"syntax/dart", "dart", "test/fixtures/dart/example.dart", 5000},
    {"syntax/objc", "mm", "test/fixtures/objc/Shapes.m", 5000},
    {"syntax/pascal", "pas", "test/fixtures/pascal/example.pas", 5000},
    {"syntax/prolog", "pro", "test/fixtures/prolog/example.pl", 5000},
    {"syntax/swift", "swift", "test/fixtures/swift/example.swift", 5000},
    {"syntax/vb", "vb", "test/fixtures/vb/Kitchen.vb", 5000},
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
    const bool everything = fixture->lines > 5000;  // the rest measure caching, not the grammar
    if (everything) bench_measure(session, "highlight_rows_unchanged", n, unchanged, &work);
    if (everything) bench_measure(session, "switch_files_shared_key", n, switch_shared, &work);
    if (everything) bench_measure(session, "switch_files_own_keys", n, switch_own, &work);
    if (everything) bench_measure(session, "join_buffer_text", n, join_buffer, &work);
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
