#ifndef MEP_LUA_BIND_COLLAB_H
#define MEP_LUA_BIND_COLLAB_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;
int l_participant_set(struct lua_State *lua);
int l_participant_clear(struct lua_State *lua);
int l_participants(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
