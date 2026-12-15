#include "editor_motion.h"
#include "editor_fold.h"
#include "editor_state.h"
#include "regex.h"

#include <ctype.h>
#include <limits.h>
#include <string.h>

typedef enum MotionWordClass {
    MOTION_SPACE, MOTION_WORD, MOTION_PUNCT
} MotionWordClass;

static MotionWordClass word_class(char c, bool big) {
    if (isspace((unsigned char)c)) return MOTION_SPACE;
    if (big || isalnum((unsigned char)c) || c == '_') return MOTION_WORD;
    return MOTION_PUNCT;
}

static StrView line_at(const BufferCore *buffer, int row) {
    return row >= 0 && (size_t)row < buffer->lines.len ? str_view(&buffer->lines.items[row]) : (StrView){0};
}

static MotionPosition first_in_word(StrView line, MotionPosition pos, bool big) {
    MotionWordClass kind = word_class(line.ptr[pos.col], big);
    while (pos.col > 0 && word_class(line.ptr[pos.col - 1], big) == kind) --pos.col;
    return pos;
}

MotionPosition editor_motion_word_forward(const BufferCore *buffer, MotionPosition pos, bool big) {
    StrView line = line_at(buffer, pos.row);
    if ((size_t)pos.col < line.len) {
        MotionWordClass kind = word_class(line.ptr[pos.col], big);
        if (kind != MOTION_SPACE) {
            while ((size_t)pos.col < line.len && word_class(line.ptr[pos.col], big) == kind) ++pos.col;
        }
    }
    for (;;) {
        if ((size_t)pos.col >= line.len) {
            if ((size_t)(pos.row + 1) >= buffer->lines.len) return (MotionPosition){pos.row, (int)line.len};
            pos = (MotionPosition){pos.row + 1, 0};
            line = line_at(buffer, pos.row);
            if (!line.len) return pos;
        } else if (word_class(line.ptr[pos.col], big) == MOTION_SPACE) {
            ++pos.col;
        } else {
            return pos;
        }
    }
}

static MotionPosition previous_nonspace(const BufferCore *buffer, MotionPosition pos) {
    --pos.col;
    StrView line = line_at(buffer, pos.row);
    for (;;) {
        if (pos.col < 0) {
            if (pos.row <= 0) return (MotionPosition){0, 0};
            --pos.row;
            line = line_at(buffer, pos.row);
            if (!line.len) return (MotionPosition){pos.row, 0};
            pos.col = (int)line.len - 1;
        } else if ((size_t)pos.col >= line.len || word_class(line.ptr[pos.col], false) == MOTION_SPACE) {
            --pos.col;
        } else {
            return pos;
        }
    }
}

MotionPosition editor_motion_word_backward(const BufferCore *buffer, MotionPosition pos, bool big) {
    pos = previous_nonspace(buffer, pos);
    StrView line = line_at(buffer, pos.row);
    return line.len ? first_in_word(line, pos, big) : pos;
}

MotionPosition editor_motion_word_end_forward(const BufferCore *buffer, MotionPosition pos, bool big) {
    ++pos.col;
    StrView line = line_at(buffer, pos.row);
    for (;;) {
        if ((size_t)pos.col >= line.len) {
            if ((size_t)(pos.row + 1) >= buffer->lines.len)
                return (MotionPosition){pos.row, line.len ? (int)line.len - 1 : 0};
            pos = (MotionPosition){pos.row + 1, 0};
            line = line_at(buffer, pos.row);
        } else if (word_class(line.ptr[pos.col], big) == MOTION_SPACE) {
            ++pos.col;
        } else {
            break;
        }
    }
    MotionWordClass kind = word_class(line.ptr[pos.col], big);
    while ((size_t)(pos.col + 1) < line.len && word_class(line.ptr[pos.col + 1], big) == kind) ++pos.col;
    return pos;
}

MotionPosition editor_motion_word_end_backward(const BufferCore *buffer, MotionPosition pos, bool big) {
    StrView line = line_at(buffer, pos.row);
    if ((size_t)pos.col < line.len && word_class(line.ptr[pos.col], big) != MOTION_SPACE)
        pos = first_in_word(line, pos, big);
    return previous_nonspace(buffer, pos);
}

