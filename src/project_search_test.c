// mep-project-search-test: the builtin ripgrep (project_search.h) and the
// in-process job that runs it -- glob matching, rg argv parsing, the
// ignore-aware walk, grep output shape, and cancellation.
//
// Usage: mep-project-search-test

#define _POSIX_C_SOURCE 200809L

#include "job.h"
#include "project_search.h"
#include "regex.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/thread.h"

static int g_failures = 0;

/**
 * @brief Checks a condition, reporting it on stderr when false.
 * @param cond The condition that should hold.
 * @param what Description of what was expected.
 */
static void check(bool cond, const char *what) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

/** @brief check() with a message built from `what` followed by `detail`. */
static void check_with(bool cond, const char *what, const char *detail) {
    Str msg = STR_INIT;
    str_append_cstr(&msg, what);
    str_append_cstr(&msg, detail);
    check(cond, str_cstr(&msg));
    str_free(&msg);
}

/** @brief `dir`/`rel` as an owned string. */
static Str sub(const Str *dir, const char *rel) { return path_join(str_view(dir), sv_from_cstr(rel)); }

/**
 * @brief Writes `text` to `dir`/`rel`, creating parent directories.
 * @param dir Base directory.
 * @param rel File to write, relative to it.
 * @param text Its contents.
 */
static void write_file(const Str *dir, const char *rel, StrView text) {
    Str path = sub(dir, rel);
    Str parent = str_from(path_dirname(str_view(&path)));
    fs_mkdir_p(str_cstr(&parent));
    fs_write_file(str_cstr(&path), text);
    str_free(&parent);
    str_free(&path);
}

/** @brief Parses a NULL-terminated rg argv. */
static bool parse_args(const char *const *argv, RgOptions *out) {
    StrView v[32];
    size_t n = 0;
    while (argv[n]) {
        if (n == sizeof v / sizeof v[0]) abort();
        v[n] = sv_from_cstr(argv[n]);
        ++n;
    }
    return rg_parse_args(v, n, out);
}
#define ARGV(...) ((const char *const[]){__VA_ARGS__, NULL})

/** @brief Whether the argv parses at all. */
static bool parses(const char *const *argv) {
    RgOptions o;
    rg_options_init(&o);
    const bool ok = parse_args(argv, &o);
    rg_options_free(&o);
    return ok;
}

static void collect_line(void *ctx, StrView line) { strlist_push((StrList *)ctx, line); }
static bool never_cancelled(void *ctx) {
    (void)ctx;
    return false;
}

/**
 * @brief Runs a parsed rg argv against `cwd` and collects the output, sorted.
 * @param argv The rg argv.
 * @param cwd Directory to search from.
 * @param code Receives the exit status (may be NULL).
 * @param out Receives the output lines, sorted (emptied first).
 */
static void run_rg(const char *const *argv, const Str *cwd, int *code, StrList *out) {
    strlist_free(out);
    RgOptions opts;
    rg_options_init(&opts);
    if (!parse_args(argv, &opts)) {
        check(false, "argv parses");
        rg_options_free(&opts);
        return;
    }
    int rc = rg_run(&opts, str_cstr(cwd), collect_line, never_cancelled, out);
    if (code) *code = rc;
    strlist_sort(out);
    rg_options_free(&opts);
}

/**
 * @brief Joins lines for failure messages.
 * @param v Lines.
 * @return Them, separated by " | ".
 */
static Str join(const StrList *v) { return strlist_join(v, SV_LIT(" | ")); }

/** @brief Whether `v` is exactly the NULL-terminated `want`. */
static bool list_is(const StrList *v, const char *const *want) {
    size_t n = 0;
    while (want[n]) ++n;
    if (v->len != n) return false;
    for (size_t i = 0; i < n; ++i)
        if (!sv_eq_cstr(str_view(&v->items[i]), want[i])) return false;
    return true;
}

/** @brief check_with(cond, what, join(v)). */
static void check_lines(bool cond, const char *what, const StrList *v) {
    Str j = join(v);
    check_with(cond, what, str_cstr(&j));
    str_free(&j);
}

static bool glob(const char *g, const char *path) { return rg_glob_match(sv_from_cstr(g), sv_from_cstr(path)); }

