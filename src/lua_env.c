// The Lua state core behind LuaEnv (lua_env.h): state lifetime, chunk and
// file execution, registered-callback calls, and the frame hook list.

#include "lua_env.h"

#include "base/sort.h"
#include "base/thread.h"
#include "editor_notify.h"
#include "lua_bind_terminal.h"

#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const kLuaEnvEditorRegistryKey = "__mep_editor";
const char *const kLuaEnvRegistryKey = "__mep_luaenv";

void lua_env_init(LuaEnvState *env, struct EditorState *editor) {
    memset(env, 0, sizeof *env);
    env->editor = editor;
    strmap_init(&env->hook_stats, sizeof(LuaEnvHookStat));
    intmap_init(&env->hook_where, sizeof(Str));
    env->L = luaL_newstate();
    luaL_openlibs(env->L);
    lua_pushlightuserdata(env->L, editor);
    lua_setfield(env->L, LUA_REGISTRYINDEX, kLuaEnvEditorRegistryKey);
    lua_pushlightuserdata(env->L, env);
    lua_setfield(env->L, LUA_REGISTRYINDEX, kLuaEnvRegistryKey);
}

static void clear_hook_where(LuaEnvState *env) {
    for (size_t i = 0; i < intmap_len(&env->hook_where); i++) str_free((Str *)intmap_value_at(&env->hook_where, i));
    intmap_clear(&env->hook_where);
}

void lua_env_free(LuaEnvState *env) {
    if (env->L) lua_close(env->L);
    env->L = NULL;
    array_free(&env->frame_hook_refs);
    clear_hook_where(env);
    intmap_free(&env->hook_where);
    strmap_free(&env->hook_stats);
}

struct EditorState *lua_env_editor(struct lua_State *L) {
    lua_getfield(L, LUA_REGISTRYINDEX, kLuaEnvEditorRegistryKey);
    struct EditorState *editor = (struct EditorState *)lua_touserdata(L, -1);
    lua_pop(L, 1);
    return editor;
}

struct EditorState *lua_binding_editor(struct lua_State *L) { return lua_env_editor(L); }

LuaEnvState *lua_env_from_state(struct lua_State *L) {
    lua_getfield(L, LUA_REGISTRYINDEX, kLuaEnvRegistryKey);
    LuaEnvState *env = (LuaEnvState *)lua_touserdata(L, -1);
    lua_pop(L, 1);
    return env;
}

void lua_env_report_error(LuaEnvState *env) {
    const char *msg = lua_tostring(env->L, -1);
    if (env->editor) {
        Str text = str_from_cstr("Lua error: ");
        str_append_cstr(&text, msg ? msg : "?");
        editor_status_set(env->editor, sv_make(text.ptr, text.len));
        str_free(&text);
    }
    lua_pop(env->L, 1);
}

bool lua_env_do_string(LuaEnvState *env, const char *code) {
    if (luaL_dostring(env->L, code) != LUA_OK) {
        lua_env_report_error(env);
        return false;
    }
    return true;
}

bool lua_env_do_bytecode(LuaEnvState *env, const char *code, size_t len) {
    if (luaL_loadbufferx(env->L, code, len, "bytecode", "b") != LUA_OK || lua_pcall(env->L, 0, LUA_MULTRET, 0) != LUA_OK) {
        lua_env_report_error(env);
        return false;
    }
    return true;
}

bool lua_env_do_file(LuaEnvState *env, const char *path) {
    if (luaL_dofile(env->L, path) != LUA_OK) {
        lua_env_report_error(env);
        return false;
    }
    return true;
}

bool lua_env_ref_is_empty(int ref) { return ref == LUA_NOREF || ref == LUA_REFNIL || ref == 0; }

// The CallRefWith* family historically guarded only LUA_NOREF/LUA_REFNIL
// for the void-returning calls and also 0 for the value-returning ones;
// both guards are kept exactly as they were.
static bool no_ref(int ref) { return ref == LUA_NOREF || ref == LUA_REFNIL; }

static void push_view(lua_State *L, StrView v) { lua_pushlstring(L, v.ptr ? v.ptr : "", v.len); }

