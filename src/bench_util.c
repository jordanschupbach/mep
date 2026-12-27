#define _POSIX_C_SOURCE 200809L
#include "bench_util.h"

#include <stdio.h>
#include <time.h>

#ifdef _WIN32
#define bench_popen _popen
#define bench_pclose _pclose
#define BENCH_DISCARD "2>NUL"
#else
#define bench_popen popen
#define bench_pclose pclose
#define BENCH_DISCARD "2>/dev/null"
#endif

static const char history_path[] = "bench_results/history.jsonl";

void bench_session_init(BenchSession *s, int argc, char **argv, const char *binary) {
    *s = (BenchSession){.binary = binary, .entry = "", .json_out = "", .min_time_ms = 300,
                        .min_reps = 5, .record = true};
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--list") == 0) s->list = true;
        else if (strcmp(arg, "--quick") == 0) s->quick = true;
        else if (strcmp(arg, "--no-record") == 0) s->record = false;
        else if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) s->help = true;
        else if (strcmp(arg, "--filter") == 0 || strcmp(arg, "--json") == 0 ||
                 strcmp(arg, "--min-time") == 0 || strcmp(arg, "--reps") == 0) {
            const char *value = i + 1 < argc ? argv[++i] : "";
            if (strcmp(arg, "--filter") == 0) array_push(&s->filters, value);
            else if (strcmp(arg, "--json") == 0) s->json_out = value;
            else if (strcmp(arg, "--min-time") == 0) s->min_time_ms = atof(value);
            else {
                int reps = atoi(value);
                s->min_reps = reps > 0 ? reps : 1;
            }
        } else array_push(&s->rest, arg);
    }
}

void bench_session_free(BenchSession *s) {
    for (size_t i = 0; i < s->entries.len; i++) str_free(&s->entries.items[i].id);
    array_free(&s->entries);
    array_free(&s->rest);
    array_free(&s->filters);
}

void bench_add(BenchSession *s, const char *id, BenchFn run, void *context) {
    BenchEntry entry = {.run = run, .context = context};
    str_append_cstr(&entry.id, id);
    array_push(&s->entries, entry);
}

static bool glob(StrView pattern, const char *id) {
    size_t pos = 0, star = SV_NPOS;
    const char *resume = NULL;
    for (; *id;) {
        char c = pos < pattern.len ? pattern.ptr[pos] : '\0';
        if (c == '*') {
            star = pos++;
            resume = id;
        } else if (c == '?' || c == *id) {
            pos++;
            id++;
        } else if (star != SV_NPOS) {
            pos = star + 1;
            id = ++resume;
        } else return false;
    }
    while (pos < pattern.len && pattern.ptr[pos] == '*') pos++;
    return pos == pattern.len;
}

static bool wanted(const BenchSession *s, const char *id, bool entry) {
    if (!s->filters.len) return true;
    for (size_t i = 0; i < s->filters.len; i++) {
        StrView pattern = sv_from_cstr(s->filters.items[i]);
        if (sv_find_any(pattern, "*?", 0) == SV_NPOS) {
            if (sv_starts_with(sv_from_cstr(id), pattern)) return true;
        } else if (glob(pattern, id)) return true;

        if (entry) {
            size_t end = sv_find_char(pattern, '/', 0);
            for (const char *p = id; *p && end != SV_NPOS; p++)
                if (*p == '/') end = sv_find_char(pattern, '/', end + 1);
            if (end != SV_NPOS && glob(sv_sub(pattern, 0, end), id)) return true;
        }
    }
    return false;
}

int bench_run(BenchSession *s) {
    if (s->help) {
        printf("usage: %s [--list] [--filter PAT]... [--quick] [--min-time MS] [--reps N] [--no-record] "
               "[--json PATH]\n", s->binary);
        return 0;
    }
    size_t ran = 0;
    for (size_t i = 0; i < s->entries.len; i++) {
        BenchEntry *entry = &s->entries.items[i];
        const char *id = str_cstr(&entry->id);
        if (s->list) puts(id);
        else if (wanted(s, id, true)) {
            s->entry = id;
            entry->run(entry->context);
            ran++;
        }
    }
    s->entry = "";
    if (!s->list && !ran && s->filters.len)
        fprintf(stderr, "%s: no benchmark matches the filter\n", s->binary);
    return 0;
}

static void scenario_id(Str *id, const char *entry, const char *scenario) {
    str_append_cstr(id, entry);
    if (*entry) {
        const char *last = strrchr(entry, '/');
        last = last ? last + 1 : entry;
        size_t len = strlen(last);
        if (strncmp(scenario, last, len) == 0 && scenario[len] == '/') scenario += len;
        else str_push(id, '/');
    }
    str_append_cstr(id, scenario);
}

static void json_escape(Str *out, const char *value) {
    for (; *value; value++) {
        if (*value == '"' || *value == '\\') str_push(out, '\\');
        if ((unsigned char)*value >= 0x20) str_push(out, *value);
    }
}

#ifndef MEP_BENCH_BUILD
#define MEP_BENCH_BUILD "unknown"
#endif
// Which inputs a result was measured on; bumped when a fixture changes (src/bench/data/README.md).
// 1 was the unnumbered set used until December 2026. Mirrored by FIXTURES in tools/bench_common.py.
#define BENCH_FIXTURES 2

