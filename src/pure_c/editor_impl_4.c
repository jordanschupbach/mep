// Pure-C core (plans/PURE_C_SPRINT_PLAN.md S3), slice E4 of src/editor.cpp
// (its lines 5224-7505): global mod1 shortcuts, normal/insert/visual/
// command-line mode handlers, the modal overlays (prompt/confirm/select/
// preview/hover/settings), decorations, the sidebar/panel widget, the
// sidebar popout and the file icons. Most of the behaviour already lives in
// C (editor_normal.c, editor_insert.c, editor_visual.c, editor_cmdline.c,
// editor_overlay.c, editor_sidebar.c); these are the Editor-side halves.

#include "editor.h"
#include "editor_helpers.h"
#include "editor_internal.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"
#include "editor_cmdline.h"
#include "editor_decoration.h"
#include "editor_insert.h"
#include "editor_normal.h"
#include "editor_org.h"
#include "editor_overlay.h"
#include "editor_register.h"
#include "editor_sidebar.h"
#include "editor_visual.h"
#include "gfx/input.h"
#include "gfx/platform.h"
#include "indent.h"
#include "lua_env.h"
#include "org_doc.h"


static inline int imax(int a, int b) { return a > b ? a : b; }
static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int iclamp(int v, int lo, int hi) { return v < lo ? lo : (hi < v ? hi : v); }

static int count_newlines(const Str *s) {
    int n = 0;
    for (size_t i = 0; i < s->len; i++)
        if (s->ptr[i] == '\n') n++;
    return n;
}

// `registers_[name]`: the register, created (empty) when missing.
static Register *register_slot(EditorState *e, char name) {
    bool added = false;
    Register **slot = (Register **)intmap_put(&e->registers_, (uint64_t)(unsigned char)name, &added);
    if (added) {
        *slot = (Register *)calloc(1, sizeof **slot);
        editor_register_init(*slot);
    }
    return *slot;
}

static void key_list_assign(EditorKeyList *dst, const EditorKeyList *src) {
    if (dst == src) return;
    array_clear(dst);
    for (size_t i = 0; i < src->len; i++) array_push(dst, src->items[i]);
}

static bool ctrl_down(void) { return gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL); }
static bool shift_key_down(void) { return gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT); }
static bool pressed_or_repeat(GfxKey key) { return gfx_is_key_pressed(key) || gfx_is_key_pressed_repeat(key); }
static int next_char_pressed(void *context) {
    (void)context;
    return gfx_get_char_pressed();
}

// --- Global (mod1) shortcuts ------------------------------------------------

bool ed_is_mod1_down(EditorState *e) { return editor_mod1_down(e); }

void ed_set_menu_bar_visible(EditorState *e, bool visible) { e->menu_bar_visible_ = visible; }

// The two mod1 keys (editor_normal.c).
bool ed_mod1_key_pair(EditorState *e, GfxKey *left, GfxKey *right) {
    GfxKey l = GFX_KEY_NONE, r = GFX_KEY_NONE;
    const bool ok = editor_mod1_key_pair(e, &l, &r);
    *left = l;
    *right = r;
    return ok;
}

Str ed_mod1_name(EditorState *e) { return str_from_cstr(editor_mod1_name_cstr(e)); }

bool ed_consume_mod1_tap(EditorState *e) { return editor_mod1_consume_tap(e); }

void ed_set_mod1(EditorState *e, StrView name) {
    Str copy = str_from(name);
    editor_set_mod1(e, str_cstr(&copy));
    str_free(&copy);
}

void ed_register_mod1_mapping(EditorState *e, StrView key, int lua_ref, bool repeat, bool normal_only) {
    editor_mod1_map(e, key, lua_ref, repeat, normal_only);
}

void ed_register_g_mapping(EditorState *e, StrView key, int lua_ref) { editor_keymap_set(e, EDITOR_MAP_G, key, lua_ref); }
void ed_register_visual_g_mapping(EditorState *e, StrView key, int lua_ref) {
    editor_keymap_set(e, EDITOR_MAP_VISUAL_G, key, lua_ref);
}

void ed_register_bracket_prev_mapping(EditorState *e, StrView key, int lua_ref) {
    editor_keymap_set(e, EDITOR_MAP_BRACKET_PREV, key, lua_ref);
}

void ed_register_bracket_next_mapping(EditorState *e, StrView key, int lua_ref) {
    editor_keymap_set(e, EDITOR_MAP_BRACKET_NEXT, key, lua_ref);
}

bool ed_handle_mod1_shortcuts(EditorState *e) { return editor_mod1_shortcuts(e); }

void ed_scroll_picker_preview(EditorState *e, int delta) {
    int line_count = 1 + count_newlines(&e->picker_preview_text_);
    int max_scroll = imax(0, line_count - 1);
    e->picker_preview_scroll_ = imax(0, imin(e->picker_preview_scroll_ + delta, max_scroll));
}

// Ctrl-T / Ctrl-Tab / Alt-1..9 and the workspace chords (editor_normal.c).
bool ed_handle_tab_shortcuts(EditorState *e) { return editor_tab_shortcuts(e); }

// --- Normal mode -----------------------------------------------------------

void ed_resolve_caret_repeat(EditorState *e, double *delay_sec, double *interval_sec) {
    editor_normal_caret_repeat(e, delay_sec, interval_sec);
}

void ed_handle_normal_input(EditorState *e) { editor_normal_input(e); }

void ed_handle_normal_char(EditorState *e, int cp, bool no_pending_state) { editor_normal_char(e, cp, no_pending_state); }

bool ed_try_buffer_key_hook(EditorState *e, int cp) { return editor_normal_buffer_key_hook(e, cp); }

int ed_take_raw_count(EditorState *e) { return editor_normal_take_count(e); }

void ed_take_register_spec(EditorState *e, char *name, bool *append) { editor_normal_take_register(e, name, append); }

Register *ed_register_for(EditorState *e, char name) {
    if (name == '%') {
        // "%: current filename, read-only. Refreshed on every read rather
        // than kept in sync at rename/write time, so it's always current;
        // writes into it (e.g. "%yy) are guarded out at the call sites
        // that actually mutate a register (ApplyOperator, ApplyVisualBlockOperator)
        // and redirected to the unnamed register instead, matching Vim's
        // silent no-op there.
        Register *r = register_slot(e, '%');
        str_set(&r->text, str_view(&ed_buf(e)->filename));
        r->linewise = false;
        r->blockwise = false;
        return r;
    }
    // "+ and "* are the system clipboard, which mep keeps identical to
    // the unnamed register (see the header comment) -- so they simply
    // *are* the unnamed register here. Callers that write through this
    // (ApplyOperator etc.) then push to the real clipboard via
    // SyncUnnamedToSystemClipboard, and readers pull first.
    if (name == '+' || name == '*') name = 0;
    return register_slot(e, name != 0 ? name : '"');
}

Str ed_system_clipboard_read(EditorState *e) {
    (void)e;
    Str text = STR_INIT;
#if defined(__EMSCRIPTEN__)
    char *raw = mep_js_clipboard_read();
    if (raw) {
        str_set(&text, sv_from_cstr(raw));
        free(raw);
    }
#else
    if (!gfx_is_window_ready()) return text;
    size_t len = 0;
    char *raw = gfx_get_clipboard_text(&len);
    if (raw) str_set(&text, sv_make(raw, len));
    free(raw);
#endif
    // Other apps (Windows ones especially, but anything that round-trips
    // through a browser too) hand over CRLF line endings; mep's buffers
    // are LF-only, and a stray '\r' would otherwise land verbatim in the
    // pasted text.
    Str out = STR_INIT;
    str_reserve(&out, text.len);
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == '\r' && i + 1 < text.len && text.ptr[i + 1] == '\n') continue;
        str_push(&out, text.ptr[i]);
    }
    str_free(&text);
    return out;
}

void ed_system_clipboard_write(EditorState *e, StrView text) {
    (void)e;
#if defined(__EMSCRIPTEN__)
    Str copy = str_from(text);
    mep_js_clipboard_write(str_cstr(&copy));
    str_free(&copy);
#else
    if (!gfx_is_window_ready()) return;
    gfx_set_clipboard_text(text.ptr ? text.ptr : "", text.len);
#endif
}

void ed_sync_unnamed_to_system_clipboard(EditorState *e) {
    const Register *unnamed = register_slot(e, '"');
    // An empty register (e.g. yanking a zero-width range) leaves the
    // system clipboard alone rather than clearing what some other app put
    // there.
    if (unnamed->text.len == 0) return;
    str_set(&e->clipboard_synced_text_, str_view(&unnamed->text));
    ed_system_clipboard_write(e, str_view(&unnamed->text));
}

void ed_pull_system_clipboard(EditorState *e) {
    Str text = ed_system_clipboard_read(e);
    if (text.len == 0 || sv_eq(str_view(&text), str_view(&e->clipboard_synced_text_))) {
        str_free(&text);
        return;
    }
    Register *unnamed = register_slot(e, '"');
    str_set(&unnamed->text, str_view(&text));
    unnamed->linewise = text.ptr[text.len - 1] == '\n';
    unnamed->blockwise = false;
    str_set(&e->clipboard_synced_text_, str_view(&text));
    str_free(&text);
}

Str ed_register_text_for_paste(EditorState *e, int name) {
    if (name >= 'A' && name <= 'Z') name = name - 'A' + 'a';
    bool known = (name >= 'a' && name <= 'z') || (name >= '0' && name <= '9') || name == '-' ||
                 name == '%' || name == '"' || name == '+' || name == '*';
    if (!known) return str_from_cstr("");
    char reg_name = (char)name;
    if (reg_name == '"' || reg_name == '+' || reg_name == '*') {
        reg_name = 0;
        ed_pull_system_clipboard(e);
    }
    return str_from(str_view(&ed_register_for(e, reg_name)->text));
}

// DecodeInsertedCodepoint (formerly in src/editor.cpp's anonymous namespace; also used
// by another slice): the codepoint at `offset` (-1 for a malformed
// sequence) and, in *length, how many bytes to step (1 when malformed).
int edh_decode_inserted_codepoint(StrView text, size_t offset, size_t *length) {
    const unsigned char lead = (unsigned char)text.ptr[offset];
    if (lead < 0x80) {
        *length = 1;
        return lead;
    }
    size_t len = 0;
    int codepoint = 0;
    int minimum = 0;
    if ((lead & 0xe0) == 0xc0) {
        len = 2;
        codepoint = lead & 0x1f;
        minimum = 0x80;
    } else if ((lead & 0xf0) == 0xe0) {
        len = 3;
        codepoint = lead & 0x0f;
        minimum = 0x800;
    } else if ((lead & 0xf8) == 0xf0) {
        len = 4;
        codepoint = lead & 0x07;
        minimum = 0x10000;
    }
    *length = 1;
    if (len == 0 || len > text.len - offset) return -1;
    for (size_t i = 1; i < len; ++i) {
        const unsigned char tail = (unsigned char)text.ptr[offset + i];
        if ((tail & 0xc0) != 0x80) return -1;
        codepoint = (codepoint << 6) | (tail & 0x3f);
    }
    if (codepoint < minimum || codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff)) return -1;
    *length = len;
    return codepoint;
}

void ed_insert_text_as_typed(EditorState *e, StrView text) {
    // A multi-line block arrives with the indentation of wherever it was copied
    // from, which is almost never the indentation of where it is going: the
    // first line lands after whatever the cursor already sits behind, and every
    // line after it keeps its original absolute indent. So re-align the whole
    // block onto the cursor's own indent first, keeping its internal shape
    // (`:set nopasteindent` for the byte-for-byte paste). Single-line register
    // pastes (Ctrl-R) come through here too and are returned untouched.
    // The cursor moves out of the line's leading whitespace first, for the same
    // reason the charwise p/P paths snap their own insertion point (see
    // mepindent::PasteSpliceCol): splicing the block's first line *inside* the
    // indent leaves it a space or two short of every line under it.
    if (e->paste_indent_ && sv_find_char(text, '\n', 0) != SV_NPOS) {
        CursorPos *c = &ed_cur_pane(e)->cursor;
        BufferCore *buf = ed_buf(e);
        if (c->row >= 0 && c->row < (int)buf->lines.len) {
            c->col = indent_paste_splice_col(str_view(&buf->lines.items[(size_t)c->row]), c->col);
        }
    }
    Str target_indent = ed_paste_target_indent(e, ed_cur_pane(e)->cursor.row);
    Str prepared = ed_reindented_for_paste(e, text, str_view(&target_indent),
                                           /*indent_first_line=*/false);
    str_free(&target_indent);
    // Pasted/register text arrives with its own indentation baked in, so the
    // newline auto-indent and dedent-clause re-align that ProcessInsertKey now
    // applies to typed input must be suppressed here -- otherwise every line of
    // a pasted block gets re-indented on top of what it already has.
    bool prev_suppress = e->suppress_type_indent_;
    e->suppress_type_indent_ = true;
    // Decode UTF-8 to codepoints -- ProcessInsertKey speaks codepoints
    // (it's what gfx::GetCharPressed() hands HandleInsertInput), not bytes.
    // Malformed sequences are skipped byte-by-byte rather than inserted
    // as garbage.
    size_t i = 0;
    while (i < prepared.len) {
        size_t length = 1;
        const int cp = edh_decode_inserted_codepoint(str_view(&prepared), i, &length);
        i += length;
        if (cp < 0) continue;
        if (cp == '\n') {
            ed_process_insert_key(e, kReplayEnter);
        } else if (cp == '\r') {
            continue;  // stray CR (CRLF is already normalized on read)
        } else {
            ed_process_insert_key(e, cp);
        }
    }
    str_free(&prepared);
    e->suppress_type_indent_ = prev_suppress;
}

bool ed_try_lua_mapping(EditorState *e, EditorMode mode, StrView key) { return editor_normal_lua_mapping(e, mode, key); }

bool ed_dispatch_normal_key(EditorState *e, int codepoint) { return editor_normal_dispatch(e, codepoint); }

bool ed_is_mid_normal_command(EditorState *e) { return editor_normal_mid_command(e); }

bool ed_awaiting_normal_arg_key(EditorState *e) { return editor_normal_awaiting_arg(e); }

void ed_cancel_pending_normal_state(EditorState *e) { editor_normal_cancel_pending(e); }

// Normal-mode entry point shared by real input and replay (editor_normal.c).
void ed_process_normal_key(EditorState *e, int codepoint) { editor_normal_process_key(e, codepoint); }

static void insert_key_newline(void *context, bool auto_indent) { ed_insert_newline((EditorState *)context, auto_indent); }
static void insert_key_dedent_clause(void *context) { ed_reindent_dedent_clause((EditorState *)context); }

// Insert-mode equivalent of ProcessNormalKey; `key` is either a printable
// codepoint or one of the ReplayKey sentinels (see the old C++ editor.h).
void ed_process_insert_key(EditorState *e, int key) {
    bool suppress_macro = e->replaying_change_ || e->replaying_macro_;
    if (e->recording_macro_ && !suppress_macro) array_push(&e->macro_recording_buffer_, key);
    if (!e->replaying_change_ && e->change_recording_active_) array_push(&e->change_scratch_, key);

    // A selected snippet placeholder: typing replaces it, Backspace/Delete
    // remove it and nothing more.
    if (ed_snippet_before_insert_key(e, key)) {
        e->change_epoch_++;
        return;
    }

    static const InsertKeyOps ops = {
        ed_shift_insert_lines,
        insert_key_newline,
        insert_key_dedent_clause,
    };
    if (editor_insert_apply_key(ed_buf(e), &ed_cur_pane(e)->cursor, key, e->replace_mode_, e->smart_tab_,
                                !e->suppress_type_indent_, &e->replace_overwritten_,
                                e->block_insert_active_ ? &e->block_insert_typed_ : NULL, &ops, e)) {
        // The live syntax and change pollers need an epoch update while Insert is open.
        e->change_epoch_++;
        return;
    }
    ed_enter_normal(e);
    ed_finish_visual_block_insert(e);

    if (!e->replaying_change_ && e->change_recording_active_ && key == kReplayEscape) {
        if (e->change_had_edit_) key_list_assign(&e->last_change_keys_, &e->change_scratch_);
        array_clear(&e->change_scratch_);
        e->change_recording_active_ = false;
    }
}

void ed_repeat_last_change(EditorState *e, int override_count) { editor_normal_repeat_change(e, override_count); }

void ed_start_macro_recording(EditorState *e, char reg) { editor_macro_start(e, reg); }

void ed_stop_macro_recording(EditorState *e) { editor_macro_stop(e); }

void ed_play_macro(EditorState *e, char reg, int count) { editor_macro_play(e, reg, count); }