MotionPosition editor_motion_first_nonblank(const BufferCore *buffer, int row) {
    if (!buffer->lines.len) return (MotionPosition){0, 0};
    if (row < 0) row = 0;
    if ((size_t)row >= buffer->lines.len) row = (int)buffer->lines.len - 1;
    StrView line = line_at(buffer, row);
    size_t col = 0;
    while (col < line.len && isspace((unsigned char)line.ptr[col])) ++col;
    if (col == line.len && col) --col;
    return (MotionPosition){row, (int)col};
}

MotionPosition editor_motion_paragraph(const BufferCore *buffer, MotionPosition from, bool forward) {
    if (!buffer->lines.len) return (MotionPosition){0, 0};
    int row = from.row + (forward ? 1 : -1);
    if (forward) {
        while ((size_t)row < buffer->lines.len && line_at(buffer, row).len) ++row;
        if ((size_t)row >= buffer->lines.len) row = (int)buffer->lines.len - 1;
    } else {
        while (row > 0 && line_at(buffer, row).len) --row;
        if (row < 0) row = 0;
    }
    return (MotionPosition){row, 0};
}

static bool sentence_space(char c) { return c == ' ' || c == '\t'; }

static MotionPosition after_sentence(const BufferCore *buffer, int row, size_t col) {
    int last = (int)buffer->lines.len - 1;
    for (; row <= last; ++row, col = 0) {
        StrView line = line_at(buffer, row);
        while (col < line.len && sentence_space(line.ptr[col])) ++col;
        if (!line.len || col < line.len) return (MotionPosition){row, (int)col};
    }
    return (MotionPosition){last, (int)line_at(buffer, last).len};
}

static MotionPosition next_sentence(const BufferCore *buffer, MotionPosition from) {
    if (!buffer->lines.len) return (MotionPosition){0, 0};
    size_t col = (size_t)from.col;
    for (int row = from.row; (size_t)row < buffer->lines.len; ++row, col = 0) {
        StrView line = line_at(buffer, row);
        if (!line.len && row != from.row) return (MotionPosition){row, 0};
        for (; col < line.len; ++col) {
            char c = line.ptr[col];
            if (c != '.' && c != '!' && c != '?') continue;
            size_t tail = col + 1;
            while (tail < line.len) {
                char closing = line.ptr[tail];
                if (closing != ')' && closing != ']' && closing != '"' && closing != '\'') break;
                ++tail;
            }
            if (tail == line.len || sentence_space(line.ptr[tail])) return after_sentence(buffer, row, tail);
        }
    }
    int last = (int)buffer->lines.len - 1;
    return (MotionPosition){last, (int)line_at(buffer, last).len};
}

static bool same_position(MotionPosition a, MotionPosition b) { return a.row == b.row && a.col == b.col; }
static bool before_or_at(MotionPosition a, MotionPosition b) {
    return a.row < b.row || (a.row == b.row && a.col <= b.col);
}

MotionPosition editor_motion_sentence(const BufferCore *buffer, MotionPosition from, bool forward) {
    if (forward) return next_sentence(buffer, from);
    MotionPosition previous = {0, 0}, current = {0, 0};
    while (before_or_at(current, from)) {
        MotionPosition next = next_sentence(buffer, current);
        if (same_position(next, current) || !before_or_at(next, from)) break;
        previous = current;
        current = next;
    }
    return same_position(current, from) ? previous : current;
}

MotionPosition editor_motion_match_bracket(const BufferCore *buffer, MotionPosition from) {
    static const char opens[] = "([{", closes[] = ")]}";
    StrView line = line_at(buffer, from.row);
    int col = from.col;
    const char *open = NULL, *close = NULL;
    for (; (size_t)col < line.len; ++col) {
        if (!line.ptr[col]) continue;
        open = strchr(opens, line.ptr[col]);
        close = strchr(closes, line.ptr[col]);
        if (open || close) break;
    }
    if (!open && !close) return from;
    const int step = open ? 1 : -1;
    const char start = line.ptr[col];
    const char match = open ? closes[open - opens] : opens[close - closes];
    int depth = 0;
    for (int row = from.row; row >= 0 && (size_t)row < buffer->lines.len; row += step) {
        line = line_at(buffer, row);
        int at = row == from.row ? col : step > 0 ? 0 : (int)line.len - 1;
        for (; at >= 0 && (size_t)at < line.len; at += step) {
            if (line.ptr[at] == start) ++depth;
            else if (line.ptr[at] == match && --depth == 0) return (MotionPosition){row, at};
        }
    }
    return from;
}