static void test_glob(void) {
    check(glob("*.cpp", "a.cpp"), "*.cpp matches a.cpp");
    check(!glob("*.cpp", "src/a.cpp"), "* does not cross /");
    check(glob("**/a.cpp", "a.cpp"), "**/ matches zero dirs");
    check(glob("**/a.cpp", "x/y/a.cpp"), "**/ matches several dirs");
    check(glob("a/**/b", "a/b"), "a/**/b matches a/b");
    check(glob("a/**/b", "a/x/y/b"), "a/**/b matches a/x/y/b");
    check(glob("build/**", "build/x/y"), "trailing /** matches everything inside");
    check(glob("*.worktrees", "mep.worktrees"), "*.worktrees");
    check(glob("f?o", "foo") && !glob("f?o", "f/o"), "? matches one non-/ char");
    check(glob("[a-c]x", "bx") && !glob("[!a-c]x", "bx"), "[] classes and negation");
    check(glob("\\*x", "*x") && !glob("\\*x", "ax"), "backslash escapes");
}

/** @brief Whether rg_prefilter_literals(pattern) is exactly the NULL-terminated `want`. */
static bool prefilter_is(const char *pattern, const char *const *want) {
    StrList l = STRLIST_INIT;
    rg_prefilter_literals(sv_from_cstr(pattern), &l);
    const bool ok = list_is(&l, want);
    strlist_free(&l);
    return ok;
}
#define LIST(...) ((const char *const[]){__VA_ARGS__, NULL})
#define EMPTY_LIST ((const char *const[]){NULL})

static void test_prefilter(void) {
    check(prefilter_is("mep.live_grep", LIST("live_grep")), "'.' splits runs; longest wins");
    check(prefilter_is("TODO|FIXME", LIST("TODO", "FIXME")), "one literal per alternative");
    check(prefilter_is("foo|.*", EMPTY_LIST), "an alternative with no literal disables the prefilter");
    check(prefilter_is("abc*d", LIST("ab")), "a quantified char is not required");
    check(prefilter_is("ab+c", LIST("ab")), "+ keeps its char but ends the run");
    check(prefilter_is("x(foo|bar)yy", LIST("yy")), "groups are skipped whole");
    check(prefilter_is("a[)(|]bc", LIST("bc")), "class contents never end a group or split alternatives");
    check(prefilter_is("int\\s+\\w+\\(", LIST("int")),
          "shorthand escapes break runs, punctuation escapes are literal");
    check(prefilter_is("a\\.b", LIST("a.b")), "escaped dot is a literal dot");

    // Soundness: whenever the regex matches a line, the line contains one
    // of the prefilter's literals -- otherwise grep would drop real hits.
    static const char *const patterns[] = {"mep.live_grep", "TODO|FIXME", "a(b|c)*d",     "ab?c",
                                           "x{2}y",         "(foo)+bar",  "[a-c]+z|q",    "\\bint\\b",
                                           "f(o|0)o.b[ae]r", "a\\(b",     "(?:ab)*c",     "ab*?c",
                                           "a[]x]b",        "a[^]x]b|zz"};
    static const char *const lines[] = {"mep.live_grep()", "mep_live_grep", "// TODO x", "FIXME", "ad", "abcbd",
                                        "ac", "abc", "xxy", "foofoobar", "bar", "bz", "q", "int x", "fooxbar",
                                        "f0o-ber", "a(b", "ababc", "c", "abbbc", "a]b", "axb", "a-b", "zz"};
    for (size_t pi = 0; pi < sizeof patterns / sizeof patterns[0]; ++pi) {
        const char *p = patterns[pi];
        MepRegex re;
        regex_init(&re, sv_from_cstr(p), false);
        if (!re.ok) {
            check_with(false, "test pattern compiles: ", p);
            regex_free(&re);
            continue;
        }
        StrList lits = STRLIST_INIT;
        rg_prefilter_literals(sv_from_cstr(p), &lits);
        for (size_t li = 0; li < sizeof lines / sizeof lines[0]; ++li) {
            const char *l = lines[li];
            RegexMatch m;
            const bool matched = regex_search(&re, sv_from_cstr(l), 0, &m);
            regex_match_free(&m);
            if (!matched || lits.len == 0) continue;
            bool found = false;
            for (size_t k = 0; k < lits.len; ++k)
                found = found || sv_find(sv_from_cstr(l), str_view(&lits.items[k]), 0) != SV_NPOS;
            Str msg = STR_INIT;
            str_appendf(&msg, "prefilter for '%s' keeps matching line '%s'", p, l);
            check(found, str_cstr(&msg));
            str_free(&msg);
        }
        strlist_free(&lits);
        regex_free(&re);
    }
}

