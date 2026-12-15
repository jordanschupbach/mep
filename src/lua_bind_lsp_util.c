// LSP and JSON helpers bound for Lua: the AI/LeetCode JSON globals,
// signature-help and documentSymbol readers, text edits, diagnostic
// wrapping, the filetype/abspath globals, and the mep.cad_* / mep.fem_*
// family (one closure per cad_fem method, the shared session's JSON
// dispatch).

#include "lua_bind_lsp_util.h"

#include "base/str.h"
#include "cad_fem_api.h"
#include "cad_fem_methods.h"
#include "editor_bridge.h"
#include "json.h"
#include "lua_env.h"
#include "lua_json.h"

#include "lauxlib.h"
#include "lua.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

// Same as lua_push_json, except JSON null pushes as a real Lua nil (also
// nested), and a numerically whole number as a Lua integer, so
// tostring() shows "1" rather than "1.0" -- what kBuiltinAi's original
// hand-rolled decoder returned, which downstream AI/LeetCode code relies
// on (a null field reading falsy, e.g. `tool_calls[idx].id` from a
// streamed delta that hasn't set an id yet).
static void push_json_nil_null(lua_State *L, const JsonValue *v) {
    switch (v->type) {
        case JSON_NULL:
            lua_pushnil(L);
            break;
        case JSON_BOOL:
            lua_pushboolean(L, v->boolean);
            break;
        case JSON_NUMBER: {
            const double d = v->number;
            const long long as_ll = (long long)d;
            if ((double)as_ll == d) lua_pushinteger(L, as_ll);
            else lua_pushnumber(L, d);
            break;
        }
        case JSON_STRING:
            lua_pushlstring(L, str_cstr(&v->string), v->string.len);
            break;
        case JSON_ARRAY:
            lua_newtable(L);
            for (size_t i = 0; i < v->len; i++) {
                push_json_nil_null(L, &v->items[i]);
                lua_rawseti(L, -2, (lua_Integer)i + 1);
            }
            break;
        case JSON_OBJECT:
            lua_newtable(L);
            for (size_t i = 0; i < v->nmembers; i++) {
                push_json_nil_null(L, &v->members[i].value);
                lua_setfield(L, -2, str_cstr(&v->members[i].key));
            }
            break;
    }
}

// The member `key` of `v`, or a null value when `v` is not an object or
// has no such member (Json::get).
static const JsonValue *json_get(const JsonValue *v, const char *key) {
    static const JsonValue kNull;  // zeroed: JSON_NULL
    const JsonValue *m = json_object_get(v, sv_from_cstr(key));
    return m ? m : &kNull;
}

static int json_as_int(const JsonValue *v, int fallback) { return v->type == JSON_NUMBER ? (int)v->number : fallback; }

static StrView json_as_string(const JsonValue *v) {
    return v->type == JSON_STRING ? str_view(&v->string) : SV_LIT("");
}

// mep_ai_json_encode(v) -> compact JSON string: see LuaToJson/Json::dump.
// Bare global (not a mep.* field, matching the original's own bare-
// global name) -- kBuiltinAi and kBuiltinLeetcode (two separate
// DoString chunks) both call this by its bare-global name.
/**
 * @brief Implements the bare global mep_ai_json_encode(v): encodes a Lua value as a compact JSON string.
 * @param L Lua state; arg 1 is the Lua value to encode.
 * @return Number of values pushed (1: the JSON string).
 */
int l_ai_json_encode_global(lua_State *L) {
    JsonValue v;
    json_init(&v);
    lua_to_json(L, 1, &v);
    Str out = STR_INIT;
    json_dump(&out, &v);
    json_free(&v);
    lua_pushlstring(L, str_cstr(&out), out.len);
    str_free(&out);
    return 1;
}

// mep_ai_json_decode(s) -> decoded Lua value, or nil on malformed input:
// see Json::Parse/PushJsonNilNull. Bare global, same reason as
// mep_ai_json_encode above. Uses PushJsonNilNull (not PushJson) so JSON
// null decodes to plain Lua nil, matching the original hand-rolled
// decoder's own behavior exactly (see PushJsonNilNull's own comment).
/**
 * @brief Implements the bare global mep_ai_json_decode(s): decodes a JSON string into a Lua value, with JSON null becoming Lua nil.
 * @param L Lua state; arg 1 is the JSON string to decode.
 * @return Number of values pushed (1: the decoded Lua value, or nil if s is malformed JSON).
 */
