// The in-house git as job-manager tasks. See git_job.h.

#include "git/git_job.h"

#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "base/thread.h"
#include "git/git.h"

static AtomicInt g_use_cli = {-1};  // -1: not decided yet (read the environment)

// Same shape as a process job's line splitting: CRLF loses the CR.
static void emit_lines(MepJob *job, StrView text, bool to_err) {
    size_t pos = 0;
    while (pos < text.len) {
        size_t nl = sv_find_char(text, '\n', pos);
        if (nl == SV_NPOS) nl = text.len;
        StrView line = sv_make(text.ptr + pos, nl - pos);
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        if (to_err) job_task_emit_err(job, line);
        else job_task_emit(job, line);
        pos = nl + 1;
    }
}

bool git_in_house_enabled(void) {
    int64_t v = atomic_int_load(&g_use_cli);
    if (v < 0) {
        const char *e = getenv("MEP_GIT_BACKEND");
        v = (e && strcmp(e, "cli") == 0) ? 1 : 0;
        atomic_int_store(&g_use_cli, v);
    }
    return v == 0;
}

void git_set_use_cli(bool cli) { atomic_int_store(&g_use_cli, cli ? 1 : 0); }

typedef struct TaskBox {
    GitTask task;
} TaskBox;

static bool job_cancelled(void *ctx) { return job_task_cancelled((const MepJob *)ctx); }

static int task_run(void *ctx, MepJob *job) {
    TaskBox *box = (TaskBox *)ctx;
    Str out = STR_INIT, err = STR_INIT;
    const GitCancel cancel = {job_cancelled, job};
    const int code = box->task.run(box->task.ctx, &out, &err, &cancel);
    emit_lines(job, str_view(&out), false);
    emit_lines(job, str_view(&err), true);
    str_free(&out);
    str_free(&err);
    return code;
}

static void task_cancel(void *ctx) {
    TaskBox *box = (TaskBox *)ctx;
    if (box->task.cancel) box->task.cancel(box->task.ctx);
}

static void task_free(void *ctx) {
    TaskBox *box = (TaskBox *)ctx;
    if (box->task.free) box->task.free(box->task.ctx);
    free(box);
}

int git_spawn_task(GitTask task, const JobCallbacks *callbacks, const char *debug_name) {
    TaskBox *box = (TaskBox *)xcalloc(1, sizeof *box);
    box->task = task;
    const JobTask jt = {task_run, task_cancel, task_free, box};
    return job_manager_spawn_task(jt, callbacks, debug_name);
}

typedef struct InHouse {
    StrList argv;
    Str cwd;
} InHouse;

static int in_house_run(void *ctx, Str *out, Str *err, const GitCancel *cancel) {
    InHouse *h = (InHouse *)ctx;
    StrView *views = (StrView *)xmalloc((h->argv.len + 1) * sizeof *views);
    for (size_t i = 0; i < h->argv.len; i++) views[i] = str_view(&h->argv.items[i]);
    const int code = git_run_command(views, h->argv.len, str_cstr(&h->cwd), out, err, cancel);
    free(views);
    return code == -2 ? 128 : code;
}

static void in_house_free(void *ctx) {
    InHouse *h = (InHouse *)ctx;
    strlist_free(&h->argv);
    str_free(&h->cwd);
    free(h);
}

int git_spawn_in_house(const StrView *argv, size_t argc, const char *cwd, const JobCallbacks *callbacks) {
    if (!git_in_house_enabled() || !git_is_supported(argv, argc)) return 0;
    Str name = str_from(SV_LIT("git (in-house)"));
    for (size_t i = 1; i < argc && i < 4; i++) {
        str_push(&name, ' ');
        str_append(&name, argv[i]);
    }
    InHouse *h = (InHouse *)xcalloc(1, sizeof *h);
    for (size_t i = 0; i < argc; i++) strlist_push(&h->argv, argv[i]);
    h->cwd = str_from_cstr(cwd ? cwd : "");
    const GitTask task = {in_house_run, NULL, in_house_free, h};
    const int id = git_spawn_task(task, callbacks, str_cstr(&name));
    str_free(&name);
    return id;
}

int git_spawn(const StrView *argv, size_t argc, const char *cwd, const JobCallbacks *callbacks) {
    const int id = git_spawn_in_house(argv, argc, cwd, callbacks);
    if (id) return id;
    const char **a = (const char **)xmalloc((argc + 1) * sizeof *a);
    Str *owned = (Str *)xcalloc(argc + 1, sizeof *owned);
    for (size_t i = 0; i < argc; i++) {
        owned[i] = str_from(argv[i]);
        a[i] = str_cstr(&owned[i]);
    }
    const int jid = job_manager_spawn(a, argc, cwd ? cwd : "", callbacks, false, NULL, 0, false);
    for (size_t i = 0; i < argc; i++) str_free(&owned[i]);
    free(owned);
    free(a);
    return jid;
}
