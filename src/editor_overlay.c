#include "editor_overlay.h"
#include "editor_state.h"

#include <ctype.h>
#include <limits.h>

void editor_overlay_restore(EditorState *state) {
    state->mode_ = state->overlay_previous_mode_;
}

void editor_overlay_begin_prompt(EditorState *state, Str *input, StrView initial, int callback, bool masked) {
    state->overlay_previous_mode_ = state->mode_;
    str_set(input, initial);
    state->prompt_cursor_ = input->len;
    state->prompt_callback_ref_ = callback;
    state->prompt_masked_ = masked;
    state->mode_ = EDITOR_MODE_PROMPT;
}

void editor_overlay_begin_confirm(EditorState *state, int callback, bool default_yes, bool danger) {
    state->overlay_previous_mode_ = state->mode_;
    state->confirm_default_yes_ = default_yes;
    state->confirm_danger_ = danger;
    state->confirm_callback_ref_ = callback;
    state->mode_ = EDITOR_MODE_CONFIRM;
}

void editor_overlay_begin_select(EditorState *state, int callback, int key_callback) {
    state->overlay_previous_mode_ = state->mode_;
    state->select_index_ = 0;
    state->select_callback_ref_ = callback;
    state->select_on_key_ref_ = key_callback;
    state->mode_ = EDITOR_MODE_SELECT;
}

OverlayDecision editor_overlay_decide(bool escape, bool enter) {
    if (escape) return OVERLAY_CANCEL;
    if (enter) return OVERLAY_ACCEPT;
    return OVERLAY_PENDING;
}

static bool continuation(char c) {
    return ((unsigned char)c & 0xc0) == 0x80;
}

static size_t previous_byte(StrView text, size_t cursor) {
    if (!cursor) return 0;
    --cursor;
    while (cursor && continuation(text.ptr[cursor])) --cursor;
    return cursor;
}

static size_t next_byte(StrView text, size_t cursor) {
    if (cursor == text.len) return cursor;
    ++cursor;
    while (cursor < text.len && continuation(text.ptr[cursor])) ++cursor;
    return cursor;
}

void editor_overlay_prompt_edit(Str *text, size_t *cursor, OverlayPromptKeys keys, StrView clipboard) {
    if (*cursor > text->len) *cursor = text->len;
    if (clipboard.len) {
        Str pasted = {0};
        for (size_t i = 0; i < clipboard.len; ++i)
            if (clipboard.ptr[i] != '\n' && clipboard.ptr[i] != '\r') str_push(&pasted, clipboard.ptr[i]);
        str_insert(text, *cursor, str_view(&pasted));
        *cursor += pasted.len;
        str_free(&pasted);
    }
    if (keys.clear_to_start) {
        str_erase(text, 0, *cursor);
        *cursor = 0;
    }
    if (keys.left) *cursor = previous_byte(str_view(text), *cursor);
    if (keys.right) *cursor = next_byte(str_view(text), *cursor);
    if (keys.home) *cursor = 0;
    if (keys.end) *cursor = text->len;
    if (keys.backspace && *cursor) {
        size_t position = previous_byte(str_view(text), *cursor);
        str_erase(text, position, *cursor - position);
        *cursor = position;
    }
    if (keys.del && *cursor < text->len)
        str_erase(text, *cursor, next_byte(str_view(text), *cursor) - *cursor);
}

void editor_overlay_prompt_type(Str *text, size_t *cursor, int codepoint) {
    if (codepoint < 32 || codepoint == 127) return;
    char bytes[4];
    size_t width = utf8_encode((uint32_t)codepoint, bytes);
    str_insert(text, *cursor, sv_make(bytes, width));
    *cursor += width;
}

OverlayDecision editor_overlay_confirm(bool escape, bool enter, bool default_yes, int codepoint) {
    if (escape) return OVERLAY_CANCEL;
    if (enter) return default_yes ? OVERLAY_ACCEPT : OVERLAY_CANCEL;
    if (codepoint == 'y' || codepoint == 'Y') return OVERLAY_ACCEPT;
    if (codepoint == 'n' || codepoint == 'N') return OVERLAY_CANCEL;
    return OVERLAY_PENDING;
}

