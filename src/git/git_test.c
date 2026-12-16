// mep-git-test: cross-checks mep's git (the in-house git, src/git/) against
// the real git CLI. git is a *test* dependency only: it builds the scratch
// repositories and is the oracle every in-house answer is compared with.
//
// Usage: mep-git-test [--repo <path>]   (--repo also benchmarks status/log
// on that repository; it defaults to the source tree this was built from
// when MEP_SOURCE_DIR is known.)
#define _POSIX_C_SOURCE 200809L

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base/array.h"
#include "base/str.h"
#include "git/git.h"
#include "git/sha1.h"
#include "git/util.h"

#if !defined(_WIN32)
#include <unistd.h>
#endif

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

// Strings built for one check or one command line live here until exit
// (the old test's temporaries, without a free at every call site).
typedef ARRAY(char *) CharPtrs;
static CharPtrs g_pool = ARRAY_INIT;

static const char *keep(Str *s) {
    char *p = str_take(s);
    array_push(&g_pool, p);
    return p;
}

static const char *fmt(const char *f, ...) MEP_PRINTF(1, 2);
static const char *fmt(const char *f, ...) {
    Str s = STR_INIT;
    va_list ap;
    va_start(ap, f);
    str_vappendf(&s, f, ap);
    va_end(ap);
    return keep(&s);
}

static void pool_free(void) {
    for (size_t i = 0; i < g_pool.len; i++) free(g_pool.items[i]);
    array_free(&g_pool);
}

static int g_pass = 0, g_fail = 0;

static void check(bool ok, const char *what, const char *detail) {
    if (ok) {
        g_pass++;
        return;
    }
    g_fail++;
    printf("FAIL: %s\n", what);
    if (detail && detail[0]) printf("%s\n", detail);
}

static bool contains(const char *haystack, const char *needle) { return strstr(haystack, needle) != NULL; }
static bool starts_with(const char *s, const char *prefix) { return strncmp(s, prefix, strlen(prefix)) == 0; }

// Splits at '\n' the way the old test's lambda did: no empty last line
// for a trailing newline.
static void split_lines(StrView s, StrList *v) {
    size_t pos = 0;
    while (pos < s.len) {
        size_t nl = sv_find_char(s, '\n', pos);
        if (nl == SV_NPOS) nl = s.len;
        strlist_push(v, sv_make(s.ptr + pos, nl - pos));
        pos = nl + 1;
    }
}

static const char *first_diff(StrView want, StrView got) {
    StrList a = STRLIST_INIT, b = STRLIST_INIT;
    split_lines(want, &a);
    split_lines(got, &b);
    const char *result = "  (outputs differ only in a trailing newline)";
    const size_t n = a.len > b.len ? a.len : b.len;
    for (size_t i = 0; i < n; i++) {
        StrView x = i < a.len ? str_view(&a.items[i]) : SV_LIT("<eof>");
        StrView y = i < b.len ? str_view(&b.items[i]) : SV_LIT("<eof>");
        if (!sv_eq(x, y)) {
            Str out = STR_INIT;
            str_appendf(&out, "  first difference at line %zu (of %zu/%zu):\n", i + 1, a.len, b.len);
            for (size_t k = i >= 3 ? i - 3 : 0; k < i; k++) {
                str_append_cstr(&out, "    ");
                if (k < a.len) str_append(&out, str_view(&a.items[k]));
                str_push(&out, '\n');
            }
            str_append_cstr(&out, "  git: [");
            str_append(&out, x);
            str_append_cstr(&out, "]\n  mep: [");
            str_append(&out, y);
            str_push(&out, ']');
            result = keep(&out);
            break;
        }
    }
    strlist_free(&a);
    strlist_free(&b);
    return result;
}

// git_run_process with no environment; `out`/`err` (may be NULL) are appended to.
static int run_process(const StrView *argv, size_t argc, const char *cwd, Str *out, Str *err) {
    return git_run_process(argv, argc, cwd, NULL, 0, out, err, NULL);
}

// A shell in one directory.
static int sh_run(const char *dir, const char *cmd, Str *out) {
    Str o = STR_INIT, e = STR_INIT;
    const StrView argv[3] = {SV_LIT("/bin/sh"), SV_LIT("-c"), sv_from_cstr(cmd)};
    int code = run_process(argv, 3, dir, &o, &e);
    if (out) {
        str_free(out);
        *out = o;
    } else {
        str_free(&o);
    }
    if (code != 0 && !out) printf("  (shell: `%s` exited %d: %s)\n", cmd, code, str_cstr(&e));
    str_free(&e);
    return code;
}
static const char *sh_out(const char *dir, const char *cmd) {
    Str o = STR_INIT;
    sh_run(dir, cmd, &o);
    return keep(&o);
}

static void words(const char *s, StrList *v) {
    Str cur = STR_INIT;
    bool q = false;
    for (const char *p = s; *p; p++) {
        const char c = *p;
        if (c == '\'') {
            q = !q;
            continue;
        }
        if (c == ' ' && !q) {
            if (cur.len) strlist_push(v, str_view(&cur));
            str_clear(&cur);
        } else {
            str_push(&cur, c);
        }
    }
    if (cur.len) strlist_push(v, str_view(&cur));
    str_free(&cur);
}

typedef ARRAY(StrView) Views;

// Runs `git <args>` and the in-house git_run_command with the same argv and
// compares exit code + stdout.
static void same_argv(const char *dir, const StrView *args, size_t nargs, const char *label) {
    Views argv = ARRAY_INIT;
    array_push(&argv, SV_LIT("git"));
    for (size_t i = 0; i < nargs; i++) array_push(&argv, args[i]);
    Str gout = STR_INIT, gerr = STR_INIT, mout = STR_INIT, merr = STR_INIT;
    int gcode = run_process(argv.items, argv.len, dir, &gout, &gerr);
    int mcode = git_run_command(argv.items, argv.len, dir, &mout, &merr, NULL);
    Str name = STR_INIT;
    str_append_cstr(&name, label);
    if (name.len == 0)
        for (size_t i = 0; i < nargs; i++) {
            str_append(&name, args[i]);
            str_push(&name, ' ');
        }
    if (mcode == -2) {
        check(false, fmt("[%s] not supported in-house", str_cstr(&name)), "");
    } else {
        check(gcode == mcode, fmt("[%s] exit code", str_cstr(&name)),
              fmt("  git: %d (%s)  mep: %d (%s)", gcode, str_cstr(&gerr), mcode, str_cstr(&merr)));
        const bool eq = sv_eq(str_view(&gout), str_view(&mout));
        check(eq, fmt("[%s] stdout", str_cstr(&name)), eq ? "" : first_diff(str_view(&gout), str_view(&mout)));
    }
    str_free(&name);
    str_free(&gout);
    str_free(&gerr);
    str_free(&mout);
    str_free(&merr);
    array_free(&argv);
}

static void same_list(const char *dir, const StrList *args, const char *label) {
    Views v = ARRAY_INIT;
    for (size_t i = 0; i < args->len; i++) array_push(&v, str_view(&args->items[i]));
    same_argv(dir, v.items, v.len, label);
    array_free(&v);
}
// Same(dir, Words(args), label).
static void same_words(const char *dir, const char *args, const char *label) {
    StrList w = STRLIST_INIT;
    words(args, &w);
    same_list(dir, &w, label);
    strlist_free(&w);
}
static void same(const char *dir, const char *args) { same_words(dir, args, ""); }

static int mep(const char *dir, const char *args, Str *out, Str *err) {
    StrList w = STRLIST_INIT;
    words(args, &w);
    Views argv = ARRAY_INIT;
    array_push(&argv, SV_LIT("git"));
    for (size_t i = 0; i < w.len; i++) array_push(&argv, str_view(&w.items[i]));
    Str o = STR_INIT, e = STR_INIT;
    int code = git_run_command(argv.items, argv.len, dir, &o, &e, NULL);
    if (out) {
        str_free(out);
        *out = o;
    } else {
        str_free(&o);
    }
    if (err) {
        str_free(err);
        *err = e;
    } else {
        str_free(&e);
    }
    array_free(&argv);
    strlist_free(&w);
    return code;
}

static void fsck(const char *dir, const char *what) {
    Str out = STR_INIT;
    int code = sh_run(dir, "git fsck --strict --no-progress 2>&1", &out);
    // dangling objects are fine (stash drops, amended commits)
    Str bad = STR_INIT;
    StrView o = str_view(&out);
    size_t pos = 0;
    while (pos < o.len) {
        size_t nl = sv_find_char(o, '\n', pos);
        StrView line = sv_make(o.ptr + pos, (nl == SV_NPOS ? o.len : nl) - pos);
        pos = nl == SV_NPOS ? o.len : nl + 1;
        if (sv_starts_with(line, SV_LIT("dangling")) || line.len == 0 || sv_starts_with(line, SV_LIT("Checking")))
            continue;
        str_append(&bad, line);
        str_push(&bad, '\n');
    }
    check(code == 0 && bad.len == 0, fmt("git fsck clean after %s", what), str_cstr(&bad));
    str_free(&bad);
    str_free(&out);
}

