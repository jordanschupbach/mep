#ifndef MEP_JOB_H
#define MEP_JOB_H

// Async external-process runner (NVIM_PARITY_PLAN.md Part I Phase 1):
// spawns argv on a background thread (POSIX fork+exec), streams stdout/
// stderr line-by-line into thread-safe queues, and reports completion --
// but never invokes any caller-supplied callback off the main thread.
// job_manager_poll_all() (called once per frame) is the only place
// callbacks run, so editor state (Buffer, Pane, ...) can be touched from
// them without extra synchronization, matching how the rest of this
// single-threaded renderer/editor is written.
//
// Windows uses ConPTY for terminals and separate stdio pipes for other jobs.
// Process jobs are unsupported in the wasm/browser sandbox.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief One line of a job's output. */
typedef struct JobOutLine {
    bool is_stderr;
    Str text;
} JobOutLine;

typedef struct JobOutLines {
    JobOutLine *items;
    size_t len, cap;
} JobOutLines;

void job_out_lines_free(JobOutLines *lines);

typedef struct MepJob MepJob;

typedef struct JobSpawnOptions {
    // Skip line-splitting for stdout entirely and queue raw chunks exactly
    // as read() delivered them instead (job_drain_raw, not
    // job_drain_lines) -- needed by anything using a byte-count-framed
    // protocol rather than a line-oriented one (Part V Phase 20's LSP
    // client: a Content-Length-prefixed JSON body has no trailing newline,
    // so back-to-back messages with no gap between them would otherwise
    // get silently concatenated by line-splitting into one corrupt "line"
    // -- a real bug caught during that phase's verification).
    bool raw_stdout;
    // Spawn the child attached to a pseudo-terminal (via forkpty())
    // instead of plain pipes (Part VI Phase 27's terminal widget) -- a
    // real PTY, not a pipe, because plain pipes make a shell/most
    // interactive programs behave differently (no color, no readline-style
    // prompt editing, fully-buffered instead of line-buffered output) since
    // they detect stdout isn't a tty. Implies raw_stdout (a terminal's
    // output is arbitrary bytes, including mid-stream ANSI escapes, not
    // line-oriented at all) and merges stdout+stderr onto the one PTY
    // stream a real terminal would also merge them onto.
    bool use_pty;
    // (Linux) The child is sent SIGTERM when mep itself dies, however it
    // dies -- for a child nothing else would end (a GUI program holds no
    // pty to hang up).
    bool die_with_parent;
    // `n_env` name/value pairs (env[2i] = name, env[2i+1] = value) set in
    // the child via setenv() (not execve() with a built envp -- keeps the
    // execvp() call and its "inherit the parent's environ" default intact
    // for everything not explicitly listed here) after fork/forkpty but
    // before exec, so they land only in the child, never mep's own process.
    const StrView *env;
    size_t n_env;
} JobSpawnOptions;

/**
 * @brief Spawns `argv[0..argc)` as a child process (fork/forkpty on POSIX, CreateProcess on Windows; fails
 * gracefully with job_spawn_failed() set on wasm) and starts a background reader thread that streams its output.
 * @param cwd Working directory for the child; unchanged if NULL or empty.
 * @param opts May be NULL for the defaults (all false, no extra environment).
 */
MepJob *job_spawn(const char *const *argv, size_t argc, const char *cwd, const JobSpawnOptions *opts);

// An in-process job: `run` runs on a background thread in place of a
// child process, handing each stdout line to job_task_emit (and stderr
// lines to job_task_emit_err) and returning the exit code a process would
// have. It should poll job_task_cancelled and return early once it turns
// true (kill/request_stop/free). Everything downstream -- draining,
// job_finished, on_exit, the manager's ids -- behaves exactly as for a
// process, so a Lua caller cannot tell the difference (the builtin
// ripgrep, project_search.h, and the in-house git, git/git_job.h).
typedef struct JobTask {
    int (*run)(void *ctx, MepJob *job);
    // Optional: told when the job asks the task to stop (any thread, maybe
    // more than once). Never called after the job is freed.
    void (*cancel)(void *ctx);
    // Optional: releases `ctx`, once the task can no longer run or be told
    // anything (when the job is freed).
    void (*free)(void *ctx);
    void *ctx;
} JobTask;

