#ifndef MEP_LUA_BIND_PICKER_H
#define MEP_LUA_BIND_PICKER_H

#include "editor_picker.h"

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;


// Span and item readers shared by the picker, hover, sidebar and file
// preview bindings. Each list lives in a box (lua_env_box_new) pushed on
// the stack, so a Lua error while reading leaks nothing; release it with
// lua_env_box_free.
PickerHlSpanList *lua_picker_span_box(struct lua_State *lua);
// {row=, col_start=, col_end=, hl=, bg=} spans (1-indexed); a non-table
// `idx` reads nothing.
void lua_read_preview_spans(struct lua_State *lua, int idx, PickerHlSpanList *out);

int l_picker_open(struct lua_State *lua);
int l_picker_set_items(struct lua_State *lua);
int l_picker_set_preview(struct lua_State *lua);

int l_picker_set_selected(struct lua_State *lua);
int l_picker_set_query(struct lua_State *lua);
int l_picker_is_open(struct lua_State *lua);
int l_picker_set_tabs(struct lua_State *lua);
int l_picker_close(struct lua_State *lua);
int l_picker_set_hint(struct lua_State *lua);
int l_picker_preview_file(struct lua_State *lua);
int l_picker_selected_data(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
