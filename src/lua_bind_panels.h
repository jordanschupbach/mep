#ifndef MEP_LUA_BIND_PANELS_H
#define MEP_LUA_BIND_PANELS_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_dap_breakpoint_lines(struct lua_State *lua);
int l_termsend_candidates(struct lua_State *lua);
int l_active_todo_set(struct lua_State *lua);
int l_svg_view_toggle(struct lua_State *lua);
int l_set_completion_keyword_triggers(struct lua_State *lua);
int l_snippet_parse(struct lua_State *lua);
int l_project_list(struct lua_State *lua);
int l_tree_build_rows(struct lua_State *lua);
int l_project_readme_path(struct lua_State *lua);
int l_url_under_cursor(struct lua_State *lua);
int l_list_urls_scan(struct lua_State *lua);
int l_settings_open(struct lua_State *lua);
int l_set_inline_suggestion(struct lua_State *lua);
int l_inline_suggestion(struct lua_State *lua);
int l_accept_inline_suggestion(struct lua_State *lua);
int l_quick_jump_matches(struct lua_State *lua);
int l_font_size(struct lua_State *lua);
int l_frame_stats(struct lua_State *lua);
int l_icon_for_file(struct lua_State *lua);
int l_fuzzy_score(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
