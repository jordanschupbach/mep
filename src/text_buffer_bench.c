// Flat line-array benchmark for the CRDT performance comparison. Like
// the original buffer benchmark, this models edits and whole-buffer undo
// snapshots without linking the editor. It uses native C strings.
#include "bench_util.h"

#include "base/mt19937.h"

#include <stdio.h>

static void record(BenchSession *session, const char *prefix, size_t size, size_t n, double ms) {
    char scenario[96];
    snprintf(scenario, sizeof scenario, "%s%zu", prefix, size);
    bench_record(session, session->binary, "", (BenchResult){.scenario = scenario, .n = (long long)n, .ms = ms});
}

static void sequential_typing(void *context) {
    const size_t targets[] = {2000, 4000, 8000, 16000, 32000};
    StrList lines = {0};
    strlist_push_cstr(&lines, "");
    size_t done = 0;
    for (size_t stage = 0; stage < sizeof targets / sizeof targets[0]; stage++) {
        size_t target = targets[stage];
        int64_t start = time_monotonic_ns();
        for (size_t i = done; i < target; i++) {
            Str *last = &lines.items[lines.len - 1];
            str_insert(last, last->len, SV_LIT("x"));
            if (last->len == 60) strlist_push_cstr(&lines, "");
        }
        record(context, "sequential_typing_at_", target, target - done, bench_elapsed_ms(start));
        done = target;
    }
    strlist_free(&lines);
}

static void fill_lines(StrList *lines, size_t count, const char *line) {
    array_reserve(lines, count);
    for (size_t i = 0; i < count; i++) strlist_push_cstr(lines, line);
}

static void large_paste(void *context) {
    StrList paste = {0};
    array_reserve(&paste, 2000);
    for (size_t i = 0; i < 2000; i++) {
        char line[32];
        snprintf(line, sizeof line, "pasted line %zu", i);
        strlist_push_cstr(&paste, line);
    }
    const size_t sizes[] = {0, 20000, 100000};
    for (size_t stage = 0; stage < sizeof sizes / sizeof sizes[0]; stage++) {
        size_t count = sizes[stage];
        StrList lines = {0};
        fill_lines(&lines, count ? count : 1, "line of existing text");

        int64_t start = time_monotonic_ns();
        size_t old_len = lines.len;
        array_reserve(&lines, old_len + paste.len);
        memmove(lines.items + paste.len, lines.items, old_len * sizeof *lines.items);
        memset(lines.items, 0, paste.len * sizeof *lines.items);
        for (size_t i = 0; i < paste.len; i++) str_set(&lines.items[i], str_view(&paste.items[i]));
        lines.len += paste.len;
        record(context, "large_paste_at_front_of_", count, paste.len, bench_elapsed_ms(start));
        strlist_free(&lines);
    }
    strlist_free(&paste);
}

static void undo_push(void *context) {
    const size_t sizes[] = {1000, 10000, 100000};
    enum { pushes = 20 };
    for (size_t stage = 0; stage < sizeof sizes / sizeof sizes[0]; stage++) {
        size_t count = sizes[stage];
        StrList lines = {0};
        fill_lines(&lines, count, "a moderately sized line of representative source code text");
        ARRAY(StrList) undo = ARRAY_INIT;
        int64_t start = time_monotonic_ns();
        for (size_t i = 0; i < pushes; i++) {
            StrList copy = {0};
            array_reserve(&copy, lines.len);
            for (size_t j = 0; j < lines.len; j++) strlist_push(&copy, str_view(&lines.items[j]));
            array_push(&undo, copy);
        }
        double ms = bench_elapsed_ms(start);
        char scenario[96];
        snprintf(scenario, sizeof scenario, "undo_push_x20_doc_of_%zu_lines", count);
        BenchSession *session = context;
        bench_record(session, session->binary, "", (BenchResult){.scenario = scenario, .n = pushes, .ms = ms});
        for (size_t i = 0; i < undo.len; i++) strlist_free(&undo.items[i]);
        array_free(&undo);
        strlist_free(&lines);
    }
}

static void random_edits(void *context) {
    Mt19937 rng;
    mt19937_seed(&rng, 42);
    const size_t sizes[] = {5000, 20000};
    for (size_t stage = 0; stage < sizeof sizes / sizeof sizes[0]; stage++) {
        Str line = STR_INIT;
        size_t count = sizes[stage];
        str_reserve(&line, count + 1);
        for (size_t i = 0; i < count; i++) str_push(&line, 'a');
        const size_t ops = 2000;
        int64_t start = time_monotonic_ns();
        for (size_t i = 0; i < ops && line.len; i++) {
            size_t pos = mt19937_next(&rng) % line.len;
            if (mt19937_next(&rng) % 2 == 0) str_insert(&line, pos, SV_LIT("q"));
            else str_erase(&line, pos, 1);
        }
        record(context, "random_edits_in_doc_of_", count, ops, bench_elapsed_ms(start));
        str_free(&line);
    }
}

int main(int argc, char **argv) {
    BenchSession session;
    bench_session_init(&session, argc, argv, "text_buffer_bench");
    bench_add(&session, "buffer/sequential_typing", sequential_typing, &session);
    bench_add(&session, "buffer/large_paste", large_paste, &session);
    bench_add(&session, "buffer/undo_push", undo_push, &session);
    bench_add(&session, "buffer/random_edits", random_edits, &session);
    int status = bench_run(&session);
    bench_session_free(&session);
    return status;
}