// --- Insert mode -------------------------------------------------------

// UTF-8 byte length of the codepoint starting at `line[i]` -- 1 for ASCII
// or a stray/invalid lead byte, so callers always make forward progress.
// Cursor.col is a byte offset everywhere in this file; without stepping by
// whole codepoints here, Left/Right could park the cursor mid-sequence and
// Backspace/DeleteForward could shave off just one byte of a multi-byte
// character (an icon glyph in kBuiltinFileTree's editable tree rows, or
// simply non-ASCII buffer content) -- corrupting it into orphaned
// continuation bytes that redraw as their own garbled glyphs.
int edh_utf8_codepoint_len(StrView line, size_t i) {
    return editor_insert_utf8_width((unsigned char)line.ptr[i]);
}

static bool insert_input_query(void *context, InsertInputQuery query, bool argument) {
    EditorState *e = (EditorState *)context;
    switch (query) {
        case INSERT_QUERY_NOTE: return ed_is_note_buffer(e);
        case INSERT_QUERY_SNIPPET_TAB: return ed_snippet_tab_jump(e, argument);
        case INSERT_QUERY_SNIPPET_CHOICE: return ed_snippet_choice_active(e);
        case INSERT_QUERY_NOTEBOOK: return ed_is_notebook_buffer(e, ed_cur_pane(e)->buffer_id);
        case INSERT_QUERY_RMD: return ed_is_rmd_notebook(e, ed_cur_pane(e)->buffer_id);
        case INSERT_QUERY_INLINE: return ed_inline_suggestion_visible(e);
        case INSERT_QUERY_LUA_TAB:
            return e->insert_tab_hook_ref_ != 0 && e->lua_ &&
                   lua_env_call_ref_with_bool_for_bool(e->lua_, e->insert_tab_hook_ref_, argument);
        case INSERT_QUERY_RMD_RUN: {
            int chunk = ed_notebook_rmd_chunk_at_cursor(e);
            if (chunk < 0) return false;
            ed_notebook_run_cell(e, ed_cur_pane(e)->buffer_id, chunk);
            return true;
        }
    }
    return false;
}

static void insert_input_action(void *context, InsertInputAction action, int argument) {
    EditorState *e = (EditorState *)context;
    switch (action) {
        case INSERT_SYNC_SNIPPETS: ed_snippet_sync(e); return;
        case INSERT_CYCLE_SNIPPET: ed_snippet_choice_cycle(e, argument); return;
        case INSERT_FORCE_COMPLETION: ed_force_completion_popup(e); return;
        case INSERT_DISMISS_COMPLETION: ed_dismiss_completion_popup(e); return;
        case INSERT_NEXT_COMPLETION: ed_completion_next(e); return;
        case INSERT_PREVIOUS_COMPLETION: ed_completion_prev(e); return;
        case INSERT_ACCEPT_COMPLETION: ed_accept_completion(e); return;
        case INSERT_CLEAR_INLINE: ed_clear_inline_suggestion(e); return;
        case INSERT_ACCEPT_INLINE: ed_accept_inline_suggestion(e); return;
        case INSERT_ACCEPT_PARTIAL: ed_accept_inline_suggestion_partial(e, argument != 0); return;
        case INSERT_RUN_NOTEBOOK: ed_notebook_run_cell_at_cursor(e, argument != 0, false); return;
        case INSERT_SOFT_TAB: {
            Str ft = LspFiletype(str_view(&ed_buf(e)->filename));
            int width = sv_eq_cstr(str_view(&ft), "org") ? 2 : 4;
            str_free(&ft);
            for (int n = 0; n < width; ++n) ed_process_insert_key(e, ' ');
            return;
        }
        case INSERT_KEY: ed_process_insert_key(e, argument); return;
        case INSERT_NORMAL: ed_enter_normal(e); return;
        case INSERT_PASTE_REGISTER: {
            Str text = ed_register_text_for_paste(e, argument);
            ed_insert_text_as_typed(e, str_view(&text));
            str_free(&text);
            return;
        }
        case INSERT_MOVE_CURSOR:
            if (editor_insert_move(ed_buf(e), &ed_cur_pane(e)->cursor, (char)argument)) ed_clamp_cursor(e);
            return;
        case INSERT_REFRESH:
            ed_reanchor_inline_suggestion_after_edit(e);
            if (e->mode_ == EDITOR_MODE_INSERT) ed_update_completion_popup(e);
            return;
    }
}

void ed_handle_insert_input(EditorState *e) {
    InsertInput input = {0};
    input.ctrl = ctrl_down();
    input.shift = shift_key_down();
    // The press queue retains fast taps between frames, including control chords.
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) input.escape = true;
        else if (key == GFX_KEY_ENTER) input.enter = true;
        else if (key == GFX_KEY_BACKSPACE) input.backspace = true;
        else if (key == GFX_KEY_DELETE) input.del = true;
        else if (key == GFX_KEY_W && input.ctrl) input.ctrl_w = true;
        else if (key == GFX_KEY_U && input.ctrl) input.ctrl_u = true;
        else if (key == GFX_KEY_TAB) input.tab = true;
        else if (key == GFX_KEY_N && input.ctrl) input.ctrl_n = true;
        else if (key == GFX_KEY_P && input.ctrl) input.ctrl_p = true;
        else if (key == GFX_KEY_O && input.ctrl) input.ctrl_o = true;
        else if (key == GFX_KEY_R && input.ctrl) input.ctrl_r = true;
        else if (key == GFX_KEY_Y && input.ctrl) input.ctrl_y = true;
        else if (key == GFX_KEY_V && input.ctrl && input.shift) input.clipboard = true;
        else if (key == GFX_KEY_C && input.ctrl) input.ctrl_c = true;
        else if (key == GFX_KEY_RIGHT_BRACKET && input.ctrl) input.ctrl_rbracket = true;
        else if (key == GFX_KEY_E && input.ctrl) input.ctrl_e = true;
        else if (key == GFX_KEY_J && input.ctrl) input.ctrl_j = true;
        else if (key == GFX_KEY_K && input.ctrl) input.ctrl_k = true;
        else if (key == GFX_KEY_L && input.ctrl) input.ctrl_l = true;
    }
    input.left = pressed_or_repeat(GFX_KEY_LEFT);
    input.right = pressed_or_repeat(GFX_KEY_RIGHT);
    input.up = pressed_or_repeat(GFX_KEY_UP);
    input.down = pressed_or_repeat(GFX_KEY_DOWN);
    input.alt_right = input.right && (gfx_is_key_down(GFX_KEY_LEFT_ALT) || gfx_is_key_down(GFX_KEY_RIGHT_ALT));
    input.repeat_enter = gfx_is_key_pressed_repeat(GFX_KEY_ENTER);
    input.repeat_backspace = gfx_is_key_pressed_repeat(GFX_KEY_BACKSPACE);
    input.repeat_delete = gfx_is_key_pressed_repeat(GFX_KEY_DELETE);

    static const InsertInputOps ops = {
        insert_input_query,
        insert_input_action,
        next_char_pressed,
    };
    editor_insert_input(e, input, kCtrlCChordTimeoutSec, &ops, e);
}

void ed_shift_insert_lines(void *context, int row, int delta) {
    EditorState *e = (EditorState *)context;
    ed_shift_marks_for_line_edit(e, row, delta);
    ed_shift_folds_for_line_edit(e, row, delta);
    ed_shift_decorations_for_line_edit(e, row, delta);
}

void ed_insert_char(EditorState *e, int codepoint) { editor_insert_ascii(ed_buf(e), &ed_cur_pane(e)->cursor, codepoint); }

void ed_insert_newline(EditorState *e, bool auto_indent) {
    CursorPos *cursor = &ed_cur_pane(e)->cursor;
    BufferCore *buf = ed_buf(e);
    Str indent = STR_INIT;
    if (auto_indent) {
        Str ft = LspFiletype(str_view(&buf->filename));
        const StrView head = sv_sub(str_view(&buf->lines.items[(size_t)cursor->row]), 0, (size_t)cursor->col);
        indent = ed_internal_is_lisp_filetype(str_view(&ft)) ? ed_internal_lisp_newline_indent(&buf->lines, cursor->row, head)
                                                             : indent_newline(head, str_view(&ft));
        str_free(&ft);
    }
    editor_insert_newline(buf, cursor, str_view(&indent), ed_shift_insert_lines, e);
    str_free(&indent);
}

void ed_reindent_dedent_clause(EditorState *e) {
    CursorPos *cursor = &ed_cur_pane(e)->cursor;
    BufferCore *buf = ed_buf(e);
    // The lines above are the context the clause is matched against (which
    // `if`/`try` does this `else` actually close), so the whole buffer goes in
    // rather than just the line being typed on.
    StrView *views = (StrView *)malloc((buf->lines.len ? buf->lines.len : 1) * sizeof *views);
    for (size_t i = 0; i < buf->lines.len; i++) views[i] = str_view(&buf->lines.items[i]);
    Str ft = LspFiletype(str_view(&buf->filename));
    Str new_indent = STR_INIT;
    const bool found = indent_reindent_dedent_keyword(views, buf->lines.len, cursor->row, str_view(&ft), &new_indent);
    free(views);
    str_free(&ft);
    if (!found) {
        str_free(&new_indent);
        return;
    }
    Str *line = &buf->lines.items[(size_t)cursor->row];
    size_t old_ws = 0;
    while (old_ws < line->len && (line->ptr[old_ws] == ' ' || line->ptr[old_ws] == '\t')) old_ws++;
    int delta = (int)new_indent.len - (int)old_ws;
    str_erase(line, 0, old_ws);
    str_insert(line, 0, str_view(&new_indent));
    cursor->col = imax(0, cursor->col + delta);
    buf->modified = true;
    str_free(&new_indent);
}

static void push_undo_checkpoint(void *context) { ed_push_undo((EditorState *)context); }

void ed_replace_chars_at_cursor(EditorState *e, int codepoint, int count) {
    if (editor_insert_replace_count(ed_buf(e), &ed_cur_pane(e)->cursor, codepoint, count, push_undo_checkpoint, e))
        ed_clamp_cursor(e);
}

void ed_replace_visual_selection(EditorState *e, int codepoint) {
    CursorPos start = {0, 0}, end = {0, 0};
    const bool block = ed_is_visual_block(e);
    const bool linewise = e->mode_ == EDITOR_MODE_VISUAL_LINE;
    if (block) ed_visual_block_range(e, &start.row, &end.row, &start.col, &end.col);
    else ed_visual_range(e, &start, &end);

    Str character = STR_INIT;
    ed_internal_append_utf8(&character, codepoint);
    const CursorPos cursor = ed_cur_pane(e)->cursor;
    const bool cursor_at_end = cursor.row == end.row && cursor.col == end.col;
    editor_visual_replace(ed_buf(e), &start, &end, block, linewise, str_view(&character), push_undo_checkpoint, e);
    str_free(&character);

    // Preserve the adjusted selection for gv before moving to its start.
    if (!block && !linewise) {
        ed_cur_pane(e)->visual_anchor = cursor_at_end ? start : end;
        ed_cur_pane(e)->cursor = cursor_at_end ? end : start;
    }
    ed_enter_normal(e);
    ed_cur_pane(e)->cursor = start;
    ed_clamp_cursor(e);
}

// --- Visual mode -------------------------------------------------------

void ed_apply_visual_block_operator(EditorState *e, char op) {
    int top = 0, bottom = 0, left = 0, right = 0;
    ed_visual_block_range(e, &top, &bottom, &left, &right);

    char reg_name = 0;
    bool append = false;
    ed_take_register_spec(e, &reg_name, &append);
    // "% is read-only (see operator register handling) -- redirect to unnamed;
    // "+/"* are the unnamed register outright (as with other operators).
    if (reg_name == '%' || reg_name == '+' || reg_name == '*') reg_name = 0;
    Str joined = editor_visual_block_text(ed_buf(e), (VisualBlock){top, bottom, left, right});
    Register *target = ed_register_for(e, reg_name);
    if (append && reg_name != 0) {
        str_append(&target->text, str_view(&joined));
    } else {
        str_set(&target->text, str_view(&joined));
    }
    str_free(&joined);
    target->linewise = false;
    target->blockwise = true;
    // Mirror the result into the unnamed register.
    if (reg_name != 0) editor_register_copy(register_slot(e, '"'), target);
    ed_sync_unnamed_to_system_clipboard(e);
    // "0 mirrors the most recent pure yank here too (block delete below
    // does NOT touch it, matching Vim -- only op == 'y' counts as a yank).
    if (op == 'y') {
        Register *unnamed = register_slot(e, '"');
        editor_register_copy(register_slot(e, '0'), unnamed);
    }

    if (op == 'd') {
        ed_push_undo(e);
        editor_visual_block_delete(ed_buf(e), (VisualBlock){top, bottom, left, right});
    }
    ed_cur_pane(e)->cursor = (CursorPos){top, left};
    ed_clamp_cursor(e);
}

void ed_enter_visual_block_insert(EditorState *e, bool at_end) {
    int top = 0, bottom = 0, left = 0, right = 0;
    ed_visual_block_range(e, &top, &bottom, &left, &right);
    ed_push_undo(e);
    ed_cur_pane(e)->cursor =
        (CursorPos){top, editor_visual_block_insert_start(ed_buf(e), (VisualBlock){top, bottom, left, right}, at_end)};

    e->block_insert_active_ = true;
    e->block_insert_top_ = top;
    e->block_insert_bottom_ = bottom;
    e->block_insert_col_ = ed_cur_pane(e)->cursor.col;
    e->block_insert_eol_ = at_end && right < 0;
    str_clear(&e->block_insert_typed_);
    ed_enter_insert(e);
}

void ed_finish_visual_block_insert(EditorState *e) {
    if (!e->block_insert_active_) return;
    e->block_insert_active_ = false;
    editor_visual_block_insert_rest(ed_buf(e),
                                    (VisualBlock){e->block_insert_top_, e->block_insert_bottom_, e->block_insert_col_, -1},
                                    e->block_insert_eol_, str_view(&e->block_insert_typed_));
    str_clear(&e->block_insert_typed_);
}

static void visual_input_cancel(void *context) {
    EditorState *e = (EditorState *)context;
    // Cancellation belongs in macros but does not commit a repeatable change.
    if (e->recording_macro_ && !e->replaying_change_ && !e->replaying_macro_)
        array_push(&e->macro_recording_buffer_, (int)kReplayEscape);
    ed_enter_normal(e);
}
static void visual_input_scroll(void *context, bool down) { ed_scroll_half_page((EditorState *)context, down); }
static void visual_input_move_lines(void *context, int delta) { ed_move_lines_at_cursor((EditorState *)context, delta); }
static void visual_input_key(void *context, int cp) { ed_process_visual_key((EditorState *)context, cp); }
static void visual_input_clamp(void *context) {
    EditorState *e = (EditorState *)context;
    editor_visual_clamp(ed_buf(e), &ed_cur_pane(e)->cursor);
}

void ed_handle_visual_input(EditorState *e) {
    const bool ctrl = ctrl_down();
    const VisualInput input = {gfx_is_key_pressed(GFX_KEY_ESCAPE), ctrl && pressed_or_repeat(GFX_KEY_D),
                               ctrl && pressed_or_repeat(GFX_KEY_U), ctrl && pressed_or_repeat(GFX_KEY_J),
                               ctrl && pressed_or_repeat(GFX_KEY_K)};
    static const VisualInputOps ops = {
        visual_input_cancel, visual_input_scroll, visual_input_move_lines,
        visual_input_key,    next_char_pressed,   visual_input_clamp,
    };
    editor_visual_input(e, input, &ops, e);
}

