#ifndef MEP_LUA_BIND_EXEC_H
#define MEP_LUA_BIND_EXEC_H

#include "base/str.h"

struct EditorState;
struct lua_State;

#ifdef __cplusplus
extern "C" {
#endif

bool lua_exec_browser_open(struct EditorState *editor, const char *target, Str *why);
bool lua_exec_browser_action(struct EditorState *editor, const char *action, const char *arg);
int lua_exec_current_buffer(const struct EditorState *editor);

int l_browser_open(struct lua_State *lua);
int l_browser(struct lua_State *lua);
int l_browser_url(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
