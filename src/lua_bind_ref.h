#ifndef MEP_LUA_BIND_REF_H
#define MEP_LUA_BIND_REF_H

struct lua_State;

int l_ref_path(struct lua_State *lua);
int l_ref_write(struct lua_State *lua);
int l_ref_scan_pdfs(struct lua_State *lua);

#endif
