#ifndef MEP_BENCH_UTIL_H
#define MEP_BENCH_UTIL_H

#include "base/array.h"
#include "base/str.h"
#include "base/thread.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*BenchFn)(void *context);

typedef struct BenchResult {
    const char *scenario;
    long long n;
    double ms, min_ms, p95_ms;
    int reps;
} BenchResult;

typedef struct BenchEntry {
    Str id;
    BenchFn run;
    void *context;
} BenchEntry;

typedef struct BenchSession {
    const char *binary;
    const char *entry;
    const char *json_out;
    ARRAY(const char *) filters;
    ARRAY(const char *) rest;
    ARRAY(BenchEntry) entries;
    double min_time_ms;
    int min_reps;
    bool list, record, quick, help;
} BenchSession;

// The binary name and arguments remain borrowed until bench_session_free.
void bench_session_init(BenchSession *s, int argc, char **argv, const char *binary);
void bench_session_free(BenchSession *s);
void bench_add(BenchSession *s, const char *id, BenchFn run, void *context);
int bench_run(BenchSession *s);
void bench_record(const BenchSession *s, const char *binary, const char *path, BenchResult result);
void bench_measure(const BenchSession *s, const char *scenario, long long n, BenchFn run, void *context);

static inline double bench_elapsed_ms(int64_t start) {
#ifdef __cplusplus
    return static_cast<double>(time_monotonic_ns() - start) / 1000000.0;
#else
    return (double)(time_monotonic_ns() - start) / 1000000.0;
#endif
}

#ifdef __cplusplus
}
#endif

#endif
