#ifndef MEP_EDITOR_NORMAL_H
#define MEP_EDITOR_NORMAL_H

// Normal mode and the mod1 modifier: key dispatch (counts, registers,
// operators, prefixes, the z/g/[/] families), the per-frame Normal input
// loop with its held-motion pacing, `.` repeat, macros, Lua key mappings,
// mod1 shortcuts and the fixed tab/workspace chords. The C++ editor
// supplies the services that are still its own through the
// editor_normal_host_* hooks (editor_normal.cpp).

#include "base/str.h"
#include "editor_state.h"
#include "gfx/types.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

struct LuaEnvState;

// Seconds within which a second Ctrl-C (or Ctrl-E/Ctrl-K) completes a
// Ctrl-C chord.
#define EDITOR_CTRL_C_CHORD_TIMEOUT_SEC 0.6

// Replay sentinels shared with the editor's ReplayKey (editor.h) and
// InsertReplayKey (editor_insert.h).
enum {
    EDITOR_REPLAY_ESCAPE = -1,
    EDITOR_REPLAY_ENTER = -2,
    EDITOR_REPLAY_CTRL_R = -5,
    EDITOR_REPLAY_CTRL_W = -6,
    EDITOR_REPLAY_CTRL_V = -9,
};

// Which buffer-scoped Lua hook table (SetBufferOn*).
typedef enum EditorBufferHook {
    EDITOR_HOOK_ENTER,
    EDITOR_HOOK_WRITE,
    EDITOR_HOOK_IMAGE_TOGGLE,
    EDITOR_HOOK_KEY,
} EditorBufferHook;

// Which Lua key-mapping table (mep.map / map_g / map_bracket_*).
typedef enum EditorKeyMapTable {
    EDITOR_MAP_NORMAL,
    EDITOR_MAP_VISUAL,
    EDITOR_MAP_G,
    EDITOR_MAP_VISUAL_G,
    EDITOR_MAP_BRACKET_PREV,
    EDITOR_MAP_BRACKET_NEXT,
} EditorKeyMapTable;

void editor_normal_state_init(struct EditorState *editor);
void editor_normal_state_free(struct EditorState *editor);

// --- mod1 ---
bool editor_mod1_down(struct EditorState *editor);
bool editor_mod1_key_pair(const struct EditorState *editor, GfxKey *left, GfxKey *right);
void editor_mod1_name(struct EditorState *editor, Str *out);
const char *editor_mod1_name_cstr(const struct EditorState *editor);
bool editor_mod1_consume_tap(struct EditorState *editor);
void editor_set_mod1(struct EditorState *editor, const char *name);
void editor_mod1_map(struct EditorState *editor, StrView key, int lua_ref, bool repeat, bool normal_only);
const EditorMod1Mapping *editor_mod1_mapping(const struct EditorState *editor, StrView key);
bool editor_mod1_shortcuts(struct EditorState *editor);
bool editor_tab_shortcuts(struct EditorState *editor);

// --- Lua key mappings and buffer hooks ---
void editor_keymap_set(struct EditorState *editor, EditorKeyMapTable table, StrView key, int lua_ref);
bool editor_keymap_lookup(const struct EditorState *editor, EditorKeyMapTable table, StrView key, int *ref);
void editor_register_g_mapping(struct EditorState *editor, const char *key, int ref);
void editor_register_visual_g_mapping(struct EditorState *editor, const char *key, int ref);
void editor_register_bracket_prev_mapping(struct EditorState *editor, const char *key, int ref);
void editor_register_bracket_next_mapping(struct EditorState *editor, const char *key, int ref);
// A mapping for `mode` (Normal, or any Visual mode); false when none or the
// callback returned exactly false.
bool editor_normal_lua_mapping(struct EditorState *editor, EditorMode mode, StrView key);
void editor_buffer_hook_set(struct EditorState *editor, EditorBufferHook hook, int buffer_id, int lua_ref);
int editor_buffer_hook_get(const struct EditorState *editor, EditorBufferHook hook, int buffer_id);