static void step_selection(EditorState *state, const OverlaySelectOps *ops, void *context, bool next) {
    if (next) {
        if ((size_t)state->select_index_ + 1 < ops->count(context)) ++state->select_index_;
    } else if (state->select_index_ > 0) {
        --state->select_index_;
    }
}

OverlayDecision editor_overlay_select(EditorState *state, OverlaySelectKeys keys,
                                      const OverlaySelectOps *ops, void *context) {
    OverlayDecision decision = editor_overlay_decide(keys.escape, keys.enter);
    if (decision != OVERLAY_PENDING) return decision;
    if (keys.ctrl_next) step_selection(state, ops, context, true);
    if (keys.ctrl_previous) step_selection(state, ops, context, false);
    for (int cp = ops->next_char(context); cp > 0; cp = ops->next_char(context)) {
        if (cp == 'j' || cp == 'k') {
            step_selection(state, ops, context, cp == 'j');
        } else if (cp >= 32 && cp < 127 && state->select_on_key_ref_ &&
                   ops->key(context, state->select_on_key_ref_, (char)cp, state->select_index_ + 1) &&
                   state->mode_ == EDITOR_MODE_SELECT) {
            return OVERLAY_HANDLED;
        }
    }
    if (keys.down) step_selection(state, ops, context, true);
    if (keys.up) step_selection(state, ops, context, false);
    return OVERLAY_PENDING;
}

OverlayPreviewAction editor_overlay_preview(const EditorState *state, bool dismiss, bool has_leader,
                                            int (*next_char)(void *), void *context) {
    bool action = false, leader = false;
    for (int cp = next_char(context); cp != 0; cp = next_char(context)) {
        dismiss = true;
        if (state->preview_action_key_ && cp == state->preview_action_key_) action = true;
        if (has_leader && cp == state->leader_key_) leader = true;
    }
    if (action) return OVERLAY_PREVIEW_ACTION;
    if (leader) return OVERLAY_PREVIEW_LEADER;
    return dismiss ? OVERLAY_PREVIEW_DISMISS : OVERLAY_PREVIEW_KEEP;
}

int editor_overlay_choice_step(int current, int count, int direction) {
    if (count <= 0) return -1;
    int result = (int)(((int64_t)current + direction) % count);
    return result < 0 ? result + count : result;
}

int editor_overlay_visible_choice(const int *matches, size_t count, int current, int direction) {
    if (!count) return -1;
    for (size_t i = 0; i < count; ++i) {
        if (matches[i] == current) {
            if (!direction) return current;
            return matches[editor_overlay_choice_step((int)i, (int)count, direction)];
        }
    }
    return direction < 0 ? matches[count - 1] : matches[0];
}

static size_t wide_caret(StrView text, size_t caret, bool down, const OverlaySettingsOps *ops, void *context) {
    size_t count = ops->wide_count(context);
    if (!count) return caret;
    size_t start, len;
    ops->wide_span(context, count - 1, &start, &len);
    if (start + len != text.len) return caret;

    size_t row = count, origin = 0;
    for (size_t i = 0; i < count; ++i) {
        ops->wide_span(context, i, &start, &len);
        if (caret >= start && caret <= start + len) {
            row = i;
            origin = start;
        }
    }
    if (row == count) return caret;
    if (down && row + 1 == count) return text.len;
    if (!down && !row) return 0;
    size_t target = down ? row + 1 : row - 1;
    size_t column = 0;
    for (size_t at = origin; at < caret; at = next_byte(text, at)) ++column;
    ops->wide_span(context, target, &start, &len);
    size_t end = start + len;
    if (target + 1 < count) end = previous_byte(text, end);
    while (column && start < end) {
        start = next_byte(text, start);
        --column;
    }
    return start < end ? start : end;
}

