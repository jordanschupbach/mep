// mep-job-test: a job's teardown is prompt, whatever the child does.
//
// Every case here is a way a child used to keep job_free (the old Job's
// destructor) blocked -- forever, in the last two -- which is what left
// mep's window on screen, frozen, after :qa until the process was killed by
// hand. They are unit-testable because none of them needs an editor or a
// window: just a job, a child, and a stopwatch around job_free. The last
// case is about the job manager instead: every line a job prints reaching
// on_stdout before its on_exit runs.
//
// Usage: mep-job-test

#define _POSIX_C_SOURCE 200809L

#include "job.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>

#include "base/thread.h"

static int g_failures = 0;

/**
 * @brief Reports a failed expectation on stderr and records it for the exit status.
 * @param what Description of the expectation that failed.
 */
static void fail(const char *what) {
    fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
}

/**
 * @brief Checks a condition, reporting it as a failure when false.
 * @param cond The condition that should hold.
 * @param what Description of what was expected.
 */
static void check(bool cond, const char *what) {
    if (!cond) fail(what);
}

/**
 * @brief The user's login shell -- the program a bare `:terminal` runs, and the one
 * whose signal handling this test is about (a job-control shell ignores SIGTERM).
 * @return $SHELL if set, else /bin/bash.
 */
static const char *login_shell(void) {
    const char *env = getenv("SHELL");
    return (env && *env) ? env : "/bin/bash";
}

/**
 * @brief Milliseconds spent freeing a job, i.e. what a caller tearing one down pays.
 * @param job The job to free; consumed.
 * @return Wall-clock milliseconds job_free took.
 */
static double destroy_ms(MepJob *job) {
    const int64_t t0 = time_monotonic_ns();
    job_free(job);
    return (double)(time_monotonic_ns() - t0) / 1e6;
}

static MepJob *spawn(const char *const *argv, size_t argc, bool raw_stdout, bool use_pty) {
    const JobSpawnOptions o = {raw_stdout, use_pty, false, NULL, 0};
    return job_spawn(argv, argc, "", &o);
}

// Generous next to the real numbers (a few milliseconds each), small
// enough that any of the hangs this file is about trips it: those were
// unbounded, and the SIGTERM-ignoring shell took the full half-second
// grace period plus a SIGKILL before this fix.
static const double kPromptMs = 1500.0;

/**
 * @brief A plain pipe job whose child exits on SIGTERM: the ordinary case, and the
 * one that already worked -- here so a regression in it is not mistaken for one of
 * the others below.
 */
static void test_pipe_job_kill(void) {
    const char *const argv[] = {"sleep", "60"};
    MepJob *job = spawn(argv, 2, false, false);
    check(!job_spawn_failed(job), "sleep should spawn");
    job_kill(job);
    const double ms = destroy_ms(job);
    printf("  pipe job, child exits on SIGTERM:        %7.1f ms\n", ms);
    check(ms < kPromptMs, "destroying a SIGTERMed pipe job should be prompt");
}

/**
 * @brief A terminal running the login shell. An interactive, job-control shell
 * ignores SIGTERM outright, so closing one used to cost job_manager_shutdown_all's
 * whole grace period and a SIGKILL; a PTY job is hung up (SIGHUP) now, which is both
 * what a real terminal emulator does and the signal the shell acts on.
 */
static void test_pty_shell_hangs_up(void) {
    const char *const argv[] = {login_shell()};
    MepJob *job = spawn(argv, 1, /*raw_stdout=*/true, /*use_pty=*/true);
    check(!job_spawn_failed(job), "the login shell should spawn on a PTY");
    thread_sleep_ms(600);  // let it finish its rc files
    const pid_t pid = (pid_t)job_pid(job);
    job_kill(job);
    const double ms = destroy_ms(job);
    printf("  PTY job, interactive shell:              %7.1f ms\n", ms);
    check(ms < kPromptMs, "hanging up a terminal's shell should end it at once, not on a later SIGKILL");
    check(kill(pid, 0) != 0, "the shell should be gone, not merely abandoned");
}

