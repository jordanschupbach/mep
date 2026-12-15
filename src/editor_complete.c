#include "editor_complete.h"
#include "editor_state.h"
#include "base/map.h"
#include "base/mem.h"

#include <ctype.h>
#include <limits.h>

static bool word_byte(unsigned char c) {
    return isalnum(c) || c == '_';
}

StrView editor_completion_first_word(StrView line) {
    size_t begin = 0;
    while (begin < line.len && (line.ptr[begin] == ' ' || line.ptr[begin] == '\t')) ++begin;
    size_t end = begin;
    while (end < line.len && word_byte((unsigned char)line.ptr[end])) ++end;
    return sv_sub(line, begin, end - begin);
}

static StrView prefix_at(StrView line, int col, int *start) {
    if (col < 0) col = 0;
    if ((size_t)col > line.len) col = (int)line.len;
    *start = col;
    while (*start > 0 && word_byte((unsigned char)line.ptr[*start - 1])) --*start;
    return sv_sub(line, (size_t)*start, (size_t)(col - *start));
}

void editor_completion_query_free(CompletionQuery *query) {
    str_free(&query->last_prefix);
    str_free(&query->dismissed_prefix);
    query->last_valid = false;
}

void editor_completion_reset_query(CompletionQuery *query) {
    query->last_valid = false;
}

void editor_completion_invalidate(EditorState *state, CompletionQuery *query) {
    editor_completion_reset_query(query);
    state->completion_last_query_time_ = -1e18;
}

bool editor_completion_prepare(EditorState *state, CompletionQuery *query, StrView line,
                               CursorPos cursor, bool note, bool keyword, double now, StrView *prefix, int *start) {
    *prefix = prefix_at(line, cursor.col, start);
    bool triggered = *start > 0 && (line.ptr[*start - 1] == '.' || line.ptr[*start - 1] == '\\');
    bool forced = state->completion_force_row_ == cursor.row && state->completion_force_start_ == *start;
    if (!forced) state->completion_force_row_ = -1;
    if (prefix->len < (note ? 1u : 2u) && !triggered && !keyword && !forced) {
        state->completion_open_ = false;
        editor_completion_reset_query(query);
        return false;
    }

    if (state->completion_dismissed_) {
        if (state->completion_dismissed_row_ == cursor.row && state->completion_dismissed_start_ == *start &&
            sv_eq(str_view(&query->dismissed_prefix), *prefix)) return false;
        state->completion_dismissed_ = false;
    }
    if (query->last_valid && sv_eq(str_view(&query->last_prefix), *prefix)) return false;
    if (now - state->completion_last_query_time_ < 0.05) return false;

    str_set(&query->last_prefix, *prefix);
    query->last_valid = true;
    state->completion_last_query_time_ = now;
    return true;
}

void editor_completion_publish(EditorState *state, int start) {
    state->completion_selected_ = 0;
    state->completion_user_selected_ = false;
    state->completion_word_start_col_ = start;
    state->completion_open_ = true;
}

void editor_completion_select(EditorState *state, size_t count, bool next) {
    if (next) {
        if ((size_t)state->completion_selected_ + 1 < count) ++state->completion_selected_;
    } else if (state->completion_selected_ > 0) {
        --state->completion_selected_;
    }
    state->completion_user_selected_ = true;
}

void editor_completion_dismiss(EditorState *state, CompletionQuery *query, StrView line, CursorPos cursor) {
    state->completion_open_ = false;
    state->completion_force_row_ = -1;
    state->completion_dismissed_ = true;
    state->completion_dismissed_row_ = cursor.row;
    StrView prefix = prefix_at(line, cursor.col, &state->completion_dismissed_start_);
    str_set(&query->dismissed_prefix, prefix);
}

void editor_completion_force(EditorState *state, CompletionQuery *query, StrView line, CursorPos cursor) {
    state->completion_force_row_ = cursor.row;
    prefix_at(line, cursor.col, &state->completion_force_start_);
    state->completion_dismissed_ = false;
    editor_completion_reset_query(query);
    state->completion_last_query_time_ = 0;
}

