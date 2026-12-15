// mep.job_* and mep.defer: background processes and in-process tasks
// (job.h's manager), with Lua callbacks as JobCallbacks closures.

#include "lua_bind_job.h"

#include "base/thread.h"
#include "editor_bridge.h"
#include "git/git_job.h"
#include "job.h"
#include "lua_env.h"
#include "platform_compat.h"
#include "project_search.h"

#include "lauxlib.h"
#include "lua.h"

#include <stdlib.h>
#include <string.h>

// The Lua callbacks of one job; owned by the job manager once handed over.
typedef struct LuaJobRefs {
    LuaEnvState *env;
    int on_stdout, on_stderr, on_exit;
} LuaJobRefs;

static void job_on_stdout(void *ctx, StrView line) {
    const LuaJobRefs *refs = (const LuaJobRefs *)ctx;
    lua_env_call_ref_with_string(refs->env, refs->on_stdout, line);
}

static void job_on_stderr(void *ctx, StrView line) {
    const LuaJobRefs *refs = (const LuaJobRefs *)ctx;
    lua_env_call_ref_with_string(refs->env, refs->on_stderr, line);
}

static void job_on_exit(void *ctx, int code) {
    const LuaJobRefs *refs = (const LuaJobRefs *)ctx;
    if (refs->on_exit != LUA_NOREF) lua_env_call_ref_with_int(refs->env, refs->on_exit, code);
    if (refs->on_stdout != LUA_NOREF) lua_env_unref(refs->env, refs->on_stdout);
    if (refs->on_stderr != LUA_NOREF) lua_env_unref(refs->env, refs->on_stderr);
    if (refs->on_exit != LUA_NOREF) lua_env_unref(refs->env, refs->on_exit);
}

// The function in field `field` of the table at `idx` as a registry ref, or
// LUA_NOREF when it is absent or not a function.
static int ref_field(lua_State *L, int idx, const char *field) {
    lua_getfield(L, idx, field);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        return LUA_NOREF;
    }
    return luaL_ref(L, LUA_REGISTRYINDEX);
}

bool lua_search_prefers_system_rg(lua_State *L) {
    bool prefer = false;
    lua_getglobal(L, "mep");
    if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "opt");
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "search_system_rg");
            prefer = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return prefer;
}

// The builtin ripgrep as an in-process job (project_search.h).
typedef struct RgTask {
    RgOptions options;
    Str cwd;
} RgTask;

static void rg_task_emit(void *ctx, StrView line) { job_task_emit((MepJob *)ctx, line); }

static bool rg_task_cancelled(void *ctx) { return job_task_cancelled((const MepJob *)ctx); }

static int rg_task_run(void *ctx, MepJob *job) {
    RgTask *task = (RgTask *)ctx;
    return rg_run(&task->options, str_cstr(&task->cwd), rg_task_emit, rg_task_cancelled, job);
}

static void rg_task_free(void *ctx) {
    RgTask *task = (RgTask *)ctx;
    rg_options_free(&task->options);
    str_free(&task->cwd);
    free(task);
}

// What l_job_start collects before spawning, in a box (lua_env.h) so an
// error raised while reading its options leaks nothing.
typedef struct JobStartArgs {
    StrList argv;
    StrList env;  // name, value, name, value, ...
    Str cwd;
} JobStartArgs;

static void job_start_args_free(void *payload) {
    JobStartArgs *args = (JobStartArgs *)payload;
    strlist_free(&args->argv);
    strlist_free(&args->env);
    str_free(&args->cwd);
}

static StrView str_view_of(const Str *s) { return sv_make(s->ptr, s->len); }

// mep.job_start(argv, opts) -> id. `argv` is an array of strings (argv[1]
// is the executable). `opts` (optional table): `cwd`, `on_stdout(line)`,
// `on_stderr(line)`, `on_exit(code)` -- code is -1 if the job was killed
// or never started (missing binary, spawn failure).
/**
 * @brief Implements mep.job_start(argv, opts) -> id: spawns a subprocess and wires its stdout/stderr/exit to optional Lua callbacks.
 * @param L Lua state; arg 1 is an array of argv strings, optional arg 2 a table with cwd/on_stdout/on_stderr/on_exit.
 * @return Number of values pushed (1: the new job's id).
 */
