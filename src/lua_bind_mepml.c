// mep.mepml_* -- the mepml editor (editor_mepml*.c): scan, folds, code
// blocks, runs in results, views, the presentation, and mep.a11y.

#include "lua_bind_mepml.h"

#include "a11y_doc.h"
#include "base/str.h"
#include "editor_bridge.h"
#include "editor_buffer_core.h"
#include "editor_mepml.h"
#include "editor_mepml_present.h"
#include "editor_mepml_runs.h"
#include "editor_state.h"
#include "lua_env.h"
#include "mepml_doc.h"
#include "treesitter_extract.h"

#include "lauxlib.h"
#include "lua.h"

#include <stdlib.h>
#include <string.h>

// A 1-based row argument as a 0-based int (wrapping, as the int cast and
// the subtraction did on every supported target).
static int mepml_bind_row0(lua_Integer v) { return (int)((unsigned)(int)v - 1u); }

// The current buffer's parse (ed_mepml_parse_current).
static const MepmlDocument *mepml_bind_current(EditorState *ed, bool with_imports) {
    return &editor_mepml_parse_entry(ed, editor_mepml_host_current_buffer(ed), editor_mepml_host_current_core(ed), with_imports)
                ->doc;
}

// The strings of the array at `idx` (each up to its first NUL, as the C
// string it is read as); nothing when it is not a table.
static void mepml_bind_strings_at(lua_State *L, int idx, StrList *out) {
    if (!lua_istable(L, idx)) return;
    const lua_Integer n = (lua_Integer)lua_rawlen(L, idx);
    for (lua_Integer k = 1; k <= n; ++k) {
        lua_rawgeti(L, idx, k);
        if (lua_isstring(L, -1)) strlist_push(out, sv_from_cstr(lua_tostring(L, -1)));
        lua_pop(L, 1);
    }
}

// --- mepml (src/mepml_doc.h, editor_mepml_*; driven by kBuiltinMepml) ---

/**
 * @brief Implements mep.mepml_scan(ns [, own_diagnostics]): re-parses the current mepml buffer and emits its decorations into `ns`.
 * @param L Lua state; arg 1 is the namespace id, optional arg 2 false to leave diagnostics to a language server.
 * @return Number of values pushed (0).
 */
int l_mepml_scan(lua_State *L) {
    const bool own = lua_isnoneornil(L, 2) || lua_toboolean(L, 2) != 0;
    editor_mepml_scan(lua_env_editor(L), (int)luaL_checkinteger(L, 1), own);
    return 0;
}

/**
 * @brief Implements mep.mepml_folds(): rebuilds the current mepml buffer's heading/block folds.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
/**
 * @brief Implements mep.mepml_video_toggle(): plays or pauses the video drawn at (or near) the cursor.
 * @param L Lua state.
 * @return Number of values pushed (1: whether a video was there to toggle).
 */
int l_mepml_video_toggle(lua_State *L) {
    lua_pushboolean(L, editor_mepml_host_video_toggle(lua_env_editor(L)) ? 1 : 0);
    return 1;
}

int l_mepml_folds(lua_State *L) {
    editor_mepml_recompute_folds(lua_env_editor(L));
    return 0;
}

static void mepml_bind_push_value(lua_State *L, const MepmlValue *v) {
    switch (v->kind) {
        case MEPML_VALUE_INT: lua_pushinteger(L, (lua_Integer)v->i); break;
        case MEPML_VALUE_DOUBLE: lua_pushnumber(L, v->d); break;
        case MEPML_VALUE_STRING: lua_pushlstring(L, v->s.ptr ? v->s.ptr : "", v->s.len); break;
    }
}

static void mepml_bind_push_str(lua_State *L, const Str *s) { lua_pushlstring(L, s->ptr ? s->ptr : "", s->len); }

// A code block's options in order, as {{name =, value =}, ...}.
static void push_option_list(lua_State *L, const MepmlBlock *b) {
    lua_newtable(L);
    lua_Integer k = 1;
    for (size_t i = 0; i < b->options.len; i++) {
        lua_newtable(L);
        mepml_bind_push_str(L, &b->options.items[i].name);
        lua_setfield(L, -2, "name");
        mepml_bind_push_str(L, &b->options.items[i].value.s);
        lua_setfield(L, -2, "value");
        lua_rawseti(L, -2, k++);
    }
}

