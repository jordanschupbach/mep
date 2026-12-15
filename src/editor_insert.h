#ifndef MEP_EDITOR_INSERT_H
#define MEP_EDITOR_INSERT_H

#include "editor_buffer_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*InsertLineShift)(void *context, int row, int delta);

typedef enum InsertReplayKey {
    INSERT_REPLAY_ESCAPE = -1,
    INSERT_REPLAY_ENTER = -2,
    INSERT_REPLAY_BACKSPACE = -3,
    INSERT_REPLAY_DELETE = -4,
    INSERT_REPLAY_DELETE_WORD = -7,
    INSERT_REPLAY_DELETE_TO_START = -8,
} InsertReplayKey;

typedef struct InsertKeyOps {
    InsertLineShift shift;
    void (*newline)(void *context, bool auto_indent);
    void (*dedent_clause)(void *context);
} InsertKeyOps;

/* Returns false when the editor should leave Insert mode. */
bool editor_insert_apply_key(BufferCore *buffer, CursorPos *cursor, int key, bool replace,
                             bool smart_tab, bool auto_indent, Str *overwritten, Str *block_text,
                             const InsertKeyOps *ops, void *context);

struct EditorState;

typedef struct InsertInput {
    bool ctrl, shift, alt_right;
    bool escape, enter, backspace, del, tab;
    bool repeat_enter, repeat_backspace, repeat_delete;
    bool left, right, up, down;
    bool ctrl_w, ctrl_u, ctrl_n, ctrl_p, ctrl_o, ctrl_r, ctrl_y, clipboard;
    bool ctrl_c, ctrl_rbracket, ctrl_e, ctrl_j, ctrl_k, ctrl_l;
} InsertInput;

typedef enum InsertInputQuery {
    INSERT_QUERY_NOTE, INSERT_QUERY_SNIPPET_TAB, INSERT_QUERY_SNIPPET_CHOICE,
    INSERT_QUERY_NOTEBOOK, INSERT_QUERY_RMD, INSERT_QUERY_INLINE, INSERT_QUERY_LUA_TAB,
    INSERT_QUERY_RMD_RUN,
} InsertInputQuery;

typedef enum InsertInputAction {
    INSERT_SYNC_SNIPPETS, INSERT_CYCLE_SNIPPET, INSERT_FORCE_COMPLETION, INSERT_DISMISS_COMPLETION,
    INSERT_NEXT_COMPLETION, INSERT_PREVIOUS_COMPLETION, INSERT_ACCEPT_COMPLETION,
    INSERT_CLEAR_INLINE, INSERT_ACCEPT_INLINE, INSERT_ACCEPT_PARTIAL,
    INSERT_RUN_NOTEBOOK, INSERT_SOFT_TAB, INSERT_KEY, INSERT_NORMAL, INSERT_PASTE_REGISTER,
    INSERT_MOVE_CURSOR, INSERT_REFRESH,
} InsertInputAction;

typedef struct InsertInputOps {
    bool (*query)(void *context, InsertInputQuery query, bool argument);
    void (*action)(void *context, InsertInputAction action, int argument);
    int (*next_char)(void *context);
} InsertInputOps;

void editor_insert_input(struct EditorState *state, InsertInput input, double chord_timeout,
                         const InsertInputOps *ops, void *context);
bool editor_insert_move(const BufferCore *buffer, CursorPos *cursor, char direction);

void editor_insert_ascii(BufferCore *buffer, CursorPos *cursor, int codepoint);
void editor_insert_newline(BufferCore *buffer, CursorPos *cursor, StrView indent,
                           InsertLineShift shift, void *context);
void editor_insert_backspace(BufferCore *buffer, CursorPos *cursor, bool smart_tab,
                             InsertLineShift shift, void *context);
void editor_insert_delete_forward(BufferCore *buffer, CursorPos *cursor, bool smart_tab,
                                  InsertLineShift shift, void *context);
void editor_insert_delete_word(BufferCore *buffer, CursorPos *cursor);
void editor_insert_delete_to_start(BufferCore *buffer, CursorPos *cursor);
int editor_insert_utf8_width(unsigned char first_byte);
bool editor_insert_replace_count(BufferCore *buffer, CursorPos *cursor, int codepoint, int count,
                                 void (*checkpoint)(void *), void *context);
void editor_insert_replace_ascii(BufferCore *buffer, CursorPos *cursor, Str *overwritten, int codepoint);
void editor_insert_replace_backspace(BufferCore *buffer, CursorPos *cursor, Str *overwritten);

#ifdef __cplusplus
}
#endif

#endif
