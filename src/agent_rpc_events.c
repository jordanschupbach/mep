// The agent socket's lifecycle (start/stop/poll) and its server-initiated
// event.* notifications (agent_rpc.h).

#include "agent_rpc.h"

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)

#include "agent_rpc_internal.h"
#include "editor_bridge.h"
#include "editor_state.h"

void agent_rpc_start(void) { agent_server_start(); }

void agent_rpc_stop(void) { agent_server_stop(); }

void agent_rpc_poll_once(struct EditorState *editor) {
    agent_server_poll_once(agent_rpc_dispatch, agent_rpc_flush_events, editor);
}

void agent_rpc_socket_path(Str *out) { agent_server_socket_path(out); }

// Server-initiated push, no "id" -- a JSON-RPC 2.0 notification, not a
// response to anything the client asked for. Sends it to every given
// connection and frees `params`.
static void events_broadcast(AgentConn *const *conns, size_t count, const char *method, JsonValue *params) {
    JsonValue note;
    json_init(&note);
    json_set_object(&note);
    arpc_set_cstr(&note, "jsonrpc", "2.0");
    arpc_set_cstr(&note, "method", method);
    arpc_put(&note, "params", params);
    for (size_t i = 0; i < count; i++) agent_conn_send(conns[i], &note);
    json_free(&note);
}

/** @brief A notification level's lowercase wire name ("info" for anything unrecognized). */
static const char *events_level_name(EditorNotifyLevel level) {
    switch (level) {
        case EDITOR_NOTIFY_DEBUG: return "debug";
        case EDITOR_NOTIFY_INFO: return "info";
        case EDITOR_NOTIFY_WARN: return "warn";
        case EDITOR_NOTIFY_ERROR: return "error";
    }
    return "info";
}

// What agent_rpc_flush_events last saw (main thread only). `seeded` is
// false only for the very first poll after start: that one records a
// baseline without emitting anything, so a client that connects moments
// after launch doesn't get a burst describing the process's own start-up.
static struct {
    bool seeded;
    int last_pane_id;
    CursorPos last_cursor;
    int last_mode;
    bool last_replace_mode;
    int last_change_epoch;
    int last_notify_id;
    int last_workspace_epoch;
    int last_workspace_id;
    int last_project_id;
} g_event_track;

static int events_active_pane_id(const EditorState *editor) {
    const Workspace *ws = arpc_active_workspace(editor);
    return ws->tabs.items[ws->active_tab].active_pane_id;
}