// Wraps DispatchVisualKey with the same macro/`.`-repeat bookkeeping
// ProcessNormalKey/ProcessInsertKey give Normal/Insert mode -- see this
// function's own comment in the old C++ editor.h for the two distinct ways a Visual
// "session" reaches a commit point (an operator that exits to Normal/Insert,
// or '>'/'<' which deliberately stays in Visual mode).
void ed_process_visual_key(EditorState *e, int key) {
    bool suppress_macro = e->replaying_change_ || e->replaying_macro_;
    if (e->recording_macro_ && !suppress_macro) array_push(&e->macro_recording_buffer_, key);
    if (!e->replaying_change_ && e->change_recording_active_) array_push(&e->change_scratch_, key);

    int epoch_before = e->change_epoch_;
    ed_dispatch_visual_key(e, key);

    if (!e->replaying_change_ && e->change_recording_active_) {
        bool edited_this_key = (e->change_epoch_ != epoch_before);
        if (edited_this_key) e->change_had_edit_ = true;
        bool still_visual = (e->mode_ == EDITOR_MODE_VISUAL || e->mode_ == EDITOR_MODE_VISUAL_LINE ||
                             e->mode_ == EDITOR_MODE_VISUAL_BLOCK);
        bool left_to_normal = (!still_visual && e->mode_ == EDITOR_MODE_NORMAL && !ed_is_mid_normal_command(e));
        // still_visual + edited_this_key only happens for '>'/'<' (the only
        // Visual operators that both edit the buffer and deliberately leave
        // you in Visual mode afterward -- see DispatchVisualKey's own case)
        // -- no dedicated "operator just committed" flag needed, this
        // combination is already unambiguous.
        bool stayed_and_edited = (still_visual && edited_this_key);
        if (left_to_normal || stayed_and_edited) {
            if (e->change_had_edit_) key_list_assign(&e->last_change_keys_, &e->change_scratch_);
            if (!still_visual) {
                array_clear(&e->change_scratch_);
                e->change_had_edit_ = false;
                e->change_recording_active_ = false;
            }
            // else (stayed_and_edited): leave change_scratch_/
            // change_had_edit_/change_recording_active_ untouched -- a
            // further key within the same still-selected session (another
            // '>' before Escape, say) extends the same accumulated
            // sequence, so its own eventual commit replays the *whole*
            // session, not just the latest bare '>'.
        }
    }
}

static bool visual_key_mapping(void *context, char key, bool g_prefix) {
    EditorState *e = (EditorState *)context;
    const StrView mapping = sv_make(&key, 1);
    if (!g_prefix) return ed_try_lua_mapping(e, e->mode_, mapping);
    if (!e->lua_) return false;
    int ref = 0;
    if (!editor_keymap_lookup(e, EDITOR_MAP_VISUAL_G, mapping, &ref)) return false;
    e->pending_g_ = false;
    ed_take_raw_count(e);
    lua_env_call_ref(e->lua_, ref);
    return true;
}

static void visual_key_action(void *context, VisualAction action, int argument) {
    EditorState *e = (EditorState *)context;
    switch (action) {
        case VISUAL_REPLACE: ed_replace_visual_selection(e, argument); return;
        case VISUAL_LEADER: ed_trigger_which_key(e); return;
        case VISUAL_FOLD_PREFIX: e->pending_z_since_ = gfx_get_time(); return;
        case VISUAL_BLOCK_INSERT: ed_enter_visual_block_insert(e, argument != 0); return;
        case VISUAL_OPERATOR: {
            const char op = (char)argument;
            if ((op == 'd' || op == 'y') && e->mode_ == EDITOR_MODE_VISUAL_BLOCK)
                ed_apply_visual_block_operator(e, op);
            else
                ed_apply_operator_to_selection_or_current_line(e, op);
            if (op != 'c') ed_enter_normal(e);
            return;
        }
        default: break;
    }

    CursorPos start = {0, 0}, end = {0, 0};
    ed_visual_range(e, &start, &end);
    if (action == VISUAL_INDENT) {
        ed_indent_lines(e, start.row, end.row, argument);
        return;
    }
    if (action == VISUAL_CASE_PREFIX) {
        bool linewise = e->mode_ == EDITOR_MODE_VISUAL_LINE;
        if (!linewise) ++end.col;
        ed_apply_case_change(e, start, end, linewise, (char)argument);
        ed_enter_normal(e);
        return;
    }
    if (action == VISUAL_FORMAT) {
        ed_format_lines(e, start.row, end.row);
        ed_cur_pane(e)->cursor = ed_first_non_blank(e, imin(start.row, (int)ed_buf(e)->lines.len - 1));
        ed_enter_normal(e);
        return;
    }
    if (action == VISUAL_COMMENT) {
        ed_toggle_comment_lines(e, start.row, end.row);
    } else if (action == VISUAL_FOLD) {
        if (end.row <= start.row) {
            ed_enter_normal(e);
            ed_set_status_message(e, SV_LIT("Fold needs at least two lines"));
            return;
        }
        ed_create_fold(e, start.row, end.row, true, SV_LIT("manual"));
    }
    // Capture the old selection for gv before moving to the first line.
    ed_enter_normal(e);
    ed_cur_pane(e)->cursor = ed_first_non_blank(e, imin(start.row, (int)ed_buf(e)->lines.len - 1));
    ed_clamp_cursor(e);
}

void ed_dispatch_visual_key(EditorState *e, int codepoint) {
    static const VisualKeyOps ops = {visual_key_mapping, visual_key_action};
    editor_visual_dispatch(e, ed_buf(e), ed_cur_pane(e), codepoint, e->whichkey_bindings_.len != 0, &ops, e);
}

// --- Command-line mode ---------------------------------------------------

static void leave_command_line(EditorState *e) {
    ed_enter_normal(e);
    // The command bar leaves the same sidebar row selected. Restore
    // its mode before dispatch so a command that opens a picker can
    // return to the list when the picker closes.
    if (ed_is_sidebar_pane_buffer(e, ed_cur_pane(e)->buffer_id)) e->mode_ = EDITOR_MODE_SIDEBAR_PANE;
}

static void restore_pane_mode(EditorState *e) {
    const int buffer_id = ed_cur_pane(e)->buffer_id;
    if (e->mode_ == EDITOR_MODE_NORMAL && (ed_is_pres_buffer(e, buffer_id) || ed_is_image_editor_active(e, buffer_id))) {
        ed_sync_mode_to_active_pane_buffer(e);
    }
}

void ed_handle_command_input(EditorState *e) {
    // gfx::IsKeyPressed(gfx::Key::Enter) compares a once-per-frame current/previous
    // state snapshot, so a keydown+keyup that both land inside the same
    // (slow, software-rendered -- see WEBKIT_DISABLE_COMPOSITING_MODE in
    // launcher/serve.ts) frame is invisible to it: current is already back
    // to "up" by the time the snapshot is taken. gfx::GetKeyPressed() drains
    // raylib's own key-press queue instead, which is pushed to on every
    // press regardless of how fast the release follows -- immune to that
    // race, same as gfx::GetCharPressed() already is for typed text. Confirmed
    // this was silently swallowing Enter here: `:qa` would sit in the
    // command line with the app fully unresponsive after.
    bool ctrl = ctrl_down();
    bool shift_down = shift_key_down();
    CmdlineInput input = {0};
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) input.escape = true;
        else if (key == GFX_KEY_ENTER) input.enter = true;
        else if (key == GFX_KEY_BACKSPACE) input.backspace = true;
        else if (key == GFX_KEY_UP) input.up = true;
        else if (key == GFX_KEY_DOWN) input.down = true;
        else if (key == GFX_KEY_TAB) input.tab = true;
        else if (key == GFX_KEY_N && ctrl) input.next = true;
        else if (key == GFX_KEY_P && ctrl) input.previous = true;
        else if (key == GFX_KEY_R && ctrl) input.register_prefix = true;
        else if (key == GFX_KEY_V && ctrl && shift_down) input.clipboard = true;
    }
    input.first_char = gfx_get_char_pressed();
    input.repeat_backspace = gfx_is_key_pressed_repeat(GFX_KEY_BACKSPACE);
    const CmdlineAction action = editor_cmdline_input(&e->command_line_, &e->command_history_, &e->cmd_history_saved_,
                                                      &e->cmd_history_index_, &e->cmdline_completion_open_,
                                                      &e->prompt_pending_ctrl_r_, input);
    switch (action) {
        case CMDLINE_HANDLED: return;
        case CMDLINE_COMPLETE: ed_update_cmdline_completion(e); return;
        case CMDLINE_ACCEPT_COMPLETION: ed_accept_cmdline_completion(e); return;
        case CMDLINE_NEXT_COMPLETION: ed_cmdline_completion_next(e); return;
        case CMDLINE_PREVIOUS_COMPLETION: ed_cmdline_completion_prev(e); return;
        case CMDLINE_CANCEL:
            leave_command_line(e);
            restore_pane_mode(e);
            return;
        case CMDLINE_SUBMIT: {
            Str cmd = str_from(str_view(&e->command_line_));
            leave_command_line(e);
            editor_cmdline_record(&e->command_history_, str_view(&cmd));
            ed_execute_command_line(e, str_view(&cmd));
            str_free(&cmd);
            restore_pane_mode(e);
            return;
        }
        case CMDLINE_PASTE_CLIPBOARD: {
            Str text = ed_register_text_for_paste(e, '"');
            editor_cmdline_paste(&e->command_line_, str_view(&text));
            str_free(&text);
            return;
        }
        case CMDLINE_TYPE:
            for (int cp = input.first_char; cp > 0; cp = gfx_get_char_pressed()) {
                if (e->prompt_pending_ctrl_r_) {
                    e->prompt_pending_ctrl_r_ = false;
                    Str text = ed_register_text_for_paste(e, cp);
                    editor_cmdline_paste(&e->command_line_, str_view(&text));
                    str_free(&text);
                } else {
                    editor_cmdline_type(&e->command_line_, cp);
                }
            }
            return;
    }
}

/**
 * @brief Appends `text` to the search query, keeping only printable ASCII.
 * @param text The pasted text.
 * @return True if anything was appended (so incsearch needs refreshing).
 */
static bool paste_into_search(EditorState *e, StrView text) {
    bool any = false;
    for (size_t i = 0; i < text.len; i++) {
        const char c = text.ptr[i];
        if (c >= 32 && c < 127) {
            str_push(&e->search_query_, c);
            any = true;
        }
    }
    return any;
}

static bool paste_register_into_search(EditorState *e, int name) {
    Str text = ed_register_text_for_paste(e, name);
    const bool any = paste_into_search(e, str_view(&text));
    str_free(&text);
    return any;
}

void ed_handle_search_input(EditorState *e) {
    // Same gfx::GetKeyPressed()-vs-gfx::IsKeyPressed() reasoning as HandleCommandInput.
    bool ctrl = ctrl_down();
    bool shift_down = shift_key_down();
    bool escape = false, enter = false, backspace = false, up = false, down = false;
    bool ctrl_r = false, ctrl_shift_v = false;
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) escape = true;
        else if (key == GFX_KEY_ENTER) enter = true;
        else if (key == GFX_KEY_BACKSPACE) backspace = true;
        else if (key == GFX_KEY_UP) up = true;
        else if (key == GFX_KEY_DOWN) down = true;
        else if (key == GFX_KEY_R && ctrl) ctrl_r = true;
        else if (key == GFX_KEY_V && ctrl && shift_down) ctrl_shift_v = true;
    }
    if (escape || enter || backspace || up || down || ctrl_shift_v) e->prompt_pending_ctrl_r_ = false;
    if (escape) {
        ed_clear_namespace(e, ed_create_namespace(e, SV_LIT("__mep_incsearch")));
        ed_cur_pane(e)->cursor = e->search_anchor_;  // undo incsearch's live preview move
        ed_enter_normal(e);  // also cancels any pending operator ("d/foo<Esc>" applies nothing), matching Vim
        return;
    }
    if (enter) {
        bool forward = (e->mode_ == EDITOR_MODE_SEARCH_FORWARD);
        Str query = str_from(str_view(&e->search_query_));
        // Search as an operator motion: capture the pending operator
        // *before* EnterNormal() clears it below -- see the ProcessNormalKey
        // '/'/'?' case (which entered search mode without touching
        // pending_op_/pending_op_start_) for how these got here.
        char op = e->pending_op_;
        CursorPos op_start = e->pending_op_start_;
        ed_clear_namespace(e, ed_create_namespace(e, SV_LIT("__mep_incsearch")));
        ed_cur_pane(e)->cursor = e->search_anchor_;  // undo incsearch's live preview move before the real search runs
        ed_enter_normal(e);
        if (query.len != 0 &&
            (e->search_history_.len == 0 ||
             !sv_eq(str_view(&e->search_history_.items[e->search_history_.len - 1]), str_view(&query)))) {
            strlist_push(&e->search_history_, str_view(&query));
        }
        // An empty query (bare "/<Enter>") repeats the last search, in
        // whichever direction *this* invocation asked for -- matching
        // Vim, that updates last_search_forward_ even though the pattern
        // itself doesn't change.
        if (query.len != 0) str_set(&e->last_search_, str_view(&query));
        str_free(&query);
        e->last_search_forward_ = forward;
        if (e->last_search_.len == 0) return;
        if (op != 0) {
            ed_cur_pane(e)->cursor = op_start;
            ed_clamp_cursor(e);
            CursorPos result = {0, 0};
            bool wrapped = false;
            if (ed_find_next(e, str_view(&e->last_search_), e->last_search_forward_, &result, &wrapped)) {
                // Exclusive charwise, same as every other operator+motion
                // (f/`/w/...): ApplyOperator treats [start, end) as the
                // range and swaps them itself if the match landed before
                // op_start (a backward `?` search).
                ed_apply_operator(e, op, op_start, result, false);
                str_set(&e->status_message_, wrapped ? (e->last_search_forward_
                                                            ? SV_LIT("search hit BOTTOM, continuing at TOP")
                                                            : SV_LIT("search hit TOP, continuing at BOTTOM"))
                                                     : SV_LIT(""));
            } else {
                Str msg = str_from_cstr("E486: Pattern not found: ");
                str_append(&msg, str_view(&e->last_search_));
                str_set(&e->status_message_, str_view(&msg));
                str_free(&msg);
            }
            return;
        }
        ed_perform_search(e, e->last_search_forward_);
        return;
    }
    if (backspace || gfx_is_key_pressed_repeat(GFX_KEY_BACKSPACE)) {
        if (e->search_query_.len != 0) {
            str_truncate(&e->search_query_, e->search_query_.len - 1);
            ed_update_inc_search(e);
        } else {
            ed_clear_namespace(e, ed_create_namespace(e, SV_LIT("__mep_incsearch")));
            ed_cur_pane(e)->cursor = e->search_anchor_;
            ed_enter_normal(e);
        }
        return;
    }
    // Same history-browsing shape as HandleCommandInput's Up/Down, over
    // search_history_ instead of command_history_.
    if (up && e->search_history_.len != 0) {
        if (e->search_history_index_ == -1) {
            str_set(&e->search_history_saved_, str_view(&e->search_query_));
            e->search_history_index_ = (int)e->search_history_.len;
        }
        if (e->search_history_index_ > 0) {
            e->search_history_index_--;
            str_set(&e->search_query_, str_view(&e->search_history_.items[(size_t)e->search_history_index_]));
        }
        ed_update_inc_search(e);
        return;
    }
    if (down && e->search_history_index_ != -1) {
        e->search_history_index_++;
        if (e->search_history_index_ >= (int)e->search_history_.len) {
            e->search_history_index_ = -1;
            str_set(&e->search_query_, str_view(&e->search_history_saved_));
        } else {
            str_set(&e->search_query_, str_view(&e->search_history_.items[(size_t)e->search_history_index_]));
        }
        ed_update_inc_search(e);
        return;
    }
    // Ctrl-Shift-V / Ctrl-R {reg}: same paste pair as HandleCommandInput,
    // under the search prompt's own printable-ASCII rule; a pasted
    // newline is dropped (a search pattern has no use for a space there
    // the way a command line might).
    if (ctrl_shift_v) {
        if (paste_register_into_search(e, '"')) ed_update_inc_search(e);
        return;
    }
    if (ctrl_r) {
        e->prompt_pending_ctrl_r_ = true;
        return;
    }
    int cp = gfx_get_char_pressed();
    bool typed = false;
    while (cp > 0) {
        if (e->prompt_pending_ctrl_r_) {
            e->prompt_pending_ctrl_r_ = false;
            if (paste_register_into_search(e, cp)) typed = true;
        } else if (cp >= 32 && cp < 127) {
            str_push(&e->search_query_, (char)cp);
            typed = true;
        }
        cp = gfx_get_char_pressed();
    }
    if (typed) ed_update_inc_search(e);
}

// The C++ std::function overload boxed the function into an
// EditorHtmlMeasureCallback and forwarded to the other overload; in C the
// callback already is that struct.
void ed_set_html_measure_hook(EditorState *e, EditorHtmlMeasureCallback fn) { ed_set_html_measure_hook_2(e, fn); }

void ed_set_html_measure_hook_2(EditorState *e, EditorHtmlMeasureCallback fn) {
    edh_replace_html_measure_callback(&e->html_measure_, fn);
}

// --- Modal overlays (Prompt/Confirm/Select) -------------------------------

void ed_begin_prompt(EditorState *e, StrView title, StrView default_text, int on_done_ref, bool masked) {
    str_set(&e->prompt_title_, title);
    edh_replace_prompt_callback(&e->prompt_native_callback_, (EditorPromptCallback){0});
    editor_overlay_begin_prompt(e, &e->prompt_input_, default_text, on_done_ref, masked);
}

