#ifndef MEP_LUA_BIND_BUFFER_H
#define MEP_LUA_BIND_BUFFER_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_buffer_delete(struct lua_State *lua);
int l_buffer_set_drag_resolver(struct lua_State *lua);
int l_ns_create(struct lua_State *lua);
int l_ns_clear(struct lua_State *lua);
int l_buffer_ns_clear(struct lua_State *lua);
int l_buffer_new(struct lua_State *lua);
int l_buffer_on_screen(struct lua_State *lua);
int l_buffer_set_on_enter(struct lua_State *lua);
int l_buffer_set_on_write(struct lua_State *lua);
int l_buffer_set_on_image_toggle(struct lua_State *lua);
int l_buffer_set_filename(struct lua_State *lua);
int l_buffer_set_hide_line_numbers(struct lua_State *lua);
int l_buffer_set_footer(struct lua_State *lua);
int l_buffer_set_wrap(struct lua_State *lua);
int l_buffer_set_row_cursor(struct lua_State *lua);
int l_buffer_set_unlisted(struct lua_State *lua);
int l_buffer_modified(struct lua_State *lua);
int l_buffer_switch(struct lua_State *lua);
int l_buffer_open_beside(struct lua_State *lua);
int l_buffer_filename(struct lua_State *lua);
int l_buffer_count(struct lua_State *lua);
int l_pane_focus_buffer(struct lua_State *lua);
int l_jump_to_buffer(struct lua_State *lua);
int l_reveal_buffer(struct lua_State *lua);
int l_buffer_text_cols(struct lua_State *lua);
int l_buffer_valid(struct lua_State *lua);
int l_buffer_workspace(struct lua_State *lua);
int l_buffer_cursor_row(struct lua_State *lua);
int l_buffer_save(struct lua_State *lua);
int l_buffer_changed_on_disk(struct lua_State *lua);
int l_buffer_reload(struct lua_State *lua);
int l_buffer_change_epoch(struct lua_State *lua);
int l_buffer_save_epoch(struct lua_State *lua);
int l_now(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