// Calls the function under `nargs` arguments; on error reports it and
// returns false.
static bool pcall_or_report(LuaEnvState *env, int nargs, int nresults) {
    if (lua_pcall(env->L, nargs, nresults, 0) != LUA_OK) {
        lua_env_report_error(env);
        return false;
    }
    return true;
}

bool lua_env_call_ref_for_handled(LuaEnvState *env, int ref) {
    if (lua_env_ref_is_empty(ref)) return true;
    lua_rawgeti(env->L, LUA_REGISTRYINDEX, ref);
    if (!pcall_or_report(env, 0, 1)) return true;
    const bool declined = lua_isboolean(env->L, -1) && !lua_toboolean(env->L, -1);
    lua_pop(env->L, 1);
    return !declined;
}

bool lua_env_call_write_hook(LuaEnvState *env, int ref) {
    lua_rawgeti(env->L, LUA_REGISTRYINDEX, ref);
    if (!pcall_or_report(env, 0, 1)) return false;
    const bool saved = !lua_isboolean(env->L, -1) || lua_toboolean(env->L, -1);
    lua_pop(env->L, 1);
    return saved;
}

void lua_env_call_ref(LuaEnvState *env, int ref) {
    // RefField hands back LUA_NOREF (-2) for an absent callback, and a
    // caller that only checked `ref != 0` would otherwise report "attempt
    // to call a nil value" for a sidebar row that simply has no on_click.
    // Nothing to call is not an error.
    if (lua_env_ref_is_empty(ref)) return;
    lua_rawgeti(env->L, LUA_REGISTRYINDEX, ref);
    pcall_or_report(env, 0, 0);
}

bool lua_env_call_ref_with_number(LuaEnvState *env, int ref, double arg, Str *out_error) {
    if (out_error != NULL) str_clear(out_error);
    if (no_ref(ref)) return false;
    lua_rawgeti(env->L, LUA_REGISTRYINDEX, ref);
    lua_pushnumber(env->L, arg);
    if (lua_pcall(env->L, 1, 0, 0) != LUA_OK) {
        const char *msg = lua_tostring(env->L, -1);
        if (out_error != NULL) str_set(out_error, sv_from_cstr(msg != NULL ? msg : "?"));
        lua_pop(env->L, 1);
        return false;
    }
    return true;
}

void lua_env_call_ref_with_string(LuaEnvState *env, int ref, StrView arg) {
    if (no_ref(ref)) return;
    lua_rawgeti(env->L, LUA_REGISTRYINDEX, ref);
    push_view(env->L, arg);
    pcall_or_report(env, 1, 0);
}

void lua_env_call_global_3_strings(LuaEnvState *env, const char *fn, StrView a, StrView b, StrView c) {
    lua_getglobal(env->L, fn);
    if (!lua_isfunction(env->L, -1)) {
        lua_pop(env->L, 1);
        return;
    }
    push_view(env->L, a);
    push_view(env->L, b);
    push_view(env->L, c);
    pcall_or_report(env, 3, 0);
}

void lua_env_call_ref_with_2_strings(LuaEnvState *env, int ref, StrView a, StrView b) {
    if (no_ref(ref)) return;
    lua_rawgeti(env->L, LUA_REGISTRYINDEX, ref);
    push_view(env->L, a);
    push_view(env->L, b);
    pcall_or_report(env, 2, 0);
}

void lua_env_call_ref_with_2_strings_and_bool(LuaEnvState *env, int ref, StrView a, StrView b, bool c) {
    if (no_ref(ref)) return;
    lua_rawgeti(env->L, LUA_REGISTRYINDEX, ref);
    push_view(env->L, a);
    push_view(env->L, b);
    lua_pushboolean(env->L, c ? 1 : 0);
    pcall_or_report(env, 3, 0);
}

bool lua_env_has_global_function(LuaEnvState *env, const char *fn) {
    lua_getglobal(env->L, fn);
    const bool is_fn = lua_isfunction(env->L, -1);
    lua_pop(env->L, 1);
    return is_fn;
}