int l_job_start(lua_State *L) {
    const int top = lua_gettop(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_Integer n = (lua_Integer)lua_rawlen(L, 1);
    for (lua_Integer i = 1; i <= n; i++) {  // every element checked before anything is allocated
        lua_rawgeti(L, 1, i);
        luaL_checkstring(L, -1);
        lua_pop(L, 1);
    }
    JobStartArgs *args = (JobStartArgs *)lua_env_box_new(L, sizeof(JobStartArgs), job_start_args_free);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        strlist_push_cstr(&args->argv, luaL_checkstring(L, -1));
        lua_pop(L, 1);
    }
    int on_stdout_ref = LUA_NOREF, on_stderr_ref = LUA_NOREF, on_exit_ref = LUA_NOREF;
    if (top >= 2 && lua_istable(L, 2)) {
        lua_getfield(L, 2, "cwd");
        if (lua_isstring(L, -1)) str_set(&args->cwd, sv_from_cstr(lua_tostring(L, -1)));
        lua_pop(L, 1);
        lua_getfield(L, 2, "env");
        if (lua_istable(L, -1)) {
            lua_pushnil(L);
            while (lua_next(L, -2) != 0) {
                if (lua_type(L, -2) == LUA_TSTRING && lua_isstring(L, -1)) {
                    strlist_push_cstr(&args->env, lua_tostring(L, -2));
                    strlist_push_cstr(&args->env, lua_tostring(L, -1));
                }
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        on_stdout_ref = ref_field(L, 2, "on_stdout");
        on_stderr_ref = ref_field(L, 2, "on_stderr");
        on_exit_ref = ref_field(L, 2, "on_exit");
    }
    if (args->cwd.len == 0) editor_active_root(lua_env_editor(L), &args->cwd);

    LuaJobRefs *refs = (LuaJobRefs *)malloc(sizeof *refs);
    if (!refs) abort();
    *refs = (LuaJobRefs){lua_env_from_state(L), on_stdout_ref, on_stderr_ref, on_exit_ref};
    JobCallbacks cb;
    memset(&cb, 0, sizeof cb);
    if (on_stdout_ref != LUA_NOREF) cb.on_stdout = job_on_stdout;
    if (on_stderr_ref != LUA_NOREF) cb.on_stderr = job_on_stderr;
    cb.on_exit = job_on_exit;
    cb.ctx = refs;
    cb.ctx_free = free;

    const size_t argc = args->argv.len;
    StrView *views = (StrView *)malloc(sizeof(StrView) * (argc ? argc : 1));
    const char **cargv = (const char **)malloc(sizeof(char *) * (argc ? argc : 1));
    if (!views || !cargv) abort();
    for (size_t i = 0; i < argc; i++) {
        views[i] = str_view_of(&args->argv.items[i]);
        cargv[i] = str_cstr(&args->argv.items[i]);
    }
    const char *argv0 = argc ? cargv[0] : "";
    int id = 0;
    if (argc && strcmp(argv0, "git") == 0 && args->env.len == 0)
        id = git_spawn_in_house(views, argc, str_cstr(&args->cwd), &cb);  // 0: not taken, `cb` is still ours
    if (!id && argc && strcmp(argv0, "rg") == 0 &&
        !(lua_search_prefers_system_rg(L) && platform_program_on_path("rg"))) {
        RgTask *task = (RgTask *)calloc(1, sizeof *task);
        if (!task) abort();
        rg_options_init(&task->options);
        if (rg_parse_args(views, argc, &task->options)) {
            task->cwd = str_from(str_view_of(&args->cwd));
            const JobTask job_task = {rg_task_run, NULL, rg_task_free, task};
            id = job_manager_spawn_task(job_task, &cb, "rg (builtin)");
        } else {
            rg_task_free(task);
        }
    }
    if (!id) {
        StrView *env = (StrView *)malloc(sizeof(StrView) * (args->env.len ? args->env.len : 1));
        if (!env) abort();
        for (size_t i = 0; i < args->env.len; i++) env[i] = str_view_of(&args->env.items[i]);
        id = job_manager_spawn(cargv, argc, str_cstr(&args->cwd), &cb, false, env, args->env.len / 2, false);
        free(env);
    }
    free(views);
    free(cargv);
    lua_env_box_free(args);
    lua_pushinteger(L, id);
    return 1;
}

/**
 * @brief Implements mep.job_write(id, text): writes text to a running job's stdin.
 * @param L Lua state; arg 1 is the job id, arg 2 the text to write.
 * @return Number of values pushed (1: true if the write succeeded).
 */
int l_job_write(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    size_t len = 0;
    const char *s = luaL_checklstring(L, 2, &len);
    lua_pushboolean(L, job_manager_write_stdin(id, sv_make(s, len)));
    return 1;
}

/**
 * @brief Implements mep.job_close_stdin(id): closes a running job's stdin pipe.
 * @param L Lua state; arg 1 is the job id.
 * @return Number of values pushed (0).
 */
int l_job_close_stdin(lua_State *L) {
    job_manager_close_stdin((int)luaL_checkinteger(L, 1));
    return 0;
}

/**
 * @brief Implements mep.job_kill(id): terminates a running job.
 * @param L Lua state; arg 1 is the job id.
 * @return Number of values pushed (0).
 */
int l_job_kill(lua_State *L) {
    job_manager_kill((int)luaL_checkinteger(L, 1));
    return 0;
}

/**
 * @brief Implements mep.job_is_running(id): reports whether a job is still running.
 * @param L Lua state; arg 1 is the job id.
 * @return Number of values pushed (1: true if the job is still running).
 */
// --- YouTube player (Mode::Youtube) -----------------------------------------
int l_job_is_running(lua_State *L) {
    lua_pushboolean(L, job_manager_is_running((int)luaL_checkinteger(L, 1)));
    return 1;
}

// mep.defer's task: waits `seconds` (polling for cancellation every 10ms);
// exit code 0 when the time ran out, 1 when cancelled.
static int defer_task_run(void *ctx, MepJob *job) {
    const double seconds = *(const double *)ctx;
    const double until = (double)time_monotonic_ns() + seconds * 1e9;
    while (!job_task_cancelled(job) && (double)time_monotonic_ns() < until) thread_sleep_ms(10);
    return job_task_cancelled(job) ? 1 : 0;
}

typedef struct DeferRef {
    LuaEnvState *env;
    int fn_ref;
} DeferRef;

static void defer_on_exit(void *ctx, int code) {
    const DeferRef *d = (const DeferRef *)ctx;
    if (code == 0) lua_env_call_ref(d->env, d->fn_ref);
    lua_env_unref(d->env, d->fn_ref);
}

/**
 * @brief Implements mep.defer(seconds, fn): calls fn once, on the main thread, after `seconds` -- without blocking
 *        the editor (an in-process job that waits; mep.job_kill(id) cancels it before fn runs).
 * @param L Lua state; arg 1 is the delay in seconds, arg 2 the function.
 * @return Number of values pushed (1: the job id).
 */
int l_defer(lua_State *L) {
    const double requested = luaL_checknumber(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    const int fn_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    double *seconds = (double *)malloc(sizeof *seconds);
    DeferRef *d = (DeferRef *)malloc(sizeof *d);
    if (!seconds || !d) abort();
    *seconds = requested > 0.0 ? requested : 0.0;
    *d = (DeferRef){lua_env_from_state(L), fn_ref};
    const JobTask task = {defer_task_run, NULL, free, seconds};
    JobCallbacks cb;
    memset(&cb, 0, sizeof cb);
    cb.on_exit = defer_on_exit;
    cb.ctx = d;
    cb.ctx_free = free;
    lua_pushinteger(L, job_manager_spawn_task(task, &cb, "defer"));
    return 1;
}
