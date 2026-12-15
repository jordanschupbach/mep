// mep.colorscheme / mep.theme_names / mep.hl_for_file (editor_theme.c).

#include "lua_bind_theme.h"

#include "editor_bridge.h"
#include "editor_theme.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

// mep.colorscheme(name) -> bool (false if `name` isn't a registered palette).
/**
 * @brief Implements mep.colorscheme(name): applies a named color theme.
 * @param L Lua state; arg 1 is the theme name.
 * @return Number of values pushed (1: true on success, false if the name isn't a registered palette).
 */
int l_colorscheme(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    lua_pushboolean(L, editor_theme_apply(lua_env_editor(L), sv_from_cstr(name)));
    return 1;
}

/**
 * @brief Implements mep.theme_names(): lists the names of every registered color theme.
 * @param L Lua state.
 * @return Number of values pushed (1: the array of theme names).
 */
int l_theme_names(lua_State *L) {
    lua_newtable(L);
    for (size_t i = 0; i < editor_theme_count(); i++) {
        lua_pushstring(L, editor_theme_at(i)->name);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    return 1;
}

// mep.hl_for_file(name) -> a highlight-group name for coloring by file type.
int l_hl_for_file(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    Str group = STR_INIT;
    editor_hl_group_for_filename(name, &group);
    lua_pushstring(L, str_cstr(&group));
    str_free(&group);
    return 1;
}
