// --run-mepml drives the same asynchronous block runner as the editor.
#include "driver.h"

#ifndef __EMSCRIPTEN__
#include "base/thread.h"
#include "embed/lua/headless_mepml_driver.lua.h"
#include "lua.h"
#include <errno.h>

typedef struct RunOptions {
    const char *output, *report;
    bool refresh_cache, write_errors, quiet, verbose;
    double timeout;
} RunOptions;

typedef struct RunSummary {
    int failed_files, failed_blocks, skipped, ran;
    int64_t start;
    Str json;
} RunSummary;

static int usage(FILE *to) {
        fprintf(to,
                     "usage: mep --run-mepml [options] FILE.mepml...\n"
                     "  runs every code block of each document, as C-c C-c does, and writes the\n"
                     "  results into it (or into -o OUT); exits 1 if any block failed\n"
                     "  -o, --output OUT     write the run document here, not over FILE (one FILE only;\n"
                     "                       the blocks still run in FILE's directory)\n"
                     "  --report FILE.json   each block's outcome (status, reason, time, error output)\n"
                     "  --timeout SECONDS    stop a block that runs longer and count it as failed\n"
                     "  --refresh-cache      rerun cached blocks and replace their cached results\n"
                     "  --write-errors       write a failed block's errors as its results, as the editor\n"
                     "                       does (default: keep its previous results)\n"
                     "  -q, --quiet          report only failures\n"
                     "  -v, --verbose        also show the runner's notices\n");
        return to == stdout ? 0 : 2;
}

static double elapsed(const RunSummary *summary) {
    return (double)(time_monotonic_ns() - summary->start) / 1e9;
}

static void set_clock(lua_State *L, const RunSummary *summary) {
    lua_pushnumber(L, elapsed(summary));
    lua_setglobal(L, "mep_mepml_headless_clock");
}

static void get_field(lua_State *L, const char *key) {
    lua_getglobal(L, "mep_mepml_headless");
    if (lua_istable(L, -1)) lua_getfield(L, -1, key);
    else lua_pushnil(L);
    lua_remove(L, -2);
}

static double number(lua_State *L, const char *key) {
    get_field(L, key);
    double n = lua_tonumber(L, -1);
    lua_pop(L, 1);
    return n;
}

static bool flag(lua_State *L, const char *key) {
    get_field(L, key);
    bool b = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    return b;
}

static bool run_blocks(LuaEnvState *env, const RunOptions *opts, const RunSummary *summary, const char *name) {
    lua_State *L = env->L;
    set_clock(L, summary);
    lua_getglobal(L, "mep_mepml_headless_start");
    lua_newtable(L);
    lua_pushstring(L, name);
    lua_setfield(L, -2, "name");
    lua_pushnumber(L, opts->timeout);
    lua_setfield(L, -2, "timeout");
    lua_pushboolean(L, opts->write_errors);
    lua_setfield(L, -2, "write_errors");
    lua_pushboolean(L, opts->refresh_cache);
    lua_setfield(L, -2, "refresh_cache");
    lua_pushboolean(L, opts->quiet);
    lua_setfield(L, -2, "quiet");
    lua_pushboolean(L, opts->verbose);
    lua_setfield(L, -2, "verbose");
    if (lua_pcall(L, 1, 0, 0) != LUA_OK) {
        fprintf(stderr, "mep --run-mepml: %s\n", lua_tostring(L, -1));
        lua_pop(L, 1);
        return false;
    }
    unsigned polls = 0;
    while (!flag(L, "done")) {
        set_clock(L, summary);
        job_manager_poll_all();
        if (++polls % 100 == 0) lua_env_do_string(env, "mep_mepml_headless_watch()");
        double age = elapsed(summary) - number(L, "started");
        if (opts->timeout > 0 && age > opts->timeout && !flag(L, "timed_out"))
            lua_env_do_string(env, "mep_mepml_headless_timeout()");
        if (opts->timeout > 0 && age > opts->timeout + 30) {
            fprintf(stderr, "mep --run-mepml: %s: a block would not stop; giving up on the document\n", name);
            return false;
        }
        thread_sleep_ms(2);
    }
    return true;
}