static bool paths_are(const RgOptions *o, const char *const *want) { return list_is(&o->paths, want); }

static void test_parse(void) {
    RgOptions o;
    rg_options_init(&o);
    bool ok = parse_args(
        ARGV("rg", "--line-number", "--no-heading", "--color=never", "--glob", "!*.worktrees", "--", "-foo", "."), &o);
    check(ok && o.line_number && sv_eq_cstr(str_view(&o.pattern), "-foo") && paths_are(&o, LIST(".")) &&
              list_is(&o.globs, LIST("!*.worktrees")),
          "live grep argv");
    rg_options_free(&o);
    rg_options_init(&o);
    ok = parse_args(ARGV("rg", "--files", "--hidden", "--glob", "!.git"), &o);
    check(ok && o.files_only && o.hidden && o.paths.len == 0, "find files argv");
    rg_options_free(&o);
    rg_options_init(&o);
    ok = parse_args(ARGV("rg", "-inS", "x"), &o);
    check(ok && o.ignore_case && o.line_number && o.smart_case && sv_eq_cstr(str_view(&o.pattern), "x"),
          "short flag cluster");
    rg_options_free(&o);
    check(!parses(ARGV("rg", "--json", "x")), "unsupported flag falls back to the real binary");
    check(!parses(ARGV("rg")), "no pattern is not parsed");
}

static void test_search(const Str *root) {
    Str git = sub(root, ".git");
    fs_mkdir_p(str_cstr(&git));
    str_free(&git);
    write_file(root, ".gitignore", SV_LIT("build/\n*.log\n!keep.log\n/top_only.txt\n"));
    write_file(root, "src/main.cpp", SV_LIT("int main() {\n  return 0; // TODO fix\n}\n"));
    write_file(root, "src/util.h", SV_LIT("// util\nint helper();\n"));
    write_file(root, "src/nested/.gitignore", SV_LIT("secret.txt\n"));
    write_file(root, "src/nested/secret.txt", SV_LIT("TODO hidden by nested ignore\n"));
    write_file(root, "src/nested/top_only.txt", SV_LIT("TODO not anchored here\n"));
    write_file(root, "top_only.txt", SV_LIT("TODO anchored ignore\n"));
    write_file(root, "build/out.cpp", SV_LIT("TODO in build\n"));
    write_file(root, "debug.log", SV_LIT("TODO log\n"));
    write_file(root, "keep.log", SV_LIT("TODO kept log\n"));
    write_file(root, ".hidden/x.txt", SV_LIT("TODO hidden dir\n"));
    write_file(root, "a.worktrees/x.txt", SV_LIT("TODO worktree\n"));
    write_file(root, "bin.dat", sv_make("TODO\0binary", 11));

    StrList files = STRLIST_INIT;
    run_rg(ARGV("rg", "--files", "--hidden", "--glob", "!.git", "--glob", "!*.worktrees"), root, NULL, &files);
    // Already in sorted order.
    check_lines(list_is(&files, LIST(".gitignore", ".hidden/x.txt", "bin.dat", "keep.log", "src/main.cpp",
                                     "src/nested/.gitignore", "src/nested/top_only.txt", "src/util.h")),
                "--files honors gitignore/negation/anchoring/globs: got ", &files);

    int code = -1;
    StrList hits = STRLIST_INIT;
    run_rg(ARGV("rg", "--line-number", "--no-heading", "--color=never", "--glob", "!*.worktrees", "--", "TODO", "."),
           root, &code, &hits);
    check_lines(list_is(&hits, LIST("./keep.log:1:TODO kept log", "./src/main.cpp:2:  return 0; // TODO fix",
                                    "./src/nested/top_only.txt:1:TODO not anchored here")),
                "grep skips ignored/hidden/binary, prints ./path:line:text: got ", &hits);
    check(code == 0, "exit 0 on a match");

    run_rg(ARGV("rg", "-n", "int\\s+\\w+\\(", "src"), root, NULL, &hits);
    check_lines(list_is(&hits, LIST("src/main.cpp:1:int main() {", "src/util.h:2:int helper();")),
                "regex search under a subdirectory: got ", &hits);

    run_rg(ARGV("rg", "-n", "-i", "todo FIX", "src"), root, NULL, &hits);
    check_lines(list_is(&hits, LIST("src/main.cpp:2:  return 0; // TODO fix")), "-i: got ", &hits);
    run_rg(ARGV("rg", "-n", "-S", "todo fix", "src"), root, NULL, &hits);
    check(hits.len == 1, "smart case folds an all-lowercase pattern");
    run_rg(ARGV("rg", "-n", "-S", "Todo fix", "src"), root, NULL, &hits);
    check(hits.len == 0, "smart case stays sensitive with an uppercase letter");

    run_rg(ARGV("rg", "-n", "helper", "src/util.h"), root, NULL, &hits);
    check(list_is(&hits, LIST("2:int helper();")), "a lone file argument omits the file name");

    run_rg(ARGV("rg", "--files", "--max-depth", "1"), root, NULL, &files);
    check_lines(list_is(&files, LIST("bin.dat", "keep.log")), "--max-depth 1 lists the root's own files: got ",
                &files);
    run_rg(ARGV("rg", "--files", "--no-ignore", "--hidden", "-d", "2", "--glob", "!.hidden", "--glob", "*.cpp",
                "--glob", "*.txt"),
           root, NULL, &files);
    check_lines(list_is(&files, LIST("a.worktrees/x.txt", "build/out.cpp", "src/main.cpp", "top_only.txt")),
                "--max-depth 2 with whitelist globs (the runner's workspace scan): got ", &files);
    check(!parses(ARGV("rg", "--files", "--max-depth", "x")), "a non-numeric --max-depth is not parsed");

    StrList ignored = STRLIST_INIT;
    run_rg(ARGV("rg", "no-such-text-anywhere", "."), root, &code, &ignored);
    check(code == 1, "exit 1 with no match");
    run_rg(ARGV("rg", "(unclosed", "."), root, &code, &ignored);
    check(code == 2, "exit 2 on a bad pattern");
    strlist_free(&ignored);
    strlist_free(&files);
    strlist_free(&hits);
}