// Every scratch repository lives under one root, removed at exit when all
// checks passed (kept, and printed, for a look when something failed).
static Str g_root = STR_INIT;
static int g_temp_counter = 0;

static const char *real_path(const char *path) {
    Str s = git_real_path(sv_from_cstr(path));
    return keep(&s);
}

static const char *make_temp(const char *tag) {
    if (g_root.len == 0) {
        const char *base = "/tmp";
        const char *t = getenv("TMPDIR");
        if (t) base = t;
        char buf[4096];
        snprintf(buf, sizeof buf, "%s/mep-git-test-XXXXXX", base);
#if !defined(_WIN32)
        char *d = mkdtemp(buf);
        if (d) {
            Str r = git_real_path(sv_from_cstr(d));
            str_free(&g_root);
            g_root = r;
        } else {
            str_set(&g_root, sv_from_cstr(buf));
        }
#else
        str_set(&g_root, sv_from_cstr(buf));
        git_make_dirs(buf);
#endif
    }
    const char *dir = fmt("%s/%s-%d", str_cstr(&g_root), tag, ++g_temp_counter);
    git_make_dirs(dir);
    return real_path(dir);
}

static bool write_file(const char *path, const char *data) { return git_write_file(path, sv_from_cstr(data), false); }

static void set_env(void) {
    const char *home = make_temp("home");
    setenv("HOME", home, 1);
    setenv("XDG_CONFIG_HOME", fmt("%s/.config", home), 1);
    setenv("GIT_CONFIG_NOSYSTEM", "1", 1);
    setenv("GIT_AUTHOR_NAME", "A U Thor", 1);
    setenv("GIT_AUTHOR_EMAIL", "author@example.com", 1);
    setenv("GIT_COMMITTER_NAME", "C O Mitter", 1);
    setenv("GIT_COMMITTER_EMAIL", "committer@example.com", 1);
    setenv("GIT_AUTHOR_DATE", "@1700000000 +0100", 1);
    setenv("GIT_COMMITTER_DATE", "@1700000000 +0100", 1);
    unsetenv("GIT_DIR");
    unsetenv("GIT_WORK_TREE");
    unsetenv("GIT_INDEX_FILE");
    write_file(fmt("%s/.gitconfig", home), "[init]\n\tdefaultBranch = main\n[advice]\n\tdetachedHead = false\n");
}

// Each commit at a distinct, increasing time (git log's date order needs it).
static int g_tick = 0;
static void tick(void) {
    g_tick++;
    const char *d = fmt("@%d +0100", 1700000000 + g_tick * 60);
    setenv("GIT_AUTHOR_DATE", d, 1);
    setenv("GIT_COMMITTER_DATE", d, 1);
}

static void do_commit(const char *dir, const char *msg) {
    tick();
    sh_run(dir, fmt("git commit -q -m '%s'", msg), NULL);
}

// The Str `s` with the `n` bytes at the first `find` replaced by `with`.
static void replace_first(Str *s, const char *find, size_t n, const char *with) {
    size_t pos = sv_find(str_view(s), sv_from_cstr(find), 0);
    str_erase(s, pos, n);
    str_insert(s, pos, sv_from_cstr(with));
}

// ------------------------------------------------------------ tests

static const char *sha1_hex(const void *data, size_t len) {
    GitOid o;
    git_sha1_hash(data, len, o.b);
    char hex[41];
    git_oid_hex(&o, hex);
    return fmt("%.40s", hex);
}

static void test_sha1(void) {
    check(strcmp(sha1_hex("", 0), "da39a3ee5e6b4b0d3255bfef95601890afd80709") == 0, "sha1 empty", "");
    check(strcmp(sha1_hex("abc", 3), "a9993e364706816aba3e25717850c26c9cd0d89d") == 0, "sha1 abc", "");
    char *m = malloc(1000000);
    memset(m, 'a', 1000000);
    check(strcmp(sha1_hex(m, 1000000), "34aa973cd4c4daa4f61eeb2bdbad27316534016f") == 0, "sha1 million a", "");
    free(m);
    GitOid blob = git_hash_object(GIT_OBJ_BLOB, SV_LIT(""));
    char hex[41];
    git_oid_hex(&blob, hex);
    check(strncmp(hex, "e69de29bb2d1d6434b8b29ae775ad8c2e48c5391", 40) == 0, "empty blob id", "");
}

static bool wm(const char *pattern, const char *text) {
    return git_wild_match(sv_from_cstr(pattern), sv_from_cstr(text), true, false);
}

static void test_wildmatch(void) {
    check(wm("*.o", "a.o"), "wm *.o", "");
    check(!wm("*.o", "d/a.o"), "wm * stops at /", "");
    check(wm("**/a.o", "x/y/a.o"), "wm **/", "");
    check(wm("**/a.o", "a.o"), "wm **/ zero dirs", "");
    check(wm("a/**/b", "a/b"), "wm a/**/b", "");
    check(wm("a/**/b", "a/x/y/b"), "wm a/**/b deep", "");
    check(wm("[a-c]x", "bx"), "wm range", "");
    check(!wm("[!a-c]x", "bx"), "wm negated range", "");
    check(wm("[[:digit:]]*", "9z"), "wm class", "");
}

// Whether a NULL-terminated argv is in-house.
static bool is_supported(const char *const *argv) {
    StrView v[16];
    size_t n = 0;
    while (argv[n]) {
        v[n] = sv_from_cstr(argv[n]);
        n++;
    }
    return git_is_supported(v, n);
}

// Every git argv mep itself issues (src/builtin_lua.c's kBuiltinGit/kBuiltinFileTree,
// the editor in src/pure_c/) must be in-house -- except the network ones and rebase.
static void test_supported_argv(void) {
    static const char *const local[][12] = {
        {"git", "-C", "/tmp", "status", "--ignored", "--porcelain"},
        {"git", "rev-parse", "--abbrev-ref", "HEAD"},
        {"git", "--no-optional-locks", "status", "--porcelain", "--branch"},
        {"git", "log", "--date=short", "--format=%h\t%ad\t%an\t%D\t%s", "-n", "300"},
        {"git", "log", "--graph", "--all", "--color=always", "--date=short", "--format=%x1f%h%x1f%ad%x1f%an%x1f%D%x1f%s", "-n", "500"},
        {"git", "for-each-ref", "--sort=-committerdate",
         "--format=%(HEAD)\t%(refname)\t%(refname:short)\t%(upstream:short)\t%(upstream:track)\t%(committerdate:relative)\t%(subject)",
         "refs/heads", "refs/remotes"},
        {"git", "stash", "list", "--format=%gd\t%cr\t%gs"},
        {"git", "--no-optional-locks", "status", "--porcelain", "--branch", "--untracked-files=no"},
        {"git", "diff", "--cached", "--", "a b.txt"},
        {"git", "diff", "--", "x"},
        {"git", "show", "--stat", "--patch", "--format=medium", "abc1234"},
        {"git", "log", "--oneline", "--decorate", "-n", "60", "origin/main", "--"},
        {"git", "stash", "show", "-p", "--stat", "stash@{0}"},
        {"git", "rev-parse", "--git-path", "COMMIT_EDITMSG"},
        {"git", "status"},
        {"git", "commit", "-F", "/x/COMMIT_EDITMSG", "--cleanup=strip"},
        {"git", "commit", "-F", "/x/COMMIT_EDITMSG", "--cleanup=strip", "--amend"},
        {"git", "log", "-1", "--format=%B"},
        {"git", "checkout", "main"},
        {"git", "checkout", "-b", "topic"},
        {"git", "checkout", "HEAD", "--", "f.txt"},
        {"git", "stash", "pop", "stash@{1}"},
        {"git", "stash", "apply", "stash@{1}"},
        {"git", "stash", "drop", "stash@{1}"},
        {"git", "add", "-A"},
        {"git", "reset"},
        {"git", "add", "--", "f.txt"},
        {"git", "reset", "--", "f.txt"},
        {"git", "clean", "-fd", "--", "junk/"},
        {"git", "branch", "-D", "old"},
        {"git", "merge", "feature"},
        {"git", "stash", "push", "--include-untracked"},
        {"git", "stash", "push", "--include-untracked", "-m", "msg"},
        {"git", "--no-optional-locks", "status", "--porcelain=v2", "--branch", "--show-stash"},
        {"git", "for-each-ref", "--format=%(objectname) %(refname)"},
        {"git", "status", "--porcelain"},
        {"git", "for-each-ref", "--format=%(refname:short) %(upstream:track)", "refs/heads"},
        {"git", "worktree", "add", "/w/x", "x"},
        {"git", "worktree", "add", "-b", "x", "/w/x", "HEAD"},
        {"git", "worktree", "remove", "/w/x"},
        {"git", "worktree", "remove", "--force", "/w/x"},
        {"git", "worktree", "list", "--porcelain"},
        {"git", "worktree", "prune"},
        {"git", "rev-parse", "--show-toplevel"},
        {"git", "show", "HEAD:./f.txt"},
        {"git", "show", ":./f.txt"},
    };
    for (size_t i = 0; i < COUNT(local); i++) {
        Str s = STR_INIT;
        for (size_t k = 0; local[i][k]; k++) {
            str_append_cstr(&s, local[i][k]);
            str_push(&s, ' ');
        }
        check(is_supported(local[i]), fmt("in-house: %s", str_cstr(&s)), "");
        str_free(&s);
    }
    static const char *const cli[][6] = {
        {"git", "push"}, {"git", "pull"}, {"git", "fetch", "--all", "--prune"}, {"git", "push", "-u", "origin", "b"},
        {"git", "push", "origin", "--delete", "b"}, {"git", "rebase", "main"}, {"git", "clone", "x"},
    };
    for (size_t i = 0; i < COUNT(cli); i++) check(!is_supported(cli[i]), fmt("CLI: %s", cli[i][1]), "");
}

