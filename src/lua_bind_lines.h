#ifndef MEP_LUA_BIND_LINES_H
#define MEP_LUA_BIND_LINES_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_replace_lines(struct lua_State *lua);
int l_visual_range(struct lua_State *lua);
int l_insert_text(struct lua_State *lua);
int l_buffer_text(struct lua_State *lua);
int l_get_lines(struct lua_State *lua);
int l_in_mathzone(struct lua_State *lua);
int l_buffer_set_lines(struct lua_State *lua);
int l_buffer_get_lines(struct lua_State *lua);
int l_read_lines(struct lua_State *lua);
int l_read_disk_lines(struct lua_State *lua);
int l_filename(struct lua_State *lua);
int l_unsaved_buffers(struct lua_State *lua);
int l_reload_changed_buffers(struct lua_State *lua);
int l_buffer_list(struct lua_State *lua);
int l_pane_buffers(struct lua_State *lua);
int l_buffer_set_on_key(struct lua_State *lua);
int l_diff_lines(struct lua_State *lua);
int l_file_preview_kind(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
