#ifndef MEP_LUA_BIND_PRES_H
#define MEP_LUA_BIND_PRES_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_pres_info(struct lua_State *lua);
int l_pres_new(struct lua_State *lua);
int l_pres_goto(struct lua_State *lua);
int l_pres_select(struct lua_State *lua);
int l_pres_add_slide(struct lua_State *lua);
int l_pres_delete_slide(struct lua_State *lua);
int l_pres_add_shape(struct lua_State *lua);
int l_pres_delete_shape(struct lua_State *lua);
int l_pres_set_text(struct lua_State *lua);
int l_pres_set_geometry(struct lua_State *lua);
int l_pres_style(struct lua_State *lua);
int l_pres_font_size(struct lua_State *lua);
int l_pres_align(struct lua_State *lua);
int l_pres_color(struct lua_State *lua);
int l_pres_undo(struct lua_State *lua);
int l_pres_math(struct lua_State *lua);
int l_pres_theme(struct lua_State *lua);
int l_pres_redo(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
