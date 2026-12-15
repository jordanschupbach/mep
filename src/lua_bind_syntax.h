#ifndef MEP_LUA_BIND_SYNTAX_H
#define MEP_LUA_BIND_SYNTAX_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;
struct BufferCore;
struct BufferCore *lua_syntax_current_buffer(struct lua_State *lua);
int lua_syntax_current_buffer_id(struct lua_State *lua);
int lua_syntax_current_row(struct lua_State *lua);
int l_syntax_highlight_fallback(struct lua_State *lua);
int l_csv_highlight(struct lua_State *lua);
int l_fold_create(struct lua_State *lua);
int l_fold_clear_provider(struct lua_State *lua);
int l_fold_list(struct lua_State *lua);
int l_fold_toggle(struct lua_State *lua);

int l_todo_scan_matches(struct lua_State *lua);
int l_ts_apply_captures(struct lua_State *lua);
int l_ts_highlight(struct lua_State *lua);

int l_ts_highlight_buffer(struct lua_State *lua);
int l_ts_highlight_mepml_buffer(struct lua_State *lua);
int l_ts_highlight_async_ready(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
