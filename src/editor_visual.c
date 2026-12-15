#include "editor_visual.h"
#include "editor_motion.h"
#include "editor_state.h"

#include <limits.h>
#include <string.h>

void editor_visual_replace(BufferCore *buffer, CursorPos *start, CursorPos *end, bool block, bool linewise,
                           StrView character, void (*checkpoint)(void *), void *context) {
    bool changed = false;
    Str replacement = {0};
    for (int row = start->row; row <= end->row; ++row) {
        Str *line = &buffer->lines.items[row];
        bool from_start = linewise || (!block && row != start->row);
        bool to_end = linewise || (block ? end->col < 0 : row != end->row);
        size_t first = from_start ? 0 : (size_t)start->col;
        size_t limit = to_end ? line->len : (size_t)end->col + 1;
        if (limit > line->len) limit = line->len;
        if (first >= limit) continue;

        // Selection columns are byte offsets, so expand both edges to whole codepoints.
        while (first > 0 && ((unsigned char)line->ptr[first] & 0xc0) == 0x80) --first;
        size_t last = first;
        str_clear(&replacement);
        while (last < limit) {
            uint32_t codepoint;
            last += utf8_decode(line->ptr + last, line->len - last, &codepoint);
            str_append(&replacement, character);
        }
        if (!block && !linewise) {
            if (row == start->row) start->col = (int)first;
            if (row == end->row) end->col = (int)(first + replacement.len - character.len);
        }
        if (sv_eq(sv_sub(str_view(line), first, last - first), str_view(&replacement))) continue;
        if (!changed) checkpoint(context);
        str_erase(line, first, last - first);
        str_insert(line, first, str_view(&replacement));
        changed = true;
    }
    str_free(&replacement);
    if (changed) buffer->modified = true;
}

static int min_int(int a, int b) { return a < b ? a : b; }
static int max_int(int a, int b) { return a > b ? a : b; }

int editor_visual_block_column(const BufferCore *buffer, CursorPos cursor, int desired) {
    int len = cursor.row >= 0 && (size_t)cursor.row < buffer->lines.len
                  ? (int)buffer->lines.items[cursor.row].len : 0;
    int clamped = max_int(0, min_int(desired, max_int(0, len - 1)));
    return cursor.col == clamped ? max_int(cursor.col, desired) : cursor.col;
}

VisualBlock editor_visual_block_range(CursorPos anchor, CursorPos cursor, int column, bool to_end) {
    return (VisualBlock){min_int(anchor.row, cursor.row), max_int(anchor.row, cursor.row),
                         min_int(anchor.col, column), to_end ? -1 : max_int(anchor.col, column)};
}

static size_t block_first(const Str *line, VisualBlock block) {
    return (size_t)min_int((int)line->len, block.left);
}

static size_t block_limit(const Str *line, VisualBlock block) {
    return block.right < 0 ? line->len : (size_t)min_int((int)line->len, block.right + 1);
}

Str editor_visual_block_text(const BufferCore *buffer, VisualBlock block) {
    Str text = {0};
    for (int row = block.top; row <= block.bottom; ++row) {
        const Str *line = &buffer->lines.items[row];
        size_t first = block_first(line, block);
        size_t limit = block_limit(line, block);
        if (limit > first) str_append(&text, sv_sub(str_view(line), first, limit - first));
        str_push(&text, '\n');
    }
    return text;
}

void editor_visual_block_delete(BufferCore *buffer, VisualBlock block) {
    for (int row = block.top; row <= block.bottom; ++row) {
        Str *line = &buffer->lines.items[row];
        size_t first = block_first(line, block);
        size_t limit = block_limit(line, block);
        if (limit > first) str_erase(line, first, limit - first);
    }
    buffer->modified = true;
}

static void pad_line(Str *line, size_t column) {
    if (line->len >= column) return;
    str_reserve(line, column);
    memset(line->ptr + line->len, ' ', column - line->len);
    line->len = column;
    line->ptr[column] = '\0';
}

int editor_visual_block_insert_start(BufferCore *buffer, VisualBlock block, bool at_end) {
    Str *line = &buffer->lines.items[block.top];
    int column = at_end ? (block.right < 0 ? (int)line->len : block.right + 1) : block.left;
    if (block.right >= 0) pad_line(line, (size_t)column);
    return column;
}