/** @brief Runs `task` on a background thread (a 64MB stack on POSIX, for regex-heavy tasks) as an in-process job. */
MepJob *job_spawn_task(JobTask task);
/** @brief From inside a task: queues one stdout line, blocking while the queue is over its cap. */
void job_task_emit(MepJob *job, StrView line);
/** @brief From inside a task: queues one stderr line. */
void job_task_emit_err(MepJob *job, StrView line);
/** @brief From inside a task: whether the job wants it to stop. */
bool job_task_cancelled(const MepJob *job);

/** @brief Kills the child if still running, joins the reader thread (blocking until it exits) and releases the job. */
void job_free(MepJob *job);

/** @brief True once the reader thread has observed the child's exit status (or the job failed to spawn). */
bool job_finished(const MepJob *job);
/** @brief The child's exit code once finished; -1 if not yet finished/killed/spawn failed. */
int job_exit_code(const MepJob *job);
/** @brief Whether job_kill or job_kill_hard was called on this job. */
bool job_killed(const MepJob *job);
/** @brief Whether spawning failed (e.g. empty argv, pipe/fork failure, or an unsupported platform). */
bool job_spawn_failed(const MepJob *job);
/** @brief The child's process id; -1 when it never started. */
int job_pid(const MepJob *job);

/** @brief Sends SIGTERM to the child's whole process group (and SIGHUP first for a PTY job). */
void job_kill(MepJob *job);
/**
 * @brief Escalates to SIGKILL, which (unlike SIGTERM) can't be caught,
 * ignored, or blocked -- used once a prior job_kill has had a grace
 * period to let the child exit on its own and it still hasn't (e.g. a
 * REPL/TUI that traps SIGTERM, or simply a slow shutdown). See
 * job_manager_shutdown_all.
 */
void job_kill_hard(MepJob *job);
/**
 * @brief Tells the reader thread to stop reading and return promptly,
 * rather than waiting for EOF on both fds.
 *
 * The reader's normal exit condition -- stdout and stderr both at EOF --
 * is not something a caller tearing the job down can count on reaching.
 * Two cases hang it forever, and both ended with mep's window still on
 * screen but frozen after :qa (the main loop had exited; the job's join
 * never returned):
 *   - raw-mode backpressure: once the raw cap is queued and nothing is
 *     draining it any more (the main loop is gone), the loop stops polling
 *     stdout by design and so can never observe its EOF -- it just spins
 *     on the poll timeout for good.
 *   - a PTY whose slave is still open in some process that escaped the
 *     killed process group (anything that called setsid), so the master
 *     never reports EOF however dead the direct child is.
 * Called by job_free (nobody can consume the output of a job being
 * destroyed anyway) and up front by job_manager_shutdown_all, so every
 * job's reader unwinds concurrently with the kill grace period instead of
 * one 200ms poll timeout per job in series.
 */
void job_request_stop(MepJob *job);
/**
 * @brief Updates the PTY's window size (TIOCSWINSZ) so full-screen terminal
 * programs (a shell running $EDITOR, a pager, ...) wrap/paginate to match
 * the hosting pane. No-op if this isn't a PTY job.
 */
void job_resize_pty(MepJob *job, int cols, int rows);
/**
 * @brief Whether something other than the child itself holds this PTY's foreground.
 *
 * A job-control shell hands the terminal to each job it starts and takes
 * it back when the job ends, so for a `:terminal` shell this says whether
 * a command is running or the shell is back at its prompt.
 * @return 1 when another process group is in the foreground, 0 when the
 * child's own is, -1 when that cannot be told (not a PTY job, the PTY is
 * gone, or a platform with no foreground process group to ask about).
 */
int job_pty_foreground_busy(const MepJob *job);
/**
 * @brief Writes to the child's stdin (e.g. `git apply --cached -`, a REPL, a language server).
 * A pipe stdin never blocks the caller: what the pipe cannot take now is queued, in order, and
 * written by job_flush_stdin (job_manager_poll_all, every frame) as the child reads. A PTY is
 * written with a blocking loop.
 * @return False once the pipe is closed/gone (or process jobs are unsupported).
 */
