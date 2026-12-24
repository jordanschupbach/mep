// The Settings panel's and the Run button's stores (one JSON file each in
// the data directory, an opaque Lua table round trip through lua_json.h)
// and mep.set_option, which reads back a vim-style `:set` option.

#include "lua_bind_settings.h"

#include "base/str.h"
#include "editor_state.h"
#include "json.h"
#include "lua_env.h"
#include "lua_json.h"
#include "persist.h"

#include "lauxlib.h"
#include "lua.h"

#include <stdio.h>
#include <string.h>

// Persisted pane-header Run button config (RUNBUTTON_PLAN): per-project
// overrides -- compiler/interpreter and extra flags (pkg-config output
// and the like) a user typed into the Run button's right-click Setup
// popup -- keyed by project root (mep.getcwd()) so a project's flags
// don't leak into an unrelated one. Stored at $XDG_DATA_HOME/mep/
// run_config.json as {"entries": {project_root: {ext: {...}}}}, the
// whole table an opaque Lua value from this side of the boundary
// (kBuiltinRunButton), so no bespoke per-field (de)serialization is
// needed here.

#if !defined(__EMSCRIPTEN__)
// MepDataDir() + "/" + name (also when the data directory is unknown, as before).
static Str data_file(const char *name) {
    Str path = persist_data_dir();
    str_push(&path, '/');
    str_append(&path, sv_from_cstr(name));
    return path;
}

// Pushes doc[key] when the file holds an object whose `key` is an object.
static bool push_stored_object(lua_State *L, const char *file, const char *key) {
    Str path = data_file(file);
    JsonValue doc;
    json_init(&doc);
    bool pushed = false;
    if (persist_read_json_file(str_cstr(&path), &doc) && doc.type == JSON_OBJECT) {
        const JsonValue *values = json_object_get(&doc, sv_from_cstr(key));
        if (values && values->type == JSON_OBJECT) {
            lua_push_json(L, values);
            pushed = true;
        }
    }
    json_free(&doc);
    str_free(&path);
    return pushed;
}

static void json_box_free(void *payload) { json_free((JsonValue *)payload); }

// {key: <the table at idx>} in a Lua-owned box (an error midway leaks nothing).
static JsonValue *store_doc(lua_State *L, int idx, const char *key) {
    JsonValue *doc = (JsonValue *)lua_env_box_new(L, sizeof(JsonValue), json_box_free);
    json_init(doc);
    json_set_object(doc);
    lua_to_json(L, idx, json_object_set(doc, sv_from_cstr(key)));
    return doc;
}
#endif

/**
 * @brief Implements mep.run_config_load(): loads the persisted Run button config from disk.
 * @param L Lua state.
 * @return Number of values pushed (1: the config's "entries" table, or an empty table if there is no persisted config -- native build only; the wasm build always returns empty).
 */
int l_run_config_load(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
    if (push_stored_object(L, "run_config.json", "entries")) return 1;
#endif
    lua_newtable(L);
    return 1;
}

/**
 * @brief Implements mep.run_config_save(entries): persists the Run button config to disk (a no-op on the wasm build).
 * @param L Lua state; arg 1 is the config's {project_root: {ext: {...}}} entries table.
 * @return Number of values pushed (0).
 */
int l_run_config_save(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
    luaL_checktype(L, 1, LUA_TTABLE);
    const JsonValue *doc = store_doc(L, 1, "entries");
    Str path = data_file("run_config.json");
    persist_write_json_file(str_cstr(&path), doc);
    str_free(&path);
#else
    (void)L;
#endif
    return 0;
}

// --- The Settings panel's store -------------------------------------------
//
// Everything the Settings panel changes lands here, in one JSON file of
// {option name: value}, and is re-applied on the next launch *after*
// init.lua has run (see main.c's startup sequence) so a value the user
// just clicked always wins over a stale assignment in their config.
//
// The panel deliberately does NOT write init.lua. A mep config is
// imperative Lua -- it can stat files and set options conditionally -- so
// a GUI that rewrote it would have to edit assignments inside arbitrary
// control flow, and would sooner or later mangle a working config. Two
// stores with a documented precedence is the honest arrangement: init.lua
// owns logic, this file owns "what the user last picked in the panel".
//
// Same opaque-table round trip as the Run button config above
// (lua_to_json / lua_push_json), so the panel's schema can grow a row
// without any C change.