void editor_visual_block_insert_rest(BufferCore *buffer, VisualBlock block, bool to_end, StrView text) {
    if (!text.len) return;
    for (int row = block.top + 1; row <= block.bottom && (size_t)row < buffer->lines.len; ++row) {
        Str *line = &buffer->lines.items[row];
        size_t column = to_end ? line->len : (size_t)block.left;
        pad_line(line, column);
        str_insert(line, column, text);
    }
    buffer->modified = true;
}

int editor_visual_block_paste(BufferCore *buffer, CursorPos at, StrView text, bool before) {
    size_t column = (size_t)(before ? at.col : min_int((int)buffer->lines.items[at.row].len, at.col + 1));
    size_t row = (size_t)at.row;
    size_t newline;
    while ((newline = sv_find_char(text, '\n', 0)) != SV_NPOS) {
        if (row >= buffer->lines.len) strlist_push(&buffer->lines, SV_LIT(""));
        Str *line = &buffer->lines.items[row++];
        pad_line(line, column);
        str_insert(line, column, sv_sub(text, 0, newline));
        text = sv_tail(text, newline + 1);
    }
    return (int)column;
}

void editor_visual_range(CursorPos anchor, CursorPos cursor, CursorPos *start, CursorPos *end) {
    bool reversed = anchor.row > cursor.row || (anchor.row == cursor.row && anchor.col > cursor.col);
    *start = reversed ? cursor : anchor;
    *end = reversed ? anchor : cursor;
}

bool editor_visual_select_object(const BufferCore *buffer, char scope, char object, int count,
                                 CursorPos *anchor, CursorPos *cursor, bool *linewise, int *direction) {
    MotionPosition from = {cursor->row, cursor->col};
    MotionRange range;
    if (object == 'p') {
        CursorPos previous_start, previous_end;
        editor_visual_range(*anchor, *cursor, &previous_start, &previous_end);
        int travel = *direction;
        if (cursor->row != anchor->row) travel = cursor->row > anchor->row ? 1 : -1;
        else if (cursor->col != anchor->col) travel = cursor->col > anchor->col ? 1 : -1;
        // Extend an existing full paragraph selection from its active end.
        if (*linewise && editor_motion_paragraph_object(buffer, from, false, 1, 1, &range) &&
            previous_start.row <= range.start.row && previous_end.row >= range.end.row) {
            from = (MotionPosition){travel > 0 ? range.end.row + 1 : range.start.row - 1, 0};
            if (from.row < 0 || (size_t)from.row >= buffer->lines.len) return false;
        }
        if (!editor_motion_paragraph_object(buffer, from, scope == 'a', count, travel, &range)) return false;
        range.start.row = min_int(range.start.row, previous_start.row);
        range.end.row = max_int(range.end.row, previous_end.row);
        *linewise = true;
        *direction = travel;
        MotionPosition fixed = travel > 0 ? range.start : range.end;
        MotionPosition active = travel > 0 ? range.end : range.start;
        *anchor = (CursorPos){.row = fixed.row, .col = fixed.col};
        *cursor = (CursorPos){.row = active.row, .col = active.col};
        return true;
    }

    if (!editor_motion_text_object(buffer, from, scope, object, count, &range, linewise)) return false;
    // Convert the exclusive characterwise endpoint to the inclusive active end.
    if (!*linewise) {
        if (range.end.col > 0) --range.end.col;
        else if (range.end.row > 0) {
            --range.end.row;
            range.end.col = max_int(0, (int)buffer->lines.items[range.end.row].len - 1);
        }
    }
    *anchor = (CursorPos){.row = range.start.row, .col = range.start.col};
    *cursor = (CursorPos){.row = range.end.row, .col = range.end.col};
    return true;
}

static int take_count(EditorState *state) {
    int count = state->pending_count_;
    state->pending_count_ = 0;
    return count;
}

