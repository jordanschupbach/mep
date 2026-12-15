#include "editor.h"
#include "lua_bind_syntax.h"
#include "lua_bind_workspace.h"
#include "lua_env.h"
#include "lua.h"

BufferCore *lua_syntax_current_buffer(lua_State *lua) {
    EditorState *e = lua_env_editor(lua);
    return ed_buffer_at(e, (size_t)ed_current_buffer_id(e));
}

int lua_syntax_current_buffer_id(lua_State *lua) { return ed_current_buffer_id(lua_env_editor(lua)); }
int lua_syntax_current_row(lua_State *lua) { return ed_cursor(lua_env_editor(lua)).row; }

int lua_workspace_resolve(const EditorState *state, const char *arg, bool project) {
    EditorState *e = (EditorState *)state;
    return project ? ed_resolve_project_arg(e, sv_from_cstr(arg)) : ed_resolve_workspace_arg(e, sv_from_cstr(arg));
}

void lua_workspace_create(EditorState *e, const char *name, bool attach) {
    ed_workspace_create(e, sv_from_cstr(name), attach);
}

bool lua_workspace_switch(EditorState *e, int id, bool project) {
    return project ? ed_project_switch(e, id) : ed_workspace_switch(e, id);
}

void lua_workspace_remove(EditorState *e, const char *name, bool force) {
    ed_workspace_remove(e, sv_from_cstr(name), force);
}

bool lua_workspace_reset(EditorState *e, int id, bool force) { return ed_workspace_reset(e, id, force); }

bool lua_workspace_rename(EditorState *e, int id, const char *name) {
    return ed_workspace_rename(e, id, sv_from_cstr(name));
}

int lua_workspace_project_load(EditorState *e, const char *path, bool *restored) {
    return ed_project_load(e, sv_from_cstr(path), restored);
}

bool lua_workspace_project_close(EditorState *e, int id, bool force) { return ed_project_close(e, id, force); }

bool lua_workspace_persist(EditorState *e, int project, bool save) {
    return save ? ed_save_workspace_state(e, project) : ed_restore_workspace_state(e, project, false, true);
}

void lua_workspace_adopt(EditorState *e, const char *path) { ed_workspace_adopt(e, sv_from_cstr(path)); }
void lua_workspace_prune(EditorState *e) { ed_workspace_prune(e); }