static void settings_dropdown(EditorState *state, Str *filter, OverlaySettingsKeys keys,
                              OverlaySettingRow row, const OverlaySettingsOps *ops, void *context) {
    if (keys.escape || keys.enter) {
        if (!keys.escape && state->org_settings_list_index_ < 0 && !row.allow_custom) return;
        ops->action(context, OVERLAY_SETTINGS_LIST_CLOSE, !keys.escape);
        return;
    }
    if (keys.edit.backspace && filter->len) {
        str_truncate(filter, previous_byte(str_view(filter), filter->len));
        ops->action(context, OVERLAY_SETTINGS_LIST_CLAMP, 0);
    }
    if (keys.ctrl_next || keys.down) ops->action(context, OVERLAY_SETTINGS_LIST_STEP, 1);
    if (keys.ctrl_previous || keys.up) ops->action(context, OVERLAY_SETTINGS_LIST_STEP, -1);
    for (int cp = ops->next_char(context); cp != 0; cp = ops->next_char(context)) {
        if (cp < 32 || cp > 0x10ffff) continue;
        str_push_codepoint(filter, (uint32_t)cp);
        ops->action(context, OVERLAY_SETTINGS_LIST_CLAMP, 0);
    }
}

static void settings_edit(EditorState *state, Str *pending, OverlaySettingsKeys keys,
                          OverlaySettingRow row, const OverlaySettingsOps *ops, void *context) {
    if (keys.escape || keys.enter) {
        ops->action(context, OVERLAY_SETTINGS_COMMIT, 0);
        return;
    }
    size_t *caret = &state->org_settings_pending_cursor_;
    if (*caret > pending->len) *caret = pending->len;
    bool typed = row.kind == OVERLAY_SETTING_TEXT || row.kind == OVERLAY_SETTING_NUMBER;
    if (typed) {
        OverlayPromptKeys motion = keys.edit;
        motion.backspace = motion.del = false;
        editor_overlay_prompt_edit(pending, caret, motion, (StrView){0});
        if (row.wide && (keys.down || keys.up))
            *caret = wide_caret(str_view(pending), *caret, keys.down, ops, context);
        OverlayPromptKeys deletion = {.backspace = keys.edit.backspace, .del = keys.edit.del};
        editor_overlay_prompt_edit(pending, caret, deletion, (StrView){0});
    }
    if (keys.ctrl_next || (keys.down && !row.wide)) ops->action(context, OVERLAY_SETTINGS_STAGE, 1);
    if (keys.ctrl_previous || (keys.up && !row.wide)) ops->action(context, OVERLAY_SETTINGS_STAGE, -1);
    for (int cp = ops->next_char(context); cp != 0; cp = ops->next_char(context)) {
        if (!typed) {
            if (cp == 'j' || cp == 'l') ops->action(context, OVERLAY_SETTINGS_STAGE, 1);
            else if (cp == 'k' || cp == 'h') ops->action(context, OVERLAY_SETTINGS_STAGE, -1);
            continue;
        }
        if (row.kind == OVERLAY_SETTING_NUMBER) {
            if (cp == 'j' || cp == 'k') {
                ops->action(context, OVERLAY_SETTINGS_STAGE, cp == 'j' ? -1 : 1);
                continue;
            }
            if (!((cp >= '0' && cp <= '9') || cp == '.' || cp == '-' || cp == '+')) continue;
        }
        if (cp < 32 || cp > 0x10ffff) continue;
        char bytes[4];
        size_t len = utf8_encode((uint32_t)cp, bytes);
        str_insert(pending, *caret, sv_make(bytes, len));
        *caret += len;
    }
}

static void settings_move(EditorState *state, const OverlaySettingsOps *ops, void *context, bool down) {
    if (down) {
        int last = ops->count(context) - 1;
        state->org_settings_index_ = state->org_settings_index_ < last ? state->org_settings_index_ + 1 : last;
    } else {
        state->org_settings_index_ = state->org_settings_index_ > 0 ? state->org_settings_index_ - 1 : 0;
    }
}