// The C++ std::function overload boxed the function into an
// EditorPromptCallback and forwarded; in C it already is one.
void ed_begin_prompt_native(EditorState *e, StrView title, StrView default_text, EditorPromptCallback on_done,
                            bool masked) {
    ed_begin_prompt_native_2(e, title, default_text, on_done, masked);
}

void ed_begin_prompt_native_2(EditorState *e, StrView title, StrView default_text, EditorPromptCallback on_done,
                              bool masked) {
    // (ScopedEditorCallback guarded `on_done` against an exception before
    // it was stored; nothing here can fail.)
    str_set(&e->prompt_title_, title);
    edh_replace_prompt_callback(&e->prompt_native_callback_, on_done);
    editor_overlay_begin_prompt(e, &e->prompt_input_, default_text, 0, masked);
}

void ed_begin_confirm(EditorState *e, StrView message, bool default_yes, int on_done_ref) {
    str_set(&e->confirm_message_, message);
    edh_replace_confirm_callback(&e->confirm_native_callback_, (EditorConfirmCallback){0});
    editor_overlay_begin_confirm(e, on_done_ref, default_yes, false);
}

// See ed_begin_prompt_native.
void ed_begin_confirm_native(EditorState *e, StrView message, bool default_yes, EditorConfirmCallback on_done,
                             bool danger) {
    ed_begin_confirm_native_2(e, message, default_yes, on_done, danger);
}

void ed_begin_confirm_native_2(EditorState *e, StrView message, bool default_yes, EditorConfirmCallback on_done,
                               bool danger) {
    str_set(&e->confirm_message_, message);
    edh_replace_confirm_callback(&e->confirm_native_callback_, on_done);
    editor_overlay_begin_confirm(e, 0, default_yes, danger);
}

void ed_begin_select(EditorState *e, StrView title, const StrList *items, int on_done_ref, int on_key_ref) {
    str_set(&e->select_title_, title);
    ed_strlist_copy(&e->select_items_, items);
    editor_overlay_begin_select(e, on_done_ref, on_key_ref);
}

void ed_begin_preview(EditorState *e, StrView title, StrView text) {
    // A fresh box inherits nothing from the last one: SetPreviewAction
    // is an opt-in the caller makes right after this, and a stale key
    // from a previous box would otherwise still fire here.
    if (e->preview_action_ref_ != 0 && e->lua_) lua_env_unref(e->lua_, e->preview_action_ref_);
    e->preview_action_key_ = 0;
    str_clear(&e->preview_action_hint_);
    e->preview_action_ref_ = 0;
    e->overlay_previous_mode_ = e->mode_;
    str_set(&e->preview_title_, title);
    str_set(&e->preview_text_, text);
    e->mode_ = EDITOR_MODE_PREVIEW;
}

static void hover_spans_clear(EditorState *e) {
    for (size_t i = 0; i < intmap_len(&e->hover_spans_); i++) {
        PickerHlSpanList *l = *(PickerHlSpanList **)intmap_value_at(&e->hover_spans_, i);
        editor_picker_span_list_free(l);
        free(l);
    }
    intmap_clear(&e->hover_spans_);
}

void ed_show_hover(EditorState *e, StrView title, StrView text, bool sticky, const PickerHlSpanList *spans, int width,
                   int formatted_width, int reflow_ref) {
    if (e->hover_reflow_ref_ != 0 && e->lua_) lua_env_unref(e->lua_, e->hover_reflow_ref_);
    e->hover_reflow_ref_ = reflow_ref;
    e->hover_open_ = true;
    // `title`/`text` may view the fields they are copied into: copy first.
    Str title_copy = str_from(title);
    Str text_copy = str_from(text);
    str_set(&e->hover_title_, str_view(&title_copy));
    if (e->mode_ == EDITOR_MODE_HOVER_FOCUS && !sv_eq(str_view(&e->hover_text_), str_view(&text_copy))) {
        // Resizing reflows paragraphs, so a selection's old coordinates no
        // longer describe the same text. Keep focus but start at the top.
        e->hover_focus_row_ = e->hover_focus_col_ = e->hover_focus_scroll_ = 0;
        e->hover_focus_selecting_ = false;
    }
    str_set(&e->hover_text_, str_view(&text_copy));
    str_free(&title_copy);
    str_free(&text_copy);
    e->hover_width_ = width;
    e->hover_formatted_width_ = formatted_width;
    hover_spans_clear(e);
    for (size_t i = 0; spans && i < spans->len; i++) {
        const PickerHlSpan *span = &spans->items[i];
        bool added = false;
        PickerHlSpanList **slot =
            (PickerHlSpanList **)intmap_put(&e->hover_spans_, (uint64_t)(int64_t)span->row, &added);
        if (added) *slot = (PickerHlSpanList *)calloc(1, sizeof **slot);
        PickerHlSpan copy;
        editor_picker_span_init(&copy);
        editor_picker_span_copy(&copy, span);
        array_push(*slot, copy);
    }
    e->hover_sticky_ = sticky;
    e->hover_anchor_pos_ = ed_cursor(e);
}

void ed_close_hover(EditorState *e) {
    e->hover_open_ = false;
    if (e->hover_reflow_ref_ != 0 && e->lua_) lua_env_unref(e->lua_, e->hover_reflow_ref_);
    e->hover_reflow_ref_ = 0;
}

void ed_set_hover_visible_rows(EditorState *e, int rows) {
    e->hover_visible_rows_ = imax(1, rows);
    const int total = 1 + count_newlines(&e->hover_text_);
    e->hover_focus_scroll_ = iclamp(e->hover_focus_scroll_, 0, imax(0, total - e->hover_visible_rows_));
    if (e->hover_focus_row_ < e->hover_focus_scroll_) e->hover_focus_scroll_ = e->hover_focus_row_;
    if (e->hover_focus_row_ >= e->hover_focus_scroll_ + e->hover_visible_rows_)
        e->hover_focus_scroll_ = e->hover_focus_row_ - e->hover_visible_rows_ + 1;
}

void ed_maybe_dismiss_hover(EditorState *e) {
    if (!e->hover_open_) return;
    // While focused (Mode::HoverFocus), the real cursor never moves and
    // Escape is HandleHoverFocusInput's job (cancel selection, then leave
    // focus) -- this must not also see that same Escape and race it into
    // slamming hover_open_ shut a frame early, collapsing "Escape then
    // Escape" into a single press. HandleHoverFocusInput's own exit path
    // returns mode_ to Normal without moving the cursor, so the very next
    // frame's check below (mode_ == Normal, no fresh Escape yet) leaves
    // hover_open_ alone -- exactly the "one more Escape to actually close
    // it" behavior Mode::HoverFocus's doc comment describes.
    if (e->mode_ == EDITOR_MODE_HOVER_FOCUS) return;
    // A sticky popup (ShowHover's `sticky`, i.e. the LSP parameter hint)
    // is *meant* to be read while typing, so neither Insert mode nor the
    // cursor advancing a column may close it -- both are what the user is
    // doing when they want it most. Escape still does, and so does any
    // mode that isn't one of the two you type in; leaving the call itself
    // is not something the editor can see, so it stays the job of the
    // Lua driver that opened the popup (kBuiltinLsp's auto-trigger calls
    // mep.hover_close as soon as the cursor is no longer between a
    // call's parentheses).
    if (e->hover_sticky_) {
        if (gfx_is_key_pressed(GFX_KEY_ESCAPE) || (e->mode_ != EDITOR_MODE_NORMAL && e->mode_ != EDITOR_MODE_INSERT)) {
            ed_close_hover(e);
        }
        return;
    }
    if (e->mode_ != EDITOR_MODE_NORMAL || gfx_is_key_pressed(GFX_KEY_ESCAPE)) {
        ed_close_hover(e);
        return;
    }
    CursorPos cur = ed_cursor(e);
    if (cur.row != e->hover_anchor_pos_.row || cur.col != e->hover_anchor_pos_.col) ed_close_hover(e);
}

void ed_enter_hover_focus(EditorState *e) {
    if (e->hover_open_) editor_overlay_hover_enter(e);
}

static void hover_focus_yank(void *opaque, StrView text, bool linewise) {
    EditorState *e = (EditorState *)opaque;
    Register *target = ed_register_for(e, 0);
    str_set(&target->text, text);
    target->linewise = linewise;
    target->blockwise = false;
    editor_register_copy(register_slot(e, '0'), target);
    ed_sync_unnamed_to_system_clipboard(e);
    ed_set_status_message(e, SV_LIT("Yanked from hover doc"));
}

static void hover_focus_leave(void *opaque, bool close) {
    EditorState *e = (EditorState *)opaque;
    ed_restore_from_overlay(e);
    if (close) ed_close_hover(e);
}

void ed_handle_hover_focus_input(EditorState *e) {
    const OverlayHoverKeys keys = {gfx_is_key_pressed(GFX_KEY_ESCAPE), pressed_or_repeat(GFX_KEY_DOWN),
                                   pressed_or_repeat(GFX_KEY_UP), pressed_or_repeat(GFX_KEY_LEFT),
                                   pressed_or_repeat(GFX_KEY_RIGHT)};
    static const OverlayHoverOps ops = {next_char_pressed, hover_focus_yank, hover_focus_leave};
    editor_overlay_hover_input(e, str_view(&e->hover_text_), keys, &ops, e);
}

void ed_restore_from_overlay(EditorState *e) {
    editor_overlay_restore(e);
    ed_clamp_cursor(e);
}

void ed_handle_prompt_input(EditorState *e) {
    // Same gfx::GetKeyPressed()-vs-gfx::IsKeyPressed() reasoning as
    // HandleCommandInput -- the nav/edit keys are drained from the key queue
    // (not read via IsKeyPressed) so a keydown+keyup inside one slow
    // software-rendered frame isn't silently swallowed.
    bool escape = false, enter = false, backspace = false;
    bool left = false, right = false, home = false, end = false, del = false;
    bool paste = false, clear_to_start = false;
    // Paste: Cmd+V (macOS) / Ctrl+V / Ctrl+Shift+V / Shift+Insert. The
    // backends send no character event while Cmd/Ctrl is held, so the V
    // itself never lands in the text.
    const bool ctrl_or_cmd = gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL) ||
                             gfx_is_key_down(GFX_KEY_LEFT_SUPER) || gfx_is_key_down(GFX_KEY_RIGHT_SUPER);
    const bool shift_down = shift_key_down();
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) escape = true;
        else if (key == GFX_KEY_ENTER) enter = true;
        else if (key == GFX_KEY_BACKSPACE) backspace = true;
        else if (key == GFX_KEY_LEFT) left = true;
        else if (key == GFX_KEY_RIGHT) right = true;
        else if (key == GFX_KEY_HOME) home = true;
        else if (key == GFX_KEY_END) end = true;
        else if (key == GFX_KEY_DELETE) del = true;
        else if (key == GFX_KEY_V && ctrl_or_cmd) paste = true;
        else if (key == GFX_KEY_INSERT && shift_down) paste = true;
        else if (key == GFX_KEY_U && ctrl_or_cmd) clear_to_start = true;
    }
    const OverlayDecision decision = editor_overlay_decide(escape, enter);
    if (decision == OVERLAY_CANCEL) {
        int ref = e->prompt_callback_ref_;
        // cancel: never invoked, matches the Lua path's own on_done() case
        edh_replace_prompt_callback(&e->prompt_native_callback_, (EditorPromptCallback){0});
        ed_restore_from_overlay(e);
        if (ref != 0 && e->lua_) {
            lua_env_call_ref(e->lua_, ref);  // no args -> nil, matches vim.ui.input's cancel behavior
            lua_env_unref(e->lua_, ref);
        }
        return;
    }
    if (decision == OVERLAY_ACCEPT) {
        int ref = e->prompt_callback_ref_;
        Str text = str_from(str_view(&e->prompt_input_));
        const EditorPromptCallback native_cb = e->prompt_native_callback_;
        e->prompt_native_callback_ = (EditorPromptCallback){0};
        ed_restore_from_overlay(e);
        if (native_cb.fn) {
            native_cb.fn(native_cb.ctx, str_view(&text));
        } else if (ref != 0 && e->lua_) {
            lua_env_call_ref_with_string(e->lua_, ref, str_view(&text));
            lua_env_unref(e->lua_, ref);
        }
        // ScopedEditorCallback owned(native_cb): released on scope exit.
        if (native_cb.ctx_free) native_cb.ctx_free(native_cb.ctx);
        str_free(&text);
        return;
    }
    const OverlayPromptKeys keys = {
        left || gfx_is_key_pressed_repeat(GFX_KEY_LEFT),
        right || gfx_is_key_pressed_repeat(GFX_KEY_RIGHT),
        home,
        end,
        backspace || gfx_is_key_pressed_repeat(GFX_KEY_BACKSPACE),
        del || gfx_is_key_pressed_repeat(GFX_KEY_DELETE),
        clear_to_start,
    };
    Str clipboard = STR_INIT;
    if (paste) {
        size_t len = 0;
        char *raw = gfx_get_clipboard_text(&len);
        if (raw) str_set(&clipboard, sv_make(raw, len));
        free(raw);
    }
    editor_overlay_prompt_edit(&e->prompt_input_, &e->prompt_cursor_, keys, str_view(&clipboard));
    str_free(&clipboard);
    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed())
        editor_overlay_prompt_type(&e->prompt_input_, &e->prompt_cursor_, cp);
}

void ed_handle_confirm_input(EditorState *e) {
    bool escape = false, enter = false;
    int cp = 0;
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) escape = true;
        else if (key == GFX_KEY_ENTER) enter = true;
    }
    cp = gfx_get_char_pressed();
    while (cp > 0) {
        if (cp == 'y' || cp == 'Y' || cp == 'n' || cp == 'N') break;
        cp = gfx_get_char_pressed();
    }
    const OverlayDecision decision = editor_overlay_confirm(escape, enter, e->confirm_default_yes_, cp);
    if (decision == OVERLAY_PENDING) return;
    const bool result = decision == OVERLAY_ACCEPT;
    int ref = e->confirm_callback_ref_;
    const EditorConfirmCallback native_cb = e->confirm_native_callback_;
    e->confirm_native_callback_ = (EditorConfirmCallback){0};
    ed_restore_from_overlay(e);
    if (native_cb.fn) {
        native_cb.fn(native_cb.ctx, result);
    } else if (ref != 0 && e->lua_) {
        lua_env_call_ref_with_bool(e->lua_, ref, result);
        lua_env_unref(e->lua_, ref);
    }
    // ScopedEditorCallback owned(native_cb): released on scope exit.
    if (native_cb.ctx_free) native_cb.ctx_free(native_cb.ctx);
}

static size_t select_count(void *context) { return ((EditorState *)context)->select_items_.len; }
static bool select_key(void *context, int ref, char key, int index) {
    EditorState *e = (EditorState *)context;
    return e->lua_ && lua_env_call_ref_with_string_int_for_bool(e->lua_, ref, sv_make(&key, 1), index);
}

void ed_handle_select_input(EditorState *e) {
    bool escape = false, enter = false;
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) escape = true;
        else if (key == GFX_KEY_ENTER) enter = true;
    }
    const bool ctrl = ctrl_down();
    const OverlaySelectKeys keys = {escape,
                                    enter,
                                    ctrl && pressed_or_repeat(GFX_KEY_N),
                                    ctrl && pressed_or_repeat(GFX_KEY_P),
                                    pressed_or_repeat(GFX_KEY_DOWN),
                                    pressed_or_repeat(GFX_KEY_UP)};
    static const OverlaySelectOps ops = {select_count, next_char_pressed, select_key};
    const OverlayDecision decision = editor_overlay_select(e, keys, &ops, e);
    if (decision == OVERLAY_PENDING) return;
    const int ref = e->select_callback_ref_;
    const int key_ref = e->select_on_key_ref_;
    e->select_on_key_ref_ = 0;
    const int index = e->select_index_ + 1;
    ed_restore_from_overlay(e);
    if (e->lua_) {
        if (decision == OVERLAY_ACCEPT) lua_env_call_ref_with_int(e->lua_, ref, index);
        else if (decision == OVERLAY_CANCEL) lua_env_call_ref(e->lua_, ref);
        lua_env_unref(e->lua_, ref);
        if (key_ref) lua_env_unref(e->lua_, key_ref);
    }
    if (decision == OVERLAY_HANDLED)
        while (gfx_get_char_pressed() > 0) {
        }
}

