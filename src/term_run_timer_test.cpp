// Windowless test for term_run_timer.h: the state machine behind the
// terminal's run timer (sent -> running -> finished, from once-a-frame
// samples of the PTY's foreground process group) and its time formatting.
// CHECK(), never assert(): the Release build strips assert() entirely.
#include "term_run_timer.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {
void Check(bool condition, const char *expression, int line) {
    if (condition) return;
    std::fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    std::abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

bool Near(double a, double b) { return std::fabs(a - b) < 1e-9; }
}  // namespace

int main() {
    using State = TermRunTimer::State;

    // --- An ordinary run: sent, seen running, shell back, settled.
    {
        TermRunTimer t;
        CHECK(!t.Active());
        t.Start(100.0, "python3 a.py");
        CHECK(t.state == State::Waiting && t.Active());
        CHECK(!t.Update(100.01, 0));  // the shell has not forked it yet
        CHECK(t.state == State::Waiting);
        CHECK(!t.Update(100.02, 1));
        CHECK(t.state == State::Running);
        CHECK(Near(t.Elapsed(101.5), 1.5));
        CHECK(!t.Update(103.0, 0));  // back at the prompt, not yet settled
        CHECK(t.state == State::Running);
        CHECK(Near(t.Elapsed(103.1), 3.0));  // the readout freezes meanwhile
        CHECK(t.Update(103.0 + TermRunTimer::kSettle, 0));
        CHECK(t.state == State::Done && !t.Active());
        CHECK(Near(t.duration, 3.0));  // to when the shell came back, not to the confirmation
        CHECK(t.label == "python3 a.py");
        CHECK(!t.Update(200.0, 1));  // a finished run ignores later samples
        CHECK(t.state == State::Done && Near(t.duration, 3.0));
    }

    // --- `compile && run`: the shell holds the foreground for an instant
    // between the two jobs, which must not end the timer.
    {
        TermRunTimer t;
        t.Start(0.0, "cc x.c -o t && t");
        CHECK(!t.Update(0.01, 1));
        CHECK(!t.Update(0.50, 0));  // between the jobs
        CHECK(!t.Update(0.51, 1));  // the binary is running
        CHECK(t.state == State::Running);
        CHECK(Near(t.Elapsed(2.0), 2.0));
        CHECK(!t.Update(5.0, 0));
        CHECK(t.Update(5.5, 0));
        CHECK(Near(t.duration, 5.0));
    }

    // --- Never seen running: over before a frame could sample it.
    {
        TermRunTimer t;
        t.Start(10.0, "true");
        CHECK(!t.Update(10.5, 0));
        CHECK(t.Update(10.0 + TermRunTimer::kStartGrace, 0));
        CHECK(t.state == State::Done);
        CHECK(t.duration < 0);
    }

    // --- The foreground cannot be read at all: nothing to show.
    {
        TermRunTimer t;
        t.Start(10.0, "x");
        CHECK(!t.Update(10.1, -1));
        CHECK(t.state == State::Idle);
    }

    // --- The terminal dies mid-run: finished as of now.
    {
        TermRunTimer t;
        t.Start(10.0, "x");
        t.Update(10.1, 1);
        CHECK(t.Update(14.0, -1));
        CHECK(t.state == State::Done && Near(t.duration, 4.0));
    }

    // --- A second Start replaces the first; Clear drops everything.
    {
        TermRunTimer t;
        t.Start(1.0, "a");
        t.Update(1.1, 1);
        t.Start(50.0, "b");
        CHECK(t.state == State::Waiting && Near(t.started, 50.0) && t.label == "b");
        t.Clear();
        CHECK(t.state == State::Idle && t.label.empty());
    }

    // --- Formatting.
    {
        CHECK(FormatRunDuration(0.0, false) == "0.0s");
        CHECK(FormatRunDuration(-1.0, false) == "0.0s");
        CHECK(FormatRunDuration(3.24, false) == "3.2s");
        CHECK(FormatRunDuration(3.25, true) == "3.25s");
        CHECK(FormatRunDuration(59.9, false) == "59.9s");
        CHECK(FormatRunDuration(59.97, false) == "59.9s");  // never a rounded-up "60.0s"
        CHECK(FormatRunDuration(59.999, true) == "59.99s");
        CHECK(FormatRunDuration(60.0, false) == "1m 00s");
        CHECK(FormatRunDuration(65.37, false) == "1m 05s");
        CHECK(FormatRunDuration(65.37, true) == "1m 05.3s");
        CHECK(FormatRunDuration(3599.99, true) == "59m 59.9s");
        CHECK(FormatRunDuration(3725.0, false) == "1h 02m 05s");
        CHECK(FormatRunDuration(3725.9, true) == "1h 02m 05s");
    }

    std::printf("term_run_timer: all checks passed\n");
    return 0;
}
