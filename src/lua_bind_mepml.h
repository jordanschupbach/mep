#ifndef MEP_LUA_BIND_MEPML_H
#define MEP_LUA_BIND_MEPML_H

// mep.mepml_* and mep.a11y (lua_bind_mepml.c, lua_bind_mepml_export.c).

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_mepml_run_cache(struct lua_State *lua);
int l_mepml_export_html(struct lua_State *lua);
int l_mepml_export(struct lua_State *lua);
int l_mepml_export_path(struct lua_State *lua);
int l_mepml_post_script(struct lua_State *lua);
int l_mepml_import(struct lua_State *lua);
int l_mepml_convert_text(struct lua_State *lua);
int l_mepml_citations(struct lua_State *lua);
int l_mepml_scan(struct lua_State *lua);
int l_mepml_video_toggle(struct lua_State *lua);
int l_mepml_folds(struct lua_State *lua);
int l_mepml_block_at(struct lua_State *lua);
int l_mepml_code_blocks(struct lua_State *lua);
int l_mepml_parse_ready(struct lua_State *lua);
int l_mepml_tables_stale(struct lua_State *lua);
int l_mepml_ts_code_blocks(struct lua_State *lua);
int l_mepml_outline(struct lua_State *lua);
int l_mepml_splice_results(struct lua_State *lua);
int l_mepml_terminal_start(struct lua_State *lua);
int l_mepml_gui_start(struct lua_State *lua);
int l_mepml_web_start(struct lua_State *lua);
int l_mepml_terminal_stop(struct lua_State *lua);
int l_mepml_terminal_focus(struct lua_State *lua);
int l_mepml_link_at(struct lua_State *lua);
int l_mepml_header_toggle(struct lua_State *lua);
int l_mepml_tab_cycle(struct lua_State *lua);
int l_mepml_raw_toggle(struct lua_State *lua);
int l_mepml_raw(struct lua_State *lua);
int l_mepml_view_toggle(struct lua_State *lua);
int l_mepml_view(struct lua_State *lua);
int l_mepml_present(struct lua_State *lua);
int l_mepml_present_stop(struct lua_State *lua);
int l_mepml_present_goto(struct lua_State *lua);
int l_mepml_present_caret(struct lua_State *lua);
int l_mepml_present_info(struct lua_State *lua);
int l_mepml_present_warm(struct lua_State *lua);
int l_a11y(struct lua_State *lua);
int l_mepml_diagnostics(struct lua_State *lua);
int l_mepml_alt_popup_toggle(struct lua_State *lua);
int l_mepml_alt_popup_visible(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