// Preview is purely informational -- no on_done callback to invoke, no
// text/selection to edit, so unlike the three overlays above there's
// nothing to decide: any key (Escape included, but not special-cased)
// or a click just acknowledges and closes it.
void ed_handle_preview_input(EditorState *e) {
    bool dismiss = false;
    while (gfx_get_key_pressed() != GFX_KEY_NONE) dismiss = true;
    const OverlayPreviewAction decision =
        editor_overlay_preview(e, dismiss || gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT),
                               e->whichkey_bindings_.len != 0, next_char_pressed, NULL);
    if (decision == OVERLAY_PREVIEW_KEEP) return;
    // This box's own key: it still closes -- whatever the action opens
    // wants the screen -- but runs the action on the way out rather than
    // merely being swallowed as a dismissal.
    if (decision == OVERLAY_PREVIEW_ACTION) {
        const int ref = e->preview_action_ref_;
        e->preview_action_key_ = 0;
        str_clear(&e->preview_action_hint_);
        e->preview_action_ref_ = 0;
        ed_restore_from_overlay(e);
        if (ref != 0) {
            ed_call_lua_ref(e, ref);
            if (e->lua_) lua_env_unref(e->lua_, ref);
        }
        return;
    }
    // The leader key doesn't just close the box, it starts the leader
    // sequence it begins -- so <leader>xx typed over a preview runs xx
    // rather than feeding `x` `x` to Normal mode after the box is gone,
    // and a binding that opened the box can see (PreviewClosedByLeader)
    // that it's being asked to toggle off, not on.
    if (e->preview_action_ref_ != 0 && e->lua_) lua_env_unref(e->lua_, e->preview_action_ref_);
    e->preview_action_key_ = 0;
    str_clear(&e->preview_action_hint_);
    e->preview_action_ref_ = 0;
    if (decision == OVERLAY_PREVIEW_LEADER) {
        str_set(&e->preview_closed_by_leader_, str_view(&e->preview_title_));
        ed_restore_from_overlay(e);
        ed_trigger_which_key(e);
        return;
    }
    ed_restore_from_overlay(e);
}

void ed_update_preview(EditorState *e, StrView text) {
    if (e->mode_ != EDITOR_MODE_PREVIEW) return;
    str_set(&e->preview_text_, text);
}

void ed_set_preview_action(EditorState *e, int key_cp, StrView hint, int on_action_ref) {
    if (e->preview_action_ref_ != 0 && e->lua_) lua_env_unref(e->lua_, e->preview_action_ref_);
    e->preview_action_key_ = key_cp;
    str_set(&e->preview_action_hint_, hint);
    e->preview_action_ref_ = on_action_ref;
}

void ed_close_preview(EditorState *e) {
    if (e->mode_ == EDITOR_MODE_PREVIEW) ed_restore_from_overlay(e);
}

void ed_close_org_block_settings(EditorState *e) { editor_org_settings_close(e, ed_org_settings_host()); }

void ed_end_settings_panel_session(EditorState *e) { editor_org_settings_end_panel_session(e, ed_org_settings_host()); }

// The popup's rows (EditorSettingRow; OrgBlockSettingRow in the old C++).
// The C++ moved each spec out of the by-value vector; here the rows are
// borrowed, so they are copied.
static void setting_rows_to_c(const EditorSettingRowList *rows, EditorSettingRowList *out) {
    for (size_t i = 0; rows && i < rows->len; i++) {
        const EditorSettingRow *row = &rows->items[i];
        EditorSettingRow *c = editor_setting_rows_push(out);
        org_header_arg_spec_free(&c->spec);
        org_header_arg_spec_copy(&c->spec, &row->spec);
        str_set(&c->value, str_view(&row->value));
        c->row = row->row;
    }
}

EditorSettingRowList ed_org_settings_rows(EditorState *e) {
    EditorSettingRowList out = ARRAY_INIT;
    for (size_t i = 0; i < e->org_settings_rows_.len; i++) {
        EditorSettingRow *row = editor_setting_rows_push(&out);
        editor_setting_row_free(row);
        editor_setting_row_copy(row, &e->org_settings_rows_.items[i]);
    }
    return out;
}

void ed_set_org_settings_rows(EditorState *e, const EditorSettingRowList *rows) {
    if (rows == &e->org_settings_rows_) return;
    editor_setting_rows_clear(&e->org_settings_rows_);
    setting_rows_to_c(rows, &e->org_settings_rows_);
}

void ed_begin_settings_panel(EditorState *e, const EditorSettingRowList *rows, StrView title, int on_change_ref) {
    EditorSettingRowList list = ARRAY_INIT;
    setting_rows_to_c(rows, &list);
    editor_org_settings_begin_panel(e, ed_org_settings_host(), &list, title, on_change_ref);
    editor_setting_rows_free(&list);  // (left empty when taken)
}

static int settings_count(void *context) { return (int)((EditorState *)context)->org_settings_rows_.len; }

static void settings_row(void *context, int index, OverlaySettingRow *out) {
    const OrgDocHeaderArgSpec *spec = &((EditorState *)context)->org_settings_rows_.items[index].spec;
    switch (spec->kind) {
        case ORG_HEADER_ARG_CHOICE: out->kind = OVERLAY_SETTING_CHOICE; break;
        case ORG_HEADER_ARG_NUMBER: out->kind = OVERLAY_SETTING_NUMBER; break;
        case ORG_HEADER_ARG_TEXT: out->kind = OVERLAY_SETTING_TEXT; break;
        case ORG_HEADER_ARG_SWITCH: out->kind = OVERLAY_SETTING_SWITCH; break;
    }
    out->wide = spec->kind == ORG_HEADER_ARG_TEXT && spec->wide_text;
    out->allow_custom = spec->allow_custom;
}

static void settings_action(void *context, OverlaySettingsAction action, int argument) {
    EditorState *e = (EditorState *)context;
    switch (action) {
        case OVERLAY_SETTINGS_CLOSE:
            ed_end_settings_panel_session(e);
            ed_restore_from_overlay(e);
            return;
        case OVERLAY_SETTINGS_SELECT: ed_org_settings_select(e, e->org_settings_index_, true); return;
        case OVERLAY_SETTINGS_CLEAR: ed_org_settings_apply(e, e->org_settings_index_, SV_LIT("")); return;
        case OVERLAY_SETTINGS_COMMIT: ed_org_settings_commit_edit(e); return;
        case OVERLAY_SETTINGS_LIST_CLOSE: ed_org_settings_list_close(e, argument != 0); return;
        case OVERLAY_SETTINGS_LIST_CLAMP: ed_org_settings_list_clamp_to_filter(e); return;
        case OVERLAY_SETTINGS_LIST_STEP: ed_org_settings_list_step(e, argument); return;
        case OVERLAY_SETTINGS_STAGE:
        case OVERLAY_SETTINGS_APPLY: break;
    }
    const int index = e->org_settings_index_;
    if (index < 0 || (size_t)index >= e->org_settings_rows_.len) return;
    const EditorSettingRow *row = &e->org_settings_rows_.items[index];
    const bool staged = action == OVERLAY_SETTINGS_STAGE;
    Str current = str_from(staged ? str_view(&e->org_settings_pending_) : str_view(&row->value));
    Str next = STR_INIT;
    if (row->spec.kind == ORG_HEADER_ARG_NUMBER) {
        org_step_header_arg_number(&row->spec, str_view(&current), argument, &next);
    } else {
        const StrList *choices = &row->spec.choices;
        if (choices->len == 0) {
            str_free(&current);
            return;
        }
        size_t found = choices->len;
        for (size_t i = 0; i < choices->len; i++) {
            if (sv_eq(str_view(&choices->items[i]), str_view(&current))) {
                found = i;
                break;
            }
        }
        const int previous = found == choices->len ? 0 : (int)found;
        const int choice = editor_overlay_choice_step(previous, (int)choices->len, argument);
        str_set(&next, str_view(&choices->items[(size_t)choice]));
    }
    str_free(&current);
    if (staged) {
        str_set(&e->org_settings_pending_, str_view(&next));
        e->org_settings_pending_cursor_ = next.len;
    } else {
        ed_org_settings_apply(e, index, str_view(&next));
    }
    str_free(&next);
}

static size_t settings_wide_count(void *context) { return ((EditorState *)context)->org_settings_wide_lines_.len; }

static void settings_wide_span(void *context, size_t i, size_t *start, size_t *len) {
    const EdSizePair *span = &((EditorState *)context)->org_settings_wide_lines_.items[i];
    *start = span->first;
    *len = span->second;
}

// The popup's held keys repeat on a timer of their own rather than on the
// OS's repeat events: those arrive as one "repeated this frame" flag per
// key, so at a low frame rate (the CPU renderer at 4K) most of a fast
// repeat rate was lost and Backspace/the arrows crawled. Here a held key
// steps once when pressed, then after the repeat delay at the repeat
// rate (the OS's, or `:set caretdelay`/`caretrate` -- the same pacing as
// a held motion key in a buffer), and every step that fell due since the
// last frame is taken, so the rate holds whatever the frame rate.
// Typed characters need none of this: the OS's repeats queue as chars.
enum { SETTINGS_REPEAT_KEYS = 8, SETTINGS_REPEAT_MAX_STEPS = 16 };

typedef struct SettingsKeyRepeat {
    double down_since;  // < 0: not held
    double next;        // when the next repeat step is due
} SettingsKeyRepeat;

static const GfxKey kSettingsRepeatKeys[SETTINGS_REPEAT_KEYS] = {
    GFX_KEY_BACKSPACE, GFX_KEY_DELETE, GFX_KEY_LEFT, GFX_KEY_RIGHT, GFX_KEY_UP, GFX_KEY_DOWN, GFX_KEY_N, GFX_KEY_P,
};
static SettingsKeyRepeat g_settings_repeat[SETTINGS_REPEAT_KEYS] = {
    {-1.0, 0.0}, {-1.0, 0.0}, {-1.0, 0.0}, {-1.0, 0.0}, {-1.0, 0.0}, {-1.0, 0.0}, {-1.0, 0.0}, {-1.0, 0.0},
};

// How many times key `i` acts this frame: its press, plus the repeat
// steps due by `now`.
static int settings_key_steps(int i, bool pressed, double now, double delay, double interval) {
    SettingsKeyRepeat *r = &g_settings_repeat[i];
    int steps = 0;
    if (pressed) {
        steps = 1;
        r->down_since = now;
        r->next = now + delay;
    }
    if (!gfx_is_key_down(kSettingsRepeatKeys[i])) {
        r->down_since = -1.0;
        return steps;
    }
    if (r->down_since < 0.0) return steps;  // held since before the popup took the keys
    while (now >= r->next && steps < SETTINGS_REPEAT_MAX_STEPS) {
        steps++;
        r->next += interval;
    }
    if (now >= r->next) r->next = now + interval;  // a stalled frame resyncs rather than bursting on
    return steps;
}

void ed_handle_org_block_settings_input(EditorState *e) {
    bool pressed[SETTINGS_REPEAT_KEYS] = {false};
    bool escape = false, enter = false, home = false, end = false;
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) escape = true;
        else if (key == GFX_KEY_ENTER) enter = true;
        else if (key == GFX_KEY_HOME) home = true;
        else if (key == GFX_KEY_END) end = true;
        for (int i = 0; i < SETTINGS_REPEAT_KEYS; i++)
            if (key == kSettingsRepeatKeys[i]) pressed[i] = true;
    }
    double delay = 0.0, interval = 0.0;
    editor_normal_caret_repeat(e, &delay, &interval);
    const double now = gfx_get_time();
    const bool ctrl = ctrl_down();
    int steps[SETTINGS_REPEAT_KEYS];
    int passes = 1;
    for (int i = 0; i < SETTINGS_REPEAT_KEYS; i++) {
        steps[i] = settings_key_steps(i, pressed[i], now, delay, interval);
        // N and P act only as Ctrl-N/Ctrl-P; bare, they are typed letters.
        const bool ctrl_key = kSettingsRepeatKeys[i] == GFX_KEY_N || kSettingsRepeatKeys[i] == GFX_KEY_P;
        if (ctrl_key && !ctrl) steps[i] = 0;
        if (steps[i] > passes) passes = steps[i];
    }
    static const OverlaySettingsOps ops = {
        settings_count, settings_row, next_char_pressed, settings_action, settings_wide_count, settings_wide_span,
    };
    // One pass per step: the first takes Escape/Enter/Home/End and every
    // typed character; the rest repeat only the keys still stepping.
    for (int pass = 0; pass < passes; pass++) {
        OverlaySettingsKeys keys = {0};
        if (pass == 0) {
            keys.escape = escape;
            keys.enter = enter;
            keys.edit.home = home;
            keys.edit.end = end;
        }
        keys.edit.backspace = steps[0] > pass;
        keys.edit.del = steps[1] > pass;
        keys.edit.left = steps[2] > pass;
        keys.edit.right = steps[3] > pass;
        keys.up = steps[4] > pass;
        keys.down = steps[5] > pass;
        keys.ctrl_next = steps[6] > pass;
        keys.ctrl_previous = steps[7] > pass;
        editor_overlay_settings(e, &e->org_settings_pending_, &e->org_settings_list_filter_, keys, &ops, e);
        // A step closed the popup or left it (Escape, Enter on a row that
        // runs something): the rest of the steps are not its to take.
        if (e->mode_ != EDITOR_MODE_ORG_BLOCK_SETTINGS) break;
    }
}

// --- Decorations -----------------------------------------------------------

int ed_create_namespace(EditorState *e, StrView name) {
    const int *found = (const int *)strmap_get(&e->namespace_ids_, name);
    if (found) return *found;
    int id = e->next_namespace_id_++;
    *(int *)strmap_put(&e->namespace_ids_, name, NULL) = id;
    return id;
}

void ed_clear_namespace(EditorState *e, int ns) { editor_decorations_remove(&ed_buf(e)->decorations, ns); }

int ed_add_decoration(EditorState *e, int ns, Decoration deco) {
    const int id = editor_buffer_add_decoration(ed_buf(e), ns, &deco);
    editor_decoration_free(&deco);  // (the by-value parameter's destructor; left empty when taken)
    return id;
}

const IntMap *ed_current_buffer_decorations(EditorState *e) { return &ed_buf(e)->decorations; }

// Buffer-by-id variants (Part VI Phase 27): terminal/Run/REPL output
// streams into a background buffer that isn't necessarily the active
// pane's, so it needs to add decorations (ANSI-color spans) without
// going through Buf()/the active pane the same way SetBufferLinesForLua
// needed to for the lines themselves.
void ed_clear_namespace_in_buffer(EditorState *e, int buffer_id, int ns) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return;
    editor_decorations_remove(&ed_buffer_at(e, (size_t)buffer_id)->decorations, ns);
}

int ed_add_decoration_to_buffer(EditorState *e, int buffer_id, int ns, Decoration deco) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) {
        editor_decoration_free(&deco);
        return 0;
    }
    const int id = editor_buffer_add_decoration(ed_buffer_at(e, (size_t)buffer_id), ns, &deco);
    editor_decoration_free(&deco);
    return id;
}

// --- Sidebar/panel widget ------------------------------------------------

SidebarInstance *ed_find_sidebar_mut(EditorState *e, int id) {
    for (size_t i = 0; i < e->sidebars_.len; i++) {
        if (e->sidebars_.items[i].id == id) return &e->sidebars_.items[i];
    }
    return NULL;
}

const SidebarInstance *ed_find_sidebar(EditorState *e, int id) {
    for (size_t i = 0; i < e->sidebars_.len; i++) {
        if (e->sidebars_.items[i].id == id) return &e->sidebars_.items[i];
    }
    return NULL;
}

void ed_set_sidebar_on_key(EditorState *e, int id, int lua_ref) {
    SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (sb) sb->on_key_ref = lua_ref;
}

void ed_set_sidebar_help(EditorState *e, int id, const EdStrPairList *keys) {
    SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (!sb || &sb->help_keys == keys) return;
    EdStrPairList copy = ARRAY_INIT;
    for (size_t i = 0; keys && i < keys->len; i++) {
        EdStrPair pair;
        ed_str_pair_init(&pair);
        ed_str_pair_copy(&pair, &keys->items[i]);
        array_push(&copy, pair);
    }
    ed_str_pair_list_free(&sb->help_keys);
    sb->help_keys = copy;
}

static int flatten_sidebar_count(EditorState *e, int id) {
    SidebarLineList lines = ed_flatten_sidebar(e, id);
    const int n = (int)lines.len;
    sidebar_line_list_free(&lines);
    return n;
}

