#ifndef MEP_LUA_BIND_NOTEBOOK_H
#define MEP_LUA_BIND_NOTEBOOK_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_notebook_is_buffer(struct lua_State *lua);
int l_notebook_run_cell(struct lua_State *lua);
int l_notebook_run_all(struct lua_State *lua);
int l_notebook_run_and_advance(struct lua_State *lua);
int l_notebook_run_and_insert(struct lua_State *lua);
int l_notebook_interrupt(struct lua_State *lua);
int l_notebook_restart_kernel(struct lua_State *lua);
int l_notebook_clear_outputs(struct lua_State *lua);
int l_notebook_insert_cell(struct lua_State *lua);
int l_notebook_delete_cell(struct lua_State *lua);
int l_notebook_set_cell_type(struct lua_State *lua);
int l_notebook_move_cell(struct lua_State *lua);
int l_notebook_cell_index(struct lua_State *lua);
int l_notebook_cell_count(struct lua_State *lua);
int l_notebook_format(struct lua_State *lua);
int l_notebook_cell_type(struct lua_State *lua);
int l_notebook_goto_cell(struct lua_State *lua);
int l_notebook_set_python(struct lua_State *lua);
int l_notebook_set_fig_path(struct lua_State *lua);
int l_notebook_open_figure(struct lua_State *lua);
int l_notebook_figure_path(struct lua_State *lua);
int l_notebook_set_kernels(struct lua_State *lua);
int l_notebook_kernels(struct lua_State *lua);
int l_notebook_cell_kernel(struct lua_State *lua);
int l_notebook_set_cell_kernel(struct lua_State *lua);
int l_notebook_default_kernel(struct lua_State *lua);
int l_notebook_cell_language(struct lua_State *lua);
int l_notebook_lsp_context(struct lua_State *lua);
int l_notebook_status(struct lua_State *lua);
int l_notebook_cell_outputs(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