static void test_basic_repo(void) {
    const char *dir = make_temp("basic");
    sh_run(dir, "git init -q . && git config core.autocrlf false", NULL);
    same(dir, "status --porcelain --branch");
    same(dir, "status --porcelain=v2 --branch");
    same(dir, "status");
    write_file(fmt("%s/a.txt", dir), "one\ntwo\nthree\n");
    write_file(fmt("%s/b.txt", dir), "bee\n");
    git_make_dirs(fmt("%s/sub/deep", dir));
    write_file(fmt("%s/sub/c.txt", dir), "sea\n");
    write_file(fmt("%s/sub/deep/d.txt", dir), "dee\n");
    write_file(fmt("%s/.gitignore", dir), "*.o\nbuild/\n/top-only\n!keep.o\n");
    same(dir, "status --porcelain --branch");
    same(dir, "status --porcelain --ignored");
    same(dir, "status --porcelain -uall");
    sh_run(dir, "git add -A", NULL);
    same(dir, "status --porcelain --branch");
    same(dir, "status --porcelain=v2 --branch --show-stash");
    do_commit(dir, "initial");
    // A mix of everything.
    write_file(fmt("%s/a.txt", dir), "one\nTWO\nthree\nfour\n");
    sh_run(dir, "git add a.txt", NULL);
    write_file(fmt("%s/a.txt", dir), "one\nTWO\nthree\nfour\nfive\n");
    git_remove_file(fmt("%s/b.txt", dir));
    write_file(fmt("%s/new.txt", dir), "new\n");
    git_make_dirs(fmt("%s/untracked_dir/inner", dir));
    write_file(fmt("%s/untracked_dir/inner/x", dir), "x\n");
    git_make_dirs(fmt("%s/only_ignored", dir));
    write_file(fmt("%s/only_ignored/z.o", dir), "o\n");
    git_make_dirs(fmt("%s/mixed", dir));
    write_file(fmt("%s/mixed/m.o", dir), "o\n");
    write_file(fmt("%s/mixed/m.c", dir), "c\n");
    git_make_dirs(fmt("%s/build/x", dir));
    write_file(fmt("%s/build/x/out", dir), "bin\n");
    write_file(fmt("%s/keep.o", dir), "kept\n");
    write_file(fmt("%s/top-only", dir), "t\n");
    write_file(fmt("%s/sub/top-only", dir), "t\n");
    write_file(fmt("%s/sub/sub.o", dir), "o\n");
    git_make_dirs(fmt("%s/emptydir", dir));
    write_file(fmt("%s/sp ace.txt", dir), "s\n");
    write_file(fmt("%s/\xc3\xa9t\xc3\xa9.txt", dir), "utf8\n");
    sh_run(dir, "git mv sub/c.txt sub/c-renamed.txt", NULL);
    sh_run(dir, "chmod +x sub/deep/d.txt", NULL);
    same(dir, "status --porcelain --branch");
    same(dir, "status --porcelain --ignored");
    same(dir, "status --porcelain -uall --ignored");
    same(dir, "status --porcelain -uno");
    same(dir, "status --porcelain=v2 --branch");
    same(dir, "status --porcelain --no-renames");
    same(dir, "status --porcelain --branch --untracked-files=no");
    same(dir, "status");
    same(dir, "diff");
    same(dir, "diff --cached");
    same(dir, "diff -- a.txt");
    same(dir, "diff --cached -- a.txt");
    same(dir, "diff --stat");
    same(dir, "diff --cached --stat");
    same(dir, "diff --name-status --cached");
    same(dir, "rev-parse --abbrev-ref HEAD");
    same(dir, "rev-parse --show-toplevel");
    same(dir, "rev-parse HEAD");
    same(dir, "show HEAD:a.txt");
    same(dir, "show :a.txt");
    same(fmt("%s/sub", dir), "show HEAD:./c.txt");
    same(fmt("%s/sub", dir), "show HEAD:sub/c.txt");
    // Errors the git gutter keys on.
    {
        Str o = STR_INIT, e = STR_INIT;
        int code = mep(dir, "show HEAD:new.txt", &o, &e);
        check(code == 128 && contains(str_cstr(&e), "exists on disk, but not in 'HEAD'"), "show HEAD:untracked error",
              str_cstr(&e));
        code = mep(dir, "show HEAD:nope.txt", &o, &e);
        check(code == 128 && contains(str_cstr(&e), "does not exist in 'HEAD'"), "show HEAD:missing error", str_cstr(&e));
        str_free(&o);
        str_free(&e);
    }
    // A subdirectory cwd: porcelain paths stay repo-relative.
    same(fmt("%s/sub", dir), "status --porcelain --branch");
    same(dir, "-C sub status --porcelain");
}

static void edit(const char *dir, const char *f, const char *line) {
    Str cur = STR_INIT;
    git_read_file(fmt("%s/%s", dir, f), &cur);
    str_append_cstr(&cur, line);
    str_push(&cur, '\n');
    git_write_file(fmt("%s/%s", dir, f), str_view(&cur), false);
    str_free(&cur);
    sh_run(dir, "git add -A", NULL);
}

// A history with branches, merges, an octopus and criss-crosses for log/graph.
static const char *build_history(void) {
    const char *dir = make_temp("history");
    sh_run(dir, "git init -q . && git config core.autocrlf false", NULL);
    edit(dir, "f", "base");
    do_commit(dir, "base commit");
    for (int i = 0; i < 3; i++) {
        edit(dir, "f", fmt("main %d", i));
        do_commit(dir, fmt("main work %d", i));
    }
    sh_run(dir, "git checkout -q -b feature HEAD~2", NULL);
    edit(dir, "g", "feature 1");
    do_commit(dir, "feature one");
    edit(dir, "g", "feature 2");
    do_commit(dir, "feature two\n\nwith a body\nof two lines");
    sh_run(dir, "git checkout -q -b topic main~1", NULL);
    edit(dir, "h", "topic");
    do_commit(dir, "topic work");
    sh_run(dir, "git checkout -q main", NULL);
    edit(dir, "f", "main again");
    do_commit(dir, "main again");
    tick();
    sh_run(dir, "git merge -q --no-ff -m 'Merge branch feature' feature", NULL);
    sh_run(dir, "git checkout -q -b side1 main~2", NULL);
    edit(dir, "s1", "1");
    do_commit(dir, "side one");
    sh_run(dir, "git checkout -q -b side2 main~2", NULL);
    edit(dir, "s2", "2");
    do_commit(dir, "side two");
    sh_run(dir, "git checkout -q -b side3 main~2", NULL);
    edit(dir, "s3", "3");
    do_commit(dir, "side three");
    sh_run(dir, "git checkout -q main", NULL);
    tick();
    sh_run(dir, "git merge -q -m 'Octopus merge' side1 side2 side3", NULL);
    tick();
    sh_run(dir, "git merge -q --no-ff -m 'Merge topic' topic", NULL);
    edit(dir, "f", "after merges");
    do_commit(dir, "after merges");
    sh_run(dir, "git tag v1.0 && git tag -a -m 'annotated' v1.1 HEAD~1", NULL);
    sh_run(dir, "git checkout -q -b crisscross feature", NULL);
    edit(dir, "g", "cc");
    do_commit(dir, "criss cross");
    sh_run(dir, "git checkout -q main", NULL);
    // A fake remote with an upstream.
    Str base = git_base_name(sv_from_cstr(dir));
    sh_run(dir,
           fmt("git init -q --bare ../remote-%s.git && git remote add origin ../remote-%s.git && git push -q origin main "
               "feature 2>/dev/null && git branch -q -u origin/main main",
               str_cstr(&base), str_cstr(&base)),
           NULL);
    str_free(&base);
    edit(dir, "f", "local only");
    do_commit(dir, "local only");
    sh_run(dir, "git checkout -q --detach v1.0~1 && git checkout -q main", NULL);
    return dir;
}

