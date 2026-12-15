#include "editor.h"
#include "agent_transport.h"
#include "editor_collab.h"

void ed_join_collaboration(EditorState *e, StrView url, StrView name) {
    Str u = str_from(url), n = str_from(name);
    editor_collab_join(e, ed_current_buffer_id(e), ed_buf(e), str_cstr(&u), str_cstr(&n));
    str_free(&n);
    str_free(&u);
}

void ed_leave_collaboration(EditorState *e) { editor_collab_leave(e); }

void ed_tick_collaboration(EditorState *e) {
    if (!e->collaboration_ || ed_current_buffer_id(e) != e->collaboration_buffer_id_) return;
    StrList before = {0};
    if (editor_collab_sync(e, ed_current_buffer_id(e), ed_buf(e), &before)) {
        ed_shift_folds_for_text_swap(e, ed_buf(e), &before);
        ed_shift_marks_for_text_swap(e, ed_buf(e), &before);
        strlist_free(&before);
        ed_clamp_cursor(e);
    }
    editor_collab_update_presence(e, ed_cur_pane(e));
}

bool ed_collaboration_active(EditorState *e) { return editor_collab_active(e); }

CollaborationPeerInfoList ed_collaboration_peers(EditorState *e) {
    CollabPeers peers = {0};
    editor_collab_peers(e, &peers);
    CollaborationPeerInfoList result = {0};
    array_reserve(&result, peers.len);
    for (size_t i = 0; i < peers.len; ++i) {
        const CollabPeer *p = &peers.items[i];
        CollaborationPeerInfo item = {str_from(str_view(&p->id)), str_from(str_view(&p->name)),
                                      p->row, p->col, p->has_location};
        array_push(&result, item);
    }
    collab_peers_free(&peers);
    return result;
}

void editor_collab_agent_participants(EditorParticipantVisit visit, void *context) {
    AgentParticipantList list = {0};
    agent_server_participants(&list);
    for (size_t i = 0; i < list.len; ++i) {
        const AgentParticipantInfo *a = &list.items[i];
        const EditorParticipant participant = {
            str_view(&a->id), str_view(&a->name), str_view(&a->status), a->buffer_id,
            a->row, a->col, a->terminal_buffer_id, true, a->has_location
        };
        visit(context, &participant);
    }
    agent_participant_list_free(&list);
}

static void collect_participant(void *ctx, const EditorParticipant *p) {
    ParticipantInfoList *list = ctx;
    ParticipantInfo item = {str_from(p->id), str_from(p->name), p->agent ? PARTICIPANT_KIND_AGENT : PARTICIPANT_KIND_HUMAN,
                            p->buffer_id, p->row, p->col, p->has_location, str_from(p->status), p->terminal_buffer_id};
    array_push(list, item);
}

ParticipantInfoList ed_participants(EditorState *e) {
    ParticipantInfoList result = {0};
    editor_collab_participants(e, collect_participant, &result);
    return result;
}

void editor_collab_clamp_local(const EditorState *editor, int buffer_id, int *row, int *col) {
    const CursorPos pos = ed_clamp_position_in_buffer((EditorState *)editor, buffer_id, (CursorPos){*row, *col});
    *row = pos.row;
    *col = pos.col;
}

bool ed_jump_to_participant(EditorState *e, StrView id) { return editor_collab_jump(e, id); }

void editor_collab_focus_participant(EditorState *editor, int buffer_id, int row, int col) {
    ed_focus_participant_position(editor, buffer_id, row, col);
}

void ed_focus_participant_position(EditorState *e, int buffer_id, int row, int col) {
    if (buffer_id >= 0 && (size_t)buffer_id < e->buffers_.len && buffer_id != ed_cur_pane(e)->buffer_id)
        ed_switch_to_buffer_for_lua(e, buffer_id);
    ed_cur_pane(e)->cursor = (CursorPos){row, col};
    ed_clamp_cursor(e);
}