void lua_env_call_global_2_strings(LuaEnvState *env, const char *fn, StrView a, StrView b) {
    lua_getglobal(env->L, fn);
    if (!lua_isfunction(env->L, -1)) {
        lua_pop(env->L, 1);
        return;
    }
    push_view(env->L, a);
    push_view(env->L, b);
    pcall_or_report(env, 2, 0);
}

void lua_env_call_ref_with_int(LuaEnvState *env, int ref, long long arg) {
    if (no_ref(ref)) return;
    lua_rawgeti(env->L, LUA_REGISTRYINDEX, ref);
    lua_pushinteger(env->L, (lua_Integer)arg);
    pcall_or_report(env, 1, 0);
}

void lua_env_call_ref_with_bool(LuaEnvState *env, int ref, bool arg) {
    if (no_ref(ref)) return;
    lua_rawgeti(env->L, LUA_REGISTRYINDEX, ref);
    lua_pushboolean(env->L, arg);
    pcall_or_report(env, 1, 0);
}

// Pushes the ref, `arg`, and calls for one result; false (stack clean) if
// there was nothing to call or the call failed.
static bool call_string_for_result(LuaEnvState *env, int ref, StrView arg) {
    if (lua_env_ref_is_empty(ref)) return false;
    lua_rawgeti(env->L, LUA_REGISTRYINDEX, ref);
    push_view(env->L, arg);
    return pcall_or_report(env, 1, 1);
}

bool lua_env_call_ref_with_string_for_strings(LuaEnvState *env, int ref, StrView arg, StrList *out) {
    if (!call_string_for_result(env, ref, arg)) return false;
    lua_State *L = env->L;
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return false;
    }
    lua_Integer n = (lua_Integer)lua_rawlen(L, -1);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, -1, i);
        if (lua_isstring(L, -1)) strlist_push_cstr(out, lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return true;
}

bool lua_env_call_ref_with_int_for_string(LuaEnvState *env, int ref, long long arg, Str *out) {
    if (lua_env_ref_is_empty(ref)) return false;
    lua_State *L = env->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
    lua_pushinteger(L, (lua_Integer)arg);
    if (!pcall_or_report(env, 1, 1)) return false;
    if (!lua_isstring(L, -1)) {
        lua_pop(L, 1);
        return false;
    }
    str_set(out, sv_from_cstr(lua_tostring(L, -1)));
    lua_pop(L, 1);
    return true;
}

// The string value of field `field` of the table on top of the stack, ""
// when absent or not a string; lua_tostring stops at an embedded NUL as
// the std::string(const char *) it replaced did.
static void push_string_field(lua_State *L, const char *field, StrList *out) {
    lua_getfield(L, -1, field);
    strlist_push_cstr(out, lua_isstring(L, -1) ? lua_tostring(L, -1) : "");
    lua_pop(L, 1);
}

static void set_string_field(lua_State *L, const char *field, Str *out) {
    lua_getfield(L, -1, field);
    str_set(out, sv_from_cstr(lua_isstring(L, -1) ? lua_tostring(L, -1) : ""));
    lua_pop(L, 1);
}

bool lua_env_call_ref_with_string_for_completion_items(LuaEnvState *env, int ref, StrView arg, StrList *texts,
                                                       StrList *kinds, StrList *details, StrList *docs) {
    if (!call_string_for_result(env, ref, arg)) return false;
    lua_State *L = env->L;
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return false;
    }
    lua_Integer n = (lua_Integer)lua_rawlen(L, -1);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, -1, i);
        if (lua_istable(L, -1)) {
            push_string_field(L, "text", texts);
            push_string_field(L, "kind", kinds);
            push_string_field(L, "detail", details);
            push_string_field(L, "doc", docs);
        } else if (lua_isstring(L, -1)) {
            strlist_push_cstr(texts, lua_tostring(L, -1));
            strlist_push_cstr(kinds, "");
            strlist_push_cstr(details, "");
            strlist_push_cstr(docs, "");
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return true;
}

bool lua_env_call_ref_with_string_for_detail_doc(LuaEnvState *env, int ref, StrView arg, Str *detail, Str *doc) {
    if (!call_string_for_result(env, ref, arg)) return false;
    lua_State *L = env->L;
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return false;
    }
    set_string_field(L, "detail", detail);
    set_string_field(L, "doc", doc);
    lua_pop(L, 1);
    return true;
}