int l_ai_json_decode_global(lua_State *L) {
    const char *s = luaL_checkstring(L, 1);
    JsonValue v;
    json_init(&v);
    if (!json_parse(sv_from_cstr(s), &v)) {
        json_free(&v);
        lua_pushnil(L);
        return 1;
    }
    push_json_nil_null(L, &v);
    json_free(&v);
    return 1;
}

// --- mep.docs_signature_info ----------------------------------------------------

static bool is_word_byte(char c) { return isalnum((unsigned char)c) || c == '_'; }
static bool is_space_byte(char c) { return isspace((unsigned char)c) != 0; }

// mep_doc_split_param's own port: "name: type" (python/typescript/rust/
// kotlin convention) first, else "type name" (c/go/java convention, name
// = trailing identifier) -- a best-effort heuristic, not a real
// per-grammar parser. Pushes {name=, type=} (type nil when none).
static void push_doc_param(lua_State *L, StrView label) {
    StrView name = label, type = SV_LIT("");
    bool has_type = false;
    size_t k = 0;
    while (k < label.len && is_word_byte(label.ptr[k])) k++;
    if (k > 0) {
        size_t p = k;
        while (p < label.len && is_space_byte(label.ptr[p])) p++;
        if (p < label.len && label.ptr[p] == ':') {
            p++;
            while (p < label.len && is_space_byte(label.ptr[p])) p++;
            if (p < label.len) {
                name = sv_make(label.ptr, k);
                type = sv_make(label.ptr + p, label.len - p);
                has_type = true;
            }
        }
    }
    if (!has_type) {
        // "type name" -- name is the maximal trailing [%w_] run, preceded
        // by whitespace with a non-empty type before it.
        size_t name_start = label.len;
        while (name_start > 0 && is_word_byte(label.ptr[name_start - 1])) name_start--;
        if (name_start < label.len && name_start > 0) {
            size_t ws_start = name_start;
            while (ws_start > 0 && is_space_byte(label.ptr[ws_start - 1])) ws_start--;
            if (ws_start < name_start && ws_start > 0) {
                name = sv_make(label.ptr + name_start, label.len - name_start);
                type = sv_make(label.ptr, ws_start);
                has_type = true;
            }
        }
    }
    lua_createtable(L, 0, 2);
    lua_pushlstring(L, name.ptr, name.len);
    lua_setfield(L, -2, "name");
    if (has_type) lua_pushlstring(L, type.ptr, type.len);
    else lua_pushnil(L);
    lua_setfield(L, -2, "type");
}

// mep_doc_return_type's own port: the trimmed text after the first ')'
// that is followed (modulo whitespace) by `token` and something more.
static bool doc_return_type_after(StrView sig, StrView token, StrView *out) {
    for (size_t i = 0; i < sig.len; i++) {
        if (sig.ptr[i] != ')') continue;
        size_t p = i + 1;
        while (p < sig.len && is_space_byte(sig.ptr[p])) p++;
        if (sig.len - p >= token.len && memcmp(sig.ptr + p, token.ptr, token.len) == 0) {
            p += token.len;
            while (p < sig.len && is_space_byte(sig.ptr[p])) p++;
            size_t end = sig.len;
            while (end > p && is_space_byte(sig.ptr[end - 1])) end--;
            if (end > p) {
                *out = sv_make(sig.ptr + p, end - p);
                return true;
            }
        }
    }
    return false;
}

// mep.docs_signature_info(active, sig) -> label, params, ret: given an
// LSP SignatureInformation object (`active`) and the syntactic-fallback
// signature text (`sig`), returns the label to use (active.label if
// non-empty, else `sig`), the parsed parameter list (array of
// {name=, type=}, type nil when none was recoverable), and the
// best-effort return type scraped off the label (nil if none found) --
// kBuiltinDocs' own mep_doc_params_from_signature + mep_doc_return_type +
// the label-fallback line that used to precede them (main.cpp), now all
// in one call.
/**
 * @brief Implements mep.docs_signature_info(active, sig): given an LSP SignatureInformation object and a syntactic-fallback signature string, returns the label to display, the parsed parameter list, and a best-effort scraped return type.
 * @param L Lua state; arg 1 is the LSP SignatureInformation table, arg 2 the fallback signature text.
 * @return Number of values pushed (3: label string, params array of {name=, type=}, return type string or nil).
 */
