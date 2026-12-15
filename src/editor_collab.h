#ifndef MEP_EDITOR_COLLAB_H
#define MEP_EDITOR_COLLAB_H

#include "collab_session.h"

#ifdef __cplusplus
extern "C" {
#endif

struct EditorState;
struct BufferCore;
struct Pane;

void editor_collab_join(struct EditorState *editor, int buffer_id, const struct BufferCore *buffer,
                        const char *url, const char *name);
void editor_collab_leave(struct EditorState *editor);
void editor_collab_free(struct EditorState *editor);
bool editor_collab_sync(struct EditorState *editor, int buffer_id, struct BufferCore *buffer, StrList *before);
void editor_collab_update_presence(struct EditorState *editor, const struct Pane *pane);
bool editor_collab_active(const struct EditorState *editor);
void editor_collab_peers(const struct EditorState *editor, CollabPeers *out);

typedef struct EditorLocalParticipant {
    Str id, name, status;
    int buffer_id, row, col;
} EditorLocalParticipant;

void editor_collab_local_set(struct EditorState *editor, StrView id, StrView name, int buffer_id,
                             int row, int col, StrView status);
void editor_collab_local_clear(struct EditorState *editor, StrView id);
bool editor_collab_local_has(const struct EditorState *editor, StrView id);
const EditorLocalParticipant *editor_collab_local_list(const struct EditorState *editor, size_t *count);
void editor_collab_local_free(struct EditorState *editor);
void editor_collab_clamp_local(const struct EditorState *editor, int buffer_id, int *row, int *col);

typedef struct EditorParticipant {
    StrView id, name, status;
    int buffer_id, row, col, terminal_buffer_id;
    bool agent, has_location;
} EditorParticipant;

typedef void (*EditorParticipantVisit)(void *context, const EditorParticipant *participant);

void editor_collab_participants(const struct EditorState *editor, EditorParticipantVisit visit, void *context);
void editor_collab_agent_participants(EditorParticipantVisit visit, void *context);
bool editor_collab_jump(struct EditorState *editor, StrView id);
void editor_collab_focus_participant(struct EditorState *editor, int buffer_id, int row, int col);

#ifdef __cplusplus
}
#endif

#endif