bool editor_completion_can_accept(EditorState *state, size_t count) {
    if (state->completion_selected_ >= 0 && (size_t)state->completion_selected_ < count) return true;
    state->completion_open_ = false;
    return false;
}

void editor_completion_replace(EditorState *state, BufferCore *buffer, CursorPos *cursor, StrView word) {
    Str *line = &buffer->lines.items[cursor->row];
    size_t end = cursor->col > 0 ? (size_t)cursor->col : 0;
    if (end > line->len) end = line->len;
    size_t from = state->completion_word_start_col_ > 0 ? (size_t)state->completion_word_start_col_ : 0;
    if (from > end) from = end;
    str_erase(line, from, end - from);
    str_insert(line, from, word);
    cursor->col = (int)(from + word.len);
    buffer->modified = true;
    state->completion_open_ = false;
}

typedef struct SnippetSegment {
    bool field, has_default;
    int number;
    Str text;
    StrList choices;
} SnippetSegment;

typedef ARRAY(SnippetSegment) SnippetSegments;

static bool snippet_digit(char c) { return c >= '0' && c <= '9'; }

static void snippet_literal(SnippetSegments *segments, char c) {
    if (!segments->len || array_last(segments).field) array_push(segments, ((SnippetSegment){0}));
    str_push(&array_last(segments).text, c);
}

static bool snippet_number(StrView text, size_t from, size_t *end, int *number) {
    size_t i = from;
    int value = 0;
    while (i < text.len && snippet_digit(text.ptr[i])) {
        int digit = text.ptr[i++] - '0';
        if (value > (INT_MAX - digit) / 10) return false;
        value = value * 10 + digit;
    }
    if (i == from) return false;
    *end = i;
    *number = value;
    return true;
}

static bool snippet_field(StrView line, size_t dollar, size_t *end, SnippetSegment *field) {
    size_t first = dollar + 1;
    bool braced = line.ptr[first] == '{';
    if (braced) ++first;
    size_t delimiter;
    if (!snippet_number(line, first, &delimiter, &field->number)) return false;
    field->field = true;
    if (!braced) {
        *end = delimiter;
        return true;
    }
    if (delimiter == line.len) return false;
    char kind = line.ptr[delimiter];
    if (kind == '}') {
        *end = delimiter + 1;
        return true;
    }
    if (kind == '|') {
        size_t close = sv_find(line, SV_LIT("|}"), delimiter + 1);
        if (close == SV_NPOS) return false;
        StrView choices = sv_sub(line, delimiter + 1, close - delimiter - 1);
        for (;;) {
            size_t comma = sv_find_char(choices, ',', 0);
            strlist_push(&field->choices, comma == SV_NPOS ? choices : sv_sub(choices, 0, comma));
            if (comma == SV_NPOS) break;
            choices = sv_tail(choices, comma + 1);
        }
        str_set(&field->text, str_view(&field->choices.items[0]));
        field->has_default = true;
        *end = close + 2;
        return true;
    }
    if (kind != ':') return false;

    size_t depth = 1;
    for (size_t i = delimiter + 1; i < line.len; ++i) {
        char c = line.ptr[i];
        if (c == '\\' && i + 1 < line.len && line.ptr[i + 1] == '$') {
            str_push(&field->text, '$');
            ++i;
            continue;
        }
        if (c == '{') ++depth;
        if (c == '}' && --depth == 0) {
            field->has_default = true;
            *end = i + 1;
            return true;
        }
        str_push(&field->text, c);
    }
    str_free(&field->text);
    return false;
}

static SnippetSegments snippet_line(StrView line) {
    SnippetSegments segments = ARRAY_INIT;
    for (size_t i = 0; i < line.len;) {
        char c = line.ptr[i];
        if (c == '\\' && i + 1 < line.len && line.ptr[i + 1] == '$') {
            snippet_literal(&segments, '$');
            i += 2;
            continue;
        }
        SnippetSegment field = {0};
        size_t end;
        if (c == '$' && i + 1 < line.len && snippet_field(line, i, &end, &field)) {
            array_push(&segments, field);
            i = end;
        } else {
            snippet_literal(&segments, c);
            ++i;
        }
    }
    return segments;
}

