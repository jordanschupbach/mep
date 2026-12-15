// The agent socket's built-in methods for the editor core: the
// participant cursor, buffers, files, panes, commands, the session,
// state.dump, workspaces and projects -- and the dispatcher that routes a
// request to them, to the CAD/FEM kernel's table, to the other areas'
// tables (agent_rpc_cad.c, agent_rpc_model.c, agent_rpc_image.c), or to a
// ui.* method the UI registered.
//
// Every RPC method is a thin wrapper around an editor function that
// already exists for the embedded-Lua `mep.*` API (see agent_rpc.h).
// Handlers are deliberately as lenient about malformed/missing params as
// the getters in agent_rpc_internal.h are (a missing field reads as 0/""
// rather than erroring), matching how the rest of this codebase's
// Lua-facing API already treats its arguments. session.setStatus is the
// one exception to "wraps an editor function" -- there's no editor-side
// concept of an agent's own status, it's purely connection-local state
// (COLLAB_CURSORS_PLAN.md Phase 1g), surfaced to rendering only via the
// participant list.
//
// cursor.get/set and buffer.insertText/setLine/replaceLines/switch are
// *participant-scoped*: they read/write the connection's own independent
// cursor (see conn_cursor_init below and AgentConn's fields), not the
// human's real Pane::cursor -- COLLAB_CURSORS_PLAN.md Phase 1b. Before
// that change these all acted on the human's real, shared cursor: an
// agent calling buffer.insertText would yank the human's actual
// on-screen cursor and type into whatever buffer they had open.
// Everything else here (buffer.setLines/create/filename/list/getLines,
// file.*, pane.*, command.run, session.info, state.dump) remains
// global/real-editor-scoped -- these are "control the editor" actions,
// not "type as this participant" ones.

#include "agent_rpc.h"

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdlib.h>
#include <string.h>

#include "agent_rpc_internal.h"
#include "base/array.h"
#include "cad_fem_api.h"
#include "editor_bridge.h"
#include "editor_collab.h"
#include "editor_state.h"
#include "editor_workspace.h"

// --- The connection's own cursor ------------------------------------------

