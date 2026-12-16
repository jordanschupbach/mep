// Demonstrates the per-frame cost of mep's mep.on_frame hook mechanism
// (lua_env_run_frame_hooks, lua_env.c) at increasing hook counts -- the
// shape of the bug fixed alongside this benchmark: every mep.on_frame(fn)
// call used to register a permanent per-frame Lua call with no way to
// ever unregister it, so a repeatable user action (starting an AI agent
// from the Todo panel, kBuiltinActivityBar's mep.activity_todo_start_agent)
// silently left two more closures being invoked on literally every frame
// for the rest of the process, once their one-shot job was done. Over a
// long session of repeatedly using that feature, this is exactly the
// kind of cumulative, easy-to-miss slowdown that shows up as "the editor
// feels clunkier than it used to" rather than any single obviously-slow
// operation.
//
// Mirrors LuaEnv::RunFrameHooks's exact call shape (lua_rawgeti +
// lua_pcall(0, 1, 0), a truthy return value drops the hook) directly
// against a bare lua_State rather than the real LuaEnv/Editor: linking
// the editor here would pull in the whole gfx-backed application for no
// benefit, since what's actually being measured is the Lua call boundary
// itself (the cost driver), not any editor-specific behavior.

#include "bench_util.h"

#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"

#include <stdio.h>

typedef ARRAY(int) HookRefs;

// One frame's worth of hook dispatch -- see lua_env_run_frame_hooks's own
// comment (lua_env.c) for why this is index-based rather than a
// range-for: a hook re-entrantly registering a new one (mep.on_frame
// chaining, the real leak's own shape) push_back's into `refs` mid-loop,
// which a cached iterator/pointer wouldn't survive.
static void run_frame_hooks(lua_State *L, HookRefs *refs) {
    size_t count = refs->len;
    size_t write = 0;
    for (size_t i = 0; i < count; i++) {
        int ref = refs->items[i];
        lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
        lua_pcall(L, 0, 1, 0);
        bool done = lua_toboolean(L, -1);
        lua_pop(L, 1);
        if (done) {
            luaL_unref(L, LUA_REGISTRYINDEX, ref);
        } else {
            refs->items[write++] = ref;
        }
    }
    for (size_t i = count; i < refs->len; i++) refs->items[write++] = refs->items[i];
    refs->len = write;
}

static int register_hook(lua_State *L, const char *src) {
    luaL_loadstring(L, src);
    lua_pcall(L, 0, 1, 0);  // the chunk itself returns the closure
    return luaL_ref(L, LUA_REGISTRYINDEX);
}

static void record(const BenchSession *session, const char *prefix, int hooks, int n, double ms) {
    char scenario[80];
    snprintf(scenario, sizeof scenario, "%s%d", prefix, hooks);
    bench_record(session, session->binary, "", (BenchResult){.scenario = scenario, .n = n, .ms = ms});
}

static void benchmark_hooks(BenchSession *session, bool one_shot) {
    const int counts[] = {10, 100, 1000, 5000};
    const char *source = one_shot ? "return function() return true end" : "return function() return false end";
    const char *prefix = one_shot ? "one_shot_self_removing_hooks_x" : "steady_state_permanent_noop_hooks_x";
    int frames = one_shot ? 1 : 200;
    for (size_t i = 0; i < sizeof counts / sizeof counts[0]; i++) {
        int n = counts[i];
        lua_State *L = luaL_newstate();
        luaL_openlibs(L);
        HookRefs refs = ARRAY_INIT;
        array_reserve(&refs, (size_t)n);
        for (int j = 0; j < n; j++) array_push(&refs, register_hook(L, source));

        int64_t start = time_monotonic_ns();
        for (int frame = 0; frame < frames; frame++) run_frame_hooks(L, &refs);
        record(session, prefix, n, one_shot ? n : frames, bench_elapsed_ms(start));

        if (one_shot) {
            start = time_monotonic_ns();
            run_frame_hooks(L, &refs);
            record(session, "post_removal_empty_pass_after_x", n, 1, bench_elapsed_ms(start));
        }
        array_free(&refs);
        lua_close(L);
    }
}

static void steady_state(void *context) {
    benchmark_hooks(context, false);
}

static void one_shot(void *context) {
    benchmark_hooks(context, true);
}

int main(int argc, char **argv) {
    BenchSession session;
    bench_session_init(&session, argc, argv, "lua_frame_hook_bench");
    bench_add(&session, "luahook/steady_state_noop", steady_state, &session);
    bench_add(&session, "luahook/one_shot_self_removing", one_shot, &session);
    int status = bench_run(&session);
    bench_session_free(&session);
    return status;
}
