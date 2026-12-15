// mep.* bindings about the running process and its jobs: frame hooks and
// their profile, the platform, CPU count and clock, where bundled help and
// helper tools are installed, the native file dialog, microphone recording
// and PTY-backed terminal jobs.

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L  // sysconf
#endif

#include "lua_bind_runtime.h"

#include "audio_capture.h"
#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/str.h"
#include "base/thread.h"
#include "file_dialog.h"
#include "frame_activity.h"
#include "job.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>  // _NSGetExecutablePath, the readlink(/proc/self/exe) equivalent
#endif

// mep.platform() -> "linux"/"macos"/"windows"/"wasm" (Phase 13 URL open).
int l_platform(lua_State *L) {
#if defined(__EMSCRIPTEN__)
    lua_pushstring(L, "wasm");
#elif defined(__APPLE__)
    lua_pushstring(L, "macos");
#elif defined(_WIN32)
    lua_pushstring(L, "windows");
#else
    lua_pushstring(L, "linux");
#endif
    return 1;
}

// mep.on_frame(fn): fn runs once per frame -- the polling-based building
// block for debounced buffer-changed/buffer-saved consumers (see
// LuaEnv::RunFrameHooks in lua_env.h for why this is polling, not a
// synchronous edit-time callback).
int l_on_frame(lua_State *L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    lua_env_register_frame_hook(lua_env_from_state(L), ref);
    return 0;
}

// std::thread::hardware_concurrency(): the online processors, 0 when unknown.
static long hardware_threads(void) {
#if defined(_WIN32)
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return (long)info.dwNumberOfProcessors;
#else
    const long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? n : 0;
#endif
}

