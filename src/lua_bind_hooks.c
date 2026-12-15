// mep.set_* -- the editor-wide Lua hooks (completion source and hooks,
// inline suggestions, Insert-mode Tab, directory open, unsaved quit).

#include "lua_bind_hooks.h"

#include "editor_bridge.h"
#include "editor_state.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

// A registry ref for the checked function argument 1.
static int check_function_ref(lua_State *L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    return luaL_ref(L, LUA_REGISTRYINDEX);
}

// mep.set_completion_source(fn): fn(prefix) -> array of candidate words
// (Phase 22).
/**
 * @brief Implements mep.set_completion_source(fn): registers fn(prefix) -> array of candidate words as the buffer's completion source.
 * @param L Lua state; arg 1 is the completion-source function.
 * @return Number of values pushed (0).
 */
int l_set_completion_source(lua_State *L) {
    int ref = check_function_ref(L);
    editor_completion_source_ref_set(lua_env_editor(L), ref);
    return 0;
}

// mep.set_completion_accept_hook(fn): see SetCompletionAcceptHookRef's
// comment (editor.h) -- Phase 23's LSP insertTextFormat=Snippet wiring.
/**
 * @brief Implements mep.set_completion_accept_hook(fn): registers fn as the hook invoked when a completion item is accepted (used for LSP insertTextFormat=Snippet expansion).
 * @param L Lua state; arg 1 is the accept-hook function.
 * @return Number of values pushed (0).
 */
int l_set_completion_accept_hook(lua_State *L) {
    int ref = check_function_ref(L);
    editor_completion_accept_hook_set(lua_env_editor(L), ref);
    return 0;
}

// mep.set_completion_resolve_hook(fn): see SetCompletionResolveHookRef's
// comment (editor.h) -- Phase 22 follow-up's completionItem/resolve gap.
int l_set_completion_resolve_hook(lua_State *L) {
    int ref = check_function_ref(L);
    editor_completion_resolve_hook_set(lua_env_editor(L), ref);
    return 0;
}

// mep.set_inline_suggestion_accept_hook(fn): fn(accepted_length) -- 0 for a
// full accept, the UTF-16 prefix length for a partial one. See
// SetInlineSuggestionAcceptHookRef's comment (editor.h).
int l_set_inline_suggestion_accept_hook(lua_State *L) {
    int ref = check_function_ref(L);
    editor_inline_suggestion_accept_hook_set(lua_env_editor(L), ref);
    return 0;
}

// mep.set_insert_tab_hook(fn): fn(shift) -> bool. Phase 23's Tab/Shift-Tab
// tabstop cycling -- see SetInsertTabHookRef's comment (editor.h).
int l_set_insert_tab_hook(lua_State *L) {
    int ref = check_function_ref(L);
    editor_insert_tab_hook_set(lua_env_editor(L), ref);
    return 0;
}

// mep.set_on_directory_open(fn): fn(path). Editor::LoadFile calls this
// whenever ":e"/"mep.open" is asked to open a path that's a directory --
// see SetDirectoryOpenHookRef's own comment (editor.h). kBuiltinFileTree's
// mep.tree_open_in_pane is the intended (and, so far, only) registrant.
int l_set_on_directory_open(lua_State *L) {
    int ref = check_function_ref(L);
    editor_directory_open_hook_set(lua_env_editor(L), ref);
    return 0;
}

// mep.set_on_quit_unsaved(fn): fn(scope) where scope is "all" (:qa/:wqa) or
// "current" (:q). Editor::QuitAll/QuitCurrent call this instead of printing
// E37 when they hit unsaved buffers -- kBuiltinPickerSources' save/discard
// popup is the intended registrant.
int l_set_on_quit_unsaved(lua_State *L) {
    int ref = check_function_ref(L);
    editor_quit_unsaved_hook_set(lua_env_editor(L), ref);
    return 0;
}

// mep.clear_inline_suggestion().
int l_clear_inline_suggestion(lua_State *L) {
    editor_inline_suggestion_clear(lua_env_editor(L));
    return 0;
}
