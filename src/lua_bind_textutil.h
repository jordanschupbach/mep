#ifndef MEP_LUA_BIND_TEXTUTIL_H
#define MEP_LUA_BIND_TEXTUTIL_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_python_doc_format(struct lua_State *lua);
int l_ts_captures(struct lua_State *lua);
int l_ts_fold_ranges(struct lua_State *lua);
int l_ts_structure(struct lua_State *lua);
int l_rmd_chunks(struct lua_State *lua);
int l_math_render_fast(struct lua_State *lua);
int l_tex_command(struct lua_State *lua);
int l_tex_system_command_names(struct lua_State *lua);
int l_tex_error_line(struct lua_State *lua);
int l_url_normalize(struct lua_State *lua);
int l_url_resolve(struct lua_State *lua);
int l_doc_export_html_to_latex(struct lua_State *lua);
int l_doc_export_html_to_odt(struct lua_State *lua);
int l_ansi_render(struct lua_State *lua);
int l_leetcode_html_to_text(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
