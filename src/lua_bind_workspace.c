#include "lua_bind_workspace.h"

#include "editor_state.h"
#include "editor_workspace.h"
#include "lua_bind_terminal.h"
#include "lua.h"
#include "lauxlib.h"

static void push_workspace(lua_State *L, const Workspace *ws, bool active, int index) {
    lua_newtable(L);
    lua_pushinteger(L, ws->id);
    lua_setfield(L, -2, "id");
    lua_pushstring(L, str_cstr(&ws->name));
    lua_setfield(L, -2, "name");
    lua_pushstring(L, str_cstr(&ws->root));
    lua_setfield(L, -2, "root");
    lua_pushstring(L, str_cstr(&ws->branch));
    lua_setfield(L, -2, "branch");
    lua_pushboolean(L, ws->primary);
    lua_setfield(L, -2, "primary");
    lua_pushboolean(L, ws->creating);
    lua_setfield(L, -2, "creating");
    lua_pushboolean(L, ws->git_dirty);
    lua_setfield(L, -2, "git_dirty");
    lua_pushboolean(L, ws->layout_restored);
    lua_setfield(L, -2, "layout_restored");
    lua_pushboolean(L, active);
    lua_setfield(L, -2, "active");
    lua_pushinteger(L, index);
    lua_setfield(L, -2, "index");
}

static void push_project(lua_State *L, const Project *p, bool active, int index) {
    lua_newtable(L);
    lua_pushinteger(L, p->id);
    lua_setfield(L, -2, "id");
    lua_pushstring(L, str_cstr(&p->name));
    lua_setfield(L, -2, "name");
    lua_pushstring(L, str_cstr(&p->root));
    lua_setfield(L, -2, "root");
    lua_pushboolean(L, p->is_git);
    lua_setfield(L, -2, "is_git");
    lua_pushstring(L, str_cstr(&p->git_toplevel));
    lua_setfield(L, -2, "git_toplevel");
    lua_pushinteger(L, (lua_Integer)p->workspaces.len);
    lua_setfield(L, -2, "workspace_count");
    lua_pushboolean(L, active);
    lua_setfield(L, -2, "active");
    lua_pushinteger(L, index);
    lua_setfield(L, -2, "index");
}

static const Project *active_project(lua_State *lua) {
    const EditorState *editor = lua_binding_editor(lua);
    return &editor->projects_.items[editor->active_project_];
}

int l_workspace_list(lua_State *lua) {
    const Project *project = active_project(lua);
    lua_newtable(lua);
    for (size_t i = 0; i < project->workspaces.len; ++i) {
        push_workspace(lua, &project->workspaces.items[i], (int)i == project->active_workspace, (int)i + 1);
        lua_rawseti(lua, -2, (lua_Integer)i + 1);
    }
    return 1;
}

int l_workspace_current(lua_State *lua) {
    const Project *project = active_project(lua);
    const int index = project->active_workspace;
    push_workspace(lua, &project->workspaces.items[index], true, index + 1);
    return 1;
}

int l_workspace_root(lua_State *lua) {
    const Project *project = active_project(lua);
    lua_pushstring(lua, str_cstr(&project->workspaces.items[project->active_workspace].root));
    return 1;
}

int l_project_current(lua_State *lua) {
    const EditorState *editor = lua_binding_editor(lua);
    const int index = editor->active_project_;
    push_project(lua, &editor->projects_.items[index], true, index + 1);
    return 1;
}

int l_project_loaded_list(lua_State *lua) {
    const EditorState *editor = lua_binding_editor(lua);
    lua_newtable(lua);
    for (size_t i = 0; i < editor->projects_.len; ++i) {
        push_project(lua, &editor->projects_.items[i], (int)i == editor->active_project_, (int)i + 1);
        lua_rawseti(lua, -2, (lua_Integer)i + 1);
    }
    return 1;
}

static Workspace *find_workspace(EditorState *editor, int id) {
    size_t project, workspace;
    if (!editor_workspace_indices(editor, id, &project, &workspace)) return NULL;
    return &editor->projects_.items[project].workspaces.items[workspace];
}

static int workspace_id(lua_State *lua, bool project) {
    EditorState *editor = lua_binding_editor(lua);
    if (lua_isnoneornil(lua, 1)) {
        const Project *active = active_project(lua);
        return project ? active->id : active->workspaces.items[active->active_workspace].id;
    }
    if (lua_isinteger(lua, 1)) {
        const int id = (int)lua_tointeger(lua, 1);
        if (project) return editor_workspace_project_index(editor, id) >= 0 ? id : -1;
        return find_workspace(editor, id) ? id : -1;
    }
    const char *name = lua_tostring(lua, 1);
    return name ? lua_workspace_resolve(editor, name, project) : -1;
}

