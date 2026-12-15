// mep.office_* -- the office document viewer/editor (editor_office.c).

#include "lua_bind_office.h"

#include "editor_bridge.h"
#include "editor_notify.h"
#include "editor_office.h"
#include "editor_state.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

#include <stdio.h>
#include <stdlib.h>

// mep.office_theme([on]) -> on: theme colours (Ctrl-R) set, or read.
// On, the current pane's document is drawn as the editor's page; off, as
// its own white paper.
int l_office_theme(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    OfficeSession *s = editor_office_find(ed, editor_current_buffer_id(ed));
    if (!s) return luaL_error(L, "not an office document buffer (open a .docx, .odt or .rtf)");
    if (!lua_isnoneornil(L, 1)) s->theme_colors = lua_toboolean(L, 1) != 0;
    lua_pushboolean(L, s->theme_colors);
    return 1;
}

static void notify(EditorState *ed, StrView message, EditorNotifyLevel level) {
    editor_notify_push(ed, message, level, sv_make("", 0), NULL, 0, 0, 0, false);
}

// mep.office_reload(path): re-reads local file `path` (docx or odt) and
// re-decodes it INTO the current pane's existing OfficeSession in place
// (Editor::ReloadOfficeBuffer) -- same role mep.html_reload/mep.pdf_reload
// play for their own formats. A no-op (with a notification) if the
// current pane isn't an office pane, or if `path` can't be read.
int l_office_reload(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    EditorState *ed = lua_env_editor(L);
#if !defined(__EMSCRIPTEN__)
    const int buffer_id = editor_current_buffer_id(ed);
    if (!editor_office_find(ed, buffer_id)) {
        notify(ed, SV_LIT("Not an office document pane"), EDITOR_NOTIFY_WARN);
        return 0;
    }
    // Read as std::ifstream did: a path that opens reads whatever it yields.
    FILE *in = fopen(path, "rb");
    if (!in) {
        Str message = str_printf("Can't open \"%s\"", path);
        notify(ed, sv_make(message.ptr, message.len), EDITOR_NOTIFY_ERROR);
        str_free(&message);
        return 0;
    }
    Str bytes = STR_INIT;
    char chunk[65536];
    size_t got;
    while ((got = fread(chunk, 1, sizeof chunk, in)) > 0) str_append_n(&bytes, chunk, got);
    fclose(in);
    editor_office_reload(ed, buffer_id, sv_from_cstr(path), (const unsigned char *)bytes.ptr, bytes.len);
    str_free(&bytes);
#else
    notify(ed, SV_LIT("mep.office_reload: not supported in the wasm build"), EDITOR_NOTIFY_ERROR);
#endif
    return 0;
}