/**
 * @brief A terminal whose output nobody drains. Once the raw-output backlog hits
 * the job's cap the reader stops polling stdout by design, so it can never see EOF
 * either: before job_request_stop, this teardown never returned.
 */
static void test_backlogged_pty_job(void) {
    const char *const argv[] = {"yes"};
    MepJob *job = spawn(argv, 1, /*raw_stdout=*/true, /*use_pty=*/true);
    check(!job_spawn_failed(job), "yes should spawn on a PTY");
    // Nothing calls job_drain_raw(), so this fills the 8MB cap and stays there.
    thread_sleep_ms(1500);
    check(job_has_pending_raw(job), "the backlog should have built up with nobody draining it");
    const double ms = destroy_ms(job);
    printf("  PTY job, backlogged with nobody draining: %6.1f ms\n", ms);
    check(ms < kPromptMs, "destroying a backlogged job should not wait for an EOF that cannot come");
}

/**
 * @brief A terminal whose PTY slave is still held open by a process that left the
 * killed process group (`setsid`), so the master reports no EOF however dead the
 * direct child is -- the second way this teardown used to block forever.
 */
static void test_escaped_pty_holder(void) {
    const char *const argv[] = {login_shell(), "-c", "setsid sleep 30 & exec sleep 30"};
    MepJob *job = spawn(argv, 3, /*raw_stdout=*/true, /*use_pty=*/true);
    check(!job_spawn_failed(job), "the shell should spawn on a PTY");
    thread_sleep_ms(600);  // let setsid actually run
    job_kill(job);
    const double ms = destroy_ms(job);
    printf("  PTY job, slave held by an escaped child:  %6.1f ms\n", ms);
    check(ms < kPromptMs, "destroying a job whose PTY stays open should not wait for EOF");
}

typedef struct ExitAfterAllLines {
    int lines;
    int seen_at_exit;
} ExitAfterAllLines;

static void on_stdout_count(void *ctx, StrView line) {
    (void)line;
    ExitAfterAllLines *s = ctx;
    // Slow on the first line only: long enough for seq to print the rest and exit.
    if (s->lines++ == 0) thread_sleep_ms(300);
}

static void on_exit_record(void *ctx, int code) {
    (void)code;
    ExitAfterAllLines *s = ctx;
    s->seen_at_exit = s->lines;
}

/**
 * @brief A job that prints a lot and exits while the main loop is still busy with
 * its first lines (in mep, a Lua on_stdout per line): every line must reach
 * on_stdout before on_exit. job_manager_poll_all used to check job_finished() after
 * draining, so the lines the reader queued meanwhile were dropped with the finished
 * entry (the Tests panel's ctest listing lost its tail this way).
 */
static void test_exit_after_all_lines(void) {
    enum { kLines = 50000 };
    ExitAfterAllLines state = {0, -1};
    JobCallbacks cb = {0};
    cb.on_stdout = on_stdout_count;
    cb.on_exit = on_exit_record;
    cb.ctx = &state;
    char count[16];
    snprintf(count, sizeof count, "%d", kLines);
    const char *const argv[] = {"seq", "1", count};
    job_manager_spawn(argv, 3, "", &cb, false, NULL, 0, false);
    const int64_t deadline = time_monotonic_ns() + (int64_t)30 * 1000000000;
    while (state.seen_at_exit < 0 && time_monotonic_ns() < deadline) job_manager_poll_all();
    printf("  lines delivered before on_exit:       %6d/%d\n", state.seen_at_exit, kLines);
    check(state.seen_at_exit == kLines, "on_exit should only run once all of a job's output has been delivered");
}

int main(void) {
    printf("job_test: how long tearing a job down takes\n");
    test_pipe_job_kill();
    test_pty_shell_hangs_up();
    test_backlogged_pty_job();
    test_escaped_pty_holder();
    test_exit_after_all_lines();
    if (g_failures > 0) {
        fprintf(stderr, "job_test: %d check(s) failed\n", g_failures);
        return 1;
    }
    printf("job_test: all checks passed\n");
    return 0;
}
