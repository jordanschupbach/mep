// Go parser positions and recovery. Copyright 2009 The Go Authors.
// BSD-style license; the full notice is in go_parse.c.

#include "go_parse_state.h"

#include "base/sort.h"

void go_parse_state_init(GoParseState *state, StrView source, bool all_errors, int max_depth) {
    *state = (GoParseState){.size = (int)source.len, .all_errors = all_errors, .max_depth = max_depth};
    go_line_offsets_collect(source, &state->lines);
}

void go_parse_state_free(GoParseState *state) {
    go_ast_storage_free(state->nodes);
    state->nodes = NULL;
    go_parse_errors_free(&state->errors);
    array_free(&state->lines);
}

GoAstStorage *go_parse_nodes(GoParseState *state) {
    if (!state->nodes) state->nodes = go_ast_storage_new();
    return state->nodes;
}

GoAstStorage *go_parse_take_nodes(GoParseState *state) {
    GoAstStorage *nodes = state->nodes;
    state->nodes = NULL;
    return nodes;
}

void go_parse_scanner_error(GoParseState *state, int offset, StrView message) {
    if (offset < 0) offset = 0;
    if (offset > state->size) offset = state->size;
    int line = go_line_of_offset(state->lines.items, state->lines.len, offset);
    GoParseError error = {offset, line, offset - state->lines.items[line - 1] + 1, str_from(message)};
    array_push(&state->errors, error);
}

bool go_parse_syntax_error(GoParseState *state, int pos, StrView message) {
    int offset = pos - 1;
    if (!state->all_errors) {
        size_t count = state->errors.len;
        int line = go_line_of_offset(state->lines.items, state->lines.len, offset);
        if (count && state->errors.items[count - 1].line == line) return true;
        if (count > 10) return false;
    }
    go_parse_scanner_error(state, offset, message);
    return true;
}

static int compare_error(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const GoParseError *left = a, *right = b;
    if (left->line != right->line) return left->line < right->line ? -1 : 1;
    if (left->column != right->column) return left->column < right->column ? -1 : 1;
    return sv_cmp(str_view(&left->message), str_view(&right->message));
}

void go_parse_sort_errors(GoParseState *state) {
    sort_stable(state->errors.items, state->errors.len, sizeof(*state->errors.items), compare_error, NULL);
}

bool go_parse_enter(GoParseState *state, int pos) {
    if (++state->depth <= state->max_depth) return true;
    go_parse_syntax_error(state, pos, SV_LIT("exceeded max nesting depth"));
    return false;
}

void go_parse_leave(GoParseState *state, int levels) {
    state->depth -= levels;
}

bool go_parse_sync(GoParseState *state, int pos, GoToken token, const uint64_t set[2]) {
    if (token >= 128 || (set[token / 64] & (UINT64_C(1) << (token % 64))) == 0) return false;
    if (pos == state->sync_pos && state->sync_count < 10) {
        ++state->sync_count;
        return true;
    }
    if (pos <= state->sync_pos) return false;
    state->sync_pos = pos;
    state->sync_count = 0;
    return true;
}

int go_parse_token_end(StrView source, GoToken token, int pos, int string_end, StrView literal) {
    if (token == GO_TOK_EOF_) return pos;
    if (token == GO_TOK_STRING) return string_end;
    if (token == GO_TOK_SEMICOLON && sv_eq_cstr(literal, "\n")) return pos;
    if (token == GO_TOK_COMMENT && pos > 0 && literal.len >= 2) {
        size_t start = (size_t)(pos - 1);
        if (literal.ptr[1] == '/') {
            size_t end = sv_find_char(source, '\n', start);
            if (end == SV_NPOS) end = source.len;
            if (end > start && source.ptr[end - 1] == '\r') --end;
            return (int)end + 1;
        }
        size_t end = sv_find(source, SV_LIT("*/"), start + 2);
        return (int)(end == SV_NPOS ? source.len : end + 2) + 1;
    }
    if (token == GO_TOK_COMMENT || (token >= GO_TOK_IDENT && token <= GO_TOK_STRING) ||
        token == GO_TOK_ILLEGAL || token == GO_TOK_SEMICOLON) return pos + (int)literal.len;
    return pos + (int)strlen(go_token_string(token));
}
