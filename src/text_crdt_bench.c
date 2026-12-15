// Persistent text CRDT scenarios from CRDT_PERFORMANCE_PLAN.md.
#include "bench_util.h"
#include "collab_crdt.h"

#include "base/mt19937.h"

#include <stdio.h>

static void insert(Crdt *doc, size_t offset, StrView text) {
    CrdtOps ops = {0};
    crdt_insert(doc, offset, text, &ops);
    crdt_ops_free(&ops);
}

static void erase(Crdt *doc, size_t offset, size_t count) {
    CrdtOps ops = {0};
    crdt_erase(doc, offset, count, &ops);
    crdt_ops_free(&ops);
}

static void fill(Crdt *doc, size_t count, char byte) {
    if (!count) return;
    char *data = malloc(count);
    if (!data) abort();
    memset(data, byte, count);
    insert(doc, 0, sv_make(data, count));
    free(data);
}

static void record(BenchSession *session, const char *prefix, size_t size, size_t n, double ms) {
    char scenario[96];
    snprintf(scenario, sizeof scenario, "%s%zu", prefix, size);
    bench_record(session, session->binary, "", (BenchResult){.scenario = scenario, .n = (long long)n, .ms = ms});
}

static void sequential_typing(void *context) {
    Crdt *doc = crdt_new(SV_LIT("bench"));
    size_t done = 0;
    const size_t targets[] = {1000, 2000, 4000, 6000, 8000, 10000};
    for (size_t stage = 0; stage < sizeof targets / sizeof targets[0]; stage++) {
        size_t target = targets[stage];
        int64_t start = time_monotonic_ns();
        for (size_t i = done; i < target; i++) insert(doc, i, SV_LIT("x"));
        record(context, "sequential_typing_at_", target, target - done, bench_elapsed_ms(start));
        done = target;
    }
    if (crdt_visible_size(doc) != done) {
        fprintf(stderr, "BenchSequentialTyping: expected %zu visible bytes, got %zu\n", done, crdt_visible_size(doc));
        exit(1);
    }
    crdt_free(doc);
}

static void large_paste(void *context) {
    const size_t sizes[] = {0, 20000, 100000};
    char *chunk = malloc(50000);
    if (!chunk) abort();
    memset(chunk, 'y', 50000);
    for (size_t stage = 0; stage < sizeof sizes / sizeof sizes[0]; stage++) {
        Crdt *doc = crdt_new(SV_LIT("bench"));
        fill(doc, sizes[stage], 'z');
        int64_t start = time_monotonic_ns();
        insert(doc, crdt_visible_size(doc), sv_make(chunk, 50000));
        record(context, "large_paste_into_doc_of_", sizes[stage], 50000, bench_elapsed_ms(start));
        crdt_free(doc);
    }
    free(chunk);
}

static void random_edits(void *context) {
    Mt19937 rng;
    mt19937_seed(&rng, 42);
    const size_t sizes[] = {5000, 20000};
    for (size_t stage = 0; stage < sizeof sizes / sizeof sizes[0]; stage++) {
        Crdt *doc = crdt_new(SV_LIT("bench"));
        fill(doc, sizes[stage], 'a');
        const size_t ops = 2000;
        int64_t start = time_monotonic_ns();
        for (size_t i = 0; i < ops; i++) {
            size_t size = crdt_visible_size(doc);
            if (!size) break;
            size_t pos = mt19937_next(&rng) % size;
            if (mt19937_next(&rng) % 2 == 0) insert(doc, pos, SV_LIT("q"));
            else erase(doc, pos, 1);
        }
        record(context, "random_edits_in_doc_of_", sizes[stage], ops, bench_elapsed_ms(start));
        crdt_free(doc);
    }
}

static void many_site_convergence(void *context) {
    const size_t layouts[][2] = {{4, 200}, {16, 100}};
    BenchSession *session = context;
    for (size_t stage = 0; stage < sizeof layouts / sizeof layouts[0]; stage++) {
        size_t sites = layouts[stage][0], ops_per_site = layouts[stage][1];
        Crdt *replicas[16];
        for (size_t i = 0; i < sites; i++) {
            char actor[32];
            snprintf(actor, sizeof actor, "site%zu", i);
            replicas[i] = crdt_new(sv_from_cstr(actor));
        }
        CrdtOps all_ops = {0};
        int64_t start = time_monotonic_ns();
        for (size_t i = 0; i < sites; i++)
            for (size_t j = 0; j < ops_per_site; j++)
                crdt_insert(replicas[i], crdt_visible_size(replicas[i]), SV_LIT("s"), &all_ops);
        for (size_t i = 0; i < sites; i++) crdt_apply_all(replicas[i], &all_ops);
        double ms = bench_elapsed_ms(start);
        char scenario[96];
        snprintf(scenario, sizeof scenario, "convergence_%zusites_x%zu", sites, ops_per_site);
        bench_record(session, session->binary, "",
                     (BenchResult){.scenario = scenario, .n = (long long)(sites * ops_per_site), .ms = ms});

        Str expected = STR_INIT, actual = STR_INIT;
        crdt_text(replicas[0], &expected);
        for (size_t i = 1; i < sites; i++) {
            crdt_text(replicas[i], &actual);
            if (!sv_eq(str_view(&actual), str_view(&expected))) {
                fprintf(stderr, "BenchManySiteConvergence: replica %zu diverged\n", i);
                exit(1);
            }
        }
        str_free(&actual);
        str_free(&expected);
        crdt_ops_free(&all_ops);
        for (size_t i = 0; i < sites; i++) crdt_free(replicas[i]);
    }
}

static void snapshot_restore(void *context) {
    const size_t sizes[] = {5000, 20000};
    for (size_t stage = 0; stage < sizeof sizes / sizeof sizes[0]; stage++) {
        size_t size = sizes[stage];
        Crdt *doc = crdt_new(SV_LIT("bench"));
        fill(doc, size, 'a');
        erase(doc, 0, size / 4);
        JsonValue snapshot = {0};
        int64_t start = time_monotonic_ns();
        crdt_snapshot(doc, &snapshot);
        record(context, "snapshot_doc_of_", size, size, bench_elapsed_ms(start));

        Crdt *restored = crdt_new(SV_LIT(""));
        start = time_monotonic_ns();
        bool ok = crdt_restore(restored, &snapshot);
        record(context, "restore_doc_of_", size, size, bench_elapsed_ms(start));
        Str expected = STR_INIT, actual = STR_INIT;
        crdt_text(doc, &expected);
        crdt_text(restored, &actual);
        if (!ok || !sv_eq(str_view(&expected), str_view(&actual))) {
            fprintf(stderr, "BenchSnapshotRestore: round-trip mismatch at size %zu\n", size);
            exit(1);
        }
        json_free(&snapshot);
        str_free(&actual);
        str_free(&expected);
        crdt_free(restored);
        crdt_free(doc);
    }
}

int main(int argc, char **argv) {
    BenchSession session;
    bench_session_init(&session, argc, argv, "text_crdt_bench");
    bench_add(&session, "crdt/sequential_typing", sequential_typing, &session);
    bench_add(&session, "crdt/large_paste", large_paste, &session);
    bench_add(&session, "crdt/random_edits", random_edits, &session);
    bench_add(&session, "crdt/many_site_convergence", many_site_convergence, &session);
    bench_add(&session, "crdt/snapshot_restore", snapshot_restore, &session);
    int status = bench_run(&session);
    bench_session_free(&session);
    return status;
}