// Best-effort discovery of "the project's readme" -- a never-yet-
// positioned agent's default cursor location (COLLAB_CURSORS_PLAN.md).
// Case-insensitive match on a regular file whose name starts with
// "readme" in the current working directory (covers README, README.md,
// README.org, readme.txt, Readme.rst, ...), in directory order. Leaves
// `out` empty (caller falls back to something else) if none is found or
// the directory can't be listed. The name is the bare, ORIGINAL-case
// filename: FindOrCreateBuffer dedups by exact Buffer::filename string
// equality, and a buffer opened via `mep README.org` or `:e README.org`
// stores exactly that relative, original-case name (an absolute path or
// the lowercased copy each once silently created a duplicate buffer).
static void arpc_find_readme(Str *out) {
    DIR *dir = opendir(".");
    if (!dir) return;
    const struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        const char *name = entry->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        struct stat st;
        if (stat(name, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        const StrView sv = sv_from_cstr(name);
        if (sv.len >= 6 && sv_eq_ignore_ascii_case(sv_sub(sv, 0, 6), SV_LIT("readme"))) {
            str_set(out, sv_from_cstr(name));
            break;
        }
    }
    closedir(dir);
}

// Seeds a connection's own independent cursor (COLLAB_CURSORS_PLAN.md)
// the first time it's needed -- either right after session.identify (so
// a newly registered agent has a real, visible cursor immediately, not
// only once it happens to make its first edit) or lazily on first use by
// a participant-scoped method for a connection that skipped identify.
// Idempotent (a no-op once already seeded), so a real edit's position is
// never clobbered by a later call: "no edits yet this session" -> the
// project's readme, row 0, col 0 (without switching any pane to it --
// only a buffer id is resolved); readme not found -> a one-time snapshot
// of the human's current buffer/cursor. Once any real cursor.set/
// buffer.insertText/etc. call happens, that position sticks -- "last
// known edit location" for the rest of this connection's life.
static void arpc_conn_cursor_init(EditorState *editor, AgentConn *conn) {
    if (conn->cursor_buffer_id >= 0) return;
    Str readme = STR_INIT;
    arpc_find_readme(&readme);
    if (readme.len > 0) {
        conn->cursor_buffer_id = editor_buffer_find_or_create(editor, str_view(&readme));
        conn->cursor.row = 0;
        conn->cursor.col = 0;
        str_free(&readme);
        return;
    }
    str_free(&readme);
    conn->cursor_buffer_id = editor_current_buffer_id(editor);
    conn->cursor = arpc_cur_pane(editor)->cursor;
}

static bool m_cursor_get(AgentRpcCall *c) {
    arpc_conn_cursor_init(c->editor, c->conn);
    arpc_cursor_json(c->result, c->conn->cursor.row, c->conn->cursor.col);
    arpc_set_num(c->result, "buffer_id", c->conn->cursor_buffer_id);
    return true;
}

static bool m_cursor_set(AgentRpcCall *c) {
    arpc_conn_cursor_init(c->editor, c->conn);
    if (arpc_has(c->params, "buffer_id")) c->conn->cursor_buffer_id = arpc_int(c->params, "buffer_id", 0);
    int row = arpc_int(c->params, "row", 0);
    int col = arpc_int(c->params, "col", 0);
    editor_collab_clamp_local(c->editor, c->conn->cursor_buffer_id, &row, &col);
    c->conn->cursor.row = row;
    c->conn->cursor.col = col;
    json_set_object(c->result);
    return true;
}

static void arpc_conn_set_status(AgentConn *conn, const char *status) { str_set(&conn->status, sv_from_cstr(status)); }

static bool m_buffer_insert_text(AgentRpcCall *c) {
    arpc_conn_cursor_init(c->editor, c->conn);
    int row = c->conn->cursor.row, col = c->conn->cursor.col;
    editor_buffer_insert_text_at(c->editor, c->conn->cursor_buffer_id, &row, &col, arpc_str(c->params, "text"));
    c->conn->cursor.row = row;
    c->conn->cursor.col = col;
    arpc_conn_set_status(c->conn, "writing");
    json_set_object(c->result);
    return true;
}

static bool m_buffer_set_line(AgentRpcCall *c) {
    arpc_conn_cursor_init(c->editor, c->conn);
    const int row = arpc_has(c->params, "row") ? arpc_int(c->params, "row", 0) : c->conn->cursor.row;
    editor_buffer_set_line_at(c->editor, c->conn->cursor_buffer_id, row, arpc_str(c->params, "text"));
    arpc_conn_set_status(c->conn, "writing");
    json_set_object(c->result);
    return true;
}

// Each element of the array `value` read as a string ("" for a non-string);
// nothing for a non-array.
static void arpc_string_list(const JsonValue *value, StrList *out) {
    size_t count = 0;
    const JsonValue *items = arpc_items(value, &count);
    for (size_t i = 0; i < count; i++) strlist_push(out, arpc_as_str(&items[i]));
}

static bool m_buffer_replace_lines(AgentRpcCall *c) {
    arpc_conn_cursor_init(c->editor, c->conn);
    StrList lines = {0};
    arpc_string_list(arpc_get(c->params, "lines"), &lines);
    editor_buffer_replace_lines_at(c->editor, c->conn->cursor_buffer_id, arpc_int(c->params, "start", 0),
                                   arpc_int(c->params, "end", 0), &lines);
    strlist_free(&lines);
    arpc_conn_set_status(c->conn, "writing");
    json_set_object(c->result);
    return true;
}

static bool m_buffer_set_lines(AgentRpcCall *c) {
    StrList lines = {0};
    arpc_string_list(arpc_get(c->params, "lines"), &lines);
    editor_buffer_set_lines_for_lua(c->editor, arpc_int(c->params, "buffer_id", -1), &lines);
    strlist_free(&lines);
    json_set_object(c->result);
    return true;
}

static bool m_buffer_switch(AgentRpcCall *c) {
    arpc_conn_cursor_init(c->editor, c->conn);
    const int buffer_id = arpc_int(c->params, "buffer_id", -1);
    if (buffer_id < 0 || buffer_id >= arpc_buffer_count(c->editor)) return arpc_fail(c, -32602, "unknown buffer_id");
    c->conn->cursor_buffer_id = buffer_id;
    c->conn->cursor.row = 0;
    c->conn->cursor.col = 0;
    json_set_object(c->result);
    return true;
}

static bool m_session_identify(AgentRpcCall *c) {
    const StrView name = arpc_str(c->params, "name");
    if (name.len > 0) str_set(&c->conn->display_name, name);
    // Optional; only ever set, never cleared -- an agent re-identifying
    // to rename itself (mep_identify's documented use) normally omits
    // it, and shouldn't lose its terminal pairing for that.
    const int terminal_buffer_id = arpc_int(c->params, "terminal_buffer_id", -1);
    if (terminal_buffer_id >= 0 && terminal_buffer_id < arpc_buffer_count(c->editor)) {
        c->conn->terminal_buffer_id = terminal_buffer_id;
    }
    // A registered (identified) agent should have a real, visible cursor
    // right away, not only once it happens to make its first edit.
    arpc_conn_cursor_init(c->editor, c->conn);
    json_set_object(c->result);
    arpc_set_str(c->result, "participant_id", str_view(&c->conn->participant_id));
    arpc_set_str(c->result, "name", str_view(&c->conn->display_name));
    return true;
}

static bool m_session_set_status(AgentRpcCall *c) {
    static const char *const kValidStatuses[] = {"idle", "thinking", "writing", "awaiting_input", "done"};
    const StrView status = arpc_str(c->params, "status");
    bool valid = false;
    for (size_t i = 0; i < sizeof kValidStatuses / sizeof kValidStatuses[0]; i++) {
        if (sv_eq_cstr(status, kValidStatuses[i])) valid = true;
    }
    if (!valid) return arpc_fail(c, -32602, "status must be one of: idle, thinking, writing, awaiting_input, done");
    str_set(&c->conn->status, status);
    json_set_object(c->result);
    return true;
}

// COLLAB_CURSORS_PLAN.md Phase 1g -- lets a connected agent see who else
// is here (other agents, human :CollabJoin peers) and each agent's
// status badge, the same information the tab-bar chip strip renders,
// without needing to look at the screen. `has_location` false means the
// human peer's collaboration hasn't reported a presence yet (an agent's
// own cursor always has a location once identified).
static void arpc_participant_visit(void *context, const EditorParticipant *p) {
    JsonValue j;
    json_init(&j);
    json_set_object(&j);
    arpc_set_str(&j, "id", p->id);
    arpc_set_str(&j, "name", p->name);
    arpc_set_cstr(&j, "kind", p->agent ? "agent" : "human");
    arpc_set_num(&j, "buffer_id", p->buffer_id);
    arpc_set_bool(&j, "has_location", p->has_location);
    if (p->has_location) arpc_cursor_json(arpc_set(&j, "cursor"), p->row, p->col);
    arpc_set_str(&j, "status", p->status);  // "" for a human peer, or an agent that hasn't reported one
    arpc_set_num(&j, "terminal_buffer_id", p->terminal_buffer_id);  // -1 unless the agent identified with one
    arpc_push((JsonValue *)context, &j);
}

static bool m_session_list_participants(AgentRpcCall *c) {
    json_set_array(c->result);
    editor_collab_participants(c->editor, arpc_participant_visit, c->result);
    return true;
}

static bool m_buffer_create(AgentRpcCall *c) {
    json_set_object(c->result);
    arpc_set_num(c->result, "buffer_id", editor_buffer_create_for_lua(c->editor));
    return true;
}

static bool m_buffer_filename(AgentRpcCall *c) {
    Str name = STR_INIT;
    editor_buffer_filename_for_lua(c->editor, arpc_int(c->params, "buffer_id", -1), &name);
    json_set_object(c->result);
    arpc_set_str(c->result, "filename", str_view(&name));
    str_free(&name);
    return true;
}

static bool m_file_open(AgentRpcCall *c) {
    editor_file_load(c->editor, arpc_str(c->params, "path"));
    json_set_object(c->result);
    return true;
}

static bool m_file_save(AgentRpcCall *c) {
    Str path = STR_INIT;
    if (arpc_has(c->params, "path")) {
        str_set(&path, arpc_str(c->params, "path"));
    } else {
        editor_buffer_filename_for_lua(c->editor, editor_current_buffer_id(c->editor), &path);
    }
    const bool ok = editor_file_save(c->editor, str_view(&path));
    str_free(&path);
    json_set_object(c->result);
    arpc_set_bool(c->result, "ok", ok);
    return true;
}

static const Tab *arpc_active_tab(const EditorState *editor) {
    const Workspace *ws = arpc_active_workspace(editor);
    return &ws->tabs.items[ws->active_tab];
}

static bool m_pane_split(AgentRpcCall *c) {
    const bool vertical = sv_eq_cstr(arpc_str(c->params, "dir"), "vertical");
    Str cmd = STR_INIT;
    str_set(&cmd, vertical ? SV_LIT("vsplit ") : SV_LIT("split "));
    if (arpc_has(c->params, "file")) str_append(&cmd, arpc_str(c->params, "file"));
    editor_command_run_sv(c->editor, str_view(&cmd));
    str_free(&cmd);
    json_set_object(c->result);
    arpc_set_num(c->result, "pane_id", arpc_active_tab(c->editor)->active_pane_id);
    return true;
}

static bool m_pane_close(AgentRpcCall *c) {
    editor_command_run_sv(c->editor, SV_LIT("close"));
    json_set_object(c->result);
    return true;
}

static bool m_pane_resize(AgentRpcCall *c) {
    editor_pane_resize_active_sv(c->editor, arpc_str(c->params, "direction"), (float)arpc_num(c->params, "step", 0.0));
    json_set_object(c->result);
    return true;
}

static bool m_pane_focus(AgentRpcCall *c) {
    editor_pane_focus(c->editor, arpc_int(c->params, "pane_id", 0));
    json_set_object(c->result);
    return true;
}

static bool m_pane_split_with_buffer(AgentRpcCall *c) {
    const bool horizontal = sv_eq_cstr(arpc_str(c->params, "dir"), "horizontal");
    editor_pane_split_with_buffer_tab(c->editor, arpc_int(c->params, "source_pane_id", 0), arpc_int(c->params, "buffer_id", 0),
                                      arpc_int(c->params, "dest_pane_id", 0), horizontal,
                                      arpc_bool(c->params, "before", false));
    json_set_object(c->result);
    return true;
}

static bool m_command_run(AgentRpcCall *c) {
    StrView cmd = arpc_str(c->params, "cmd");
    if (cmd.len > 0 && cmd.ptr[0] == ':') cmd = sv_tail(cmd, 1);  // tolerate a pasted-looking ":cmd" same as bare "cmd"
    editor_command_run_sv(c->editor, cmd);
    json_set_object(c->result);
    return true;
}

static bool m_session_info(AgentRpcCall *c) {
    JsonValue *j = c->result;
    json_set_object(j);
    arpc_set_num(j, "pid", getpid());
    Str cwd = STR_INIT;
    char *dir = getcwd(NULL, 0);
    if (dir) str_set(&cwd, sv_from_cstr(dir));
    free(dir);
    arpc_set_str(j, "cwd", str_view(&cwd));
    str_free(&cwd);
    // WORKSPACES_PLAN.md Phase 11: `cwd` stays (== workspace_root by
    // decision 4) alongside the explicit project/workspace fields.
    const Project *project = arpc_active_project(c->editor);
    const Workspace *ws = arpc_active_workspace(c->editor);
    arpc_set_str(j, "project", str_view(&project->name));
    arpc_set_str(j, "project_root", str_view(&project->root));
    arpc_set_str(j, "workspace", str_view(&ws->name));
    arpc_set_num(j, "workspace_id", ws->id);
    arpc_set_str(j, "workspace_root", str_view(&ws->root));
    arpc_set_str(j, "branch", str_view(&ws->branch));
    JsonValue files;
    json_init(&files);
    json_set_array(&files);
    Str filename = STR_INIT;
    for (int i = 0; i < arpc_buffer_count(c->editor); i++) {
        str_clear(&filename);
        editor_buffer_filename_for_lua(c->editor, i, &filename);
        if (filename.len > 0) arpc_push_str(&files, str_view(&filename));
    }
    str_free(&filename);
    arpc_put(j, "open_files", &files);
    return true;
}

static void arpc_tabs_json(JsonValue *out, const Workspace *ws, bool with_id) {
    json_set_array(out);
    for (size_t i = 0; i < ws->tabs.len; i++) {
        const Tab *tab = &ws->tabs.items[i];
        JsonValue tj;
        json_init(&tj);
        json_set_object(&tj);
        if (with_id) arpc_set_num(&tj, "id", tab->id);
        arpc_set_num(&tj, "active_pane_id", tab->active_pane_id);
        if (tab->root) {
            arpc_split_node_json(arpc_set(&tj, "root"), tab->root);
        } else {
            json_set_object(arpc_set(&tj, "root"));
        }
        arpc_push(out, &tj);
    }
}

static void arpc_workspace_json(JsonValue *out, const Workspace *ws, bool active) {
    json_set_object(out);
    arpc_set_num(out, "id", ws->id);
    arpc_set_str(out, "name", str_view(&ws->name));
    arpc_set_str(out, "root", str_view(&ws->root));
    arpc_set_str(out, "branch", str_view(&ws->branch));
    arpc_set_bool(out, "primary", ws->primary);
    arpc_set_bool(out, "creating", ws->creating);
    arpc_set_bool(out, "active", active);
}

static bool m_state_dump(AgentRpcCall *c) {
    const EditorState *editor = c->editor;
    JsonValue tabs;
    json_init(&tabs);
    arpc_tabs_json(&tabs, arpc_active_workspace(editor), false);
    JsonValue buffers;
    json_init(&buffers);
    json_set_array(&buffers);
    for (int i = 0; i < arpc_buffer_count(editor); i++) {
        JsonValue b;
        json_init(&b);
        arpc_buffer_summary_json(&b, c->editor, i);
        arpc_push(&buffers, &b);
    }
    JsonValue *j = c->result;
    json_set_object(j);
    // Top-level tabs/active_tab are the *active workspace's*, kept for one
    // release so existing agent code keeps working (WORKSPACES_PLAN.md
    // Phase 11); the nested projects[] below is the real shape.
    arpc_set_num(j, "active_tab", arpc_active_workspace(editor)->active_tab);
    arpc_put(j, "tabs", &tabs);
    arpc_set_cstr(j, "tabs_deprecated", "top-level tabs/active_tab are the active workspace's; use projects[].workspaces[].tabs");
    arpc_put(j, "buffers", &buffers);
    JsonValue projects;
    json_init(&projects);
    json_set_array(&projects);
    for (size_t pi = 0; pi < editor->projects_.len; pi++) {
        const Project *p = &editor->projects_.items[pi];
        const bool active_project = (int)pi == editor->active_project_;
        JsonValue pj;
        json_init(&pj);
        json_set_object(&pj);
        arpc_set_num(&pj, "id", p->id);
        arpc_set_str(&pj, "name", str_view(&p->name));
        arpc_set_str(&pj, "root", str_view(&p->root));
        arpc_set_bool(&pj, "is_git", p->is_git);
        arpc_set_bool(&pj, "active", active_project);
        arpc_set_num(&pj, "active_workspace", p->active_workspace);
        JsonValue wss;
        json_init(&wss);
        json_set_array(&wss);
        for (size_t wi = 0; wi < p->workspaces.len; wi++) {
            const Workspace *ws = &p->workspaces.items[wi];
            JsonValue wj;
            json_init(&wj);
            arpc_workspace_json(&wj, ws, active_project && (int)wi == p->active_workspace);
            arpc_set_num(&wj, "active_tab", ws->active_tab);
            JsonValue wtabs;
            json_init(&wtabs);
            arpc_tabs_json(&wtabs, ws, true);
            arpc_put(&wj, "tabs", &wtabs);
            arpc_push(&wss, &wj);
        }
        arpc_put(&pj, "workspaces", &wss);
        arpc_push(&projects, &pj);
    }
    arpc_set_num(j, "active_project", editor->active_project_);
    arpc_put(j, "projects", &projects);
    if (arpc_has(c->params, "areas")) {
        size_t count = 0;
        const JsonValue *requested = arpc_get(c->params, "areas");
        if (!arpc_is_array(requested)) return arpc_fail(c, -32602, "areas must be an array of strings");
        const JsonValue *names = arpc_items(requested, &count);
        JsonValue areas;
        json_init(&areas);
        json_set_object(&areas);
        for (size_t i = 0; i < count; i++) {
            if (!arpc_is_string(&names[i])) {
                json_free(&areas);
                return arpc_fail(c, -32602, "areas must be an array of strings");
            }
            const StrView name = str_view(&names[i].string);
            if (json_object_get(&areas, name) != NULL) continue;
            JsonValue area;
            json_init(&area);
            if (!agent_rpc_dump_area(c, name, &area)) {
                json_free(&area);
                json_free(&areas);
                return false;
            }
            JsonValue *slot = json_object_set(&areas, name);
            *slot = area;
        }
        arpc_put(j, "areas", &areas);
    }
    return true;
}

// Depth-first search for the leaf pane with `pane_id` -- Pane::id is
// stable across split-tree restructuring and a client that only knows a
// pane_id (e.g. from an earlier pane.split/state.dump result) has no
// reason to also track which tab it lives in.
static const Pane *arpc_find_pane(const SplitNode *node, int pane_id) {
    if (node->dir == SPLIT_LEAF) return node->pane.id == pane_id ? &node->pane : NULL;
    for (size_t i = 0; i < node->children.len; i++) {
        const Pane *found = arpc_find_pane(node->children.items[i], pane_id);
        if (found) return found;
    }
    return NULL;
}

static bool m_pane_get(AgentRpcCall *c) {
    const EditorState *editor = c->editor;
    const int pane_id =
        arpc_has(c->params, "pane_id") ? arpc_int(c->params, "pane_id", 0) : arpc_active_tab(editor)->active_pane_id;
    // Every workspace of every project (Phase 11): pane ids are global.
    for (size_t pi = 0; pi < editor->projects_.len; pi++) {
        const Project *p = &editor->projects_.items[pi];
        for (size_t wi = 0; wi < p->workspaces.len; wi++) {
            const Workspace *ws = &p->workspaces.items[wi];
            for (size_t ti = 0; ti < ws->tabs.len; ti++) {
                const Tab *tab = &ws->tabs.items[ti];
                if (!tab->root) continue;
                const Pane *pane = arpc_find_pane(tab->root, pane_id);
                if (pane) {
                    arpc_pane_json(c->result, pane);
                    arpc_set_num(c->result, "workspace_id", ws->id);
                    arpc_set_num(c->result, "project_id", p->id);
                    return true;
                }
            }
        }
    }
    return arpc_fail(c, -32602, "no such pane_id");
}

// --- Workspaces / projects (WORKSPACES_PLAN.md Phase 11) -----------------

static const Workspace *arpc_find_workspace(const EditorState *editor, int id) {
    size_t project, workspace;
    return editor_workspace_indices(editor, id, &project, &workspace)
               ? &editor->projects_.items[project].workspaces.items[workspace]
               : NULL;
}

static int arpc_workspace_count(const EditorState *editor) { return (int)arpc_active_project(editor)->workspaces.len; }

static bool m_workspace_list(AgentRpcCall *c) {
    const Project *p = arpc_active_project(c->editor);
    json_set_array(c->result);
    for (size_t wi = 0; wi < p->workspaces.len; wi++) {
        JsonValue wj;
        json_init(&wj);
        arpc_workspace_json(&wj, &p->workspaces.items[wi], (int)wi == p->active_workspace);
        arpc_push(c->result, &wj);
    }
    return true;
}

static bool m_workspace_switch(AgentRpcCall *c) {
    int id = -1;
    if (arpc_is_number(arpc_get(c->params, "id"))) {
        id = arpc_int(c->params, "id", 0);
    } else if (arpc_is_string(arpc_get(c->params, "name"))) {
        id = editor_workspace_resolve_arg(c->editor, arpc_str(c->params, "name"));
    }
    if (id < 0 || !arpc_find_workspace(c->editor, id)) return arpc_fail(c, -32602, "no such workspace");
    if (!editor_workspace_switch(c->editor, id)) {
        return arpc_fail_sv(c, -32000, "", str_view(&c->editor->status_message_));
    }
    json_set_object(c->result);
    return true;
}

static bool m_workspace_create(AgentRpcCall *c) {
    const StrView name = arpc_str(c->params, "name");
    if (name.len == 0) return arpc_fail(c, -32602, "name required");
    Str name_copy = STR_INIT;  // `name` points into params, which outlive the call; copied for clarity of ownership
    str_set(&name_copy, name);
    const int before = arpc_workspace_count(c->editor);
    editor_workspace_create(c->editor, name, arpc_bool(c->params, "attach", false));
    if (arpc_workspace_count(c->editor) == before) {
        str_free(&name_copy);
        return arpc_fail_sv(c, -32000, "", str_view(&c->editor->status_message_));
    }
    const Workspace *ws = editor_workspace_find_name(arpc_active_project(c->editor), str_view(&name_copy));
    json_set_object(c->result);
    arpc_set_num(c->result, "id", ws ? ws->id : -1);
    arpc_set_str(c->result, "name", str_view(&name_copy));
    // On a git project `git worktree add` runs asynchronously: the
    // workspace is `creating` until it finishes, then an
    // event.workspaceChanged (or an event.notify carrying git's error
    // text, same as the toast) follows. Poll workspace.list for
    // `creating == false`.
    arpc_set_bool(c->result, "creating", ws ? ws->creating : false);
    arpc_set_str(c->result, "root", ws ? str_view(&ws->root) : SV_LIT(""));
    str_free(&name_copy);
    return true;
}

static bool m_workspace_delete(AgentRpcCall *c) {
    Str arg = STR_INIT;
    if (arpc_is_number(arpc_get(c->params, "id"))) {
        const Workspace *ws = arpc_find_workspace(c->editor, arpc_int(c->params, "id", 0));
        if (!ws) return arpc_fail(c, -32602, "no such workspace");
        str_set(&arg, str_view(&ws->name));
    } else {
        str_set(&arg, arpc_str(c->params, "name"));
    }
    const int before = arpc_workspace_count(c->editor);
    editor_workspace_remove(c->editor, str_view(&arg), arpc_bool(c->params, "force", false));
    str_free(&arg);
    json_set_object(c->result);
    // Git-backed deletes finish asynchronously (git worktree remove);
    // `deleted` reports the synchronous outcome only.
    arpc_set_bool(c->result, "deleted", arpc_workspace_count(c->editor) < before);
    arpc_set_str(c->result, "message", str_view(&c->editor->status_message_));
    return true;
}

static bool m_project_list(AgentRpcCall *c) {
    const EditorState *editor = c->editor;
    json_set_array(c->result);
    for (size_t pi = 0; pi < editor->projects_.len; pi++) {
        const Project *p = &editor->projects_.items[pi];
        JsonValue pj;
        json_init(&pj);
        json_set_object(&pj);
        arpc_set_num(&pj, "id", p->id);
        arpc_set_str(&pj, "name", str_view(&p->name));
        arpc_set_str(&pj, "root", str_view(&p->root));
        arpc_set_bool(&pj, "is_git", p->is_git);
        arpc_set_num(&pj, "workspace_count", (int)p->workspaces.len);
        arpc_set_bool(&pj, "active", (int)pi == editor->active_project_);
        arpc_push(c->result, &pj);
    }
    return true;
}

static bool m_project_switch(AgentRpcCall *c) {
    int id = -1;
    if (arpc_is_number(arpc_get(c->params, "id"))) {
        id = arpc_int(c->params, "id", 0);
    } else if (arpc_is_string(arpc_get(c->params, "name"))) {
        id = editor_project_resolve_arg(c->editor, arpc_str(c->params, "name"));
    }
    if (id < 0 || editor_workspace_project_index(c->editor, id) < 0) return arpc_fail(c, -32602, "no such project");
    editor_project_switch(c->editor, id);
    json_set_object(c->result);
    return true;
}

static bool m_project_open(AgentRpcCall *c) {
    const StrView root = arpc_str(c->params, "root");
    if (root.len == 0) return arpc_fail(c, -32602, "root required");
    bool restored = false;
    const int id = editor_project_load(c->editor, root, &restored);
    if (id < 0) return arpc_fail_sv(c, -32602, "", str_view(&c->editor->status_message_));
    json_set_object(c->result);
    arpc_set_num(c->result, "id", id);
    arpc_set_bool(c->result, "restored", restored);
    arpc_set_str(c->result, "root", str_view(&arpc_active_project(c->editor)->root));
    return true;
}

static bool m_project_close(AgentRpcCall *c) {
    const int id = arpc_is_number(arpc_get(c->params, "id"))
                       ? arpc_int(c->params, "id", 0)
                       : editor_project_resolve_arg(c->editor, arpc_str_or(c->params, "name", ""));
    if (id < 0) return arpc_fail(c, -32602, "no such project");
    if (!editor_project_close(c->editor, id, arpc_bool(c->params, "force", false))) {
        return arpc_fail_sv(c, -32000, "", str_view(&c->editor->status_message_));
    }
    json_set_object(c->result);
    return true;
}

static bool arpc_buffer_in_active_workspace(const EditorState *editor, const BufferCore *buf) {
    return buf->workspace_id == -1 || buf->workspace_id == arpc_active_workspace(editor)->id;
}

static bool m_buffer_list(AgentRpcCall *c) {
    // Workspace-scoped by default (WORKSPACES_PLAN.md Phase 4/11):
    // {"workspace": "all"} lists everything, {"workspace": <id>} one
    // specific workspace's buffers.
    const JsonValue *wsel = arpc_get(c->params, "workspace");
    const bool all = arpc_is_string(wsel) && sv_eq_cstr(str_view(&wsel->string), "all");
    const int ws_id = arpc_is_number(wsel) ? arpc_as_int(wsel, 0) : -2;
    json_set_array(c->result);
    for (int i = 0; i < arpc_buffer_count(c->editor); i++) {
        const BufferCore *buf = editor_buffer_core_at(c->editor, i);
        if (buf->deleted) continue;
        if (!all) {
            if (ws_id != -2) {
                if (buf->workspace_id != ws_id && buf->workspace_id != -1) continue;
            } else if (!arpc_buffer_in_active_workspace(c->editor, buf)) {
                continue;
            }
        }
        JsonValue b;
        json_init(&b);
        arpc_buffer_summary_json(&b, c->editor, i);
        arpc_push(c->result, &b);
    }
    return true;
}

static bool m_buffer_get_lines(AgentRpcCall *c) {
    const int buffer_id = arpc_int(c->params, "buffer_id", -1);
    if (buffer_id < 0 || buffer_id >= arpc_buffer_count(c->editor)) return arpc_fail(c, -32602, "unknown buffer_id");
    const BufferCore *buf = editor_buffer_core_at(c->editor, buffer_id);
    const int line_count = (int)buf->lines.len;
    int start = arpc_has(c->params, "start") ? arpc_int(c->params, "start", 0) : 0;
    int end = arpc_has(c->params, "end") ? arpc_int(c->params, "end", 0) : line_count;
    start = start < line_count ? start : line_count;
    start = start > 0 ? start : 0;
    end = end < line_count ? end : line_count;
    end = end > start ? end : start;
    JsonValue lines;
    json_init(&lines);
    json_set_array(&lines);
    for (int i = start; i < end; i++) arpc_push_str(&lines, str_view(&buf->lines.items[i]));
    json_set_object(c->result);
    arpc_set_num(c->result, "buffer_id", buffer_id);
    arpc_put(c->result, "lines", &lines);
    return true;
}

const AgentRpcMethod agent_rpc_core_methods[] = {
    {"cursor.get", m_cursor_get},
    {"cursor.set", m_cursor_set},
    {"buffer.insertText", m_buffer_insert_text},
    {"buffer.setLine", m_buffer_set_line},
    {"buffer.replaceLines", m_buffer_replace_lines},
    {"buffer.setLines", m_buffer_set_lines},
    {"buffer.switch", m_buffer_switch},
    {"session.identify", m_session_identify},
    {"session.setStatus", m_session_set_status},
    {"session.listParticipants", m_session_list_participants},
    {"buffer.create", m_buffer_create},
    {"buffer.filename", m_buffer_filename},
    {"file.open", m_file_open},
    {"file.save", m_file_save},
    {"pane.split", m_pane_split},
    {"pane.close", m_pane_close},
    {"pane.resize", m_pane_resize},
    {"pane.focus", m_pane_focus},
    {"pane.splitWithBuffer", m_pane_split_with_buffer},
    {"command.run", m_command_run},
    {"session.info", m_session_info},
    {"state.dump", m_state_dump},
    {"pane.get", m_pane_get},
    {"workspace.list", m_workspace_list},
    {"workspace.switch", m_workspace_switch},
    {"workspace.create", m_workspace_create},
    {"workspace.delete", m_workspace_delete},
    {"project.list", m_project_list},
    {"project.switch", m_project_switch},
    {"project.open", m_project_open},
    {"project.close", m_project_close},
    {"buffer.list", m_buffer_list},
    {"buffer.getLines", m_buffer_get_lines},
    {NULL, NULL},
};

// --- Dispatch -----------------------------------------------------------------

static AgentRpcHandler arpc_find_handler(StrView method) {
    static const AgentRpcMethod *const kTables[] = {agent_rpc_core_methods, agent_rpc_cad_methods, agent_rpc_model_methods,
                                                    agent_rpc_image_methods};
    for (size_t t = 0; t < sizeof kTables / sizeof kTables[0]; t++) {
        for (const AgentRpcMethod *m = kTables[t]; m->name; m++) {
            if (sv_eq_cstr(method, m->name)) return m->handler;
        }
    }
    return NULL;
}

bool agent_rpc_dispatch(void *ctx, AgentConn *conn, StrView method, const JsonValue *params, JsonValue *result,
                        int *error_code, Str *error_message) {
    AgentRpcCall call = {(EditorState *)ctx, conn, method, params, result, error_code, error_message};
    // Everything plans/CAD_FEM_PLAN.md Part K declares, dispatched from its
    // own table, so a method added there is reachable here without a
    // second edit. MATCHED AGAINST THE TABLE, NOT A PREFIX: the kernel
    // session answers to `part.*`/`fem.*`, and the in-pane CAD buffer's
    // `cad.*` methods below (cad.new, cad.info, cad.export ...) must not be
    // shadowed by it. ONE SESSION PER PROCESS, NOT PER CONNECTION, and
    // deliberately: a document an agent built is a thing a human in the
    // same editor should be able to mesh, the same posture as buffers.
    if (cad_fem_find_method(method) != NULL) {
        Str error = STR_INIT;
        const bool ok = cad_fem_session_call(cad_fem_shared_session(), method, params, result, &error);
        if (!ok) arpc_fail_sv(&call, -32602, "", str_view(&error));
        str_free(&error);
        return ok;
    }
    const AgentRpcHandler handler = arpc_find_handler(method);
    if (handler) return handler(&call);
    // "ui.*" methods the UI registered (agent_transport.h's registry).
    const AgentUiMethod *ui = agent_ui_method_find(method);
    if (ui) {
        Str error = STR_INIT;
        const bool ok = ui->fn(ui->ctx, params, result, &error);
        // (Reported through what() of a std::runtime_error before: up to
        // the first NUL.)
        if (!ok) arpc_fail_sv(&call, -32000, "", sv_from_cstr(str_cstr(&error)));
        str_free(&error);
        return ok;
    }
    return arpc_fail_sv(&call, -32601, "method not found: ", method);
}

#endif  // !defined(__EMSCRIPTEN__) && !defined(_WIN32)
