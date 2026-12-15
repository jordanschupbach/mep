// mep.spell_* -- the spell checker behind kBuiltinSpell (the C++ editor's
// SpellChecker through editor_bridge.h).

#include "lua_bind_spell.h"

#include "editor_bridge.h"
#include "editor_state.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

// mep.spell_ready() -> bool. False until the wordlist has loaded (in which
// case the Lua module skips all squiggle/correction work).
int l_spell_ready(lua_State *L) {
    lua_pushboolean(L, editor_spell_ready(lua_env_editor(L)));
    return 1;
}

// mep.spell_bad(word) -> bool. True if `word` should be flagged.
int l_spell_bad(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    lua_pushboolean(L, editor_spell_is_bad(lua_env_editor(L), sv_make(s, len)));
    return 1;
}

// mep.spell_suggest(word) -> { "best", ... }. Empty table if none.
int l_spell_suggest(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    StrList sugg = STRLIST_INIT;
    editor_spell_suggest(lua_env_editor(L), sv_make(s, len), &sugg);
    lua_createtable(L, (int)sugg.len, 0);
    for (size_t i = 0; i < sugg.len; i++) {
        lua_pushlstring(L, str_cstr(&sugg.items[i]), sugg.items[i].len);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    strlist_free(&sugg);
    return 1;
}

// mep.spell_add(word): add to the personal "good" dictionary (nvim zg).
int l_spell_add(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    editor_spell_add_good(lua_env_editor(L), sv_make(s, len));
    return 0;
}

// mep.spell_wrong(word): mark as always-misspelled (nvim zw).
int l_spell_wrong(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    editor_spell_add_wrong(lua_env_editor(L), sv_make(s, len));
    return 0;
}

// mep.spell_enabled([bool]) -> bool. With no argument, queries; with a
// boolean argument, sets and returns the new state.
int l_spell_enabled(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    if (lua_gettop(L) >= 1 && !lua_isnil(L, 1)) ed->spell_enabled_ = lua_toboolean(L, 1) != 0;
    lua_pushboolean(L, ed->spell_enabled_);
    return 1;
}

// mep.spell_fix_selection() -> count. Fixes every misspelled word in the
// current Visual selection with its top suggestion, in one undo step.
int l_spell_fix_selection(lua_State *L) {
    lua_pushinteger(L, editor_spell_fix_visual_selection(lua_env_editor(L)));
    return 1;
}

// mep.spell_fix_word() -> count (0 or 1). Fixes the word under the cursor.
int l_spell_fix_word(lua_State *L) {
    lua_pushinteger(L, editor_spell_fix_word_under_cursor(lua_env_editor(L)));
    return 1;
}
