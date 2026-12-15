#ifndef MEP_LUA_BIND_HTML_H
#define MEP_LUA_BIND_HTML_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_html_view_toggle(struct lua_State *lua);
int l_html_settle(struct lua_State *lua);
int l_html_title(struct lua_State *lua);
int l_html_source_lines(struct lua_State *lua);
int l_html_scroll_to(struct lua_State *lua);
int l_html_omnibar_edit(struct lua_State *lua);
int l_html_open(struct lua_State *lua);
int l_html_current_origin(struct lua_State *lua);
int l_html_reload(struct lua_State *lua);
int l_html_navigate(struct lua_State *lua);
int l_html_find(struct lua_State *lua);
int l_html_preview_match(struct lua_State *lua);
int l_html_goto_match(struct lua_State *lua);
int l_html_search(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
