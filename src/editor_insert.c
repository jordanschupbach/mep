#include "editor_insert.h"
#include "editor_state.h"
#include "indent.h"

#include <ctype.h>

int editor_insert_utf8_width(unsigned char first_byte) {
    if ((first_byte & 0xe0) == 0xc0) return 2;
    if ((first_byte & 0xf0) == 0xe0) return 3;
    if ((first_byte & 0xf8) == 0xf0) return 4;
    return 1;
}

void editor_insert_ascii(BufferCore *buffer, CursorPos *cursor, int codepoint) {
    if (codepoint < 32 || codepoint > 126) return;
    char byte = (char)codepoint;
    str_insert(&buffer->lines.items[cursor->row], (size_t)cursor->col, sv_make(&byte, 1));
    ++cursor->col;
    buffer->modified = true;
}

void editor_insert_newline(BufferCore *buffer, CursorPos *cursor, StrView indent,
                           InsertLineShift shift, void *context) {
    Str *line = &buffer->lines.items[cursor->row];
    StrList replacement = STRLIST_INIT;
    strlist_push(&replacement, indent);
    str_append(&replacement.items[0], sv_tail(str_view(line), (size_t)cursor->col));
    str_erase(line, (size_t)cursor->col, line->len);
    int row = cursor->row + 1;
    editor_buffer_lines_splice(&buffer->lines, (size_t)row, 0, &replacement);
    shift(context, row, 1);
    cursor->row = row;
    cursor->col = (int)indent.len;
    buffer->modified = true;
}

static void join_next_line(BufferCore *buffer, int row, InsertLineShift shift, void *context) {
    Str *next = &buffer->lines.items[row + 1];
    Str tail = *next;
    *next = (Str){0};
    StrList empty = STRLIST_INIT;
    editor_buffer_lines_splice(&buffer->lines, (size_t)row + 1, 1, &empty);
    shift(context, row + 1, -1);
    str_append(&buffer->lines.items[row], str_view(&tail));
    str_free(&tail);
}

void editor_insert_backspace(BufferCore *buffer, CursorPos *cursor, bool smart_tab,
                             InsertLineShift shift, void *context) {
    Str *line = &buffer->lines.items[cursor->row];
    if (cursor->col > 0) {
        int indent = smart_tab ? indent_backspace_width(str_view(line), cursor->col) : 0;
        int start = cursor->col - 1;
        if (indent > 1) {
            start = cursor->col - indent;
        } else {
            while (start > 0 && ((unsigned char)line->ptr[start] & 0xc0) == 0x80) --start;
        }
        str_erase(line, (size_t)start, (size_t)(cursor->col - start));
        cursor->col = start;
    } else if (cursor->row > 0) {
        int row = cursor->row - 1;
        int col = (int)buffer->lines.items[row].len;
        join_next_line(buffer, row, shift, context);
        cursor->row = row;
        cursor->col = col;
    }
    buffer->modified = true;
}

void editor_insert_delete_forward(BufferCore *buffer, CursorPos *cursor, bool smart_tab,
                                  InsertLineShift shift, void *context) {
    Str *line = &buffer->lines.items[cursor->row];
    size_t col = (size_t)cursor->col;
    if (col < line->len) {
        int indent = smart_tab ? indent_delete_width(str_view(line), cursor->col) : 0;
        int width = indent > 1 ? indent : editor_insert_utf8_width((unsigned char)line->ptr[col]);
        str_erase(line, col, (size_t)width);
    } else if ((size_t)cursor->row + 1 < buffer->lines.len) {
        join_next_line(buffer, cursor->row, shift, context);
    }
    buffer->modified = true;
}

static bool word_byte(unsigned char byte) {
    return isalnum(byte) || byte == '_';
}