/**
 * @brief Implements mep.settings_load(): reads the Settings panel's persisted values.
 * @param L Lua state.
 * @return Number of values pushed (1: the {option: value} table, empty when nothing is persisted or the
 *         file is unreadable/corrupt -- a bad file degrades to defaults rather than failing startup).
 */
int l_settings_load(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
    if (push_stored_object(L, "settings.json", "values")) return 1;
#endif
    lua_newtable(L);
    return 1;
}

/**
 * @brief Implements mep.settings_save(values): persists the Settings panel's values (a no-op under wasm).
 * @param L Lua state; arg 1 is the {option: value} table.
 * @return Number of values pushed (1: true on success, false when the write failed).
 *
 * Atomic (WriteJsonFileAtomic): this one file holds every preference the user has set, so a crash
 * part-way through rewriting it must not be able to empty it. Writes even under `--no-session`,
 * which suppresses *session* state (window geometry, layouts) -- an explicit click in a Settings
 * panel is not session state, and silently discarding it would be the wrong surprise.
 */
int l_settings_save(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
    luaL_checktype(L, 1, LUA_TTABLE);
    const JsonValue *doc = store_doc(L, 1, "values");
    Str path = data_file("settings.json");
    lua_pushboolean(L, persist_write_json_file_atomic(str_cstr(&path), doc) ? 1 : 0);
    str_free(&path);
#else
    lua_pushboolean(L, 0);
#endif
    return 1;
}

/**
 * @brief Implements mep.settings_path(): the store's path, for the panel's own footer and for help text.
 * @param L Lua state.
 * @return Number of values pushed (1: the path, or "" under wasm / with no data directory).
 */
int l_settings_path(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
    Str p = data_file("settings.json");
    lua_pushlstring(L, str_cstr(&p), p.len);
    str_free(&p);
#else
    lua_pushliteral(L, "");
#endif
    return 1;
}

// mep.set_option(name) -> string: the CURRENT value of a vim-style `:set`
// option, as the string the Settings popup shows and sends back.
//
// `:set` options are a separate family from mep.opt (they are plain
// fields on EditorState, written only by the `:set` ex-command), and until now
// nothing could read one back from Lua -- so a settings panel could offer
// them but not show what they were. One lookup covers the family rather
// than a binding per option; applying a value is still just
// mep.cmd('set ...'), which already takes effect immediately.
/**
 * @brief Implements mep.set_option(name): reads a `:set` option's current value as a string.
 * @param L Lua state; arg 1 is the option name ("number", "wrap", "textwidth", ...).
 * @return Number of values pushed (1: "on"/"off" for a boolean, the number as a string for a numeric
 *         one, or nil for an unknown name).
 */
int l_set_option(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    const EditorState *ed = lua_env_editor(L);
    int flag = -1;
    if (strcmp(name, "number") == 0 || strcmp(name, "nu") == 0) {
        flag = ed->show_line_numbers_;
    } else if (strcmp(name, "relativenumber") == 0 || strcmp(name, "rnu") == 0) {
        flag = ed->show_relative_numbers_;
    } else if (strcmp(name, "cursorline") == 0 || strcmp(name, "cul") == 0) {
        flag = ed->show_cursorline_;
    } else if (strcmp(name, "wrap") == 0) {
        flag = ed->wrap_;
    } else if (strcmp(name, "textwidth") == 0 || strcmp(name, "tw") == 0) {
        char buf[16];
        snprintf(buf, sizeof buf, "%d", ed->text_width_);
        lua_pushstring(L, buf);
        return 1;
    } else if (strcmp(name, "pdfautoreload") == 0 || strcmp(name, "par") == 0) {
        flag = ed->pdf_auto_reload_;
    }
    if (flag < 0) lua_pushnil(L);
    else lua_pushstring(L, flag ? "on" : "off");
    return 1;
}

/**
 * @brief Implements mep.text_width(): the wrap width in force (editor_text_width_effective) --
 *        `:set textwidth` when above 0, else the focused pane's width.
 * @param L Lua state; no arguments.
 * @return Number of values pushed (1: the width in columns).
 */
int l_text_width(lua_State *L) {
    lua_pushinteger(L, editor_text_width_effective(lua_env_editor(L)));
    return 1;
}