// mep.cpu_count(): the machine's hardware threads (at least 1), for sizing
// how many background jobs a feature runs at once (kBuiltinOrgLatex's
// TeX compile cap).
/**
 * @brief Implements mep.cpu_count(): the number of hardware threads, at least 1.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_cpu_count(lua_State *L) {
    const long n = hardware_threads();
    lua_pushinteger(L, n > 1 ? (lua_Integer)n : 1);
    return 1;
}

// mep.clock(): a monotonic clock in seconds, read when called. mep.now()
// is the frame's own timestamp (fixed for the whole frame), so it cannot
// time anything that runs inside one; this is what a benchmark or a
// profiling script measures a call with.
/**
 * @brief Implements mep.clock(): monotonic seconds, read at the call (unlike mep.now(), which is fixed per frame).
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_clock(lua_State *L) {
    lua_pushnumber(L, (double)time_monotonic_ns() / 1e9);
    return 1;
}

// mep.hook_profile(on): start (true; resets) or stop timing every frame hook.
// mep.hook_stats() -> array of {where=, calls=, total_ms=, max_ms=}, the
// costliest first (LuaEnv::HookWhere says what `where` names).
int l_hook_profile(lua_State *L) {
    lua_env_set_hook_profiling(lua_env_from_state(L), lua_toboolean(L, 1) != 0);
    return 0;
}

int l_hook_stats(lua_State *L) {
    const LuaEnvState *env = lua_env_from_state(L);
    const size_t count = strmap_len(&env->hook_stats);
    size_t *rows = (size_t *)xmalloc((count + 1) * sizeof *rows);
    for (size_t i = 0; i < count; i++) {
        // Insertion sort, stable: what std::sort did for the dozen or so rows there are.
        const double total = ((const LuaEnvHookStat *)strmap_value_at(&env->hook_stats, i))->total_ms;
        size_t j = i;
        while (j > 0 && ((const LuaEnvHookStat *)strmap_value_at(&env->hook_stats, rows[j - 1]))->total_ms < total) {
            rows[j] = rows[j - 1];
            j--;
        }
        rows[j] = i;
    }
    lua_createtable(L, (int)count, 0);
    for (size_t i = 0; i < count; i++) {
        const StrView where = strmap_key_at(&env->hook_stats, rows[i]);
        const LuaEnvHookStat *stat = (const LuaEnvHookStat *)strmap_value_at(&env->hook_stats, rows[i]);
        lua_createtable(L, 0, 4);
        lua_pushlstring(L, where.ptr, where.len);
        lua_setfield(L, -2, "where");
        lua_pushinteger(L, (lua_Integer)stat->calls);
        lua_setfield(L, -2, "calls");
        lua_pushnumber(L, stat->total_ms);
        lua_setfield(L, -2, "total_ms");
        lua_pushnumber(L, stat->max_ms);
        lua_setfield(L, -2, "max_ms");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    free(rows);
    return 1;
}

// --- Bundled help and tools ---------------------------------------------------

#if !defined(__EMSCRIPTEN__) && (defined(__linux__) || defined(__APPLE__) || defined(_WIN32))
#define MEP_RUNTIME_SELF_PATH 1
// The running executable's own path -- /proc/self/exe on Linux,
// _NSGetExecutablePath on macOS, GetModuleFileNameW on Windows -- or empty
// if the platform couldn't say. Resolved from the process itself rather
// than the CWD, which follows the active workspace.
static Str runtime_self_exe_path(void) {
    Str out = STR_INIT;
#if defined(_WIN32)
    wchar_t *wide = (wchar_t *)xcalloc(32768, sizeof *wide);
    const DWORD wlen = GetModuleFileNameW(NULL, wide, 32768);
    if (wlen > 0 && wlen < 32768) {
        // std::filesystem::path::string(): the narrow (ANSI code page) spelling.
        const int n = WideCharToMultiByte(CP_ACP, 0, wide, (int)wlen, NULL, 0, NULL, NULL);
        if (n > 0) {
            char *narrow = (char *)xmalloc((size_t)n);
            WideCharToMultiByte(CP_ACP, 0, wide, (int)wlen, narrow, n, NULL, NULL);
            str_append_n(&out, narrow, (size_t)n);
            free(narrow);
        }
    }
    free(wide);
#elif defined(__linux__)
    char exe_path[4096];
    const ssize_t len = readlink("/proc/self/exe", exe_path, sizeof exe_path - 1);
    if (len > 0) str_append_n(&out, exe_path, (size_t)len);
#else
    char exe_path[4096];
    uint32_t exe_size = (uint32_t)sizeof exe_path;
    if (_NSGetExecutablePath(exe_path, &exe_size) == 0) str_append_cstr(&out, exe_path);
#endif
    return out;
}

// std::filesystem's `dir / name`: the preferred separator (a backslash on
// Windows) between them unless `dir` already ends in one.
static Str runtime_path_append(StrView dir, StrView name) {
#if defined(_WIN32)
    if (path_is_absolute(name) || dir.len == 0) return str_from(name);
    Str out = str_from(dir);
    if (dir.ptr[dir.len - 1] != '/' && dir.ptr[dir.len - 1] != '\\') str_push(&out, '\\');
    str_append(&out, name);
    return out;
#else
    return path_join(dir, name);
#endif
}
#endif

#if !defined(__EMSCRIPTEN__)
// Whether `dir` holds the rendered help (its intro.html is a regular file).
static bool is_help_root(StrView dir) {
    Str intro = path_join(dir, SV_LIT("intro.html"));
#if defined(_WIN32)
    str_free(&intro);
    intro = runtime_path_append(dir, SV_LIT("intro.html"));
#endif
    const bool ok = fs_is_file(str_cstr(&intro));
    str_free(&intro);
    return ok;
}
#endif

// mep.bundled_help_root(): the installed rendered help directory. Project-local
// help/ remains supported by kBuiltinHelp, but normal projects should not
// make the built-in Help command appear to do nothing just because they do
// not carry a copy of the documentation.
int l_bundled_help_root(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
#if defined(MEP_RUNTIME_SELF_PATH)
    // A packaged native binary lives in <prefix>/bin; its data is installed
    // in <prefix>/share/mep/help. Resolve the executable's own path rather
    // than relying on the process CWD, which follows the active workspace.
    Str exe = runtime_self_exe_path();
    if (exe.len) {
        const StrView prefix = path_dirname(path_dirname(str_view(&exe)));
        Str installed = runtime_path_append(prefix, SV_LIT("share/mep/help"));
        str_free(&exe);
        if (is_help_root(str_view(&installed))) {
            lua_pushstring(L, str_cstr(&installed));
            str_free(&installed);
            return 1;
        }
        str_free(&installed);
    }
    str_free(&exe);
#endif

#if defined(MEP_SOURCE_HELP_DIR)
    if (is_help_root(SV_LIT(MEP_SOURCE_HELP_DIR))) {
        lua_pushstring(L, MEP_SOURCE_HELP_DIR);
        return 1;
    }
#endif
#endif
    lua_pushliteral(L, "");
    return 1;
}

// mep.bundled_tool(name): the absolute path of a helper binary that ships
// beside `mep` itself (today: `mep-org-lsp`, spawned by kBuiltinLsp's
// `org_ls` registry entry), or the bare name when there is none there.
//
// Resolved through /proc/self/exe rather than the process CWD for the
// same reason mep.bundled_help_root is: the CWD follows the active
// workspace, so a relative guess would break the moment a user switches
// workspace. The bare-name fallback is not a failure path -- it lets a
// system-installed or hand-built server on PATH win when mep itself was
// run out of a directory that has no copy of it, which is exactly what
// every other entry in mep.lsp_servers already relies on.
/**
 * @brief Implements mep.bundled_tool(name): resolves a helper binary installed beside the running `mep`.
 * @param L Lua state; arg 1 is the helper's file name, e.g. "mep-org-lsp".
 * @return Number of values pushed (1: the absolute path if that file exists beside `mep`, else `name` unchanged).
 */