static int field_order(const void *lhs, const void *rhs) {
    const SnippetParsedField *a = lhs;
    const SnippetParsedField *b = rhs;
    int an = a->number ? a->number : INT_MAX;
    int bn = b->number ? b->number : INT_MAX;
    if (an != bn) return an < bn ? -1 : 1;
    return a->order < b->order ? -1 : a->order > b->order;
}

void editor_snippet_parse(const StrView *body, size_t count, SnippetParseResult *out) {
    SnippetSegments *lines = xcalloc(count, sizeof *lines);
    IntMap primary;
    intmap_init(&primary, sizeof(SnippetSegment *));

    for (size_t row = 0; row < count; ++row) {
        lines[row] = snippet_line(body[row]);
        for (size_t i = 0; i < lines[row].len; ++i) {
            SnippetSegment *segment = &lines[row].items[i];
            if (!segment->field) continue;
            bool added;
            SnippetSegment **chosen = intmap_put(&primary, (uint64_t)segment->number, &added);
            if (added || (!(*chosen)->has_default && segment->has_default)) *chosen = segment;
        }
    }

    for (size_t row = 0; row < count; ++row) {
        Str text = {0};
        for (size_t i = 0; i < lines[row].len; ++i) {
            SnippetSegment *segment = &lines[row].items[i];
            if (!segment->field) {
                str_append(&text, str_view(&segment->text));
                continue;
            }
            SnippetSegment *chosen = *(SnippetSegment **)intmap_get(&primary, (uint64_t)segment->number);
            CursorPos start = {.row = (int)row, .col = (int)text.len};
            str_append(&text, str_view(&chosen->text));
            CursorPos end = {.row = (int)row, .col = (int)text.len};
            if (chosen == segment) {
                SnippetParsedField field = {segment->number, start, end, segment->choices, out->fields.len};
                array_push(&out->fields, field);
                segment->choices = (StrList)STRLIST_INIT;
            } else if (segment->number) {
                array_push(&out->mirrors, ((SnippetParsedMirror){segment->number, start, end}));
            }
        }
        strlist_push(&out->lines, str_view(&text));
        str_free(&text);
    }
    if (out->fields.len > 1) qsort(out->fields.items, out->fields.len, sizeof *out->fields.items, field_order);

    intmap_free(&primary);
    for (size_t row = 0; row < count; ++row) {
        for (size_t i = 0; i < lines[row].len; ++i) {
            str_free(&lines[row].items[i].text);
            strlist_free(&lines[row].items[i].choices);
        }
        array_free(&lines[row]);
    }
    free(lines);
}

void editor_snippet_parse_free(SnippetParseResult *result) {
    strlist_free(&result->lines);
    for (size_t i = 0; i < result->fields.len; ++i) strlist_free(&result->fields.items[i].choices);
    array_free(&result->fields);
    array_free(&result->mirrors);
}

static bool before_pos(CursorPos left, CursorPos right) {
    return left.row < right.row || (left.row == right.row && left.col < right.col);
}

static bool equal_pos(CursorPos left, CursorPos right) {
    return left.row == right.row && left.col == right.col;
}

void editor_snippet_map_position(CursorPos *position, const SnippetBufferEdit *edit, bool right_gravity) {
    CursorPos p = *position;
    if (before_pos(p, edit->start)) return;
    if (before_pos(edit->old_end, p)) {
        if (p.row == edit->old_end.row) {
            p.row = edit->new_end.row;
            p.col += edit->new_end.col - edit->old_end.col;
        } else {
            p.row += edit->new_end.row - edit->old_end.row;
        }
    } else {
        bool at_start = equal_pos(p, edit->start);
        bool at_end = equal_pos(p, edit->old_end);
        bool to_end = (at_end && !at_start) || (at_end == at_start && right_gravity);
        p = to_end ? edit->new_end : edit->start;
    }
    *position = p;
}

bool editor_snippet_crosses_region(const SnippetBufferEdit *edit, CursorPos start, CursorPos end) {
    bool crosses_start = before_pos(edit->start, start) && before_pos(start, edit->old_end);
    bool crosses_end = before_pos(edit->start, end) && before_pos(end, edit->old_end);
    bool covers = !before_pos(start, edit->start) && !before_pos(edit->old_end, end) &&
                  before_pos(edit->start, edit->old_end);
    return crosses_start || crosses_end || covers;
}

