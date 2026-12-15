#ifndef MEP_LUA_BIND_YOUTUBE_H
#define MEP_LUA_BIND_YOUTUBE_H

#include <stdbool.h>

struct EditorState;
struct lua_State;

#ifdef __cplusplus
extern "C" {
#endif

void lua_youtube_toggle(struct EditorState *editor);
void lua_youtube_open(struct EditorState *editor, const char *target);
int lua_youtube_buffer_id(const struct EditorState *editor);
bool lua_youtube_visible(const struct EditorState *editor, int buffer_id);

int l_youtube_toggle(struct lua_State *lua);
int l_youtube_search(struct lua_State *lua);
int l_youtube_play(struct lua_State *lua);
int l_youtube_seek(struct lua_State *lua);
int l_youtube_state(struct lua_State *lua);

#ifdef __cplusplus
}
#endif
#endif
