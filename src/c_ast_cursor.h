#ifndef MEP_C_AST_CURSOR_H
#define MEP_C_AST_CURSOR_H

#include "c_ast_frontend.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CAstParserCursor {
    const CAstFrontendToken *tokens;
    ARRAY(size_t) indices;
    size_t position;
    CPos end;
} CAstParserCursor;

// Borrows the front-end records and owns the active-token index.
void c_ast_cursor_init(CAstParserCursor *cursor, const CAstFrontendToken *tokens, size_t count);
void c_ast_cursor_free(CAstParserCursor *cursor);
void c_ast_cursor_peek(void *context, size_t ahead, CAstLexToken *token);
void c_ast_cursor_previous_end(const CAstParserCursor *cursor, CPos *position);

#ifdef __cplusplus
}
#endif
#endif
