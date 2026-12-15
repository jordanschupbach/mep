// mep-vterm-bench: how fast a :terminal pane can swallow child output.
//
// Why this exists: feeding a terminal is main-thread work (JobManager::
// PollAll -> the session's on_stdout_raw -> VTerm::Feed), so VTerm's
// throughput *is* mep's responsiveness while a chatty child is on
// screen. A program spraying short lines (`yes`, a build log, a spinner)
// is the worst case, because every newline at the bottom of the screen
// scrolls the whole grid and pushes a line into scrollback.
//
// `scroll_flood` is the scenario the slowness was reported from; the
// `*_no_scroll` ones exist so an optimization of the scrolling path is
// not mistaken for one of the parser, and so a regression in ordinary
// output (a TUI repainting in place) shows up here too.

#include "bench_util.h"
#include "vterm.h"

enum { rows = 40, cols = 200, feed_chunk = 4096 };

typedef struct VTermBenchCase {
    BenchSession *session;
    const char *entry;
    const char *scenario;
    StrView line;
} VTermBenchCase;

static void bench_feed(void *context) {
    const VTermBenchCase *test = context;
    const size_t bytes = 4u << 20;
    Str data = STR_INIT;
    str_reserve(&data, bytes + test->line.len);
    while (data.len < bytes) str_append(&data, test->line);

    Vt *vt = vt_new(rows, cols);
    int64_t start = time_monotonic_ns();
    for (size_t off = 0; off < data.len; off += feed_chunk) {
        size_t len = data.len - off;
        Str replies = STR_INIT;
        vt_feed(vt, data.ptr + off, len < feed_chunk ? len : feed_chunk, &replies);
        str_free(&replies);
    }
    double elapsed = bench_elapsed_ms(start);

    vt_free(vt);
    bench_record(test->session, test->session->binary, "",
                 (BenchResult){.scenario = test->scenario, .n = (long long)data.len, .ms = elapsed});
    str_free(&data);
}

int main(int argc, char **argv) {
    BenchSession session;
    bench_session_init(&session, argc, argv, "vterm_bench");

    char full_line[cols + 1];
    memset(full_line, 'x', cols);
    full_line[cols] = '\n';
    char paint[cols - 10];
    memset(paint, 'o', sizeof paint);
    Str repaint = STR_INIT;
    for (int row = 1; row <= rows; row++) {
        str_appendf(&repaint, "\x1b[%d;1H\x1b[1;32m", row);
        str_append(&repaint, sv_make(paint, sizeof paint));
        str_append_cstr(&repaint, "\x1b[0m");
    }

    VTermBenchCase cases[] = {
        {&session, "vterm/scroll_flood_yes", "vterm_scroll_flood_yes", SV_LIT("y\n")},
        {&session, "vterm/scroll_flood_full_lines", "vterm_scroll_flood_full_lines", sv_make(full_line, sizeof full_line)},
        {&session, "vterm/scroll_log_lines", "vterm_scroll_log_lines", SV_LIT("[12:34:56] compiling src/some/module/file.cpp ... ok\n")},
        {&session, "vterm/tui_repaint_no_scroll", "vterm_tui_repaint_no_scroll", str_view(&repaint)},
        {&session, "vterm/plain_wrapped_text", "vterm_plain_wrapped_text", SV_LIT("the quick brown fox ")},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++)
        bench_add(&session, cases[i].entry, bench_feed, &cases[i]);
    int status = bench_run(&session);
    bench_session_free(&session);
    str_free(&repaint);
    return status;
}