int l_bundled_tool(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
#if defined(MEP_RUNTIME_SELF_PATH)
    Str exe = runtime_self_exe_path();
    if (exe.len) {
        Str sibling = runtime_path_append(path_dirname(str_view(&exe)), sv_from_cstr(name));
        str_free(&exe);
#if defined(_WIN32)
        if (path_extension(path_basename(str_view(&sibling))).len == 0) str_append_cstr(&sibling, ".exe");
#endif
        if (fs_is_file(str_cstr(&sibling))) {
            lua_pushstring(L, str_cstr(&sibling));
            str_free(&sibling);
            return 1;
        }
        str_free(&sibling);
    }
    str_free(&exe);
#endif
    lua_pushstring(L, name);
    return 1;
}

/**
 * @brief Implements mep.native_file_dialog([dir]): the platform's own modal "open file" dialog (file_dialog.h).
 * @param L Lua state; optional arg 1 is the directory it opens in.
 * @return Number of values pushed (1: the chosen path, or nil when cancelled or when there is no native dialog;
 *         2nd: false when this platform has none, so the caller can fall back to mep's own picker).
 */
int l_native_file_dialog(lua_State *L) {
    if (!file_dialog_available()) {
        lua_pushnil(L);
        lua_pushboolean(L, 0);
        return 2;
    }
    const char *start = luaL_optstring(L, 1, "");
    Str path = STR_INIT;
    file_dialog_open(sv_from_cstr(start), &path);
    if (path.len == 0) lua_pushnil(L);
    else lua_pushstring(L, str_cstr(&path));
    str_free(&path);
    lua_pushboolean(L, 1);
    return 2;
}

// --- Microphone recording -----------------------------------------------------

// Reads a function-valued field of the table at `tbl_idx` into the
// registry, or LUA_NOREF when it is absent or not a function.
static int runtime_ref_field(lua_State *L, int tbl_idx, const char *field) {
    lua_getfield(L, tbl_idx, field);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        return LUA_NOREF;
    }
    return luaL_ref(L, LUA_REGISTRYINDEX);
}

typedef struct AudioRecordArgs {
    Str dir, prefix;
} AudioRecordArgs;

static void audio_record_args_free(void *payload) {
    AudioRecordArgs *args = (AudioRecordArgs *)payload;
    str_free(&args->dir);
    str_free(&args->prefix);
}

