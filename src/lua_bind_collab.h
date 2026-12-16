#ifndef MEP_LUA_BIND_COLLAB_H
#define MEP_LUA_BIND_COLLAB_H

struct lua_State;
int l_participant_set(struct lua_State *lua);
int l_participant_clear(struct lua_State *lua);
int l_participants(struct lua_State *lua);

#endif
