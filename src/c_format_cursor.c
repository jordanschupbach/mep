#include "c_format_cursor.h"

#include <stdint.h>

void cfmt_cursor_reset(CFmtCursor *cursor)
{
    cursor->position = SIZE_MAX;
    cursor->macro = NULL;
}

bool cfmt_cursor_continues_comment(CFmtCursorToken current, CFmtCursorToken previous,
                                  CFmtCursorToken min_column)
{
    return current.line_comment && current.newlines == 1 && previous.line_comment &&
           current.column >= min_column.column + (min_column.line_comment ? 0u : 1u);
}

static bool macro_at_end(const CFmtCursor *cursor, const CFmtMacroCursor *macro)
{
    if (!macro->token) return false;
    CFmtCursorToken token = cursor->describe(macro->token);
    if (!token.unescaped_newline) return false;
    if (!macro->previous) return true;
    CFmtCursorToken previous = cursor->describe(macro->previous);
    return !cfmt_cursor_continues_comment(token, previous, previous);
}

static bool at_eof(const CFmtCursor *cursor)
{
    return cursor->position != SIZE_MAX &&
           cursor->describe(cursor->lookup(cursor->tokens, cursor->position)).eof;
}

static void *next_token(CFmtCursor *cursor, CFmtMacroCursor *macro)
{
    if (!macro) {
        if (!at_eof(cursor)) ++cursor->position;
        return cursor->lookup(cursor->tokens, cursor->position);
    }
    macro->previous = macro->token;
    macro->token = next_token(cursor, macro->parent);
    return macro_at_end(cursor, macro) ? macro->end : macro->token;
}

void *cfmt_cursor_next(CFmtCursor *cursor)
{
    return next_token(cursor, cursor->macro);
}

void *cfmt_cursor_next_non_comment(CFmtCursor *cursor)
{
    void *token;
    do {
        token = cfmt_cursor_next(cursor);
    } while (cursor->describe(token).comment);
    return token;
}

void *cfmt_cursor_previous(const CFmtCursor *cursor)
{
    if (cursor->position == 0 || cursor->position == SIZE_MAX) return NULL;
    return cursor->lookup(cursor->tokens, cursor->position - 1);
}

void *cfmt_cursor_peek(const CFmtCursor *cursor, bool skip_comment)
{
    for (const CFmtMacroCursor *macro = cursor->macro; macro; macro = macro->parent) {
        if (macro_at_end(cursor, macro)) return macro->end;
    }
    if (at_eof(cursor)) return cursor->lookup(cursor->tokens, cursor->position);
    size_t next = cursor->position + 1;
    void *token = cursor->lookup(cursor->tokens, next);
    while (skip_comment && cursor->describe(token).comment) {
        token = cursor->lookup(cursor->tokens, ++next);
    }
    return token;
}

void *cfmt_cursor_seek(CFmtCursor *cursor, size_t position)
{
    cursor->position = position;
    void *token = cursor->lookup(cursor->tokens, position);
    for (CFmtMacroCursor *macro = cursor->macro; macro; macro = macro->parent) {
        macro->previous = NULL;
        macro->token = token;
    }
    return token;
}

void cfmt_cursor_enter_macro(CFmtCursor *cursor, CFmtMacroCursor *scope, void *end)
{
    *scope = (CFmtMacroCursor){.parent = cursor->macro, .end = end};
    cursor->macro = scope;
}

void *cfmt_cursor_leave_macro(CFmtCursor *cursor)
{
    CFmtMacroCursor *scope = cursor->macro;
    cursor->macro = scope->parent;
    return scope->token;
}