void editor_snippet_snapshot(StrList *snapshot, const StrList *lines) {
    strlist_free(snapshot);
    for (size_t row = 0; row < lines->len; ++row) strlist_push(snapshot, str_view(&lines->items[row]));
}

static bool same_row(const StrList *before, size_t old_row, const StrList *after, size_t new_row) {
    return sv_eq(str_view(&before->items[old_row]), str_view(&after->items[new_row]));
}

static Str join_window(const StrList *lines, size_t start, size_t end) {
    Str out = {0};
    for (size_t row = start; row < end; ++row) {
        if (row != start) str_push(&out, '\n');
        str_append(&out, str_view(&lines->items[row]));
    }
    return out;
}

static CursorPos window_position(const StrList *lines, size_t row, size_t offset) {
    while (row < lines->len && offset > lines->items[row].len) {
        offset -= lines->items[row].len + 1;
        ++row;
    }
    return (CursorPos){.row = (int)row, .col = (int)offset};
}

bool editor_snippet_diff(const StrList *before, const StrList *after, const CursorPos *cursor_hint,
                         SnippetBufferEdit *edit) {
    size_t first = 0, tail = 0;
    while (first < before->len && first < after->len && same_row(before, first, after, first)) ++first;
    if (first == before->len && before->len == after->len) return false;
    while (tail < before->len - first && tail < after->len - first &&
           same_row(before, before->len - 1 - tail, after, after->len - 1 - tail)) ++tail;

    // Leave a neighbouring row in both windows when an edit adds or removes whole lines.
    while (first == before->len - tail || first == after->len - tail) {
        if (first) --first;
        else if (tail) --tail;
        else break;
    }
    Str old_text = join_window(before, first, before->len - tail);
    Str new_text = join_window(after, first, after->len - tail);
    size_t common = old_text.len < new_text.len ? old_text.len : new_text.len;
    size_t suffix_limit = common;
    if (cursor_hint && cursor_hint->row >= 0 && (size_t)cursor_hint->row >= first &&
        (size_t)cursor_hint->row < after->len - tail) {
        size_t offset = cursor_hint->col > 0 ? (size_t)cursor_hint->col : 0;
        for (size_t row = first; row < (size_t)cursor_hint->row; ++row) offset += after->items[row].len + 1;
        if (offset <= new_text.len && new_text.len - offset < suffix_limit) suffix_limit = new_text.len - offset;
    }
    size_t suffix = 0;
    while (suffix < suffix_limit && old_text.ptr[old_text.len - 1 - suffix] == new_text.ptr[new_text.len - 1 - suffix])
        ++suffix;
    size_t prefix = 0;
    while (prefix < common - suffix && old_text.ptr[prefix] == new_text.ptr[prefix]) ++prefix;

    edit->start = window_position(before, first, prefix);
    edit->old_end = window_position(before, first, old_text.len - suffix);
    edit->new_end = window_position(after, first, new_text.len - suffix);
    str_free(&old_text);
    str_free(&new_text);
    return true;
}

void editor_snippet_replace(BufferCore *buffer, CursorPos start, CursorPos end, StrView text, SnippetBufferEdit *edit) {
    StrView head = sv_sub(str_view(&buffer->lines.items[start.row]), 0, (size_t)start.col);
    StrView tail = sv_tail(str_view(&buffer->lines.items[end.row]), (size_t)end.col);
    StrList replacement = STRLIST_INIT;
    strlist_push(&replacement, head);
    for (;;) {
        size_t next = sv_find_char(text, '\n', 0);
        StrView piece = next == SV_NPOS ? text : sv_sub(text, 0, next);
        str_append(&replacement.items[replacement.len - 1], piece);
        if (next == SV_NPOS) break;
        text = sv_tail(text, next + 1);
        strlist_push(&replacement, SV_LIT(""));
    }
    Str *last = &replacement.items[replacement.len - 1];
    *edit = (SnippetBufferEdit){.start = start, .old_end = end,
        .new_end = {.row = start.row + (int)replacement.len - 1, .col = (int)last->len}};
    str_append(last, tail);
    editor_buffer_lines_splice(&buffer->lines, (size_t)start.row, (size_t)(end.row - start.row + 1), &replacement);
}

