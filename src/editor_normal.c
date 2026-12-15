#include "editor_normal.h"

#include "base/map.h"
#include "editor_bridge.h"
#include "editor_collab.h"
#include "editor_fold.h"
#include "editor_motion.h"
#include "editor_notify.h"
#include "folds.h"
#include "gfx/input.h"
#include "gfx/platform.h"
#include "lua_env.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// --- Small helpers ----------------------------------------------------------

static int normal_max(int a, int b) { return a > b ? a : b; }
static int normal_min(int a, int b) { return a < b ? a : b; }
static double normal_maxd(double a, double b) { return a > b ? a : b; }

static Pane *cur_pane(EditorState *editor) { return editor_normal_host_pane(editor); }
static BufferCore *cur_buffer(EditorState *editor) { return editor_normal_host_buffer(editor); }
static int buffer_line_count(const BufferCore *buffer) { return (int)buffer->lines.len; }

static int act(EditorState *editor, EditorNormalAction action, int a, int b) {
    return editor_normal_host_action(editor, action, a, b);
}

static int query(const EditorState *editor, EditorNormalQuery q, int argument) {
    return editor_normal_host_query(editor, q, argument);
}

static bool ctrl_down(void) { return gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL); }
static bool shift_down(void) { return gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT); }
static bool alt_down(void) { return gfx_is_key_down(GFX_KEY_LEFT_ALT) || gfx_is_key_down(GFX_KEY_RIGHT_ALT); }
static bool super_down(void) { return gfx_is_key_down(GFX_KEY_LEFT_SUPER) || gfx_is_key_down(GFX_KEY_RIGHT_SUPER); }
static bool enter_pressed(void) { return gfx_is_key_pressed(GFX_KEY_ENTER) || gfx_is_key_pressed(GFX_KEY_KP_ENTER); }

// The same physical combo may also have queued a char event (e.g. Alt as
// compose on some layouts); drop it so it isn't typed next frame.
static void drain_chars(void) {
    while (gfx_get_char_pressed() > 0) {
    }
}

static bool is_visual_mode(EditorMode mode) {
    return mode == EDITOR_MODE_VISUAL || mode == EDITOR_MODE_VISUAL_LINE || mode == EDITOR_MODE_VISUAL_BLOCK;
}

static void keys_assign(EditorKeyList *dst, const EditorKeyList *src) {
    if (dst == src) return;
    array_clear(dst);
    array_reserve(dst, src->len);
    if (src->len) memcpy(dst->items, src->items, src->len * sizeof(int));
    dst->len = src->len;
}

static void record_macro_key(EditorState *editor, int key) { array_push(&editor->macro_recording_buffer_, key); }

// --- State lifetime ---------------------------------------------------------

static StrMap *keymap_table(EditorState *editor, EditorKeyMapTable table) {
    switch (table) {
        case EDITOR_MAP_NORMAL: return &editor->normal_mappings_;
        case EDITOR_MAP_VISUAL: return &editor->visual_mappings_;
        case EDITOR_MAP_G: return &editor->g_mappings_;
        case EDITOR_MAP_VISUAL_G: return &editor->visual_g_mappings_;
        case EDITOR_MAP_BRACKET_PREV: return &editor->bracket_prev_mappings_;
        case EDITOR_MAP_BRACKET_NEXT: return &editor->bracket_next_mappings_;
    }
    return &editor->normal_mappings_;
}

static IntMap *hook_table(EditorState *editor, EditorBufferHook hook) {
    switch (hook) {
        case EDITOR_HOOK_ENTER: return &editor->enter_hook_refs_;
        case EDITOR_HOOK_WRITE: return &editor->write_hook_refs_;
        case EDITOR_HOOK_IMAGE_TOGGLE: return &editor->image_toggle_hook_refs_;
        case EDITOR_HOOK_KEY: return &editor->key_hook_refs_;
    }
    return &editor->key_hook_refs_;
}

void editor_normal_state_init(EditorState *editor) {
    strmap_init(&editor->mod1_mappings_, sizeof(EditorMod1Mapping));
    for (int t = EDITOR_MAP_NORMAL; t <= EDITOR_MAP_BRACKET_NEXT; t++)
        strmap_init(keymap_table(editor, (EditorKeyMapTable)t), sizeof(int));
    for (int h = EDITOR_HOOK_ENTER; h <= EDITOR_HOOK_KEY; h++) intmap_init(hook_table(editor, (EditorBufferHook)h), sizeof(int));
    for (int i = 0; i < EDITOR_MOTION_REPEAT_KEYS; i++) {
        editor->motion_repeat_[i] = (EditorMotionRepeat){-1.0, -1.0, -1.0, false};
    }
}

// The key lists are ListFields to C++, which frees them itself.
void editor_normal_state_free(EditorState *editor) {
    strmap_free(&editor->mod1_mappings_);
    for (int t = EDITOR_MAP_NORMAL; t <= EDITOR_MAP_BRACKET_NEXT; t++) strmap_free(keymap_table(editor, (EditorKeyMapTable)t));
    for (int h = EDITOR_HOOK_ENTER; h <= EDITOR_HOOK_KEY; h++) intmap_free(hook_table(editor, (EditorBufferHook)h));
}

// --- Lua key mappings and buffer hooks --------------------------------------

void editor_keymap_set(EditorState *editor, EditorKeyMapTable table, StrView key, int lua_ref) {
    *(int *)strmap_put(keymap_table(editor, table), key, NULL) = lua_ref;
}

bool editor_keymap_lookup(const EditorState *editor, EditorKeyMapTable table, StrView key, int *ref) {
    const int *found = strmap_get(keymap_table((EditorState *)editor, table), key);
    if (!found) return false;
    *ref = *found;
    return true;
}

void editor_register_g_mapping(EditorState *editor, const char *key, int ref) {
    editor_keymap_set(editor, EDITOR_MAP_G, sv_from_cstr(key), ref);
}
void editor_register_visual_g_mapping(EditorState *editor, const char *key, int ref) {
    editor_keymap_set(editor, EDITOR_MAP_VISUAL_G, sv_from_cstr(key), ref);
}
void editor_register_bracket_prev_mapping(EditorState *editor, const char *key, int ref) {
    editor_keymap_set(editor, EDITOR_MAP_BRACKET_PREV, sv_from_cstr(key), ref);
}
void editor_register_bracket_next_mapping(EditorState *editor, const char *key, int ref) {
    editor_keymap_set(editor, EDITOR_MAP_BRACKET_NEXT, sv_from_cstr(key), ref);
}

bool editor_normal_lua_mapping(EditorState *editor, EditorMode mode, StrView key) {
    struct LuaEnvState *lua = editor_normal_host_lua(editor);
    if (!lua) return false;
    EditorKeyMapTable table;
    if (mode == EDITOR_MODE_NORMAL) {
        table = EDITOR_MAP_NORMAL;
    } else if (is_visual_mode(mode)) {
        table = EDITOR_MAP_VISUAL;
    } else {
        return false;
    }
    int ref = 0;
    if (!editor_keymap_lookup(editor, table, key, &ref)) return false;
    // A callback returning exactly `false` passes the key on to the
    // builtin (a mapping that only applies in some buffers); anything
    // else, nil included, consumes it.
    return lua_env_call_ref_for_handled(lua, ref);
}

void editor_buffer_hook_set(EditorState *editor, EditorBufferHook hook, int buffer_id, int lua_ref) {
    IntMap *map = hook_table(editor, hook);
    if (lua_ref == 0) intmap_remove(map, (uint64_t)(int64_t)buffer_id, NULL);
    else *(int *)intmap_put(map, (uint64_t)(int64_t)buffer_id, NULL) = lua_ref;
}

int editor_buffer_hook_get(const EditorState *editor, EditorBufferHook hook, int buffer_id) {
    const int *ref = intmap_get(hook_table((EditorState *)editor, hook), (uint64_t)(int64_t)buffer_id);
    return ref ? *ref : 0;
}

// --- mod1 -------------------------------------------------------------------

bool editor_mod1_down(EditorState *editor) {
    switch (editor->mod1_) {
        case EDITOR_MOD1_ALT: return alt_down();
        case EDITOR_MOD1_CONTROL: return ctrl_down();
        case EDITOR_MOD1_SHIFT: return shift_down();
        case EDITOR_MOD1_SUPER: return super_down();
    }
    return false;
}

// A tap is a quick press-and-release; past this the press was a held
// modifier (or a chord whose other key never reached us), not a gesture.
#define MOD1_TAP_MAX_SECONDS 0.75

// The two mod1 keys, whichever physical key mod1 currently is. False for a
// mod1_ this build doesn't map to a real key pair.
bool editor_mod1_key_pair(const EditorState *editor, GfxKey *left, GfxKey *right) {
    switch (editor->mod1_) {
        case EDITOR_MOD1_ALT: *left = GFX_KEY_LEFT_ALT; *right = GFX_KEY_RIGHT_ALT; return true;
        case EDITOR_MOD1_CONTROL: *left = GFX_KEY_LEFT_CONTROL; *right = GFX_KEY_RIGHT_CONTROL; return true;
        case EDITOR_MOD1_SHIFT: *left = GFX_KEY_LEFT_SHIFT; *right = GFX_KEY_RIGHT_SHIFT; return true;
        case EDITOR_MOD1_SUPER: *left = GFX_KEY_LEFT_SUPER; *right = GFX_KEY_RIGHT_SUPER; return true;
    }
    return false;
}

const char *editor_mod1_name_cstr(const EditorState *editor) {
    switch (editor->mod1_) {
        case EDITOR_MOD1_ALT: return "Alt";
        case EDITOR_MOD1_CONTROL: return "Ctrl";
        case EDITOR_MOD1_SHIFT: return "Shift";
        case EDITOR_MOD1_SUPER: return "Super";
    }
    return "mod1";
}

void editor_mod1_name(EditorState *editor, Str *out) { str_set(out, sv_from_cstr(editor_mod1_name_cstr(editor))); }