// --- rg as an in-process job (what the old test did with Job(Task)) --------

typedef struct RgTask {
    RgOptions opts;
    Str cwd;
} RgTask;

static void task_emit(void *ctx, StrView line) { job_task_emit((MepJob *)ctx, line); }
static bool task_cancelled(void *ctx) { return job_task_cancelled((const MepJob *)ctx); }

static int rg_task_run(void *ctx, MepJob *job) {
    RgTask *t = ctx;
    return rg_run(&t->opts, str_cstr(&t->cwd), task_emit, task_cancelled, job);
}

static void rg_task_free(void *ctx) {
    RgTask *t = ctx;
    rg_options_free(&t->opts);
    str_free(&t->cwd);
    free(t);
}

/** @brief Spawns rg over `cwd` as an in-process job (the way mep.job_start does). */
static MepJob *spawn_rg_job(const char *const *argv, const Str *cwd) {
    RgTask *t = malloc(sizeof *t);
    if (!t) abort();
    rg_options_init(&t->opts);
    if (!parse_args(argv, &t->opts)) abort();
    t->cwd = str_from(str_view(cwd));
    const JobTask task = {rg_task_run, NULL, rg_task_free, t};
    return job_spawn_task(task);
}

/** @brief Drains a job's lines, returning how many there were. */
static size_t drain_count(MepJob *job) {
    JobOutLines lines = {NULL, 0, 0};
    job_drain_lines(job, &lines);
    const size_t n = lines.len;
    job_out_lines_free(&lines);
    return n;
}