typedef struct AudioRecordTask {
    Str dir, prefix;
    double chunk_seconds;
    int out_rate;
    MepJob *job;
} AudioRecordTask;

// Emits "<tag>\t<text>" (newlines in `text` flattened) and wakes the main
// loop so it is delivered promptly.
static void audio_record_send(MepJob *job, const char *tag, const char *text) {
    Str line = str_from_cstr(tag);
    str_push(&line, '\t');
    const size_t start = line.len;
    str_append_cstr(&line, text);
    for (size_t i = start; i < line.len; i++)
        if (line.ptr[i] == '\n' || line.ptr[i] == '\r') line.ptr[i] = ' ';
    job_task_emit(job, str_view(&line));
    str_free(&line);
    activity_wake_main_loop();
}

static void audio_record_on_segment(void *ctx, const char *path) {
    audio_record_send(((AudioRecordTask *)ctx)->job, "chunk", path);
}

static void audio_record_on_warning(void *ctx, const char *message) {
    audio_record_send(((AudioRecordTask *)ctx)->job, "warn", message);
}

static bool audio_record_cancelled(void *ctx) { return job_task_cancelled(((AudioRecordTask *)ctx)->job); }

// The task speaks the job's line protocol: "chunk\t<path>", "warn\t<msg>",
// "error\t<msg>", one event per line.
static int audio_record_run(void *ctx, MepJob *job) {
    AudioRecordTask *task = (AudioRecordTask *)ctx;
    task->job = job;
    const AudioSegmentOptions options = {str_cstr(&task->dir), str_cstr(&task->prefix), task->chunk_seconds,
                                         task->out_rate, 0.1};
    const AudioRecordEvents events = {audio_record_on_segment, audio_record_on_warning, audio_record_cancelled, task};
    Str error = STR_INIT;
    const int rc = audio_record_segments(&options, &events, &error);
    if (rc != 0) audio_record_send(job, "error", error.len ? str_cstr(&error) : "audio capture failed");
    str_free(&error);
    return rc;
}

static void audio_record_task_free(void *ctx) {
    AudioRecordTask *task = (AudioRecordTask *)ctx;
    str_free(&task->dir);
    str_free(&task->prefix);
    free(task);
}

typedef struct AudioRecordRefs {
    LuaEnvState *env;
    int on_chunk, on_warn, on_error, on_exit;
    // A stopped recording is a killed job (the manager reports -1), so the
    // exit code Lua sees comes from whether an "error" line arrived.
    bool failed;
} AudioRecordRefs;

static void audio_record_on_line(void *ctx, StrView line) {
    AudioRecordRefs *refs = (AudioRecordRefs *)ctx;
    const size_t tab = sv_find_char(line, '\t', 0);
    if (tab == SV_NPOS) return;
    const StrView tag = sv_make(line.ptr, tab), payload = sv_make(line.ptr + tab + 1, line.len - tab - 1);
    if (sv_eq(tag, SV_LIT("error"))) refs->failed = true;
    const int ref = sv_eq(tag, SV_LIT("chunk"))   ? refs->on_chunk
                    : sv_eq(tag, SV_LIT("warn"))  ? refs->on_warn
                    : sv_eq(tag, SV_LIT("error")) ? refs->on_error
                                                  : LUA_NOREF;
    if (ref != LUA_NOREF) lua_env_call_ref_with_string(refs->env, ref, payload);
}

static void audio_record_on_exit(void *ctx, int code) {
    AudioRecordRefs *refs = (AudioRecordRefs *)ctx;
    if (refs->on_exit != LUA_NOREF)
        lua_env_call_ref_with_int(refs->env, refs->on_exit, refs->failed ? (code > 0 ? code : 1) : 0);
    const int all[4] = {refs->on_chunk, refs->on_warn, refs->on_error, refs->on_exit};
    for (int i = 0; i < 4; i++)
        if (all[i] != LUA_NOREF) lua_env_unref(refs->env, all[i]);
}