bool job_write_stdin(MepJob *job, StrView data);
/** @brief Writes as much queued stdin as the pipe takes now, without blocking. */
void job_flush_stdin(MepJob *job);
/** @brief Bytes job_write_stdin has queued that the child has not taken yet. */
size_t job_stdin_pending(MepJob *job);
/**
 * @brief Sends SIGINT to the child's process group (a REPL/kernel's
 * "interrupt the current computation" signal -- unlike job_kill's SIGTERM
 * the child is expected to keep running afterwards). No-op if the job has
 * finished or this isn't a POSIX build (Windows: ^C into a PTY).
 */
void job_interrupt(MepJob *job);
/**
 * @brief Closes the write end of the child's stdin, signalling EOF to it.
 * No-op for a PTY job, since stdin and stdout share one fd there.
 */
void job_close_stdin(MepJob *job);
/** @brief Appends everything queued since the last call to `out`, in arrival order. Main thread only. */
void job_drain_lines(MepJob *job, JobOutLines *out);
/**
 * @brief Raw-mode equivalent: appends unsplit stdout chunks to `out`, oldest
 * first. stderr is unaffected -- still line-split, still read via
 * job_drain_lines -- no consumer of raw stdout has needed raw stderr too.
 *
 * Takes two ceilings, because a consumer that does real work per byte
 * cannot afford "however much the child wrote since the last frame" in one
 * go (see JobCallbacks.max_raw_bytes_per_poll). Draining stops once either
 * is reached, at a chunk boundary -- whole chunks are never split, so one
 * chunk's worth of overshoot is possible -- and what is left stays queued
 * for the next call, under the same raw backpressure cap as before.
 * @param max_bytes Stop once this many bytes have been taken; SIZE_MAX for no limit.
 * @param max_newlines Stop once the taken chunks hold this many newlines; SIZE_MAX for no limit.
 */
void job_drain_raw(MepJob *job, size_t max_bytes, size_t max_newlines, StrList *out);
bool job_has_pending_raw(MepJob *job);

// --- The manager -------------------------------------------------------------------

// Handlers job_manager_poll_all runs for one job. NULL ones are not called.
typedef struct JobCallbacks {
    void (*on_stdout)(void *ctx, StrView line);
    void (*on_stderr)(void *ctx, StrView line);
    void (*on_exit)(void *ctx, int code);  // exit code, or -1 if killed/failed to spawn
    // Set this (instead of on_stdout) for a byte-count-framed protocol;
    // see JobSpawnOptions.raw_stdout. Setting it switches the job into raw
    // mode at spawn time.
    void (*on_stdout_raw)(void *ctx, StrView chunk);
    // Optional gate checked before draining raw stdout each frame, only
    // when on_stdout_raw is set. When present and it returns false, this
    // job's buffered raw output is left queued in the job itself (subject
    // to the raw backpressure cap) instead of being drained and fed to
    // on_stdout_raw this frame. Lets a consumer whose on_stdout_raw does
    // real per-byte work (a terminal's VTerm::Feed parsing ANSI escapes)
    // skip that work entirely while there's nowhere on screen to show the
    // result -- e.g. an AI terminal's PTY left running in a workspace/tab
    // that isn't the one currently active would otherwise still have
    // every frame of its spinner animation parsed on the main thread,
    // ahead of input handling, even though none of it is visible (see
    // Editor::IsBufferOnScreen and its use in TerminalSpawn).
    bool (*should_poll_raw)(void *ctx);
    // Per-frame ceilings on how much queued raw stdout poll_all hands to
    // on_stdout_raw, for a consumer whose work per byte is heavy enough
    // that "everything the child wrote since the last frame" is too much
    // for one frame. 0 means no limit.
    //
    // A terminal sets both, because VTerm::Feed costs about 30ns per byte
    // but about a microsecond per *newline* -- each one scrolls the grid
    // and pushes a line into scrollback -- so cost follows line count, not
    // volume, and a program spraying short lines (`yes`, a build log, an
    // animated spinner) could hand a single frame megabytes of them:
    // measured at 4.6 seconds inside one Feed() call, during which mep
    // answered nothing. With a ceiling, the rest simply stays queued for
    // the following frames and the child feels the same PTY backpressure a
    // real terminal emulator applies to a producer faster than its
    // consumer.
    //
    // Every other raw consumer wants no limit: the YouTube decoder's video
    // frames are megabytes each and are useless split across frames, and
    // an LSP reply should be parsed the moment it lands.
    size_t max_raw_bytes_per_poll;
    size_t max_raw_newlines_per_poll;
    void *ctx;
    // Optional: releases `ctx` once the job's entry is gone (after on_exit).
    void (*ctx_free)(void *ctx);
} JobCallbacks;

