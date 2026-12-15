#ifndef MEP_LUA_BIND_IMAGE_H
#define MEP_LUA_BIND_IMAGE_H

struct lua_State;

#ifdef __cplusplus
extern "C" {
#endif

int l_image_size(struct lua_State *lua);
int l_image_set_nav(struct lua_State *lua);
int l_image_set_return(struct lua_State *lua);
int l_image_set_theme(struct lua_State *lua);
int l_image_get_theme(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
