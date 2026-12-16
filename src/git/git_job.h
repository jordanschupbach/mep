#ifndef MEP_GIT_GIT_JOB_H
#define MEP_GIT_GIT_JOB_H

// Runs the in-house git as a job-manager in-process task, so a git command
// started from the UI thread -- mep.job_start({'git', ...}), mep.git.run,
// the editor's workspace/gutter code -- behaves exactly like the CLI job it
// replaces: lines arrive through on_stdout/on_stderr and the exit code
// through on_exit, all from job_manager_poll_all, while the work happens on
// a worker thread.
//
// MEP_GIT_BACKEND=cli in the environment (or git_set_use_cli(true), the Lua
// `mep.git.use_cli`) routes everything to the git CLI again: the fallback
// DEPENDENCY_REMOVAL_PLAN.md keeps until the in-house path has shipped for
// a while.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "git/git.h"
#include "job.h"

bool git_in_house_enabled(void);
void git_set_use_cli(bool cli);

// Starts `argv` (argv[0] == "git") in `cwd`: in-house when the command is in
// the supported subset, otherwise the git CLI. Returns the job id (0 if even
// the CLI could not be spawned). The manager takes `callbacks` (and its ctx).
int git_spawn(const StrView *argv, size_t argc, const char *cwd, const JobCallbacks *callbacks);

// Only the in-house path: returns 0 without spawning anything (and without
// taking `callbacks`) when `argv` isn't supported in-house.
int git_spawn_in_house(const StrView *argv, size_t argc, const char *cwd, const JobCallbacks *callbacks);

// Work for git_spawn_task: runs on a worker thread, appending text to
// `out`/`err` (split into lines for the callbacks afterwards); its return
// value is the exit code. `cancel` polls the job's stop request; `cancel`
// (the hook) is also told when one arrives, and `free` releases ctx once
// the job is gone. Both hooks are optional.
typedef struct GitTask {
    int (*run)(void *ctx, Str *out, Str *err, const GitCancel *cancel);
    void (*cancel)(void *ctx);
    void (*free)(void *ctx);
    void *ctx;
} GitTask;
int git_spawn_task(GitTask task, const JobCallbacks *callbacks, const char *debug_name);

#endif