// --- Normal mode ---
void editor_normal_caret_repeat(const struct EditorState *editor, double *delay_sec, double *interval_sec);
void editor_normal_input(struct EditorState *editor);
void editor_normal_char(struct EditorState *editor, int codepoint, bool no_pending_state);
bool editor_normal_buffer_key_hook(struct EditorState *editor, int codepoint);
int editor_normal_take_count(struct EditorState *editor);
void editor_normal_take_register(struct EditorState *editor, char *name, bool *append);
bool editor_normal_dispatch(struct EditorState *editor, int codepoint);
bool editor_normal_mid_command(const struct EditorState *editor);
bool editor_normal_awaiting_arg(const struct EditorState *editor);
void editor_normal_cancel_pending(struct EditorState *editor);
void editor_normal_process_key(struct EditorState *editor, int key);
void editor_normal_repeat_change(struct EditorState *editor, int override_count);
void editor_normal_clamp_cursor(struct EditorState *editor);
int editor_normal_line_len(struct EditorState *editor, int row);
void editor_normal_snap_out_of_fold(struct EditorState *editor);

// --- Macros ---
void editor_macro_start(struct EditorState *editor, char reg);
void editor_macro_stop(struct EditorState *editor);
void editor_macro_play(struct EditorState *editor, char reg, int count);

// --- Host hooks (editor_normal.cpp) ---

typedef enum EditorNormalQuery {
    NORMAL_Q_TERMINAL_BUFFER,     // arg: buffer id
    NORMAL_Q_IMAGE_BUFFER,        // arg: buffer id
    NORMAL_Q_MAIL_BUFFER,         // arg: buffer id
    NORMAL_Q_NOTEBOOK_BUFFER,     // arg: buffer id
    NORMAL_Q_RMD_NOTEBOOK,        // arg: buffer id
    NORMAL_Q_SVG_BUFFER,          // the current buffer's filename is an SVG
    NORMAL_Q_HTML_BUFFER,         // ... an HTML file
    NORMAL_Q_MEPML_BUFFER,        // the current buffer is mepml
    NORMAL_Q_MEPML_PRESENT_VIEW,  // a presentation runs and the current buffer is its view
    NORMAL_Q_MEPML_PRESENT_PAGE,
    NORMAL_Q_MEPML_TERMINAL_RUN,  // arg: row; the run there, or -1
    NORMAL_Q_RMD_CHUNK,           // the .Rmd chunk at the cursor, or -1
    NORMAL_Q_DASHBOARD,           // the dashboard is showing
    NORMAL_Q_HAS_WHICHKEY,        // any <leader> binding is registered
    NORMAL_Q_PICKER_PREVIEW,      // the picker shows a preview
    NORMAL_Q_POPOUT_PREVIEW,      // the popped-out sidebar shows a preview
    NORMAL_Q_SIDEBAR_HAS_TABS,    // arg: sidebar id
    NORMAL_Q_HAS_LAST_SEARCH,
} EditorNormalQuery;

