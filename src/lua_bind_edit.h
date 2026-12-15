#ifndef MEP_LUA_BIND_EDIT_H
#define MEP_LUA_BIND_EDIT_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_get_line(struct lua_State *lua);
int l_set_line(struct lua_State *lua);
int l_line_count(struct lua_State *lua);
int l_visual_selection(struct lua_State *lua);
int l_cursor(struct lua_State *lua);
int l_set_cursor(struct lua_State *lua);
int l_current_buffer(struct lua_State *lua);
int l_visual_change(struct lua_State *lua);
int l_enter_normal(struct lua_State *lua);
int l_enter_insert(struct lua_State *lua);
int l_is_insert_mode(struct lua_State *lua);
int l_quit(struct lua_State *lua);
int l_command(struct lua_State *lua);
int l_map_g(struct lua_State *lua);
int l_map_g_visual(struct lua_State *lua);
int l_map_bracket_prev(struct lua_State *lua);
int l_map_bracket_next(struct lua_State *lua);
int l_set_mod1(struct lua_State *lua);
int l_mod1_name(struct lua_State *lua);
int l_insert_typed_count(struct lua_State *lua);
int l_can_insert_text(struct lua_State *lua);
int l_set_leader(struct lua_State *lua);
int l_leader_group(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
