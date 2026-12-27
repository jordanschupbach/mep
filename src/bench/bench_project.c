#define _POSIX_C_SOURCE 200809L
// Whole-project search and Git workloads against the source checkout.
#include "bench/register.h"
#include "bench/fixtures.h"

#include "base/fs.h"
#include "git/git.h"
#include "project_search.h"

#include <stdio.h>
#include <stdlib.h>

typedef struct SearchWorkload {
    const char *scenario;
    const char *pattern;
    bool fixed;
    bool files_only;
} SearchWorkload;

static void count_line(void *context, StrView line) {
    (void)line;
    size_t *count = context;
    (*count)++;
}

static void measure_search(void *context) {
    const SearchWorkload *workload = context;
    RgOptions options;
    rg_options_init(&options);
    str_set(&options.pattern, sv_from_cstr(workload->pattern));
    options.fixed_strings = workload->fixed;
    options.files_only = workload->files_only;
    options.line_number = true;
    strlist_push_cstr(&options.paths, "src");
    strlist_push_cstr(&options.paths, "tools");
    strlist_push_cstr(&options.paths, "docs");
    strlist_push_cstr(&options.paths, "plans");
    size_t count = 0;
    rg_run(&options, MEP_SOURCE_DIR, count_line, NULL, &count);
    rg_options_free(&options);
}

static void bench_search(void *context) {
    BenchSession *session = context;
    SearchWorkload workloads[] = {
        {"literal_common", "PushUndo", true, false},
        {"literal_rare", "ShiftDecorationsForLineEdit", true, false},
        {"regex_word", "\\bkMaxUndo\\b", false, false},
        {"regex_no_literal", "[A-Z]{3}_[A-Z]{3}[0-9]", false, false},
        {"files_list", "", false, true},
    };
    for (size_t i = 0; i < sizeof workloads / sizeof workloads[0]; i++)
        bench_measure(session, workloads[i].scenario, 1, measure_search, &workloads[i]);
}

static void measure_discover(void *context) {
    (void)context;
    Str err = STR_INIT;
    GitRepo *repo = git_repo_discover(SV_LIT(MEP_SOURCE_DIR), &err);
    git_repo_free(repo);
    str_free(&err);
}

static void measure_status(void *context) {
    GitRepo *repo = context;
    GitStatusOptions options;
    git_status_options_init(&options);
    options.ahead_behind = false;
    GitStatusResult result;
    git_status_result_init(&result);
    Str err = STR_INIT;
    git_status(repo, &options, &result, &err, NULL);
    str_free(&err);
    git_status_result_free(&result);
    git_status_options_free(&options);
}

static void measure_fresh_status(void *context) {
    (void)context;
    Str err = STR_INIT;
    GitRepo *repo = git_repo_discover(SV_LIT(MEP_SOURCE_DIR), &err);
    if (repo) measure_status(repo);
    git_repo_free(repo);
    str_free(&err);
}

static void measure_branch(void *context) {
    GitBranchInfo info = {0};
    git_get_branch_info(context, &info, true);
    git_branch_info_free(&info);
}

static void bench_git(void *context) {
    BenchSession *session = context;
    bench_measure(session, "discover", 1, measure_discover, NULL);
    Str err = STR_INIT;
    GitRepo *repo = git_repo_discover(SV_LIT(MEP_SOURCE_DIR), &err);
    if (repo) {
        bench_measure(session, "status", 1, measure_status, repo);
        bench_measure(session, "status_fresh_repo", 1, measure_fresh_status, NULL);
        bench_measure(session, "branch_info", 1, measure_branch, repo);
        git_repo_free(repo);
    } else {
        fprintf(stderr, "project/git: no repository (%s), skipped\n", str_cstr(&err));
    }
    str_free(&err);
}

enum { repo_files = 5000, repo_commits = 1000 };