bool editor_mod1_consume_tap(EditorState *editor) {
    GfxKey left = GFX_KEY_NONE, right = GFX_KEY_NONE;
    if (!editor_mod1_key_pair(editor, &left, &right)) return false;

    // Arm on the press edge. Re-arming on every press is deliberate: a
    // second mod1 going down while the first is still held restarts the
    // window rather than counting as the "something else happened" that
    // disarms below.
    if (gfx_is_key_pressed(left) || gfx_is_key_pressed(right)) {
        editor->mod1_tap_armed_ = true;
        editor->mod1_tap_down_at_ = gfx_get_time();
    }

    if (editor->mod1_tap_armed_) {
        // Anything that makes this press part of a combination rather than
        // a tap on its own disarms it, checked while mod1 is still held.
        // Every non-modifier key (the enum is small and contiguous, and a
        // state scan doesn't drain the event queue); the modifier pairs
        // are handled after the loop.
        bool disarm = false;
        for (int k = GFX_KEY_A; k <= GFX_KEY_UP; k++) {
            const GfxKey key = (GfxKey)k;
            if (key == GFX_KEY_LEFT_ALT || key == GFX_KEY_RIGHT_ALT || key == GFX_KEY_LEFT_CONTROL ||
                key == GFX_KEY_RIGHT_CONTROL || key == GFX_KEY_LEFT_SHIFT || key == GFX_KEY_RIGHT_SHIFT ||
                key == GFX_KEY_LEFT_SUPER || key == GFX_KEY_RIGHT_SUPER) {
                continue;
            }
            if (gfx_is_key_down(key)) {
                disarm = true;
                break;
            }
        }
        // A second modifier held alongside mod1 (mod1+Shift+h resize,
        // mod1+Ctrl+h move), excluding whichever one mod1 itself is.
        if (editor->mod1_ != EDITOR_MOD1_CONTROL && ctrl_down()) disarm = true;
        if (editor->mod1_ != EDITOR_MOD1_SHIFT && shift_down()) disarm = true;
        if (editor->mod1_ != EDITOR_MOD1_SUPER && super_down()) disarm = true;
        if (editor->mod1_ != EDITOR_MOD1_ALT && alt_down()) disarm = true;
        // Mouse activity during the press: alt-drag, alt-scroll, alt-click.
        if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT) || gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_RIGHT) ||
            gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_MIDDLE) || gfx_get_mouse_wheel_move_v().y != 0.0f ||
            gfx_get_mouse_wheel_move_v().x != 0.0f) {
            disarm = true;
        }
        // Keyboard focus left the window with mod1 still down: the backend
        // reports every held key released that frame, which would otherwise
        // look exactly like letting go of a bare mod1 (alt-tab).
        if (gfx_window_focus_lost_this_frame()) disarm = true;
        // A press held longer than this stops being a tap.
        if (gfx_get_time() - editor->mod1_tap_down_at_ > MOD1_TAP_MAX_SECONDS) disarm = true;
        if (disarm) editor->mod1_tap_armed_ = false;
    }

    if (!gfx_is_key_released(left) && !gfx_is_key_released(right)) return false;
    // Only the release of the last held mod1 completes a tap.
    if (gfx_is_key_down(left) || gfx_is_key_down(right)) return false;
    const bool tapped = editor->mod1_tap_armed_;
    editor->mod1_tap_armed_ = false;
    return tapped;
}

void editor_set_mod1(EditorState *editor, const char *name) {
    Str lower = STR_INIT;
    for (const char *p = name; *p; p++) {
        const unsigned char c = (unsigned char)*p;
        str_push(&lower, (char)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c));
    }
    const StrView l = str_view(&lower);
    if (sv_eq_cstr(l, "alt")) {
        editor->mod1_ = EDITOR_MOD1_ALT;
    } else if (sv_eq_cstr(l, "ctrl") || sv_eq_cstr(l, "control")) {
        editor->mod1_ = EDITOR_MOD1_CONTROL;
    } else if (sv_eq_cstr(l, "shift")) {
        editor->mod1_ = EDITOR_MOD1_SHIFT;
    } else if (sv_eq_cstr(l, "super") || sv_eq_cstr(l, "cmd") || sv_eq_cstr(l, "meta")) {
        editor->mod1_ = EDITOR_MOD1_SUPER;
    } else {
        str_set(&editor->status_message_, SV_LIT("Unknown mod1 key: "));
        str_append(&editor->status_message_, sv_from_cstr(name));
    }
    str_free(&lower);
}

void editor_mod1_map(EditorState *editor, StrView key, int lua_ref, bool repeat, bool normal_only) {
    EditorMod1Mapping *m = strmap_put(&editor->mod1_mappings_, key, NULL);
    *m = (EditorMod1Mapping){lua_ref, repeat, normal_only};
}

const EditorMod1Mapping *editor_mod1_mapping(const EditorState *editor, StrView key) {
    return strmap_get(&editor->mod1_mappings_, key);
}

// The one spelling of the mod1 key prefix ("C-", "S-", "C-S-").
static void mod1_key_name(Str *out, bool extra_ctrl, bool extra_shift, StrView base) {
    str_clear(out);
    if (extra_ctrl && extra_shift) str_append(out, SV_LIT("C-S-"));
    else if (extra_ctrl) str_append(out, SV_LIT("C-"));
    else if (extra_shift) str_append(out, SV_LIT("S-"));
    str_append(out, base);
}

static bool scroll_key(GfxKey key) { return gfx_is_key_pressed(key) || gfx_is_key_pressed_repeat(key); }

static bool mod1_fire(EditorState *editor, const Str *name) {
    const EditorMod1Mapping *m = editor_mod1_mapping(editor, str_view(name));
    struct LuaEnvState *lua = editor_normal_host_lua(editor);
    if (!m || !lua || (m->normal_only && editor->mode_ != EDITOR_MODE_NORMAL)) return false;
    lua_env_call_ref(lua, m->lua_ref);
    drain_chars();
    return true;
}

bool editor_mod1_shortcuts(EditorState *editor) {
    if (!editor_mod1_down(editor) || strmap_len(&editor->mod1_mappings_) == 0) return false;
    // A held Ctrl/Shift alongside mod1 looks up the "C-"/"S-"/"C-S-"
    // prefixed key instead of the bare one; only checked when mod1 itself
    // isn't that same key.
    const bool extra_ctrl = editor->mod1_ != EDITOR_MOD1_CONTROL && ctrl_down();
    const bool extra_shift = editor->mod1_ != EDITOR_MOD1_SHIFT && shift_down();
    // mod1+d closes a focused sidebar instead of the buffer behind it.
    if (editor->mode_ == EDITOR_MODE_SIDEBAR && !extra_ctrl && !extra_shift && gfx_is_key_pressed(GFX_KEY_D)) {
        act(editor, NORMAL_A_CLOSE_SIDEBAR, editor->focused_sidebar_id_, 0);
        drain_chars();
        return true;
    }
    // mod1+j/k scroll an open picker's preview (held keys repeat).
    if (editor->mode_ == EDITOR_MODE_PICKER && !extra_ctrl && !extra_shift && query(editor, NORMAL_Q_PICKER_PREVIEW, 0) &&
        (scroll_key(GFX_KEY_J) || scroll_key(GFX_KEY_K))) {
        act(editor, NORMAL_A_SCROLL_PICKER_PREVIEW, scroll_key(GFX_KEY_J) ? 1 : -1, 0);
        drain_chars();
        return true;
    }
    // ... and a popped-out sidebar's preview.
    if (!extra_ctrl && !extra_shift && query(editor, NORMAL_Q_POPOUT_PREVIEW, 0) &&
        (scroll_key(GFX_KEY_J) || scroll_key(GFX_KEY_K))) {
        act(editor, NORMAL_A_SCROLL_POPOUT_PREVIEW, scroll_key(GFX_KEY_J) ? 1 : -1, 0);
        drain_chars();
        return true;
    }
    Str name = STR_INIT;
    bool handled = false;
    for (int key = GFX_KEY_A; key <= GFX_KEY_Z && !handled; key++) {
        // Repeats only fire a mapping registered with `repeat`.
        const bool pressed = gfx_is_key_pressed((GfxKey)key);
        const bool repeated = !pressed && gfx_is_key_pressed_repeat((GfxKey)key);
        if (!pressed && !repeated) continue;
        const char base = (char)('a' + (key - GFX_KEY_A));
        mod1_key_name(&name, extra_ctrl, extra_shift, sv_make(&base, 1));
        const EditorMod1Mapping *m = editor_mod1_mapping(editor, str_view(&name));
        struct LuaEnvState *lua = editor_normal_host_lua(editor);
        if (!m || !lua) continue;
        if (repeated && !m->repeat) continue;
        if (m->normal_only && editor->mode_ != EDITOR_MODE_NORMAL) continue;
        lua_env_call_ref(lua, m->lua_ref);
        drain_chars();
        handled = true;
    }
    // Tab (mod1+Tab / mod1+Shift+Tab: pane buffer-tab cycling).
    if (!handled && gfx_is_key_pressed(GFX_KEY_TAB)) {
        mod1_key_name(&name, extra_ctrl, extra_shift, SV_LIT("Tab"));
        handled = mod1_fire(editor, &name);
    }
    // Return, checked in every mode (a "CR" mapping tells Normal from
    // Visual itself).
    if (!handled && enter_pressed()) {
        const int buffer_id = cur_pane(editor)->buffer_id;
        // A notebook (.ipynb only) claims mod1+Enter for "run cell and
        // insert a new one below".
        if (query(editor, NORMAL_Q_NOTEBOOK_BUFFER, buffer_id) && !query(editor, NORMAL_Q_RMD_NOTEBOOK, buffer_id) &&
            (editor->mode_ == EDITOR_MODE_NORMAL || editor->mode_ == EDITOR_MODE_INSERT)) {
            if (editor->mode_ == EDITOR_MODE_INSERT) act(editor, NORMAL_A_INSERT_KEY, EDITOR_REPLAY_ESCAPE, 0);
            act(editor, NORMAL_A_NOTEBOOK_RUN_AT_CURSOR, 0, 1);
            drain_chars();
            handled = true;
        } else {
            // Shift-only on purpose: nothing registers a "C-CR".
            str_set(&name, extra_shift ? SV_LIT("S-CR") : SV_LIT("CR"));
            handled = mod1_fire(editor, &name);
        }
    }
    str_free(&name);
    return handled;
}

