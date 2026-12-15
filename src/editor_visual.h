#ifndef MEP_EDITOR_VISUAL_H
#define MEP_EDITOR_VISUAL_H

#include "editor_buffer_core.h"

#ifdef __cplusplus
extern "C" {
#endif

struct EditorState;

typedef enum VisualAction {
    VISUAL_REPLACE,
    VISUAL_LEADER,
    VISUAL_CASE_PREFIX,
    VISUAL_COMMENT,
    VISUAL_FORMAT,
    VISUAL_FOLD,
    VISUAL_FOLD_PREFIX,
    VISUAL_OPERATOR,
    VISUAL_BLOCK_INSERT,
    VISUAL_INDENT,
} VisualAction;

typedef struct VisualKeyOps {
    bool (*mapping)(void *context, char key, bool g_prefix);
    void (*action)(void *context, VisualAction action, int argument);
} VisualKeyOps;

void editor_visual_dispatch(struct EditorState *state, BufferCore *buffer, Pane *pane, int codepoint,
                            bool has_leader, const VisualKeyOps *ops, void *context);
void editor_visual_clamp(const BufferCore *buffer, CursorPos *cursor);

typedef struct VisualInput {
    bool escape, page_down, page_up, move_down, move_up;
} VisualInput;

typedef struct VisualInputOps {
    void (*cancel)(void *context);
    void (*scroll)(void *context, bool down);
    void (*move_lines)(void *context, int delta);
    void (*key)(void *context, int codepoint);
    int (*next_char)(void *context);
    void (*clamp)(void *context);
} VisualInputOps;

void editor_visual_input(const struct EditorState *state, VisualInput input, const VisualInputOps *ops, void *context);


typedef struct VisualBlock {
    int top, bottom, left, right;  /* Negative right edge means end of each row. */
} VisualBlock;

void editor_visual_range(CursorPos anchor, CursorPos cursor, CursorPos *start, CursorPos *end);
bool editor_visual_select_object(const BufferCore *buffer, char scope, char object, int count,
                                 CursorPos *anchor, CursorPos *cursor, bool *linewise, int *direction);
int editor_visual_block_column(const BufferCore *buffer, CursorPos cursor, int desired);
VisualBlock editor_visual_block_range(CursorPos anchor, CursorPos cursor, int column, bool to_end);
Str editor_visual_block_text(const BufferCore *buffer, VisualBlock block);
void editor_visual_block_delete(BufferCore *buffer, VisualBlock block);
int editor_visual_block_insert_start(BufferCore *buffer, VisualBlock block, bool at_end);
void editor_visual_block_insert_rest(BufferCore *buffer, VisualBlock block, bool to_end, StrView text);
int editor_visual_block_paste(BufferCore *buffer, CursorPos at, StrView text, bool before);

void editor_visual_replace(BufferCore *buffer, CursorPos *start, CursorPos *end, bool block, bool linewise,
                           StrView character, void (*checkpoint)(void *), void *context);

#ifdef __cplusplus
}
#endif

#endif