// A repository of 5,000 files in 100 directories with 1,000 commits, each touching
// three files; written once by git's own fast-import, then checked out.
static Str generated_repo(void) {
    Str dir = STR_INIT;
    fs_temp_dir(&dir);
    str_append(&dir, SV_LIT("/mep-bench-git-v1"));
    Str done = str_from(str_view(&dir));
    str_append(&done, SV_LIT("/.git/mep-bench-ready"));
    if (fs_exists(str_cstr(&done))) {
        str_free(&done);
        return dir;
    }
    fs_remove_all(str_cstr(&dir));
    Str command = STR_INIT;
    str_appendf(&command, "git init -q -b main '%s' && git -C '%s' fast-import --quiet", str_cstr(&dir), str_cstr(&dir));
    FILE *in = popen(str_cstr(&command), "w");
    BenchRng rng = BENCH_RNG_INIT;
    for (int c = 0; in && c < repo_commits; c++) {
        fprintf(in, "commit refs/heads/main\ncommitter Bench <bench@example.com> %d +0000\ndata 12\ncommit %05d\n",
                1700000000 + c * 600, c);
        const int count = c == 0 ? repo_files : 3;
        for (int f = 0; f < count; f++) {
            const int file = c == 0 ? f : (int)bench_rng_below(&rng, repo_files);
            Str body = STR_INIT;
            for (int l = 0; l < 60; l++)
                str_appendf(&body, "line %d of file %d%s\n", l, file, l == c % 60 ? " as changed later" : "");
            fprintf(in, "M 100644 inline dir%02d/file%04d.txt\ndata %zu\n%s\n", file % 100, file, body.len, str_cstr(&body));
            str_free(&body);
        }
    }
    bool ok = in && pclose(in) == 0;
    str_clear(&command);
    str_appendf(&command, "git -C '%s' reset -q --hard main", str_cstr(&dir));
    ok = ok && system(str_cstr(&command)) == 0 && fs_write_file(str_cstr(&done), SV_LIT("ok\n"));
    str_free(&command);
    str_free(&done);
    if (!ok) str_free(&dir);
    return dir;
}

typedef struct GitWork {
    const char *dir;
    StrView argv[8];
    size_t argc;
    int status;
    size_t bytes;
} GitWork;

static void run_git(void *context) {
    GitWork *work = context;
    Str out = STR_INIT, err = STR_INIT;
    work->status = git_run_command(work->argv, work->argc, work->dir, &out, &err, NULL);
    work->bytes = out.len;
    str_free(&out);
    str_free(&err);
}

static void bench_git_large(void *context) {
    Str dir = generated_repo();
    if (!dir.len) {
        fprintf(stderr, "project/git_large: needs git to build its repository; skipped\n");
        return;
    }
    const struct {
        const char *name, *argv[8];
        bool silent;  // printing nothing is the right answer
    } cases[] = {  // blame and path-limited logs run the git binary, so they are not mep's to time
        {"status_clean", {"git", "status", "--porcelain"}, true},
        {"log_100", {"git", "log", "--oneline", "-n", "100"}, false},
        {"log_all", {"git", "log", "--oneline"}, false},
        {"show_head", {"git", "show", "HEAD"}, false},
        {"diff_100_commits", {"git", "diff", "HEAD~100", "HEAD"}, false},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        GitWork work = {.dir = str_cstr(&dir)};
        while (work.argc < 8 && cases[i].argv[work.argc]) {
            work.argv[work.argc] = sv_from_cstr(cases[i].argv[work.argc]);
            work.argc++;
        }
        run_git(&work);
        if (work.status != 0 || (!cases[i].silent && !work.bytes))
            fprintf(stderr, "project/git_large/%s: status %d, %zu bytes; not measured\n", cases[i].name, work.status, work.bytes);
        else bench_measure(context, cases[i].name, repo_files, run_git, &work);
    }
    str_free(&dir);
}

void bench_register_project(BenchSession *session) {
    bench_add(session, "project/search", bench_search, session);
    bench_add(session, "project/git", bench_git, session);
    bench_add(session, "project/git_large", bench_git_large, session);
}