typedef enum EditorNormalAction {
    NORMAL_A_UNDO,
    NORMAL_A_REDO,
    NORMAL_A_PUSH_UNDO,
    NORMAL_A_SCROLL_HALF_PAGE,     // a: down
    NORMAL_A_SCROLL_FULL_PAGE,     // a: down
    NORMAL_A_SCROLL_CURSOR_TO,     // a: 'z', 't' or 'b'
    NORMAL_A_INCREMENT,            // a: delta
    NORMAL_A_JUMP_BACK,
    NORMAL_A_JUMP_FORWARD,
    NORMAL_A_MOVE_LINES,           // a: delta
    NORMAL_A_ENTER_NORMAL,
    NORMAL_A_ENTER_INSERT,
    NORMAL_A_ENTER_VISUAL,         // a: linewise
    NORMAL_A_ENTER_VISUAL_BLOCK,
    NORMAL_A_ENTER_COMMAND,
    NORMAL_A_ENTER_SEARCH,         // a: forward
    NORMAL_A_SEARCH_REPEAT,        // a: 'n' or 'N' (no-op without a last search)
    NORMAL_A_SEARCH_WORD,          // a: forward
    NORMAL_A_JOIN,                 // a: count, b: with_space
    NORMAL_A_PASTE,                // a: count, b: register | before << 8
    NORMAL_A_REPLACE_CHARS,        // a: codepoint, b: count
    NORMAL_A_OPEN_LINE,            // a: below
    NORMAL_A_INSERT_KEY,           // a: key (ProcessInsertKey)
    NORMAL_A_VISUAL_KEY,           // a: key (ProcessVisualKey)
    NORMAL_A_CYCLE_PANE,           // a: delta
    NORMAL_A_CLOSE_PANE,
    NORMAL_A_SPLIT_PANE,           // a: vertical
    NORMAL_A_CLOSE_FLOAT,          // a: force_write
    NORMAL_A_SYNC_MODE,            // SyncModeToActivePaneBuffer
    NORMAL_A_ORG_EXPORT,           // a: export key
    NORMAL_A_ORG_BABEL,
    NORMAL_A_RECOMPUTE_FOLDS,      // RecomputeLazyFoldProviders
    NORMAL_A_UPDATE_FOLDS,         // zx
    NORMAL_A_WHICHKEY,
    NORMAL_A_DASHBOARD_ACTIVATE,
    NORMAL_A_DASHBOARD_MOVE,       // a: delta
    NORMAL_A_DASHBOARD_SHORTCUT,   // a: key; returns whether one fired
    NORMAL_A_VIRTUAL_LINE_STEP,    // a: down; returns VirtualLineStep
    NORMAL_A_VIRTUAL_LINE_ACTIVATE,
    NORMAL_A_FIGURE_STEP,          // a: down; returns whether consumed
    NORMAL_A_MEPML_TAB_STEP,       // a: down; returns whether consumed
    NORMAL_A_MEPML_TERMINAL_FOCUS, // a: run; returns whether focused
    NORMAL_A_MEPML_TERMINAL_STOP,  // a: run
    NORMAL_A_MEPML_PRESENT_GOTO,   // a: page
    NORMAL_A_MEPML_PRESENT_CARET_OFF,
    NORMAL_A_MAIL_ACTIVATE,        // returns whether consumed
    NORMAL_A_MAIL_KEY,             // a: key, b: count; returns whether consumed
    NORMAL_A_NOTEBOOK_RUN_CELL,    // a: cell of the current buffer
    NORMAL_A_NOTEBOOK_RUN_AT_CURSOR,  // a: advance, b: insert_below
    NORMAL_A_SVG_TOGGLE,
    NORMAL_A_HTML_VIEW,            // back to the rendered page (Ctrl-V on .html)
    NORMAL_A_CLOSE_SIDEBAR,        // a: id (from overlay focus)
    NORMAL_A_SCROLL_PICKER_PREVIEW,   // a: delta
    NORMAL_A_SCROLL_POPOUT_PREVIEW,   // a: delta
    NORMAL_A_WORKSPACE_NEXT,
    NORMAL_A_WORKSPACE_PREVIOUS,
    NORMAL_A_WORKSPACE_SWITCH,     // a: workspace id
    NORMAL_A_TAB_NEW,
    NORMAL_A_TAB_MOVE_BUFFER,      // the active buffer into a new tab
    NORMAL_A_TAB_NEXT,
    NORMAL_A_TAB_PREVIOUS,
} EditorNormalAction;

Pane *editor_normal_host_pane(struct EditorState *editor);
BufferCore *editor_normal_host_buffer(struct EditorState *editor);
struct LuaEnvState *editor_normal_host_lua(const struct EditorState *editor);
int editor_normal_host_query(const struct EditorState *editor, EditorNormalQuery query, int argument);
int editor_normal_host_action(struct EditorState *editor, EditorNormalAction action, int a, int b);
void editor_normal_host_apply_operator(struct EditorState *editor, char op, CursorPos start, CursorPos end,
                                       bool linewise);
// `dn`/`dN`: the operator up to the next match of the last search (there
// is one: NORMAL_Q_HAS_LAST_SEARCH).
void editor_normal_host_operator_search(struct EditorState *editor, char key, char op, CursorPos start);
// A :command registered from Lua (RegisterLuaCommand).
bool editor_normal_host_lua_command(const struct EditorState *editor, const char *name, int *ref);

#ifdef __cplusplus
}
#endif

#endif