// Ctrl-T (new tab), Ctrl-Alt-T (move buffer), Ctrl-Tab / Ctrl-Shift-Tab
// (next / previous tab), Ctrl-Shift-T / Ctrl-Alt-]/[ (workspaces) and
// Alt-1..Alt-9 (workspace by number): fixed global bindings checked before
// mode dispatch, not user-remappable mod1 mappings.
bool editor_tab_shortcuts(EditorState *editor) {
    const bool ctrl = ctrl_down();
    const bool alt = alt_down();
    const bool shift = shift_down();
    if (ctrl && shift && gfx_is_key_pressed(GFX_KEY_T)) {
        struct LuaEnvState *lua = editor_normal_host_lua(editor);
        if (lua) lua_env_do_string(lua, "mep.workspace_new_prompt()");
        return true;
    }
    if (ctrl && alt && gfx_is_key_pressed(GFX_KEY_RIGHT_BRACKET)) {
        act(editor, NORMAL_A_WORKSPACE_NEXT, 0, 0);
        return true;
    }
    if (ctrl && alt && gfx_is_key_pressed(GFX_KEY_LEFT_BRACKET)) {
        act(editor, NORMAL_A_WORKSPACE_PREVIOUS, 0, 0);
        return true;
    }
    if (ctrl && gfx_is_key_pressed(GFX_KEY_T)) {
        if (alt) {
            act(editor, NORMAL_A_TAB_MOVE_BUFFER, 0, 0);
            drain_chars();
        } else {
            act(editor, NORMAL_A_TAB_NEW, 0, 0);
        }
        return true;
    }
    // Ctrl-Tab in a tabbed sidebar pane cycles that panel's own views.
    if (ctrl && !alt && editor->mode_ == EDITOR_MODE_SIDEBAR_PANE && gfx_is_key_pressed(GFX_KEY_TAB)) {
        const int sidebar_id = editor_sidebar_for_pane_buffer(editor, cur_pane(editor)->buffer_id);
        if (sidebar_id && query(editor, NORMAL_Q_SIDEBAR_HAS_TABS, sidebar_id)) {
            editor_sidebar_select_tab(editor, sidebar_id, editor_sidebar_active_tab(editor, sidebar_id) + (shift ? -1 : 1));
            return true;
        }
    }
    // Ctrl-Tab / Ctrl-Shift-Tab: the active workspace's tabs.
    if (ctrl && !alt && gfx_is_key_pressed(GFX_KEY_TAB)) {
        act(editor, shift ? NORMAL_A_TAB_PREVIOUS : NORMAL_A_TAB_NEXT, 0, 0);
        return true;
    }
    // Alt-1..9: the Nth workspace of the active project.
    if (alt && !ctrl) {
        for (int key = GFX_KEY_ONE; key <= GFX_KEY_NINE; key++) {
            if (!gfx_is_key_pressed((GfxKey)key)) continue;
            const int idx = key - GFX_KEY_ONE;
            const Project *project = &editor->projects_.items[editor->active_project_];
            if (idx < (int)project->workspaces.len) {
                act(editor, NORMAL_A_WORKSPACE_SWITCH, project->workspaces.items[idx].id, 0);
            } else {
                str_clear(&editor->status_message_);
                str_appendf(&editor->status_message_, "No workspace %d", idx + 1);
            }
            drain_chars();
            return true;
        }
    }
    return false;
}

// --- Cursor helpers ---------------------------------------------------------

int editor_normal_line_len(EditorState *editor, int row) {
    const BufferCore *buffer = cur_buffer(editor);
    if (row < 0 || row >= buffer_line_count(buffer)) return 0;
    return (int)buffer->lines.items[row].len;
}

static CursorPos first_nonblank(EditorState *editor, int row) {
    const MotionPosition p = editor_motion_first_nonblank(cur_buffer(editor), row);
    return (CursorPos){p.row, p.col};
}

void editor_normal_clamp_cursor(EditorState *editor) {
    CursorPos *cursor = &cur_pane(editor)->cursor;
    const BufferCore *buffer = cur_buffer(editor);
    cursor->row = normal_max(0, normal_min(cursor->row, buffer_line_count(buffer) - 1));
    // A closed fold hides every row after its own start row: the cursor
    // can never rest inside one.
    int fold_start = 0;
    if (folds_row_hidden(buffer->folds.items, buffer->folds.len, cursor->row, &fold_start)) cursor->row = fold_start;
    const int len = editor_normal_line_len(editor, cursor->row);
    const int max_col =
        (editor->mode_ == EDITOR_MODE_INSERT || editor->mode_ == EDITOR_MODE_COMMAND) ? len : normal_max(0, len - 1);
    cursor->col = normal_max(0, normal_min(cursor->col, max_col));
    // Never rest mid-codepoint.
    const Str *line = &buffer->lines.items[cursor->row];
    while (cursor->col > 0 && cursor->col < (int)line->len && ((unsigned char)line->ptr[cursor->col] & 0xC0) == 0x80) {
        cursor->col--;
    }
}

void editor_normal_snap_out_of_fold(EditorState *editor) {
    const BufferCore *buffer = cur_buffer(editor);
    int start_row = 0;
    if (!folds_row_hidden(buffer->folds.items, buffer->folds.len, cur_pane(editor)->cursor.row, &start_row)) return;
    cur_pane(editor)->cursor = first_nonblank(editor, normal_max(0, normal_min(start_row, buffer_line_count(buffer) - 1)));
    editor_normal_clamp_cursor(editor);
}

static void record_jump_from(EditorState *editor, CursorPos pos) {
    editor_motion_record_jump(cur_buffer(editor), cur_pane(editor), &pos);
}

static bool resolve_motion(EditorState *editor, char c, CursorPos from, int count, CursorPos *target, bool *linewise,
                           bool *inclusive) {
    MotionPosition resolved = {0, 0};
    if (!editor_motion_resolve(cur_buffer(editor), cur_pane(editor), c, (MotionPosition){from.row, from.col}, count,
                               &resolved, linewise, inclusive)) {
        return false;
    }
    *target = (CursorPos){resolved.row, resolved.col};
    return true;
}

static bool resolve_find(EditorState *editor, char cmd, CursorPos from, char ch, int count, CursorPos *target) {
    MotionPosition resolved = {0, 0};
    if (!editor_motion_find(cur_buffer(editor), cmd, (MotionPosition){from.row, from.col}, ch, count, &resolved))
        return false;
    *target = (CursorPos){resolved.row, resolved.col};
    return true;
}

static void apply_operator(EditorState *editor, char op, CursorPos start, CursorPos end, bool linewise) {
    editor_normal_host_apply_operator(editor, op, start, end, linewise);
}

// --- Normal-mode state ------------------------------------------------------

int editor_normal_take_count(EditorState *editor) {
    const int n = editor->pending_count_;
    editor->pending_count_ = 0;
    return n;
}

void editor_normal_take_register(EditorState *editor, char *name, bool *append) {
    *name = editor->pending_register_;
    *append = editor->pending_register_append_;
    editor->pending_register_ = 0;
    editor->pending_register_append_ = false;
}

bool editor_normal_mid_command(const EditorState *e) {
    return e->pending_op_ != 0 || e->pending_g_ || e->pending_bracket_prev_ || e->pending_bracket_next_ ||
           e->pending_find_ != 0 || e->pending_textobj_scope_ != 0 || e->pending_mark_jump_ != 0 ||
           e->pending_mark_set_ || e->pending_ctrl_w_ || e->pending_org_export_ || e->pending_z_ ||
           e->pending_capital_z_ || e->pending_count_ != 0 || e->awaiting_register_name_ || e->pending_register_ != 0 ||
           e->pending_macro_record_ || e->awaiting_macro_play_ || e->pending_replace_;
}

bool editor_normal_awaiting_arg(const EditorState *e) {
    return e->pending_op_ != 0 || e->pending_g_ || e->pending_bracket_prev_ || e->pending_bracket_next_ ||
           e->pending_find_ != 0 || e->pending_textobj_scope_ != 0 || e->pending_mark_jump_ != 0 ||
           e->pending_mark_set_ || e->pending_ctrl_w_ || e->pending_org_export_ || e->pending_z_ ||
           e->pending_capital_z_ || e->awaiting_register_name_ || e->pending_macro_record_ || e->awaiting_macro_play_ ||
           e->pending_replace_;
}

void editor_normal_cancel_pending(EditorState *e) {
    e->pending_op_ = 0;
    e->pending_op_count_ = 0;
    e->pending_g_ = false;
    e->pending_bracket_prev_ = false;
    e->pending_bracket_next_ = false;
    e->pending_find_ = 0;
    e->pending_mark_jump_ = 0;
    e->pending_mark_set_ = false;
    e->pending_textobj_scope_ = 0;
    e->pending_ctrl_w_ = false;
    e->pending_org_export_ = false;
    e->pending_z_ = false;
    e->pending_capital_z_ = false;
    e->pending_count_ = 0;
    e->awaiting_register_name_ = false;
    e->pending_register_ = 0;
    e->pending_register_append_ = false;
    e->pending_macro_record_ = false;
    e->awaiting_macro_play_ = false;
    e->pending_replace_ = false;
    e->pending_replace_count_ = 0;
    array_clear(&e->change_scratch_);
    e->change_recording_active_ = false;
}

// --- Normal-mode keys -------------------------------------------------------

bool editor_normal_buffer_key_hook(EditorState *editor, int cp) {
    const int buffer_id = cur_pane(editor)->buffer_id;
    if (cp > 0 && cp <= 127 && query(editor, NORMAL_Q_MAIL_BUFFER, buffer_id)) {
        // The mail pane's own single-key commands, offered the same
        // "nothing mid-flight" way as a Lua hook; a pending count is handed
        // over (3dd deletes three messages).
        const int count = editor->pending_count_;
        editor->pending_count_ = 0;
        const bool mid = editor_normal_mid_command(editor);
        editor->pending_count_ = count;
        if (!mid && act(editor, NORMAL_A_MAIL_KEY, cp, count)) {
            editor->pending_count_ = 0;
            return true;
        }
        return false;
    }
    struct LuaEnvState *lua = editor_normal_host_lua(editor);
    if (cp <= 0 || cp > 127 || !lua) return false;
    const int ref = editor_buffer_hook_get(editor, EDITOR_HOOK_KEY, buffer_id);
    if (ref == 0) return false;
    const int count = editor->pending_count_;
    editor->pending_count_ = 0;
    const bool mid = editor_normal_mid_command(editor);
    editor->pending_count_ = count;
    if (mid) return false;
    const char key = (char)cp;
    if (!lua_env_call_ref_with_string_for_bool(lua, ref, sv_make(&key, 1))) return false;
    editor->pending_count_ = 0;
    return true;
}

void editor_normal_char(EditorState *editor, int cp, bool no_pending_state) {
    bool consumed = false;
    // The leader key only takes over once a <leader> sequence exists.
    if (no_pending_state && cp == (int)editor->leader_key_ && query(editor, NORMAL_Q_HAS_WHICHKEY, 0)) {
        act(editor, NORMAL_A_WHICHKEY, 0, 0);
        consumed = true;
    } else if (editor_normal_buffer_key_hook(editor, cp)) {
        consumed = true;
    } else if (no_pending_state && cp != '"' && cp <= 127) {
        const char key = (char)cp;
        consumed = editor_normal_lua_mapping(editor, EDITOR_MODE_NORMAL, sv_make(&key, 1));
    }
    if (consumed) {
        if (editor->recording_macro_ && !editor->replaying_change_ && !editor->replaying_macro_) record_macro_key(editor, cp);
    } else {
        editor_normal_process_key(editor, cp);
    }
}