MotionRange editor_motion_word_object(const BufferCore *buffer, MotionPosition cursor, bool around, bool big) {
    StrView line = line_at(buffer, cursor.row);
    int length = (int)line.len;
    if (!length) return (MotionRange){{cursor.row, 0}, {cursor.row, 0}};
    int col = cursor.col < 0 ? 0 : cursor.col < length ? cursor.col : length - 1;
    MotionWordClass kind = word_class(line.ptr[col], big);
    int first = col, end = col + 1;
    while (first > 0 && word_class(line.ptr[first - 1], big) == kind) --first;
    while (end < length && word_class(line.ptr[end], big) == kind) ++end;
    if (around) {
        int trailing = end;
        while (trailing < length && word_class(line.ptr[trailing], big) == MOTION_SPACE) ++trailing;
        if (trailing > end) end = trailing;
        else while (first > 0 && word_class(line.ptr[first - 1], big) == MOTION_SPACE) --first;
    }
    return (MotionRange){{cursor.row, first}, {cursor.row, end}};
}

static bool enclosing_open(const BufferCore *buffer, MotionPosition cursor, char open, char close,
                           MotionPosition *position) {
    StrView line = line_at(buffer, cursor.row);
    if ((size_t)cursor.col < line.len && line.ptr[cursor.col] == open) {
        *position = cursor;
        return true;
    }
    int depth = 0;
    // Start before the cursor so that a closing bracket selects its own pair.
    for (int row = cursor.row; row >= 0; --row) {
        line = line_at(buffer, row);
        int col = (int)line.len - 1;
        if (row == cursor.row && cursor.col <= col) col = cursor.col - 1;
        for (; col >= 0; --col) {
            char c = line.ptr[col];
            if (c == close) ++depth;
            else if (c == open && !depth--) {
                *position = (MotionPosition){row, col};
                return true;
            }
        }
    }
    return false;
}

static bool bracket_object(const BufferCore *buffer, MotionPosition cursor, char open, char close,
                           bool around, MotionRange *range) {
    MotionPosition start;
    if (!enclosing_open(buffer, cursor, open, close, &start)) return false;
    int depth = 0;
    for (int row = start.row; (size_t)row < buffer->lines.len; ++row) {
        StrView line = line_at(buffer, row);
        int col = row == start.row ? start.col + 1 : 0;
        for (; (size_t)col < line.len; ++col) {
            char c = line.ptr[col];
            if (c == open) ++depth;
            else if (c == close && !depth--) {
                *range = (MotionRange){{start.row, start.col + (around ? 0 : 1)}, {row, col + (around ? 1 : 0)}};
                return true;
            }
        }
    }
    return false;
}

static bool quote_object(const BufferCore *buffer, MotionPosition cursor, char quote, bool around, MotionRange *range) {
    StrView line = line_at(buffer, cursor.row);
    size_t at = 0;
    while (at < line.len) {
        size_t first = sv_find_char(line, quote, at);
        if (first == SV_NPOS) break;
        size_t last = sv_find_char(line, quote, first + 1);
        if (last == SV_NPOS) break;
        if ((int)last >= cursor.col) {
            *range = (MotionRange){{cursor.row, (int)first + (around ? 0 : 1)},
                                   {cursor.row, (int)last + (around ? 1 : 0)}};
            return true;
        }
        at = last + 1;
    }
    return false;
}

static bool blank_paragraph_row(const BufferCore *buffer, int row) {
    StrView line = line_at(buffer, row);
    for (size_t i = 0; i < line.len; ++i)
        if (line.ptr[i] != ' ' && line.ptr[i] != '\t') return false;
    return true;
}

