#ifndef MEP_EDITOR_MOTION_H
#define MEP_EDITOR_MOTION_H

#include "editor_buffer_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MotionPosition {
    int row, col;
} MotionPosition;

MotionPosition editor_motion_word_forward(const BufferCore *buffer, MotionPosition from, bool big);
MotionPosition editor_motion_word_backward(const BufferCore *buffer, MotionPosition from, bool big);
MotionPosition editor_motion_word_end_forward(const BufferCore *buffer, MotionPosition from, bool big);
MotionPosition editor_motion_word_end_backward(const BufferCore *buffer, MotionPosition from, bool big);
MotionPosition editor_motion_first_nonblank(const BufferCore *buffer, int row);
MotionPosition editor_motion_paragraph(const BufferCore *buffer, MotionPosition from, bool forward);
MotionPosition editor_motion_sentence(const BufferCore *buffer, MotionPosition from, bool forward);
MotionPosition editor_motion_match_bracket(const BufferCore *buffer, MotionPosition from);

typedef struct MotionRange {
    MotionPosition start, end;
} MotionRange;

MotionRange editor_motion_word_object(const BufferCore *buffer, MotionPosition cursor, bool around, bool big);
bool editor_motion_paragraph_object(const BufferCore *buffer, MotionPosition cursor, bool around,
                                    int count, int direction, MotionRange *range);
bool editor_motion_text_object(const BufferCore *buffer, MotionPosition cursor, char scope, char object,
                               int count, MotionRange *range, bool *linewise);

size_t editor_motion_find_literal(StrView line, StrView pattern, size_t from, bool ignore_case);
bool editor_motion_search(const BufferCore *buffer, StrView pattern, MotionPosition from, bool forward,
                          bool ignore_case, bool wrap, MotionRange *match, bool *wrapped);
void editor_motion_highlight_search(BufferCore *buffer, int ns, MotionRange match);

struct EditorState;

void editor_motion_push_jump(Pane *pane, const CursorPos *position, int buffer_id);
void editor_motion_record_jump(BufferCore *buffer, Pane *pane, const CursorPos *position);
bool editor_motion_jump_step(Pane *pane, size_t buffer_count, bool forward);
bool editor_motion_mark(const BufferCore *buffer, char command, char mark, CursorPos *target, bool *linewise);
void editor_motion_undo_checkpoint(struct EditorState *editor, BufferCore *buffer, size_t limit);
bool editor_motion_history_step(struct EditorState *editor, BufferCore *buffer, size_t limit, bool redo);

typedef struct MotionLineEdit {
    int row, delta;
} MotionLineEdit;

Str editor_motion_extract_range(const BufferCore *buffer, MotionRange range, bool linewise);
typedef struct MotionRegisterOps {
    void (*write)(void *context, char name, StrView text, bool linewise, bool append, bool clear_blockwise);
    void (*copy)(void *context, char destination, char source);
    void (*sync_clipboard)(void *context);
} MotionRegisterOps;

typedef struct MotionOperatorOps {
    MotionRegisterOps registers;
    void (*checkpoint)(void *context);
    void (*indent)(void *context, int first, int last, int levels);
    void (*format)(void *context, int first, int last);
    void (*shift)(void *context, MotionLineEdit edit);
    void (*finish)(void *context, MotionPosition cursor, bool insert);
} MotionOperatorOps;

void editor_motion_apply_operator(BufferCore *buffer, MotionRange range, bool linewise,
                                  char operation, char name, bool append,
                                  const MotionOperatorOps *ops, void *context);
void editor_motion_case_range(BufferCore *buffer, MotionRange range, bool linewise, char operation);

bool editor_motion_resolve(const BufferCore *buffer, const Pane *pane, char command, MotionPosition from,
                           int count, MotionPosition *target, bool *linewise, bool *inclusive);
bool editor_motion_find(const BufferCore *buffer, char command, MotionPosition from, char character,
                        int count, MotionPosition *target);

#ifdef __cplusplus
}
#endif

#endif
