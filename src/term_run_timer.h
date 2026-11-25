#ifndef MEP_TERM_RUN_TIMER_H
#define MEP_TERM_RUN_TIMER_H

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>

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
// Update(); this class is only the state machine, with no clock and no
// process handle of its own, so it is testable on its own.
struct TermRunTimer {
    enum class State : uint8_t {
        Idle,     // nothing to show
        Waiting,  // command sent; the shell has not been seen starting it yet
        Running,  // a foreground job has been seen
        Done,     // finished; `duration` holds the total
    };

    // How long a sent command may go without a foreground job being seen
    // before it is taken to have come and gone between two samples (a shell
    // builtin, a syntax error, a program quicker than a frame).
    static constexpr double kStartGrace = 2.0;
    // How long the shell must hold the foreground before the run counts as
    // over. `cc x.c -o t && t` is two jobs, and the shell is the foreground
    // group for an instant between them; without this that instant, when a
    // frame happens to land on it, would end the timer after the compile.
    static constexpr double kSettle = 0.15;

    State state = State::Idle;
    double started = 0;     // when the command was sent
    double idle_since = -1; // Running: when the shell was first seen back in the foreground, -1 while a job holds it
    double duration = -1;   // Done: the total, or -1 when the run was never observed (see kStartGrace)
    std::string label;      // the command, for the finish message

    /**
     * @brief Starts timing a command that was just sent to the terminal, replacing any earlier run.
     * @param now The current time, in seconds on any monotonic clock.
     * @param what The command, kept as `label`.
     */
    void Start(double now, std::string what) {
        state = State::Waiting;
        started = now;
        idle_since = -1;
        duration = -1;
        label = std::move(what);
    }

    /**
     * @brief Drops whatever is showing.
     */
    void Clear() { *this = TermRunTimer{}; }

    /**
     * @brief Whether a run is being timed (and so needs sampling).
     * @return True while Waiting or Running.
     */
    bool Active() const { return state == State::Waiting || state == State::Running; }

    /**
     * @brief Advances the state machine with one sample of the terminal's foreground.
     * @param now The current time, on the same clock Start() was given.
     * @param busy 1 when a job other than the shell holds the terminal's foreground, 0 when the shell does, -1 when
     * that cannot be told (the terminal is gone, or the platform has no way to ask).
     * @return True when this sample finished the run (the state just became Done).
     */
    bool Update(double now, int busy) {
        if (state == State::Waiting) {
            if (busy < 0) {
                Clear();
            } else if (busy > 0) {
                state = State::Running;
                idle_since = -1;
            } else if (now - started >= kStartGrace) {
                state = State::Done;
                duration = -1;
                return true;
            }
            return false;
        }
        if (state != State::Running) return false;
        if (busy > 0) {
            idle_since = -1;
            return false;
        }
        if (busy < 0) {
            // The terminal went away under the run: it ended no later than now.
            duration = (idle_since >= 0 ? idle_since : now) - started;
            state = State::Done;
            return true;
        }
        if (idle_since < 0) idle_since = now;
        if (now - idle_since < kSettle) return false;
        // Timed to when the shell was first seen back, not to when that was confirmed.
        duration = idle_since - started;
        state = State::Done;
        return true;
    }

    /**
     * @brief Time since the command was sent, for the live readout.
     * @param now The current time, on the same clock Start() was given.
     * @return Seconds elapsed; while the shell is provisionally back in the foreground, frozen at that moment.
     */
    double Elapsed(double now) const { return (idle_since >= 0 ? idle_since : now) - started; }
};

/**
 * @brief Formats a run time: `3.2s`, `1m 05s`, `1h 02m 05s`.
 * @param seconds The time to format (negative is treated as 0).
 * @param precise True for a final total, which gets one more digit below an hour (`3.24s`, `1m 05.3s`).
 * @return The formatted text.
 */
inline std::string FormatRunDuration(double seconds, bool precise) {
    if (seconds < 0) seconds = 0;
    char buf[48];
    if (seconds < 60.0) {
        // Truncated, never rounded: 59.97 must not read "60.0s".
        const long long hundredths = static_cast<long long>(seconds * 100.0);
        if (precise) {
            std::snprintf(buf, sizeof(buf), "%lld.%02llds", hundredths / 100, hundredths % 100);
        } else {
            std::snprintf(buf, sizeof(buf), "%lld.%llds", hundredths / 100, (hundredths % 100) / 10);
        }
        return buf;
    }
    if (seconds < 3600.0) {
        const long long tenths = static_cast<long long>(seconds * 10.0);
        const long long mins = tenths / 600, rem = tenths % 600;
        if (precise) {
            std::snprintf(buf, sizeof(buf), "%lldm %02lld.%llds", mins, rem / 10, rem % 10);
        } else {
            std::snprintf(buf, sizeof(buf), "%lldm %02llds", mins, rem / 10);
        }
        return buf;
    }
    const long long total = static_cast<long long>(seconds);
    std::snprintf(buf, sizeof(buf), "%lldh %02lldm %02llds", total / 3600, (total / 60) % 60, total % 60);
    return buf;
}

#endif  // MEP_TERM_RUN_TIMER_H
