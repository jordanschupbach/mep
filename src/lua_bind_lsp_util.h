#ifndef MEP_LUA_BIND_LSP_UTIL_H
#define MEP_LUA_BIND_LSP_UTIL_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_ai_json_encode_global(struct lua_State *lua);
int l_ai_json_decode_global(struct lua_State *lua);
int l_docs_signature_info(struct lua_State *lua);
int l_lsp_symbols_flatten(struct lua_State *lua);
int l_lsp_word_at_cursor(struct lua_State *lua);
int l_lsp_apply_text_edit(struct lua_State *lua);
int l_lsp_apply_edits_current_buffer(struct lua_State *lua);
int l_lsp_diag_wrap(struct lua_State *lua);
int l_lsp_filetype_global(struct lua_State *lua);
int l_lsp_abspath_global(struct lua_State *lua);
int l_cad_fem_call(struct lua_State *lua);
// Adds one mep.cad_*/mep.fem_* closure per cad_fem method to the table on top of the stack.
void lua_bind_cad_fem_register(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
