// mep.spell_* -- the spell checker behind kBuiltinSpell (the editor's
// SpellChecker through editor_bridge.h).

#include "lua_bind_spell.h"

#include <ctype.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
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

// What mep.spell_scan last saw: each row's text and its misspelled words, as
// 1-based first and last columns in pairs. An edit changes a row or two, so
// only the rows between the unchanged head and tail are looked up again.
typedef struct SpellRow {
    Str text;
    int *items;  // columns
    size_t len, cap;
} SpellRow;
static struct {
    SpellRow *items;
    size_t len, cap;
} g_scan;
static const EditorState *g_scan_editor;

static void spell_row_free(SpellRow *row) {
    str_free(&row->text);
    free(row->items);
}

// A word is a run of letters and apostrophes, less the apostrophes at its ends.
static SpellRow spell_row(EditorState *editor, StrView line) {
    SpellRow row = {.text = str_from(line)};
    for (size_t i = 0; i < line.len;) {
        if (!isalpha((unsigned char)line.ptr[i])) {
            i++;
            continue;
        }
        const size_t start = i;
        while (i < line.len && (isalpha((unsigned char)line.ptr[i]) || line.ptr[i] == '\'')) i++;
        size_t end = i;
        while (line.ptr[end - 1] == '\'') end--;
        if (editor_spell_is_bad(editor, sv_make(line.ptr + start, end - start))) {
            array_push(&row, (int)start + 1);
            array_push(&row, (int)end);
        }
    }
    return row;
}

/**
 * @brief Implements mep.spell_scan([reset]): the current buffer's misspelled words, from the last scan where rows
 * are unchanged; `reset` looks every word up again (the dictionary changed).
 * @return Number of values pushed (1: array of {row, first, last, first, last, ...}, 1-based, for rows with any).
 */
int l_spell_scan(lua_State *L) {
    EditorState *editor = lua_env_editor(L);
    const StrList *lines = &editor_cur_buffer(editor)->lines;
    if (lua_toboolean(L, 1) || g_scan_editor != editor) {
        for (size_t i = 0; i < g_scan.len; i++) spell_row_free(&g_scan.items[i]);
        g_scan.len = 0;
        g_scan_editor = editor;
    }
    const size_t old = g_scan.len, now = lines->len, shorter = old < now ? old : now;
    size_t head = 0, tail = 0;
    while (head < shorter && sv_eq(str_view(&g_scan.items[head].text), str_view(&lines->items[head]))) head++;
    while (tail < shorter - head && sv_eq(str_view(&g_scan.items[old - 1 - tail].text), str_view(&lines->items[now - 1 - tail])))
        tail++;
    for (size_t i = head; i < old - tail; i++) spell_row_free(&g_scan.items[i]);
    array_reserve(&g_scan, now);
    if (tail && old != now) memmove(&g_scan.items[now - tail], &g_scan.items[old - tail], tail * sizeof *g_scan.items);
    g_scan.len = now;
    for (size_t i = head; i < now - tail; i++) g_scan.items[i] = spell_row(editor, str_view(&lines->items[i]));

    lua_newtable(L);
    lua_Integer n = 0;
    for (size_t i = 0; i < now; i++) {
        const SpellRow *row = &g_scan.items[i];
        if (!row->len) continue;
        lua_createtable(L, (int)row->len + 1, 0);
        lua_pushinteger(L, (lua_Integer)i + 1);
        lua_rawseti(L, -2, 1);
        for (size_t k = 0; k < row->len; k++) {
            lua_pushinteger(L, row->items[k]);
            lua_rawseti(L, -2, (lua_Integer)k + 2);
        }
        lua_rawseti(L, -2, ++n);
    }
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
