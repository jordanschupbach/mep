#ifndef MEP_LUA_BIND_SIDEBAR_H
#define MEP_LUA_BIND_SIDEBAR_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_sidebar_set_double_click(struct lua_State *lua);
int l_sidebar_open(struct lua_State *lua);
int l_sidebar_open_pane(struct lua_State *lua);
int l_sidebar_close(struct lua_State *lua);
int l_sidebar_toggle(struct lua_State *lua);
int l_sidebar_for_buffer(struct lua_State *lua);
int l_sidebar_is_open(struct lua_State *lua);
int l_sidebar_set_on_key(struct lua_State *lua);
int l_sidebar_set_help(struct lua_State *lua);
int l_sidebar_toggle_help(struct lua_State *lua);
int l_sidebar_help_open(struct lua_State *lua);
int l_sidebar_set_on_tab(struct lua_State *lua);
int l_sidebar_set_active_tab(struct lua_State *lua);
int l_sidebar_active_tab(struct lua_State *lua);
int l_sidebar_set_on_preview(struct lua_State *lua);
int l_sidebar_popout_toggle(struct lua_State *lua);
int l_sidebar_popout_open(struct lua_State *lua);
int l_sidebar_popout_close(struct lua_State *lua);
int l_sidebar_is_popout(struct lua_State *lua);
int l_sidebar_cursor(struct lua_State *lua);
int l_sidebar_cursor_widget_id(struct lua_State *lua);
int l_sidebar_is_focused(struct lua_State *lua);
int l_sidebar_focus_row(struct lua_State *lua);
int l_sidebars_toggle(struct lua_State *lua);
int l_sidebars_hidden(struct lua_State *lua);
int l_sidebar_set_parent(struct lua_State *lua);
int l_sidebar_set_preview(struct lua_State *lua);
int l_sidebar_default_cols(struct lua_State *lua);
int l_sidebar_create(struct lua_State *lua);
int l_sidebar_set_sections(struct lua_State *lua);
int l_sidebar_set_tabs(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
