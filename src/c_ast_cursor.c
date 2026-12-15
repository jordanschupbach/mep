#include "c_ast_cursor.h"

void c_ast_cursor_init(CAstParserCursor *cursor, const CAstFrontendToken *tokens, size_t count) {
    *cursor = (CAstParserCursor){.tokens = tokens};
    if (count) cursor->end = tokens[count - 1].token.span.start;
    array_reserve(&cursor->indices, count);
    for (size_t i = 0; i < count; i++) {
        if (!tokens[i].active || tokens[i].token.directive >= 0 || tokens[i].token.kind == C_AST_END) continue;
        array_push(&cursor->indices, i);
    }
}

void c_ast_cursor_free(CAstParserCursor *cursor) {
    array_free(&cursor->indices);
    *cursor = (CAstParserCursor){0};
}

void c_ast_cursor_peek(void *context, size_t ahead, CAstLexToken *token) {
    const CAstParserCursor *cursor = context;
    if (cursor->position < cursor->indices.len && ahead < cursor->indices.len - cursor->position) {
        *token = cursor->tokens[cursor->indices.items[cursor->position + ahead]].token;
    } else {
        *token = (CAstLexToken){0};
        if (!ahead) token->span.start = cursor->end;
    }
}

void c_ast_cursor_previous_end(const CAstParserCursor *cursor, CPos *position) {
    if (cursor->position) {
        *position = cursor->tokens[cursor->indices.items[cursor->position - 1]].token.span.end;
    } else {
        *position = cursor->indices.len ? cursor->tokens[cursor->indices.items[0]].token.span.start : cursor->end;
    }
}