void editor_insert_delete_word(BufferCore *buffer, CursorPos *cursor) {
    if (cursor->col == 0) return;
    Str *line = &buffer->lines.items[cursor->row];
    int col = cursor->col;
    while (col > 0 && isspace((unsigned char)line->ptr[col - 1])) --col;
    if (col > 0) {
        bool word = word_byte((unsigned char)line->ptr[col - 1]);
        while (col > 0) {
            unsigned char byte = (unsigned char)line->ptr[col - 1];
            if (isspace(byte) || word_byte(byte) != word) break;
            --col;
        }
    }
    str_erase(line, (size_t)col, (size_t)(cursor->col - col));
    cursor->col = col;
    buffer->modified = true;
}

void editor_insert_delete_to_start(BufferCore *buffer, CursorPos *cursor) {
    if (cursor->col == 0) return;
    str_erase(&buffer->lines.items[cursor->row], 0, (size_t)cursor->col);
    cursor->col = 0;
    buffer->modified = true;
}

bool editor_insert_replace_count(BufferCore *buffer, CursorPos *cursor, int codepoint, int count,
                                 void (*checkpoint)(void *), void *context) {
    Str *line = &buffer->lines.items[cursor->row];
    size_t col = (size_t)cursor->col;
    if (count <= 0 || col > line->len || (size_t)count > line->len - col) return false;
    checkpoint(context);
    for (int i = 0; i < count; ++i) line->ptr[col + (size_t)i] = (char)codepoint;
    cursor->col += count - 1;
    buffer->modified = true;
    return true;
}

void editor_insert_replace_ascii(BufferCore *buffer, CursorPos *cursor, Str *overwritten, int codepoint) {
    if (codepoint < 32 || codepoint > 126) return;
    Str *line = &buffer->lines.items[cursor->row];
    size_t col = (size_t)cursor->col;
    if (col < line->len) {
        str_push(overwritten, line->ptr[col]);
        line->ptr[col] = (char)codepoint;
    } else {
        // A zero marks an extension of the line for Replace-mode backspace.
        str_push(overwritten, '\0');
        str_push(line, (char)codepoint);
    }
    ++cursor->col;
    buffer->modified = true;
}

void editor_insert_replace_backspace(BufferCore *buffer, CursorPos *cursor, Str *overwritten) {
    if (cursor->col == 0) return;
    --cursor->col;
    if (overwritten->len == 0) return;
    char restored = overwritten->ptr[overwritten->len - 1];
    str_truncate(overwritten, overwritten->len - 1);
    Str *line = &buffer->lines.items[cursor->row];
    if (restored) line->ptr[cursor->col] = restored;
    else str_erase(line, (size_t)cursor->col, 1);
    buffer->modified = true;
}

bool editor_insert_apply_key(BufferCore *buffer, CursorPos *cursor, int key, bool replace,
                             bool smart_tab, bool auto_indent, Str *overwritten, Str *block_text,
                             const InsertKeyOps *ops, void *context) {
    if (block_text) {
        if (key > 0) str_push(block_text, (char)key);
        else if (key == INSERT_REPLAY_BACKSPACE && block_text->len)
            str_truncate(block_text, block_text->len - 1);
    }

    switch (key) {
        case INSERT_REPLAY_ESCAPE: return false;
        case INSERT_REPLAY_ENTER:
            ops->newline(context, auto_indent);
            break;
        case INSERT_REPLAY_BACKSPACE:
            if (replace) editor_insert_replace_backspace(buffer, cursor, overwritten);
            else editor_insert_backspace(buffer, cursor, smart_tab, ops->shift, context);
            break;
        case INSERT_REPLAY_DELETE:
            editor_insert_delete_forward(buffer, cursor, smart_tab, ops->shift, context);
            break;
        case INSERT_REPLAY_DELETE_WORD:
            editor_insert_delete_word(buffer, cursor);
            break;
        case INSERT_REPLAY_DELETE_TO_START:
            editor_insert_delete_to_start(buffer, cursor);
            break;
        default:
            if (key > 0) {
                if (replace) editor_insert_replace_ascii(buffer, cursor, overwritten, key);
                else editor_insert_ascii(buffer, cursor, key);
                if (key == ':' && !replace && auto_indent) ops->dedent_clause(context);
            }
            break;
    }
    return true;
}