void ed_toggle_sidebar_help(EditorState *e, int id) {
    SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (!sb) return;
    const bool pane_hosted =
        e->mode_ == EDITOR_MODE_SIDEBAR_PANE && ed_sidebar_id_for_pane_buffer(e, ed_cur_pane(e)->buffer_id) == id;
    int *cursor = pane_hosted ? &e->sidebar_pane_cursor_ : &e->sidebar_cursor_;
    e->pending_g_ = false;
    if (!sb->help_open) {
        sb->help_saved_cursor = *cursor;
        sb->help_saved_scroll = sb->scroll_offset;
        sb->help_open = true;
        *cursor = 0;
        sb->scroll_offset = 0;
    } else {
        sb->help_open = false;
        const int max_idx = imax(0, flatten_sidebar_count(e, id) - 1);
        *cursor = iclamp(sb->help_saved_cursor, 0, max_idx);
        sb->scroll_offset = sb->help_saved_scroll;
    }
    // The cursor row's identity changed under the popout preview without
    // the cursor itself necessarily moving -- make it re-ask.
    if (id == e->sidebar_popout_id_) e->sidebar_popout_preview_dirty_ = true;
}

void ed_set_sidebar_on_preview(EditorState *e, int id, int lua_ref) {
    SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (sb) sb->on_preview_ref = lua_ref;
}

void ed_set_sidebar_tabs(EditorState *e, int id, const StrList *tabs, int active) {
    SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (!sb) return;
    if (&sb->tabs != tabs) {
        StrList copy = STRLIST_INIT;
        ed_strlist_copy(&copy, tabs);
        strlist_free(&sb->tabs);
        sb->tabs = copy;
    }
    sb->active_tab = editor_sidebar_tab_index(active, (int)sb->tabs.len, false);
}

void ed_set_sidebar_on_tab(EditorState *e, int id, int lua_ref) {
    SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (sb) sb->on_tab_ref = lua_ref;
}

void ed_select_sidebar_tab(EditorState *e, int id, int index) {
    SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (!sb || sb->tabs.len == 0) return;
    sb->active_tab = editor_sidebar_tab_index(index, (int)sb->tabs.len, true);
    sb->scroll_offset = 0;
    const bool pane_hosted =
        e->mode_ == EDITOR_MODE_SIDEBAR_PANE && ed_sidebar_id_for_pane_buffer(e, ed_cur_pane(e)->buffer_id) == id;
    editor_sidebar_tab_reset(e, id, pane_hosted);
    // (editor_sidebar_tab_reset does not touch sidebars_, so `sb` is still valid.)
    if (sb->on_tab_ref != 0 && e->lua_) lua_env_call_ref_with_int(e->lua_, sb->on_tab_ref, sb->active_tab + 1);
}

int ed_sidebar_active_tab(EditorState *e, int id) {
    const SidebarInstance *sb = ed_find_sidebar(e, id);
    return sb ? sb->active_tab : 0;
}

// --- Sidebar popout (mod1+m) ---------------------------------------------

void ed_open_sidebar_popout(EditorState *e, int id) {
    // Only the focused sidebar can be popped out: the popout reuses the
    // focused sidebar's own cursor/input path wholesale (see the header
    // comment), so popping out an unfocused one would show a float that
    // no key reaches.
    if (e->mode_ != EDITOR_MODE_SIDEBAR || id == 0 || id != e->focused_sidebar_id_) return;
    const SidebarInstance *sb = ed_find_sidebar(e, id);
    if (!sb || !sb->open) return;
    if (e->sidebar_popout_id_ != id) {
        // A stale preview from an earlier popout (a different sidebar, or
        // this one before it was collapsed) must never flash up for a
        // frame before RefreshSidebarPopoutPreview's own callback replaces
        // it -- start from an empty column each time.
        const PickerHlSpanList no_spans = ARRAY_INIT;
        ed_set_sidebar_popout_preview(e, SV_LIT(""), &no_spans, SV_LIT(""), -1);
        str_clear(&e->sidebar_popout_preview_key_);
    }
    e->sidebar_popout_id_ = id;
    e->sidebar_popout_preview_dirty_ = true;
}

void ed_close_sidebar_popout(EditorState *e) {
    const int id = e->sidebar_popout_id_;
    e->sidebar_popout_id_ = 0;
    str_clear(&e->sidebar_popout_preview_key_);
    e->sidebar_popout_preview_dirty_ = false;
    const PickerHlSpanList no_spans = ARRAY_INIT;
    ed_set_sidebar_popout_preview(e, SV_LIT(""), &no_spans, SV_LIT(""), -1);
    // A popout-only sidebar has no docked panel to collapse back into.
    const SidebarInstance *sb = ed_find_sidebar(e, id);
    if (sb && sb->popout_only) ed_close_sidebar(e, id);
}

void ed_open_sidebar_popout_only(EditorState *e, int id) {
    SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (!sb) return;
    const bool docked = sb->open && !sb->popout_only;
    ed_open_sidebar(e, id, true);
    // (OpenSidebar does not add or remove sidebars, so `sb` is still valid.)
    sb->popout_only = !docked;
    ed_open_sidebar_popout(e, id);
}

void ed_toggle_sidebar_popout(EditorState *e, int id) {
    if (id == 0) id = e->focused_sidebar_id_;
    if (ed_sidebar_popout_active(e) && e->sidebar_popout_id_ == id) {
        ed_close_sidebar_popout(e);
    } else {
        ed_open_sidebar_popout(e, id);
    }
}

void ed_refresh_sidebar_popout_preview(EditorState *e) {
    if (!ed_sidebar_popout_active(e)) {
        // Focus left the popped-out sidebar by some route that doesn't go
        // through CloseSidebarPopout (mod1+hjkl into the panes, a widget's
        // on_click opening a file, ...): forget the popout entirely so
        // refocusing the sidebar later comes back docked, not still
        // zoomed -- and so a later mod1+m opens fresh rather than toggling
        // a phantom popout closed.
        if (e->sidebar_popout_id_ != 0) ed_close_sidebar_popout(e);
        return;
    }
    const SidebarInstance *sb = ed_find_sidebar(e, e->sidebar_popout_id_);
    if (!sb) return;
    // Row identity, not just the widget id: two section headers both
    // resolve to "" as a widget id, and a header row must still tell the
    // source "nothing is under the cursor now" once, so it can clear a
    // previous widget's preview.
    SidebarLineList lines = ed_flatten_sidebar(e, e->sidebar_popout_id_);
    Str key = STR_INIT;
    if (e->sidebar_cursor_ >= 0 && e->sidebar_cursor_ < (int)lines.len) {
        const SidebarLine *line = &lines.items[(size_t)e->sidebar_cursor_];
        if (line->kind == SIDEBAR_LINE_KIND_WIDGET) {
            Str widget = ed_sidebar_line_widget_id(e, e->sidebar_popout_id_, e->sidebar_cursor_);
            str_append_cstr(&key, "w:");
            str_append(&key, str_view(&widget));
            str_free(&widget);
        } else {
            str_appendf(&key, "h:%d", line->section_index);
        }
    }
    sidebar_line_list_free(&lines);
    if (!e->sidebar_popout_preview_dirty_ && sv_eq(str_view(&key), str_view(&e->sidebar_popout_preview_key_))) {
        str_free(&key);
        return;
    }
    e->sidebar_popout_preview_dirty_ = false;
    str_set(&e->sidebar_popout_preview_key_, str_view(&key));
    str_free(&key);
    if (sb->on_preview_ref == 0 || !e->lua_) return;
    Str widget_id = ed_sidebar_cursor_widget_id(e, e->sidebar_popout_id_);
    lua_env_call_ref_with_string(e->lua_, sb->on_preview_ref, str_view(&widget_id));
    str_free(&widget_id);
}

void ed_scroll_sidebar_popout_preview(EditorState *e, int delta) {
    int line_count = 1 + count_newlines(&e->sidebar_popout_preview_text_);
    int max_scroll = imax(0, line_count - 1);
    e->sidebar_popout_preview_scroll_ = iclamp(e->sidebar_popout_preview_scroll_ + delta, 0, max_scroll);
}

Str ed_sidebar_cursor_widget_id(EditorState *e, int id) {
    const SidebarInstance *sb = ed_find_sidebar(e, id);
    if (!sb) return str_from_cstr("");
    SidebarLineList lines = ed_flatten_sidebar(e, id);
    // Mode-aware: a pane-hosted view of this same sidebar (Mode::SidebarPane,
    // mep.sidebar_open_pane -- kBuiltinActivityBar's own mep.activity_todo_
    // open_pane, e.g.) keeps its own cursor (sidebar_pane_cursor_) entirely
    // separate from the docked one (sidebar_cursor_, HandleSidebarInput);
    // falling back to sidebar_cursor_ unconditionally here (as before this
    // mode check existed) meant every on_key_ref action that looks up "the
    // widget under the cursor" via mep.sidebar_cursor_widget_id (e.g.
    // mep_activity_todo_current, used by 'e'/'d'/'x'/'A'/'L'/reorder) would
    // silently act on whatever stale row the docked cursor last pointed to
    // instead of the row actually highlighted in the pane -- mouse clicks
    // there were never affected (ActivateSidebarLine's on_click_ref already
    // captures its own item directly), only keyboard actions were.
    int cursor = e->sidebar_cursor_;
    if (e->mode_ == EDITOR_MODE_SIDEBAR_PANE && ed_sidebar_id_for_pane_buffer(e, ed_cur_pane(e)->buffer_id) == id)
        cursor = e->sidebar_pane_cursor_;
    Str out = STR_INIT;
    if (cursor >= 0 && cursor < (int)lines.len) {
        const SidebarLine *line = &lines.items[(size_t)cursor];
        if (line->kind == SIDEBAR_LINE_KIND_WIDGET) {
            str_set(&out, str_view(&sb->sections.items[(size_t)line->section_index]
                                        .widgets.items[(size_t)line->widget_index]
                                        .id));
        }
    }
    sidebar_line_list_free(&lines);
    return out;
}

void ed_focus_sidebar_row(EditorState *e, int id, int line_index) {
    const SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (!sb || !sb->open) return;
    editor_sidebar_focus(e, id, 0);
    const int rows = flatten_sidebar_count(e, id);
    e->sidebar_cursor_ = iclamp(line_index, 0, imax(0, rows - 1));
}

// The stored widget behind flattened row `line_index` of sidebar `id`, or
// NULL (SidebarLineWidgetId / SidebarLineDragBufferId's shared walk).
static const SidebarStoredWidget *sidebar_line_widget(EditorState *e, int id, int line_index) {
    SidebarLineList lines = ed_flatten_sidebar(e, id);
    const SidebarStoredWidget *found = NULL;
    if (line_index >= 0 && line_index < (int)lines.len) {
        const SidebarLine *line = &lines.items[(size_t)line_index];
        if (line->kind == SIDEBAR_LINE_KIND_WIDGET) {
            for (size_t s = 0; s < e->sidebars_.len; s++) {
                const SidebarInstance *sb = &e->sidebars_.items[s];
                if (sb->id != id) continue;
                if (line->section_index < 0 || line->section_index >= (int)sb->sections.len) break;
                const SidebarStoredSection *section = &sb->sections.items[(size_t)line->section_index];
                if (line->widget_index < 0 || line->widget_index >= (int)section->widgets.len) break;
                found = &section->widgets.items[(size_t)line->widget_index];
                break;
            }
        }
    }
    sidebar_line_list_free(&lines);
    return found;
}

Str ed_sidebar_line_widget_id(EditorState *e, int id, int line_index) {
    const SidebarStoredWidget *widget = sidebar_line_widget(e, id, line_index);
    return widget ? str_from(str_view(&widget->id)) : str_from_cstr("");
}

int ed_sidebar_line_drag_buffer_id(EditorState *e, int id, int line_index) {
    const SidebarStoredWidget *widget = sidebar_line_widget(e, id, line_index);
    return widget ? widget->drag_buffer_id : -1;
}

void ed_set_sidebar_double_click_activate(EditorState *e, int id, bool enabled) {
    SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (sb) sb->activate_on_double_click = enabled;
}

bool ed_sidebar_activates_on_double_click(EditorState *e, int id) {
    const SidebarInstance *sb = ed_find_sidebar(e, id);
    return sb && sb->activate_on_double_click;
}

void ed_set_buffer_drag_resolver(EditorState *e, int buffer_id, int lua_ref) {
    if (lua_ref == 0) {
        intmap_remove(&e->buffer_drag_resolvers_, (uint64_t)(int64_t)buffer_id, NULL);
    } else {
        *(int *)intmap_put(&e->buffer_drag_resolvers_, (uint64_t)(int64_t)buffer_id, NULL) = lua_ref;
    }
}

bool ed_buffer_has_drag_resolver(EditorState *e, int buffer_id) {
    return intmap_has(&e->buffer_drag_resolvers_, (uint64_t)(int64_t)buffer_id);
}

Str ed_buffer_drag_path_for_row(EditorState *e, int buffer_id, int row) {
    const int *ref = (const int *)intmap_get(&e->buffer_drag_resolvers_, (uint64_t)(int64_t)buffer_id);
    if (!ref || !e->lua_) return str_from_cstr("");
    Str out = STR_INIT;
    if (!lua_env_call_ref_with_int_for_string(e->lua_, *ref, row, &out)) {
        str_free(&out);
        return str_from_cstr("");
    }
    return out;
}

void ed_activate_sidebar_line(EditorState *e, int id, int line_index) {
    SidebarLineList lines = ed_flatten_sidebar(e, id);
    if (line_index < 0 || line_index >= (int)lines.len) {
        sidebar_line_list_free(&lines);
        return;
    }
    const SidebarLine *line = &lines.items[(size_t)line_index];
    SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (!sb) {
        sidebar_line_list_free(&lines);
        return;
    }
    if (line->kind == SIDEBAR_LINE_KIND_SECTION_HEADER) {
        SidebarStoredSection *section = &sb->sections.items[(size_t)line->section_index];
        section->collapsed = !section->collapsed;
        if (id == e->focused_sidebar_id_) {
            int max_idx = flatten_sidebar_count(e, id) - 1;
            e->sidebar_cursor_ = imin(e->sidebar_cursor_, imax(0, max_idx));
        }
        // Same clamp as focused_sidebar_id_'s own above, for a pane-hosted
        // view of this same sidebar (Mode::SidebarPane) instead of the
        // docked one.
        if (ed_sidebar_id_for_pane_buffer(e, ed_cur_pane(e)->buffer_id) == id) {
            int max_idx = flatten_sidebar_count(e, id) - 1;
            e->sidebar_pane_cursor_ = imin(e->sidebar_pane_cursor_, imax(0, max_idx));
        }
    } else if (line->kind == SIDEBAR_LINE_KIND_WIDGET) {
        int ref = sb->sections.items[(size_t)line->section_index].widgets.items[(size_t)line->widget_index].on_click_ref;
        // `> 0`, not `!= 0`: an absent on_click is LUA_NOREF (-2) from
        // RefField, not 0, and -2 passed the old check.
        if (ref > 0 && e->lua_) lua_env_call_ref(e->lua_, ref);
    }
    sidebar_line_list_free(&lines);
}

void ed_activate_sidebar_line_trailing(EditorState *e, int id, int line_index) {
    SidebarLineList lines = ed_flatten_sidebar(e, id);
    int ref = 0;
    bool found = false;
    if (line_index >= 0 && line_index < (int)lines.len) {
        const SidebarLine *line = &lines.items[(size_t)line_index];
        SidebarInstance *sb = line->kind == SIDEBAR_LINE_KIND_WIDGET ? ed_find_sidebar_mut(e, id) : NULL;
        if (sb) {
            ref = sb->sections.items[(size_t)line->section_index]
                      .widgets.items[(size_t)line->widget_index]
                      .trailing_on_click_ref;
            found = true;
        }
    }
    sidebar_line_list_free(&lines);
    if (found && ref != 0 && e->lua_) lua_env_call_ref(e->lua_, ref);
}

