#ifndef MEP_LUA_ENV_H
#define MEP_LUA_ENV_H

#include <string>
#include <utility>
#include <unordered_map>
#include <vector>

struct lua_State;
class Editor;
class Json;

// Owns the embedded Lua state and the `mep.*` API bindings exposed to
// scripts. Errors from Lua code are reported through the editor's status
// line rather than propagated as C++ exceptions.
class LuaEnv {
public:
    /**
     * @brief Constructs a fresh Lua state, opens the standard libraries, and installs the mep.* API
     * table along with the bare-global helper functions the built-in Lua chunks rely on.
     * @param editor The editor instance Lua callbacks and bindings will operate on.
     */
    explicit LuaEnv(Editor *editor);
    /**
     * @brief Closes the owned Lua state, if one was created.
     */
    ~LuaEnv();

    /**
     * @brief Deleted -- LuaEnv owns a unique lua_State and must not be copied.
     */
    LuaEnv(const LuaEnv &) = delete;
    /**
     * @brief Deleted -- LuaEnv owns a unique lua_State and must not be copied.
     */
    LuaEnv &operator=(const LuaEnv &) = delete;
    /**
     * @brief Deleted -- LuaEnv owns a unique lua_State; never moved by value (see main.cpp's process-lifetime instance).
     */
    LuaEnv(LuaEnv &&) = delete;
    /**
     * @brief Deleted -- LuaEnv owns a unique lua_State; never moved by value (see main.cpp's process-lifetime instance).
     */
    LuaEnv &operator=(LuaEnv &&) = delete;

    /**
     * @brief Compiles and runs a chunk of Lua source, reporting any error through the editor's status line.
     * @param code Lua source code to execute.
     * @return True on success, false if compilation or execution raised an error.
     */
    bool DoString(const std::string &code);
    /**
     * @brief Loads and runs a Lua script file, reporting any error through the editor's status line.
     * @param path Filesystem path of the Lua script to execute.
     * @return True on success, false if loading or execution raised an error.
     */
    bool DoFile(const std::string &path);

    /**
     * @brief Invokes a zero-argument Lua function previously registered with luaL_ref (mep.command /
     * mep.map store their callback this way), reporting any error through the editor's status line.
     * @param ref Registry reference of the function to call.
     */
    void CallRef(int ref);
    bool CallWriteHook(int ref);
    /**
     * @brief Calls a Lua callback with no arguments and reports whether it handled the call.
     *
     * mep.map's callbacks: returning exactly `false` hands the key back to the builtin binding; any
     * other result (nil included, so existing mappings are unaffected) consumes it.
     * @param ref Registry reference of the function to call.
     * @return False only when ref returned the boolean false; true otherwise (an error included).
     */
    bool CallRefForHandled(int ref);