// mep.mepml_block_at(row) -> the code block covering 1-based `row` (its
// //? option lines, fences, body or results region), or nil:
//   { lang, code, fence_row (1-based), options = {name = value, ...},
//     option_list = {{name=, value=}, ...}, include = path }
// `code` is what runs: the lines between the fences -- for a block with
// include= (and `include` that file's resolved path) the file's, which
// fill empty fences. Pass true as arg 2 for the runner's resolved source and key.
/**
 * @brief Implements mep.mepml_block_at(row): describes the mepml code block at a 1-based row.
 * @param L Lua state; arg 1 is the 1-based row.
 * @return Number of values pushed (1: the table, or nil).
 */
int l_mepml_block_at(lua_State *L) {
    const int row = mepml_bind_row0(luaL_checkinteger(L, 1));
    // (With the files it reads: a block's `include=` code is the file's.)
    const MepmlDocument *doc = mepml_bind_current(lua_env_editor(L), true);
    for (size_t bi = 0; bi < doc->blocks.len; bi++) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (b->origin.len || b->kind != MEPML_BLOCK_CODE || row < b->line_start || row > b->line_end) continue;
        const bool for_run = lua_toboolean(L, 2);
        lua_newtable(L);
        mepml_bind_push_str(L, &b->lang);
        lua_setfield(L, -2, "lang");
        mepml_bind_push_str(L, &b->code);
        lua_setfield(L, -2, "code");
        lua_pushinteger(L, b->code_line_start);  // fence row, 1-based
        lua_setfield(L, -2, "fence_row");
        if (b->include.len) {
            mepml_bind_push_str(L, &b->include);
            lua_setfield(L, -2, "include");
        }
        lua_newtable(L);
        for (size_t i = 0; i < b->options.len; i++) {
            mepml_bind_push_value(L, &b->options.items[i].value);
            lua_setfield(L, -2, str_cstr(&b->options.items[i].name));
        }
        lua_setfield(L, -2, "options");
        push_option_list(L, b);
        lua_setfield(L, -2, "option_list");
        if (for_run && (mepml_find_code_option(b, SV_LIT("use")) || mepml_find_code_option(b, SV_LIT("id")) ||
                        mepml_find_code_option(b, SV_LIT("cache")))) {
            MepmlCodeRunSource run = {STR_INIT, STR_INIT, STR_INIT};
            mepml_resolve_code_run_source(doc, b, &run);
            mepml_bind_push_str(L, &run.code);
            lua_setfield(L, -2, "run_code");
            mepml_bind_push_str(L, &run.key);
            lua_setfield(L, -2, "run_key");
            if (run.error.len) {
                mepml_bind_push_str(L, &run.error);
                lua_setfield(L, -2, "run_error");
            }
            str_free(&run.code);
            str_free(&run.key);
            str_free(&run.error);
            const MepmlOption *id = mepml_find_code_option(b, SV_LIT("id"));
            if (id) {
                mepml_bind_push_str(L, &id->value.s);
                lua_setfield(L, -2, "id");
            }
        }
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

// mep.mepml_code_blocks() -> {{lang=, first=, last=, included=}, ...}: every
// code block's body rows (1-based, inclusive), for embedded-language
// highlighting and for running them all. A block whose code is a file's
// (include=) has included = true and no body rows (first > last).
/**
 * @brief Implements mep.mepml_code_blocks(): lists the current mepml buffer's code-block bodies.
 * @param L Lua state.
 * @return Number of values pushed (1: the array).
 */
int l_mepml_code_blocks(lua_State *L) {
    // The list is kept until the document is parsed again: callers read it
    // after each edit and leave it as it is.
    static const char kept_key = 0;
    static unsigned long kept_generation = 0;
    EditorState *ed = lua_env_editor(L);
    const struct EditorMepmlParse *parse = editor_mepml_parse_entry(ed, editor_mepml_host_current_buffer(ed),
                                                             editor_mepml_host_current_core(ed), true);
    const MepmlDocument *doc = &parse->doc;
    if (parse->generation && kept_generation == parse->generation &&
        lua_rawgetp(L, LUA_REGISTRYINDEX, &kept_key) == LUA_TTABLE)
        return 1;
    lua_newtable(L);
    lua_Integer k = 1;
    for (size_t bi = 0; bi < doc->blocks.len; bi++) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (b->origin.len || b->kind != MEPML_BLOCK_CODE) continue;
        // An empty fence can still run source supplied by include= or use=.
        if (b->code_line_end < b->code_line_start && b->include.len == 0 && !mepml_find_code_option(b, SV_LIT("use"))) continue;
        lua_newtable(L);
        mepml_bind_push_str(L, &b->lang);
        lua_setfield(L, -2, "lang");
        lua_pushinteger(L, (lua_Integer)b->code_line_start + 1);
        lua_setfield(L, -2, "first");
        lua_pushinteger(L, (lua_Integer)b->code_line_end + 1);
        lua_setfield(L, -2, "last");
        if (b->include.len) {
            lua_pushboolean(L, 1);
            lua_setfield(L, -2, "included");
        }
        push_option_list(L, b);
        lua_setfield(L, -2, "option_list");
        lua_rawseti(L, -2, k++);
    }
    kept_generation = parse->generation;
    lua_pushvalue(L, -1);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &kept_key);
    return 1;
}