bool editor_motion_paragraph_object(const BufferCore *buffer, MotionPosition cursor, bool around,
                                    int count, int direction, MotionRange *range) {
    int length = (int)buffer->lines.len;
    int row = cursor.row, first = row, last = row;
    if (count < 1) count = 1;
    for (int i = 0; i < count; ++i) {
        if (row < 0 || row >= length) return false;
        bool blank = blank_paragraph_row(buffer, row);
        int top = row, bottom = row;
        while (top > 0 && blank_paragraph_row(buffer, top - 1) == blank) --top;
        while (bottom + 1 < length && blank_paragraph_row(buffer, bottom + 1) == blank) ++bottom;
        if (around) {
            if (direction > 0 && bottom + 1 < length) {
                do { ++bottom; } while (bottom + 1 < length && blank_paragraph_row(buffer, bottom + 1) != blank);
            } else if (direction < 0 && top > 0) {
                do { --top; } while (top > 0 && blank_paragraph_row(buffer, top - 1) != blank);
            } else if (!blank) {
                if (direction > 0) while (top > 0 && blank_paragraph_row(buffer, top - 1)) --top;
                else while (bottom + 1 < length && blank_paragraph_row(buffer, bottom + 1)) ++bottom;
            }
        }
        if (top < first) first = top;
        if (bottom > last) last = bottom;
        row = direction > 0 ? bottom + 1 : top - 1;
    }
    *range = (MotionRange){{first, 0}, {last, 0}};
    return true;
}

bool editor_motion_text_object(const BufferCore *buffer, MotionPosition cursor, char scope, char object,
                               int count, MotionRange *range, bool *linewise) {
    bool around = scope == 'a';
    *linewise = object == 'p';
    switch (object) {
        case 'w':
        case 'W':
            *range = editor_motion_word_object(buffer, cursor, around, object == 'W');
            return true;
        case '"':
        case '\'':
        case '`':
            return quote_object(buffer, cursor, object, around, range);
        case '(':
        case ')':
        case 'b':
            return bracket_object(buffer, cursor, '(', ')', around, range);
        case '{':
        case '}':
        case 'B':
            return bracket_object(buffer, cursor, '{', '}', around, range);
        case '[':
        case ']':
            return bracket_object(buffer, cursor, '[', ']', around, range);
        case '<':
        case '>':
            return bracket_object(buffer, cursor, '<', '>', around, range);
        case 'p':
            return editor_motion_paragraph_object(buffer, cursor, around, count, 1, range);
        default:
            return false;
    }
}

static bool equal_literal_at(StrView line, StrView pattern, size_t at, bool ignore_case) {
    if (!pattern.len) return true;
    if (!ignore_case) return memcmp(line.ptr + at, pattern.ptr, pattern.len) == 0;
    for (size_t i = 0; i < pattern.len; ++i)
        if (tolower((unsigned char)line.ptr[at + i]) != tolower((unsigned char)pattern.ptr[i])) return false;
    return true;
}

size_t editor_motion_find_literal(StrView line, StrView pattern, size_t from, bool ignore_case) {
    if (!ignore_case) return sv_find(line, pattern, from);
    if (pattern.len > line.len) return SV_NPOS;
    for (size_t at = from; at <= line.len - pattern.len; ++at)
        if (equal_literal_at(line, pattern, at, true)) return at;
    return SV_NPOS;
}

static int previous_literal(StrView line, StrView pattern, int limit, bool ignore_case) {
    if (pattern.len > line.len) return -1;
    size_t last = line.len - pattern.len;
    int at = (size_t)limit < last ? limit : (int)last;
    for (; at >= 0; --at)
        if (equal_literal_at(line, pattern, (size_t)at, ignore_case)) return at;
    return -1;
}

static bool line_match(StrView line, int limit, bool forward, const MepRegex *regex, StrView pattern,
                       int *start, int *end) {
    if (!regex->ok) {
        if (forward) {
            size_t found = editor_motion_find_literal(line, pattern, (size_t)limit, regex->ignore_case);
            if (found == SV_NPOS) return false;
            *start = (int)found;
        } else {
            *start = previous_literal(line, pattern, limit, regex->ignore_case);
            if (*start < 0) return false;
        }
        *end = *start + (int)pattern.len;
        return true;
    }

    // In reverse, retain the last forward match through the requested column.
    bool found = false;
    int next = forward ? limit : 0;
    while ((size_t)next <= line.len) {
        RegexMatch match;
        if (!regex_search(regex, line, next, &match)) break;
        bool acceptable = forward || match.start <= limit;
        if (acceptable) {
            *start = match.start;
            *end = match.end;
            found = true;
        }
        int64_t next_match = match.end > match.start ? match.end : (int64_t)match.start + 1;
        regex_match_free(&match);
        if (forward || !acceptable || next_match > INT_MAX) break;
        next = (int)next_match;
    }
    return found;
}

