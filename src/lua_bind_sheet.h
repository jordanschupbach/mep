#ifndef MEP_LUA_BIND_SHEET_H
#define MEP_LUA_BIND_SHEET_H

#include <stdbool.h>

struct EditorState;
struct lua_State;

#ifdef __cplusplus
extern "C" {
#endif

int lua_sheet_current_buffer(const struct EditorState *editor);
bool lua_sheet_resize_step(struct EditorState *editor, const char *direction);
void lua_sheet_toggle_text(struct EditorState *editor, int buffer_id);
bool lua_sheet_apply(struct EditorState *editor, int buffer_id, bool force);

int l_sheet_next(struct lua_State *lua);
int l_sheet_prev(struct lua_State *lua);
int l_sheet_sort(struct lua_State *lua);
int l_sheet_sort_clear(struct lua_State *lua);
int l_sheet_filter(struct lua_State *lua);
int l_sheet_filter_clear(struct lua_State *lua);
int l_sheet_freeze(struct lua_State *lua);
int l_sheet_zoom(struct lua_State *lua);
int l_sheet_zoom_reset(struct lua_State *lua);
int l_sheet_autofit(struct lua_State *lua);
int l_sheet_fit_rows(struct lua_State *lua);
int l_sheet_wrap(struct lua_State *lua);
int l_sheet_resize_step(struct lua_State *lua);
int l_sheet_toggle_text(struct lua_State *lua);
int l_sheet_col_width(struct lua_State *lua);
int l_sheet_row_height(struct lua_State *lua);
int l_sheet_stats(struct lua_State *lua);
int l_sheet_find(struct lua_State *lua);
int l_sheet_apply(struct lua_State *lua);
int l_sheet_info(struct lua_State *lua);
int l_sheet_cell(struct lua_State *lua);

#ifdef __cplusplus
}
#endif
#endif