// mep.mepml_parse_ready() -> whether the current buffer's mepml parse can be
// had without parsing on this thread (ed_mepml_parse_ready); asking
// starts a background parse when a large buffer's is stale. True for any
// buffer that is not mepml.
/**
 * @brief Implements mep.mepml_parse_ready(): whether the current mepml buffer's parse is ready.
 * @param L Lua state.
 * @return Number of values pushed (1: boolean).
 */
int l_mepml_parse_ready(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const bool ready = !editor_mepml_host_is_mepml_buffer(ed) ||
                       editor_mepml_parse_ready(ed, editor_mepml_host_current_buffer(ed), editor_mepml_host_current_core(ed));
    lua_pushboolean(L, ready);
    return 1;
}
/**
 * @brief Implements mep.mepml_tables_stale(): whether a table's inline maths rendered at another width than it was laid out for.
 * @param L Lua state.
 * @return Number of values pushed (1: the flag).
 */
int l_mepml_tables_stale(lua_State *L) {
    lua_pushboolean(L, editor_mepml_tables_stale(lua_env_editor(L)));
    return 1;
}

// mep.mepml_ts_code_blocks(text) -> the same shape as mep.mepml_code_blocks,
// read off the grammar's tree for `text` (TreesitterMepmlCodeBlocks) -- for
// the syntax pass, which has just parsed that tree and would otherwise
// run a whole mepml::Parse after every edit only to find the blocks.
/**
 * @brief Implements mep.mepml_ts_code_blocks(text): the code-block bodies of a mepml text, from its tree-sitter tree.
 * @param L Lua state; arg 1 the mepml text.
 * @return Number of values pushed (1: an array of {lang=, first=, last=}, rows 1-based inclusive).
 */
int l_mepml_ts_code_blocks(lua_State *L) {
    size_t len = 0;
    const char *text = luaL_checklstring(L, 1, &len);
    MepTsCodeBlocks blocks = mep_ts_code_blocks_collect(sv_make(text, len), SV_LIT("mepml"));
    lua_createtable(L, (int)blocks.len, 0);
    lua_Integer k = 1;
    for (size_t i = 0; i < blocks.len; ++i) {
        const MepTsCodeBlock *b = &blocks.items[i];
        lua_createtable(L, 0, 3);
        lua_pushlstring(L, b->language.ptr ? b->language.ptr : "", b->language.len);
        lua_setfield(L, -2, "lang");
        lua_pushinteger(L, (lua_Integer)b->first_row + 1);
        lua_setfield(L, -2, "first");
        lua_pushinteger(L, (lua_Integer)b->last_row + 1);
        lua_setfield(L, -2, "last");
        lua_rawseti(L, -2, k++);
    }
    mep_ts_code_blocks_free(&blocks);
    return 1;
}

// mep.mepml_outline() -> {{level=, title=, row=}, ...} (row 1-based).
/**
 * @brief Implements mep.mepml_outline(): lists the current mepml buffer's headings.
 * @param L Lua state.
 * @return Number of values pushed (1: the array).
 */
int l_mepml_outline(lua_State *L) {
    const MepmlDocument *doc = mepml_bind_current(lua_env_editor(L), false);
    lua_newtable(L);
    lua_Integer k = 1;
    for (size_t bi = 0; bi < doc->blocks.len; bi++) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (b->kind != MEPML_BLOCK_HEADING) continue;
        const StrView text = str_view(&b->text);
        const int markup = mepml_line_heading_markup_len(text);
        const size_t skip = markup < 0 ? 0 : (size_t)markup > text.len ? text.len : (size_t)markup;
        lua_newtable(L);
        lua_pushinteger(L, b->level);
        lua_setfield(L, -2, "level");
        lua_pushlstring(L, text.len ? text.ptr + skip : "", text.len - skip);
        lua_setfield(L, -2, "title");
        lua_pushinteger(L, (lua_Integer)b->line_start + 1);
        lua_setfield(L, -2, "row");
        lua_rawseti(L, -2, k++);
    }
    return 1;
}