int l_docs_signature_info(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    const char *sig = luaL_checkstring(L, 2);
    JsonValue active;
    json_init(&active);
    lua_to_json(L, 1, &active);
    const StrView active_label = json_as_string(json_get(&active, "label"));
    const StrView label = active_label.len ? active_label : sv_from_cstr(sig);
    lua_pushlstring(L, label.ptr, label.len);

    // mep_doc_params_from_signature's own port: each parameter's label is
    // a string or a [start, end] offset pair into the signature's label.
    const JsonValue *parameters = json_get(&active, "parameters");
    lua_newtable(L);
    lua_Integer count = 0;
    const StrView sig_label = json_as_string(json_get(&active, "label"));
    if (parameters->type == JSON_ARRAY) {
        for (size_t i = 0; i < parameters->len; i++) {
            const JsonValue *plabel = json_get(&parameters->items[i], "label");
            StrView ptext = SV_LIT("");
            if (plabel->type == JSON_STRING) {
                ptext = str_view(&plabel->string);
            } else if (plabel->type == JSON_ARRAY && plabel->len >= 2) {
                int start = json_as_int(&plabel->items[0], 0);
                if (start < 0) start = 0;
                int end = json_as_int(&plabel->items[1], (int)sig_label.len);
                if (end > (int)sig_label.len) end = (int)sig_label.len;
                if (end > start) ptext = sv_make(sig_label.ptr + start, (size_t)(end - start));
            }
            if (ptext.len) {
                push_doc_param(L, ptext);
                lua_rawseti(L, -2, ++count);
            }
        }
    }
    StrView ret;
    if (doc_return_type_after(label, SV_LIT("->"), &ret) || doc_return_type_after(label, SV_LIT(":"), &ret))
        lua_pushlstring(L, ret.ptr, ret.len);
    else
        lua_pushnil(L);
    json_free(&active);
    return 3;
}

// --- mep.lsp_symbols_flatten ------------------------------------------------------

// mep.lsp_symbols_flatten(result) -> array of {row, text} (1-indexed row),
// depth-first over `result` (a textDocument/documentSymbol response, once
// mep_lsp_result has already unwrapped it from the raw JSON-RPC message).

// LSP documentSymbol kind numbers -> the same short names kBuiltinSymbols'
// own MEP_SYMBOL_KIND table used to map, trimmed to the subset that table
// covered rather than all 26.
static const char *lsp_symbol_kind_name(int kind) {
    switch (kind) {
        case 2: return "module";
        case 5: return "class";
        case 6: return "method";
        case 7: return "property";
        case 9: return "enum";
        case 10: return "enummember";
        case 12: return "function";
        case 13: return "variable";
        case 14: return "constant";
        default: return "?";
    }
}

// Depth-first over an LSP textDocument/documentSymbol response (each
// entry possibly nested via `children`), pushing one {row, text} row per
// symbol into the table on top of the stack -- the tree-walk half of
// kBuiltinSymbols' mep.lsp_symbols_refresh.
static void flatten_lsp_symbols(lua_State *L, const JsonValue *syms, int depth, lua_Integer *count) {
    if (syms->type != JSON_ARRAY) return;
    for (size_t i = 0; i < syms->len; i++) {
        const JsonValue *sym = &syms->items[i];
        const JsonValue *range = json_object_get(sym, SV_LIT("range"));
        if (!range || range->type == JSON_NULL) range = json_get(json_get(sym, "location"), "range");
        const int row = range->type == JSON_OBJECT ? json_as_int(json_get(json_get(range, "start"), "line"), 0) : 0;
        Str text = STR_INIT;
        for (int d = 0; d < depth * 2; d++) str_push(&text, ' ');
        str_append(&text, json_as_string(json_get(sym, "name")));
        str_append_cstr(&text, "  [");
        str_append_cstr(&text, lsp_symbol_kind_name(json_as_int(json_get(sym, "kind"), 0)));
        str_append_cstr(&text, "]");
        lua_createtable(L, 0, 2);
        lua_pushinteger(L, row + 1);
        lua_setfield(L, -2, "row");
        lua_pushlstring(L, str_cstr(&text), text.len);
        lua_setfield(L, -2, "text");
        str_free(&text);
        lua_rawseti(L, -2, ++*count);
        flatten_lsp_symbols(L, json_get(sym, "children"), depth + 1, count);
    }
}