/**
 * @brief Spawns and registers a job; returns its id. Never 0: a job that fails to spawn still gets an
 * id, and its on_exit(-1) runs on the very next poll, not synchronously -- keeps the "callbacks only run
 * from poll_all" invariant simple for callers. `use_pty` implies raw mode whichever callback is set.
 */
int job_manager_spawn(const char *const *argv, size_t argc, const char *cwd, const JobCallbacks *callbacks,
                      bool use_pty, const StrView *env, size_t n_env, bool die_with_parent);
/**
 * @brief Registers an in-process job (see JobTask); same id space, callbacks and kill/is_running
 * semantics as a spawned process. Raw stdout is not supported (on_stdout_raw is ignored).
 * @param debug_name Label for MEP_PDF_PROF diagnostics.
 */
int job_manager_spawn_task(JobTask task, const JobCallbacks *callbacks, const char *debug_name);
/** @brief False if the job doesn't exist or its stdin pipe is closed/gone. */
bool job_manager_write_stdin(int id, StrView data);
/** @brief Bytes queued for the job's stdin and not yet taken by it (0 if none or no such job). */
size_t job_manager_stdin_pending(int id);
void job_manager_close_stdin(int id);
void job_manager_kill(int id);
void job_manager_kill_hard(int id);
void job_manager_interrupt(int id);
/** @brief True if the job exists and hasn't finished. */
bool job_manager_is_running(int id);
/** @brief Whether a registered job failed to launch its child (true for an unknown id). */
bool job_manager_spawn_failed(int id);
/** @brief The job's process id (the leader of its process group); -1 for an unknown or never-started job. */
int job_manager_pid(int id);
void job_manager_resize_pty(int id, int cols, int rows);
/** @brief job_pty_foreground_busy() for that job, or -1 when there is no such job. */
int job_manager_pty_foreground_busy(int id);
/**
 * @brief Call once per frame: drains every live job's buffered lines/exit
 * status and invokes its stored callbacks, then reaps finished jobs whose
 * callbacks have all fired.
 */
void job_manager_poll_all(void);
/**
 * @brief Terminates every still-running job: SIGTERM to each, up to
 * `grace_ms` for them to exit on their own, then SIGKILL to whatever's
 * left. Called once from main() right after the render loop exits, so a
 * non-cooperative child (one that ignores SIGTERM) can't leave a job's
 * reader-thread join blocking mep's own process exit indefinitely.
 */
void job_manager_shutdown_all(int grace_ms);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <atomic>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

struct JobLine {
    bool is_stderr = false;
    std::string text;
};

namespace job_shim {
// A std::function task as a JobTask: the closure owns its own
// std::atomic<bool> for the task to poll, which the C side's cancel hook
// sets.
struct TaskBox {
    using EmitLine = std::function<void(const std::string &)>;
    std::function<int(const EmitLine &, const EmitLine &, const std::atomic<bool> &)> fn;
    std::atomic<bool> cancelled{false};
};
inline int TaskRun(void *ctx, MepJob *job) {
    auto *box = static_cast<TaskBox *>(ctx);
    if (!box->fn) return -1;
    const TaskBox::EmitLine out = [job](const std::string &l) { job_task_emit(job, mepc::sv(l)); };
    const TaskBox::EmitLine err = [job](const std::string &l) { job_task_emit_err(job, mepc::sv(l)); };
    return box->fn(out, err, box->cancelled);
}
inline void TaskCancel(void *ctx) { static_cast<TaskBox *>(ctx)->cancelled = true; }
inline void TaskFree(void *ctx) { delete static_cast<TaskBox *>(ctx); }
inline JobTask MakeTask(TaskBox *box) { return JobTask{&TaskRun, &TaskCancel, &TaskFree, box}; }
inline std::vector<StrView> EnvViews(const std::vector<std::pair<std::string, std::string>> &env) {
    std::vector<StrView> v;
    for (const auto &kv : env) {
        v.push_back(mepc::sv(kv.first));
        v.push_back(mepc::sv(kv.second));
    }
    return v;
}
inline std::vector<const char *> Argv(const std::vector<std::string> &argv) {
    std::vector<const char *> v;
    for (const std::string &s : argv) v.push_back(s.c_str());
    return v;
}
}  // namespace job_shim

