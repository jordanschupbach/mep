#ifndef MEP_TERM_RUN_TIMER_H
#define MEP_TERM_RUN_TIMER_H

// The elapsed-time readout for a command mep typed into a terminal (the Run
// button, a runner target, a `CMD:` line): live while the program runs, the
// total once it has finished.
//
// The command goes to an interactive shell as keystrokes, so there is no
// child process of mep's own to wait on. What says "still running" is the
// PTY's foreground process group: a job-control shell hands the terminal to
// each job it starts and takes it back when the job ends, so the shell
// itself being in the foreground means it is back at its prompt. The owner
// samples that once a frame (Job::PtyForegroundBusy) and feeds it to
// run_timer_update(); this is only the state machine, with no clock and no
// process handle of its own, so it is testable on its own.

#include <stdbool.h>

#include "base/str.h"

typedef enum RunTimerState {
    RUN_TIMER_IDLE,     // nothing to show
    RUN_TIMER_WAITING,  // command sent; the shell has not been seen starting it yet
    RUN_TIMER_RUNNING,  // a foreground job has been seen
    RUN_TIMER_DONE,     // finished; `duration` holds the total
} RunTimerState;

// How long a sent command may go without a foreground job being seen
// before it is taken to have come and gone between two samples (a shell
// builtin, a syntax error, a program quicker than a frame).
#define RUN_TIMER_START_GRACE 2.0
// How long the shell must hold the foreground before the run counts as
// over. `cc x.c -o t && t` is two jobs, and the shell is the foreground
// group for an instant between them; without this that instant, when a
// frame happens to land on it, would end the timer after the compile.
#define RUN_TIMER_SETTLE 0.15

typedef struct RunTimer {
    RunTimerState state;
    double started;     // when the command was sent
    double idle_since;  // Running: when the shell was first seen back in the foreground, -1 while a job holds it
    double duration;    // Done: the total, or -1 when the run was never observed (see RUN_TIMER_START_GRACE)
    Str label;          // the command, for the finish message
} RunTimer;

/** @brief An idle timer. */
void run_timer_init(RunTimer *t);
/** @brief Releases the label; the timer is idle afterwards. */
void run_timer_free(RunTimer *t);
/**
 * @brief Starts timing a command that was just sent to the terminal, replacing any earlier run.
 * `now` is in seconds on any monotonic clock; `what` is kept as `label`.
 */
void run_timer_start(RunTimer *t, double now, StrView what);
/** @brief Drops whatever is showing. */
void run_timer_clear(RunTimer *t);
/** @brief Whether a run is being timed (and so needs sampling): true while Waiting or Running. */
bool run_timer_active(const RunTimer *t);
/**
 * @brief Advances the state machine with one sample of the terminal's foreground, at `now` on the
 * same clock run_timer_start was given. `busy` is 1 when a job other than the shell holds the
 * terminal's foreground, 0 when the shell does, -1 when that cannot be told (the terminal is gone,
 * or the platform has no way to ask). True when this sample finished the run (the state just
 * became Done).
 */
bool run_timer_update(RunTimer *t, double now, int busy);
/** @brief Seconds elapsed; while the shell is provisionally back in the foreground, frozen at that moment. */
double run_timer_elapsed(const RunTimer *t, double now);
/**
 * @brief Appends a run time: `3.2s`, `1m 05s`, `1h 02m 05s` (negative is treated as 0). `precise` is for
 * a final total, which gets one more digit below an hour (`3.24s`, `1m 05.3s`).
 */
void run_timer_format_duration(Str *out, double seconds, bool precise);

#endif  // MEP_TERM_RUN_TIMER_H