static Str absolute_path(const char *name) {
    StrView path = sv_from_cstr(name);
    Str cwd = {0};
    if (!path_is_absolute(path)) fs_cwd(&cwd);
    Str result = cwd.len ? path_join(str_view(&cwd), path) : str_from(path);
    str_free(&cwd);
    path_lexically_normal(&result);
    return result;
}

static void append_quoted(Str *out, const Str *path) {
    JsonValue value = {0};
    Str text = {0};
    json_set_string(&value, str_view(path));
    json_dump(&text, &value);
    str_append(out, str_view(&text));
    str_free(&text);
    json_free(&value);
}

static void run_file(LuaEnvState *env, const RunOptions *opts, RunSummary *summary, const char *name) {
    Str path = absolute_path(name);
    Str target = opts->output ? absolute_path(opts->output) : str_from(str_view(&path));
    Str original = {0}, after = {0}, now = {0}, scratch = {0};
    Str *json = &summary->json;
    str_append_cstr(json, "{\"file\": ");
    append_quoted(json, &path);
    if (!fs_is_file(str_cstr(&path)) || !fs_read_file(str_cstr(&path), &original)) {
        fprintf(stderr, "mep --run-mepml: cannot read %s\n", name);
        summary->failed_files++;
        str_append_cstr(json, ", \"error\": \"cannot read the file\", \"blocks\": []}");
        goto done;
    }
    ed_load_file(&g_editor, str_view(&path), false);
    bool finished = run_blocks(env, opts, summary, name);
    lua_State *L = env->L;
    int failed = (int)number(L, "failed"), skipped = (int)number(L, "skipped");
    int ran = (int)number(L, "index") - 1 - skipped - failed;
    summary->failed_blocks += failed;
    summary->skipped += skipped;
    if (ran > 0) summary->ran += ran;
    if (!finished) {
        ++summary->failed_files;
        str_append_cstr(json, ", \"error\": \"the run did not finish\", \"blocks\": []}");
        goto done;
    }

    // Write through the editor to preserve its serialization. Only replace
    // the original if it is unchanged since the asynchronous run started.
    bool written = false, conflict = false;
    bool in_place = sv_eq(str_view(&target), str_view(&path));
    scratch = str_printf("%s.mep-run-%lld.tmp.mepml", str_cstr(&target), (long long)time_monotonic_ns());
    if (!ed_save_file(&g_editor, str_view(&scratch), true) || !fs_read_file(str_cstr(&scratch), &after)) {
        fprintf(stderr, "mep --run-mepml: could not write %s\n", str_cstr(&target));
        ++summary->failed_files;
    } else if (!in_place || !sv_eq(str_view(&after), str_view(&original))) {
        if (in_place && (!fs_read_file(str_cstr(&target), &now) || !sv_eq(str_view(&now), str_view(&original)))) {
            fprintf(stderr, "mep --run-mepml: %s changed on disk while its blocks ran; results not written\n", name);
            str_append_cstr(json, ", \"error\": \"changed on disk while its blocks ran; results not written\"");
            ++summary->failed_files;
            conflict = true;
        } else if (!(written = fs_rename(str_cstr(&scratch), str_cstr(&target)))) {
            fprintf(stderr, "mep --run-mepml: could not write %s: %s\n", str_cstr(&target), strerror(errno));
            ++summary->failed_files;
        }
    }
    if (!written) fs_remove(str_cstr(&scratch));
    str_append_cstr(json, ", \"output\": ");
    append_quoted(json, &target);
    get_field(L, "json");
    const char *blocks = lua_tostring(L, -1);
    str_appendf(json, ", \"written\": %s, \"failed\": %d, \"skipped\": %d, \"blocks\": %s}",
                written ? "true" : "false", failed, skipped, blocks ? blocks : "[]");
    lua_pop(L, 1);
    if (!conflict && (!opts->quiet || failed)) {
        fprintf(stderr, "%s: ", name);
        if (failed) fprintf(stderr, "%d block(s) failed", failed);
        else fputs("all blocks finished", stderr);
        if (written) fprintf(stderr, ", wrote %s\n", str_cstr(&target));
        else fputs(", unchanged\n", stderr);
    }
done:
    str_free(&scratch);
    str_free(&after);
    str_free(&now);
    str_free(&original);
    str_free(&target);
    str_free(&path);
}

