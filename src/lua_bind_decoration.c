// mep.deco_add / mep.buffer_deco_add / mep.ns_decorations: buffer
// decorations (editor_decoration.c) from Lua option tables.

#include "lua_bind_decoration.h"

#include "editor_bridge.h"
#include "editor_decoration.h"
#include "editor_state.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

#include <stdio.h>

// Pushes opts.<field> and returns its stack slot when it is a string or a
// number, else pops it and returns 0. The value stays on the stack (so the
// text stays alive) until the reader has made every check.
static int keep_string_field(lua_State *L, int idx, const char *field) {
    lua_getfield(L, idx, field);
    if (lua_isstring(L, -1)) {
        lua_tostring(L, -1);  // a number becomes its string in place, as before
        return lua_gettop(L);
    }
    lua_pop(L, 1);
    return 0;
}

static int opt_int_field(lua_State *L, int idx, const char *field, lua_Integer def) {
    lua_getfield(L, idx, field);
    const int v = (int)luaL_optinteger(L, -1, def);
    lua_pop(L, 1);
    return v;
}

static bool bool_field(lua_State *L, int idx, const char *field) {
    lua_getfield(L, idx, field);
    const bool v = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return v;
}

static void take_string(lua_State *L, int slot, Str *out) {
    if (slot) str_set(out, sv_from_cstr(lua_tostring(L, slot)));
}

