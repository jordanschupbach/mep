// Windowless test for term_run_timer.h: the state machine behind the
// terminal's run timer (sent -> running -> finished, from once-a-frame
// samples of the PTY's foreground process group) and its time formatting.
// CHECK(), never assert(): the Release build strips assert() entirely.
#include "term_run_timer.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static bool near(double a, double b) { return fabs(a - b) < 1e-9; }

static bool label_is(const RunTimer *t, const char *want) {
    return sv_eq_cstr(str_view(&t->label), want);
}

static bool format_is(double seconds, bool precise, const char *want) {
    Str s = STR_INIT;
    run_timer_format_duration(&s, seconds, precise);
    const bool ok = sv_eq_cstr(str_view(&s), want);
    str_free(&s);
    return ok;
}

int main(void) {
    // --- An ordinary run: sent, seen running, shell back, settled.
    {
        RunTimer t;
        run_timer_init(&t);
        CHECK(!run_timer_active(&t));
        run_timer_start(&t, 100.0, SV_LIT("python3 a.py"));
        CHECK(t.state == RUN_TIMER_WAITING && run_timer_active(&t));
        CHECK(!run_timer_update(&t, 100.01, 0));  // the shell has not forked it yet
        CHECK(t.state == RUN_TIMER_WAITING);
        CHECK(!run_timer_update(&t, 100.02, 1));
        CHECK(t.state == RUN_TIMER_RUNNING);
        CHECK(near(run_timer_elapsed(&t, 101.5), 1.5));
        CHECK(!run_timer_update(&t, 103.0, 0));  // back at the prompt, not yet settled
        CHECK(t.state == RUN_TIMER_RUNNING);
        CHECK(near(run_timer_elapsed(&t, 103.1), 3.0));  // the readout freezes meanwhile
        CHECK(run_timer_update(&t, 103.0 + RUN_TIMER_SETTLE, 0));
        CHECK(t.state == RUN_TIMER_DONE && !run_timer_active(&t));
        CHECK(near(t.duration, 3.0));  // to when the shell came back, not to the confirmation
        CHECK(label_is(&t, "python3 a.py"));
        CHECK(!run_timer_update(&t, 200.0, 1));  // a finished run ignores later samples
        CHECK(t.state == RUN_TIMER_DONE && near(t.duration, 3.0));
        run_timer_free(&t);
    }

    // --- `compile && run`: the shell holds the foreground for an instant
    // between the two jobs, which must not end the timer.
    {
        RunTimer t;
        run_timer_init(&t);
        run_timer_start(&t, 0.0, SV_LIT("cc x.c -o t && t"));
        CHECK(!run_timer_update(&t, 0.01, 1));
        CHECK(!run_timer_update(&t, 0.50, 0));  // between the jobs
        CHECK(!run_timer_update(&t, 0.51, 1));  // the binary is running
        CHECK(t.state == RUN_TIMER_RUNNING);
        CHECK(near(run_timer_elapsed(&t, 2.0), 2.0));
        CHECK(!run_timer_update(&t, 5.0, 0));
        CHECK(run_timer_update(&t, 5.5, 0));
        CHECK(near(t.duration, 5.0));
        run_timer_free(&t);
    }

    // --- Never seen running: over before a frame could sample it.
    {
        RunTimer t;
        run_timer_init(&t);
        run_timer_start(&t, 10.0, SV_LIT("true"));
        CHECK(!run_timer_update(&t, 10.5, 0));
        CHECK(run_timer_update(&t, 10.0 + RUN_TIMER_START_GRACE, 0));
        CHECK(t.state == RUN_TIMER_DONE);
        CHECK(t.duration < 0);
        run_timer_free(&t);
    }

    // --- The foreground cannot be read at all: nothing to show.
    {
        RunTimer t;
        run_timer_init(&t);
        run_timer_start(&t, 10.0, SV_LIT("x"));
        CHECK(!run_timer_update(&t, 10.1, -1));
        CHECK(t.state == RUN_TIMER_IDLE);
        run_timer_free(&t);
    }

    // --- The terminal dies mid-run: finished as of now.
    {
        RunTimer t;
        run_timer_init(&t);
        run_timer_start(&t, 10.0, SV_LIT("x"));
        run_timer_update(&t, 10.1, 1);
        CHECK(run_timer_update(&t, 14.0, -1));
        CHECK(t.state == RUN_TIMER_DONE && near(t.duration, 4.0));
        run_timer_free(&t);
    }

    // --- A second start replaces the first; clear drops everything.
    {
        RunTimer t;
        run_timer_init(&t);
        run_timer_start(&t, 1.0, SV_LIT("a"));
        run_timer_update(&t, 1.1, 1);
        run_timer_start(&t, 50.0, SV_LIT("b"));
        CHECK(t.state == RUN_TIMER_WAITING && near(t.started, 50.0) && label_is(&t, "b"));
        run_timer_clear(&t);
        CHECK(t.state == RUN_TIMER_IDLE && t.label.len == 0);
        run_timer_free(&t);
    }

    // --- Formatting.
    {
        CHECK(format_is(0.0, false, "0.0s"));
        CHECK(format_is(-1.0, false, "0.0s"));
        CHECK(format_is(3.24, false, "3.2s"));
        CHECK(format_is(3.25, true, "3.25s"));
        CHECK(format_is(59.9, false, "59.9s"));
        CHECK(format_is(59.97, false, "59.9s"));  // never a rounded-up "60.0s"
        CHECK(format_is(59.999, true, "59.99s"));
        CHECK(format_is(60.0, false, "1m 00s"));
        CHECK(format_is(65.37, false, "1m 05s"));
        CHECK(format_is(65.37, true, "1m 05.3s"));
        CHECK(format_is(3599.99, true, "59m 59.9s"));
        CHECK(format_is(3725.0, false, "1h 02m 05s"));
        CHECK(format_is(3725.9, true, "1h 02m 05s"));
    }

    printf("term_run_timer: all checks passed\n");
    return 0;
}