// mep.audio_record_start{dir=, prefix=, chunk_seconds=, sample_rate=,
//                        on_chunk=fn(path), on_warn=fn(msg),
//                        on_error=fn(msg), on_exit=fn(code)} -> id
// In-house microphone recording (audio_capture.h): 16-bit mono WAV
// segments of chunk_seconds each (default 4) at sample_rate (default
// 16000), written as <dir>/<prefix>_000.wav, _001.wav, ... -- each handed
// to on_chunk once complete. Runs as an in-process job, so `id` is a job
// id: mep.audio_record_stop(id) (= mep.job_kill) ends it, after which the
// final partial segment still arrives through on_chunk and on_exit(0)
// follows. A failure (no device, microphone access refused, write error)
// calls on_error(msg) and then on_exit with a non-zero code.
/**
 * @brief Implements mep.audio_record_start(opts): starts in-house microphone recording into WAV segments.
 * @param L Lua state; arg 1 is the options table.
 * @return Number of values pushed (1: the recording's job id).
 */
int l_audio_record_start(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    // The strings live in a Lua-owned box: a field's __index may raise.
    AudioRecordArgs *args = (AudioRecordArgs *)lua_env_box_new(L, sizeof(AudioRecordArgs), audio_record_args_free);
    str_set(&args->prefix, SV_LIT("chunk"));
    double chunk_seconds = 4.0;
    int out_rate = 16000;
    lua_getfield(L, 1, "dir");
    if (lua_isstring(L, -1)) str_set(&args->dir, sv_from_cstr(lua_tostring(L, -1)));
    lua_pop(L, 1);
    lua_getfield(L, 1, "prefix");
    if (lua_isstring(L, -1)) str_set(&args->prefix, sv_from_cstr(lua_tostring(L, -1)));
    lua_pop(L, 1);
    lua_getfield(L, 1, "chunk_seconds");
    if (lua_isnumber(L, -1)) chunk_seconds = (double)lua_tonumber(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, 1, "sample_rate");
    if (lua_isnumber(L, -1)) out_rate = (int)lua_tointeger(L, -1);
    lua_pop(L, 1);
    if (args->dir.len == 0) return luaL_error(L, "mep.audio_record_start: `dir` is required");
    if (chunk_seconds < 0.5) chunk_seconds = 0.5;
    if (out_rate < 8000 || out_rate > 192000) out_rate = 16000;
    const int on_chunk = runtime_ref_field(L, 1, "on_chunk");
    const int on_warn = runtime_ref_field(L, 1, "on_warn");
    const int on_error = runtime_ref_field(L, 1, "on_error");
    const int on_exit = runtime_ref_field(L, 1, "on_exit");

    AudioRecordTask *task = (AudioRecordTask *)xcalloc(1, sizeof *task);
    task->dir = str_from(str_view(&args->dir));
    task->prefix = str_from(str_view(&args->prefix));
    task->chunk_seconds = chunk_seconds;
    task->out_rate = out_rate;
    lua_env_box_free(args);
    AudioRecordRefs *refs = (AudioRecordRefs *)xcalloc(1, sizeof *refs);
    refs->env = lua_env_from_state(L);
    refs->on_chunk = on_chunk;
    refs->on_warn = on_warn;
    refs->on_error = on_error;
    refs->on_exit = on_exit;
    JobCallbacks cb;
    memset(&cb, 0, sizeof cb);
    cb.on_stdout = audio_record_on_line;
    cb.on_exit = audio_record_on_exit;
    cb.ctx = refs;
    cb.ctx_free = free;
    const JobTask job_task = {audio_record_run, NULL, audio_record_task_free, task};
    lua_pushinteger(L, job_manager_spawn_task(job_task, &cb, "audio capture"));
    return 1;
}

/**
 * @brief Implements mep.audio_record_stop(id): ends an mep.audio_record_start recording (its final segment and on_exit still follow).
 * @param L Lua state; arg 1 is the recording's id.
 * @return Number of values pushed (0).
 */
int l_audio_record_stop(lua_State *L) {
    job_manager_kill((int)luaL_checkinteger(L, 1));
    return 0;
}

// --- PTY terminals ------------------------------------------------------------

typedef struct TermStartArgs {
    StrList argv;
    Str cwd;
} TermStartArgs;