void editor_overlay_settings(EditorState *state, Str *pending, Str *filter, OverlaySettingsKeys keys,
                             const OverlaySettingsOps *ops, void *context) {
    int count = ops->count(context);
    if (!count) {
        ops->action(context, OVERLAY_SETTINGS_CLOSE, 0);
        return;
    }
    if (state->org_settings_list_open_ || state->org_settings_editing_) {
        OverlaySettingRow row = {0};
        if (state->org_settings_index_ >= 0 && state->org_settings_index_ < count)
            ops->row(context, state->org_settings_index_, &row);
        if (state->org_settings_list_open_) settings_dropdown(state, filter, keys, row, ops, context);
        else settings_edit(state, pending, keys, row, ops, context);
        return;
    }
    if (keys.escape || keys.enter) {
        ops->action(context, keys.escape ? OVERLAY_SETTINGS_CLOSE : OVERLAY_SETTINGS_SELECT, 0);
        return;
    }
    if (keys.down) settings_move(state, ops, context, true);
    if (keys.up) settings_move(state, ops, context, false);
    if (keys.ctrl_next) ops->action(context, OVERLAY_SETTINGS_APPLY, 1);
    if (keys.ctrl_previous) ops->action(context, OVERLAY_SETTINGS_APPLY, -1);
    for (int cp = ops->next_char(context); cp != 0; cp = ops->next_char(context)) {
        switch (cp) {
            case 'j': case 'l': settings_move(state, ops, context, true); break;
            case 'k': case 'h': settings_move(state, ops, context, false); break;
            case 'g': state->org_settings_index_ = 0; break;
            case 'G': state->org_settings_index_ = ops->count(context) - 1; break;
            case 'i': ops->action(context, OVERLAY_SETTINGS_SELECT, 0); return;
            case 'd': case 'x': ops->action(context, OVERLAY_SETTINGS_CLEAR, 0); return;
            case 'q': ops->action(context, OVERLAY_SETTINGS_CLOSE, 0); return;
            default: break;
        }
    }
}

size_t editor_overlay_match_sequence(StrView prefix, size_t count, OverlaySequenceAt sequence_at,
                                     const void *context, bool *has_prefix) {
    *has_prefix = false;
    for (size_t i = 0; i < count; ++i) {
        StrView candidate = sequence_at(context, i);
        if (!sv_starts_with(candidate, prefix)) continue;
        *has_prefix = true;
        if (candidate.len == prefix.len) return i;
    }
    return SV_NPOS;
}

static const char hint_labels[] = "asdfghjklqwertyuiopzxcvbnm";
enum { HINT_LABEL_COUNT = sizeof hint_labels - 1 };

static int visible_end(OverlayJumpPane pane) {
    int64_t end = (int64_t)pane.first_row + (pane.visible_lines > 0 ? pane.visible_lines : 1);
    return end < (int64_t)pane.lines->len ? (int)end : (int)pane.lines->len;
}

void editor_overlay_hint_matches(OverlayJumpPane pane, char target, OverlayJumpMatches *out) {
    int limit = visible_end(pane);
    for (int row = pane.first_row > 0 ? pane.first_row : 0; row < limit; ++row) {
        StrView line = str_view(&pane.lines->items[row]);
        for (size_t col = 0; col < line.len; ++col) {
            if (line.ptr[col] != target) continue;
            OverlayJumpMatch match = {.pane_id = pane.pane_id, .row = row, .col = (int)col};
            size_t index = out->len;
            if (index < HINT_LABEL_COUNT) match.label[0] = hint_labels[index];
            else {
                size_t rest = index - HINT_LABEL_COUNT;
                match.label[0] = hint_labels[(rest / HINT_LABEL_COUNT) % HINT_LABEL_COUNT];
                match.label[1] = hint_labels[rest % HINT_LABEL_COUNT];
            }
            array_push(out, match);
        }
    }
}

