#ifndef MEP_LUA_BIND_SPELL_H
#define MEP_LUA_BIND_SPELL_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_spell_ready(struct lua_State *lua);
int l_spell_bad(struct lua_State *lua);
int l_spell_suggest(struct lua_State *lua);
int l_spell_add(struct lua_State *lua);
int l_spell_wrong(struct lua_State *lua);
int l_spell_enabled(struct lua_State *lua);
int l_spell_fix_selection(struct lua_State *lua);
int l_spell_fix_word(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