void editor_insert_input(EditorState *state, InsertInput in, double chord_timeout,
                         const InsertInputOps *ops, void *context) {
    ops->action(context, INSERT_SYNC_SNIPPETS, 0);
    bool note = ops->query(context, INSERT_QUERY_NOTE, false);
    if (in.tab && (note || !state->completion_open_) && ops->query(context, INSERT_QUERY_SNIPPET_TAB, in.shift)) {
        state->completion_open_ = false;
        return;
    }
    if ((in.ctrl_j || in.ctrl_k || (!state->completion_open_ && (in.ctrl_n || in.ctrl_p))) &&
        ops->query(context, INSERT_QUERY_SNIPPET_CHOICE, false)) {
        ops->action(context, INSERT_CYCLE_SNIPPET, in.ctrl_j || in.ctrl_n ? 1 : -1);
        return;
    }
    if (in.ctrl_e || (in.ctrl_n && !state->completion_open_)) {
        ops->action(context, state->completion_open_ ? INSERT_DISMISS_COMPLETION : INSERT_FORCE_COMPLETION, 0);
        return;
    }
    if (in.escape || in.enter || in.backspace || in.del || in.ctrl_w || in.ctrl_u || in.tab ||
        in.ctrl_o || in.clipboard || in.ctrl_c) state->insert_pending_ctrl_r_ = false;
    if (in.ctrl_c && ops->query(context, INSERT_QUERY_NOTEBOOK, false)) {
        if (state->pending_ctrl_c_ && state->now_ - state->pending_ctrl_c_time_ < chord_timeout) {
            state->pending_ctrl_c_ = false;
            if (ops->query(context, INSERT_QUERY_RMD, false)) ops->query(context, INSERT_QUERY_RMD_RUN, false);
            else ops->action(context, INSERT_RUN_NOTEBOOK, false);
        } else {
            state->pending_ctrl_c_ = true;
            state->pending_ctrl_c_time_ = state->now_;
        }
        return;
    }

    bool inline_visible = ops->query(context, INSERT_QUERY_INLINE, false);
    bool inline_owns_tab = !note && inline_visible && !state->completion_user_selected_;
    if (state->completion_open_) {
        if (in.escape || in.ctrl_n || in.ctrl_p) {
            ops->action(context, in.escape ? INSERT_DISMISS_COMPLETION :
                        in.ctrl_n ? INSERT_NEXT_COMPLETION : INSERT_PREVIOUS_COMPLETION, 0);
            return;
        }
        bool accept = note ? in.ctrl_y || (in.enter && state->completion_user_selected_)
                           : (in.tab && !inline_owns_tab) || in.enter || in.ctrl_y;
        if (accept) {
            ops->action(context, INSERT_ACCEPT_COMPLETION, 0);
            return;
        }
        if (note && (in.enter || in.tab)) state->completion_open_ = false;
        inline_visible = ops->query(context, INSERT_QUERY_INLINE, false);
    }
    if (inline_visible) {
        if (in.ctrl_rbracket) {
            ops->action(context, INSERT_CLEAR_INLINE, 0);
            return;
        }
        if (in.ctrl_l || (in.tab && !note)) {
            ops->action(context, INSERT_ACCEPT_INLINE, 0);
            state->completion_open_ = false;
            return;
        }
        if (in.alt_right) {
            ops->action(context, INSERT_ACCEPT_PARTIAL, in.ctrl);
            return;
        }
    }

    if (in.tab) {
        if (!ops->query(context, INSERT_QUERY_LUA_TAB, in.shift)) ops->action(context, INSERT_SOFT_TAB, 0);
        return;
    }
    if (in.escape) {
        ops->action(context, INSERT_KEY, INSERT_REPLAY_ESCAPE);
        return;
    }
    if (in.ctrl_w || in.ctrl_u) {
        ops->action(context, INSERT_CLEAR_INLINE, 0);
        ops->action(context, INSERT_KEY, in.ctrl_w ? INSERT_REPLAY_DELETE_WORD : INSERT_REPLAY_DELETE_TO_START);
        return;
    }
    if (in.ctrl_o) {
        state->insert_one_shot_normal_ = true;
        state->insert_one_shot_was_replace_ = state->replace_mode_;
        ops->action(context, INSERT_NORMAL, 0);
        return;
    }
    if (in.clipboard) {
        ops->action(context, INSERT_CLEAR_INLINE, 0);
        ops->action(context, INSERT_PASTE_REGISTER, '"');
        return;
    }
    if (in.ctrl_r) {
        state->insert_pending_ctrl_r_ = true;
        return;
    }

    for (int cp = ops->next_char(context); cp > 0; cp = ops->next_char(context)) {
        if (state->insert_pending_ctrl_r_) {
            state->insert_pending_ctrl_r_ = false;
            ops->action(context, INSERT_PASTE_REGISTER, cp);
        } else {
            ops->action(context, INSERT_KEY, cp);
        }
    }
    if (in.enter && (in.shift || in.ctrl) && ops->query(context, INSERT_QUERY_NOTEBOOK, false) &&
        !ops->query(context, INSERT_QUERY_RMD, false)) {
        if (in.shift) ops->action(context, INSERT_KEY, INSERT_REPLAY_ESCAPE);
        ops->action(context, INSERT_RUN_NOTEBOOK, in.shift);
        return;
    }
    if (in.enter && in.shift && ops->query(context, INSERT_QUERY_RMD, false) &&
        ops->query(context, INSERT_QUERY_RMD_RUN, false)) return;
    if (in.enter || in.repeat_enter) ops->action(context, INSERT_KEY, INSERT_REPLAY_ENTER);
    if (in.backspace || in.repeat_backspace) ops->action(context, INSERT_KEY, INSERT_REPLAY_BACKSPACE);
    if (in.del || in.repeat_delete) ops->action(context, INSERT_KEY, INSERT_REPLAY_DELETE);
    if (in.left) ops->action(context, INSERT_MOVE_CURSOR, 'h');
    if (in.right) ops->action(context, INSERT_MOVE_CURSOR, 'l');
    if (in.up) ops->action(context, INSERT_MOVE_CURSOR, 'k');
    if (in.down) ops->action(context, INSERT_MOVE_CURSOR, 'j');
    ops->action(context, INSERT_REFRESH, 0);
}

bool editor_insert_move(const BufferCore *buffer, CursorPos *cursor, char direction) {
    const Str *line = &buffer->lines.items[cursor->row];
    switch (direction) {
        case 'h':
            if (cursor->col > 0) {
                --cursor->col;
                while (cursor->col > 0 && ((unsigned char)line->ptr[cursor->col] & 0xc0) == 0x80)
                    --cursor->col;
            } else if (cursor->row > 0) {
                --cursor->row;
                cursor->col = (int)buffer->lines.items[cursor->row].len;
            }
            break;
        case 'l':
            if ((size_t)cursor->col < line->len) {
                cursor->col += editor_insert_utf8_width((unsigned char)line->ptr[cursor->col]);
                if ((size_t)cursor->col > line->len) cursor->col = (int)line->len;
            } else if ((size_t)cursor->row + 1 < buffer->lines.len) {
                ++cursor->row;
                cursor->col = 0;
            }
            break;
        case 'k':
            if (cursor->row > 0) {
                --cursor->row;
                return true;
            }
            break;
        case 'j':
            if ((size_t)cursor->row + 1 < buffer->lines.len) {
                ++cursor->row;
                return true;
            }
            break;
        default: break;
    }
    return false;
}