// Parses a decoration options table (row, col_start/col_end, styling flags,
// hl_group, virtual text, sign, priority, color swatch) into `d`, which it
// initializes. Every luaL_opt* check runs before the first allocation.
static void read_decoration(lua_State *L, int idx, Decoration *d) {
    luaL_checkstack(L, 8, NULL);
    const int top = lua_gettop(L);
    editor_decoration_init(d);
    d->row = opt_int_field(L, idx, "row", 1) - 1;
    d->col_start = opt_int_field(L, idx, "col_start", 1) - 1;
    d->col_end = opt_int_field(L, idx, "col_end", d->col_start + 1) - 1;
    d->whole_line = bool_field(L, idx, "whole_line");
    d->underline = bool_field(L, idx, "underline");
    d->bold = bool_field(L, idx, "bold");
    d->italic = bool_field(L, idx, "italic");
    d->strikethrough = bool_field(L, idx, "strikethrough");
    const int hl_group = keep_string_field(L, idx, "hl_group");
    const int virt_text = keep_string_field(L, idx, "virt_text");
    const int virt_text_hl = keep_string_field(L, idx, "virt_text_hl");
    d->virt_overlay = bool_field(L, idx, "virt_overlay");
    d->virt_text_eol = bool_field(L, idx, "virt_text_eol");
    const int sign = keep_string_field(L, idx, "sign");
    const int sign_hl = keep_string_field(L, idx, "sign_hl");
    const int sign_shape = keep_string_field(L, idx, "sign_shape");
    d->sign_badge = bool_field(L, idx, "sign_badge");
    d->priority = opt_int_field(L, idx, "priority", 0);
    // color = {r, g, b}: a colorizer swatch (Phase 13) -- a literal RGB
    // square drawn at col_start, bypassing the named-highlight-group
    // system (hl_group) entirely, since the point is showing the *exact*
    // parsed color rather than its nearest theme role.
    lua_getfield(L, idx, "color");
    if (lua_istable(L, -1)) {
        d->has_swatch = true;
        lua_rawgeti(L, -1, 1);
        d->swatch_color.r = (unsigned char)luaL_optinteger(L, -1, 0);
        lua_pop(L, 1);
        lua_rawgeti(L, -1, 2);
        d->swatch_color.g = (unsigned char)luaL_optinteger(L, -1, 0);
        lua_pop(L, 1);
        lua_rawgeti(L, -1, 3);
        d->swatch_color.b = (unsigned char)luaL_optinteger(L, -1, 0);
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    take_string(L, hl_group, &d->hl_group);
    take_string(L, virt_text, &d->virt_text);
    take_string(L, virt_text_hl, &d->virt_text_hl);
    take_string(L, sign, &d->sign);
    take_string(L, sign_hl, &d->sign_hl);
    take_string(L, sign_shape, &d->sign_shape);
    lua_settop(L, top);
}

/**
 * @brief Implements mep.deco_add(ns, opts): adds a decoration (highlight/virtual text/sign) under a namespace and returns its id.
 * @param L Lua state; arg 1 is the namespace id, arg 2 the decoration options table.
 * @return Number of values pushed (1: the new decoration's id).
 */
int l_deco_add(lua_State *L) {
    int ns = (int)luaL_checkinteger(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    Decoration d;
    read_decoration(L, 2, &d);
    const int id = editor_decoration_add(lua_env_editor(L), ns, &d);
    editor_decoration_free(&d);
    lua_pushinteger(L, id);
    return 1;
}

/**
 * @brief Implements mep.buffer_deco_add(buffer_id, ns, opts): adds a decoration to a specific (possibly background) buffer.
 * @param L Lua state; arg 1 is the buffer id, arg 2 the namespace id, arg 3 the decoration options table.
 * @return Number of values pushed (1: the new decoration's id).
 */
int l_buffer_deco_add(lua_State *L) {
    int buffer_id = (int)luaL_checkinteger(L, 1);
    int ns = (int)luaL_checkinteger(L, 2);
    luaL_checktype(L, 3, LUA_TTABLE);
    Decoration d;
    read_decoration(L, 3, &d);
    const int id = editor_decoration_add_to_buffer(lua_env_editor(L), buffer_id, ns, &d);
    editor_decoration_free(&d);
    lua_pushinteger(L, id);
    return 1;
}

static void append_str(Str *line, const Str *s) {
    str_push(line, '|');
    str_append(line, sv_make(s->ptr, s->len));
}

static void push_decoration_line(lua_State *L, const Decoration *d) {
    char nums[256];
    snprintf(nums, sizeof nums, "%d|%d|%d|%d|%d%d%d%d|%d%d|%d|%d|%d%d%d%d|%g|%g", d->row, d->col_start, d->col_end,
             d->priority, d->whole_line, d->underline, d->bold, d->italic, d->virt_overlay, d->virt_text_eol,
             d->sign_badge, d->strikethrough, d->has_swatch, d->has_fg_color, d->conceal, d->bg_fill,
             (double)d->virt_scale, (double)d->virt_raise);
    Str line = str_from_cstr(nums);
    append_str(&line, &d->hl_group);
    append_str(&line, &d->virt_text);
    append_str(&line, &d->virt_text_hl);
    append_str(&line, &d->sign);
    append_str(&line, &d->sign_hl);
    append_str(&line, &d->sign_shape);
    append_str(&line, &d->virt_family);
    lua_pushlstring(L, str_cstr(&line), line.len);
    str_free(&line);
}

/**
 * @brief Implements mep.ns_version(ns): a number that changes whenever `ns` may have changed in the current buffer.
 * @return Number of values pushed (1: the number; 0 with nothing there).
 */
int l_ns_version(lua_State *L) {
    const int ns = (int)luaL_checkinteger(L, 1);
    const DecorationList *list = editor_decorations_find(editor_current_buffer_decorations(lua_env_editor(L)), ns);
    lua_pushinteger(L, list ? (lua_Integer)list->version : 0);
    return 1;
}

// mep.ns_decorations(ns) -> array of strings: every decoration of `ns` in
// the current buffer, in insertion order, each as one line holding all of
// its fields but its id (row first). For tests that compare two ways of
// producing a namespace's decorations -- MepmlScan's patch against its
// full scan, say -- where insertion order within a row is what the
// renderer sees and the ids never match.
/**
 * @brief Implements mep.ns_decorations(ns): the current buffer's decorations in `ns`, one descriptive string each.
 * @param L Lua state; arg 1 is the namespace id.
 * @return Number of values pushed (1: an array of strings).
 */
int l_ns_decorations(lua_State *L) {
    const int ns = (int)luaL_checkinteger(L, 1);
    const DecorationList *list = editor_decorations_find(editor_current_buffer_decorations(lua_env_editor(L)), ns);
    lua_newtable(L);
    lua_Integer n = 0;
    for (size_t row = 0; list && row < list->span_rows; ++row)
        for (size_t i = 0; i < list->spans[row].len; ++i) {
            const Decoration d = editor_decorations_span(list, (int)row, &list->spans[row].items[i]);
            push_decoration_line(L, &d);
            lua_rawseti(L, -2, ++n);
        }
    for (size_t i = 0; list && i < list->len; ++i) {
        push_decoration_line(L, &list->items[i]);
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}
