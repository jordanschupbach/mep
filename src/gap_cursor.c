#include "gap_cursor.h"

static void append_comment(void *data, GapScanComment comment) {
    GapCursor *cursor = data;
    array_push(&cursor->comments, comment);
}

void gap_cursor_init(GapCursor *cursor, StrView text) {
    *cursor = (GapCursor){.current = -1};
    gap_scan_init(&cursor->scanner, text);
}

void gap_cursor_free(GapCursor *cursor) {
    for (size_t i = 0; i < cursor->tokens.len; i++) str_free(&cursor->tokens.items[i].name);
    for (size_t i = 0; i < cursor->errors.len; i++) str_free(&cursor->errors.items[i].message);
    array_free(&cursor->tokens);
    array_free(&cursor->comments);
    array_free(&cursor->errors);
    gap_scan_free(&cursor->scanner);
}

const GapScanToken *gap_cursor_token(const GapCursor *cursor) {
    return &cursor->tokens.items[cursor->current];
}

const char *gap_cursor_advance(GapCursor *cursor) {
    GapTokenKind previous = cursor->current >= 0 ? gap_cursor_token(cursor)->kind : GAP_TOKEN_Illegal;
    if (previous == GAP_TOKEN_Eof) return NULL;
    bool after_dot = previous == GAP_TOKEN_Dot || previous == GAP_TOKEN_BangDot;
    GapScanToken token = gap_scan_next(&cursor->scanner, after_dot, append_comment, cursor);
    array_push(&cursor->tokens, token);
    cursor->current = (int)(cursor->tokens.len - 1);
    return token.error;
}

const char *gap_cursor_rescan_float(GapCursor *cursor) {
    GapScanToken *token = &cursor->tokens.items[cursor->current];
    while (cursor->comments.len && array_last(&cursor->comments).begin > token->begin) cursor->comments.len--;
    gap_scan_rescan_float(&cursor->scanner, token);
    return token->error;
}

void gap_cursor_error(GapCursor *cursor, StrView message, bool scanner_error) {
    const GapScanToken *token = gap_cursor_token(cursor);
    GapParseError error = {.message = str_from(message), .offset = token->begin, .at_eof = token->kind == GAP_TOKEN_Eof};
    if (scanner_error) {
        error.line = token->line;
        error.col = token->col;
    } else {
        size_t end = error.at_eof ? cursor->scanner.text.len : token->end;
        error.line = gap_scan_line(&cursor->scanner, end);
        error.col = error.at_eof || gap_scan_line(&cursor->scanner, token->begin) != error.line ? -1 : token->col;
    }
    array_push(&cursor->errors, error);
}

bool gap_cursor_matches(const GapCursor *cursor, GapTokenKind expected) {
    GapTokenKind actual = gap_cursor_token(cursor)->kind;
    return actual == expected || (expected == GAP_TOKEN_Semi && actual == GAP_TOKEN_DualSemi);
}

static void advance_recording_error(GapCursor *cursor) {
    const char *error = gap_cursor_advance(cursor);
    if (error) gap_cursor_error(cursor, sv_from_cstr(error), true);
}

void gap_cursor_finish(GapCursor *cursor) {
    while (gap_cursor_token(cursor)->kind != GAP_TOKEN_Eof) advance_recording_error(cursor);
}

static int depth_delta(GapTokenKind kind) {
    switch (kind) {
    case GAP_TOKEN_Function: case GAP_TOKEN_If: case GAP_TOKEN_For: case GAP_TOKEN_While:
    case GAP_TOKEN_Repeat: case GAP_TOKEN_LParen: case GAP_TOKEN_LBracket: case GAP_TOKEN_LBrace:
    case GAP_TOKEN_BangBracket:
        return 1;
    case GAP_TOKEN_End: case GAP_TOKEN_Fi: case GAP_TOKEN_Od: case GAP_TOKEN_Until:
    case GAP_TOKEN_RParen: case GAP_TOKEN_RBracket: case GAP_TOKEN_RBrace:
        return -1;
    default:
        return 0;
    }
}

void gap_cursor_recover(GapCursor *cursor, int start) {
    int depth = 0;
    for (int i = start; i < cursor->current; i++) depth += depth_delta(cursor->tokens.items[i].kind);
    for (;;) {
        GapTokenKind kind = gap_cursor_token(cursor)->kind;
        if (kind == GAP_TOKEN_Eof) return;
        depth += depth_delta(kind);
        if (depth < 0) depth = 0;
        advance_recording_error(cursor);
        if ((kind == GAP_TOKEN_Semi || kind == GAP_TOKEN_DualSemi) && depth == 0) return;
    }
}