static void test_log_and_refs(const char *dir, const char *label) {
    same_words(dir, "log --date=short --format=%h\t%ad\t%an\t%D\t%s -n 300", fmt("%s log tab format", label));
    same_words(dir, "log --graph --all --color=always --date=short --format=%x1f%h%x1f%ad%x1f%an%x1f%D%x1f%s -n 500",
               fmt("%s log graph color", label));
    same_words(dir, "log --graph --all --date=short --format=%x1f%h%x1f%ad%x1f%an%x1f%D%x1f%s -n 6",
               fmt("%s graph -n 6", label));
    same_words(dir, "log --graph --oneline --all", fmt("%s graph oneline", label));
    same_words(dir, "log --oneline --decorate -n 60 feature --", fmt("%s oneline decorate", label));
    same_words(dir, "log --oneline --decorate -n 60 origin/main --", fmt("%s oneline decorate remote", label));
    same_words(dir, "log -1 --format=%B", fmt("%s log -1 %%B", label));
    same_words(dir, "log -1 --format=%B feature", fmt("%s log -1 %%B body", label));
    same_words(dir, "log", fmt("%s log medium", label));
    same_words(dir, "log --topo-order --format=%h %p %s", fmt("%s topo order", label));
    same_words(dir, "log --first-parent --format=%h %s", fmt("%s first parent", label));
    same_words(dir,
               "for-each-ref --sort=-committerdate --format=%(HEAD)\t%(refname)\t%(refname:short)\t%(upstream:short)\t%"
               "(upstream:track)\t%(committerdate:relative)\t%(subject) refs/heads refs/remotes",
               fmt("%s for-each-ref branches", label));
    same_words(dir, "for-each-ref --format=%(objectname) %(refname)", fmt("%s for-each-ref all", label));
    same_words(dir, "for-each-ref --format=%(refname:short) %(upstream:track) refs/heads",
               fmt("%s for-each-ref track", label));
    same_words(dir, "for-each-ref", fmt("%s for-each-ref default", label));
    same_words(dir, "status --porcelain --branch", fmt("%s status branch ahead", label));
    same_words(dir, "status --porcelain=v2 --branch --show-stash", fmt("%s status v2 ahead", label));
    same_words(dir, "status", fmt("%s status long, ahead", label));
    same_words(dir, "rev-parse HEAD~2 main~2^2 main~3^3 v1.1 v1.1^{commit} HEAD^{tree} feature~1 HEAD@{1} main^0",
               fmt("%s rev-parse revs", label));
    // Every commit's show output.
    Str list = STR_INIT;
    const StrView rev_list[3] = {SV_LIT("git"), SV_LIT("rev-list"), SV_LIT("--all")};
    run_process(rev_list, 3, dir, &list, NULL);
    StrView l = str_view(&list);
    size_t pos = 0;
    int n = 0;
    while (pos < l.len) {
        size_t nl = sv_find_char(l, '\n', pos);
        if (nl == SV_NPOS) nl = l.len;
        StrView h = sv_make(l.ptr + pos, nl - pos);
        pos = nl + 1;
        const int short_len = h.len < 7 ? (int)h.len : 7;
        const StrView show_patch[4] = {SV_LIT("show"), SV_LIT("--stat"), SV_LIT("--patch"), SV_LIT("--format=medium")};
        StrView a1[5] = {show_patch[0], show_patch[1], show_patch[2], show_patch[3], h};
        same_argv(dir, a1, 5, fmt("%s show %.*s", label, short_len, h.ptr));
        StrView a2[2] = {SV_LIT("show"), h};
        same_argv(dir, a2, 2, fmt("%s show plain %.*s", label, short_len, h.ptr));
        n++;
    }
    str_free(&list);
    check(n > 5, fmt("%s showed commits", label), "");
}

static void test_diff_algorithm(void) {
    const char *dir = make_temp("diff");
    sh_run(dir, "git init -q .", NULL);
    // Functions moved/inserted: exercises the slider/indent heuristic.
    const char *a = "#include <x>\n\nint f() {\n    return 1;\n}\n\nint g() {\n    return 2;\n}\n";
    const char *b =
        "#include <x>\n\nint f() {\n    return 1;\n}\n\nint h() {\n    return 3;\n}\n\nint g() {\n    return 2;\n}\n";
    write_file(fmt("%s/c.c", dir), a);
    Str text = STR_INIT;
    for (int i = 0; i < 200; i++) str_appendf(&text, "line %d\n", i);
    git_write_file(fmt("%s/big.txt", dir), str_view(&text), false);
    write_file(fmt("%s/nonl.txt", dir), "a\nb");
    git_write_file(fmt("%s/bin.dat", dir), sv_make("\x00\x01\x02 binary", 10), false);
    write_file(fmt("%s/del.txt", dir), "gone\n");
    write_file(fmt("%s/moved.txt", dir), "a moved file with enough content to be found as a rename\nline two\nline three\n");
    sh_run(dir, "git add -A", NULL);
    do_commit(dir, "c1");
    write_file(fmt("%s/c.c", dir), b);
    Str t2 = str_from(str_view(&text));
    replace_first(&t2, "line 10\n", 8, "LINE TEN\n");
    replace_first(&t2, "line 100\n", 9, "");
    str_append_cstr(&t2, "tail\n");
    {
        size_t pos = sv_find(str_view(&t2), SV_LIT("line 150\n"), 0);
        str_insert(&t2, pos, SV_LIT("inserted a\ninserted b\n"));
    }
    git_write_file(fmt("%s/big.txt", dir), str_view(&t2), false);
    write_file(fmt("%s/nonl.txt", dir), "a\nb\nc");
    git_write_file(fmt("%s/bin.dat", dir), sv_make("\x00\x01\x03 binary!", 11), false);
    git_remove_file(fmt("%s/del.txt", dir));
    sh_run(dir, "git mv moved.txt renamed.txt && echo 'line four' >> renamed.txt", NULL);
    same(dir, "diff");
    same(dir, "diff --stat");
    sh_run(dir, "git add -A", NULL);
    same(dir, "diff --cached");
    same(dir, "diff --cached --stat");
    same(dir, "status --porcelain");
    do_commit(dir, "c2");
    same(dir, "show --stat --patch --format=medium HEAD");
    same(dir, "show HEAD~1");
    // Long names (stat name truncation) and a wide change count.
    git_make_dirs(fmt("%s/a/very/long/directory/name/that/goes/on/and/on", dir));
    Str big = STR_INIT;
    for (int i = 0; i < 300; i++) str_appendf(&big, "%d\n", i);
    git_write_file(fmt("%s/a/very/long/directory/name/that/goes/on/and/on/file-with-a-long-name.txt", dir),
                   str_view(&big), false);
    sh_run(dir, "git add -A", NULL);
    do_commit(dir, "c3");
    same(dir, "show --stat --patch --format=medium HEAD");
    str_free(&text);
    str_free(&t2);
    str_free(&big);
}