// mep.mepml_splice_results(buffer_id, fence_row, code, output) -> bool:
// writes `output` as the results region of the block whose ``` line is
// 1-based `fence_row` in that buffer, refusing if the body has changed.
/**
 * @brief Implements mep.mepml_splice_results(buffer_id, fence_row, code, output).
 * @param L Lua state; buffer id, 1-based fence row, the block's code, the output text.
 * @return Number of values pushed (1: whether the results were written).
 */
int l_mepml_splice_results(lua_State *L) {
    const int buffer_id = (int)luaL_checkinteger(L, 1);
    const int fence_row = mepml_bind_row0(luaL_checkinteger(L, 2));
    size_t code_len, output_len, key_len;
    const char *code = luaL_checklstring(L, 3, &code_len);
    const char *output = luaL_optlstring(L, 4, "", &output_len);
    const char *key = luaL_optlstring(L, 5, "", &key_len);
    lua_pushboolean(L, editor_mepml_splice_results(lua_env_editor(L), buffer_id, fence_row, sv_make(code, code_len),
                                                   sv_make(output, output_len), sv_make(key, key_len)));
    return 1;
}

// mep.mepml_terminal_start(buffer_id, fence_row [, argv [, temp_files]])
// -> run id | nil: runs the block whose ``` fence is on 1-based `fence_row`
// in a terminal inside its results (editor_mepml_terminal_start). `argv`
// (results=exec) is the program to run in place of the block's command;
// `temp_files` are deleted once it is done.
/**
 * @brief Implements mep.mepml_terminal_start(buffer_id, fence_row [, argv [, temp_files]]): runs a block's program in a terminal inside its results.
 * @param L Lua state; the buffer id, the 1-based fence row, optionally the argv table and the temp-file table.
 * @return Number of values pushed (1: the run id, or nil).
 */
int l_mepml_terminal_start(lua_State *L) {
    const int buffer_id = (int)luaL_checkinteger(L, 1);
    const int fence_row = mepml_bind_row0(luaL_checkinteger(L, 2));
    const double started_at = luaL_optnumber(L, 5, 0.0);
    const bool has_argv = lua_istable(L, 3);
    StrList argv = STRLIST_INIT, temps = STRLIST_INIT;
    mepml_bind_strings_at(L, 3, &argv);
    mepml_bind_strings_at(L, 4, &temps);
    const int id = editor_mepml_terminal_start(lua_env_editor(L), buffer_id, fence_row, has_argv ? &argv : NULL, &temps,
                                               started_at);
    strlist_free(&argv);
    strlist_free(&temps);
    if (id < 0) lua_pushnil(L);
    else lua_pushinteger(L, id);
    return 1;
}

// mep.mepml_gui_start(buffer_id, fence_row [, argv [, temp_files]]) -> run
// id | nil: runs the block whose ``` fence is on 1-based `fence_row` as a
// program whose own window is shown inside its results
// (editor_mepml_gui_start). `argv` (results=exec-gui) is the program
// babel prepared, in place of the block's command line; `temp_files` are
// deleted once it is done.
/**
 * @brief Implements mep.mepml_gui_start(buffer_id, fence_row [, argv [, temp_files]]): shows a block's program window inside its results.
 * @param L Lua state; the buffer id, the 1-based fence row, optionally the argv table and the temp-file table.
 * @return Number of values pushed (1: the run id, or nil).
 */
int l_mepml_gui_start(lua_State *L) {
    const int buffer_id = (int)luaL_checkinteger(L, 1);
    const int fence_row = mepml_bind_row0(luaL_checkinteger(L, 2));
    const double started_at = luaL_optnumber(L, 5, 0.0);
    const bool has_argv = lua_istable(L, 3);
    StrList argv = STRLIST_INIT, temps = STRLIST_INIT;
    mepml_bind_strings_at(L, 3, &argv);
    mepml_bind_strings_at(L, 4, &temps);
    const int id = editor_mepml_gui_start(lua_env_editor(L), buffer_id, fence_row, has_argv ? &argv : NULL, &temps, NULL, NULL,
                                          started_at);
    strlist_free(&argv);
    strlist_free(&temps);
    if (id < 0) lua_pushnil(L);
    else lua_pushinteger(L, id);
    return 1;
}