/**
 * @brief Implements mep.lsp_symbols_flatten(syms): flattens a nested LSP DocumentSymbol/SymbolInformation tree into a flat list of display rows.
 * @param L Lua state; arg 1 is the Lua table of LSP symbols (as decoded from the server's response).
 * @return Number of values pushed (1: the array of {row=,text=} tables, one per flattened symbol).
 */
int l_lsp_symbols_flatten(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    JsonValue syms;
    json_init(&syms);
    lua_to_json(L, 1, &syms);
    lua_newtable(L);
    lua_Integer count = 0;
    flatten_lsp_symbols(L, &syms, 0, &count);
    json_free(&syms);
    return 1;
}

// --- Text edits and LSP strings --------------------------------------------------

// mep_lsp_word_at_cursor() -> word string or nil: see Editor::LspWordAtCursor.
/**
 * @brief Implements the bare global mep_lsp_word_at_cursor(): reads the identifier word under the cursor.
 * @param L Lua state.
 * @return Number of values pushed (1: the word string, or nil if the cursor isn't over a word).
 */
int l_lsp_word_at_cursor(lua_State *L) {
    Str word = STR_INIT;
    if (!editor_lsp_word_at_cursor(lua_env_editor(L), &word)) lua_pushnil(L);
    else lua_pushlstring(L, str_cstr(&word), word.len);
    str_free(&word);
    return 1;
}

// Reads the LSP TextEdit table at `idx` ({range={start={line=,character=},
// ['end']={line=,character=}}, newText=}): range[4] and, left on top of
// the stack, its newText string.
static const char *read_lsp_text_edit(lua_State *L, int idx, int *range) {
    idx = lua_absindex(L, idx);
    lua_getfield(L, idx, "range");
    lua_getfield(L, -1, "start");
    lua_getfield(L, -1, "line");
    range[0] = (int)luaL_checkinteger(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, -1, "character");
    range[1] = (int)luaL_checkinteger(L, -1);
    lua_pop(L, 2);
    lua_getfield(L, -1, "end");
    lua_getfield(L, -1, "line");
    range[2] = (int)luaL_checkinteger(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, -1, "character");
    range[3] = (int)luaL_checkinteger(L, -1);
    lua_pop(L, 2);
    lua_pop(L, 1);
    lua_getfield(L, idx, "newText");
    return luaL_checkstring(L, -1);
}

// mep_lsp_apply_text_edit(e): e = {range={start={line=,character=},
// ['end']={line=,character=}}, newText=}: see Editor::LspApplyTextEdit.
/**
 * @brief Implements the bare global mep_lsp_apply_text_edit(e): applies a single LSP TextEdit to the current buffer.
 * @param L Lua state; arg 1 is an LSP-shaped {range={start={line=,character=},['end']={line=,character=}}, newText=} table.
 * @return Number of values pushed (0).
 */
int l_lsp_apply_text_edit(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    int range[4];
    const char *new_text = read_lsp_text_edit(L, 1, range);
    editor_lsp_apply_text_edit(lua_env_editor(L), range[0], range[1], range[2], range[3], new_text);
    return 0;
}

typedef ARRAY(int) LspEditRanges;
typedef struct LspEditsBox {
    LspEditRanges ranges;
    StrList texts;
} LspEditsBox;

static void lsp_edits_box_free(void *payload) {
    LspEditsBox *box = (LspEditsBox *)payload;
    array_free(&box->ranges);
    strlist_free(&box->texts);
}

// mep_lsp_apply_edits_current_buffer({e1, e2, ...}): see
// Editor::LspApplyEditsCurrentBuffer.
/**
 * @brief Implements the bare global mep_lsp_apply_edits_current_buffer({e1, e2, ...}): applies a batch of LSP TextEdits to the current buffer.
 * @param L Lua state; arg 1 is a Lua array of LSP TextEdit-shaped tables.
 * @return Number of values pushed (0).
 */
int l_lsp_apply_edits_current_buffer(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    // Collected in a Lua-owned box: a later edit may fail its checks.
    LspEditsBox *box = (LspEditsBox *)lua_env_box_new(L, sizeof(LspEditsBox), lsp_edits_box_free);
    const lua_Integer n = (lua_Integer)lua_rawlen(L, 1);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        int range[4];
        const char *text = read_lsp_text_edit(L, -1, range);
        for (int k = 0; k < 4; k++) array_push(&box->ranges, range[k]);
        strlist_push_cstr(&box->texts, text);
        lua_pop(L, 2);
    }
    editor_lsp_apply_edits_current_buffer(lua_env_editor(L), box->ranges.items, &box->texts);
    lua_env_box_free(box);
    return 0;
}