static void test_status_edge_cases(void) {
    const char *dir = make_temp("edge");
    sh_run(dir, "git init -q .", NULL);
    write_file(fmt("%s/a.txt", dir), "a\n");
    write_file(fmt("%s/exec.sh", dir), "#!/bin/sh\n");
    write_file(fmt("%s/x", dir), "file that becomes a dir\n");
    write_file(fmt("%s/skip.txt", dir), "s\n");
    write_file(fmt("%s/assume.txt", dir), "u\n");
    write_file(fmt("%s/conflict.txt", dir), "base\n");
    sh_run(dir, "ln -s a.txt link && git add -A", NULL);
    do_commit(dir, "base");
    // Unborn-branch status in a second repo.
    {
        const char *d2 = make_temp("unborn");
        sh_run(d2, "git init -q .", NULL);
        write_file(fmt("%s/f", d2), "f\n");
        sh_run(d2, "git add f", NULL);
        same(d2, "status --porcelain --branch");
        same(d2, "status --porcelain=v2 --branch");
        same(d2, "status");
        Str o = STR_INIT, e = STR_INIT;
        check(mep(d2, "log", &o, &e) == 128 && contains(str_cstr(&e), "does not have any commits yet"), "log on unborn",
              str_cstr(&e));
        str_free(&o);
        str_free(&e);
    }
    // Conflicts.
    sh_run(dir,
           "git checkout -q -b other && echo other > conflict.txt && echo theirs > both.txt && git add -A && git commit "
           "-qm other",
           NULL);
    sh_run(dir,
           "git checkout -q main && echo mine > conflict.txt && echo ours > both.txt && git add -A && git commit -qm mine",
           NULL);
    sh_run(dir, "git merge -q other >/dev/null 2>&1; true", NULL);
    same(dir, "status --porcelain --branch");
    same(dir, "status --porcelain=v2");
    same(dir, "status");
    {
        Str o = STR_INIT, e = STR_INIT;
        check(mep(dir, "commit -m x", &o, &e) == 128 && contains(str_cstr(&e), "unmerged"),
              "commit refuses with conflicts", str_cstr(&e));
        check(mep(dir, "checkout HEAD~1", &o, &e) == 1, "checkout refuses with conflicts", str_cstr(&e));
        str_free(&o);
        str_free(&e);
    }
    check(mep(dir, "add -- conflict.txt both.txt", NULL, NULL) == 0, "add resolves conflicts", "");
    same(dir, "status --porcelain");
    sh_run(dir, "git commit -qm merged", NULL);
    // Type and mode changes, symlink retarget, intent-to-add, skip/assume.
    sh_run(dir, "chmod +x exec.sh && rm link && ln -s exec.sh link", NULL);
    git_remove_file(fmt("%s/x", dir));
    git_make_dirs(fmt("%s/x", dir));
    write_file(fmt("%s/x/inner", dir), "now a dir\n");
    write_file(fmt("%s/ita.txt", dir), "intent\n");
    sh_run(dir, "git add -N ita.txt", NULL);
    sh_run(dir, "git update-index --skip-worktree skip.txt && echo changed > skip.txt", NULL);
    sh_run(dir, "git update-index --assume-unchanged assume.txt && echo changed > assume.txt", NULL);
    same(dir, "status --porcelain");
    same(dir, "status --porcelain=v2");
    same(dir, "diff");
    same(dir, "diff --stat");
    // Racy: same size, rewritten right after staging.
    write_file(fmt("%s/a.txt", dir), "1\n");
    sh_run(dir, "git add a.txt", NULL);
    write_file(fmt("%s/a.txt", dir), "2\n");
    same(dir, "status --porcelain");
    // In-house add -A must leave the same index as git's own add -A.
    const char *twin = make_temp("twin");
    sh_run(dir, fmt("cp -R . %s", twin), NULL);
    mep(dir, "add -A", NULL, NULL);
    sh_run(twin, "git add -A", NULL);
    {
        const char *ls = "git ls-files -s --debug | grep -v ctime | grep -v mtime | grep -v dev: | grep -v uid: | grep -v size:";
        const char *mine = sh_out(dir, ls);
        const char *theirs = sh_out(twin, ls);
        const bool ok = strcmp(mine, theirs) == 0;
        const char *d1 = sh_out(dir, "git ls-files -s");
        const char *d2 = sh_out(twin, "git ls-files -s");
        check(ok, "add -A index matches git's", fmt("%s---\n%s", d1, d2));
    }
    same(dir, "status --porcelain");
    fsck(dir, "edge cases");
    // Submodule.
    const char *subsrc = make_temp("subsrc");
    sh_run(subsrc, "git init -q . && echo s > s.txt && git add -A && git commit -qm sub", NULL);
    sh_run(dir,
           fmt("git -c protocol.file.allow=always submodule -q add %s sub >/dev/null 2>&1 && git commit -qam 'add sub'",
               subsrc),
           NULL);
    same(dir, "status --porcelain");
    write_file(fmt("%s/sub/s.txt", dir), "modified in sub\n");
    same(dir, "status --porcelain");
    same(dir, "status --porcelain=v2");
    sh_run(fmt("%s/sub", dir), "git commit -qam 'sub moved'", NULL);
    same(dir, "status --porcelain");
    same(dir, "diff");
    write_file(fmt("%s/sub/untracked-in-sub", dir), "u\n");
    same(dir, "status --porcelain");
    // Bare repository.
    const char *bare = make_temp("bare");
    sh_run(bare, fmt("git clone -q --bare %s b.git", dir), NULL);
    same(fmt("%s/b.git", bare), "log --oneline -3");
    same(fmt("%s/b.git", bare), "for-each-ref");
    {
        Str o = STR_INIT, e = STR_INIT;
        check(mep(fmt("%s/b.git", bare), "status --porcelain", &o, &e) == 128, "status in bare repo fails", str_cstr(&e));
        str_free(&o);
        str_free(&e);
    }
}

// Merges whose result differs from every parent: git show's dense
// combined diff (`diff --cc`).
static void test_combined_diff(void) {
    const char *dir = make_temp("combined");
    sh_run(dir, "git init -q .", NULL);
    Str base = STR_INIT;
    for (int i = 1; i <= 40; i++) {
        if (i % 10 == 0) str_appendf(&base, "func_%d() {\n", i);
        else str_appendf(&base, "line %d\n", i);
    }
    git_write_file(fmt("%s/f.txt", dir), str_view(&base), false);
    write_file(fmt("%s/g.txt", dir), "a\nb\nc\n");
    write_file(fmt("%s/h.txt", dir), "same\n");
    sh_run(dir, "git add -A", NULL);
    do_commit(dir, "base");
    sh_run(dir, "git checkout -q -b side", NULL);
    sh_run(dir,
           "sed -i.bak 's/^line 5$/five side/; s/^line 25$/twenty-five side/; s/^line 33$/thirty-three side/' f.txt && "
           "rm f.txt.bak",
           NULL);
    write_file(fmt("%s/g.txt", dir), "a\nB side\nc\n");
    sh_run(dir, "git rm -q h.txt", NULL);
    sh_run(dir, "git add -A", NULL);
    do_commit(dir, "side");
    sh_run(dir, "git checkout -q main", NULL);
    sh_run(dir, "sed -i.bak 's/^line 5$/five main/; s/^line 28$/twenty-eight main/; /^line 37$/d' f.txt && rm f.txt.bak",
           NULL);
    write_file(fmt("%s/g.txt", dir), "a\nB main\nc\nd\n");
    sh_run(dir, "git add -A", NULL);
    do_commit(dir, "main");
    tick();
    sh_run(dir, "git merge -q side >/dev/null 2>&1; true", NULL);
    // Resolve by hand, adding something neither side had.
    Str merged = str_from(str_view(&base));
    replace_first(&merged, "line 5\n", 7, "five resolved\nextra line\n");
    replace_first(&merged, "line 25\n", 8, "twenty-five side\n");
    replace_first(&merged, "line 28\n", 8, "twenty-eight main\n");
    replace_first(&merged, "line 33\n", 8, "thirty-three side\n");
    replace_first(&merged, "line 37\n", 8, "");
    git_write_file(fmt("%s/f.txt", dir), str_view(&merged), false);
    write_file(fmt("%s/g.txt", dir), "a\nB both\nc\nd\n");
    write_file(fmt("%s/h.txt", dir), "resurrected\n");
    sh_run(dir, "git add -A", NULL);
    sh_run(dir, "git commit -q -m 'evil merge'", NULL);
    same(dir, "show --stat --patch --format=medium HEAD");
    same(dir, "show HEAD");
    same(dir, "show --stat HEAD");
    // An octopus with a file changed in every branch.
    sh_run(dir, "git checkout -q -b o1 HEAD~1 && echo o1 > o.txt && git add o.txt && git commit -qm o1", NULL);
    sh_run(dir, "git checkout -q -b o2 main~1 && echo o2 > o.txt && git add o.txt && git commit -qm o2", NULL);
    sh_run(dir, "git checkout -q main", NULL);
    tick();
    sh_run(dir, "git merge -q -s ours -m 'octopus-ish' o1 o2 >/dev/null 2>&1; true", NULL);
    sh_run(dir, "echo octo > o.txt && git add o.txt && git commit -q --amend -m 'octopus with o.txt'", NULL);
    same(dir, "show --stat --patch --format=medium HEAD");
    same(dir, "log -p --oneline -3");
    str_free(&base);
    str_free(&merged);
}

static bool exists(const char *path) { return git_file_exists(path); }

// check(sh.Out(cmd) == want, what, sh.Out(cmd)): git is run twice, as before.
static void check_out(const char *dir, const char *cmd, const char *want, const char *what) {
    const bool ok = strcmp(sh_out(dir, cmd), want) == 0;
    check(ok, what, sh_out(dir, cmd));
}