    /**
     * @brief Calls a global Lua function by name with two string arguments (no return value).
     * Used by main.cpp's PDF margin-note drawing to kick off an async LaTeX render
     * (mep_pdf_note_latex) with the note's hash key and text, injection-safely (args
     * pushed via the C API, not string-interpolated). A no-op if the global isn't a function.
     */
    void CallGlobal2Strings(const char *fn, const std::string &a, const std::string &b);
    /**
     * @brief Whether a global of this name is currently a Lua function.
     * @param fn Name of the global.
     * @return True if it is a function.
     */
    bool HasGlobalFunction(const char *fn);
    /**
     * @brief Calls a global Lua function with three string arguments, discarding its result.
     *
     * CallGlobal2Strings plus one. The PDF ask routes use it to hand over the passage, where it came
     * from, AND its page number: the Lua side quotes the rest of that page as background for a very
     * short passage, and needs the page the passage is ON rather than whichever page the viewer
     * happens to be showing.
     * @param fn Name of the global function; a non-function is a no-op.
     * @param a First string argument.
     * @param b Second string argument.
     * @param c Third string argument.
     */
    void CallGlobal3Strings(const char *fn, const std::string &a, const std::string &b, const std::string &c);
    /**
     * @brief Invokes ref with a single string argument (job stdout/stderr lines, exit codes, ...),
     * reporting any error through the editor's status line. No-op if ref is LUA_NOREF (0 or -1).
     * @param ref Registry reference of the function to call.
     * @param arg String argument to pass to the Lua function.
     */
    void CallRefWithString(int ref, const std::string &arg);
    /**
     * @brief Calls the function behind `ref` with two string arguments, discarding its result.
     *
     * The Settings panel's on_change(key, value) callback. CallGlobal2Strings' shape, but against a
     * registry ref rather than a global, since the panel is opened with a closure.
     * @param ref Lua registry ref of the function; LUA_NOREF/LUA_REFNIL is a no-op.
     * @param a First string argument.
     * @param b Second string argument.
     */
    void CallRefWith2Strings(int ref, const std::string &a, const std::string &b);
    /**
     * @brief Calls a stored Lua function with two strings and a boolean.
     *
     * The Settings panel's on_change(key, value, commit) callback. `commit` false means
     * "apply this but do not save it" -- a drop-down's live preview, where the value is
     * being tried on rather than chosen.
     * @param ref Lua registry ref of the function; LUA_NOREF/LUA_REFNIL is a no-op.
     * @param a First string argument.
     * @param b Second string argument.
     * @param c Third, boolean argument.
     */
    void CallRefWith2StringsAndBool(int ref, const std::string &a, const std::string &b, bool c);
    /**
     * @brief Calls a stored Lua function with one number argument.
     * @param ref Registry reference from a `mep.*` binding that took a function.
     * @param arg The number to pass.
     * @param out_error Set to the Lua error text when the call fails, or cleared.
     * @return True if it ran without raising.
     *
     * Part L.3's `view.on_frame`: the viewer calls this every time the
     * time changes. Reports the error to the caller rather than only to
     * the status line, because a viewer wants to *show* why its scene is
     * empty rather than flash it once and move on.
     */
    bool CallRefWithNumber(int ref, double arg, std::string *out_error);
    /**
     * @brief Invokes ref with a single integer argument (job stdout/stderr lines, exit codes, ...),
     * reporting any error through the editor's status line. No-op if ref is LUA_NOREF (0 or -1).
     * @param ref Registry reference of the function to call.
     * @param arg Integer argument to pass to the Lua function.
     */
    void CallRefWithInt(int ref, long long arg);
    /**
     * @brief Invokes ref with a single boolean argument, pushing a real Lua boolean rather than 0/1 as
     * a number -- 0 is truthy in Lua, so `if result then` on an int-as-bool would always fire. Reports
     * any error through the editor's status line.
     * @param ref Registry reference of the function to call.
     * @param arg Boolean argument to pass to the Lua function.
     */
    void CallRefWithBool(int ref, bool arg);
    /**
     * @brief Marshals a Json value to a Lua table/array/scalar (Part V Phase 20 LSP) and invokes ref
     * with it as the single argument, reporting any error through the editor's status line.
     * @param ref Registry reference of the function to call.
     * @param arg Json value to convert and pass to the Lua function.
     */
    void CallRefWithJson(int ref, const Json &arg);
    /**
     * @brief Like CallRefWithJson, but reads back ref's return value as a Json
     * value instead of discarding it -- needed for DAP's server-initiated
     * *requests* (e.g. runInTerminal), which expect a JSON-RPC response
     * built from whatever the handler returns, unlike a plain notification.
     * @param ref Registry reference of the function to call.
     * @param arg Json value to convert and pass to the Lua function.
     * @return The Lua function's return value converted to Json (an empty
     * object if it returned nothing/nil, or on error).
     */
    Json CallRefWithJsonReturningJson(int ref, const Json &arg);
    /**
     * @brief Invokes ref with a string argument and reads back its return value as an array of strings
     * (Part V Phase 22 completion sources).
     * @param ref Registry reference of the function to call.
     * @param arg String argument to pass to the Lua function.
     * @param out Receives the strings from the returned Lua array; left untouched on error or if ref
     * returned something other than an array.
     * @return True on success, false (out untouched) on error/if ref returned something else.
     */
    bool CallRefWithStringForStrings(int ref, const std::string &arg, std::vector<std::string> *out);
    /**
     * @brief Invokes ref with an integer argument (a buffer row, for Editor::BufferDragPathForRow) and reads
     * back its return value as a single string, for a "given this row, what path is it?" resolver.
     * @param ref Registry reference of the function to call.
     * @param arg Integer argument to pass to the Lua function.
     * @param out Receives the returned string; left untouched if ref returned nil, something other than a
     * string, or errored.
     * @return True on success (out set), false otherwise.
     */
    bool CallRefWithIntForString(int ref, long long arg, std::string *out);
    /**
     * @brief Invokes ref with a string argument and reads back its return value as a list of completion
     * candidates (Phase 22 follow-up: kind/detail/doc alongside each item's text). Each returned array
     * element may be a plain string (kinds/details/docs get a matching "" entry, for a custom completion
     * source predating this) or a table {text=, kind=, detail=, doc=} -- four parallel out vectors rather
     * than a struct so this header doesn't need editor.h's CompletionCandidate type; Editor::
     * UpdateCompletionPopup zips them back together.
     * @param ref Registry reference of the function to call.
     * @param arg String argument to pass to the Lua function.
     * @param texts Receives each candidate's text.
     * @param kinds Receives each candidate's kind.
     * @param details Receives each candidate's detail.
     * @param docs Receives each candidate's doc.
     * @return True on success, false (vectors untouched) on error/if ref returned something else.
     */
    bool CallRefWithStringForCompletionItems(int ref, const std::string &arg, std::vector<std::string> *texts,
                                              std::vector<std::string> *kinds, std::vector<std::string> *details,
                                              std::vector<std::string> *docs);
    /**
     * @brief Invokes ref with a string argument and reads back a {detail=, doc=} table from its return
     * value (Phase 22 completion-resolve hook).
     * @param ref Registry reference of the function to call.
     * @param arg String argument to pass to the Lua function.
     * @param detail Receives the returned table's "detail" field; untouched on failure.
     * @param doc Receives the returned table's "doc" field; untouched on failure.
     * @return False if ref is unset, errors, or returns nil/anything else -- "no info yet", distinct
     * from "info is the empty string", which callers should treat identically (skip rendering it).
     */
    bool CallRefWithStringForDetailDoc(int ref, const std::string &arg, std::string *detail, std::string *doc);
    /**
     * @brief Invokes ref with a single boolean argument and returns its boolean result -- Phase 23's
     * Insert-mode Tab/Shift-Tab snippet-jump hook: the Lua side decides whether a snippet is active and,
     * if so, jumps and returns true so the C++ key handler (editor.cpp HandleInsertInput) knows to
     * swallow the keypress instead of falling through to ordinary Tab handling.
     * @param ref Registry reference of the function to call.
     * @param arg Boolean argument to pass to the Lua function.
     * @return The boolean value returned by ref, or false if ref is unset, errors, or returns a
     * non-boolean.
     */
    bool CallRefWithBoolForBool(int ref, bool arg);
    /**
     * @brief Calls a Lua callback with a single string argument and reads back a boolean result.
     *
     * Buffer-scoped Normal-mode key hook (mep.buffer_set_on_key): the Lua side returns true when it
     * handled the key so the C++ key handler (editor.cpp HandleNormalChar) swallows it instead of
     * falling through to the builtin Normal-mode command for that key.
     * @param ref Registry reference of the function to call.
     * @param arg String argument to pass to the Lua function.
     * @return The truthiness of ref's return value, or false if ref is unset or errors.
     */
    bool CallRefWithStringForBool(int ref, const std::string &arg);
    /**
     * @brief Calls a Lua callback with a string plus an integer and reads back a boolean result.
     *
     * mep.ui_select's opts.on_key: the key typed over the select overlay and the 1-indexed item it was
     * typed over, with the return value saying whether that key is done with the overlay (true closes
     * it without on_done ever firing). Separate from CallRefWithStringForBool above rather than a
     * second argument on it, so that hook's own (key) -> handled contract stays exactly one argument
     * wide for the dozens of buffer-scoped key handlers already written against it.
     * @param ref Registry reference of the function to call.
     * @param arg String argument (the key) to pass to the Lua function.
     * @param index Integer argument (the highlighted item, 1-indexed) to pass alongside it.
     * @return The truthiness of ref's return value, or false if ref is unset or errors.
     */
    bool CallRefWithStringIntForBool(int ref, const std::string &arg, long long index);
    /**
     * @brief Releases a registered callback so it can be garbage-collected -- call once a callback
     * (e.g. a finished job's on_exit) will never fire again.
     * @param ref Registry reference to release.
     */
    void UnrefFunction(int ref);