static SnippetPosition place_stop(CursorPos parsed, int row, int first_indent, int continuation_indent) {
    return (SnippetPosition){row + parsed.row,
                             parsed.col + (parsed.row ? continuation_indent : first_indent)};
}

void editor_snippet_session_push(SnippetSessions *sessions, SnippetParseResult *parsed, int buffer_id, int row,
                                int first_indent, int continuation_indent, const SnippetBufferEdit *edit) {
    SnippetSession session = {
        .buffer_id = buffer_id,
        .region_s = {edit->start.row, edit->start.col},
        .region_e = {edit->new_end.row, edit->new_end.col},
    };
    for (size_t i = 0; i < parsed->fields.len; ++i) {
        SnippetParsedField *field = &parsed->fields.items[i];
        SnippetSessionStop stop = {
            .num = field->number,
            .s = place_stop(field->start, row, first_indent, continuation_indent),
            .e = place_stop(field->end, row, first_indent, continuation_indent),
            .choices = field->choices,
        };
        field->choices = (StrList)STRLIST_INIT;
        array_push(&session.stops, stop);
    }
    for (size_t i = 0; i < parsed->mirrors.len; ++i) {
        const SnippetParsedMirror *mirror = &parsed->mirrors.items[i];
        SnippetSessionMirror placed = {
            .num = mirror->number,
            .s = place_stop(mirror->start, row, first_indent, continuation_indent),
            .e = place_stop(mirror->end, row, first_indent, continuation_indent),
        };
        array_push(&session.mirrors, placed);
    }
    if (!session.stops.len || array_last(&session.stops).num != 0)
        array_push(&session.stops, ((SnippetSessionStop){.s = session.region_e, .e = session.region_e}));
    array_push(sessions, session);
}

void editor_snippet_sessions_truncate(SnippetSessions *sessions, size_t count) {
    while (sessions->len > count) {
        SnippetSession *session = &sessions->items[--sessions->len];
        for (size_t i = 0; i < session->stops.len; ++i) strlist_free(&session->stops.items[i].choices);
        array_free(&session->stops);
        array_free(&session->mirrors);
    }
}

void editor_snippet_sessions_free(SnippetSessions *sessions) {
    editor_snippet_sessions_truncate(sessions, 0);
    array_free(sessions);
}

static void map_snippet_pos(SnippetPosition *position, const SnippetBufferEdit *edit, bool right_gravity) {
    CursorPos cursor = {.row = position->row, .col = position->col};
    editor_snippet_map_position(&cursor, edit, right_gravity);
    *position = (SnippetPosition){cursor.row, cursor.col};
}

void editor_snippet_sessions_apply(SnippetSessions *sessions, const SnippetBufferEdit *edit) {
    for (size_t i = 0; i < sessions->len; ++i) {
        SnippetSession *session = &sessions->items[i];
        for (size_t j = 0; j < session->stops.len; ++j) {
            SnippetSessionStop *stop = &session->stops.items[j];
            bool current = (int)j == session->index;
            bool empty = stop->s.row == stop->e.row && stop->s.col == stop->e.col;
            map_snippet_pos(&stop->s, edit, !current);
            map_snippet_pos(&stop->e, edit, current || empty);
        }
        for (size_t j = 0; j < session->mirrors.len; ++j) {
            SnippetSessionMirror *mirror = &session->mirrors.items[j];
            bool empty = mirror->s.row == mirror->e.row && mirror->s.col == mirror->e.col;
            map_snippet_pos(&mirror->s, edit, true);
            map_snippet_pos(&mirror->e, edit, empty);
        }
        map_snippet_pos(&session->region_s, edit, false);
        map_snippet_pos(&session->region_e, edit, true);
    }
}

void editor_snippet_choose(SnippetSessionStop *stop, int direction) {
    if (!stop->choices.len) return;
    int count = (int)stop->choices.len;
    int remainder = (int)(((int64_t)stop->choice + direction) % count);
    stop->choice = remainder < 0 ? remainder + count : remainder;
}