static bool pop_bool_result(lua_State *L) {
    const bool result = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return result;
}

bool lua_env_call_ref_with_bool_for_bool(LuaEnvState *env, int ref, bool arg) {
    if (lua_env_ref_is_empty(ref)) return false;
    lua_rawgeti(env->L, LUA_REGISTRYINDEX, ref);
    lua_pushboolean(env->L, arg);
    if (!pcall_or_report(env, 1, 1)) return false;
    return pop_bool_result(env->L);
}

bool lua_env_call_ref_with_string_int_for_bool(LuaEnvState *env, int ref, StrView arg, long long index) {
    if (lua_env_ref_is_empty(ref)) return false;
    lua_rawgeti(env->L, LUA_REGISTRYINDEX, ref);
    push_view(env->L, arg);
    lua_pushinteger(env->L, (lua_Integer)index);
    if (!pcall_or_report(env, 2, 1)) return false;
    return pop_bool_result(env->L);
}

bool lua_env_call_ref_with_string_for_bool(LuaEnvState *env, int ref, StrView arg) {
    if (!call_string_for_result(env, ref, arg)) return false;
    return pop_bool_result(env->L);
}

void lua_env_unref(LuaEnvState *env, int ref) {
    if (!no_ref(ref)) luaL_unref(env->L, LUA_REGISTRYINDEX, ref);
}

bool lua_env_call_ref_for_widgets(LuaEnvState *env, int ref, StrList *texts, StrList *hls) {
    if (lua_env_ref_is_empty(ref)) return false;
    lua_State *L = env->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
    if (!pcall_or_report(env, 0, 1)) return false;
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return false;
    }
    lua_Integer n = (lua_Integer)lua_rawlen(L, -1);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, -1, i);
        if (lua_istable(L, -1)) {
            push_string_field(L, "text", texts);
            push_string_field(L, "hl", hls);
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return true;
}

void lua_env_register_frame_hook(LuaEnvState *env, int ref) { array_push(&env->frame_hook_refs, ref); }

// A hook that returns `true` is a one-shot state machine announcing it's
// done (e.g. mep.activity_todo_start_agent's "wait for the workspace to
// switch, then for the terminal to come up" pair); hooks returning nothing
// (the debounced buffer-changed/saved pollers) stay registered.
static bool call_frame_hook(LuaEnvState *env, int ref) {
    lua_rawgeti(env->L, LUA_REGISTRYINDEX, ref);
    if (!pcall_or_report(env, 0, 1)) return false;
    return pop_bool_result(env->L);
}

void lua_env_set_hook_profiling(LuaEnvState *env, bool on) {
    env->hook_profiling = on;
    strmap_clear(&env->hook_stats);
    clear_hook_where(env);
}

// Where a frame hook was defined, as "chunk:line". A hook that only wraps
// another function (mep.on_buffer_changed's per-hook poller -- every one
// of them is the same closure) is reported as the function it wraps: its
// upvalue `fn`.
static StrView hook_where(LuaEnvState *env, int ref) {
    const Str *cached = (const Str *)intmap_get(&env->hook_where, (uint64_t)(int64_t)ref);
    if (cached) return sv_make(cached->ptr, cached->len);
    lua_State *L = env->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
    for (int i = 1;; i++) {
        const char *name = lua_getupvalue(L, -1, i);
        if (!name) break;
        if (strcmp(name, "fn") == 0 && lua_isfunction(L, -1)) {
            lua_remove(L, -2);  // keep the wrapped function in the hook's place
            break;
        }
        lua_pop(L, 1);
    }
    lua_Debug ar;
    memset(&ar, 0, sizeof ar);
    lua_getinfo(L, ">S", &ar);  // pops the function
    // A builtin chunk's name is its opening text; keep it short but telling.
    Str where = STR_INIT;
    const size_t src_len = strlen(ar.short_src);
    if (src_len > 48) {
        str_append_n(&where, ar.short_src, 48);
        str_append_cstr(&where, "...");
    } else {
        str_append_n(&where, ar.short_src, src_len);
    }
    str_appendf(&where, ":%d", ar.linedefined);
    Str *slot = (Str *)intmap_put(&env->hook_where, (uint64_t)(int64_t)ref, NULL);
    str_free(slot);
    *slot = where;
    return sv_make(slot->ptr, slot->len);
}