typedef struct OrderedJumpMatch {
    OverlayJumpMatch match;
    int64_t row_distance, col_distance;
} OrderedJumpMatch;

typedef ARRAY(OrderedJumpMatch) OrderedJumpMatches;

static int compare_jump_match(const void *lhs, const void *rhs) {
    const OrderedJumpMatch *a = lhs, *b = rhs;
    if (a->row_distance != b->row_distance) return a->row_distance < b->row_distance ? -1 : 1;
    if (a->col_distance != b->col_distance) return a->col_distance < b->col_distance ? -1 : 1;
    if (a->match.row != b->match.row) return a->match.row < b->match.row ? -1 : 1;
    return a->match.col < b->match.col ? -1 : a->match.col > b->match.col;
}

static unsigned char jump_fold(unsigned char c, bool sensitive) {
    return sensitive ? c : (unsigned char)tolower(c);
}

void editor_overlay_quick_matches(const OverlayJumpPane *panes, size_t count, StrView query, OverlayJumpMatches *out) {
    if (!query.len) return;
    bool sensitive = false;
    for (size_t i = 0; i < query.len; ++i)
        if (isupper((unsigned char)query.ptr[i])) sensitive = true;
    bool following[UCHAR_MAX + 1] = {false};
    OrderedJumpMatches pane_matches = ARRAY_INIT;
    for (size_t i = 0; i < count; ++i) {
        OverlayJumpPane pane = panes[i];
        if (pane.first_row < 0) pane.first_row = 0;
        int limit = visible_end(pane);
        for (int row = pane.first_row; row < limit; ++row) {
            StrView line = str_view(&pane.lines->items[row]);
            if (query.len > line.len) continue;
            for (size_t col = 0; col <= line.len - query.len; ++col) {
                bool hit = true;
                for (size_t k = 0; k < query.len && hit; ++k)
                    hit = jump_fold((unsigned char)line.ptr[col + k], sensitive) ==
                          jump_fold((unsigned char)query.ptr[k], sensitive);
                if (!hit) continue;
                OrderedJumpMatch match = {
                    .match = {.pane_id = pane.pane_id, .row = row, .col = (int)col},
                    .row_distance = (int64_t)row - pane.cursor_row,
                    .col_distance = (int64_t)col - pane.cursor_col,
                };
                if (match.row_distance < 0) match.row_distance = -match.row_distance;
                if (match.col_distance < 0) match.col_distance = -match.col_distance;
                array_push(&pane_matches, match);
                if (col + query.len < line.len)
                    following[jump_fold((unsigned char)line.ptr[col + query.len], sensitive)] = true;
            }
        }
        if (pane_matches.len > 1)
            qsort(pane_matches.items, pane_matches.len, sizeof *pane_matches.items, compare_jump_match);
        for (size_t j = 0; j < pane_matches.len; ++j) array_push(out, pane_matches.items[j].match);
        array_clear(&pane_matches);
    }
    array_free(&pane_matches);

    // A key that could extend any match cannot be a jump label.
    size_t index = 0;
    for (size_t i = 0; i < HINT_LABEL_COUNT && index < out->len; ++i) {
        char label = hint_labels[i];
        if (!following[(unsigned char)label]) out->items[index++].label[0] = label;
    }
}

void editor_overlay_jump_matches_free(OverlayJumpMatches *matches) {
    array_free(matches);
}