class Job {
public:
    using EmitLine = std::function<void(const std::string &)>;
    using Task = std::function<int(const EmitLine &emit, const std::atomic<bool> &cancelled)>;
    using TaskEx = std::function<int(const EmitLine &out, const EmitLine &err, const std::atomic<bool> &cancelled)>;

    Job(const std::vector<std::string> &argv, const std::string &cwd, bool raw_stdout = false, bool use_pty = false,
        std::vector<std::pair<std::string, std::string>> extra_env = {}, bool die_with_parent = false) {
        const std::vector<const char *> a = job_shim::Argv(argv);
        const std::vector<StrView> env = job_shim::EnvViews(extra_env);
        const JobSpawnOptions o{raw_stdout, use_pty, die_with_parent, env.data(), extra_env.size()};
        j_ = job_spawn(a.data(), a.size(), cwd.c_str(), &o);
    }
    explicit Job(Task task) {
        auto *box = new job_shim::TaskBox;
        if (task)
            box->fn = [t = std::move(task)](const EmitLine &out, const EmitLine &, const std::atomic<bool> &c) {
                return t(out, c);
            };
        j_ = job_spawn_task(job_shim::MakeTask(box));
    }
    explicit Job(TaskEx task) {
        auto *box = new job_shim::TaskBox;
        box->fn = std::move(task);
        j_ = job_spawn_task(job_shim::MakeTask(box));
    }
    ~Job() { job_free(j_); }
    Job(const Job &) = delete;
    Job &operator=(const Job &) = delete;
    Job(Job &&) = delete;
    Job &operator=(Job &&) = delete;

    bool Finished() const { return job_finished(j_); }
    int ExitCode() const { return job_exit_code(j_); }
    bool Killed() const { return job_killed(j_); }
    bool SpawnFailed() const { return job_spawn_failed(j_); }
    int Pid() const { return job_pid(j_); }
    void Kill() { job_kill(j_); }
    void KillHard() { job_kill_hard(j_); }
    void RequestStop() { job_request_stop(j_); }
    void ResizePty(int cols, int rows) { job_resize_pty(j_, cols, rows); }
    int PtyForegroundBusy() const { return job_pty_foreground_busy(j_); }
    bool WriteStdin(const std::string &data) { return job_write_stdin(j_, mepc::sv(data)); }
    void FlushStdin() { job_flush_stdin(j_); }
    size_t StdinPending() { return job_stdin_pending(j_); }
    void Interrupt() { job_interrupt(j_); }
    void CloseStdin() { job_close_stdin(j_); }
    std::vector<JobLine> DrainLines() {
        JobOutLines lines = {nullptr, 0, 0};
        job_drain_lines(j_, &lines);
        std::vector<JobLine> out;
        out.reserve(lines.len);
        for (size_t i = 0; i < lines.len; i++) out.push_back({lines.items[i].is_stderr, mepc::to_std(lines.items[i].text)});
        job_out_lines_free(&lines);
        return out;
    }
    std::vector<std::string> DrainRaw(size_t max_bytes = std::numeric_limits<size_t>::max(),
                                      size_t max_newlines = std::numeric_limits<size_t>::max()) {
        StrList chunks = STRLIST_INIT;
        job_drain_raw(j_, max_bytes, max_newlines, &chunks);
        std::vector<std::string> out = mepc::to_std(chunks);
        strlist_free(&chunks);
        return out;
    }
    bool HasPendingRaw() { return job_has_pending_raw(j_); }

private:
    MepJob *j_;
};