// mep.lsp_diag_wrap(text, width) -> array of wrapped lines: see LspDiagWrap.
/**
 * @brief Implements mep.lsp_diag_wrap(text, width): word-wraps LSP diagnostic text to a given column width.
 * @param L Lua state; arg 1 is the diagnostic text, arg 2 is the wrap width.
 * @return Number of values pushed (1: the array of wrapped lines).
 */
int l_lsp_diag_wrap(lua_State *L) {
    const char *text = luaL_checkstring(L, 1);
    int width = (int)luaL_checkinteger(L, 2);
    StrList lines = STRLIST_INIT;
    editor_lsp_diag_wrap(text, width, &lines);
    lua_createtable(L, (int)lines.len, 0);
    for (size_t i = 0; i < lines.len; i++) {
        lua_pushlstring(L, str_cstr(&lines.items[i]), lines.items[i].len);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    strlist_free(&lines);
    return 1;
}

// mep_lsp_filetype(fname) -> extension string or nil: see LspFiletype
// (editor.h/.cpp). Bare global, same reason as the Org-0 primitives
// above.
/**
 * @brief Implements the bare global mep_lsp_filetype(fname): maps a filename to its LSP filetype/extension identifier.
 * @param L Lua state; arg 1 is the filename.
 * @return Number of values pushed (1: the filetype string, or nil if unrecognized).
 */
int l_lsp_filetype_global(lua_State *L) {
    const char *fname = luaL_checkstring(L, 1);
    Str ft = STR_INIT;
    editor_lsp_filetype(fname, &ft);
    if (ft.len == 0) lua_pushnil(L);
    else lua_pushlstring(L, str_cstr(&ft), ft.len);
    str_free(&ft);
    return 1;
}

// mep_lsp_abspath(fname) -> absolute path string: see LspAbspath.
/**
 * @brief Implements the bare global mep_lsp_abspath(fname): converts a filename into an absolute path.
 * @param L Lua state; arg 1 is the filename to resolve.
 * @return Number of values pushed (1: the absolute path string).
 */
int l_lsp_abspath_global(lua_State *L) {
    const char *fname = luaL_checkstring(L, 1);
    Str path = STR_INIT;
    editor_lsp_abspath(fname, &path);
    lua_pushlstring(L, str_cstr(&path), path.len);
    str_free(&path);
    return 1;
}

int l_cad_fem_call(lua_State *L) {
    const char *method = lua_tostring(L, lua_upvalueindex(1));
    JsonValue params, out;
    json_init(&params);
    json_init(&out);
    if (!lua_isnoneornil(L, 1)) lua_to_json(L, 1, &params);
    if (params.type != JSON_OBJECT) {
        json_free(&params);
        json_set_object(&params);
    }
    Str error = STR_INIT;
    const bool ok = cad_fem_session_call(cad_fem_shared_session(), sv_from_cstr(method), &params, &out, &error);
    json_free(&params);
    if (!ok) {
        // NIL PLUS A MESSAGE, not an error raised: the convention for an
        // operation that can legitimately fail on its input -- it lets a
        // script try a boolean that may not intersect without wrapping
        // every call in pcall.
        json_free(&out);
        lua_pushnil(L);
        lua_pushlstring(L, str_cstr(&error), error.len);
        str_free(&error);
        return 2;
    }
    str_free(&error);
    push_json_nil_null(L, &out);
    json_free(&out);
    return 1;
}

void lua_bind_cad_fem_register(lua_State *L) {
    // Generated from the one method table rather than listed in kMepFuncs
    // -- so `mep.cad_*` and `mep.fem_*` cannot fall out of step with the
    // agent-RPC and MCP surfaces, which are generated from the same place.
    size_t count = 0;
    const CadFemMethod *methods = cad_fem_methods(&count);
    Str name = STR_INIT;
    for (size_t i = 0; i < count; i++) {
        lua_pushstring(L, methods[i].name);
        lua_pushcclosure(L, l_cad_fem_call, 1);
        str_set(&name, sv_from_cstr(methods[i].name));
        for (size_t c = 0; c < name.len; c++)
            if (name.ptr[c] == '.') name.ptr[c] = '_';  // `fem.solve` -> `fem_solve`
        lua_setfield(L, -2, str_cstr(&name));
    }
    str_free(&name);
}