static void test_write_ops(void) {
    const char *dir = make_temp("write");
    sh_run(dir, "git init -q .", NULL);
    write_file(fmt("%s/a.txt", dir), "a\n");
    write_file(fmt("%s/b.txt", dir), "b\n");
    git_make_dirs(fmt("%s/d", dir));
    write_file(fmt("%s/d/c.txt", dir), "c\n");
    write_file(fmt("%s/.gitignore", dir), "*.log\n");
    Str out = STR_INIT, err = STR_INIT;
#define OUT str_cstr(&out)
#define ERR str_cstr(&err)
    // add -A in-house, then the real git must agree on the index.
    check(mep(dir, "add -A", &out, &err) == 0, "add -A", ERR);
    check_out(dir, "git status --porcelain", "A  .gitignore\nA  a.txt\nA  b.txt\nA  d/c.txt\n", "index after add -A");
    check(strcmp(sh_out(dir, "git ls-files -s"), sh_out(dir, "git ls-files -s")) == 0, "ls-files", "");
    // commit in-house with a pre-commit and commit-msg hook.
    git_make_dirs(fmt("%s/.git/hooks", dir));
    git_write_file(fmt("%s/.git/hooks/pre-commit", dir),
                   SV_LIT("#!/bin/sh\necho pre-commit-ran > \"$GIT_DIR_X\"hook.out\nexit 0\n"), true);
    git_write_file(fmt("%s/.git/hooks/commit-msg", dir), SV_LIT("#!/bin/sh\necho 'Signed-off-by: hook' >> \"$1\"\n"),
                   true);
    write_file(fmt("%s/.git/COMMIT_EDITMSG", dir), "First commit\n\n# a comment\nbody line   \n\n\n");
    tick();
    check(mep(dir, "commit -F .git/COMMIT_EDITMSG --cleanup=strip", &out, &err) == 0, "commit", ERR);
    check(exists(fmt("%s/hook.out", dir)), "pre-commit hook ran", "");
    git_remove_file(fmt("%s/hook.out", dir));
    check_out(dir, "git log -1 --format=%B", "First commit\n\nbody line\nSigned-off-by: hook\n\n", "commit message");
    check_out(dir, "git status --porcelain", "", "clean after commit");
    check_out(dir, "git reflog -1 --format=%gs", "commit (initial): First commit\n", "reflog initial");
    fsck(dir, "commit");
    // A failing pre-commit hook aborts.
    git_write_file(fmt("%s/.git/hooks/pre-commit", dir), SV_LIT("#!/bin/sh\nexit 1\n"), true);
    write_file(fmt("%s/a.txt", dir), "a2\n");
    mep(dir, "add a.txt", NULL, NULL);
    check(mep(dir, "commit -m nope", &out, &err) == 1, "failing pre-commit aborts", "");
    git_remove_file(fmt("%s/.git/hooks/pre-commit", dir));
    git_remove_file(fmt("%s/.git/hooks/commit-msg", dir));
    // Unstage / restage / reset -- path.
    check(mep(dir, "reset -- a.txt", NULL, NULL) == 0, "reset -- path", "");
    check_out(dir, "git status --porcelain", " M a.txt\n", "after reset -- a.txt");
    mep(dir, "add -- a.txt", NULL, NULL);
    check_out(dir, "git status --porcelain", "M  a.txt\n", "after add -- a.txt");
    mep(dir, "reset", NULL, NULL);
    check_out(dir, "git status --porcelain", " M a.txt\n", "after reset");
    // Deleted file staged via add -- path.
    git_remove_file(fmt("%s/b.txt", dir));
    mep(dir, "add -- b.txt", NULL, NULL);
    check_out(dir, "git status --porcelain", " M a.txt\nD  b.txt\n", "add -- deleted");
    mep(dir, "reset -- b.txt", NULL, NULL);
    // checkout HEAD -- path discards.
    check(mep(dir, "checkout HEAD -- b.txt", &out, &err) == 0, "checkout HEAD -- b.txt", ERR);
    check(mep(dir, "checkout HEAD -- a.txt", &out, &err) == 0, "checkout HEAD -- a.txt", ERR);
    check_out(dir, "git status --porcelain", "", "clean after checkout -- paths");
    check(mep(dir, "checkout HEAD -- nope.txt", &out, &err) == 1, "checkout HEAD -- missing fails", "");
    // clean -fd on an untracked dir and file, ignored left alone.
    git_make_dirs(fmt("%s/junk/deeper", dir));
    write_file(fmt("%s/junk/deeper/x", dir), "x\n");
    write_file(fmt("%s/stray.txt", dir), "s\n");
    write_file(fmt("%s/keep.log", dir), "l\n");
    check(mep(dir, "clean -fd -- junk/", &out, &err) == 0 && !exists(fmt("%s/junk", dir)), "clean -fd dir", ERR);
    check(mep(dir, "clean -fd -- stray.txt", NULL, NULL) == 0 && !exists(fmt("%s/stray.txt", dir)), "clean -fd file", "");
    check(exists(fmt("%s/keep.log", dir)), "clean leaves ignored files", "");
    // Ignored files inside an untracked directory survive `clean -fd`, as with git.
    git_make_dirs(fmt("%s/mixed", dir));
    write_file(fmt("%s/mixed/gone.txt", dir), "u\n");
    write_file(fmt("%s/mixed/secret.log", dir), "keep me\n");
    check(mep(dir, "clean -fd -- mixed/", NULL, NULL) == 0 && !exists(fmt("%s/mixed/gone.txt", dir)) &&
              exists(fmt("%s/mixed/secret.log", dir)),
          "clean -fd keeps ignored files in untracked dirs", "");
    git_remove_all(fmt("%s/mixed", dir));
    // Branches + checkout.
    check(mep(dir, "checkout -b feature", &out, &err) == 0, "checkout -b", ERR);
    check(strcmp(sh_out(dir, "git rev-parse --abbrev-ref HEAD"), "feature\n") == 0, "on feature", "");
    write_file(fmt("%s/f.txt", dir), "feature file\n");
    write_file(fmt("%s/a.txt", dir), "a feature\n");
    mep(dir, "add -A", NULL, NULL);
    tick();
    check(mep(dir, "commit -m 'feature work'", &out, &err) == 0, "commit on feature", ERR);
    check(mep(dir, "checkout main", &out, &err) == 0, "checkout main", ERR);
    check(!exists(fmt("%s/f.txt", dir)), "checkout removed feature-only file", "");
    check_out(dir, "git status --porcelain", "", "clean after checkout main");
    // Refuse to clobber local changes.
    write_file(fmt("%s/a.txt", dir), "local edit\n");
    check(mep(dir, "checkout feature", &out, &err) == 1 && contains(ERR, "would be overwritten"), "checkout refuses dirty",
          ERR);
    // Non-conflicting local change carries over.
    mep(dir, "checkout HEAD -- a.txt", NULL, NULL);
    write_file(fmt("%s/b.txt", dir), "b local\n");
    check(mep(dir, "checkout feature", &out, &err) == 0, "checkout carries local change", ERR);
    check_out(dir, "git status --porcelain", " M b.txt\n", "local change kept");
    // Untracked file in the way.
    mep(dir, "checkout HEAD -- b.txt", NULL, NULL);
    mep(dir, "checkout main", NULL, NULL);
    write_file(fmt("%s/f.txt", dir), "untracked in the way\n");
    check(mep(dir, "checkout feature", &out, &err) == 1 && contains(ERR, "untracked working tree files"),
          "checkout refuses untracked clobber", ERR);
    git_remove_file(fmt("%s/f.txt", dir));
    // Fast-forward merge.
    {
        const bool ok = mep(dir, "merge feature", &out, &err) == 0 && contains(OUT, "Fast-forward");
        check(ok, "merge ff", fmt("%s%s", ERR, OUT));
    }
    check(strcmp(sh_out(dir, "git rev-parse main"), sh_out(dir, "git rev-parse feature")) == 0, "main fast-forwarded", "");
    check_out(dir, "git status --porcelain", "", "clean after ff");
    check(mep(dir, "merge feature", &out, &err) == 0 && strcmp(OUT, "Already up to date.\n") == 0, "merge up to date", OUT);
    // Branch delete.
    check(mep(dir, "branch -D main", &out, &err) == 1, "cannot delete checked-out branch", "");
    mep(dir, "checkout -b tmp", NULL, NULL);
    check(mep(dir, "checkout main", NULL, NULL) == 0, "back to main", "");
    check(mep(dir, "branch -D tmp", &out, &err) == 0 && sh_out(dir, "git branch --list tmp")[0] == '\0', "branch -D", ERR);
    fsck(dir, "branch/checkout/merge");
    // Detached checkout.
    check(mep(dir, "checkout HEAD~1", &out, &err) == 0, "detached checkout", ERR);
    check(strcmp(sh_out(dir, "git rev-parse --abbrev-ref HEAD"), "HEAD\n") == 0, "detached", "");
    same(dir, "status --porcelain --branch");
    mep(dir, "checkout main", NULL, NULL);
    // Amend.
    write_file(fmt("%s/a.txt", dir), "amended\n");
    mep(dir, "add a.txt", NULL, NULL);
    tick();
    check(mep(dir, "commit --amend -m 'feature work (amended)'", &out, &err) == 0, "amend", ERR);
    check_out(dir, "git log -1 --format=%s%n%an", "feature work (amended)\nA U Thor\n", "amended commit");
    check(strcmp(sh_out(dir, "git rev-list --count HEAD"), "2\n") == 0, "amend replaced the commit", "");
    fsck(dir, "amend");
    // Directory/file switches.
    sh_run(dir, "git checkout -q -b dfile && echo f > df && git add df && git commit -qm 'df is a file'", NULL);
    sh_run(dir, "git checkout -q -b ddir main && mkdir df && echo i > df/inner && git add df && git commit -qm 'df is a dir'",
           NULL);
    check(mep(dir, "checkout dfile", &out, &err) == 0 && !git_is_directory(fmt("%s/df", dir)) && exists(fmt("%s/df", dir)),
          "checkout dir -> file", ERR);
    check(mep(dir, "checkout ddir", &out, &err) == 0 && exists(fmt("%s/df/inner", dir)), "checkout file -> dir", ERR);
    check_out(dir, "git status --porcelain", "", "clean after D/F switches");
    // An untracked directory where the target has a file: refuse, keep it.
    sh_run(dir, "git checkout -q main", NULL);
    git_make_dirs(fmt("%s/df", dir));
    write_file(fmt("%s/df/precious.txt", dir), "untracked work\n");
    check(mep(dir, "checkout dfile", &out, &err) == 1 && exists(fmt("%s/df/precious.txt", dir)),
          "checkout refuses to replace an untracked directory", ERR);
    // An untracked file where the target needs a directory: refuse.
    git_remove_all(fmt("%s/df", dir));
    write_file(fmt("%s/df", dir), "untracked file\n");
    check(mep(dir, "checkout ddir", &out, &err) == 1 && exists(fmt("%s/df", dir)),
          "checkout refuses to replace an untracked file with a directory", ERR);
    git_remove_file(fmt("%s/df", dir));
    fsck(dir, "D/F checkouts");
#undef OUT
#undef ERR
    str_free(&out);
    str_free(&err);
}

