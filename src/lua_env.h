#ifndef MEP_LUA_ENV_H
#define MEP_LUA_ENV_H

// The embedded Lua state behind the `mep.*` API: creating and closing it,
// running chunks and files, calling registered callbacks (luaL_ref
// references) with the argument shapes the editor needs, and the per-frame
// hook list (mep.on_frame). Errors from Lua code are reported through the
// editor's status line ("Lua error: ...") rather than propagated.
//
// The bindings themselves are registered by lua_bind_register()
// (lua_bind.cpp while it is C++, then the lua_bind_<area>.c files).

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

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

// Registers every mep.* binding and bare global into `L` (lua_bind.cpp).
void lua_bind_register(struct lua_State *L);

#ifdef __cplusplus
}

// --- C++ shim -------------------------------------------------------------
// The old LuaEnv class: its state is the C LuaEnvState base and every method
// forwards to the C functions above (its constructor is in lua_bind.cpp).
#include "base/cxx_shim.h"

#include <string>
#include <utility>
#include <unordered_map>
#include <vector>

class Editor;

class LuaEnv : public LuaEnvState {
public:
    explicit LuaEnv(Editor *editor);
    ~LuaEnv() { lua_env_free(this); }

    LuaEnv(const LuaEnv &) = delete;
    LuaEnv &operator=(const LuaEnv &) = delete;
    LuaEnv(LuaEnv &&) = delete;
    LuaEnv &operator=(LuaEnv &&) = delete;

    bool DoString(const std::string &code) { return lua_env_do_string(this, code.c_str()); }
    bool DoFile(const std::string &path) { return lua_env_do_file(this, path.c_str()); }

    void CallRef(int ref) { lua_env_call_ref(this, ref); }
    bool CallWriteHook(int ref) { return lua_env_call_write_hook(this, ref); }
    bool CallRefForHandled(int ref) { return lua_env_call_ref_for_handled(this, ref); }

    void CallGlobal2Strings(const char *fn, const std::string &a, const std::string &b) {
        lua_env_call_global_2_strings(this, fn, mepc::sv(a), mepc::sv(b));
    }
    bool HasGlobalFunction(const char *fn) { return lua_env_has_global_function(this, fn); }
    void CallGlobal3Strings(const char *fn, const std::string &a, const std::string &b, const std::string &c) {
        lua_env_call_global_3_strings(this, fn, mepc::sv(a), mepc::sv(b), mepc::sv(c));
    }
    void CallRefWithString(int ref, const std::string &arg) { lua_env_call_ref_with_string(this, ref, mepc::sv(arg)); }
    void CallRefWith2Strings(int ref, const std::string &a, const std::string &b) {
        lua_env_call_ref_with_2_strings(this, ref, mepc::sv(a), mepc::sv(b));
    }
    void CallRefWith2StringsAndBool(int ref, const std::string &a, const std::string &b, bool c) {
        lua_env_call_ref_with_2_strings_and_bool(this, ref, mepc::sv(a), mepc::sv(b), c);
    }
    bool CallRefWithNumber(int ref, double arg, std::string *out_error) {
        Str err = STR_INIT;
        const bool ok = lua_env_call_ref_with_number(this, ref, arg, &err);
        if (out_error != nullptr) *out_error = mepc::to_std(err);
        str_free(&err);
        return ok;
    }
    void CallRefWithInt(int ref, long long arg) { lua_env_call_ref_with_int(this, ref, arg); }
    void CallRefWithBool(int ref, bool arg) { lua_env_call_ref_with_bool(this, ref, arg); }
    bool CallRefWithStringForStrings(int ref, const std::string &arg, std::vector<std::string> *out) {
        StrList list = STRLIST_INIT;
        const bool ok = lua_env_call_ref_with_string_for_strings(this, ref, mepc::sv(arg), &list);
        for (size_t i = 0; i < list.len; i++) out->push_back(mepc::to_std(list.items[i]));
        strlist_free(&list);
        return ok;
    }
    bool CallRefWithIntForString(int ref, long long arg, std::string *out) {
        Str s = STR_INIT;
        const bool ok = lua_env_call_ref_with_int_for_string(this, ref, arg, &s);
        if (ok) *out = mepc::to_std(s);
        str_free(&s);
        return ok;
    }
    bool CallRefWithStringForCompletionItems(int ref, const std::string &arg, std::vector<std::string> *texts,
                                             std::vector<std::string> *kinds, std::vector<std::string> *details,
                                             std::vector<std::string> *docs) {
        StrList t = STRLIST_INIT, k = STRLIST_INIT, d = STRLIST_INIT, o = STRLIST_INIT;
        const bool ok = lua_env_call_ref_with_string_for_completion_items(this, ref, mepc::sv(arg), &t, &k, &d, &o);
        for (size_t i = 0; i < t.len; i++) {
            texts->push_back(mepc::to_std(t.items[i]));
            kinds->push_back(mepc::to_std(k.items[i]));
            details->push_back(mepc::to_std(d.items[i]));
            docs->push_back(mepc::to_std(o.items[i]));
        }
        strlist_free(&t);
        strlist_free(&k);
        strlist_free(&d);
        strlist_free(&o);
        return ok;
    }
    bool CallRefWithStringForDetailDoc(int ref, const std::string &arg, std::string *detail, std::string *doc) {
        Str d = STR_INIT, o = STR_INIT;
        const bool ok = lua_env_call_ref_with_string_for_detail_doc(this, ref, mepc::sv(arg), &d, &o);
        if (ok) {
            *detail = mepc::to_std(d);
            *doc = mepc::to_std(o);
        }
        str_free(&d);
        str_free(&o);
        return ok;
    }
    bool CallRefWithBoolForBool(int ref, bool arg) { return lua_env_call_ref_with_bool_for_bool(this, ref, arg); }
    bool CallRefWithStringForBool(int ref, const std::string &arg) {
        return lua_env_call_ref_with_string_for_bool(this, ref, mepc::sv(arg));
    }
    bool CallRefWithStringIntForBool(int ref, const std::string &arg, long long index) {
        return lua_env_call_ref_with_string_int_for_bool(this, ref, mepc::sv(arg), index);
    }
    void UnrefFunction(int ref) { lua_env_unref(this, ref); }

    bool CallRefForWidgets(int ref, std::vector<std::pair<std::string, std::string>> *out) {
        StrList texts = STRLIST_INIT, hls = STRLIST_INIT;
        const bool ok = lua_env_call_ref_for_widgets(this, ref, &texts, &hls);
        for (size_t i = 0; i < texts.len; i++) out->emplace_back(mepc::to_std(texts.items[i]), mepc::to_std(hls.items[i]));
        strlist_free(&texts);
        strlist_free(&hls);
        return ok;
    }

    void RegisterFrameHook(int ref) { lua_env_register_frame_hook(this, ref); }
    void RunFrameHooks() { lua_env_run_frame_hooks(this); }
    void SetHookProfiling(bool on) { lua_env_set_hook_profiling(this, on); }

    lua_State *State() const { return L; }

    std::vector<std::string> GetOrgTodoKeywords() const {
        StrList list = STRLIST_INIT;
        lua_env_org_todo_keywords(L, &list);
        std::vector<std::string> out = mepc::to_std(list);
        strlist_free(&list);
        return out;
    }
};

#endif  // __cplusplus
#endif  // MEP_LUA_ENV_H