static bool search_from(const BufferCore *buffer, MotionPosition from, bool forward, const MepRegex *regex,
                        StrView pattern, MotionRange *match) {
    int step = forward ? 1 : -1;
    for (int row = from.row; row >= 0 && (size_t)row < buffer->lines.len; row += step) {
        StrView line = line_at(buffer, row);
        int64_t limit = row == from.row ? (int64_t)from.col + step : forward ? 0 : (int64_t)line.len;
        if (limit < 0 || limit > INT_MAX || (forward && (uint64_t)limit > line.len)) continue;
        int start, end;
        if (!line_match(line, (int)limit, forward, regex, pattern, &start, &end)) continue;
        if (end <= start) {
            size_t tail = (size_t)start + pattern.len;
            end = tail < line.len ? (int)tail : (int)line.len;
        }
        *match = (MotionRange){{row, start}, {row, end}};
        return true;
    }
    return false;
}

bool editor_motion_search(const BufferCore *buffer, StrView pattern, MotionPosition from, bool forward,
                          bool ignore_case, bool wrap, MotionRange *match, bool *wrapped) {
    *wrapped = false;
    if (!pattern.len || !buffer->lines.len) return false;
    MepRegex regex;
    regex_init(&regex, pattern, ignore_case);
    bool found = search_from(buffer, from, forward, &regex, pattern, match);
    if (!found && wrap) {
        int last = (int)buffer->lines.len - 1;
        MotionPosition edge = forward ? (MotionPosition){0, -1} : (MotionPosition){last, (int)line_at(buffer, last).len};
        found = search_from(buffer, edge, forward, &regex, pattern, match);
        *wrapped = found;
    }
    regex_free(&regex);
    return found;
}

void editor_motion_highlight_search(BufferCore *buffer, int ns, MotionRange match) {
    if (match.end.col <= match.start.col) return;
    Decoration decoration;
    editor_decoration_init(&decoration);
    decoration.row = match.start.row;
    decoration.col_start = match.start.col;
    decoration.col_end = match.end.col;
    decoration.hl_group = str_from_cstr("IncSearch");
    decoration.priority = 100;
    editor_buffer_add_decoration(buffer, ns, &decoration);
}

void editor_motion_push_jump(Pane *pane, const CursorPos *position, int buffer_id) {
    const size_t max_jumplist = 100;
    PaneJumpList *history = &pane->jumplist;
    size_t current = pane->jumplist_index < 0 ? 0 : (size_t)pane->jumplist_index;
    if (current < history->len) history->len = current;
    const JumpEntry *last = history->len ? &history->items[history->len - 1] : NULL;
    if (!last || last->buffer_id != buffer_id || last->pos.row != position->row || last->pos.col != position->col) {
        array_push(history, ((JumpEntry){buffer_id, *position}));
        if (history->len > max_jumplist) array_remove(history, 0);
    }
    pane->jumplist_index = (int)history->len;
}

void editor_motion_record_jump(BufferCore *buffer, Pane *pane, const CursorPos *position) {
    buffer->last_jump_from = *position;
    buffer->has_last_jump = true;
    editor_motion_push_jump(pane, position, pane->buffer_id);
}

bool editor_motion_jump_step(Pane *pane, size_t buffer_count, bool forward) {
    PaneJumpList *history = &pane->jumplist;
    if (!history->len) return false;
    if (forward) {
        if ((int64_t)pane->jumplist_index + 1 >= (int64_t)history->len || pane->jumplist_index < -1) return false;
        ++pane->jumplist_index;
    } else {
        if (pane->jumplist_index >= (int)history->len) {
            // Remember the live location so Ctrl-I can return to it.
            array_push(history, ((JumpEntry){pane->buffer_id, pane->cursor}));
            pane->jumplist_index = (int)history->len - 1;
        }
        if (pane->jumplist_index <= 0) return false;
        --pane->jumplist_index;
    }
    const JumpEntry *entry = &history->items[pane->jumplist_index];
    if (entry->buffer_id >= 0 && (size_t)entry->buffer_id < buffer_count) pane->buffer_id = entry->buffer_id;
    pane->cursor = entry->pos;
    return true;
}