// mep.mepml_web_start(buffer_id, fence_row, url [, server_argv [, temp_files]])
// -> run id | nil: shows a results=web block's page in mep's own web view
// inside its results (editor_mepml_web_start): `url` when it is not "",
// else the first http(s) address `server_argv` -- the web app babel
// prepared, stopped with the run -- prints.
/**
 * @brief Implements mep.mepml_web_start(buffer_id, fence_row, url [, server_argv [, temp_files]]): a web page in a block's results.
 * @param L Lua state; the buffer id, the 1-based fence row, the URL ("" to wait for the server's), the server argv, the temp files.
 * @return Number of values pushed (1: the run id, or nil).
 */
int l_mepml_web_start(lua_State *L) {
    const char *url = luaL_optstring(L, 3, "");
    const int buffer_id = (int)luaL_checkinteger(L, 1);
    const int fence_row = mepml_bind_row0(luaL_checkinteger(L, 2));
    const double started_at = luaL_optnumber(L, 6, 0.0);
    StrList server = STRLIST_INIT, temps = STRLIST_INIT;
    mepml_bind_strings_at(L, 4, &server);
    mepml_bind_strings_at(L, 5, &temps);
    const int id =
        editor_mepml_web_start(lua_env_editor(L), buffer_id, fence_row, sv_from_cstr(url), &server, &temps, started_at);
    strlist_free(&server);
    strlist_free(&temps);
    if (id < 0) lua_pushnil(L);
    else lua_pushinteger(L, id);
    return 1;
}

// mep.mepml_terminal_stop() -> bool: stops the block running under the cursor.
/**
 * @brief Implements mep.mepml_terminal_stop(): stops the mepml block running under the cursor.
 * @param L Lua state.
 * @return Number of values pushed (1: whether a running block was found).
 */
int l_mepml_terminal_stop(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    int row = 0, col = 0;
    editor_lua_cursor(ed, &row, &col);
    const int run = editor_mepml_run_at_row(ed, editor_mepml_host_current_buffer(ed), row);
    lua_pushboolean(L, run >= 0 && editor_mepml_run_stop(ed, run));
    return 1;
}

// mep.mepml_terminal_focus() -> bool: gives the keyboard to the terminal
// of the block running under the cursor.
/**
 * @brief Implements mep.mepml_terminal_focus(): sends the keyboard to the terminal of the block under the cursor.
 * @param L Lua state.
 * @return Number of values pushed (1: whether a running block was found).
 */
int l_mepml_terminal_focus(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    int row = 0, col = 0;
    editor_lua_cursor(ed, &row, &col);
    lua_pushboolean(L, editor_mepml_run_focus(ed, editor_mepml_run_at_row(ed, editor_mepml_host_current_buffer(ed), row)));
    return 1;
}

// mep.mepml_link_at(row, col) -> the link target under 1-based (row, col), or nil.
/**
 * @brief Implements mep.mepml_link_at(row, col): the target of the mepml link at a 1-based position.
 * @param L Lua state; 1-based row and column.
 * @return Number of values pushed (1: the target string, or nil).
 */
int l_mepml_link_at(lua_State *L) {
    const int row = mepml_bind_row0(luaL_checkinteger(L, 1));
    const int col = mepml_bind_row0(luaL_checkinteger(L, 2));
    Str target = STR_INIT;
    if (editor_mepml_link_at(lua_env_editor(L), row, col, &target)) mepml_bind_push_str(L, &target);
    else lua_pushnil(L);
    str_free(&target);
    return 1;
}

// mep.mepml_header_toggle() -> "folded" | "unfolded" | nil: folds every
// document header (run of `//?` lines) in the current mepml buffer, or
// unfolds them all when they already are; nil when there is none.
/**
 * @brief Implements mep.mepml_header_toggle(): folds or unfolds the current mepml buffer's document headers.
 * @param L Lua state.
 * @return Number of values pushed (1: "folded", "unfolded" or nil).
 */
int l_mepml_header_toggle(lua_State *L) {
    const int r = editor_mepml_toggle_header_folds(lua_env_editor(L));
    if (r < 0) lua_pushnil(L);
    else lua_pushstring(L, r == 1 ? "folded" : "unfolded");
    return 1;
}