void ed_sidebar_open_pane(EditorState *e, int sidebar_id) {
    // 0 (mod1+o's own call, kDefaultMod1Bindings) means "whichever sidebar
    // has keyboard focus right now" -- same id=0 default as
    // ToggleSidebarPopout, and gated on Mode::Sidebar the same way
    // DrawSidebars' own focused-highlight is (rather than the raw
    // focused_sidebar_id_, which can outlive focus after a mod1+hjkl blur --
    // see that field's own comment) so a stray mod1+o while a pane has
    // focus is a no-op instead of resurrecting whatever sidebar was last
    // focused as a duplicate tab.
    if (sidebar_id == 0) sidebar_id = e->mode_ == EDITOR_MODE_SIDEBAR ? e->focused_sidebar_id_ : 0;
    const SidebarInstance *sb = ed_find_sidebar(e, sidebar_id);
    if (!sb) return;
    // A synthetic path, never a real file: FindOrCreateBuffer's own
    // filename-dedup means re-opening the same sidebar_id always resolves
    // back to the same buffer (so toggling a language UI mode off and back
    // on reuses it rather than leaking a fresh empty one each time), and
    // the leading "sidebar/" segment keeps it out of the way of any real
    // relative path the user might actually open while still Basename()-ing
    // down to just the sidebar's own title for the pane tab strip (DrawPane
    // has no separate title-override concept for a buffer, so its filename
    // IS its displayed name).
    Str path = str_from_cstr("sidebar/");
    str_append(&path, str_view(&sb->title));
    int buffer_id = ed_find_or_create_buffer(e, str_view(&path), NULL);
    if (buffer_id < 0) {
        str_free(&path);
        return;
    }
    *(int *)intmap_put(&e->sidebar_pane_buffers_, (uint64_t)(int64_t)buffer_id, NULL) = sidebar_id;
    // Refocus an already-open pane showing this sidebar's buffer rather
    // than stacking a duplicate tab -- the same "focus if already open,
    // else create" guard kBuiltinGit's mep.git_open_pane and kBuiltinBuffers'
    // mep.buffers_open_pane each hand-roll with their own captured buffer-id
    // upvalue, pushed down here so every caller (repeated mod1+o presses,
    // <leader>ss/tt/tT/aa's own pane-open commands) gets it for free instead
    // of needing that same bookkeeping variable re-implemented per sidebar.
    if (!ed_focus_pane_showing_buffer(e, buffer_id)) ed_pane_open_buffer_in_tab(e, str_view(&path));
    str_free(&path);
}

bool ed_is_sidebar_pane_buffer(EditorState *e, int buffer_id) {
    return intmap_has(&e->sidebar_pane_buffers_, (uint64_t)(int64_t)buffer_id);
}

int ed_sidebar_id_for_pane_buffer(EditorState *e, int buffer_id) {
    const int *id = (const int *)intmap_get(&e->sidebar_pane_buffers_, (uint64_t)(int64_t)buffer_id);
    return id ? *id : 0;
}

void ed_focus_sidebar_pane_row(EditorState *e, int sidebar_id, int line_index) {
    const int count = flatten_sidebar_count(e, sidebar_id);
    e->sidebar_pane_cursor_ = iclamp(line_index, 0, imax(0, count - 1));
}

void ed_set_sidebar_size(EditorState *e, int id, int size) {
    SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (!sb) return;
    // 10 mirrors ResizeActivePane's own local kSidebarMinSize (a function-
    // local constant there, not shared class scope -- not worth a bigger
    // refactor to share a single named constant for one duplicated literal).
    sb->size = imax(10, size);
    // Every open sidebar on the same edge renders in one merged column
    // (DrawSidebars, DockSize), so a resize of any one of them is a resize
    // of the column: keep the members equal rather than letting the max
    // silently win and the dragged sidebar's own size drift underneath it.
    for (size_t i = 0; i < e->sidebars_.len; i++) {
        SidebarInstance *other = &e->sidebars_.items[i];
        if (other->open && sv_eq(str_view(&other->position), str_view(&sb->position))) other->size = sb->size;
    }
}

void ed_set_sidebar_wrap_cols(EditorState *e, int id, int cols) {
    SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (!sb) return;
    sb->wrap_cols = imax(0, cols);
}

// SidebarDockProjection: the sidebars and the active tab per group, as the
// C dock helpers see them.
static void dock_projection_get(const void *context, size_t index, SidebarDockEntry *entry) {
    const SidebarInstance *sidebar = &((const EditorState *)context)->sidebars_.items[index];
    *entry = (SidebarDockEntry){str_view(&sidebar->position), str_view(&sidebar->tab_group), sidebar->id,
                                sidebar->size,                sidebar->open,                  sidebar->popout_only};
}

static int dock_projection_preferred(const void *context, StrView group) {
    const int *id = (const int *)strmap_get(&((const EditorState *)context)->tab_group_active_, group);
    return id ? *id : 0;
}

static SidebarDockSource dock_projection_source(const EditorState *e) {
    return (SidebarDockSource){e->sidebars_.len, e, dock_projection_get, dock_projection_preferred};
}

EdIntList ed_open_sidebar_ids_on(EditorState *e, StrView position) {
    EdIntList ids = ARRAY_INIT;
    array_resize(&ids, e->sidebars_.len);
    ids.len = editor_sidebar_dock_ids(dock_projection_source(e), position, ids.items);
    return ids;
}

EdIntList ed_open_sidebar_ids_in_group(EditorState *e, StrView group, StrView position) {
    EdIntList ids = ARRAY_INIT;
    array_resize(&ids, e->sidebars_.len);
    ids.len = editor_sidebar_group_ids(dock_projection_source(e), position, group, ids.items);
    return ids;
}

int ed_tab_group_active_id(EditorState *e, StrView group, StrView position) {
    return editor_sidebar_group_active(dock_projection_source(e), position, group);
}

void ed_set_tab_group_active(EditorState *e, StrView group, int id) {
    if (group.len == 0) return;
    *(int *)strmap_put(&e->tab_group_active_, group, NULL) = id;
}

int ed_dock_size(EditorState *e, StrView position) {
    return editor_sidebar_dock_size(dock_projection_source(e), position);
}

void ed_set_sidebar_stack_shares(EditorState *e, int upper_id, int lower_id, float upper_fraction) {
    SidebarInstance *upper = ed_find_sidebar_mut(e, upper_id);
    SidebarInstance *lower = ed_find_sidebar_mut(e, lower_id);
    if (!upper || !lower || upper == lower) return;
    editor_sidebar_stack_shares(&upper->stack_share, &lower->stack_share, upper_fraction);
}

bool ed_swap_sidebar_in_stack(EditorState *e, int id, StrView direction) {
    if (!sv_eq_cstr(direction, "up") && !sv_eq_cstr(direction, "down")) return false;
    const SidebarInstance *sb = ed_find_sidebar(e, id);
    if (!sb || !sb->open || (!sv_eq_cstr(str_view(&sb->position), "left") && !sv_eq_cstr(str_view(&sb->position), "right")))
        return false;
    EdIntList ids = ed_open_sidebar_ids_on(e, str_view(&sb->position));
    const int other_id = editor_sidebar_dock_neighbor(ids.items, ids.len, id, direction);
    ed_int_list_free(&ids);
    if (!other_id) return false;
    size_t a = e->sidebars_.len, b = e->sidebars_.len;
    for (size_t i = 0; i < e->sidebars_.len; i++) {
        if (a == e->sidebars_.len && e->sidebars_.items[i].id == id) a = i;
        if (b == e->sidebars_.len && e->sidebars_.items[i].id == other_id) b = i;
    }
    if (a == e->sidebars_.len || b == e->sidebars_.len || a == b) return false;
    // Closed sidebars (or ones docked elsewhere) sitting between the two
    // in sidebars_ don't participate in this edge's stack, so swapping the
    // two entries outright -- rather than rotating the range -- is exactly
    // "these two trade slots" as far as OpenSidebarIdsOn is concerned.
    const SidebarInstance tmp = e->sidebars_.items[a];
    e->sidebars_.items[a] = e->sidebars_.items[b];
    e->sidebars_.items[b] = tmp;
    return true;
}

int ed_create_sidebar(EditorState *e, StrView title, StrView position, int size, StrView tab_group) {
    SidebarInstance sb;
    sidebar_instance_init(&sb);
    sb.id = e->next_sidebar_id_++;
    str_set(&sb.title, title);
    str_set(&sb.position, position);
    sb.size = size;
    str_set(&sb.tab_group, tab_group);
    const int id = sb.id;
    array_push(&e->sidebars_, sb);
    return id;
}

static void sidebar_release_ref(void *opaque, int ref) {
    EditorState *e = (EditorState *)opaque;
    if (e->lua_) lua_env_unref(e->lua_, ref);
}

// Takes `next`'s sections (leaving it empty) as sidebar `id`'s content; an
// unknown id leaves `next` as it was.
void ed_set_sidebar_payload(EditorState *e, int id, SidebarPayload *next) {
    SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (sb) editor_sidebar_payload_replace(&sb->sections, next, sidebar_release_ref, e);
    // The row under the popout's cursor may now name something else (a
    // git status refresh reordering its list, the file tree expanding a
    // directory) even though the cursor index itself never moved.
    if (id == e->sidebar_popout_id_) e->sidebar_popout_preview_dirty_ = true;
}

void ed_open_sidebar(EditorState *e, int id, bool focus) {
    SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (!sb) return;
    sb->open = true;
    sb->popout_only = false;
    if (focus) editor_sidebar_focus(e, id, 0);
}

void ed_close_sidebar(EditorState *e, int id) {
    SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (!sb) return;
    sb->open = false;
    sb->popout_only = false;
    sb->help_open = false;
    if (id == e->sidebar_popout_id_) ed_close_sidebar_popout(e);
    if (e->focused_sidebar_id_ == id) {
        e->focused_sidebar_id_ = 0;
        if (e->mode_ == EDITOR_MODE_SIDEBAR) ed_restore_from_overlay(e);
    }
}

void ed_toggle_sidebar(EditorState *e, int id, bool focus) {
    if (ed_is_sidebar_open(e, id)) {
        ed_close_sidebar(e, id);
    } else {
        ed_open_sidebar(e, id, focus);
    }
}

bool ed_is_sidebar_open(EditorState *e, int id) {
    const SidebarInstance *sb = ed_find_sidebar(e, id);
    return sb && sb->open;
}

typedef struct HelpRow {
    StrView key, desc;
} HelpRow;

static void help_push_text(SidebarLineList *out, StrView text, const char *hl) {
    SidebarLine line;
    sidebar_line_init(&line);
    line.kind = SIDEBAR_LINE_KIND_TEXT;
    str_set(&line.text, text);
    if (hl) str_set(&line.hl, sv_from_cstr(hl));
    array_push(out, line);
}

static void help_add(SidebarLineList *out, StrView key, StrView desc, size_t key_w, int desc_w) {
    Str k = str_from(key);
    while (k.len < key_w) str_push(&k, ' ');
    StrList wrapped = LspDiagWrap(desc, desc_w);
    const size_t n = wrapped.len > 1 ? wrapped.len : 1;
    for (size_t i = 0; i < n; i++) {
        SidebarLine line;
        sidebar_line_init(&line);
        line.kind = SIDEBAR_LINE_KIND_TEXT;
        const StrView part = i < wrapped.len ? str_view(&wrapped.items[i]) : SV_LIT("");
        if (i == 0) {
            str_append_cstr(&line.text, "  ");
            str_append(&line.text, str_view(&k));
            str_append_cstr(&line.text, "  ");
            str_append(&line.text, part);
            PickerHlSpan span;
            editor_picker_span_init(&span);
            span.col_start = 2;
            span.col_end = 2 + (int)key.len;
            str_set(&span.hl_group, SV_LIT("Cyan"));
            array_push(&line.spans, span);
        } else {
            for (size_t c = 0; c < key_w + 4; c++) str_push(&line.text, ' ');
            str_append(&line.text, part);
        }
        array_push(out, line);
    }
    strlist_free(&wrapped);
    str_free(&k);
}

// The `?` key-binding view (SidebarInstance::help_open): the sidebar's own
// keys (mep.sidebar_set_help), then the navigation keys every sidebar
// shares -- worded for wherever it's showing (docked, popped out, or
// hosted in a pane, which has no popout/q-to-close of its own).
static SidebarLineList flatten_sidebar_help(const SidebarInstance *sb, bool pane_hosted, bool popped_out) {
    HelpRow nav[16];
    size_t nav_len = 0;
#define NAV(k, d) (nav[nav_len++] = (HelpRow){SV_LIT(k), SV_LIT(d)})
    NAV("j / k", "move down / up");
    NAV("gg / G", "first / last row");
    if (pane_hosted) {
        NAV("Ctrl+D/Ctrl+U", "scroll down / up half a page");
        NAV(":", "open the command bar");
    }
    NAV("Enter", "open / activate the row");
    if (sb->tabs.len != 0) NAV("Tab / S-Tab", "next / previous view");
    if (!pane_hosted) {
        if (popped_out) {
            nav[nav_len++] = (HelpRow){SV_LIT("Esc / q"),
                                       sb->popout_only ? SV_LIT("close the popup") : SV_LIT("dock back into the sidebar")};
        } else {
            NAV("q", "close the sidebar");
            NAV("mod1+m", "pop out into a float");
        }
    }
    NAV("?", "show / hide this help");
#undef NAV

    size_t key_w = 0;
    for (size_t i = 0; i < sb->help_keys.len; i++)
        if (sb->help_keys.items[i].first.len > key_w) key_w = sb->help_keys.items[i].first.len;
    for (size_t i = 0; i < nav_len; i++)
        if (nav[i].key.len > key_w) key_w = nav[i].key.len;
    if (key_w > 14) key_w = 14;

    SidebarLineList out = ARRAY_INIT;
    // Descriptions wrap to the width the sidebar was last drawn at, the
    // continuation lines hanging under the description column.
    const int cols = sb->wrap_cols > 0 ? sb->wrap_cols : sb->size;
    const int desc_w = imax(8, cols - 1 - (int)key_w - 4);
    Str title = str_from(str_view(&sb->title));
    str_append_cstr(&title, " keys");
    help_push_text(&out, str_view(&title), "SidebarTitle");
    str_free(&title);
    if (sb->help_keys.len == 0) help_push_text(&out, SV_LIT("  (no sidebar-specific keys)"), "Comment");
    for (size_t i = 0; i < sb->help_keys.len; i++) {
        const EdStrPair *kv = &sb->help_keys.items[i];
        // An empty key is a sub-heading (e.g. a tabbed sidebar grouping its
        // keys per view).
        if (kv->first.len == 0) {
            help_push_text(&out, str_view(&kv->second), "SidebarTitle");
        } else {
            help_add(&out, str_view(&kv->first), str_view(&kv->second), key_w, desc_w);
        }
    }
    SidebarLine blank;
    sidebar_line_init(&blank);
    blank.kind = SIDEBAR_LINE_KIND_TEXT;
    array_push(&out, blank);
    help_push_text(&out, SV_LIT("Navigation"), "SidebarTitle");
    for (size_t i = 0; i < nav_len; i++) help_add(&out, nav[i].key, nav[i].desc, key_w, desc_w);
    return out;
}

typedef struct FlattenContext {
    const SidebarInstance *sidebar;
    SidebarLineList *rows;
} FlattenContext;

static void flatten_emit(void *opaque, const SidebarRowView *view) {
    FlattenContext *projection = (FlattenContext *)opaque;
    SidebarLine row;
    sidebar_line_init(&row);
    row.kind = view->widget < 0 ? SIDEBAR_LINE_KIND_SECTION_HEADER : SIDEBAR_LINE_KIND_WIDGET;
    row.section_index = view->section;
    row.widget_index = view->widget;
    str_set(&row.text, view->text);
    str_set(&row.hl, view->highlight);
    row.current = view->current;
    str_set(&row.image, view->image);
    row.image_index = view->image_index;
    row.image_rows = view->image_rows;
    if (view->include_spans) {
        const SidebarStoredWidget *widget =
            &projection->sidebar->sections.items[(size_t)view->section].widgets.items[(size_t)view->widget];
        array_reserve(&row.spans, widget->spans.len);
        for (size_t i = 0; i < widget->spans.len; ++i) {
            const SidebarStoredSpan *span = &widget->spans.items[i];
            PickerHlSpan out;
            editor_picker_span_init(&out);
            out.row = span->row;
            out.col_start = span->start + view->span_offset;
            out.col_end = span->end + view->span_offset;
            str_set(&out.hl_group, str_view(&span->highlight));
            out.bg = span->background;
            array_push(&row.spans, out);
        }
    }
    array_push(projection->rows, row);
}

SidebarLineList ed_flatten_sidebar(EditorState *e, int id) {
    SidebarLineList out = ARRAY_INIT;
    const SidebarInstance *sb = ed_find_sidebar(e, id);
    if (!sb) return out;
    if (sb->help_open) {
        // Not docked-open at all = only ever drawn hosted in a pane.
        const bool pane_hosted = !sb->open || (e->mode_ == EDITOR_MODE_SIDEBAR_PANE &&
                                               ed_sidebar_id_for_pane_buffer(e, ed_cur_pane(e)->buffer_id) == id);
        return flatten_sidebar_help(sb, pane_hosted, e->sidebar_popout_id_ == id);
    }
    FlattenContext context = {sb, &out};
    editor_sidebar_flatten(&sb->sections, sb->wrap_cols > 0 ? sb->wrap_cols : sb->size, flatten_emit, &context);
    return out;
}