static bool visual_count_or_register(EditorState *state, char key) {
    if (state->pending_find_ || state->pending_g_ || state->pending_textobj_scope_) return false;
    if (state->awaiting_register_name_) {
        state->awaiting_register_name_ = false;
        if ((key >= 'a' && key <= 'z') || (key >= '0' && key <= '9') ||
            key == '-' || key == '%' || key == '+' || key == '*') {
            state->pending_register_ = key;
            state->pending_register_append_ = false;
        } else if (key >= 'A' && key <= 'Z') {
            state->pending_register_ = (char)(key - 'A' + 'a');
            state->pending_register_append_ = true;
        }
        return true;
    }
    if (key == '"') {
        state->awaiting_register_name_ = true;
        return true;
    }
    if (key >= '0' && key <= '9' && (key != '0' || state->pending_count_)) {
        int digit = key - '0';
        int count = state->pending_count_;
        state->pending_count_ = count > (INT_MAX - digit) / 10 ? INT_MAX : count * 10 + digit;
        return true;
    }
    return false;
}

static char reverse_find(char key) {
    switch (key) {
        case 'f': return 'F';
        case 'F': return 'f';
        case 't': return 'T';
        case 'T': return 't';
        default: return key;
    }
}

static void visual_find(EditorState *state, const BufferCore *buffer, CursorPos *cursor, char key, char character) {
    MotionPosition target;
    if (editor_motion_find(buffer, key, (MotionPosition){cursor->row, cursor->col},
                           character, max_int(1, take_count(state)), &target)) {
        cursor->row = target.row;
        cursor->col = target.col;
    }
}

static bool visual_motion(EditorState *state, const BufferCore *buffer, Pane *pane, char key) {
    CursorPos *cursor = &pane->cursor;
    MotionPosition target;
    bool linewise, inclusive;
    if (!editor_motion_resolve(buffer, pane, key, (MotionPosition){cursor->row, cursor->col},
                               state->pending_count_, &target, &linewise, &inclusive)) return false;
    take_count(state);
    if (state->mode_ == EDITOR_MODE_VISUAL_BLOCK) {
        if (key == 'j' || key == 'k') {
            target.col = editor_visual_block_column(buffer, *cursor, state->block_want_col_);
            state->block_want_col_ = target.col;
        } else {
            int len = target.row >= 0 && (size_t)target.row < buffer->lines.len
                          ? (int)buffer->lines.items[target.row].len : 0;
            state->block_want_col_ = max_int(0, min_int(target.col, max_int(0, len - 1)));
            state->block_to_eol_ = key == '$';
        }
    }
    *cursor = (CursorPos){.row = target.row, .col = target.col};
    return true;
}

static void visual_swap_ends(EditorState *state, const BufferCore *buffer, Pane *pane) {
    CursorPos anchor = pane->visual_anchor;
    CursorPos cursor = pane->cursor;
    if (cursor.row != anchor.row) state->visual_direction_ = cursor.row > anchor.row ? 1 : -1;
    else if (cursor.col != anchor.col) state->visual_direction_ = cursor.col > anchor.col ? 1 : -1;
    state->visual_direction_ = -state->visual_direction_;
    if (state->mode_ == EDITOR_MODE_VISUAL_BLOCK) {
        cursor.col = editor_visual_block_column(buffer, cursor, state->block_want_col_);
        state->block_want_col_ = anchor.col;
    }
    pane->visual_anchor = cursor;
    pane->cursor = anchor;
}

