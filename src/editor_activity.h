#ifndef MEP_EDITOR_ACTIVITY_H
#define MEP_EDITOR_ACTIVITY_H

#include "org_doc.h"

#ifdef __cplusplus
extern "C" {
#endif

bool editor_activity_org_path(StrView path);
void editor_activity_load_plain(const char *path, OrgDocTodoItemArray *items);
void editor_activity_save_plain(const char *path, const OrgDocTodoItem *items, size_t count);
bool editor_activity_failure_line(StrView line);

typedef struct EditorActivityClock {
    int line;
    long long start_epoch;
    Str start_ts, title;
} EditorActivityClock;

void editor_activity_clock_status(const StrView *lines, size_t count, EditorActivityClock *out);
void editor_activity_clock_free(EditorActivityClock *clock);
bool editor_activity_write_lines(const char *path, const StrView *lines, size_t count);

typedef enum EditorActivityEdit {
    EDITOR_ACTIVITY_CLOCK_START, EDITOR_ACTIVITY_CLOCK_STOP, EDITOR_ACTIVITY_RETITLE,
    EDITOR_ACTIVITY_ARCHIVE, EDITOR_ACTIVITY_MOVE
} EditorActivityEdit;

/** Returns the resulting row or minutes, or -1 if the edit had no effect. */
int editor_activity_edit(EditorActivityEdit edit, const StrView *lines, size_t count,
                         int row, int delta, StrView text, StrList *out);

struct EditorState;
bool editor_activity_read_path(const struct EditorState *editor, const char *path, StrList *out);
bool editor_activity_write_path(struct EditorState *editor, const char *path, const StrList *lines);
void editor_activity_todo_load(const struct EditorState *editor, const char *path, OrgDocTodoItemArray *items);
void editor_activity_todo_save(struct EditorState *editor, const char *path, const OrgDocTodoItemArray *items);
void editor_activity_clock_read(const struct EditorState *editor, const char *path, EditorActivityClock *clock);
int editor_activity_edit_path(struct EditorState *editor, const char *path, EditorActivityEdit edit,
                              int row, int delta, StrView text);

#ifdef __cplusplus
}
#endif

#endif