// The z prefix: fold commands plus z{z,t,b} view repositioning.
static void dispatch_z(EditorState *editor, char c) {
    editor->pending_z_ = false;
    // Consumed either way, so a count never leaks into the next key; only
    // zF uses it.
    const int count = editor_normal_take_count(editor);
    const int row = cur_pane(editor)->cursor.row;
    // Lazy providers recompute before the commands that read them.
    if (strchr("aAoOcCvmrRMjk", c) != NULL) act(editor, NORMAL_A_RECOMPUTE_FOLDS, 0, 0);
    editor_fold_normalize_if_stale(cur_buffer(editor));
    BufferCore *buffer = cur_buffer(editor);
    switch (c) {
        case 'z':
        case 't':
        case 'b': act(editor, NORMAL_A_SCROLL_CURSOR_TO, c, 0); break;
        case 'a':
            editor_fold_enable(buffer, true);
            editor_fold_toggle_at(buffer, cur_pane(editor)->cursor.row);
            break;
        case 'A':
            editor_fold_enable(buffer, true);
            editor_fold_set_at(buffer, row, !editor_fold_closed_at(buffer, row), true);
            break;
        case 'o': editor_fold_set_at(buffer, row, false, false); break;
        case 'O': editor_fold_set_at(buffer, row, false, true); break;
        case 'c':
            editor_fold_enable(buffer, true);
            editor_fold_set_at(buffer, row, true, false);
            break;
        case 'C':
            editor_fold_enable(buffer, true);
            editor_fold_set_at(buffer, row, true, true);
            break;
        case 'v': editor_fold_reveal(buffer, row); break;
        case 'M':
            editor_fold_enable(buffer, true);
            editor_fold_set_all(buffer, true);
            break;
        case 'R': editor_fold_set_all(buffer, false); break;
        case 'm':
            editor_fold_enable(buffer, true);
            editor_fold_adjust_level(buffer, -1);
            break;
        case 'r': editor_fold_adjust_level(buffer, 1); break;
        case 'F': {
            // zf's Normal-mode form: [count] lines from the cursor down.
            const int end_row = row + normal_max(1, count) - 1;
            if (end_row <= row) {
                editor_status_set(editor, SV_LIT("Fold needs at least two lines"));
                break;
            }
            editor_fold_create(buffer, row, end_row, true, SV_LIT("manual"));
            cur_pane(editor)->cursor = first_nonblank(editor, normal_min(row, buffer_line_count(buffer) - 1));
            editor_normal_clamp_cursor(editor);
            break;
        }
        case 'd':
        case 'D':
            if (!editor_fold_delete_at(buffer, row, c == 'D')) editor_status_set(editor, SV_LIT("No fold at the cursor"));
            break;
        case 'E':
            editor_fold_delete_all(buffer);
            editor_status_set(editor, SV_LIT("All folds deleted -- zx rebuilds them"));
            break;
        case 'j':
        case 'k': {
            const int target = (c == 'j') ? editor_fold_next_start(buffer, row) : editor_fold_prev_end(buffer, row);
            if (target < 0) {
                editor_status_set(editor, c == 'j' ? SV_LIT("No fold below the cursor") : SV_LIT("No fold above the cursor"));
                break;
            }
            cur_pane(editor)->cursor.row = target;
            editor_normal_clamp_cursor(editor);
            break;
        }
        case 'i': editor_fold_enable(buffer, !buffer->fold_enabled); break;
        case 'n': editor_fold_enable(buffer, false); break;
        case 'N': editor_fold_enable(buffer, true); break;
        case 'x': act(editor, NORMAL_A_UPDATE_FOLDS, 0, 0); break;
        default: break;
    }
    // Only the closing commands can strand the cursor inside a fold.
    if (strchr("aAcCMmiN", c) != NULL) editor_normal_snap_out_of_fold(editor);
}

static void call_lua_ref(EditorState *editor, int ref) {
    struct LuaEnvState *lua = editor_normal_host_lua(editor);
    if (lua) lua_env_call_ref(lua, ref);
}

static void set_pending_op(EditorState *editor, char op) {
    editor->pending_op_ = op;
    editor->pending_op_start_ = cur_pane(editor)->cursor;
    editor->pending_op_count_ = editor_normal_take_count(editor);
}

// An operator waiting for its motion (pending_op_ set).
static void dispatch_operator(EditorState *editor, char c) {
    const char op = editor->pending_op_;
    const CursorPos start = editor->pending_op_start_;

    // Text object: "i"/"a" was the last key; this one names the object.
    if (editor->pending_textobj_scope_) {
        const char scope = editor->pending_textobj_scope_;
        editor->pending_textobj_scope_ = 0;
        editor->pending_op_ = 0;
        const int count = normal_max(1, editor->pending_op_count_) * normal_max(1, editor_normal_take_count(editor));
        editor->pending_op_count_ = 0;
        MotionRange range = {{0, 0}, {0, 0}};
        bool linewise = false;
        if (editor_motion_text_object(cur_buffer(editor), (MotionPosition){start.row, start.col}, scope, c, count, &range,
                                      &linewise)) {
            apply_operator(editor, op, (CursorPos){range.start.row, range.start.col},
                           (CursorPos){range.end.row, range.end.col}, linewise);
        }
        return;
    }

    if (c == op) {
        // dd / yy / cc: linewise over the current line(s); the operator's
        // own count and the doubled key's multiply.
        editor->pending_op_ = 0;
        const int n = normal_max(1, editor->pending_op_count_) * normal_max(1, editor_normal_take_count(editor));
        editor->pending_op_count_ = 0;
        const int last_row = normal_min(buffer_line_count(cur_buffer(editor)) - 1, start.row + n - 1);
        apply_operator(editor, op, (CursorPos){start.row, 0}, (CursorPos){last_row, 0}, true);
        return;
    }
    if (c == 'i' || c == 'a') {
        editor->pending_textobj_scope_ = c;
        return;
    }
    if (c == 'f' || c == 'F' || c == 't' || c == 'T') {
        editor->pending_find_ = c;
        return;
    }
    if (c == '`' || c == '\'') {
        editor->pending_mark_jump_ = c;
        return;
    }
    // Search as an operator motion: the pattern is typed in search mode,
    // whose Enter applies the still-pending operator.
    if (c == '/' || c == '?') {
        editor_normal_take_count(editor);
        act(editor, NORMAL_A_ENTER_SEARCH, c == '/', 0);
        return;
    }
    // `dn`/`dN`: the last confirmed search as the motion.
    if ((c == 'n' || c == 'N') && query(editor, NORMAL_Q_HAS_LAST_SEARCH, 0)) {
        editor->pending_op_ = 0;
        editor->pending_op_count_ = 0;
        editor_normal_take_count(editor);
        editor_normal_host_operator_search(editor, c, op, start);
        return;
    }
    if (c == 'g') {
        editor->pending_g_ = true;
        return;
    }

    editor->pending_op_ = 0;
    const int motion_count = editor_normal_take_count(editor);
    const int op_count = editor->pending_op_count_;
    editor->pending_op_count_ = 0;
    // G is an absolute line target, not a repeat count: whichever count
    // was given (preferring the one closer to the motion) is the line.
    const int count_for_resolve = (c == 'G') ? (motion_count > 0 ? motion_count : op_count)
                                             : normal_max(1, op_count) * normal_max(1, motion_count);
    CursorPos target = {0, 0};
    bool linewise = false, inclusive = false;
    if (!resolve_motion(editor, c, start, count_for_resolve, &target, &linewise, &inclusive)) return;
    if (inclusive) target.col++;
    apply_operator(editor, op, start, target, linewise);
}

static void navigate_pane(EditorState *editor, const char *dir) { editor_pane_navigate(editor, dir); }