static void test_stash(void) {
    const char *dir = make_temp("stash");
    sh_run(dir, "git init -q .", NULL);
    write_file(fmt("%s/a.txt", dir), "a\n");
    write_file(fmt("%s/b.txt", dir), "b\n");
    sh_run(dir, "git add -A", NULL);
    do_commit(dir, "base");
    Str out = STR_INIT, err = STR_INIT;
    {
        const bool ok = mep(dir, "stash push --include-untracked", &out, &err) == 0 &&
                        strcmp(str_cstr(&out), "No local changes to save\n") == 0;
        check(ok, "stash nothing", fmt("%s%s", str_cstr(&out), str_cstr(&err)));
    }
    write_file(fmt("%s/a.txt", dir), "a staged\n");
    sh_run(dir, "git add a.txt", NULL);
    write_file(fmt("%s/a.txt", dir), "a staged then more\n");
    write_file(fmt("%s/new.txt", dir), "staged new\n");
    sh_run(dir, "git add new.txt", NULL);
    git_remove_file(fmt("%s/b.txt", dir));
    git_make_dirs(fmt("%s/u", dir));
    write_file(fmt("%s/u/untracked.txt", dir), "u\n");
    const char *before = sh_out(dir, "git status --porcelain");
    tick();
    check(mep(dir, "stash push --include-untracked -m 'my stash'", &out, &err) == 0, "stash push -u", str_cstr(&err));
    check(strcmp(str_cstr(&out), "Saved working directory and index state On main: my stash\n") == 0, "stash push output",
          str_cstr(&out));
    check_out(dir, "git status --porcelain", "", "clean after stash push");
    same_words(dir, "stash list --format=%gd\t%cr\t%gs", "stash list");
    same(dir, "stash show -p --stat stash@{0}");
    fsck(dir, "stash push");
    check(contains(sh_out(dir, "git stash show --include-untracked --name-only stash@{0}"), "u/untracked.txt"),
          "untracked files are in the stash", "");
    // Second stash, then apply the older one by index.
    write_file(fmt("%s/b.txt", dir), "b changed\n");
    tick();
    check(mep(dir, "stash push --include-untracked", &out, &err) == 0, "second stash", str_cstr(&err));
    same_words(dir, "stash list --format=%gd\t%cr\t%gs", "stash list 2");
    check(mep(dir, "stash apply stash@{1}", &out, &err) == 0, "stash apply stash@{1}", str_cstr(&err));
    const char *after = sh_out(dir, "git status --porcelain");
    // git stash apply (no --index) restores the worktree; new files come back staged.
    check(strcmp(after, " M a.txt\n D b.txt\nA  new.txt\n?? u/\n") == 0, "state after apply",
          fmt("%s\n(before: %s)", after, before));
    // Clean and pop the newer one.
    sh_run(dir, "git reset -q --hard && git clean -qfd", NULL);
    check(mep(dir, "stash pop stash@{0}", &out, &err) == 0, "stash pop", str_cstr(&err));
    check_out(dir, "git status --porcelain", " M b.txt\n", "after pop");
    same_words(dir, "stash list --format=%gd\t%cr\t%gs", "stash list after pop");
    sh_run(dir, "git checkout -q -- .", NULL);
    check(mep(dir, "stash drop stash@{0}", &out, &err) == 0, "stash drop", str_cstr(&err));
    check_out(dir, "git stash list", "", "stash list empty");
    check(!exists(fmt("%s/.git/refs/stash", dir)), "refs/stash gone", "");
    fsck(dir, "stash apply/pop/drop");
    // Conflicting apply goes through the CLI and reports like git.
    write_file(fmt("%s/a.txt", dir), "stashed version\n");
    tick();
    mep(dir, "stash push", NULL, NULL);
    write_file(fmt("%s/a.txt", dir), "committed version\n");
    sh_run(dir, "git commit -qam conflicting", NULL);
    int code = mep(dir, "stash apply", &out, &err);
    check(code != 0, "conflicting stash apply fails (CLI fallback)", fmt("%s%s", str_cstr(&out), str_cstr(&err)));
    str_free(&out);
    str_free(&err);
}

static void test_worktrees(void) {
    const char *dir = make_temp("wt");
    sh_run(dir, "git init -q .", NULL);
    write_file(fmt("%s/a.txt", dir), "a\n");
    git_make_dirs(fmt("%s/sub", dir));
    write_file(fmt("%s/sub/s.txt", dir), "s\n");
    sh_run(dir, "git add -A", NULL);
    do_commit(dir, "base");
    sh_run(dir, "git branch existing", NULL);
    Str out = STR_INIT, err = STR_INIT;
    const char *wt1 = fmt("%s-wt1", dir), *wt2 = fmt("%s-wt2", dir);
    check(mep(dir, fmt("worktree add -b ws1 %s HEAD", wt1), &out, &err) == 0, "worktree add -b", str_cstr(&err));
    check(mep(dir, fmt("worktree add %s existing", wt2), &out, &err) == 0, "worktree add existing", str_cstr(&err));
    check(mep(dir, fmt("worktree add %s-wt3 existing", dir), &out, &err) == 128 &&
              contains(str_cstr(&err), "already used by worktree"),
          "worktree add refuses checked-out branch", str_cstr(&err));
    same(dir, "worktree list --porcelain");
    check_out(wt1, "git status --porcelain", "", "new worktree clean");
    check(strcmp(sh_out(wt1, "git rev-parse --abbrev-ref HEAD"), "ws1\n") == 0, "worktree branch", "");
    same(wt1, "status --porcelain --branch");
    same_words(wt1, "log --format=%h %D %s", "log in worktree");
    same(wt1, "rev-parse --show-toplevel");
    fsck(dir, "worktree add");
    // Commit inside the worktree in-house.
    write_file(fmt("%s/w.txt", wt1), "w\n");
    mep(wt1, "add -A", NULL, NULL);
    tick();
    check(mep(wt1, "commit -m 'in worktree'", &out, &err) == 0, "commit in worktree", str_cstr(&err));
    check(strcmp(sh_out(dir, "git log -1 --format=%s ws1"), "in worktree\n") == 0, "worktree commit landed on ws1", "");
    check_out(dir, "git status --porcelain", "", "main worktree untouched");
    // Dirty worktree refuses removal without --force.
    write_file(fmt("%s/dirty.txt", wt2), "d\n");
    check(mep(dir, fmt("worktree remove %s", wt2), &out, &err) == 128 &&
              contains(str_cstr(&err), "contains modified or untracked files"),
          "worktree remove refuses dirty", str_cstr(&err));
    check(mep(dir, fmt("worktree remove --force %s", wt2), &out, &err) == 0 && !exists(wt2), "worktree remove --force",
          str_cstr(&err));
    check(mep(dir, fmt("worktree remove %s", wt1), &out, &err) == 0 && !exists(wt1), "worktree remove clean",
          str_cstr(&err));
    same(dir, "worktree list --porcelain");
    check(!contains(sh_out(dir, "git worktree list --porcelain"), "wt1"), "git agrees worktree is gone", "");
    check(strcmp(sh_out(dir, "git branch --list ws1"), "") != 0, "branch survives worktree removal", "");
    fsck(dir, "worktree remove");
    // prune
    mep(dir, fmt("worktree add -b ws3 %s-wt3 HEAD", dir), NULL, NULL);
    git_remove_all(fmt("%s-wt3", dir));
    check(mep(dir, "worktree prune", NULL, NULL) == 0, "worktree prune", "");
    check(!contains(sh_out(dir, "git worktree list --porcelain"), "wt3"), "pruned", "");
    str_free(&out);
    str_free(&err);
}

