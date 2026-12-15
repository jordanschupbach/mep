#include "editor_collab.h"

#include "editor_state.h"
#include "base/mem.h"

#include <stdlib.h>

void editor_collab_join(EditorState *editor, int buffer_id, const BufferCore *buffer,
                        const char *url, const char *name) {
    if (!*url) {
        editor_status_set(editor, SV_LIT("Usage: :CollabJoin wss://host/v1/session/<id>?secret=<secret> [name]"));
        return;
    }
    editor_collab_free(editor);
    Str text = strlist_join(&buffer->lines, SV_LIT("\n"));
    editor->collaboration_ = collab_session_new(url, name, str_view(&text));
    str_free(&text);
    editor->collaboration_buffer_id_ = buffer_id;
    collab_session_start(editor->collaboration_);
    editor_status_set(editor, SV_LIT("Collaboration: connecting…"));
}

void editor_collab_free(EditorState *editor) {
    if (!editor->collaboration_) return;
    collab_session_free(editor->collaboration_);
    editor->collaboration_ = NULL;
    editor->collaboration_buffer_id_ = -1;
}

void editor_collab_leave(EditorState *editor) {
    if (!editor->collaboration_) return;
    editor_collab_free(editor);
    editor_status_set(editor, SV_LIT("Collaboration: disconnected"));
}

bool editor_collab_sync(EditorState *editor, int buffer_id, BufferCore *buffer, StrList *before) {
    if (!editor->collaboration_ || buffer_id != editor->collaboration_buffer_id_) return false;
    Str text = strlist_join(&buffer->lines, SV_LIT("\n"));
    Str merged = {0};
    bool changed = collab_session_synchronize(editor->collaboration_, str_view(&text), &merged);
    if (changed) {
        *before = buffer->lines;
        buffer->lines = (StrList){0};
        if (merged.len) strlist_split(&buffer->lines, str_view(&merged), '\n');
        else strlist_push_cstr(&buffer->lines, "");
        buffer->modified = true;
        editor_status_set(editor, SV_LIT("Collaboration: remote changes applied"));
    }
    str_free(&merged);
    str_free(&text);
    return changed;
}

void editor_collab_update_presence(EditorState *editor, const Pane *pane) {
    if (!editor->collaboration_ || pane->buffer_id != editor->collaboration_buffer_id_) return;
    collab_session_set_presence(editor->collaboration_, pane->cursor.row, pane->cursor.col);
    Str error = {0};
    collab_session_error(editor->collaboration_, &error);
    if (error.len) {
        Str status = str_from_cstr("Collaboration: ");
        str_append(&status, str_view(&error));
        editor_status_set(editor, str_view(&status));
        str_free(&status);
    }
    str_free(&error);
}

bool editor_collab_active(const EditorState *editor) {
    return editor->collaboration_ && collab_session_connected(editor->collaboration_);
}

void editor_collab_peers(const EditorState *editor, CollabPeers *out) {
    if (editor->collaboration_) collab_session_collaborators(editor->collaboration_, out);
}

typedef struct EditorLocalParticipants {
    EditorLocalParticipant *items;
    size_t len, cap;
} EditorLocalParticipants;

static size_t local_participant_index(const EditorLocalParticipants *participants, StrView id) {
    if (participants) {
        for (size_t i = 0; i < participants->len; ++i)
            if (sv_eq(str_view(&participants->items[i].id), id)) return i;
    }
    return SIZE_MAX;
}

static void free_local_participant(EditorLocalParticipant *participant) {
    str_free(&participant->id);
    str_free(&participant->name);
    str_free(&participant->status);
}

