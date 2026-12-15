#include "editor_notify.h"
#include "lua.h"
#include "lua_bind_html.h"
#include "lua_env.h"

static int unavailable(lua_State *L) {
    const StrView message = SV_LIT("The HTML pane is not in the pure-C build yet");
    editor_notify_push(lua_env_editor(L), message, EDITOR_NOTIFY_ERROR, SV_LIT(""), NULL, 0, 0, 0, false);
    lua_pushnil(L);
    lua_pushlstring(L, message.ptr, message.len);
    return 2;
}

int l_html_view_toggle(lua_State *L) { return unavailable(L); }
int l_html_open(lua_State *L) { return unavailable(L); }
int l_html_reload(lua_State *L) { return unavailable(L); }
int l_html_navigate(lua_State *L) { return unavailable(L); }
int l_html_omnibar_edit(lua_State *L) { return unavailable(L); }
int l_html_search(lua_State *L) { return unavailable(L); }

// Passive queries must remain quiet when called on a normal text buffer.
int l_html_current_origin(lua_State *L) {
    lua_pushnil(L);
    return 1;
}
int l_html_title(lua_State *L) {
    lua_pushnil(L);
    return 1;
}
int l_html_settle(lua_State *L) {
    lua_pushboolean(L, 0);
    return 1;
}
int l_html_source_lines(lua_State *L) {
    lua_pushnil(L);
    return 1;
}
int l_html_find(lua_State *L) {
    lua_newtable(L);
    return 1;
}
int l_html_preview_match(lua_State *L) {
    (void)L;
    return 0;
}
int l_html_goto_match(lua_State *L) {
    (void)L;
    return 0;
}
int l_html_scroll_to(lua_State *L) {
    (void)L;
    return 0;
}