static void forget_hook_where(LuaEnvState *env, int ref) {
    Str old;
    if (intmap_remove(&env->hook_where, (uint64_t)(int64_t)ref, &old)) str_free(&old);
}

void lua_env_run_frame_hooks(LuaEnvState *env) {
    // Index-based and bounded to this frame's starting count, re-reading
    // frame_hook_refs fresh each iteration: a hook can itself call
    // mep.on_frame (chaining a second wait-state), which pushes onto this
    // same array and may reallocate it. Newly registered hooks stay for
    // next frame's pass.
    size_t count = env->frame_hook_refs.len;
    size_t write = 0;
    for (size_t i = 0; i < count; i++) {
        int ref = env->frame_hook_refs.items[i];
        bool done;
        if (env->hook_profiling) {
            // Copied: the call below may profile-reset hook_where.
            Str where = str_from(hook_where(env, ref));
            const int64_t t0 = time_monotonic_ns();
            done = call_frame_hook(env, ref);
            const double ms = (double)(time_monotonic_ns() - t0) / 1e6;
            LuaEnvHookStat *s = (LuaEnvHookStat *)strmap_put(&env->hook_stats, sv_make(where.ptr, where.len), NULL);
            s->calls++;
            s->total_ms += ms;
            if (ms > s->max_ms) s->max_ms = ms;
            str_free(&where);
        } else {
            done = call_frame_hook(env, ref);
        }
        if (done) {
            forget_hook_where(env, ref);  // (the ref number is reused for the next hook registered)
            luaL_unref(env->L, LUA_REGISTRYINDEX, ref);
        } else {
            env->frame_hook_refs.items[write++] = ref;
        }
    }
    for (size_t i = count; i < env->frame_hook_refs.len; i++) env->frame_hook_refs.items[write++] = env->frame_hook_refs.items[i];
    env->frame_hook_refs.len = write;
}

void lua_env_org_todo_keywords(struct lua_State *L, StrList *out) {
    lua_getglobal(L, "mep");
    if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "org_todo_keywords");
        if (lua_istable(L, -1)) {
            lua_Integer n = (lua_Integer)lua_rawlen(L, -1);
            for (lua_Integer i = 1; i <= n; i++) {
                lua_rawgeti(L, -1, i);
                if (lua_isstring(L, -1)) strlist_push_cstr(out, lua_tostring(L, -1));
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
}

typedef union LuaEnvBoxHeader {
    LuaEnvBoxFree free_fn;
    max_align_t align;
} LuaEnvBoxHeader;

static LuaEnvBoxHeader *box_header(void *payload) { return (LuaEnvBoxHeader *)payload - 1; }

static int box_gc(lua_State *L) {
    LuaEnvBoxHeader *header = (LuaEnvBoxHeader *)lua_touserdata(L, 1);
    if (header && header->free_fn) {
        LuaEnvBoxFree free_fn = header->free_fn;
        header->free_fn = NULL;
        free_fn(header + 1);
    }
    return 0;
}

void *lua_env_box_new(struct lua_State *L, size_t size, LuaEnvBoxFree free_fn) {
    LuaEnvBoxHeader *header = (LuaEnvBoxHeader *)lua_newuserdatauv(L, sizeof(LuaEnvBoxHeader) + size, 0);
    memset(header, 0, sizeof(LuaEnvBoxHeader) + size);
    header->free_fn = free_fn;
    if (luaL_newmetatable(L, "mep.box")) {
        lua_pushcfunction(L, box_gc);
        lua_setfield(L, -2, "__gc");
    }
    lua_setmetatable(L, -2);
    return header + 1;
}

void lua_env_box_free(void *payload) {
    LuaEnvBoxHeader *header = box_header(payload);
    if (!header->free_fn) return;
    LuaEnvBoxFree free_fn = header->free_fn;
    header->free_fn = NULL;
    free_fn(payload);
}
