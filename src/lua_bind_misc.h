#ifndef MEP_LUA_BIND_MISC_H
#define MEP_LUA_BIND_MISC_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_stt_set_recording(struct lua_State *lua);
int l_ui_confirm(struct lua_State *lua);
int l_dap_toggle_breakpoint(struct lua_State *lua);
int l_termsend_register(struct lua_State *lua);
int l_termsend_target(struct lua_State *lua);
int l_termsend_unregister(struct lua_State *lua);
int l_setenv(struct lua_State *lua);
int l_unsetenv(struct lua_State *lua);
int l_direnv_set_active(struct lua_State *lua);
int l_direnv_set_pending(struct lua_State *lua);
int l_direnv_pending(struct lua_State *lua);
int l_file_preview_visual(struct lua_State *lua);
int l_file_preview_clear(struct lua_State *lua);
int l_roam_graph_close(struct lua_State *lua);
int l_project_add(struct lua_State *lua);
int l_project_remove(struct lua_State *lua);
int l_workspace_set_worktree_dir(struct lua_State *lua);
int l_workspace_change_epoch(struct lua_State *lua);
int l_colorize(struct lua_State *lua);
int l_hint_jump(struct lua_State *lua);
int l_quick_jump(struct lua_State *lua);
int l_quick_jump_pick(struct lua_State *lua);
int l_titlebar_supported(struct lua_State *lua);
int l_titlebar_visible(struct lua_State *lua);
int l_titlebar_set_visible(struct lua_State *lua);
int l_file_preview_text(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