int l_workspace_new(lua_State *lua) {
    const char *name = luaL_checkstring(lua, 1);
    lua_workspace_create(lua_binding_editor(lua), name, lua_toboolean(lua, 2));
    return 0;
}

static int switch_to(lua_State *lua, bool project) {
    const int id = workspace_id(lua, project);
    lua_pushboolean(lua, id >= 0 && lua_workspace_switch(lua_binding_editor(lua), id, project));
    return 1;
}

int l_workspace_switch(lua_State *lua) { return switch_to(lua, false); }
int l_project_switch(lua_State *lua) { return switch_to(lua, true); }

int l_workspace_delete(lua_State *lua) {
    EditorState *editor = lua_binding_editor(lua);
    const char *name = "";
    if (lua_isinteger(lua, 1)) {
        const Workspace *workspace = find_workspace(editor, (int)lua_tointeger(lua, 1));
        if (!workspace) {
            lua_pushboolean(lua, false);
            return 1;
        }
        name = str_cstr(&workspace->name);
    } else {
        const char *argument = lua_tostring(lua, 1);
        if (argument) name = argument;
    }
    const size_t before = active_project(lua)->workspaces.len;
    lua_workspace_remove(editor, name, lua_toboolean(lua, 2));
    lua_pushboolean(lua, active_project(lua)->workspaces.len < before);
    return 1;
}

int l_workspace_reset(lua_State *lua) {
    EditorState *editor = lua_binding_editor(lua);
    const Project *project = active_project(lua);
    const int id = project->workspaces.items[project->active_workspace].id;
    const bool reset = lua_workspace_reset(editor, id, lua_toboolean(lua, 1));
    lua_pushboolean(lua, reset);
    if (reset) return 1;
    lua_pushstring(lua, str_cstr(&editor->status_message_));
    return 2;
}

int l_workspace_rename(lua_State *lua) {
    const int id = workspace_id(lua, false);
    const char *name = luaL_checkstring(lua, 2);
    lua_pushboolean(lua, id >= 0 && lua_workspace_rename(lua_binding_editor(lua), id, name));
    return 1;
}

static int switch_neighbor(lua_State *lua, bool project, bool forward) {
    EditorState *editor = lua_binding_editor(lua);
    const int id = project ? editor_workspace_neighbor_project_id(editor, forward)
                           : editor_workspace_neighbor_id(active_project(lua), forward);
    if (id >= 0) lua_workspace_switch(editor, id, project);
    return 0;
}

int l_workspace_next(lua_State *lua) { return switch_neighbor(lua, false, true); }
int l_workspace_previous(lua_State *lua) { return switch_neighbor(lua, false, false); }
int l_project_next(lua_State *lua) { return switch_neighbor(lua, true, true); }
int l_project_previous(lua_State *lua) { return switch_neighbor(lua, true, false); }

int l_project_load(lua_State *lua) {
    const char *path = luaL_checkstring(lua, 1);
    bool restored = false;
    const int id = lua_workspace_project_load(lua_binding_editor(lua), path, &restored);
    if (id < 0) lua_pushnil(lua);
    else lua_pushinteger(lua, id);
    lua_pushboolean(lua, id >= 0 && restored);
    return 2;
}

int l_project_close(lua_State *lua) {
    const int id = workspace_id(lua, true);
    lua_pushboolean(lua, id >= 0 && lua_workspace_project_close(lua_binding_editor(lua), id, lua_toboolean(lua, 2)));
    return 1;
}

static int persist(lua_State *lua, bool save) {
    const int id = active_project(lua)->id;
    lua_pushboolean(lua, lua_workspace_persist(lua_binding_editor(lua), id, save));
    return 1;
}

int l_workspace_state_save(lua_State *lua) { return persist(lua, true); }
int l_workspace_state_restore(lua_State *lua) { return persist(lua, false); }

int l_workspace_adopt(lua_State *lua) {
    const char *path = luaL_checkstring(lua, 1);
    lua_workspace_adopt(lua_binding_editor(lua), path);
    return 0;
}

int l_workspace_prune(lua_State *lua) {
    lua_workspace_prune(lua_binding_editor(lua));
    return 0;
}

int l_workspace_set_git_dirty(lua_State *lua) {
    const int id = (int)luaL_checkinteger(lua, 1);
    Workspace *workspace = find_workspace(lua_binding_editor(lua), id);
    if (workspace) workspace->git_dirty = lua_toboolean(lua, 2);
    return 0;
}

int l_workspace_set_restore(lua_State *lua) {
    lua_binding_editor(lua)->restore_workspaces_ = lua_toboolean(lua, 1);
    return 0;
}

int l_workspace_set_restore_layouts(lua_State *lua) {
    lua_binding_editor(lua)->restore_layouts_ = lua_toboolean(lua, 1);
    return 0;
}