static void test_packed(const char *dir) {
    sh_run(dir, "git gc -q --aggressive 2>/dev/null; git repack -adq", NULL);
    test_log_and_refs(dir, "packed");
    same(dir, "status --porcelain --branch");
}

static void test_index_versions(void) {
    static const int versions[3] = {2, 3, 4};
    for (int vi = 0; vi < 3; vi++) {
        const int v = versions[vi];
        const char *dir = make_temp(fmt("idx%d", v));
        sh_run(dir, fmt("git init -q . && git config index.version %d", v), NULL);
        for (int i = 0; i < 20; i++) {
            git_make_dirs(fmt("%s/dir%d", dir, i % 4));
            write_file(fmt("%s/dir%d/file-%d.txt", dir, i % 4, i), fmt("%d\n", i));
        }
        sh_run(dir, "git add -A", NULL);
        if (v == 3) sh_run(dir, "git update-index --skip-worktree dir0/file-0.txt", NULL);
        do_commit(dir, "c");
        same(dir, "status --porcelain");
        // Read + write round trip must be byte-compatible enough for git.
        GitIndex idx;
        git_index_init(&idx);
        Str err = STR_INIT;
        const char *path = fmt("%s/.git/index", dir);
        check(git_index_load(&idx, path, &err), fmt("index v%d load", v), str_cstr(&err));
        check(idx.len == 20, fmt("index v%d entries", v), "");
        check(git_index_save(&idx, path, &err), fmt("index v%d save", v), str_cstr(&err));
        git_index_free(&idx);
        str_free(&err);
        check_out(dir, "git status --porcelain", "", fmt("git status clean after v%d write", v));
        check(contains(sh_out(dir, "git ls-files -s | wc -l"), "20"), "ls-files after write", "");
        if (v == 3) check(starts_with(sh_out(dir, "git ls-files -v dir0/file-0.txt"), "S "), "skip-worktree kept", "");
        // in-house add then git agrees
        write_file(fmt("%s/dir1/file-1.txt", dir), "changed\n");
        mep(dir, "add -A", NULL, NULL);
        check_out(dir, "git status --porcelain", "M  dir1/file-1.txt\n", fmt("add on v%d", v));
    }
}

static void test_stage_content(void) {
    const char *dir = make_temp("stagehunk");
    sh_run(dir, "git init -q .", NULL);
    write_file(fmt("%s/f.txt", dir), "1\n2\n3\n");
    sh_run(dir, "git add -A", NULL);
    do_commit(dir, "c");
    write_file(fmt("%s/f.txt", dir), "1\nTWO\n3\nfour\n");
    Str discover_err = STR_INIT;
    GitRepo *r = git_repo_discover(sv_from_cstr(dir), &discover_err);
    str_free(&discover_err);
    Str err = STR_INIT;
    check(r && git_stage_content(r, SV_LIT("f.txt"), SV_LIT("1\nTWO\n3\n"), &err), "stage content", str_cstr(&err));
    check_out(dir, "git status --porcelain", "MM f.txt\n", "partial stage");
    check(contains(sh_out(dir, "git diff --cached"), "+TWO"), "staged hunk", "");
    check(contains(sh_out(dir, "git diff"), "+four"), "unstaged hunk remains", "");
    str_free(&err);
    if (r) git_repo_free(r);
}

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

// Times git_run_command; `out` is appended to, as the old test's was.
static double time_it(const char *path, const StrView *argv, size_t argc, Str *out) {
    const double t0 = now_seconds();
    Str err = STR_INIT;
    git_run_command(argv, argc, path, out, &err, NULL);
    str_free(&err);
    return now_seconds() - t0;
}

static void test_big_repo(const char *path) {
    if (!path[0] || !exists(fmt("%s/.git", path))) return;
    printf("== this repository: %s\n", path);
    Str out = STR_INIT;
    const StrView status[4] = {SV_LIT("git"), SV_LIT("status"), SV_LIT("--porcelain"), SV_LIT("--branch")};
    const StrView ignored[4] = {SV_LIT("git"), SV_LIT("status"), SV_LIT("--ignored"), SV_LIT("--porcelain")};
    const StrView log[6] = {SV_LIT("git"), SV_LIT("log"), SV_LIT("--date=short"), SV_LIT("--format=%h\t%ad\t%an\t%D\t%s"),
                            SV_LIT("-n"), SV_LIT("300")};
    const StrView graph[9] = {SV_LIT("git"),
                              SV_LIT("log"),
                              SV_LIT("--graph"),
                              SV_LIT("--all"),
                              SV_LIT("--color=always"),
                              SV_LIT("--date=short"),
                              SV_LIT("--format=%x1f%h%x1f%ad%x1f%an%x1f%D%x1f%s"),
                              SV_LIT("-n"),
                              SV_LIT("500")};
    double t_status = time_it(path, status, 4, &out);
    double t_status2 = time_it(path, status, 4, &out);
    double t_ign = time_it(path, ignored, 4, &out);
    double t_log = time_it(path, log, 6, &out);
    double t_graph = time_it(path, graph, 9, &out);
    str_free(&out);
    printf("   status: %.3fs (warm %.3fs)  status --ignored: %.3fs  log -n 300: %.3fs  graph -n 500: %.3fs\n", t_status,
           t_status2, t_ign, t_log, t_graph);
    check(t_status2 < 1.0, "status on this repo under a second", "");
    same_argv(path, status + 1, 3, "this repo status");
    const StrView status_v2[3] = {SV_LIT("status"), SV_LIT("--porcelain=v2"), SV_LIT("--branch")};
    same_argv(path, status_v2, 3, "this repo status v2");
    same_argv(path, log + 1, 5, "this repo log");
    same_argv(path, graph + 1, 8, "this repo graph");
    const StrView refs[5] = {
        SV_LIT("for-each-ref"), SV_LIT("--sort=-committerdate"),
        SV_LIT("--format=%(HEAD)\t%(refname)\t%(refname:short)\t%(upstream:short)\t%(upstream:track)\t%(committerdate:"
               "relative)\t%(subject)"),
        SV_LIT("refs/heads"), SV_LIT("refs/remotes")};
    same_argv(path, refs, 5, "this repo for-each-ref");
    const StrView show[5] = {SV_LIT("show"), SV_LIT("--stat"), SV_LIT("--patch"), SV_LIT("--format=medium"),
                             SV_LIT("HEAD~1")};
    same_argv(path, show, 5, "this repo show HEAD~1");
    const StrView worktrees[3] = {SV_LIT("worktree"), SV_LIT("list"), SV_LIT("--porcelain")};
    same_argv(path, worktrees, 3, "this repo worktree list");
    const StrView toplevel[2] = {SV_LIT("rev-parse"), SV_LIT("--show-toplevel")};
    same_argv(path, toplevel, 2, "this repo toplevel");
}

int main(int argc, char **argv) {
    const char *repo_path = "";
#ifdef MEP_SOURCE_DIR
    repo_path = MEP_SOURCE_DIR;
#endif
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "--repo") == 0 && i + 1 < argc) repo_path = argv[++i];
    Str git_version = STR_INIT;
    const StrView version_argv[2] = {SV_LIT("git"), SV_LIT("--version")};
    if (run_process(version_argv, 2, ".", &git_version, NULL) != 0) {
        printf("git not found: skipping mep-git-test (git is needed as the test oracle)\n");
        str_free(&git_version);
        return 0;
    }
    // Benchmark/compare against this repository with the user's real
    // environment first, before set_env isolates HOME and config.
    test_big_repo(repo_path);
    set_env();
    test_sha1();
    test_wildmatch();
    test_supported_argv();
    test_basic_repo();
    const char *hist = build_history();
    test_log_and_refs(hist, "loose");
    test_packed(hist);
    test_diff_algorithm();
    test_combined_diff();
    test_status_edge_cases();
    test_index_versions();
    test_write_ops();
    test_stash();
    test_worktrees();
    test_stage_content();
    StrView version = git_trim(str_view(&git_version));
    printf("mep-git-test: %d passed, %d failed (%.*s)\n", g_pass, g_fail, (int)version.len, version.ptr);
    if (g_fail) printf("scratch repositories kept in %s\n", str_cstr(&g_root));
    else if (g_root.len) git_remove_all(str_cstr(&g_root));
    str_free(&git_version);
    str_free(&g_root);
    pool_free();
    return g_fail ? 1 : 0;
}
