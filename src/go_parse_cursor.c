// Go parser comment attachment. Copyright 2009 The Go Authors. All rights reserved.
// BSD-style license; the full notice is in go_parse.c.

#include "go_parse_cursor.h"
static void scanner_error(void *ctx, int offset, StrView message) {
    go_parse_scanner_error(ctx, offset, message);
}

void go_parse_cursor_init(GoParseCursor *cursor, GoParseState *state, StrView source, bool parse_comments) {
    cursor->state = state;
    cursor->parse_comments = parse_comments;
    go_scan_init(&cursor->scanner, source, scanner_error, state);
}

void go_parse_cursor_free(GoParseCursor *cursor) {
    str_free(&cursor->literal);
    go_ast_list_free(&cursor->comments.list_);
}

static void scan_token(GoParseCursor *cursor) {
    do {
        GoAstPos string_end = 0;
        cursor->token = go_scan_next(&cursor->scanner, &cursor->pos, &cursor->literal, &string_end);
        if (cursor->token == GO_TOK_STRING) cursor->string_end = string_end;
    } while (cursor->token == GO_TOK_COMMENT && !cursor->parse_comments);
}

static int line_at(const GoParseCursor *cursor, GoAstPos pos) {
    return go_line_of_offset(cursor->state->lines.items, cursor->state->lines.len, pos - 1);
}

static GoAstCommentGroup *consume_group(GoParseCursor *cursor, int gap, int *endline) {
    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    GoAstCommentGroup *group = go_ast_new_node(nodes, GO_AST_CommentGroup);
    *endline = line_at(cursor, cursor->pos);
    while (cursor->token == GO_TOK_COMMENT) {
        int line = line_at(cursor, cursor->pos);
        if (line > *endline + gap) break;
        const StrView text = str_view(&cursor->literal);
        if (text.len >= 2 && text.ptr[1] == '*') {
            for (size_t i = 0; i < text.len; ++i) {
                if (text.ptr[i] == '\n') ++line;
            }
        }
        GoAstComment *comment = go_ast_new_node(nodes, GO_AST_Comment);
        comment->Slash = cursor->pos;
        str_set(&comment->Text.value_, text);
        scan_token(cursor);
        *endline = line;
        go_ast_list_push(&group->List.list_, &comment, sizeof(comment));
    }
    go_ast_list_push(&cursor->comments.list_, &group, sizeof(group));
    return group;
}

void go_parse_cursor_next(GoParseCursor *cursor) {
    cursor->lead_comment = NULL;
    cursor->line_comment = NULL;
    GoAstPos previous = cursor->pos;
    scan_token(cursor);
    if (cursor->token != GO_TOK_COMMENT) return;

    GoAstCommentGroup *group = NULL;
    int endline;
    if (line_at(cursor, cursor->pos) == line_at(cursor, previous)) {
        group = consume_group(cursor, 0, &endline);
        if (line_at(cursor, cursor->pos) != endline || cursor->token == GO_TOK_SEMICOLON ||
            cursor->token == GO_TOK_EOF_) {
            cursor->line_comment = group;
        }
    }
    endline = -1;
    while (cursor->token == GO_TOK_COMMENT) group = consume_group(cursor, 1, &endline);
    if (endline + 1 == line_at(cursor, cursor->pos)) cursor->lead_comment = group;
}