bool editor_normal_dispatch(EditorState *editor, int cp) {
    if (cp <= 0 || cp > 127) return false;
    const char c = (char)cp;
    const int buffer_id = cur_pane(editor)->buffer_id;

    // A terminal pane viewed from Normal mode: 'i'/'a' go straight back to
    // keystroke forwarding, ahead of every pending state.
    if ((c == 'i' || c == 'a') && query(editor, NORMAL_Q_TERMINAL_BUFFER, buffer_id)) {
        editor->mode_ = EDITOR_MODE_TERMINAL;
        return true;
    }
    // An image buffer has nothing for insert-entry to do.
    if ((c == 'i' || c == 'a') && query(editor, NORMAL_Q_IMAGE_BUFFER, buffer_id)) return true;

    if (editor->pending_org_export_) {
        editor->pending_org_export_ = false;
        act(editor, NORMAL_A_ORG_EXPORT, c, 0);
        return true;
    }

    if (editor->pending_ctrl_w_) {
        editor->pending_ctrl_w_ = false;
        switch (c) {
            case 'w': act(editor, NORMAL_A_CYCLE_PANE, 1, 0); break;
            case 'W': act(editor, NORMAL_A_CYCLE_PANE, -1, 0); break;
            case 'c': act(editor, NORMAL_A_CLOSE_PANE, 0, 0); break;
            case 's': act(editor, NORMAL_A_SPLIT_PANE, 0, 0); break;
            case 'v': act(editor, NORMAL_A_SPLIT_PANE, 1, 0); break;
            case 'h': navigate_pane(editor, "left"); break;
            case 'j': navigate_pane(editor, "down"); break;
            case 'k': navigate_pane(editor, "up"); break;
            case 'l': navigate_pane(editor, "right"); break;
            default: break;
        }
        return true;
    }

    // Register prefix "{name}: only before a whole command, never between
    // an i/a scope and its object (ci" must reach the text object).
    if (editor->pending_find_ == 0 && !editor->pending_g_ && !editor->pending_ctrl_w_ &&
        editor->pending_textobj_scope_ == 0 && !editor->pending_replace_) {
        if (editor->awaiting_register_name_) {
            editor->awaiting_register_name_ = false;
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '%' || c == '+' || c == '*') {
                editor->pending_register_ = c;
                editor->pending_register_append_ = false;
            } else if (c >= 'A' && c <= 'Z') {
                editor->pending_register_ = (char)(c - 'A' + 'a');
                editor->pending_register_append_ = true;
            }
            // Anything else is not a supported register name: ignored.
            return true;
        }
        if (c == '"') {
            editor->awaiting_register_name_ = true;
            return true;
        }
    }

    // Digits accumulate into a pending count (before an operator or
    // between it and its motion), except where the next key is literal.
    if (editor->pending_find_ == 0 && !editor->pending_g_ && !editor->pending_replace_) {
        if (c >= '1' && c <= '9') {
            editor->pending_count_ = editor->pending_count_ * 10 + (c - '0');
            return true;
        }
        if (c == '0' && editor->pending_count_ != 0) {
            editor->pending_count_ = editor->pending_count_ * 10;
            return true;
        }
    }

    // f/F/t/T: this key is the literal target character.
    if (editor->pending_find_) {
        const char cmd = editor->pending_find_;
        editor->pending_find_ = 0;
        editor->last_find_cmd_ = cmd;
        editor->last_find_char_ = c;
        const int count = normal_max(1, editor_normal_take_count(editor));
        const CursorPos from = editor->pending_op_ ? editor->pending_op_start_ : cur_pane(editor)->cursor;
        CursorPos target = {0, 0};
        if (!resolve_find(editor, cmd, from, c, count, &target)) {
            editor->pending_op_ = 0;  // a failed find cancels any pending operator too
            return true;
        }
        const bool inclusive = (cmd == 'f' || cmd == 't');
        if (editor->pending_op_) {
            const char op = editor->pending_op_;
            editor->pending_op_ = 0;
            CursorPos end = target;
            if (inclusive) end.col++;
            apply_operator(editor, op, from, end, false);
        } else {
            cur_pane(editor)->cursor = target;
            editor_normal_clamp_cursor(editor);
        }
        return true;
    }

    // `/': this key is the mark letter.
    if (editor->pending_mark_jump_) {
        const char cmd = editor->pending_mark_jump_;
        editor->pending_mark_jump_ = 0;
        const CursorPos from = editor->pending_op_ ? editor->pending_op_start_ : cur_pane(editor)->cursor;
        CursorPos target = {0, 0};
        bool linewise = false;
        if (!editor_motion_mark(cur_buffer(editor), cmd, c, &target, &linewise)) {
            editor->pending_op_ = 0;  // no such mark: cancel any pending operator too
            return true;
        }
        if (editor->pending_op_) {
            const char op = editor->pending_op_;
            editor->pending_op_ = 0;
            apply_operator(editor, op, from, target, linewise);
        } else {
            record_jump_from(editor, from);
            cur_pane(editor)->cursor = target;
            editor_normal_clamp_cursor(editor);
        }
        return true;
    }

    // m{a-z}: sets a mark.
    if (editor->pending_mark_set_) {
        editor->pending_mark_set_ = false;
        editor_buffer_mark_set(cur_buffer(editor), c, &cur_pane(editor)->cursor);
        return true;
    }

    // r{char}: the replacement character (count captured at 'r').
    if (editor->pending_replace_) {
        editor->pending_replace_ = false;
        const int count = editor->pending_replace_count_;
        editor->pending_replace_count_ = 0;
        if (c >= 32 && c < 127) act(editor, NORMAL_A_REPLACE_CHARS, c, count);
        return true;
    }

    if (editor->pending_z_) {
        dispatch_z(editor, c);
        return true;
    }

    // ZZ: the float pane "confirm" chord.
    if (editor->pending_capital_z_) {
        editor->pending_capital_z_ = false;
        if (c == 'Z' && editor->float_node_) act(editor, NORMAL_A_CLOSE_FLOAT, 1, 0);
        return true;
    }

    // q{a-z}/q{A-Z}: the register to record into (uppercase appends).
    if (editor->pending_macro_record_) {
        editor->pending_macro_record_ = false;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) editor_macro_start(editor, c);
        return true;
    }

    // @{a-z} / @@: the register to replay; the count is read here.
    if (editor->awaiting_macro_play_) {
        editor->awaiting_macro_play_ = false;
        const char reg = (c == '@') ? editor->last_played_macro_ : ((c >= 'a' && c <= 'z') ? c : 0);
        const int count = normal_max(1, editor_normal_take_count(editor));
        if (reg != 0) editor_macro_play(editor, reg, count);
        return true;
    }

    // gu/gU/gq: freestanding operators (only when none is pending).
    if (editor->pending_g_ && !editor->pending_op_ && (c == 'u' || c == 'U' || c == 'q')) {
        editor->pending_g_ = false;
        set_pending_op(editor, c);
        return true;
    }
    if (editor->pending_g_ && !editor->pending_op_ && c == 'J') {
        editor->pending_g_ = false;
        act(editor, NORMAL_A_JOIN, normal_max(1, editor_normal_take_count(editor)), 0);
        return true;
    }
    if (editor->pending_g_ && !editor->pending_op_ && c == 'v') {
        editor->pending_g_ = false;
        editor_normal_take_count(editor);  // gv doesn't take a count here
        if (editor->has_last_visual_) {
            editor->mode_ = editor->last_visual_linewise_ ? EDITOR_MODE_VISUAL_LINE : EDITOR_MODE_VISUAL;
            cur_pane(editor)->visual_anchor = editor->last_visual_anchor_;
            cur_pane(editor)->cursor = editor->last_visual_cursor_;
            editor_normal_clamp_cursor(editor);
        }
        return true;
    }
    // g-prefixed actions registered from Lua (mep.map_g): freestanding,
    // never an operator's motion -- a pending operator is cancelled.
    if (editor->pending_g_ && editor_normal_host_lua(editor)) {
        int ref = 0;
        if (editor_keymap_lookup(editor, EDITOR_MAP_G, sv_make(&c, 1), &ref)) {
            editor->pending_g_ = false;
            editor->pending_op_ = 0;
            editor_normal_take_count(editor);
            call_lua_ref(editor, ref);
            return true;
        }
    }
    if (editor->pending_g_) {
        editor->pending_g_ = false;
        const CursorPos from = editor->pending_op_ ? editor->pending_op_start_ : cur_pane(editor)->cursor;
        const int count = editor_normal_take_count(editor);
        CursorPos target = {0, 0};
        bool linewise = false, inclusive = false;
        if (c == 'g') {
            target = first_nonblank(editor, count > 0 ? normal_min(buffer_line_count(cur_buffer(editor)) - 1, count - 1) : 0);
            linewise = true;
        } else if (c == 'e' || c == 'E') {
            MotionPosition p = {from.row, from.col};
            for (int i = 0; i < normal_max(1, count); i++) p = editor_motion_word_end_backward(cur_buffer(editor), p, c == 'E');
            target = (CursorPos){p.row, p.col};
            inclusive = true;
        } else {
            editor->pending_op_ = 0;  // unknown g-motion: cancel quietly
            return true;
        }
        if (editor->pending_op_) {
            const char op = editor->pending_op_;
            editor->pending_op_ = 0;
            if (inclusive) target.col++;
            apply_operator(editor, op, from, target, linewise);
        } else {
            if (c == 'g') record_jump_from(editor, from);  // gg is a "big jump", ge/gE aren't
            cur_pane(editor)->cursor = target;
            editor_normal_clamp_cursor(editor);
        }
        return true;
    }
    // [-prefixed / ]-prefixed Lua actions: freestanding; an unknown second
    // key cancels quietly.
    if ((editor->pending_bracket_prev_ || editor->pending_bracket_next_) && editor_normal_host_lua(editor)) {
        const EditorKeyMapTable table = editor->pending_bracket_prev_ ? EDITOR_MAP_BRACKET_PREV : EDITOR_MAP_BRACKET_NEXT;
        editor->pending_bracket_prev_ = false;
        editor->pending_bracket_next_ = false;
        int ref = 0;
        const bool found = editor_keymap_lookup(editor, table, sv_make(&c, 1), &ref);
        editor_normal_take_count(editor);
        if (found) call_lua_ref(editor, ref);
        return true;
    }
    editor->pending_bracket_prev_ = false;
    editor->pending_bracket_next_ = false;

    if (editor->pending_op_ != 0) {
        dispatch_operator(editor, c);
        return true;
    }

    switch (c) {
        case 'f':
        case 'F':
        case 't':
        case 'T': editor->pending_find_ = c; return true;
        case '`':
        case '\'': editor->pending_mark_jump_ = c; return true;
        case 'm': editor->pending_mark_set_ = true; return true;
        case 'r':
            editor->pending_replace_count_ = normal_max(1, editor_normal_take_count(editor));
            editor->pending_replace_ = true;
            return true;
        case 'g': editor->pending_g_ = true; return true;
        case '[': editor->pending_bracket_prev_ = true; return true;
        case ']': editor->pending_bracket_next_ = true; return true;
        case 'z':
            editor->pending_z_ = true;
            editor->pending_z_since_ = gfx_get_time();
            return true;
        case 'Z': editor->pending_capital_z_ = true; return true;
        case 'q':
            if (editor->recording_macro_) editor_macro_stop(editor);
            else editor->pending_macro_record_ = true;
            return true;
        case '@': editor->awaiting_macro_play_ = true; return true;
        case ';':
        case ',':
            if (editor->last_find_cmd_ != 0) {
                char cmd = editor->last_find_cmd_;
                if (c == ',') {
                    switch (cmd) {
                        case 'f': cmd = 'F'; break;
                        case 'F': cmd = 'f'; break;
                        case 't': cmd = 'T'; break;
                        case 'T': cmd = 't'; break;
                        default: break;
                    }
                }
                const int count = normal_max(1, editor_normal_take_count(editor));
                CursorPos target = {0, 0};
                if (resolve_find(editor, cmd, cur_pane(editor)->cursor, editor->last_find_char_, count, &target)) {
                    cur_pane(editor)->cursor = target;
                    editor_normal_clamp_cursor(editor);
                }
            }
            return true;
        default: break;
    }

    // j/k on a tall org figure or a rendered mepml \toc / tab strip: a
    // line at a time (bare motion only, never a counted jump).
    if ((c == 'j' || c == 'k') && editor->pending_count_ == 0) {
        const int step = act(editor, NORMAL_A_VIRTUAL_LINE_STEP, c == 'j', 0);
        if (step == 1) return true;
        if (step < 0 && act(editor, NORMAL_A_FIGURE_STEP, c == 'j', 0)) return true;
        if (step < 0 && act(editor, NORMAL_A_MEPML_TAB_STEP, c == 'j', 0)) return true;
    }
    // Single-key motions; the count is peeked, not consumed, so an
    // unrecognized key ("3x") still sees it.
    {
        const CursorPos cursor = cur_pane(editor)->cursor;
        CursorPos target = {0, 0};
        bool linewise = false, inclusive = false;
        if (resolve_motion(editor, c, cursor, editor->pending_count_, &target, &linewise, &inclusive)) {
            editor->pending_count_ = 0;
            if (c == 'G') record_jump_from(editor, cursor);  // "big jump"; h/j/k/l/w/etc. aren't
            cur_pane(editor)->cursor = target;
            editor_normal_clamp_cursor(editor);
            return true;
        }
    }

    // Shift+I: a buffer-scoped hook can claim it (the file tree).
    if (c == 'I' && editor_normal_host_lua(editor)) {
        const int ref = editor_buffer_hook_get(editor, EDITOR_HOOK_IMAGE_TOGGLE, cur_pane(editor)->buffer_id);
        if (ref) {
            call_lua_ref(editor, ref);
            return true;
        }
    }

    switch (c) {
        case 'i':
            act(editor, NORMAL_A_PUSH_UNDO, 0, 0);
            act(editor, NORMAL_A_ENTER_INSERT, 0, 0);
            break;
        case 'a':
            act(editor, NORMAL_A_PUSH_UNDO, 0, 0);
            if (editor_normal_line_len(editor, cur_pane(editor)->cursor.row) > 0) cur_pane(editor)->cursor.col++;
            act(editor, NORMAL_A_ENTER_INSERT, 0, 0);
            break;
        case 'I':
            act(editor, NORMAL_A_PUSH_UNDO, 0, 0);
            cur_pane(editor)->cursor = first_nonblank(editor, cur_pane(editor)->cursor.row);
            act(editor, NORMAL_A_ENTER_INSERT, 0, 0);
            break;
        case 'A':
            act(editor, NORMAL_A_PUSH_UNDO, 0, 0);
            cur_pane(editor)->cursor.col = editor_normal_line_len(editor, cur_pane(editor)->cursor.row);
            act(editor, NORMAL_A_ENTER_INSERT, 0, 0);
            break;
        case 'o':
        case 'O': act(editor, NORMAL_A_OPEN_LINE, c == 'o', 0); break;
        case 'R':
            act(editor, NORMAL_A_PUSH_UNDO, 0, 0);
            editor->replace_mode_ = true;
            str_clear(&editor->replace_overwritten_);
            act(editor, NORMAL_A_ENTER_INSERT, 0, 0);
            break;
        case 'x': {
            const int n = normal_max(1, editor_normal_take_count(editor));
            const CursorPos cursor = cur_pane(editor)->cursor;
            const int len = editor_normal_line_len(editor, cursor.row);
            if (len > 0) apply_operator(editor, 'd', cursor, (CursorPos){cursor.row, normal_min(len, cursor.col + n)}, false);
            break;
        }
        case 'd':
        case 'y':
        case 'c':
        case '>':
        case '<': set_pending_op(editor, c); break;
        // D/C: d$/c$ (any count is discarded).
        case 'D':
        case 'C': {
            editor_normal_take_count(editor);
            const CursorPos cursor = cur_pane(editor)->cursor;
            CursorPos target = {0, 0};
            bool linewise = false, inclusive = false;
            resolve_motion(editor, '$', cursor, 0, &target, &linewise, &inclusive);
            if (inclusive) target.col++;
            apply_operator(editor, c == 'D' ? 'd' : 'c', cursor, target, false);
            break;
        }
        // Y: a synonym for yy (Vim's quirk), not y$.
        case 'Y': {
            const int n = normal_max(1, editor_normal_take_count(editor));
            const CursorPos cursor = cur_pane(editor)->cursor;
            const int last_row = normal_min(buffer_line_count(cur_buffer(editor)) - 1, cursor.row + n - 1);
            apply_operator(editor, 'y', (CursorPos){cursor.row, 0}, (CursorPos){last_row, 0}, true);
            break;
        }
        case 'p':
        case 'P': {
            // On a presented mepml slide, P is "back to presenting".
            if (c == 'P' && query(editor, NORMAL_Q_MEPML_PRESENT_VIEW, 0)) {
                act(editor, NORMAL_A_MEPML_PRESENT_CARET_OFF, 0, 0);
                break;
            }
            char reg_name = 0;
            bool append = false;
            editor_normal_take_register(editor, &reg_name, &append);
            const int count = normal_max(1, editor_normal_take_count(editor));
            act(editor, NORMAL_A_PASTE, count, (unsigned char)reg_name | (c == 'P' ? 1 << 8 : 0));
            break;
        }
        case 'u': act(editor, NORMAL_A_UNDO, 0, 0); break;
        case '.': editor_normal_repeat_change(editor, editor_normal_take_count(editor)); break;
        case '~': {
            const int n = normal_max(1, editor_normal_take_count(editor));
            const CursorPos cursor = cur_pane(editor)->cursor;
            const int len = editor_normal_line_len(editor, cursor.row);
            if (len > 0) {
                const int end_col = normal_min(len, cursor.col + n);
                apply_operator(editor, '~', cursor, (CursorPos){cursor.row, end_col}, false);
                cur_pane(editor)->cursor.col = end_col;
            }
            break;
        }
        case 'J': act(editor, NORMAL_A_JOIN, normal_max(1, editor_normal_take_count(editor)), 1); break;
        case 'v': act(editor, NORMAL_A_ENTER_VISUAL, 0, 0); break;
        case 'V': act(editor, NORMAL_A_ENTER_VISUAL, 1, 0); break;
        case ':': act(editor, NORMAL_A_ENTER_COMMAND, 0, 0); break;
        case '/':
        case '?':
            editor_normal_take_count(editor);
            act(editor, NORMAL_A_ENTER_SEARCH, c == '/', 0);
            break;
        case 'n':
        case 'N': act(editor, NORMAL_A_SEARCH_REPEAT, c, 0); break;
        case '*':
        case '#': act(editor, NORMAL_A_SEARCH_WORD, c == '*', 0); break;
        default: return false;
    }
    editor_normal_clamp_cursor(editor);
    return true;
}