Str editor_overlay_normalize_sequence(StrView sequence) {
    static const struct {
        const char *spelling;
        char key;
    } aliases[] = {{"<cr>", '\r'}, {"<return>", '\r'}, {"<enter>", '\r'}, {"<space>", ' '}, {"<spc>", ' '}};
    Str out = {0};
    for (size_t i = 0; i < sequence.len;) {
        bool matched = false;
        if (sequence.ptr[i] == '<') {
            for (size_t k = 0; k < sizeof aliases / sizeof aliases[0]; ++k) {
                StrView alias = sv_from_cstr(aliases[k].spelling);
                if (alias.len > sequence.len - i) continue;
                size_t n = 0;
                while (n < alias.len && tolower((unsigned char)sequence.ptr[i + n]) == alias.ptr[n]) ++n;
                if (n != alias.len) continue;
                str_push(&out, aliases[k].key);
                i += n;
                matched = true;
                break;
            }
        }
        if (!matched) str_push(&out, sequence.ptr[i++]);
    }
    return out;
}

Str editor_overlay_display_sequence(StrView sequence) {
    Str out = {0};
    for (size_t i = 0; i < sequence.len; ++i) {
        char key = sequence.ptr[i];
        if (key == '\r') str_append(&out, SV_LIT("<CR>"));
        else if (key == ' ') str_append(&out, SV_LIT("<Space>"));
        else str_push(&out, key);
    }
    return out;
}

void editor_overlay_roam_edit(Str *query, int *selected, bool backspace, bool next, bool previous,
                              const OverlayRoamOps *ops, void *context) {
    bool changed = backspace && query->len;
    if (changed) str_truncate(query, query->len - 1);

    int count = ops->count(context);
    if (next && count > 0) *selected = editor_overlay_choice_step(*selected, count, 1);
    if (previous && count > 0) *selected = editor_overlay_choice_step(*selected, count, -1);
    for (int cp = ops->next_char(context); cp > 0; cp = ops->next_char(context)) {
        if (cp >= 32 && cp < 127) {
            str_push(query, (char)cp);
            changed = true;
        }
    }
    if (changed) {
        count = ops->count(context);
        if (*selected < 0 || count <= 0) *selected = 0;
        else if (*selected >= count) *selected = count - 1;
    }
}

void editor_overlay_hover_enter(EditorState *state) {
    state->overlay_previous_mode_ = state->mode_;
    state->hover_focus_row_ = 0;
    state->hover_focus_col_ = 0;
    state->hover_focus_scroll_ = 0;
    state->hover_focus_pending_g_ = false;
    state->hover_focus_pending_y_ = false;
    state->hover_focus_selecting_ = false;
    state->hover_focus_select_linewise_ = false;
    state->mode_ = EDITOR_MODE_HOVER_FOCUS;
}

static StrList hover_lines(StrView text) {
    StrList lines = STRLIST_INIT;
    for (;;) {
        size_t newline = sv_find_char(text, '\n', 0);
        strlist_push(&lines, newline == SV_NPOS ? text : sv_sub(text, 0, newline));
        if (newline == SV_NPOS) return lines;
        text = sv_tail(text, newline + 1);
    }
}

static int hover_clamp(int value, int maximum) {
    if (value <= 0 || maximum <= 0) return 0;
    return value < maximum ? value : maximum;
}

static void hover_move(EditorState *state, const StrList *lines, int dy, int dx) {
    state->hover_focus_row_ = hover_clamp(state->hover_focus_row_ + dy, (int)lines->len - 1);
    const Str *line = &lines->items[state->hover_focus_row_];
    state->hover_focus_col_ = hover_clamp(state->hover_focus_col_ + dx, (int)line->len - 1);
}

static void hover_select(EditorState *state, bool linewise) {
    if (state->hover_focus_selecting_ && state->hover_focus_select_linewise_ == linewise) {
        state->hover_focus_selecting_ = false;
        return;
    }
    state->hover_focus_selecting_ = true;
    state->hover_focus_select_linewise_ = linewise;
    state->hover_focus_select_anchor_row_ = state->hover_focus_row_;
    state->hover_focus_select_anchor_col_ = state->hover_focus_col_;
}

