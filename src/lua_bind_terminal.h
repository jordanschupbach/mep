#ifndef MEP_LUA_BIND_TERMINAL_H
#define MEP_LUA_BIND_TERMINAL_H

#include "base/str.h"

struct EditorState;
struct lua_State;

#ifdef __cplusplus
extern "C" {
#endif

struct EditorState *lua_binding_editor(struct lua_State *lua);
void lua_terminal_open_shell(struct EditorState *editor, const char *command);
void lua_terminal_open_argv(struct EditorState *editor, const char *const *argv, size_t argc, StrView program,
                            const char *title);
double lua_terminal_now(void);

int l_terminal_here(struct lua_State *lua);
int l_terminal_here_argv(struct lua_State *lua);
int l_is_terminal_buffer(struct lua_State *lua);
int l_terminal_write(struct lua_State *lua);
int l_terminal_run_timer(struct lua_State *lua);
int l_terminal_paste(struct lua_State *lua);
int l_terminal_info(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