    /**
     * @brief Invokes a zero-argument ref and reads back its return value as an array of {text=, hl=}
     * widget-segment tables (NVIM_PARITY_PLAN.md Part II Phase 11 statusline). `hl` may be omitted
     * per-segment.
     * @param ref Registry reference of the function to call.
     * @param out Receives each segment's text/hl pair; left untouched if `ref` is 0/none or the call
     * errors.
     * @return False if `ref` is 0/none or the call errors, true otherwise.
     */
    bool CallRefForWidgets(int ref, std::vector<std::pair<std::string, std::string>> *out);

    /**
     * @brief Registers ref (mep.on_frame(fn)) to be invoked once per frame. Used to build debounced
     * buffer-changed/buffer-saved consumers in Lua (polling mep.buffer_change_epoch()/
     * buffer_save_epoch()) without a synchronous callback fired from inside the edit/save call stack.
     * @param ref Registry reference of the zero-argument function to run each frame.
     */
    void RegisterFrameHook(int ref);
    /**
     * @brief Invokes every frame hook previously registered with RegisterFrameHook. main.cpp calls this
     * once per frame; a no-op (empty vector) when nothing has registered. A hook that returns `true` is
     * treated as done and dropped instead of being called again next frame -- see RunFrameHooks's own
     * comment (lua_env.cpp) for why this matters.
     */
    void RunFrameHooks();