bool editor_motion_mark(const BufferCore *buffer, char command, char mark, CursorPos *target, bool *linewise) {
    *linewise = command == '\'';
    CursorPos pos;
    if (mark == command) {
        if (!buffer->has_last_jump) return false;
        pos = buffer->last_jump_from;
    } else if (!editor_buffer_mark_get(buffer, mark, &pos)) {
        return false;
    }
    if (pos.row < 0 || !buffer->lines.len) pos.row = 0;
    else if ((size_t)pos.row >= buffer->lines.len) pos.row = (int)buffer->lines.len - 1;
    int length = (int)line_at(buffer, pos.row).len;
    if (pos.col > length) pos.col = length;
    if (*linewise) {
        MotionPosition first = editor_motion_first_nonblank(buffer, pos.row);
        pos = (CursorPos){first.row, first.col};
    }
    *target = pos;
    return true;
}

void editor_motion_undo_checkpoint(EditorState *editor, BufferCore *buffer, size_t limit) {
    editor_buffer_undo_checkpoint(buffer, limit);
    ++editor->change_epoch_;
}

bool editor_motion_history_step(EditorState *editor, BufferCore *buffer, size_t limit, bool redo) {
    BufferLineDiff diff = {0};
    if (!editor_buffer_history_step(buffer, redo, limit, &diff)) {
        editor_status_set(editor, sv_from_cstr(redo ? "Already at newest version of the file"
                                                   : "Already at oldest version of the file"));
        return false;
    }
    if (diff.inserted != diff.removed)
        editor_buffer_marks_shift(buffer, (int)diff.start, (int)diff.inserted - (int)diff.removed);
    editor_fold_normalize_if_stale(buffer);
    const BufferUndoStack *remaining = redo ? &buffer->history.redo : &buffer->history.undo;
    editor_status_set(editor, remaining->len ? SV_LIT("") :
                      sv_from_cstr(redo ? "Reached newest version of the file" : "Reached oldest version of the file"));
    return true;
}

static size_t bounded_col(StrView line, int col) {
    if (col <= 0) return 0;
    return (size_t)col < line.len ? (size_t)col : line.len;
}

static StrView row_slice(const BufferCore *buffer, MotionRange range, bool linewise, int row) {
    StrView line = line_at(buffer, row);
    if (linewise) return line;
    size_t first = row == range.start.row ? bounded_col(line, range.start.col) : 0;
    size_t end = row == range.end.row ? bounded_col(line, range.end.col) : line.len;
    return sv_sub(line, first, end > first ? end - first : 0);
}

Str editor_motion_extract_range(const BufferCore *buffer, MotionRange range, bool linewise) {
    Str out = {0};
    if (range.start.row < 0 || (size_t)range.start.row >= buffer->lines.len) return out;
    int last = (int)buffer->lines.len - 1;
    if (range.end.row > last) range.end.row = last;
    for (int row = range.start.row; row <= range.end.row; ++row) {
        if (!linewise && row > range.start.row) str_push(&out, '\n');
        str_append(&out, row_slice(buffer, range, linewise, row));
        if (linewise) str_push(&out, '\n');
    }
    return out;
}

static void update_registers(const BufferCore *buffer, MotionRange range, bool linewise,
                                    bool yank, char name, bool append,
                                    const MotionRegisterOps *ops, void *context) {
    Str extracted = editor_motion_extract_range(buffer, range, linewise);
    StrView text = str_view(&extracted);
    if (!yank) {
        if (linewise || range.start.row != range.end.row) {
            for (char reg = '9'; reg > '1'; --reg) ops->copy(context, reg, reg - 1);
            ops->write(context, '1', text, linewise, false, true);
        } else if (text.len) {
            ops->write(context, '-', text, false, false, true);
        }
    }

    // The filename is read-only, and both clipboard aliases share the unnamed register.
    if (name == '%' || name == '+' || name == '*') name = 0;
    ops->write(context, name ? name : '"', text, linewise, append && name, false);
    if (name && name != '"') ops->copy(context, '"', name);
    ops->sync_clipboard(context);
    if (yank) ops->copy(context, '0', '"');
    str_free(&extracted);
}