// Diffs the editor's current cursor/focus/mode/buffer/notification state
// against what was last seen and pushes one event.* notification per
// thing that changed, to every connected client. Called once per frame
// from the poll, same cadence as the request dispatch.
//
// Deliberately per-frame *polling* of the editor's state, not per-call-
// site "mark dirty" hooks at every place that might move the cursor,
// change the mode or refocus a pane: those turned out to have no small,
// reliable set of choke points to hook (cursor motions alone have paths
// that skip the one function that looked like a natural single hook
// point; mode_ has 90+ direct assignment sites; active_pane_id a dozen+).
// Polling is immune to missing a call site by construction, at the cost
// of only reporting the *current* value after a burst of same-frame
// changes, which matches this feature's goal (coalesce, don't flood).
//
// event.bufferChanged is driven by change_epoch_, which the embedded-Lua
// mep.on_buffer_changed hook already uses for the identical purpose --
// but that epoch does NOT advance for the duration of an Insert-mode
// session (only at entry/exit) or for mep.set_buffer_lines (background
// terminal/REPL output has no undo-worthy "change" to record). A
// connected agent therefore sees one bufferChanged event when a user
// finishes an editing burst and returns to Normal mode, not one per
// keystroke; background-buffer streaming stays invisible to this event
// (poll buffer.getLines if that matters).
void agent_rpc_flush_events(void *ctx, AgentConn *const *conns, size_t count) {
    EditorState *editor = (EditorState *)ctx;
    const int pane_id = events_active_pane_id(editor);
    const CursorPos cursor = arpc_cur_pane(editor)->cursor;
    const int mode = (int)editor->mode_;
    const bool replace_mode = editor->replace_mode_;
    const int change_epoch = editor->change_epoch_;
    const EditorNotifyList *history = &editor->notify_history_;  // newest-first

    if (!g_event_track.seeded) {
        g_event_track.seeded = true;
        g_event_track.last_pane_id = pane_id;
        g_event_track.last_cursor = cursor;
        g_event_track.last_mode = mode;
        g_event_track.last_replace_mode = replace_mode;
        g_event_track.last_change_epoch = change_epoch;
        g_event_track.last_notify_id = history->len == 0 ? 0 : history->items[0].id;
        g_event_track.last_workspace_epoch = editor->workspace_change_epoch_;
        g_event_track.last_workspace_id = arpc_active_workspace(editor)->id;
        g_event_track.last_project_id = arpc_active_project(editor)->id;
        return;
    }
    // WORKSPACES_PLAN.md Phase 11: workspace/project change events. The
    // epoch also bumps on create/delete/rename of a *non-active*
    // workspace, so event.workspaceChanged is "the workspace list or the
    // active workspace changed", with the active one's details attached.
    const int workspace_epoch = editor->workspace_change_epoch_;
    if (count > 0 && workspace_epoch != g_event_track.last_workspace_epoch) {
        const Workspace *ws = arpc_active_workspace(editor);
        const Project *project = arpc_active_project(editor);
        JsonValue params;
        json_init(&params);
        if (project->id != g_event_track.last_project_id) {
            json_set_object(&params);
            arpc_set_num(&params, "project_id", project->id);
            arpc_set_str(&params, "project", str_view(&project->name));
            arpc_set_str(&params, "root", str_view(&project->root));
            events_broadcast(conns, count, "event.projectChanged", &params);
        }
        json_set_object(&params);
        arpc_set_num(&params, "workspace_id", ws->id);
        arpc_set_str(&params, "workspace", str_view(&ws->name));
        arpc_set_str(&params, "root", str_view(&ws->root));
        arpc_set_str(&params, "branch", str_view(&ws->branch));
        arpc_set_num(&params, "project_id", project->id);
        arpc_set_str(&params, "project", str_view(&project->name));
        arpc_set_bool(&params, "active_changed", ws->id != g_event_track.last_workspace_id);
        events_broadcast(conns, count, "event.workspaceChanged", &params);
    }
    g_event_track.last_workspace_epoch = workspace_epoch;
    g_event_track.last_workspace_id = arpc_active_workspace(editor)->id;
    g_event_track.last_project_id = arpc_active_project(editor)->id;

    if (count > 0) {
        JsonValue params;
        json_init(&params);
        if (cursor.row != g_event_track.last_cursor.row || cursor.col != g_event_track.last_cursor.col ||
            pane_id != g_event_track.last_pane_id) {
            json_set_object(&params);
            arpc_set_num(&params, "pane_id", pane_id);
            arpc_set_num(&params, "row", cursor.row);
            arpc_set_num(&params, "col", cursor.col);
            events_broadcast(conns, count, "event.cursorMoved", &params);
        }
        if (pane_id != g_event_track.last_pane_id) {
            json_set_object(&params);
            arpc_set_num(&params, "pane_id", pane_id);
            events_broadcast(conns, count, "event.paneFocusChanged", &params);
        }
        if (mode != g_event_track.last_mode || replace_mode != g_event_track.last_replace_mode) {
            json_set_object(&params);
            arpc_set_cstr(&params, "mode", editor_mode_name(mode, replace_mode));
            events_broadcast(conns, count, "event.modeChanged", &params);
        }
        if (change_epoch != g_event_track.last_change_epoch) {
            const int buffer_id = editor_current_buffer_id(editor);
            json_set_object(&params);
            arpc_set_num(&params, "buffer_id", buffer_id);
            arpc_set_num(&params, "start_row", 0);
            arpc_set_num(&params, "end_row", (int)editor_buffer_core_at(editor, buffer_id)->lines.len);
            events_broadcast(conns, count, "event.bufferChanged", &params);
        }
        if (history->len > 0 && history->items[0].id != g_event_track.last_notify_id) {
            size_t fresh = 0;  // newest-first: everything from the first already-seen entry on is older still
            while (fresh < history->len && history->items[fresh].id > g_event_track.last_notify_id) fresh++;
            for (size_t i = fresh; i-- > 0;) {  // emit oldest-first
                json_set_object(&params);
                arpc_set_cstr(&params, "level", events_level_name(history->items[i].level));
                arpc_set_str(&params, "message", str_view(&history->items[i].message));
                events_broadcast(conns, count, "event.notification", &params);
            }
        }
    }

    g_event_track.last_pane_id = pane_id;
    g_event_track.last_cursor = cursor;
    g_event_track.last_mode = mode;
    g_event_track.last_replace_mode = replace_mode;
    g_event_track.last_change_epoch = change_epoch;
    g_event_track.last_notify_id = history->len == 0 ? g_event_track.last_notify_id : history->items[0].id;
}

#else

void agent_rpc_start(void) {}
void agent_rpc_stop(void) {}
void agent_rpc_poll_once(struct EditorState *editor) { (void)editor; }
void agent_rpc_socket_path(Str *out) { str_clear(out); }

#endif  // !defined(__EMSCRIPTEN__) && !defined(_WIN32)