// mep.mepml_tab_cycle(delta) -> string: shows the next (1) or previous (-1)
// tab of the \tabs set the cursor is in, or the first set below it; the
// title now shown, "" when there is no set.
/**
 * @brief Implements mep.mepml_tab_cycle(): switches the shown tab of the current mepml buffer's nearest \tabs set.
 * @param L Lua state.
 * @return Number of values pushed (1: the title shown, or "").
 */
int l_mepml_tab_cycle(lua_State *L) {
    const int delta = (int)luaL_optinteger(L, 1, 1);
    Str title = STR_INIT;
    editor_mepml_cycle_tab(lua_env_editor(L), delta, &title);
    lua_pushstring(L, str_cstr(&title));
    str_free(&title);
    return 1;
}

// mep.mepml_raw_toggle() -> bool / mep.mepml_raw() -> bool: the current
// mepml buffer shown raw (its tree-sitter colours only) or rendered --
// Buffer::mepml_raw. The toggle returns the new state, true = raw.
/**
 * @brief Implements mep.mepml_raw_toggle(): flips the current mepml buffer between raw and rendered.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state, true = raw text).
 */
int l_mepml_raw_toggle(lua_State *L) {
    BufferCore *buf = editor_mepml_host_buffer(lua_env_editor(L));
    buf->mepml_raw = !buf->mepml_raw;
    lua_pushboolean(L, buf->mepml_raw);
    return 1;
}

/**
 * @brief Implements mep.mepml_raw(): whether the current buffer shows its mepml as raw text.
 * @param L Lua state.
 * @return Number of values pushed (1: the state).
 */
int l_mepml_raw(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const BufferCore *buf = editor_mepml_host_buffer_at(ed, editor_mepml_host_current_buffer(ed));
    lua_pushboolean(L, buf && buf->mepml_raw);
    return 1;
}

// mep.mepml_view_toggle() -> bool / mep.mepml_view() -> bool: the current
// mepml buffer's view mode -- rendered on every line, the cursor's
// included (Buffer::mepml_view). The toggle returns the new state, true =
// view mode; entering it leaves raw text (Buffer::mepml_raw).
/**
 * @brief Implements mep.mepml_view_toggle(): flips the current mepml buffer's view mode.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state, true = view mode).
 */
int l_mepml_view_toggle(lua_State *L) {
    BufferCore *buf = editor_mepml_host_buffer(lua_env_editor(L));
    buf->mepml_view = !buf->mepml_view;
    // A view is of the rendered document: raw text (<leader>kr) would show
    // none of it, so entering the view leaves raw.
    if (buf->mepml_view) buf->mepml_raw = false;
    lua_pushboolean(L, buf->mepml_view);
    return 1;
}

/**
 * @brief Implements mep.mepml_view(): whether the current buffer is in mepml view mode.
 * @param L Lua state.
 * @return Number of values pushed (1: the state).
 */
int l_mepml_view(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const BufferCore *buf = editor_mepml_host_buffer_at(ed, editor_mepml_host_current_buffer(ed));
    lua_pushboolean(L, buf && buf->mepml_view);
    return 1;
}

// mep.mepml_present(mode?) -> true | nil, err: presents the current mepml
// document's slides (editor_mepml_present_start), `mode` "fill" (the
// default: the pane takes the editor area) or "full" (the window goes full
// screen). While presenting, switches between the two.
/**
 * @brief Implements mep.mepml_present(mode?): starts presenting the current mepml document's slides.
 * @param L Lua state.
 * @return Number of values pushed (1: true, or 2: nil and the reason).
 */
