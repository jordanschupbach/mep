#ifndef MEP_LUA_ENV_H
#define MEP_LUA_ENV_H

// The embedded Lua state behind the `mep.*` API: creating and closing it,
// running chunks and files, calling registered callbacks (luaL_ref
// references) with the argument shapes the editor needs, and the per-frame
// hook list (mep.on_frame). Errors from Lua code are reported through the
// editor's status line ("Lua error: ...") rather than propagated.
//
// The bindings themselves are registered by lua_bind_register()
// (lua_bind_register.c, over the lua_bind_<area>.c files).

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"

#include <stdbool.h>

struct lua_State;
struct EditorState;

typedef struct LuaEnvHookStat {
    long long calls;
    double total_ms;
    double max_ms;
} LuaEnvHookStat;

typedef ARRAY(int) LuaEnvRefArray;

typedef struct LuaEnvState {
    struct lua_State *L;
    struct EditorState *editor;
    // mep.on_frame hooks, in registration order.
    LuaEnvRefArray frame_hook_refs;
    // mep.hook_profile: per-"chunk:line" timing (LuaEnvHookStat values) and
    // the cached location of each hook ref (Str values).
    bool hook_profiling;
    StrMap hook_stats;
    IntMap hook_where;
} LuaEnvState;

// Registry keys holding the EditorState and LuaEnvState pointers.
extern const char *const kLuaEnvEditorRegistryKey;
extern const char *const kLuaEnvRegistryKey;

// Creates the Lua state, opens the standard libraries and stores `editor`
// and `env` in the registry. Does not register any binding.
void lua_env_init(LuaEnvState *env, struct EditorState *editor);
// Closes the Lua state and frees the hook bookkeeping.
void lua_env_free(LuaEnvState *env);

// The EditorState / LuaEnvState a binding's lua_State belongs to.
struct EditorState *lua_env_editor(struct lua_State *L);
LuaEnvState *lua_env_from_state(struct lua_State *L);

// Pops the error message on top of the stack and shows it as
// "Lua error: <msg>" in the editor's status line (when there is an editor).
void lua_env_report_error(LuaEnvState *env);

bool lua_env_do_string(LuaEnvState *env, const char *code);
/** @brief lua_env_do_string for a chunk already compiled by lua_dump. */
bool lua_env_do_bytecode(LuaEnvState *env, const char *code, size_t len);
bool lua_env_do_file(LuaEnvState *env, const char *path);

// True when `ref` names nothing to call (LUA_NOREF, LUA_REFNIL or 0).
bool lua_env_ref_is_empty(int ref);

void lua_env_call_ref(LuaEnvState *env, int ref);
bool lua_env_call_write_hook(LuaEnvState *env, int ref);
bool lua_env_call_ref_for_handled(LuaEnvState *env, int ref);
bool lua_env_call_ref_with_number(LuaEnvState *env, int ref, double arg, Str *out_error);
void lua_env_call_ref_with_string(LuaEnvState *env, int ref, StrView arg);
void lua_env_call_ref_with_2_strings(LuaEnvState *env, int ref, StrView a, StrView b);
void lua_env_call_ref_with_2_strings_and_bool(LuaEnvState *env, int ref, StrView a, StrView b, bool c);
void lua_env_call_ref_with_int(LuaEnvState *env, int ref, long long arg);
void lua_env_call_ref_with_bool(LuaEnvState *env, int ref, bool arg);
bool lua_env_has_global_function(LuaEnvState *env, const char *fn);
void lua_env_call_global_2_strings(LuaEnvState *env, const char *fn, StrView a, StrView b);
void lua_env_call_global_3_strings(LuaEnvState *env, const char *fn, StrView a, StrView b, StrView c);
// Appends each string element of the returned array to `out`.
bool lua_env_call_ref_with_string_for_strings(LuaEnvState *env, int ref, StrView arg, StrList *out);
bool lua_env_call_ref_with_int_for_string(LuaEnvState *env, int ref, long long arg, Str *out);
// Appends one entry to each list per {text=,kind=,detail=,doc=} table or
// plain string element of the returned array.
bool lua_env_call_ref_with_string_for_completion_items(LuaEnvState *env, int ref, StrView arg, StrList *texts,
                                                       StrList *kinds, StrList *details, StrList *docs);
bool lua_env_call_ref_with_string_for_detail_doc(LuaEnvState *env, int ref, StrView arg, Str *detail, Str *doc);
bool lua_env_call_ref_with_bool_for_bool(LuaEnvState *env, int ref, bool arg);
bool lua_env_call_ref_with_string_for_bool(LuaEnvState *env, int ref, StrView arg);
bool lua_env_call_ref_with_string_int_for_bool(LuaEnvState *env, int ref, StrView arg, long long index);
// Appends {text=, hl=} pairs of the returned array to `texts` / `hls`.
bool lua_env_call_ref_for_widgets(LuaEnvState *env, int ref, StrList *texts, StrList *hls);
void lua_env_unref(LuaEnvState *env, int ref);

void lua_env_register_frame_hook(LuaEnvState *env, int ref);
// Runs every hook registered before this call; a hook returning true is
// dropped (and unreferenced). Hooks registered meanwhile run next frame.
void lua_env_run_frame_hooks(LuaEnvState *env);
// Starts (true; resets the stats) or stops hook timing.
void lua_env_set_hook_profiling(LuaEnvState *env, bool on);

// mep.org_todo_keywords' string entries, appended to `out`.
void lua_env_org_todo_keywords(struct lua_State *L, StrList *out);

// A zeroed block of `size` bytes owned by a new full userdata pushed on the
// stack: if a Lua error unwinds past it, the garbage collector calls
// `free_fn` on it, so a binding can collect C-allocated data (Str, ARRAY)
// before its last luaL_check* without leaking. Call lua_env_box_free when
// done with it on the normal path (the userdata then frees nothing more).
typedef void (*LuaEnvBoxFree)(void *payload);
void *lua_env_box_new(struct lua_State *L, size_t size, LuaEnvBoxFree free_fn);
void lua_env_box_free(void *payload);

// Registers every mep.* binding and bare global into `L` (lua_bind_register.c).
void lua_bind_register(struct lua_State *L);

#endif  // MEP_LUA_ENV_H
