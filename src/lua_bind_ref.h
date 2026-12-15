#ifndef MEP_LUA_BIND_REF_H
#define MEP_LUA_BIND_REF_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_ref_path(struct lua_State *lua);
int l_ref_write(struct lua_State *lua);
int l_ref_scan_pdfs(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