void ed_update_scroll_for_sidebar(EditorState *e, int id, int visible_lines) {
    SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (!sb) return;
    SidebarLineList lines = ed_flatten_sidebar(e, id);
    const bool dock_focused = id == e->focused_sidebar_id_ && e->mode_ == EDITOR_MODE_SIDEBAR;
    const bool pane_focused =
        e->mode_ == EDITOR_MODE_SIDEBAR_PANE && ed_sidebar_id_for_pane_buffer(e, ed_cur_pane(e)->buffer_id) == id;
    int current = -1;
    for (size_t i = 0; i < lines.len; i++) {
        if (lines.items[i].current) {
            current = (int)i;
            break;
        }
    }
    editor_sidebar_scroll(&sb->scroll_offset, &sb->last_current_row, (int)lines.len, visible_lines,
                          dock_focused || pane_focused, dock_focused ? e->sidebar_cursor_ : e->sidebar_pane_cursor_,
                          current);
    sidebar_line_list_free(&lines);
}

void ed_handle_sidebar_input(EditorState *e) { ed_route_sidebar_input(e, e->focused_sidebar_id_, false); }

void ed_handle_sidebar_pane_input(EditorState *e) {
    const int id = ed_sidebar_id_for_pane_buffer(e, ed_cur_pane(e)->buffer_id);
    if (id) ed_route_sidebar_input(e, id, true);
}

typedef struct RouteSidebarContext {
    EditorState *editor;
    int id;
    EditorMode mode;
} RouteSidebarContext;

static void route_sidebar_action(void *opaque, SidebarInputAction action, int argument) {
    RouteSidebarContext *ctx = (RouteSidebarContext *)opaque;
    EditorState *e = ctx->editor;
    const int target = ctx->mode == EDITOR_MODE_SIDEBAR ? e->focused_sidebar_id_ : ctx->id;
    switch (action) {
        case SIDEBAR_HELP: ed_toggle_sidebar_help(e, target); return;
        case SIDEBAR_TAB: ed_select_sidebar_tab(e, target, ed_sidebar_active_tab(e, target) + argument); return;
        case SIDEBAR_UNZOOM: ed_close_sidebar_popout(e); return;
        case SIDEBAR_CLOSE:
            ed_restore_from_overlay(e);
            ed_close_sidebar(e, target);
            return;
        case SIDEBAR_ACTIVATE: ed_activate_sidebar_line(e, target, argument); return;
        case SIDEBAR_COMMAND: ed_enter_command(e); return;
    }
}

static bool route_sidebar_on_key(void *opaque, StrView key) {
    RouteSidebarContext *ctx = (RouteSidebarContext *)opaque;
    EditorState *e = ctx->editor;
    const int target = ctx->mode == EDITOR_MODE_SIDEBAR ? e->focused_sidebar_id_ : ctx->id;
    const SidebarInstance *sidebar = ed_find_sidebar(e, target);
    if (sidebar && sidebar->on_key_ref != 0 && e->lua_) {
        lua_env_call_ref_with_string(e->lua_, sidebar->on_key_ref, key);
        // A callback can enter a prompt. Leave the remaining characters for that mode.
        return e->mode_ == ctx->mode;
    }
    return true;
}

void ed_route_sidebar_input(EditorState *e, int id, bool pane) {
    SidebarInput input = {0};
    input.pane = pane;
    input.help = ed_sidebar_help_open(e, id);
    input.popout = !pane && ed_sidebar_popout_active(e);
    input.has_lua = e->lua_ != NULL;
    input.rows = flatten_sidebar_count(e, id);
    input.visible_lines = pane ? ed_cur_pane(e)->visible_lines : 0;
    const bool shift = shift_key_down();
    const bool ctrl = ctrl_down();
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) input.escape = true;
        else if (key == GFX_KEY_ENTER) input.enter = true;
        else if (!pane && key == GFX_KEY_TAB) input.tab_delta += shift ? -1 : 1;
        else if (pane && ctrl && key == GFX_KEY_D) ++input.half_pages;
        else if (pane && ctrl && key == GFX_KEY_U) --input.half_pages;
    }
    if (!pane && ctrl) {
        if (gfx_is_key_pressed(GFX_KEY_E)) input.control_key = 'e';
        else if (gfx_is_key_pressed(GFX_KEY_V)) input.control_key = 'v';
        else if (gfx_is_key_pressed(GFX_KEY_J)) input.control_key = 'j';
        else if (gfx_is_key_pressed(GFX_KEY_K)) input.control_key = 'k';
    }
    input.down = pressed_or_repeat(GFX_KEY_DOWN);
    input.up = pressed_or_repeat(GFX_KEY_UP);

    RouteSidebarContext context = {e, id, pane ? EDITOR_MODE_SIDEBAR_PANE : EDITOR_MODE_SIDEBAR};
    static const SidebarInputOps ops = {route_sidebar_action, route_sidebar_on_key, next_char_pressed};
    SidebarInstance *sidebar = pane ? ed_find_sidebar_mut(e, id) : NULL;
    int *scroll = sidebar ? &sidebar->scroll_offset : NULL;
    int *cursor = pane ? &e->sidebar_pane_cursor_ : &e->sidebar_cursor_;
    editor_sidebar_input(input, cursor, &e->pending_g_, scroll, &ops, &context);
}

// --- Icons (NVIM_PARITY_PLAN.md Part II Phase 10) -------------------------

Str Utf8FromCodepoint(int cp) {
    Str out = STR_INIT;
    if (cp <= 0x7F) {
        str_push(&out, (char)cp);
    } else if (cp <= 0x7FF) {
        str_push(&out, (char)(0xC0 | (cp >> 6)));
        str_push(&out, (char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        str_push(&out, (char)(0xE0 | (cp >> 12)));
        str_push(&out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(&out, (char)(0x80 | (cp & 0x3F)));
    } else {
        str_push(&out, (char)(0xF0 | (cp >> 18)));
        str_push(&out, (char)(0x80 | ((cp >> 12) & 0x3F)));
        str_push(&out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(&out, (char)(0x80 | (cp & 0x3F)));
    }
    return out;
}

typedef struct IconEntry {
    const char *key;
    int cp;
} IconEntry;

typedef struct HlEntry {
    const char *key;
    const char *hl;
} HlEntry;

// The lowercased extension of `name` (after its last '.'); false when there
// is no '.' or it is the last character.
static bool filename_extension(StrView name, Str *ext) {
    size_t dot = sv_rfind_char(name, '.');
    if (dot == SV_NPOS || dot == name.len - 1) return false;
    str_set(ext, sv_tail(name, dot + 1));
    str_ascii_lower(ext);
    return true;
}

Str IconForFilename(StrView name) {
    // Full-name special cases checked before falling back to extension.
    // Codepoints match mep.nvim/lua/mep/icons/data.lua's own M.nerd_font
    // table (nvim-web-devicons' defaults) so both editors show the same
    // icon for the same file; LICENSE/.env weren't in the C++ side's old
    // ASCII table's mep.nvim counterpart either, so they fall back to
    // generic file/lock icons below instead of inventing new codepoints.
    static const IconEntry kByName[] = {
        {"Makefile", 0xe779},        {"makefile", 0xe779},        {"CMakeLists.txt", 0xf15b},
        {"Dockerfile", 0xf0868},     {".gitignore", 0xe702},      {".gitmodules", 0xe702},
        {"README.md", 0xf48a},       {"README.org", 0xe633},      {"README", 0xf48a},
        {"README.mepml", 0xe633},
        {"LICENSE", 0xe60a},         {".env", 0xf462},            {".editorconfig", 0xe652},
    };
    for (size_t i = 0; i < sizeof kByName / sizeof kByName[0]; i++)
        if (sv_eq_cstr(name, kByName[i].key)) return Utf8FromCodepoint(kByName[i].cp);

    Str ext = STR_INIT;
    if (!filename_extension(name, &ext)) return Utf8FromCodepoint(0xf15b);  // nf-fa-file

    static const IconEntry kByExt[] = {
        {"c", 0xe61e},    {"h", 0xf0fd},    {"cpp", 0xe61d},  {"cc", 0xe61d},   {"cxx", 0xe61d},  {"hpp", 0xf0fd},
        {"lua", 0xe620},  {"py", 0xe606},   {"js", 0xe60c},   {"ts", 0xe628},   {"jsx", 0xe625},  {"tsx", 0xe7ba},
        {"rs", 0xe68b},   {"go", 0xe627},   {"java", 0xe738}, {"rb", 0xe791},   {"sh", 0xe795},   {"bash", 0xe760},
        {"zsh", 0xe795},  {"md", 0xf48a},   {"markdown", 0xe609}, {"org", 0xe633}, {"txt", 0xf0219}, {"json", 0xe60b},
        {"yaml", 0xe8eb}, {"yml", 0xe8eb},  {"toml", 0xe6b2}, {"xml", 0xf05c0}, {"html", 0xe736}, {"css", 0xe6b8}, {"mepss", 0xe6b8},
        {"scss", 0xe603}, {"sql", 0xe706},  {"vim", 0xe62b},  {"lock", 0xe672}, {"log", 0xf0331}, {"cs", 0xf031b},
        {"php", 0xe608},  {"csv", 0xe64a},  {"env", 0xf462},
        {"git", 0xe702},  {"png", 0xe60d},  {"jpg", 0xe60d},  {"jpeg", 0xe60d}, {"gif", 0xe60d},  {"svg", 0xf0721},
        {"pdf", 0xeaeb},  {"zip", 0xf410},  {"tar", 0xf410},  {"gz", 0xf410},
        // Remaining languages with examples under examples/language/. All
        // glyphs are inside ui_icon_codepoint_ranges (ui_text.c), so no font
        // subset regeneration is needed.
        {"clj", 0xe768},  {"cljc", 0xe768}, {"cljs", 0xe790}, {"cr", 0xe62f},   {"d", 0xe7af},    {"dart", 0xe798},
        {"erl", 0xe7b1},  {"hrl", 0xe7b1},  {"ex", 0xe62d},   {"exs", 0xe62d},  {"f90", 0xe7de},  {"f95", 0xe7de},
        {"f03", 0xe7de},  {"f", 0xe7de},    {"for", 0xe7de},  {"fish", 0xee41}, {"g", 0xf1ec},    {"gap", 0xf1ec},
        {"gi", 0xf1ec},   {"groovy", 0xe775}, {"gradle", 0xe775}, {"hs", 0xe777}, {"lhs", 0xe777}, {"ipynb", 0xe678},
        {"jl", 0xe624},   {"kt", 0xe634},   {"kts", 0xe634},  {"m", 0xe82a},    {"mac", 0xeee0},  {"wxm", 0xeee0},
        {"ml", 0xe67a},   {"mli", 0xe67a},  {"nim", 0xe677},  {"nims", 0xe677}, {"nix", 0xe843},  {"pl", 0xe67e},
        {"pm", 0xe67e},   {"r", 0xe68a},    {"rmd", 0xe68a},  {"scala", 0xe737}, {"sc", 0xe737},  {"scm", 0xe6b1},
        {"ss", 0xe6b1},   {"rkt", 0xe6b1},  {"lisp", 0xe6b0}, {"tcl", 0xedf7},  {"tex", 0xe69b},  {"sty", 0xe69b},
        {"bib", 0xe69b},  {"zig", 0xe6a9},  {"mjs", 0xe60c},  {"cjs", 0xe60c},  {"mepml", 0xe633},
    };
    // (A std::unordered_map built from this list keeps the first of any
    // duplicate key, as this first-match scan does.)
    int cp = 0xf15b;  // nf-fa-file, generic fallback
    for (size_t i = 0; i < sizeof kByExt / sizeof kByExt[0]; i++) {
        if (sv_eq_cstr(str_view(&ext), kByExt[i].key)) {
            cp = kByExt[i].cp;
            break;
        }
    }
    str_free(&ext);
    return Utf8FromCodepoint(cp);
}

Str HlGroupForFilename(StrView name) {
    // Filename/extension -> highlight-group name (one of BuildHighlightGroups'
    // named roles), so file tree rows read as "the theme's blue/green/etc."
    // rather than a hardcoded RGB value. Grouped by rough language/file
    // family rather than 1:1 with IconForFilename's glyph choice, since the
    // palette only has 7 hue roles to work with.
    static const HlEntry kByName[] = {
        {"Makefile", "Red"},        {"makefile", "Red"},        {"CMakeLists.txt", "Red"},
        {"Dockerfile", "Red"},      {".gitignore", "Orange"},   {".gitmodules", "Orange"},
        {"README.md", "Cyan"},      {"README.org", "Cyan"},     {"README", "Cyan"},
        {"README.mepml", "Cyan"},
        {"LICENSE", "MutedFg"},     {".env", "Yellow"},         {".editorconfig", "MutedFg"},
    };
    for (size_t i = 0; i < sizeof kByName / sizeof kByName[0]; i++)
        if (sv_eq_cstr(name, kByName[i].key)) return str_from_cstr(kByName[i].hl);

    Str ext = STR_INIT;
    if (!filename_extension(name, &ext)) return str_from_cstr("Normal");

    static const HlEntry kByExt[] = {
        {"c", "Blue"},      {"h", "Purple"},    {"cpp", "Purple"},  {"cc", "Purple"},   {"cxx", "Purple"},
        {"hpp", "Purple"},  {"lua", "Blue"},    {"py", "Yellow"},   {"js", "Yellow"},   {"ts", "Blue"},
        {"jsx", "Yellow"},  {"tsx", "Blue"},    {"rs", "Orange"},   {"go", "Cyan"},     {"java", "Red"},
        {"rb", "Red"},      {"sh", "Green"},    {"bash", "Green"},  {"zsh", "Green"},
        {"md", "Cyan"},     {"markdown", "Cyan"}, {"org", "Green"}, {"txt", "MutedFg"}, {"json", "Yellow"},
        {"yaml", "Yellow"}, {"yml", "Yellow"},  {"toml", "Yellow"}, {"xml", "Orange"},  {"html", "Orange"},
        {"css", "Blue"},    {"mepss", "Blue"},  {"scss", "Blue"},   {"sql", "Purple"},  {"vim", "Green"},   {"lock", "MutedFg"},
        {"log", "MutedFg"}, {"cs", "Red"},      {"php", "Purple"},  {"csv", "Green"},   {"env", "Yellow"},
        {"git", "Orange"},  {"png", "Purple"},  {"jpg", "Purple"},  {"jpeg", "Purple"}, {"gif", "Purple"},
        {"svg", "Purple"},  {"pdf", "Red"},     {"zip", "Orange"},  {"tar", "Orange"},  {"gz", "Orange"},
        {"clj", "Green"},   {"cljc", "Green"},  {"cljs", "Blue"},   {"cr", "MutedFg"},  {"d", "Red"},
        {"dart", "Cyan"},   {"erl", "Red"},     {"hrl", "Red"},     {"ex", "Purple"},   {"exs", "Purple"},
        {"f90", "Purple"},  {"f95", "Purple"},  {"f03", "Purple"},  {"f", "Purple"},    {"for", "Purple"},
        {"fish", "Green"},  {"g", "Cyan"},      {"gap", "Cyan"},    {"gi", "Cyan"},     {"groovy", "Cyan"},
        {"gradle", "Cyan"}, {"hs", "Purple"},   {"lhs", "Purple"},  {"ipynb", "Orange"}, {"jl", "Purple"},
        {"kt", "Purple"},   {"kts", "Purple"},  {"m", "Orange"},    {"mac", "Red"},     {"wxm", "Red"},
        {"ml", "Orange"},   {"mli", "Orange"},  {"nim", "Yellow"},  {"nims", "Yellow"}, {"nix", "Blue"},
        {"pl", "Blue"},     {"pm", "Blue"},     {"r", "Blue"},      {"rmd", "Blue"},    {"scala", "Red"},
        {"sc", "Red"},      {"scm", "Red"},     {"ss", "Red"},      {"rkt", "Red"},     {"lisp", "Purple"},
        {"tcl", "Blue"},    {"tex", "Green"},   {"sty", "Green"},   {"bib", "Green"},   {"zig", "Orange"},
        {"mjs", "Yellow"},  {"cjs", "Yellow"},  {"mepml", "Cyan"},
    };
    const char *hl = "Normal";
    for (size_t i = 0; i < sizeof kByExt / sizeof kByExt[0]; i++) {
        if (sv_eq_cstr(str_view(&ext), kByExt[i].key)) {
            hl = kByExt[i].hl;
            break;
        }
    }
    str_free(&ext);
    return str_from_cstr(hl);
}
