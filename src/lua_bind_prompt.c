// mep.ui_input and mep.ui_select (the prompt and fixed-list overlays) and
// the print() replacement.

#include "lua_bind_prompt.h"

#include "base/str.h"
#include "editor_bridge.h"
#include "editor_notify.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

#include <stdio.h>

// mep.ui_input(title, default_text, on_done [, opts]): vim.ui.input
// equivalent. on_done(text) on Enter, on_done() [nil] on Escape.
// opts is optional: {masked = true} (alias: {password = true}) renders
// the typed text as '*' in the prompt overlay -- for sensitive input
// like an API key -- while on_done still receives the real, unmasked
// text (the mask is a display-only substitution in main.cpp's
// DrawPromptOverlay, never applied to the underlying buffer).
/**
 * @brief Implements mep.ui_input(title, default_text, on_done [, opts]): shows a text prompt overlay and calls on_done with the entered text (or nothing on Escape).
 * @param L Lua state; arg 1 is the prompt title, arg 2 the default text, arg 3 the callback, optional arg 4 a table with masked/password.
 * @return Number of values pushed (0).
 */
int l_ui_input(lua_State *L) {
    const char *title = luaL_checkstring(L, 1);
    const char *def = luaL_optstring(L, 2, "");
    luaL_checktype(L, 3, LUA_TFUNCTION);
    lua_pushvalue(L, 3);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    bool masked = false;
    if (lua_gettop(L) >= 4 && lua_istable(L, 4)) {
        lua_getfield(L, 4, "masked");
        if (lua_toboolean(L, -1)) masked = true;
        lua_pop(L, 1);
        lua_getfield(L, 4, "password");
        if (lua_toboolean(L, -1)) masked = true;
        lua_pop(L, 1);
    }
    editor_prompt_begin(lua_env_editor(L), title, def, ref, masked);
    return 0;
}

// mep.ui_select(items, title, on_done, opts): vim.ui.select equivalent (a
// simpler fixed-list chooser, distinct from the fuzzy mep.picker widget).
// on_done(1-indexed index) on Enter, on_done() [nil] on Escape. An item
// may contain '\n's, which DrawSelectOverlay draws as further rows of that
// same (single, still separately selectable) item -- a wrapped multi-line
// message stays one choice instead of becoming one choice per line.
// opts.on_key(key, 1-indexed highlighted item) receives every other
// printable key typed over the list; returning true from it closes the
// overlay without on_done firing (see HandleSelectInput). Ctrl-N/Ctrl-P
// move the highlight like j/k, so a handler never sees those either.
/**
 * @brief Implements mep.ui_select(items, title, on_done, opts): shows a fixed-list chooser and calls on_done with the chosen 1-indexed index (or nothing on Escape).
 * @param L Lua state; arg 1 is an array of item strings, arg 2 the title, arg 3 the callback, arg 4 an optional table with on_key.
 * @return Number of values pushed (0).
 */
int l_ui_select(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    const char *title = luaL_optstring(L, 2, "");
    luaL_checktype(L, 3, LUA_TFUNCTION);
    const lua_Integer n = (lua_Integer)lua_rawlen(L, 1);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        luaL_checkstring(L, -1);
        lua_pop(L, 1);
    }
    int on_key_ref = 0;
    if (lua_istable(L, 4)) {
        lua_getfield(L, 4, "on_key");
        if (lua_isfunction(L, -1)) {
            on_key_ref = luaL_ref(L, LUA_REGISTRYINDEX);
        } else {
            lua_pop(L, 1);
        }
    }
    lua_pushvalue(L, 3);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    StrList items = STRLIST_INIT;
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        strlist_push_cstr(&items, lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    editor_select_begin(lua_env_editor(L), title, &items, ref, on_key_ref);
    strlist_free(&items);
    return 0;
}

// Replaces Lua's default print() so `:lua print(...)` and init.lua output
// show up in the editor (status line) as well as on stdout.
int l_print(lua_State *L) {
    const int n = lua_gettop(L);
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    for (int i = 1; i <= n; i++) {
        if (i > 1) luaL_addchar(&b, '\t');
        luaL_tolstring(L, i, NULL);
        luaL_addvalue(&b);
    }
    luaL_pushresult(&b);
    size_t len = 0;
    const char *out = lua_tolstring(L, -1, &len);
    fprintf(stdout, "%s\n", out);
    EditorState *ed = lua_env_editor(L);
    if (ed) editor_status_set(ed, sv_make(out, len));
    return 0;
}