int RunHeadlessMepml(int argc, char **argv) {
    RunOptions opts = {0};
    int count = 0;
    for (int i = 0; i < argc; ++i) {
        const char *a = argv[i];
        if (!strcmp(a, "-o") || !strcmp(a, "--output")) {
            if (++i == argc) return usage(stderr);
            opts.output = argv[i];
        } else if (!strcmp(a, "--report")) {
            if (++i == argc) return usage(stderr);
            opts.report = argv[i];
        } else if (!strcmp(a, "--timeout")) {
            if (++i == argc) return usage(stderr);
            char *end = NULL;
            opts.timeout = strtod(argv[i], &end);
            if (end == argv[i] || *end || opts.timeout < 0) return usage(stderr);
        } else if (!strcmp(a, "--refresh-cache")) opts.refresh_cache = true;
        else if (!strcmp(a, "--write-errors")) opts.write_errors = true;
        else if (!strcmp(a, "-q") || !strcmp(a, "--quiet")) opts.quiet = true;
        else if (!strcmp(a, "-v") || !strcmp(a, "--verbose")) opts.verbose = true;
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) return usage(stdout);
        else if (*a == '-' && a[1]) {
            fprintf(stderr, "mep --run-mepml: unknown option %s\n", a);
            return usage(stderr);
        } else argv[count++] = argv[i];
    }
    if (!count || (opts.output && count != 1)) return usage(stderr);
    static LuaEnvState env;
    lua_env_init(&env, &g_editor);
    lua_bind_register(env.L);
    ed_set_lua_env(&g_editor, &env);
    Str babel = str_from_cstr(kBuiltinOrgBabel);
    str_append_cstr(&babel, kBuiltinOrgBabelRun);
    const char *chunks[] = {kBuiltinEditHooks, kBuiltinSyntax, kBuiltinOrg, kBuiltinOrgLinks, kBuiltinOrgImages,
                            str_cstr(&babel), kBuiltinOrgPolyglot, kBuiltinOrgBabelSqlTex, kBuiltinOrgBabelMaxima,
                            kBuiltinOrgBabelGap, kBuiltinMepml, kEmbed_lua_headless_mepml_driver_lua};
    for (size_t i = 0; i < sizeof chunks / sizeof *chunks; ++i) {
        if (!lua_env_do_string(&env, chunks[i])) {
            fprintf(stderr, "mep --run-mepml: could not load the block runner\n");
            str_free(&babel);
            return 1;
        }
    }
    str_free(&babel);
    RunSummary summary = {.start = time_monotonic_ns(), .json = str_from_cstr("{\"files\": [")};
    for (int i = 0; i < count; ++i) {
        if (i) str_append_cstr(&summary.json, ", ");
        run_file(&env, &opts, &summary, argv[i]);
    }
    bool ok = !summary.failed_blocks && !summary.failed_files;
    str_appendf(&summary.json, "], \"ok\": %s, \"ran\": %d, \"failed\": %d, \"skipped\": %d, \"seconds\": %.3f}\n",
                ok ? "true" : "false", summary.ran, summary.failed_blocks, summary.skipped, elapsed(&summary));
    if (opts.report && !fs_write_file(opts.report, str_view(&summary.json))) {
        fprintf(stderr, "mep --run-mepml: could not write %s\n", opts.report);
        ok = false;
    }
    str_free(&summary.json);
    if (count > 1 && !opts.quiet)
        fprintf(stderr, "%d block(s) ran, %d failed, %d skipped\n", summary.ran, summary.failed_blocks, summary.skipped);
    return ok ? 0 : 1;
}
#endif