static MotionLineEdit delete_range(BufferCore *buffer, MotionRange range, bool linewise) {
    MotionLineEdit edit = {0};
    if (range.start.row < 0 || (size_t)range.start.row >= buffer->lines.len) return edit;
    int last = (int)buffer->lines.len - 1;
    if (range.end.row > last) range.end.row = last;
    if (range.end.row < range.start.row) return edit;
    StrList empty = {0};
    int first = range.start.row, end = range.end.row;
    if (linewise) {
        edit = (MotionLineEdit){first, -(end - first + 1)};
        editor_buffer_lines_splice(&buffer->lines, (size_t)first, (size_t)(-edit.delta), &empty);
    } else if (first == end) {
        Str *line = &buffer->lines.items[first];
        size_t a = bounded_col(str_view(line), range.start.col);
        size_t b = bounded_col(str_view(line), range.end.col);
        if (b > a) str_erase(line, a, b - a);
    } else {
        Str *line = &buffer->lines.items[first];
        StrView tail = line_at(buffer, end);
        str_erase(line, bounded_col(str_view(line), range.start.col), line->len);
        str_append(line, sv_tail(tail, bounded_col(tail, range.end.col)));
        edit = (MotionLineEdit){first + 1, first - end};
        editor_buffer_lines_splice(&buffer->lines, (size_t)edit.row, (size_t)(-edit.delta), &empty);
    }
    buffer->modified = true;
    return edit;
}

void editor_motion_apply_operator(BufferCore *buffer, MotionRange range, bool linewise,
                                  char operation, char name, bool append,
                                  const MotionOperatorOps *ops, void *context) {
    MotionPosition start = range.start, end = range.end;
    if (start.row > end.row || (!linewise && start.row == end.row && start.col > end.col)) {
        range = (MotionRange){end, start};
        start = end;
    }

    MotionPosition cursor = start;
    switch (operation) {
        case 'y':
            update_registers(buffer, range, linewise, true, name, append, &ops->registers, context);
            break;
        case 'u':
        case 'U':
        case '~':
            ops->checkpoint(context);
            editor_motion_case_range(buffer, range, linewise, operation);
            break;
        case '>':
        case '<':
            ops->indent(context, start.row, range.end.row, operation == '>' ? 1 : -1);
            cursor = editor_motion_first_nonblank(buffer, start.row);
            break;
        case 'q': {
            ops->format(context, start.row, range.end.row);
            int last = (int)buffer->lines.len - 1;
            cursor = editor_motion_first_nonblank(buffer, start.row < last ? start.row : last);
            break;
        }
        default: {
            ops->checkpoint(context);
            update_registers(buffer, range, linewise, false, name, append, &ops->registers, context);
            MotionLineEdit edit = delete_range(buffer, range, linewise);
            if (edit.delta) ops->shift(context, edit);
            if (!buffer->lines.len) strlist_push(&buffer->lines, SV_LIT(""));
            break;
        }
    }
    ops->finish(context, cursor, operation == 'c');
}

static char change_case(unsigned char c, char operation) {
    if (operation == 'u' || (operation != 'U' && isupper(c))) return (char)tolower(c);
    if (operation == 'U' || islower(c)) return (char)toupper(c);
    return (char)c;
}

void editor_motion_case_range(BufferCore *buffer, MotionRange range, bool linewise, char operation) {
    if (range.start.row < 0 || (size_t)range.start.row >= buffer->lines.len) return;
    int last = (int)buffer->lines.len - 1;
    if (range.end.row > last) range.end.row = last;
    for (int row = range.start.row; row <= range.end.row; ++row) {
        Str *line = &buffer->lines.items[row];
        size_t first = !linewise && row == range.start.row ? bounded_col(str_view(line), range.start.col) : 0;
        size_t end = !linewise && row == range.end.row ? bounded_col(str_view(line), range.end.col) : line->len;
        for (size_t i = first; i < end; ++i) line->ptr[i] = change_case((unsigned char)line->ptr[i], operation);
    }
    buffer->modified = true;
}

static int horizontal_step(StrView line, int column, int count, bool forward) {
    size_t col = bounded_col(line, column);
    for (int i = 0; i < count; ++i) {
        if (forward) {
            if (col == line.len) break;
            ++col;
            while (col < line.len && ((unsigned char)line.ptr[col] & 0xC0) == 0x80) ++col;
        } else {
            if (!col) break;
            --col;
            while (col && ((unsigned char)line.ptr[col] & 0xC0) == 0x80) --col;
        }
    }
    return (int)col;
}

