#ifndef MEP_LUA_BIND_WORKSPACE_H
#define MEP_LUA_BIND_WORKSPACE_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;
int l_workspace_list(struct lua_State *lua);
int l_workspace_current(struct lua_State *lua);
int l_workspace_root(struct lua_State *lua);
int l_project_current(struct lua_State *lua);
int l_project_loaded_list(struct lua_State *lua);
int l_workspace_new(struct lua_State *lua);
int l_workspace_switch(struct lua_State *lua);
int l_workspace_delete(struct lua_State *lua);
int l_workspace_reset(struct lua_State *lua);
int l_workspace_rename(struct lua_State *lua);
int l_workspace_next(struct lua_State *lua);
int l_workspace_previous(struct lua_State *lua);
int l_project_load(struct lua_State *lua);
int l_project_switch(struct lua_State *lua);
int l_project_close(struct lua_State *lua);
int l_project_next(struct lua_State *lua);
int l_project_previous(struct lua_State *lua);
int l_workspace_state_save(struct lua_State *lua);
int l_workspace_state_restore(struct lua_State *lua);
int l_workspace_adopt(struct lua_State *lua);
int l_workspace_prune(struct lua_State *lua);
int l_workspace_set_git_dirty(struct lua_State *lua);
int l_workspace_set_restore(struct lua_State *lua);
int l_workspace_set_restore_layouts(struct lua_State *lua);

struct EditorState;
int lua_workspace_resolve(const struct EditorState *state, const char *arg, bool project);
void lua_workspace_create(struct EditorState *state, const char *name, bool attach);
bool lua_workspace_switch(struct EditorState *state, int id, bool project);
void lua_workspace_remove(struct EditorState *state, const char *name, bool force);
bool lua_workspace_reset(struct EditorState *state, int id, bool force);
bool lua_workspace_rename(struct EditorState *state, int id, const char *name);
int lua_workspace_project_load(struct EditorState *state, const char *path, bool *restored);
bool lua_workspace_project_close(struct EditorState *state, int id, bool force);
bool lua_workspace_persist(struct EditorState *state, int project, bool save);
void lua_workspace_adopt(struct EditorState *state, const char *path);
void lua_workspace_prune(struct EditorState *state);

#ifdef __cplusplus
}
#endif

#endif
