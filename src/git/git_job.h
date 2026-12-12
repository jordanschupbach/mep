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

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <atomic>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

namespace mep::git {

inline bool InHouseEnabled() { return git_in_house_enabled(); }
inline void SetUseCli(bool cli) { git_set_use_cli(cli); }

namespace git_job_shim {
// JobManager::Callbacks as JobCallbacks (what JobManager's private C() does).
inline JobCallbacks ToC(JobManager::Callbacks callbacks) {
    callbacks.on_stdout_raw = nullptr;  // a task only ever emits lines
    auto *box = new JobManager::Callbacks(std::move(callbacks));
    JobCallbacks c{};
    if (box->on_stdout)
        c.on_stdout = [](void *x, StrView l) { static_cast<JobManager::Callbacks *>(x)->on_stdout(mepc::to_std(l)); };
    if (box->on_stderr)
        c.on_stderr = [](void *x, StrView l) { static_cast<JobManager::Callbacks *>(x)->on_stderr(mepc::to_std(l)); };
    if (box->on_exit) c.on_exit = [](void *x, int code) { static_cast<JobManager::Callbacks *>(x)->on_exit(code); };
    if (box->should_poll_raw)
        c.should_poll_raw = [](void *x) { return static_cast<JobManager::Callbacks *>(x)->should_poll_raw(); };
    c.max_raw_bytes_per_poll = box->max_raw_bytes_per_poll;
    c.max_raw_newlines_per_poll = box->max_raw_newlines_per_poll;
    c.ctx = box;
    c.ctx_free = [](void *x) { delete static_cast<JobManager::Callbacks *>(x); };
    return c;
}
}  // namespace git_job_shim

inline int SpawnGit(const std::vector<std::string> &argv, const std::string &cwd, JobManager::Callbacks callbacks) {
    const JobCallbacks cb = git_job_shim::ToC(std::move(callbacks));
    const std::vector<StrView> v = mepc::views(argv);
    return git_spawn(v.data(), v.size(), cwd.c_str(), &cb);
}

inline int SpawnInHouse(const std::vector<std::string> &argv, const std::string &cwd, JobManager::Callbacks callbacks) {
    const JobCallbacks cb = git_job_shim::ToC(std::move(callbacks));
    const std::vector<StrView> v = mepc::views(argv);
    const int id = git_spawn_in_house(v.data(), v.size(), cwd.c_str(), &cb);
    if (id == 0) cb.ctx_free(cb.ctx);  // not taken
    return id;
}

// Runs `fn` on a worker thread; its stdout/stderr text is split into lines
// for the callbacks, its return value is the exit code.
inline int SpawnGitTask(std::function<int(std::string &out, std::string &err, const std::atomic<bool> &cancelled)> fn,
                        JobManager::Callbacks callbacks, const std::string &debug_name) {
    struct Box {
        std::function<int(std::string &, std::string &, const std::atomic<bool> &)> fn;
        std::atomic<bool> cancelled{false};
    };
    auto *box = new Box;
    box->fn = std::move(fn);
    GitTask task{};
    task.run = [](void *ctx, Str *out, Str *err, const GitCancel *) {
        Box *b = static_cast<Box *>(ctx);
        std::string o, e;
        const int code = b->fn ? b->fn(o, e, b->cancelled) : 0;
        str_append(out, mepc::sv(o));
        str_append(err, mepc::sv(e));
        return code;
    };
    task.cancel = [](void *ctx) { static_cast<Box *>(ctx)->cancelled = true; };
    task.free = [](void *ctx) { delete static_cast<Box *>(ctx); };
    task.ctx = box;
    const JobCallbacks cb = git_job_shim::ToC(std::move(callbacks));
    return git_spawn_task(task, &cb, debug_name.c_str());
}

}  // namespace mep::git
#endif

#endif