static void term_start_args_free(void *payload) {
    TermStartArgs *args = (TermStartArgs *)payload;
    strlist_free(&args->argv);
    str_free(&args->cwd);
}

typedef struct TermRefs {
    LuaEnvState *env;
    int on_stdout_raw, on_exit;
} TermRefs;

static void term_on_raw(void *ctx, StrView chunk) {
    const TermRefs *refs = (const TermRefs *)ctx;
    lua_env_call_ref_with_string(refs->env, refs->on_stdout_raw, chunk);
}

static void term_on_exit(void *ctx, int code) {
    const TermRefs *refs = (const TermRefs *)ctx;
    if (refs->on_exit != LUA_NOREF) lua_env_call_ref_with_int(refs->env, refs->on_exit, code);
    if (refs->on_stdout_raw != LUA_NOREF) lua_env_unref(refs->env, refs->on_stdout_raw);
    if (refs->on_exit != LUA_NOREF) lua_env_unref(refs->env, refs->on_exit);
}

// mep.term_start(argv, opts) -> job id. Like mep.job_start, but spawns
// against a real PTY (Part VI Phase 27) instead of plain pipes -- opts
// may set `cwd`, `on_stdout_raw`, `on_exit`, same shape as job_start's
// opts otherwise.
/**
 * @brief Implements mep.term_start(argv, opts): spawns a subprocess against a real PTY (raw stdout only, no separate stderr stream) instead of plain pipes.
 * @param L Lua state; arg 1 is an array of argv strings, optional arg 2 a table with cwd/on_stdout_raw/on_exit.
 * @return Number of values pushed (1: the new job's id).
 */
int l_term_start(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    const lua_Integer n = (lua_Integer)lua_rawlen(L, 1);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        luaL_checkstring(L, -1);
        lua_pop(L, 1);
    }
    const bool has_opts = lua_gettop(L) >= 2 && lua_istable(L, 2);
    TermStartArgs *args = (TermStartArgs *)lua_env_box_new(L, sizeof(TermStartArgs), term_start_args_free);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        strlist_push_cstr(&args->argv, lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    int on_stdout_raw = LUA_NOREF, on_exit = LUA_NOREF;
    if (has_opts) {
        lua_getfield(L, 2, "cwd");
        if (lua_isstring(L, -1)) str_set(&args->cwd, sv_from_cstr(lua_tostring(L, -1)));
        lua_pop(L, 1);
        on_stdout_raw = runtime_ref_field(L, 2, "on_stdout_raw");
        on_exit = runtime_ref_field(L, 2, "on_exit");
    }
    TermRefs *refs = (TermRefs *)xcalloc(1, sizeof *refs);
    refs->env = lua_env_from_state(L);
    refs->on_stdout_raw = on_stdout_raw;
    refs->on_exit = on_exit;
    JobCallbacks cb;
    memset(&cb, 0, sizeof cb);
    if (on_stdout_raw != LUA_NOREF) cb.on_stdout_raw = term_on_raw;
    cb.on_exit = term_on_exit;
    cb.ctx = refs;
    cb.ctx_free = free;
    const char **argv = (const char **)xmalloc((args->argv.len + 1) * sizeof *argv);
    for (size_t i = 0; i < args->argv.len; i++) argv[i] = str_cstr(&args->argv.items[i]);
    const int id = job_manager_spawn(argv, args->argv.len, str_cstr(&args->cwd), &cb, true, NULL, 0, false);
    free(argv);
    lua_env_box_free(args);
    lua_pushinteger(L, id);
    return 1;
}

/**
 * @brief Implements mep.term_resize(id, cols, rows): resizes a PTY-backed job's terminal dimensions.
 * @param L Lua state; arg 1 is the job id, arg 2 the column count, arg 3 the row count.
 * @return Number of values pushed (0).
 */
int l_term_resize(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    int cols = (int)luaL_checkinteger(L, 2);
    int rows = (int)luaL_checkinteger(L, 3);
    job_manager_resize_pty(id, cols, rows);
    return 0;
}