void editor_visual_dispatch(EditorState *state, BufferCore *buffer, Pane *pane, int codepoint,
                            bool has_leader, const VisualKeyOps *ops, void *context) {
    if (state->pending_replace_) {
        state->pending_replace_ = false;
        if (codepoint >= 32 && (codepoint < 127 || codepoint >= 160) && codepoint <= 0x10ffff &&
            (codepoint < 0xd800 || codepoint > 0xdfff))
            ops->action(context, VISUAL_REPLACE, codepoint);
        return;
    }
    char key = (char)codepoint;
    if (visual_count_or_register(state, key)) return;
    if (has_leader && codepoint == state->leader_key_ && !state->pending_find_ && !state->pending_g_ &&
        !state->pending_textobj_scope_ && !state->awaiting_register_name_ && !state->pending_count_) {
        ops->action(context, VISUAL_LEADER, 0);
        return;
    }
    CursorPos *cursor = &pane->cursor;
    if (state->pending_find_) {
        state->last_find_cmd_ = state->pending_find_;
        state->pending_find_ = 0;
        state->last_find_char_ = key;
        visual_find(state, buffer, cursor, state->last_find_cmd_, key);
        return;
    }
    if (state->pending_g_) {
        if (key == 'u' || key == 'U' || key == 'c' || key == 'q') {
            state->pending_g_ = false;
            take_count(state);
            VisualAction action = key == 'c' ? VISUAL_COMMENT : key == 'q' ? VISUAL_FORMAT : VISUAL_CASE_PREFIX;
            ops->action(context, action, key);
            return;
        }
        if (ops->mapping(context, key, true)) return;
        state->pending_g_ = false;
        int count = take_count(state);
        MotionPosition pos = {cursor->row, cursor->col};
        if (key == 'g') {
            int row = count > 0 ? min_int((int)buffer->lines.len - 1, count - 1) : 0;
            pos = editor_motion_first_nonblank(buffer, row);
        } else if (key == 'e' || key == 'E') {
            for (int n = max_int(1, count); n > 0; --n) {
                MotionPosition next = editor_motion_word_end_backward(buffer, pos, key == 'E');
                if (next.row == pos.row && next.col == pos.col) break;
                pos = next;
            }
        }
        *cursor = (CursorPos){.row = pos.row, .col = pos.col};
        return;
    }
    if (state->pending_textobj_scope_) {
        char scope = state->pending_textobj_scope_;
        state->pending_textobj_scope_ = 0;
        bool linewise = state->mode_ == EDITOR_MODE_VISUAL_LINE;
        if (editor_visual_select_object(buffer, scope, key, max_int(1, take_count(state)),
                                        &pane->visual_anchor, cursor, &linewise, &state->visual_direction_))
            state->mode_ = linewise ? EDITOR_MODE_VISUAL_LINE : EDITOR_MODE_VISUAL;
        return;
    }
    if (state->pending_z_) {
        state->pending_z_ = false;
        if (key == 'f') ops->action(context, VISUAL_FOLD, 0);
        return;
    }
    if (ops->mapping(context, key, false)) return;
    switch (key) {
        case 'r': take_count(state); state->pending_replace_ = true; return;
        case 'i': case 'a': state->pending_textobj_scope_ = key; return;
        case 'f': case 'F': case 't': case 'T': state->pending_find_ = key; return;
        case 'g': state->pending_g_ = true; return;
        case 'z':
            state->pending_z_ = true;
            ops->action(context, VISUAL_FOLD_PREFIX, 0);
            return;
        case ';': case ',':
            if (state->last_find_cmd_)
                visual_find(state, buffer, cursor, key == ',' ? reverse_find(state->last_find_cmd_) : state->last_find_cmd_,
                            state->last_find_char_);
            return;
        default: break;
    }

    if (visual_motion(state, buffer, pane, key)) return;
    switch (key) {
        case 'o': visual_swap_ends(state, buffer, pane); break;
        case 'x': case 'd': case 'y': case 'c': case '~': case 'u': case 'U':
            ops->action(context, VISUAL_OPERATOR, key == 'x' ? 'd' : key);
            break;
        case 'I': case 'A':
            if (state->mode_ == EDITOR_MODE_VISUAL_BLOCK) ops->action(context, VISUAL_BLOCK_INSERT, key == 'A');
            break;
        case '>': case '<': ops->action(context, VISUAL_INDENT, key == '>' ? 1 : -1); break;
        default: break;
    }
}

void editor_visual_clamp(const BufferCore *buffer, CursorPos *cursor) {
    cursor->row = max_int(0, min_int(cursor->row, (int)buffer->lines.len - 1));
    int len = buffer->lines.len ? (int)buffer->lines.items[cursor->row].len : 0;
    cursor->col = max_int(0, min_int(cursor->col, max_int(0, len - 1)));
}

void editor_visual_input(const EditorState *state, VisualInput input, const VisualInputOps *ops, void *context) {
    if (input.escape) {
        ops->cancel(context);
        return;
    }
    if (input.page_down || input.page_up) {
        ops->scroll(context, input.page_down);
        return;
    }
    if (input.move_down || input.move_up) {
        ops->move_lines(context, input.move_down ? 1 : -1);
        return;
    }

    for (int cp = ops->next_char(context); cp > 0; cp = ops->next_char(context)) {
        if (cp <= 127 || state->pending_replace_) {
            ops->key(context, cp);
            if (state->mode_ != EDITOR_MODE_VISUAL && state->mode_ != EDITOR_MODE_VISUAL_LINE &&
                state->mode_ != EDITOR_MODE_VISUAL_BLOCK) return;
        }
    }
    ops->clamp(context);
}
