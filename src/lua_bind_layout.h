#ifndef MEP_LUA_BIND_LAYOUT_H
#define MEP_LUA_BIND_LAYOUT_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_nav_pane(struct lua_State *lua);
int l_focus_top_left_pane(struct lua_State *lua);
int l_resize_pane(struct lua_State *lua);
int l_pane_set_share(struct lua_State *lua);
int l_current_tab_id(struct lua_State *lua);
int l_current_pane_id(struct lua_State *lua);
int l_pane_focus(struct lua_State *lua);
int l_pane_split_bottom(struct lua_State *lua);
int l_pane_split_left(struct lua_State *lua);
int l_pane_split_right(struct lua_State *lua);
int l_vsplit_right(struct lua_State *lua);
int l_split_below(struct lua_State *lua);
int l_tab_new(struct lua_State *lua);
int l_pane_maximize_toggle(struct lua_State *lua);
int l_current_theme(struct lua_State *lua);
int l_pane_open(struct lua_State *lua);
int l_pane_next_buffer(struct lua_State *lua);
int l_pane_prev_buffer(struct lua_State *lua);
int l_pane_close_buffer(struct lua_State *lua);
int l_pane_move_buffer(struct lua_State *lua);
int l_pane_reorder_buffer(struct lua_State *lua);
int l_swap_pane(struct lua_State *lua);
int l_layout(struct lua_State *lua);
int l_scratch(struct lua_State *lua);
int l_toggle_zen(struct lua_State *lua);
int l_menubar_toggle(struct lua_State *lua);
int l_border_toggle(struct lua_State *lua);
int l_tabbar_toggle(struct lua_State *lua);
int l_tabbar_set_visible(struct lua_State *lua);
int l_tabbar_visible(struct lua_State *lua);
int l_statusbar_toggle(struct lua_State *lua);
int l_statusbar_set_visible(struct lua_State *lua);
int l_statusbar_visible(struct lua_State *lua);
int l_panebar_toggle(struct lua_State *lua);
int l_panebar_set_visible(struct lua_State *lua);
int l_panebar_visible(struct lua_State *lua);
int l_menubar_set_visible(struct lua_State *lua);
int l_menubar_visible(struct lua_State *lua);
int l_menubar_tap_toggle_set(struct lua_State *lua);
int l_menubar_tap_toggle_enabled(struct lua_State *lua);
int l_set_statusline(struct lua_State *lua);
int l_set_winbar_click(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