static void hover_yank(const EditorState *state, const StrList *lines, CursorPos start, bool linewise,
                       const OverlayHoverOps *ops, void *context) {
    CursorPos end = {.row = state->hover_focus_row_, .col = state->hover_focus_col_};
    if (start.row > end.row || (start.row == end.row && start.col > end.col)) {
        CursorPos swap = start;
        start = end;
        end = swap;
    }
    Str result = {0};
    for (int row = start.row; row <= end.row; ++row) {
        StrView text = str_view(&lines->items[row]);
        size_t first = !linewise && row == start.row ? (size_t)start.col : 0;
        size_t limit = !linewise && row == end.row ? (size_t)end.col + 1 : text.len;
        if (limit > text.len) limit = text.len;
        if (limit > first) str_append(&result, sv_sub(text, first, limit - first));
        if (linewise || row != end.row) str_push(&result, '\n');
    }
    ops->yank(context, str_view(&result), linewise);
    str_free(&result);
}

void editor_overlay_hover_input(EditorState *state, StrView text, OverlayHoverKeys keys,
                                const OverlayHoverOps *ops, void *context) {
    if (keys.escape) {
        state->hover_focus_pending_g_ = false;
        state->hover_focus_pending_y_ = false;
        if (state->hover_focus_selecting_) state->hover_focus_selecting_ = false;
        else ops->leave(context, false);
        return;
    }
    StrList lines = hover_lines(text);
    if (keys.down) hover_move(state, &lines, 1, 0);
    if (keys.up) hover_move(state, &lines, -1, 0);
    if (keys.left) hover_move(state, &lines, 0, -1);
    if (keys.right) hover_move(state, &lines, 0, 1);

    for (int cp = ops->next_char(context); cp != 0; cp = ops->next_char(context)) {
        if (state->hover_focus_pending_g_) {
            state->hover_focus_pending_g_ = false;
            if (cp == 'g') {
                state->hover_focus_row_ = 0;
                hover_move(state, &lines, 0, 0);
            }
            continue;
        }
        if (state->hover_focus_pending_y_) {
            state->hover_focus_pending_y_ = false;
            if (cp == 'y')
                hover_yank(state, &lines, (CursorPos){.row = state->hover_focus_row_, .col = state->hover_focus_col_},
                           true, ops, context);
            continue;
        }
        switch (cp) {
            case 'h': hover_move(state, &lines, 0, -1); break;
            case 'l': hover_move(state, &lines, 0, 1); break;
            case 'j': hover_move(state, &lines, 1, 0); break;
            case 'k': hover_move(state, &lines, -1, 0); break;
            case '0': state->hover_focus_col_ = 0; break;
            case '$': state->hover_focus_col_ = hover_clamp(INT_MAX, (int)lines.items[state->hover_focus_row_].len - 1); break;
            case 'g': state->hover_focus_pending_g_ = true; break;
            case 'G':
                state->hover_focus_row_ = (int)lines.len - 1;
                hover_move(state, &lines, 0, 0);
                break;
            case 'v': case 'V': hover_select(state, cp == 'V'); break;
            case 'y':
                if (state->hover_focus_selecting_) {
                    hover_yank(state, &lines, (CursorPos){.row = state->hover_focus_select_anchor_row_,
                                                        .col = state->hover_focus_select_anchor_col_},
                               state->hover_focus_select_linewise_, ops, context);
                    state->hover_focus_selecting_ = false;
                } else {
                    state->hover_focus_pending_y_ = true;
                }
                break;
            case 'q':
                state->hover_focus_pending_g_ = false;
                state->hover_focus_pending_y_ = false;
                state->hover_focus_selecting_ = false;
                strlist_free(&lines);
                ops->leave(context, true);
                return;
            default: break;
        }
    }

    if (state->hover_focus_row_ < state->hover_focus_scroll_)
        state->hover_focus_scroll_ = state->hover_focus_row_;
    if (state->hover_focus_row_ >= state->hover_focus_scroll_ + state->hover_visible_rows_)
        state->hover_focus_scroll_ = state->hover_focus_row_ - state->hover_visible_rows_ + 1;
    strlist_free(&lines);
}