// Normal-mode entry point shared by real input and replay (`.`, macros).
void editor_normal_process_key(EditorState *editor, int key) {
    const bool was_mid = editor_normal_mid_command(editor);

    const bool suppress_macro = editor->replaying_change_ || editor->replaying_macro_;
    const bool stops_macro = editor->recording_macro_ && !suppress_macro && !was_mid && key == 'q';
    if (editor->recording_macro_ && !suppress_macro && !stops_macro) record_macro_key(editor, key);

    if (!editor->replaying_change_) {
        if (!was_mid) {
            array_clear(&editor->change_scratch_);
            editor->change_had_edit_ = false;
            // A bare '.'/'u' is never itself repeatable.
            editor->change_recording_active_ = !(key == '.' || key == 'u');
        }
        if (editor->change_recording_active_) array_push(&editor->change_scratch_, key);
    }

    const int epoch_before = editor->change_epoch_;
    // Ctrl-V reaches Visual Block here (not through dispatch) so it records
    // like 'v'/'V'.
    if (key == EDITOR_REPLAY_CTRL_V) act(editor, NORMAL_A_ENTER_VISUAL_BLOCK, 0, 0);
    else editor_normal_dispatch(editor, key);

    if (!editor->replaying_change_ && editor->change_recording_active_) {
        if (editor->change_epoch_ != epoch_before) editor->change_had_edit_ = true;
        // A Visual entry doesn't finalize the change: its session commits
        // when its operator does (ProcessVisualKey).
        if (editor->mode_ != EDITOR_MODE_INSERT && !is_visual_mode(editor->mode_) && !editor_normal_mid_command(editor)) {
            if (editor->change_had_edit_) keys_assign(&editor->last_change_keys_, &editor->change_scratch_);
            array_clear(&editor->change_scratch_);
            editor->change_recording_active_ = false;
        }
    }

    // Insert-mode Ctrl-O's one-shot command, once finished: back to Insert.
    if (editor->insert_one_shot_normal_ && editor->mode_ == EDITOR_MODE_NORMAL && !editor_normal_mid_command(editor)) {
        editor->insert_one_shot_normal_ = false;
        act(editor, NORMAL_A_ENTER_INSERT, 0, 0);
        editor->replace_mode_ = editor->insert_one_shot_was_replace_;
        editor->insert_one_shot_was_replace_ = false;
    }
}

void editor_normal_repeat_change(EditorState *editor, int override_count) {
    if (editor->last_change_keys_.len == 0 || editor->replaying_change_) return;
    EditorKeyList keys = ARRAY_INIT;
    if (override_count > 0) {
        size_t digit_run = 0;
        const EditorKeyList *last = &editor->last_change_keys_;
        while (digit_run < last->len && last->items[digit_run] >= '0' && last->items[digit_run] <= '9' &&
               !(digit_run == 0 && last->items[digit_run] == '0')) {
            digit_run++;
        }
        char digits[24];
        snprintf(digits, sizeof digits, "%d", override_count);
        for (const char *d = digits; *d; d++) array_push(&keys, (int)*d);
        for (size_t i = digit_run; i < last->len; i++) array_push(&keys, last->items[i]);
    } else {
        keys_assign(&keys, &editor->last_change_keys_);
    }
    editor->replaying_change_ = true;
    for (size_t i = 0; i < keys.len; i++) {
        const int key = keys.items[i];
        if (editor->mode_ == EDITOR_MODE_INSERT) {
            act(editor, NORMAL_A_INSERT_KEY, key, 0);
        } else if (editor->mode_ == EDITOR_MODE_NORMAL) {
            editor_normal_process_key(editor, key);
        } else if (is_visual_mode(editor->mode_)) {
            // A recorded Visual change replays from its v/V/Ctrl-V entry,
            // re-resolving at the new cursor.
            if (key == EDITOR_REPLAY_ESCAPE) act(editor, NORMAL_A_ENTER_NORMAL, 0, 0);
            else if (key > 0) act(editor, NORMAL_A_VISUAL_KEY, key, 0);
        } else {
            break;  // a recorded change never leaves Normal/Insert/Visual mid-way
        }
    }
    if (editor->mode_ == EDITOR_MODE_INSERT) act(editor, NORMAL_A_ENTER_NORMAL, 0, 0);
    editor->replaying_change_ = false;
    array_free(&keys);
}

// --- Macros -----------------------------------------------------------------

static EditorKeyList *macro_slot(EditorState *editor, char reg) {
    if (reg < 'a' || reg > 'z') return NULL;
    return &editor->macros_[reg - 'a'];
}

void editor_macro_start(EditorState *editor, char reg) {
    const bool append = (reg >= 'A' && reg <= 'Z');
    const char name = append ? (char)(reg - 'A' + 'a') : reg;
    editor->recording_macro_ = true;
    editor->recording_macro_reg_ = name;
    EditorKeyList *slot = macro_slot(editor, name);
    if (append && slot) keys_assign(&editor->macro_recording_buffer_, slot);
    else array_clear(&editor->macro_recording_buffer_);
}

void editor_macro_stop(EditorState *editor) {
    editor->recording_macro_ = false;
    EditorKeyList *slot = macro_slot(editor, editor->recording_macro_reg_);
    if (slot) keys_assign(slot, &editor->macro_recording_buffer_);
    array_clear(&editor->macro_recording_buffer_);
    editor->recording_macro_reg_ = 0;
}

// A macro may call itself (a common idiom, usually ended by a failing
// motion); this only stops a runaway recursion from blowing the stack.
#define MAX_MACRO_REPLAY_DEPTH 1000