static MotionPosition counted_motion(const BufferCore *buffer, MotionPosition position, char command, int count) {
    for (int i = 0; i < count; ++i) {
        MotionPosition next = position;
        switch (command) {
            case 'w': case 'W': next = editor_motion_word_forward(buffer, position, command == 'W'); break;
            case 'b': case 'B': next = editor_motion_word_backward(buffer, position, command == 'B'); break;
            case 'e': case 'E': next = editor_motion_word_end_forward(buffer, position, command == 'E'); break;
            case '{': case '}': next = editor_motion_paragraph(buffer, position, command == '}'); break;
            case '(': case ')': next = editor_motion_sentence(buffer, position, command == ')'); break;
        }
        if (same_position(next, position)) break;
        position = next;
    }
    return position;
}

bool editor_motion_resolve(const BufferCore *buffer, const Pane *pane, char command, MotionPosition from,
                           int count, MotionPosition *target, bool *linewise, bool *inclusive) {
    *linewise = false;
    *inclusive = false;
    const int n = count > 0 ? count : 1;
    const int last = (int)buffer->lines.len - 1;
    switch (command) {
        case 'h':
        case 'l':
            *target = (MotionPosition){from.row, horizontal_step(line_at(buffer, from.row), from.col, n, command == 'l')};
            return true;
        case 'j':
        case 'k': {
            int row = from.row;
            int direction = command == 'j' ? 1 : -1;
            for (int i = 0; i < n; ++i) {
                int next = editor_fold_visible_step(buffer, row, direction);
                if (next == row) break;
                row = next;
            }
            *target = (MotionPosition){row, from.col};
            *linewise = true;
            return true;
        }
        case '0': *target = (MotionPosition){from.row, 0}; return true;
        case '^': *target = editor_motion_first_nonblank(buffer, from.row); return true;
        case '$': {
            const int64_t requested = (int64_t)from.row + n - 1;
            const int row = requested < last ? (int)requested : last;
            *target = (MotionPosition){row, (int)line_at(buffer, row).len};
            *inclusive = target->col > 0;
            return true;
        }
        case 'w': case 'W': case 'b': case 'B': case 'e': case 'E':
        case '{': case '}': case '(': case ')':
            *target = counted_motion(buffer, from, command, n);
            *inclusive = command == 'e' || command == 'E';
            return true;
        case '%':
            *target = editor_motion_match_bracket(buffer, from);
            *inclusive = true;
            return true;
        case 'G':
            *target = editor_motion_first_nonblank(buffer, count > 0 && count - 1 < last ? count - 1 : last);
            *linewise = true;
            return true;
        case 'H': case 'L': case 'M': {
            const int64_t top = pane->scroll_row;
            int64_t bottom = top + pane->visible_lines - 1;
            if (bottom > last) bottom = last;
            int64_t row = (top + bottom) / 2;
            if (command == 'H') row = top + n - 1;
            else if (command == 'L') row = bottom - n + 1 > top ? bottom - n + 1 : top;
            if (row > last) row = last;
            *target = editor_motion_first_nonblank(buffer, (int)row);
            *linewise = true;
            return true;
        }
        default: return false;
    }
}

bool editor_motion_find(const BufferCore *buffer, char command, MotionPosition from, char character,
                        int count, MotionPosition *target) {
    StrView line = line_at(buffer, from.row);
    int col = from.col;
    const bool forward = command == 'f' || command == 't';
    const bool till = command == 't' || command == 'T';
    for (int i = 0; i < count; ++i) {
        int step = till && i > 0 ? 2 : 1;
        int64_t from_col = (int64_t)col + (forward ? step : -step);
        size_t found;
        if (forward) {
            if (from_col < 0 || (uint64_t)from_col >= line.len) return false;
            found = sv_find_char(line, character, (size_t)from_col);
        } else {
            if (from_col < 0) return false;
            found = sv_rfind_char(sv_sub(line, 0, (size_t)from_col + 1), character);
        }
        if (found == SV_NPOS) return false;
        col = (int)found + (till ? forward ? -1 : 1 : 0);
    }
    *target = (MotionPosition){from.row, col};
    return true;
}
