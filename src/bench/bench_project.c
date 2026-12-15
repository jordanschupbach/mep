// Whole-project search and Git workloads against the source checkout.
#include "bench/register.h"
#include "bench/fixtures.h"

#include "git/git.h"
#include "project_search.h"

#include <stdio.h>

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

void bench_register_project(BenchSession *session) {
    bench_add(session, "project/search", bench_search, session);
    bench_add(session, "project/git", bench_git, session);
}