class JobManager {
public:
    static JobManager &Instance() {
        static JobManager instance;
        return instance;
    }
    struct Callbacks {
        std::function<void(const std::string &)> on_stdout;
        std::function<void(const std::string &)> on_stderr;
        std::function<void(int)> on_exit;
        std::function<void(const std::string &)> on_stdout_raw;
        std::function<bool()> should_poll_raw;
        size_t max_raw_bytes_per_poll = 0;
        size_t max_raw_newlines_per_poll = 0;
    };
    int Spawn(const std::vector<std::string> &argv, const std::string &cwd, Callbacks callbacks, bool use_pty = false,
              std::vector<std::pair<std::string, std::string>> extra_env = {}, bool die_with_parent = false) {
        const std::vector<const char *> a = Argv(argv);
        const std::vector<StrView> env = job_shim::EnvViews(extra_env);
        const JobCallbacks cb = C(std::move(callbacks));
        return job_manager_spawn(a.data(), a.size(), cwd.c_str(), &cb, use_pty, env.data(), extra_env.size(),
                                 die_with_parent);
    }
    int SpawnTask(Job::Task task, Callbacks callbacks, const std::string &debug_name) {
        auto *box = new job_shim::TaskBox;
        if (task)
            box->fn = [t = std::move(task)](const Job::EmitLine &out, const Job::EmitLine &,
                                            const std::atomic<bool> &c) { return t(out, c); };
        callbacks.on_stdout_raw = nullptr;  // a task only ever emits lines
        const JobCallbacks cb = C(std::move(callbacks));
        return job_manager_spawn_task(job_shim::MakeTask(box), &cb, debug_name.c_str());
    }
    int SpawnTaskEx(Job::TaskEx task, Callbacks callbacks, const std::string &debug_name) {
        auto *box = new job_shim::TaskBox;
        box->fn = std::move(task);
        callbacks.on_stdout_raw = nullptr;
        const JobCallbacks cb = C(std::move(callbacks));
        return job_manager_spawn_task(job_shim::MakeTask(box), &cb, debug_name.c_str());
    }
    bool WriteStdin(int id, const std::string &data) { return job_manager_write_stdin(id, mepc::sv(data)); }
    size_t StdinPending(int id) { return job_manager_stdin_pending(id); }
    void CloseStdin(int id) { job_manager_close_stdin(id); }
    void Kill(int id) { job_manager_kill(id); }
    void KillHard(int id) { job_manager_kill_hard(id); }
    void Interrupt(int id) { job_manager_interrupt(id); }
    bool IsRunning(int id) const { return job_manager_is_running(id); }
    bool SpawnFailed(int id) const { return job_manager_spawn_failed(id); }
    int Pid(int id) const { return job_manager_pid(id); }
    void ResizePty(int id, int cols, int rows) { job_manager_resize_pty(id, cols, rows); }
    int PtyForegroundBusy(int id) const { return job_manager_pty_foreground_busy(id); }
    void PollAll() { job_manager_poll_all(); }
    void ShutdownAll(int grace_ms = 500) { job_manager_shutdown_all(grace_ms); }

private:
    static std::vector<const char *> Argv(const std::vector<std::string> &argv) { return job_shim::Argv(argv); }
    // The std::function callbacks, kept alive (and the job's C callbacks
    // pointed at them) until the C manager drops the entry.
    static JobCallbacks C(Callbacks callbacks) {
        auto *box = new Callbacks(std::move(callbacks));
        JobCallbacks c{};
        if (box->on_stdout)
            c.on_stdout = [](void *x, StrView l) { static_cast<Callbacks *>(x)->on_stdout(mepc::to_std(l)); };
        if (box->on_stderr)
            c.on_stderr = [](void *x, StrView l) { static_cast<Callbacks *>(x)->on_stderr(mepc::to_std(l)); };
        if (box->on_exit) c.on_exit = [](void *x, int code) { static_cast<Callbacks *>(x)->on_exit(code); };
        if (box->on_stdout_raw)
            c.on_stdout_raw = [](void *x, StrView l) { static_cast<Callbacks *>(x)->on_stdout_raw(mepc::to_std(l)); };
        if (box->should_poll_raw) c.should_poll_raw = [](void *x) { return static_cast<Callbacks *>(x)->should_poll_raw(); };
        c.max_raw_bytes_per_poll = box->max_raw_bytes_per_poll;
        c.max_raw_newlines_per_poll = box->max_raw_newlines_per_poll;
        c.ctx = box;
        c.ctx_free = [](void *x) { delete static_cast<Callbacks *>(x); };
        return c;
    }
};
#endif

#endif  // MEP_JOB_H