static void test_job_and_cancel(const Str *root) {
    // A tree big enough that cancelling has something to interrupt.
    Str body = STR_INIT;
    for (int i = 0; i < 2000; i++) str_push(&body, 'e');
    str_push(&body, '\n');
    Str rel = STR_INIT;
    for (int d = 0; d < 40; d++) {
        for (int f = 0; f < 50; f++) {
            str_clear(&rel);
            str_appendf(&rel, "big/%d/%d.txt", d, f);
            write_file(root, str_cstr(&rel), str_view(&body));
        }
    }
    str_free(&rel);
    str_free(&body);
    MepJob *job = spawn_rg_job(ARGV("rg", "-n", "e", "."), root);
    job_kill(job);
    const int64_t t0 = time_monotonic_ns();
    while (!job_finished(job) && time_monotonic_ns() - t0 < (int64_t)5 * 1000000000) thread_sleep_ms(5);
    check(job_finished(job) && job_killed(job), "a killed in-process job finishes promptly");

    MepJob *full = spawn_rg_job(ARGV("rg", "-n", "e", "."), root);
    size_t lines = 0;
    while (!job_finished(full)) {
        lines += drain_count(full);
        thread_sleep_ms(1);
    }
    lines += drain_count(full);
    check(lines >= 2000 && job_exit_code(full) == 0, "an in-process job streams every line and reports its exit code");
    job_free(full);
    job_free(job);
}

/**
 * @brief Runs an rg argv as an in-process job (the way mep.job_start does) and waits for it.
 * @param argv The rg argv.
 * @param cwd Directory to search from.
 * @param seconds Receives how long it took.
 * @param out Receives the output lines (emptied first).
 */
static void run_as_job(const char *const *argv, const Str *cwd, double *seconds, StrList *out) {
    strlist_free(out);
    const int64_t t0 = time_monotonic_ns();
    MepJob *job = spawn_rg_job(argv, cwd);
    while (!job_finished(job)) thread_sleep_ms(1);
    JobOutLines lines = {NULL, 0, 0};
    job_drain_lines(job, &lines);
    for (size_t i = 0; i < lines.len; ++i) strlist_push(out, str_view(&lines.items[i].text));
    job_out_lines_free(&lines);
    *seconds = (double)(time_monotonic_ns() - t0) / 1e9;
    job_free(job);
}

static void test_regex_on_job_thread(const Str *root) {
    // Long lines through the recursive regex engine, off the main thread:
    // overflowed a default-sized thread stack before job_spawn_task got its own.
    Str text = STR_INIT;
    for (int i = 0; i < 1990; i++) str_push(&text, 'a');
    str_append_cstr(&text, "z\n");
    for (int i = 0; i < 1999; i++) str_push(&text, 'b');
    str_push(&text, '\n');
    write_file(root, "long.txt", str_view(&text));
    double secs = 0;
    StrList out = STRLIST_INIT;
    run_as_job(ARGV("rg", "-n", "(a|b)*z", "."), root, &secs, &out);
    check(out.len == 1 && sv_starts_with(str_view(&out.items[0]), SV_LIT("./long.txt:1:")),
          "long-line regex match on the job thread");
    // A catastrophic pattern gives up (step budget) instead of spinning.
    str_clear(&text);
    for (int i = 0; i < 60; i++) str_push(&text, 'a');
    str_push(&text, '\n');
    write_file(root, "long.txt", str_view(&text));
    run_as_job(ARGV("rg", "-n", "(a+)+z", "."), root, &secs, &out);
    Str msg = STR_INIT;
    // std::to_string(double) formatting.
    str_appendf(&msg, "catastrophic backtracking is bounded (took %fs)", secs);
    check(out.len == 0 && secs < 10, str_cstr(&msg));
    str_free(&msg);
    str_free(&text);
    strlist_free(&out);
}

int main(void) {
    char tmpl[] = "/tmp/mep-project-search-XXXXXX";
    if (!mkdtemp(tmpl)) {
        perror("mkdtemp");
        return 2;
    }
    Str root = str_from_cstr(tmpl);
    Str proj = sub(&root, "proj");
    Str big = sub(&root, "big");
    Str lng = sub(&root, "long");
    test_glob();
    test_parse();
    test_prefilter();
    test_search(&proj);
    test_job_and_cancel(&big);
    test_regex_on_job_thread(&lng);
    fs_remove_all(str_cstr(&root));
    str_free(&proj);
    str_free(&big);
    str_free(&lng);
    str_free(&root);
    if (g_failures == 0) printf("mep-project-search-test: all passed\n");
    return g_failures == 0 ? 0 : 1;
}