void editor_macro_play(EditorState *editor, char reg, int count) {
    const EditorKeyList *slot = macro_slot(editor, reg);
    if (!slot || slot->len == 0) return;
    if (editor->macro_replay_depth_ >= MAX_MACRO_REPLAY_DEPTH) return;
    editor->last_played_macro_ = reg;
    EditorKeyList keys = ARRAY_INIT;  // a copy: a macro recorded mid-replay may replace it
    keys_assign(&keys, slot);
    const bool was_replaying = editor->replaying_macro_;
    editor->replaying_macro_ = true;
    editor->macro_replay_depth_++;
    for (int rep = 0; rep < count; rep++) {
        for (size_t i = 0; i < keys.len; i++) {
            const int k = keys.items[i];
            if (editor->mode_ == EDITOR_MODE_INSERT) {
                act(editor, NORMAL_A_INSERT_KEY, k, 0);
                continue;
            }
            if (is_visual_mode(editor->mode_)) {
                // A macro can hold a real "left Visual without committing".
                if (k == EDITOR_REPLAY_ESCAPE) act(editor, NORMAL_A_ENTER_NORMAL, 0, 0);
                else if (k > 0) act(editor, NORMAL_A_VISUAL_KEY, k, 0);
                continue;
            }
            if (editor->mode_ != EDITOR_MODE_NORMAL) break;  // Command/Search mid-macro: not supported
            switch (k) {
                case EDITOR_REPLAY_ESCAPE: editor_normal_cancel_pending(editor); break;
                case EDITOR_REPLAY_CTRL_R: act(editor, NORMAL_A_REDO, 0, 0); break;
                case EDITOR_REPLAY_CTRL_W: editor->pending_ctrl_w_ = true; break;
                default: editor_normal_process_key(editor, k); break;
            }
        }
    }
    editor->macro_replay_depth_--;
    editor->replaying_macro_ = was_replaying;
    array_free(&keys);
}

// --- The per-frame Normal input loop ----------------------------------------

void editor_normal_caret_repeat(const EditorState *editor, double *delay_sec, double *interval_sec) {
    // Only where the platform can't be asked (wasm) and nothing was :set.
    const double fallback_delay_sec = 0.2;
    const double fallback_rate_per_sec = 30.0;
    // A floor against a nonsense `:set caretrate=1e9`, not a policy.
    const double min_interval_sec = 0.002;
    double os_delay = 0.0;
    double os_interval = 0.0;
    const bool have_os_rate = gfx_get_key_repeat_rate(&os_delay, &os_interval);
    const double delay =
        editor->caret_delay_sec_ > 0.0 ? editor->caret_delay_sec_ : (have_os_rate ? os_delay : fallback_delay_sec);
    const double interval = editor->caret_rate_ > 0.0 ? 1.0 / editor->caret_rate_
                                                      : (have_os_rate ? os_interval : 1.0 / fallback_rate_per_sec);
    *delay_sec = normal_maxd(delay, 0.0);
    *interval_sec = normal_maxd(interval, min_interval_sec);
}

typedef struct MotionKeyDef {
    GfxKey key;
    char motion;
    bool char_driven;  // the initial press arrives as a char event (letters), not a key (arrows)
} MotionKeyDef;

static const MotionKeyDef kMotionKeys[EDITOR_MOTION_REPEAT_KEYS] = {
    {GFX_KEY_H, 'h', true},     {GFX_KEY_J, 'j', true},     {GFX_KEY_K, 'k', true},  {GFX_KEY_L, 'l', true},
    {GFX_KEY_LEFT, 'h', false}, {GFX_KEY_DOWN, 'j', false}, {GFX_KEY_UP, 'k', false}, {GFX_KEY_RIGHT, 'l', false},
};

// A held key only counts as held after this long (a tap never gets near).
#define MOTION_TAP_GUARD_SEC 0.08
// After a confirmed hold ends, its queued repeats are discarded this long:
// WebKitGTK delivers a delayed trickle on wasm; native only needs to outlive
// a few frames' stale repeats.
#if defined(__EMSCRIPTEN__)
#define MOTION_DISCARD_COOLDOWN_SEC 0.7
#else
#define MOTION_DISCARD_COOLDOWN_SEC 0.05
#endif

// One motion step, routed to the dashboard's selection when that's on screen.
static void fire_motion(EditorState *editor, char motion, bool no_pending_state) {
    if (query(editor, NORMAL_Q_DASHBOARD, 0) && no_pending_state && (motion == 'j' || motion == 'k')) {
        act(editor, NORMAL_A_DASHBOARD_MOVE, motion == 'j' ? 1 : -1, 0);
    } else {
        editor_normal_char(editor, (int)motion, no_pending_state);
    }
}

static bool chord_live(const EditorState *editor) {
    return editor->pending_ctrl_c_ && (editor->now_ - editor->pending_ctrl_c_time_) < EDITOR_CTRL_C_CHORD_TIMEOUT_SEC;
}

// Ctrl-key handling; true when the frame's input is done.
static bool normal_ctrl_keys(EditorState *editor, bool ctrl, bool record_raw, bool read_only) {
    if (gfx_is_key_pressed(GFX_KEY_R) && ctrl) {
        if (read_only) return true;
        if (record_raw) record_macro_key(editor, EDITOR_REPLAY_CTRL_R);
        act(editor, NORMAL_A_REDO, 0, 0);
        return true;
    }
    if (gfx_is_key_pressed(GFX_KEY_W) && ctrl) {
        if (record_raw) record_macro_key(editor, EDITOR_REPLAY_CTRL_W);
        editor->pending_ctrl_w_ = true;
        return true;
    }
    // The later Ctrl combos read the key queue: IsKeyPressed was flaky
    // under slow (software-rendered) frames.
    bool ctrl_v = false, ctrl_d = false, ctrl_u = false, ctrl_f = false, ctrl_b = false, ctrl_a = false, ctrl_x = false,
         ctrl_o = false, ctrl_i = false, ctrl_c = false, ctrl_e = false, ctrl_k = false, ctrl_j = false;
    int ctrl_np = 0;  // Ctrl-N (+1) / Ctrl-P (-1): only a presented mepml slide binds them
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (!ctrl) continue;
        if (key == GFX_KEY_N) ctrl_np = 1;
        else if (key == GFX_KEY_P) ctrl_np = -1;
        if (key == GFX_KEY_V) ctrl_v = true;
        else if (key == GFX_KEY_D) ctrl_d = true;
        else if (key == GFX_KEY_U) ctrl_u = true;
        else if (key == GFX_KEY_F) ctrl_f = true;
        else if (key == GFX_KEY_B) ctrl_b = true;
        else if (key == GFX_KEY_A) ctrl_a = true;
        else if (key == GFX_KEY_X) ctrl_x = true;
        else if (key == GFX_KEY_O) ctrl_o = true;
        else if (key == GFX_KEY_I) ctrl_i = true;
        else if (key == GFX_KEY_C) ctrl_c = true;
        else if (key == GFX_KEY_E) ctrl_e = true;
        else if (key == GFX_KEY_K) ctrl_k = true;
        else if (key == GFX_KEY_J) ctrl_j = true;
    }
    // A presented mepml slide in caret mode: Ctrl-N / Ctrl-P change slide.
    if (ctrl_np != 0 && query(editor, NORMAL_Q_MEPML_PRESENT_VIEW, 0)) {
        act(editor, NORMAL_A_MEPML_PRESENT_GOTO, query(editor, NORMAL_Q_MEPML_PRESENT_PAGE, 0) + ctrl_np, 0);
        return true;
    }
    // Held-repeat for the four page-scroll combos only (the queue never
    // repeats a held key).
    if (ctrl) {
        if (gfx_is_key_pressed_repeat(GFX_KEY_D)) ctrl_d = true;
        if (gfx_is_key_pressed_repeat(GFX_KEY_U)) ctrl_u = true;
        if (gfx_is_key_pressed_repeat(GFX_KEY_F)) ctrl_f = true;
        if (gfx_is_key_pressed_repeat(GFX_KEY_B)) ctrl_b = true;
    }
    if (read_only) ctrl_a = ctrl_x = ctrl_v = false;
    if (ctrl_v) {
        // An SVG's source: back to the picture. An .html buffer: back to
        // the rendered page. Elsewhere Visual Block, through
        // ProcessNormalKey so it records like 'v'/'V'.
        if (query(editor, NORMAL_Q_SVG_BUFFER, 0)) {
            act(editor, NORMAL_A_SVG_TOGGLE, 0, 0);
        } else if (query(editor, NORMAL_Q_HTML_BUFFER, 0)) {
            act(editor, NORMAL_A_HTML_VIEW, 0, 0);
        } else {
            editor_normal_process_key(editor, EDITOR_REPLAY_CTRL_V);
        }
        return true;
    }
    if (ctrl_d || ctrl_u) {
        act(editor, NORMAL_A_SCROLL_HALF_PAGE, ctrl_d, 0);
        return true;
    }
    if (ctrl_f || ctrl_b) {
        act(editor, NORMAL_A_SCROLL_FULL_PAGE, ctrl_f, 0);
        return true;
    }
    if (ctrl_a || ctrl_x) {
        const int n = normal_max(1, editor_normal_take_count(editor));
        act(editor, NORMAL_A_INCREMENT, ctrl_a ? n : -n, 0);
        return true;
    }
    // Ctrl-O/Ctrl-I: jumplist back/forward (not Insert mode's Ctrl-O).
    if (ctrl_o || ctrl_i) {
        act(editor, ctrl_o ? NORMAL_A_JUMP_BACK : NORMAL_A_JUMP_FORWARD, 0, 0);
        return true;
    }
    if (ctrl_c) {
        if (chord_live(editor)) {
            editor->pending_ctrl_c_ = false;
            // Ctrl-C Ctrl-C runs the thing under the cursor: the .Rmd chunk,
            // the notebook cell, or the org-babel block.
            const int buffer_id = cur_pane(editor)->buffer_id;
            const int rmd_chunk = query(editor, NORMAL_Q_RMD_NOTEBOOK, buffer_id) ? query(editor, NORMAL_Q_RMD_CHUNK, 0) : -1;
            if (rmd_chunk >= 0) {
                act(editor, NORMAL_A_NOTEBOOK_RUN_CELL, rmd_chunk, 0);
            } else if (query(editor, NORMAL_Q_NOTEBOOK_BUFFER, buffer_id) && !query(editor, NORMAL_Q_RMD_NOTEBOOK, buffer_id)) {
                act(editor, NORMAL_A_NOTEBOOK_RUN_AT_CURSOR, 0, 0);
            } else {
                act(editor, NORMAL_A_ORG_BABEL, 0, 0);
            }
        } else {
            editor->pending_ctrl_c_ = true;
            editor->pending_ctrl_c_time_ = editor->now_;
        }
        return true;
    }
    // Ctrl-C Ctrl-E: org export-format dispatch; a bare Ctrl-E is unbound.
    if (ctrl_e) {
        if (chord_live(editor)) {
            editor->pending_ctrl_c_ = false;
            editor->pending_org_export_ = true;
        }
        return true;
    }
    // Ctrl-C Ctrl-K: stop the mepml block running under the cursor.
    if (ctrl_k && chord_live(editor)) {
        editor->pending_ctrl_c_ = false;
        const int run = query(editor, NORMAL_Q_MEPML_TERMINAL_RUN, cur_pane(editor)->cursor.row);
        if (run >= 0) act(editor, NORMAL_A_MEPML_TERMINAL_STOP, run, 0);
        else str_set(&editor->status_message_, SV_LIT("No running block here"));
        return true;
    }
    // Ctrl-J/Ctrl-K: move the line down/up ([count] rows); held, it repeats.
    if (ctrl && !ctrl_j && !ctrl_k) {
        ctrl_j = gfx_is_key_pressed_repeat(GFX_KEY_J);
        ctrl_k = gfx_is_key_pressed_repeat(GFX_KEY_K);
    }
    if (ctrl_j || ctrl_k) {
        act(editor, NORMAL_A_MOVE_LINES, (ctrl_j ? 1 : -1) * normal_max(1, editor_normal_take_count(editor)), 0);
        return true;
    }
    return false;
}