// The processor's name: results from two of them are not comparable.
static const char *cpu_name(void) {
    static char name[128];
    if (*name) return name;
#ifdef __linux__
    FILE *in = fopen("/proc/cpuinfo", "r");
    char line[256];
    while (in && !*name && fgets(line, sizeof line, in)) {
        if (strncmp(line, "model name", 10) != 0) continue;
        const char *value = strchr(line, ':');
        if (value) snprintf(name, sizeof name, "%.*s", (int)strcspn(value + 2, "\r\n"), value + 2);
    }
    if (in) fclose(in);
#elif defined(__APPLE__)
    FILE *in = popen("sysctl -n machdep.cpu.brand_string", "r");
    if (in) {
        if (fgets(name, sizeof name, in)) name[strcspn(name, "\r\n")] = '\0';
        pclose(in);
    }
#endif
    if (!*name) strcpy(name, "unknown");
    return name;
}

static const char *commit_hash(void) {
    static char hash[256];
    if (*hash) return hash;
    FILE *pipe = bench_popen("git rev-parse --short HEAD " BENCH_DISCARD, "r");
    if (pipe) {
        if (fgets(hash, sizeof hash, pipe)) hash[strcspn(hash, "\r\n")] = '\0';
        bench_pclose(pipe);
    }
    if (!*hash) {
        strcpy(hash, "unknown");
        return hash;
    }
    pipe = bench_popen("git status --porcelain --untracked-files=no " BENCH_DISCARD, "r");
    if (pipe) {
        char buf[256];
        if (fgets(buf, sizeof buf, pipe) && strlen(hash) + sizeof "+dirty" <= sizeof hash)
            strcat(hash, "+dirty");
        while (fgets(buf, sizeof buf, pipe)) {}
        bench_pclose(pipe);
    }
    return hash;
}

static void append_line(const char *path, const char *line) {
    FILE *out = fopen(path, "a");
    if (out) {
        fputs(line, out);
        fclose(out);
    }
}

void bench_record(const BenchSession *s, const char *binary, const char *path, BenchResult result) {
    Str id = STR_INIT;
    if (*s->entry) scenario_id(&id, s->entry, result.scenario);
    else str_appendf(&id, "%s/%s", binary, result.scenario);
    if (!wanted(s, str_cstr(&id), false) && (!*s->entry || !wanted(s, s->entry, false))) {
        str_free(&id);
        return;
    }
    printf("%-56s n=%-9lld %10.3f ms", str_cstr(&id), result.n, result.ms);
    if (result.reps > 1) printf("  (min %.3f, p95 %.3f, %d reps)", result.min_ms, result.p95_ms, result.reps);
    puts("");
    fflush(stdout);

    if (s->record || *s->json_out) {
        time_t now = time(NULL);
        char timestamp[32] = "";
        struct tm *utc = gmtime(&now);
        if (utc) strftime(timestamp, sizeof timestamp, "%Y-%m-%dT%H:%M:%SZ", utc);
        Str fields[4] = {STR_INIT, STR_INIT, STR_INIT, STR_INIT};
        json_escape(&fields[0], binary);
        json_escape(&fields[1], result.scenario);
        json_escape(&fields[2], str_cstr(&id));
        json_escape(&fields[3], cpu_name());
        Str line = STR_INIT;
        str_appendf(&line,
                    "{\"timestamp\":\"%s\",\"commit\":\"%s\",\"binary\":\"%s\",\"scenario\":\"%s\",\"id\":\"%s\","
                    "\"n\":%lld,\"ms\":%.6g,\"ops_per_sec\":%.6g,\"min_ms\":%.6g,\"p95_ms\":%.6g,\"reps\":%d,"
                    "\"cpu\":\"%s\",\"build\":\"" MEP_BENCH_BUILD "\",\"fixtures\":%d}\n",
                    timestamp, commit_hash(), str_cstr(&fields[0]), str_cstr(&fields[1]), str_cstr(&fields[2]),
                    result.n, result.ms, result.ms > 0 ? (double)result.n / result.ms * 1000 : 0,
                    result.min_ms > 0 ? result.min_ms : result.ms, result.p95_ms > 0 ? result.p95_ms : result.ms,
                    result.reps > 0 ? result.reps : 1, str_cstr(&fields[3]), BENCH_FIXTURES);
        if (s->record) append_line(*path ? path : history_path, str_cstr(&line));
        if (*s->json_out) append_line(s->json_out, str_cstr(&line));
        str_free(&line);
        for (size_t i = 0; i < 4; i++) str_free(&fields[i]);
    }
    str_free(&id);
}

static int compare_elapsed(const void *a, const void *b) {
    double left = *(const double *)a, right = *(const double *)b;
    return (left > right) - (left < right);
}

void bench_measure(const BenchSession *s, const char *scenario, long long n, BenchFn run, void *context) {
    Str id = STR_INIT;
    scenario_id(&id, s->entry, scenario);
    bool selected = wanted(s, str_cstr(&id), false) || wanted(s, s->entry, false);
    str_free(&id);
    if (!selected) return;

    int64_t start = time_monotonic_ns();
    run(context);
    double estimate = bench_elapsed_ms(start);
    size_t min_reps = s->quick ? 3 : (size_t)s->min_reps;
    double min_time = s->quick ? s->min_time_ms / 4 : s->min_time_ms;
    if (estimate > 1000 && min_reps > 3) min_reps = 3;
    if (estimate > 5000) min_reps = 1;
    ARRAY(double) times = ARRAY_INIT;
    double total = 0;
    while (times.len < min_reps || (total < min_time && times.len < 1000)) {
        start = time_monotonic_ns();
        run(context);
        double ms = bench_elapsed_ms(start);
        array_push(&times, ms);
        total += ms;
        if (estimate > 1000 && times.len >= min_reps) break;
    }
    qsort(times.items, times.len, sizeof *times.items, compare_elapsed);
    size_t rank95 = times.len - times.len / 20;
    BenchResult result = {scenario, n, times.items[times.len / 2], times.items[0],
                          times.items[rank95 - 1], (int)times.len};
    bench_record(s, s->binary, history_path, result);
    array_free(&times);
}