int l_mepml_present(lua_State *L) {
    const char *mode = luaL_optstring(L, 1, "fill");
    if (strcmp(mode, "fill") != 0 && strcmp(mode, "full") != 0) return luaL_error(L, "mep.mepml_present: mode is 'fill' or 'full'");
    Str err = STR_INIT;
    if (editor_mepml_present_start(lua_env_editor(L), strcmp(mode, "full") == 0, &err)) {
        str_free(&err);
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushnil(L);
    lua_pushstring(L, str_cstr(&err));
    str_free(&err);
    return 2;
}

// mep.mepml_present_stop(): ends the presentation, back at the slide shown.
/**
 * @brief Implements mep.mepml_present_stop(): ends the running mepml presentation.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_mepml_present_stop(lua_State *L) {
    editor_mepml_present_stop(lua_env_editor(L));
    return 0;
}

// mep.mepml_present_goto(n): shows page n (1-based; the title page is 1
// when there is one).
/**
 * @brief Implements mep.mepml_present_goto(n): shows page n of the running presentation.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_mepml_present_goto(lua_State *L) {
    editor_mepml_present_goto(lua_env_editor(L), mepml_bind_row0(luaL_checkinteger(L, 1)));
    return 0;
}

// mep.mepml_present_caret(on): turns the presentation's caret mode on or off.
/**
 * @brief Implements mep.mepml_present_caret(on): a cursor in the presented slide, or none.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_mepml_present_caret(lua_State *L) {
    editor_mepml_present_set_caret(lua_env_editor(L), lua_toboolean(L, 1) != 0);
    return 0;
}

// mep.mepml_present_info() -> {page=, pages=, mode=, caret=} | nil.
/**
 * @brief Implements mep.mepml_present_info(): the running presentation's state, or nil.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_mepml_present_info(lua_State *L) {
    const EditorMepmlPresent *p = editor_mepml_present(lua_env_editor(L));
    if (!p->active) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushinteger(L, (lua_Integer)p->page + 1);
    lua_setfield(L, -2, "page");
    lua_pushinteger(L, (int)p->pages.len);
    lua_setfield(L, -2, "pages");
    lua_pushstring(L, p->fullscreen ? "full" : "fill");
    lua_setfield(L, -2, "mode");
    lua_pushboolean(L, p->caret ? 1 : 0);
    lua_setfield(L, -2, "caret");
    return 1;
}

// mep.mepml_present_warm() -> {{tex=, px=}, ...} | nil: the running
// presentation's maths to render ahead (editor_mepml_present_take_warm),
// once per change; nil when there is nothing new.
/**
 * @brief Implements mep.mepml_present_warm(): the presentation's formulas to render ahead of time, or nil.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_mepml_present_warm(lua_State *L) {
    EditorMepmlWarmList list = {NULL, 0, 0};
    editor_mepml_present_take_warm(lua_env_editor(L), &list);
    if (list.len == 0) {
        editor_mepml_warm_list_free(&list);
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, (int)list.len, 0);
    lua_Integer k = 1;
    for (size_t i = 0; i < list.len; i++) {
        lua_createtable(L, 0, 2);
        lua_pushstring(L, str_cstr(&list.items[i].body));
        lua_setfield(L, -2, "tex");
        lua_pushnumber(L, (lua_Number)list.items[i].px);
        lua_setfield(L, -2, "px");
        lua_rawseti(L, -2, k++);
    }
    editor_mepml_warm_list_free(&list);
    return 1;
}

static void mepml_bind_a11y_lines(lua_State *L, const char *name, const A11yLines *ls) {
    lua_newtable(L);
    lua_Integer k = 1;
    for (size_t i = 0; i < ls->len; i++) {
        const A11yLine *l = &ls->items[i];
        lua_newtable(L);
        mepml_bind_push_str(L, &l->text);
        lua_setfield(L, -2, "text");
        lua_pushinteger(L, l->depth);
        lua_setfield(L, -2, "depth");
        lua_pushinteger(L, (lua_Integer)l->page + 1);
        lua_setfield(L, -2, "page");
        lua_pushinteger(L, (lua_Integer)l->line + 1);
        lua_setfield(L, -2, "row");
        lua_rawseti(L, -2, k++);
    }
    lua_setfield(L, -2, name);
}

// The a11y binding's C data, freed by the box if a push fails.
typedef struct MepmlBindA11y {
    A11yDocument own;
    A11yLines lines;
    A11yIssues issues;
    Str err;
} MepmlBindA11y;

static void mepml_bind_a11y_free(void *p) {
    MepmlBindA11y *a = p;
    a11y_document_free(&a->own);
    a11y_lines_free(&a->lines);
    a11y_issues_free(&a->issues);
    str_free(&a->err);
}

// mep.a11y([buffer_id]) -> doc | nil, err: the buffer's document (default:
// the current one) as a screen reader meets it -- editor_mepml_accessibility.
// doc = {format, title, lang, tagged,
//        read   = {{text, depth, page, row}...}   how it reads, line by line
//        tree   = {{text, depth, page, row}...}   its structure
//        issues = {{severity, code, message, page, row}...}}  what is missing
// `page` and `row` are 1-based, 0 when the line has none.
/**
 * @brief Implements mep.a11y([buffer_id]): the accessibility view of a buffer's document.
 * @param L Lua state; optional arg 1 is the buffer id.
 * @return Number of values pushed (1: the table; 2 on failure: nil, message).
 */
int l_a11y(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const int buffer_id = lua_isnoneornil(L, 1) ? editor_mepml_host_current_buffer(ed) : (int)luaL_checkinteger(L, 1);
    lua_settop(L, 1);
    MepmlBindA11y *a = lua_env_box_new(L, sizeof *a, mepml_bind_a11y_free);
    a11y_document_init(&a->own);
    const A11yDocument *doc = NULL;
    if (!editor_mepml_accessibility(ed, buffer_id, &a->own, &doc, &a->err)) {
        lua_pushnil(L);
        lua_pushstring(L, str_cstr(&a->err));
        lua_env_box_free(a);
        return 2;
    }
    lua_newtable(L);
    lua_pushstring(L, str_cstr(&doc->format));
    lua_setfield(L, -2, "format");
    mepml_bind_push_str(L, &doc->title);
    lua_setfield(L, -2, "title");
    lua_pushstring(L, str_cstr(&doc->lang));
    lua_setfield(L, -2, "lang");
    lua_pushboolean(L, doc->tagged);
    lua_setfield(L, -2, "tagged");
    a11y_read(doc, &a->lines);
    mepml_bind_a11y_lines(L, "read", &a->lines);
    a11y_lines_free(&a->lines);
    a11y_outline(doc, 60, &a->lines);
    mepml_bind_a11y_lines(L, "tree", &a->lines);
    a11y_lines_free(&a->lines);
    a11y_check(doc, &a->issues);
    lua_newtable(L);
    lua_Integer k = 1;
    for (size_t i = 0; i < a->issues.len; i++) {
        const A11yIssue *is = &a->issues.items[i];
        lua_newtable(L);
        lua_pushstring(L, a11y_severity_name(is->severity));
        lua_setfield(L, -2, "severity");
        lua_pushstring(L, is->code ? is->code : "");
        lua_setfield(L, -2, "code");
        mepml_bind_push_str(L, &is->message);
        lua_setfield(L, -2, "message");
        lua_pushinteger(L, (lua_Integer)is->page + 1);
        lua_setfield(L, -2, "page");
        lua_pushinteger(L, (lua_Integer)is->line + 1);
        lua_setfield(L, -2, "row");
        lua_rawseti(L, -2, k++);
    }
    lua_setfield(L, -2, "issues");
    lua_env_box_free(a);
    return 1;
}

// mep.mepml_diagnostics() -> {{row=, col=, severity=, message=}, ...} (1-based).
/**
 * @brief Implements mep.mepml_diagnostics(): the parser's diagnostics for the current mepml buffer.
 * @param L Lua state.
 * @return Number of values pushed (1: the array).
 */
int l_mepml_diagnostics(lua_State *L) {
    const MepmlDocument *doc = mepml_bind_current(lua_env_editor(L), true);
    lua_newtable(L);
    lua_Integer k = 1;
    for (size_t i = 0; i < doc->diagnostics.len; i++) {
        const MepmlDiagnostic *d = &doc->diagnostics.items[i];
        lua_newtable(L);
        lua_pushinteger(L, (lua_Integer)d->line + 1);
        lua_setfield(L, -2, "row");
        lua_pushinteger(L, (lua_Integer)d->col_start + 1);
        lua_setfield(L, -2, "col");
        lua_pushstring(L, d->severity == MEPML_SEVERITY_ERROR ? "error" : d->severity == MEPML_SEVERITY_WARNING ? "warn" : "info");
        lua_setfield(L, -2, "severity");
        mepml_bind_push_str(L, &d->message);
        lua_setfield(L, -2, "message");
        lua_rawseti(L, -2, k++);
    }
    return 1;
}

// mep.mepml_alt_popup_toggle()/mep.mepml_alt_popup_visible(): the alt
// text popup over a hovered mepml block (<leader>ota) -- see
// ed_mepml_alt_popup_visible, which starts off.
/**
 * @brief Implements mep.mepml_alt_popup_toggle(): toggles the mepml alt text popup.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state).
 */
int l_mepml_alt_popup_toggle(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    ed->mepml_alt_popup_ = !ed->mepml_alt_popup_;
    lua_pushboolean(L, ed->mepml_alt_popup_);
    return 1;
}

/**
 * @brief Implements mep.mepml_alt_popup_visible(): reports whether a hovered mepml block shows its alt text in a popup.
 * @param L Lua state.
 * @return Number of values pushed (1: the current state).
 */
int l_mepml_alt_popup_visible(lua_State *L) {
    lua_pushboolean(L, lua_env_editor(L)->mepml_alt_popup_);
    return 1;
}
