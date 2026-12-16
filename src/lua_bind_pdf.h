#ifndef MEP_LUA_BIND_PDF_H
#define MEP_LUA_BIND_PDF_H

struct lua_State;

int l_pdf_note_latex_done(struct lua_State *lua);
int l_pdf_rasterize(struct lua_State *lua);
int l_pdf_reload(struct lua_State *lua);
int l_is_pdf_buffer(struct lua_State *lua);
int l_pdf_outline(struct lua_State *lua);
int l_pdf_goto_page(struct lua_State *lua);
int l_pdf_find(struct lua_State *lua);
int l_pdf_preview_match(struct lua_State *lua);
int l_pdf_goto_match(struct lua_State *lua);
int l_pdf_fit_page(struct lua_State *lua);
int l_pdf_current_page(struct lua_State *lua);
int l_pdf_selection(struct lua_State *lua);
int l_pdf_caret(struct lua_State *lua);
int l_pdf_caret_keys(struct lua_State *lua);
int l_pdf_yank(struct lua_State *lua);
int l_pdf_page_text(struct lua_State *lua);
int l_pdf_page_text_quality(struct lua_State *lua);
int l_pdf_page_png(struct lua_State *lua);

#endif
