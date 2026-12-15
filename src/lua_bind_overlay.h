#ifndef MEP_LUA_BIND_OVERLAY_H
#define MEP_LUA_BIND_OVERLAY_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_float_preview(struct lua_State *lua);
int l_float_preview_title(struct lua_State *lua);
int l_float_preview_close(struct lua_State *lua);
int l_float_preview_set_text(struct lua_State *lua);
int l_float_preview_leader_closed(struct lua_State *lua);
int l_float_open(struct lua_State *lua);
int l_float_close(struct lua_State *lua);
int l_float_is_open(struct lua_State *lua);
int l_hover_close(struct lua_State *lua);
int l_hover_is_open(struct lua_State *lua);
int l_hover_focus_enter(struct lua_State *lua);
int l_hover_show(struct lua_State *lua);
int l_hover_text_width(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
