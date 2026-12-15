#ifndef MEP_LUA_BIND_FORMAT_H
#define MEP_LUA_BIND_FORMAT_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_format_python(struct lua_State *lua);
int l_format_cpp(struct lua_State *lua);
int l_format_r(struct lua_State *lua);
int l_format_maxima(struct lua_State *lua);
int l_format_nix(struct lua_State *lua);
int l_format_ocaml(struct lua_State *lua);
int l_format_apl(struct lua_State *lua);
int l_format_ruby(struct lua_State *lua);
int l_format_nim(struct lua_State *lua);
int l_format_java(struct lua_State *lua);
int l_format_kotlin(struct lua_State *lua);
int l_format_go(struct lua_State *lua);
int l_format_julia(struct lua_State *lua);
int l_format_fish(struct lua_State *lua);
int l_format_fortran(struct lua_State *lua);
int l_format_cobol(struct lua_State *lua);
int l_format_tcl(struct lua_State *lua);
int l_format_swift(struct lua_State *lua);
int l_format_octave(struct lua_State *lua);
int l_format_gap(struct lua_State *lua);
int l_format_lua(struct lua_State *lua);
int l_format_js(struct lua_State *lua);
int l_format_zig(struct lua_State *lua);
int l_format_vb(struct lua_State *lua);
int l_format_php(struct lua_State *lua);
int l_format_pascal(struct lua_State *lua);
int l_format_perl(struct lua_State *lua);
int l_pl_dialect(struct lua_State *lua);
int l_m_dialect(struct lua_State *lua);
int l_objc_header(struct lua_State *lua);
int l_format_mepml(struct lua_State *lua);
int l_format_c(struct lua_State *lua);
int l_format_lisp(struct lua_State *lua);
int l_format_clojure(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