void editor_collab_local_set(EditorState *editor, StrView id, StrView name, int buffer_id,
                             int row, int col, StrView status) {
    EditorLocalParticipants *participants = editor->local_participants_;
    if (!participants) {
        participants = xcalloc(1, sizeof(*participants));
        editor->local_participants_ = participants;
    }
    size_t index = local_participant_index(participants, id);
    if (index == SIZE_MAX) {
        index = participants->len;
        array_push(participants, ((EditorLocalParticipant){.id = str_from(id)}));
    }
    EditorLocalParticipant *participant = &participants->items[index];
    str_set(&participant->name, name);
    str_set(&participant->status, status);
    editor_collab_clamp_local(editor, buffer_id, &row, &col);
    participant->buffer_id = buffer_id;
    participant->row = row;
    participant->col = col;
}

void editor_collab_local_clear(EditorState *editor, StrView id) {
    EditorLocalParticipants *participants = editor->local_participants_;
    size_t index = local_participant_index(participants, id);
    if (index == SIZE_MAX) return;
    free_local_participant(&participants->items[index]);
    array_remove(participants, index);
}

bool editor_collab_local_has(const EditorState *editor, StrView id) {
    return local_participant_index(editor->local_participants_, id) != SIZE_MAX;
}

const EditorLocalParticipant *editor_collab_local_list(const EditorState *editor, size_t *count) {
    const EditorLocalParticipants *participants = editor->local_participants_;
    *count = participants ? participants->len : 0;
    return participants ? participants->items : NULL;
}

void editor_collab_local_free(EditorState *editor) {
    EditorLocalParticipants *participants = editor->local_participants_;
    if (!participants) return;
    for (size_t i = 0; i < participants->len; ++i) free_local_participant(&participants->items[i]);
    array_free(participants);
    free(participants);
    editor->local_participants_ = NULL;
}

void editor_collab_participants(const EditorState *editor, EditorParticipantVisit visit, void *context) {
    CollabPeers peers = {0};
    editor_collab_peers(editor, &peers);
    for (size_t i = 0; i < peers.len; ++i) {
        const CollabPeer *peer = &peers.items[i];
        const EditorParticipant participant = {
            .id = str_view(&peer->id), .name = str_view(&peer->name), .buffer_id = editor->collaboration_buffer_id_,
            .row = peer->row, .col = peer->col, .terminal_buffer_id = -1, .has_location = peer->has_location
        };
        visit(context, &participant);
    }
    collab_peers_free(&peers);
    editor_collab_agent_participants(visit, context);
    size_t count;
    const EditorLocalParticipant *locals = editor_collab_local_list(editor, &count);
    for (size_t i = 0; i < count; ++i) {
        const EditorLocalParticipant *local = &locals[i];
        const EditorParticipant participant = {
            .id = str_view(&local->id), .name = str_view(&local->name), .status = str_view(&local->status),
            .buffer_id = local->buffer_id, .row = local->row, .col = local->col, .terminal_buffer_id = -1,
            .agent = true, .has_location = true
        };
        visit(context, &participant);
    }
}

typedef struct ParticipantTarget {
    StrView id;
    Str name;
    int buffer_id, row, col;
    bool found, has_location;
} ParticipantTarget;

static void find_participant(void *context, const EditorParticipant *participant) {
    ParticipantTarget *target = context;
    if (target->found || !sv_eq(target->id, participant->id)) return;
    target->found = true;
    target->has_location = participant->has_location;
    target->buffer_id = participant->buffer_id;
    target->row = participant->row;
    target->col = participant->col;
    target->name = str_from(participant->name.len ? participant->name : participant->id);
}

bool editor_collab_jump(EditorState *editor, StrView id) {
    ParticipantTarget target = {.id = id};
    editor_collab_participants(editor, find_participant, &target);
    if (!target.found) {
        editor_status_set(editor, SV_LIT("No such participant"));
        return false;
    }
    Str status = {0};
    if (target.has_location) {
        editor_collab_focus_participant(editor, target.buffer_id, target.row, target.col);
        str_append_cstr(&status, "Jumped to ");
        str_append(&status, str_view(&target.name));
    } else {
        str_append(&status, str_view(&target.name));
        str_append_cstr(&status, " has no known cursor location yet");
    }
    editor_status_set(editor, str_view(&status));
    str_free(&status);
    str_free(&target.name);
    return target.has_location;
}
