#ifndef MEP_C_FORMAT_CURSOR_H
#define MEP_C_FORMAT_CURSOR_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtCursorToken {
    unsigned newlines, column;
    bool eof, comment, line_comment, unescaped_newline;
} CFmtCursorToken;

typedef void *(*CFmtCursorLookup)(const void *tokens, size_t position);
typedef CFmtCursorToken (*CFmtCursorDescribe)(const void *token);

typedef struct CFmtMacroCursor {
    struct CFmtMacroCursor *parent;
    void *token, *previous, *end;
} CFmtMacroCursor;

typedef struct CFmtCursor {
    const void *tokens;
    CFmtCursorLookup lookup;
    CFmtCursorDescribe describe;
    size_t position;
    CFmtMacroCursor *macro;
} CFmtCursor;

// The token stream ends with an EOF token. Reset places the cursor before index zero.
void cfmt_cursor_reset(CFmtCursor *cursor);
void *cfmt_cursor_next(CFmtCursor *cursor);
void *cfmt_cursor_next_non_comment(CFmtCursor *cursor);
void *cfmt_cursor_previous(const CFmtCursor *cursor);
void *cfmt_cursor_peek(const CFmtCursor *cursor, bool skip_comment);
void *cfmt_cursor_seek(CFmtCursor *cursor, size_t position);
// Both scope and its synthetic end token must outlive the active macro scope.
void cfmt_cursor_enter_macro(CFmtCursor *cursor, CFmtMacroCursor *scope, void *end);
void *cfmt_cursor_leave_macro(CFmtCursor *cursor);

bool cfmt_cursor_continues_comment(CFmtCursorToken current, CFmtCursorToken previous,
                                  CFmtCursorToken min_column);

#ifdef __cplusplus
}
#endif

#endif