    /**
     * @brief Returns the underlying Lua state.
     * @return The raw lua_State pointer owned by this LuaEnv.
     */
    lua_State *State() const { return L_; }

    /**
     * @brief Reads the current value of the Lua global mep.org_todo_keywords (default {'TODO','DOING',
     * 'DONE'}, user-configurable) -- native org C++ (Editor::OrgClockIn/OrgClockTable/etc., editor.cpp)
     * needs this same config ParseOrgHeadline's Lua-facing bindings already read (see lua_env.cpp's own
     * ReadOrgTodoKeywords), but has no lua_State access of its own to read it directly.
     * @return The configured list of org TODO keywords.
     */
    std::vector<std::string> GetOrgTodoKeywords() const;

private:
    lua_State *L_ = nullptr;
    Editor *editor_ = nullptr;
    std::vector<int> frame_hook_refs_;

public:
    // Per-hook frame-time profile (plans/PERFORMANCE_PLAN.md Phase 3):
    // mep.hook_profile(true) starts timing every frame hook, keyed by where
    // it was defined; mep.hook_stats() reads the totals.
    struct HookStat {
        long long calls = 0;
        double total_ms = 0;
        double max_ms = 0;
    };
    void SetHookProfiling(bool on);
    const std::unordered_map<std::string, HookStat> &HookStats() const { return hook_stats_; }

private:
    bool hook_profiling_ = false;
    std::unordered_map<std::string, HookStat> hook_stats_;
    std::unordered_map<int, std::string> hook_where_;  // ref -> where it was defined
    std::string HookWhere(int ref);

    /**
     * @brief Calls a frame hook ref with 0 args, 1 result. Returns whether it asked to be dropped
     * (returned a truthy value) -- see RunFrameHooks.
     */
    bool CallFrameHookRef(int ref);
};

#endif  // MEP_LUA_ENV_H