static void normal_escape(EditorState *editor, bool record_raw) {
    // A streaming model reply is stopped by the first "nothing pending" Escape.
    if (!editor_normal_mid_command(editor) && !editor->insert_one_shot_normal_) {
        const bool streaming = editor_collab_local_has(editor, SV_LIT("ai-stream"));
        int cancel = 0;
        const bool has_cancel = editor_normal_host_lua_command(editor, "MepAiCancel", &cancel);
        struct LuaEnvState *lua = editor_normal_host_lua(editor);
        if (streaming && has_cancel && lua) {
            lua_env_call_ref(lua, cancel);
            return;
        }
    }
    // Offered to the buffer's key hook as "\x1b" first.
    if (!editor->insert_one_shot_normal_ && editor_normal_buffer_key_hook(editor, 27)) return;
    // In a floating pane the "nothing pending" Escape dismisses it (unless
    // it asked to keep Escape harmless).
    if (editor->float_node_ && editor->float_escape_dismiss_ && !editor_normal_mid_command(editor) &&
        !editor->insert_one_shot_normal_) {
        act(editor, NORMAL_A_CLOSE_FLOAT, 0, 0);
        return;
    }
    // Only an Escape that cancels something is worth a macro entry.
    if (record_raw && editor_normal_mid_command(editor)) record_macro_key(editor, EDITOR_REPLAY_ESCAPE);
    editor_normal_cancel_pending(editor);
    // A no-op Escape still finishes Insert-mode Ctrl-O's one-shot command.
    if (editor->insert_one_shot_normal_) {
        editor->insert_one_shot_normal_ = false;
        act(editor, NORMAL_A_ENTER_INSERT, 0, 0);
        editor->replace_mode_ = editor->insert_one_shot_was_replace_;
        editor->insert_one_shot_was_replace_ = false;
    }
}

// Bare Enter: the dashboard, a \toc entry, a mepml terminal, the mail
// pane, a buffer's Enter hook, then notebook cells. True when consumed.
static bool normal_enter(EditorState *editor) {
    if (!enter_pressed()) return false;
    if (query(editor, NORMAL_Q_DASHBOARD, 0)) {
        act(editor, NORMAL_A_DASHBOARD_ACTIVATE, 0, 0);
        return true;
    }
    if (act(editor, NORMAL_A_VIRTUAL_LINE_ACTIVATE, 0, 0)) return true;
    if (query(editor, NORMAL_Q_MEPML_BUFFER, 0) &&
        act(editor, NORMAL_A_MEPML_TERMINAL_FOCUS,
            query(editor, NORMAL_Q_MEPML_TERMINAL_RUN, cur_pane(editor)->cursor.row), 0)) {
        return true;
    }
    if (query(editor, NORMAL_Q_MAIL_BUFFER, cur_pane(editor)->buffer_id) && act(editor, NORMAL_A_MAIL_ACTIVATE, 0, 0))
        return true;
    if (editor_normal_host_lua(editor)) {
        const int ref = editor_buffer_hook_get(editor, EDITOR_HOOK_ENTER, cur_pane(editor)->buffer_id);
        if (ref) {
            call_lua_ref(editor, ref);
            return true;
        }
    }
    // Notebook: Enter/Ctrl+Enter run the cell in place, Shift+Enter runs
    // it and moves on (Jupyter's bindings).
    const int buffer_id = cur_pane(editor)->buffer_id;
    if (query(editor, NORMAL_Q_NOTEBOOK_BUFFER, buffer_id)) {
        const bool shift_held = shift_down();
        if (!query(editor, NORMAL_Q_RMD_NOTEBOOK, buffer_id)) {
            act(editor, NORMAL_A_NOTEBOOK_RUN_AT_CURSOR, shift_held, 0);
            return true;
        }
        // .Rmd: only Shift+Enter inside a chunk runs it.
        const int rmd_chunk = shift_held ? query(editor, NORMAL_Q_RMD_CHUNK, 0) : -1;
        if (rmd_chunk >= 0) {
            act(editor, NORMAL_A_NOTEBOOK_RUN_CELL, rmd_chunk, 0);
            return true;
        }
    }
    return false;
}

// Held h/j/k/l and arrows move on a per-frame timer paced by
// editor_normal_caret_repeat, instead of replaying every queued OS repeat
// (WebKitGTK delivers those late). A key only counts as held after
// MOTION_TAP_GUARD_SEC (a tap is always handled from the char queue); once
// a hold is confirmed the queue drops that key's repeats. Returns false
// when a key switched modes.
static bool normal_held_motions(EditorState *editor, bool ctrl, bool shift, bool no_pending_state_now, double now,
                                double hold_confirm_sec, double interval_sec) {
    for (int i = 0; i < EDITOR_MOTION_REPEAT_KEYS; i++) {
        const MotionKeyDef *def = &kMotionKeys[i];
        EditorMotionRepeat *st = &editor->motion_repeat_[i];
        const bool down = gfx_is_key_down(def->key);
        // Before the initial-press handling, so a press on the frame the
        // key is first seen down sets queue_moved_since_down_ after this.
        if (down && st->down_since < 0.0) {
            st->down_since = now;
            st->queue_moved_since_down_ = false;
        }
        // An arrow's initial press, outside the `down` gate (a tap inside
        // one frame never reads as down); also with an operator or count
        // pending (d<Down>, 5<Down>).
        if (!def->char_driven && !ctrl && !shift && gfx_is_key_pressed(def->key)) {
            st->queue_moved_since_down_ = true;
            fire_motion(editor, def->motion, no_pending_state_now);
            if (editor->mode_ != EDITOR_MODE_NORMAL) return false;
        }
        if (down) {
            if ((now - st->down_since) >= hold_confirm_sec) {
                st->discard_until = now + MOTION_DISCARD_COOLDOWN_SEC;
                // A move already landed for this hold: it satisfies this
                // transition's due move.
                if (st->queue_moved_since_down_) {
                    st->queue_moved_since_down_ = false;
                } else {
                    const bool interval_elapsed = st->last_move_time_ < 0.0 || (now - st->last_move_time_) >= interval_sec;
                    if (no_pending_state_now && !ctrl && !shift && interval_elapsed) {
                        if (st->last_move_time_ < 0.0) {
                            st->last_move_time_ = now;
                        } else {
                            // Advance by exactly one interval (an exact average
                            // rate), resyncing rather than bursting when more
                            // than one interval behind.
                            st->last_move_time_ += interval_sec;
                            if ((now - st->last_move_time_) > interval_sec) st->last_move_time_ = now;
                        }
                        fire_motion(editor, def->motion, no_pending_state_now);
                        if (editor->mode_ != EDITOR_MODE_NORMAL) return false;
                    }
                }
            }
        } else if (st->down_since >= 0.0) {
            if ((now - st->down_since) >= hold_confirm_sec) st->discard_until = now + MOTION_DISCARD_COOLDOWN_SEC;
            st->down_since = -1.0;
            st->last_move_time_ = -1.0;
            st->queue_moved_since_down_ = false;
        }
    }
    return true;
}

void editor_normal_input(EditorState *editor) {
    // No char event arrives while Ctrl is held, so Ctrl keys are separate.
    const bool ctrl = ctrl_down();
    const bool record_raw = editor->recording_macro_ && !editor->replaying_change_ && !editor->replaying_macro_;
    // A key-filtered buffer (the file tree) refuses the Ctrl edits.
    const bool read_only = editor_buffer_hook_get(editor, EDITOR_HOOK_KEY, cur_pane(editor)->buffer_id) != 0;
    if (normal_ctrl_keys(editor, ctrl, record_raw, read_only)) return;
    if (gfx_is_key_pressed(GFX_KEY_ESCAPE)) {
        normal_escape(editor, record_raw);
        return;
    }
    if (normal_enter(editor)) return;

    double caret_delay_sec = 0.0;
    double caret_interval_sec = 0.0;
    editor_normal_caret_repeat(editor, &caret_delay_sec, &caret_interval_sec);
    const double hold_confirm_sec = normal_maxd(caret_delay_sec, MOTION_TAP_GUARD_SEC);
    const bool shift = shift_down();
    const bool no_pending_state_now = !editor_normal_awaiting_arg(editor) && editor->pending_count_ == 0;
    const double now = gfx_get_time();
    if (!normal_held_motions(editor, ctrl, shift, no_pending_state_now, now, hold_confirm_sec, caret_interval_sec)) return;

    int cp = gfx_get_char_pressed();
    while (cp > 0) {
        // Counts and a pending find/g-prefix win over a Lua mapping.
        const bool is_count_digit = (cp >= '1' && cp <= '9') || (cp == '0' && editor->pending_count_ != 0);
        const bool no_pending_state = !editor_normal_awaiting_arg(editor) && !is_count_digit;
        // A held bare h/j/k/l belongs to the timer above: drop its queued
        // repeats (a stale one after the hold, or one during a hold that
        // already had its initial move).
        int motion_idx = -1;
        if (no_pending_state && !ctrl && !shift) {
            motion_idx = cp == 'h' ? 0 : cp == 'j' ? 1 : cp == 'k' ? 2 : cp == 'l' ? 3 : -1;
            if (motion_idx >= 0) {
                const EditorMotionRepeat *st = &editor->motion_repeat_[motion_idx];
                if (now < st->discard_until || (st->down_since >= 0.0 && st->queue_moved_since_down_)) {
                    cp = gfx_get_char_pressed();
                    continue;
                }
            }
        }
        if (query(editor, NORMAL_Q_DASHBOARD, 0) && no_pending_state && !ctrl && !shift &&
            (cp == 'j' || cp == 'k' || act(editor, NORMAL_A_DASHBOARD_SHORTCUT, cp, 0))) {
            if (cp == 'j' || cp == 'k') act(editor, NORMAL_A_DASHBOARD_MOVE, cp == 'j' ? 1 : -1, 0);
        } else {
            editor_normal_char(editor, cp, no_pending_state);
        }
        // A queued tap processed here may precede the frame where the timer
        // first sees this hold as confirmed: flag it so that frame doesn't
        // fire again.
        if (motion_idx >= 0) editor->motion_repeat_[motion_idx].queue_moved_since_down_ = true;
        if (editor->mode_ != EDITOR_MODE_NORMAL) break;  // key switched modes mid-loop
        cp = gfx_get_char_pressed();
    }
}
