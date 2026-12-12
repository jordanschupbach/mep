#include "term_run_timer.h"

void run_timer_init(RunTimer *t) {
    t->state = RUN_TIMER_IDLE;
    t->started = 0;
    t->idle_since = -1;
    t->duration = -1;
    str_init(&t->label);
}

void run_timer_free(RunTimer *t) {
    str_free(&t->label);
    run_timer_init(t);
}

void run_timer_start(RunTimer *t, double now, StrView what) {
    t->state = RUN_TIMER_WAITING;
    t->started = now;
    t->idle_since = -1;
    t->duration = -1;
    str_set(&t->label, what);
}

void run_timer_clear(RunTimer *t) { run_timer_free(t); }

bool run_timer_active(const RunTimer *t) { return t->state == RUN_TIMER_WAITING || t->state == RUN_TIMER_RUNNING; }

bool run_timer_update(RunTimer *t, double now, int busy) {
    if (t->state == RUN_TIMER_WAITING) {
        if (busy < 0) {
            run_timer_clear(t);
        } else if (busy > 0) {
            t->state = RUN_TIMER_RUNNING;
            t->idle_since = -1;
        } else if (now - t->started >= RUN_TIMER_START_GRACE) {
            t->state = RUN_TIMER_DONE;
            t->duration = -1;
            return true;
        }
        return false;
    }
    if (t->state != RUN_TIMER_RUNNING) return false;
    if (busy > 0) {
        t->idle_since = -1;
        return false;
    }
    if (busy < 0) {
        // The terminal went away under the run: it ended no later than now.
        t->duration = (t->idle_since >= 0 ? t->idle_since : now) - t->started;
        t->state = RUN_TIMER_DONE;
        return true;
    }
    if (t->idle_since < 0) t->idle_since = now;
    if (now - t->idle_since < RUN_TIMER_SETTLE) return false;
    // Timed to when the shell was first seen back, not to when that was confirmed.
    t->duration = t->idle_since - t->started;
    t->state = RUN_TIMER_DONE;
    return true;
}

double run_timer_elapsed(const RunTimer *t, double now) { return (t->idle_since >= 0 ? t->idle_since : now) - t->started; }

void run_timer_format_duration(Str *out, double seconds, bool precise) {
    if (seconds < 0) seconds = 0;
    if (seconds < 60.0) {
        // Truncated, never rounded: 59.97 must not read "60.0s".
        const long long hundredths = (long long)(seconds * 100.0);
        if (precise) {
            str_appendf(out, "%lld.%02llds", hundredths / 100, hundredths % 100);
        } else {
            str_appendf(out, "%lld.%llds", hundredths / 100, (hundredths % 100) / 10);
        }
        return;
    }
    if (seconds < 3600.0) {
        const long long tenths = (long long)(seconds * 10.0);
        const long long mins = tenths / 600, rem = tenths % 600;
        if (precise) {
            str_appendf(out, "%lldm %02lld.%llds", mins, rem / 10, rem % 10);
        } else {
            str_appendf(out, "%lldm %02llds", mins, rem / 10);
        }
        return;
    }
    const long long total = (long long)seconds;
    str_appendf(out, "%lldh %02lldm %02llds", total / 3600, (total / 60) % 60, total % 60);
}
