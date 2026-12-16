// mep's MCP server (built as `mep-mcp`): speaks the Model Context
// Protocol directly over stdio (newline-delimited JSON-RPC 2.0, per the
// MCP spec's stdio transport) and relays every tool call onto mep's own
// agent-control Unix socket (src/agent_rpc.h, Content-Length-framed
// JSON-RPC 2.0, via rpc_framing.h). Dependency-free on purpose: using
// mep's MCP integration needs nothing beyond a C toolchain -- no
// Deno/Node/npm runtime, no @modelcontextprotocol/sdk, no zod. (It
// replaced an earlier Deno/TypeScript server, since removed.) This is the
// binary `claude mcp add` points at (see MEP_AGENT_API.md). Its
// end-to-end test is src/mcp_live_test.c (`just test-gui`).
//
// Deliberately single-threaded and fully synchronous: an MCP client
// drives this over stdio one request at a time and waits for each
// response before sending the next, and mep's own agent socket answers
// each request synchronously within one PollOnce() (see agent_rpc.h's
// own threading comment) -- there is never a reason to have two socket
// operations in flight at once, so no thread/mutex/condvar machinery is
// needed anywhere in this file.
//
// Not linked against mep_core/raylib (see CMakeLists.txt) -- this talks
// to an already-running mep purely as an external client of its Unix
// socket, the same way `socat` or a human would.
//
// Errors follow C_MIGRATION_PLAN.md D4: a function that can fail returns
// bool and fills a `Str *err`, where the C++ threw a std::runtime_error.

#if !defined(_GNU_SOURCE)
#define _GNU_SOURCE  // MSG_NOSIGNAL, getline
#endif

#include "cad_fem_methods.h"
#include "json.h"
#include "persist.h"
#include "rpc_framing.h"

#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <dirent.h>
#include <poll.h>
#include <unistd.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/str.h"

// The (int) of a JSON number, as the C++ static_cast<int> gave it on x86
// (cvttsd2si): out-of-range and NaN values become INT_MIN instead of
// undefined behaviour.
static int json_number_to_int(double d) {
    if (!(d > -2147483649.0 && d < 2147483648.0)) return (-2147483647 - 1);
    return (int)d;
}

// --- mep agent-socket client ------------------------------------------------

// An explicit MEP_AGENT_SOCKET always wins; otherwise exactly one `*.sock` under
// persist_agent_socket_dir() (persist.h -- the same helper mep's own
// src/agent_transport.c binds its listening socket under, so this can never
// drift out of sync with where mep actually puts it) is used
// automatically. Zero or several are both errors: guessing which of several running mep
// windows to drive would be worse than asking.
static bool discover_socket_path(Str *out, Str *err) {
    const char *env = getenv("MEP_AGENT_SOCKET");
    if (env) {
        str_set(out, sv_from_cstr(env));
        return true;
    }

    Str dir = persist_agent_socket_dir();
    if (dir.len == 0) {
        str_free(&dir);
        str_set(err, SV_LIT("cannot determine mep's agent-sockets directory (no $HOME/$XDG_DATA_HOME)"));
        return false;
    }

    // In readdir order, as std::filesystem::directory_iterator listed them.
    StrList candidates = STRLIST_INIT;
    DIR *d = opendir(str_cstr(&dir));
    if (!d) {
        str_clear(err);
        str_appendf(err,
                    "no mep agent sockets found (%s doesn't exist) -- is mep running? it must be a native build, not "
                    "wasm",
                    str_cstr(&dir));
        str_free(&dir);
        return false;
    }
    struct dirent *entry;
    while ((entry = readdir(d)) != NULL) {
        const char *name = entry->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        // std::filesystem::path::extension(): from the last dot, unless
        // that dot starts the name (".sock" alone has no extension).
        const char *dot = strrchr(name, '.');
        if (!dot || dot == name || strcmp(dot, ".sock") != 0) continue;
        Str path = STR_INIT;
        str_appendf(&path, "%s/%s", str_cstr(&dir), name);
        strlist_push(&candidates, str_view(&path));
        str_free(&path);
    }
    closedir(d);
    bool ok = false;
    if (candidates.len == 0) {
        str_clear(err);
        str_appendf(err,
                    "no mep agent sockets found in %s -- is mep running? it must be a native build, not wasm",
                    str_cstr(&dir));
    } else if (candidates.len > 1) {
        str_set(err, SV_LIT("multiple mep agent sockets found: "));
        for (size_t i = 0; i < candidates.len; i++) {
            if (i) str_append(err, SV_LIT(", "));
            str_append(err, str_view(&candidates.items[i]));
        }
        str_append(err, SV_LIT(" -- set MEP_AGENT_SOCKET to the one you want (call the \"mep_session_info\" tool "
                               "against each, or run :AgentSocket in the mep window, to tell them apart)"));
    } else {
        str_set(out, str_view(&candidates.items[0]));
        ok = true;
    }
    strlist_free(&candidates);
    str_free(&dir);
    return ok;
}

// One persistent connection to mep's agent socket, reconnected on demand
// after a drop -- synchronous throughout, since this whole process only
// ever does one thing at a time (see this file's own top comment).
// parsed_queue holds frames read off the wire but not yet
// classified as "the answer to the call in progress" vs "an unsolicited
// event.* push" (a FIFO: entries before parsed_head are already taken);
// events holds the latter, for mep_poll_events to drain.
typedef struct MepSocket {
    int fd;
    int next_id;
    Str read_buffer;
    ARRAY(JsonValue) parsed_queue;
    size_t parsed_head;
    ARRAY(JsonValue) events;
} MepSocket;

enum { kMaxQueuedEvents = 2000 };

static MepSocket g_mep = {-1, 1, STR_INIT, ARRAY_INIT, 0, ARRAY_INIT};

static void mep_socket_clear_parsed(MepSocket *s) {
    for (size_t i = s->parsed_head; i < s->parsed_queue.len; i++) json_free(&s->parsed_queue.items[i]);
    array_clear(&s->parsed_queue);
    s->parsed_head = 0;
}

// Moves the oldest parsed frame into *out (false when there is none).
static bool mep_socket_pop_parsed(MepSocket *s, JsonValue *out) {
    if (s->parsed_head >= s->parsed_queue.len) return false;
    *out = s->parsed_queue.items[s->parsed_head++];
    if (s->parsed_head == s->parsed_queue.len) {
        array_clear(&s->parsed_queue);
        s->parsed_head = 0;
    }
    return true;
}

static void mep_socket_on_frame(void *ctx, StrView body) {
    MepSocket *s = (MepSocket *)ctx;
    JsonValue parsed;
    json_init(&parsed);
    if (json_parse(body, &parsed)) array_push(&s->parsed_queue, parsed);
    else json_free(&parsed);
}

// Takes ownership of *msg.
static void mep_socket_queue_event(MepSocket *s, JsonValue *msg) {
    array_push(&s->events, *msg);
    json_init(msg);
    if (s->events.len > kMaxQueuedEvents) {
        const size_t drop = s->events.len - kMaxQueuedEvents;
        for (size_t i = 0; i < drop; i++) json_free(&s->events.items[i]);
        array_remove_n(&s->events, 0, drop);
    }
}

static void mep_socket_disconnect(MepSocket *s) {
    if (s->fd >= 0) close(s->fd);
    s->fd = -1;
    str_clear(&s->read_buffer);
    mep_socket_clear_parsed(s);
}

static bool mep_socket_ensure_connected(MepSocket *s, Str *err) {
    if (s->fd >= 0) return true;
    Str path = STR_INIT;
    if (!discover_socket_path(&path, err)) {
        str_free(&path);
        return false;
    }
    s->fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s->fd < 0) {
        str_clear(err);
        str_appendf(err, "socket() failed: %s", strerror(errno));
        str_free(&path);
        return false;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (path.len >= sizeof(addr.sun_path)) {
        close(s->fd);
        s->fd = -1;
        str_set(err, SV_LIT("socket path too long: "));
        str_append(err, str_view(&path));
        str_free(&path);
        return false;
    }
    strncpy(addr.sun_path, str_cstr(&path), sizeof(addr.sun_path) - 1);
    if (connect(s->fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        const char *reason = strerror(errno);
        Str msg = STR_INIT;
        str_appendf(&msg, "failed to connect to %s: %s", str_cstr(&path), reason);
        close(s->fd);
        s->fd = -1;
        str_set(err, str_view(&msg));
        str_free(&msg);
        str_free(&path);
        return false;
    }
    str_free(&path);
    return true;
}

// send() with MSG_NOSIGNAL, not write() -- mep can exit/restart out
// from under an already-connected bridge (the whole point of this
// being a separate long-lived process), and writing to a socket
// whose peer already closed raises SIGPIPE by default, which kills
// this entire process before the `n <= 0` check below ever runs.
// MSG_NOSIGNAL turns that into an ordinary EPIPE return instead, so
// the existing disconnect-and-let-the-next-call-reconnect path
// actually gets to run.
static bool mep_socket_write_all(MepSocket *s, StrView data) {
    size_t off = 0;
    while (off < data.len) {
        ssize_t n = send(s->fd, data.ptr + off, data.len - off, MSG_NOSIGNAL);
        if (n <= 0) return false;
        off += (size_t)n;
    }
    return true;
}

// Blocks until at least one full frame is available (parsing more off
// the wire as needed) and moves the oldest one not yet handed back into *out.
static bool mep_socket_read_next_message(MepSocket *s, JsonValue *out, Str *err) {
    for (;;) {
        if (mep_socket_pop_parsed(s, out)) return true;
        char buf[65536];
        ssize_t n = recv(s->fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            mep_socket_disconnect(s);
            str_set(err, SV_LIT("mep agent socket connection closed"));
            return false;
        }
        str_append_n(&s->read_buffer, buf, (size_t)n);
        if (!rpc_pump_frames(&s->read_buffer, mep_socket_on_frame, s)) {
            mep_socket_disconnect(s);
            str_set(err, SV_LIT("mep agent socket: framing error"));
            return false;
        }
    }
}

// Sends `method`/`params` as a new JSON-RPC request and blocks until
// that exact request's response arrives (its "result" copied into
// *result), queuing any interleaved event.* notification for
// mep_socket_drain_events(). Fails, filling *err, on any failure
// (connect, write, disconnect mid-wait, or an RPC-level error
// response) -- callers turn that into an MCP tool error result.
static bool mep_socket_call(MepSocket *s, StrView method, const JsonValue *params, JsonValue *result, Str *err) {
    if (!mep_socket_ensure_connected(s, err)) return false;
    const int id = s->next_id++;
    JsonValue request;
    json_init(&request);
    json_set_object(&request);
    json_set_string(json_object_set(&request, SV_LIT("jsonrpc")), SV_LIT("2.0"));
    json_set_number(json_object_set(&request, SV_LIT("id")), id);
    json_set_string(json_object_set(&request, SV_LIT("method")), method);
    json_copy(json_object_set(&request, SV_LIT("params")), params);
    Str body = STR_INIT;
    json_dump(&body, &request);
    json_free(&request);
    Str framed = STR_INIT;
    rpc_frame_message(&framed, str_view(&body));
    str_free(&body);
    const bool wrote = mep_socket_write_all(s, str_view(&framed));
    str_free(&framed);
    if (!wrote) {
        mep_socket_disconnect(s);
        str_set(err, SV_LIT("mep agent socket: write failed (connection closed)"));
        return false;
    }
    for (;;) {
        JsonValue msg;
        json_init(&msg);
        if (!mep_socket_read_next_message(s, &msg, err)) return false;
        const JsonValue *msg_id = json_object_get(&msg, SV_LIT("id"));
        if (msg_id &&
            json_number_to_int(msg_id->type == JSON_NUMBER ? msg_id->number : 0.0) == id) {
            const JsonValue *error = json_object_get(&msg, SV_LIT("error"));
            if (error) {
                const JsonValue *code = json_object_get(error, SV_LIT("code"));
                const JsonValue *message = json_object_get(error, SV_LIT("message"));
                str_clear(err);
                str_appendf(err, "mep RPC error %d: ",
                            code && code->type == JSON_NUMBER ? json_number_to_int(code->number) : 0);
                if (message && message->type == JSON_STRING) str_append(err, str_view(&message->string));
                else str_append(err, SV_LIT("(no message)"));
                json_free(&msg);
                return false;
            }
            const JsonValue *r = json_object_get(&msg, SV_LIT("result"));
            if (r) json_copy(result, r);
            else json_set_null(result);
            json_free(&msg);
            return true;
        }
        if (json_object_get(&msg, SV_LIT("method"))) mep_socket_queue_event(s, &msg);
        // An "id" that isn't ours and isn't an event notification shouldn't
        // happen on this strictly one-call-at-a-time protocol -- ignore it
        // rather than getting stuck waiting for a response that already
        // went to a request we're not tracking.
        json_free(&msg);
    }
}

static void mep_socket_drain_available_non_blocking(MepSocket *s) {
    if (s->fd < 0) return;
    for (;;) {
        JsonValue m;
        json_init(&m);
        while (mep_socket_pop_parsed(s, &m)) {
            if (json_object_get(&m, SV_LIT("method"))) mep_socket_queue_event(s, &m);
            json_free(&m);
        }
        struct pollfd pfd = {s->fd, POLLIN, 0};
        if (poll(&pfd, 1, 0) <= 0 || !(pfd.revents & POLLIN)) return;  // nothing waiting right now
        char buf[65536];
        ssize_t n = recv(s->fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            mep_socket_disconnect(s);
            return;  // best-effort -- see mep_socket_drain_events's own comment
        }
        str_append_n(&s->read_buffer, buf, (size_t)n);
        rpc_pump_frames(&s->read_buffer, mep_socket_on_frame, s);
    }
}

// Non-blocking: drains whatever's already sitting on the socket into
// events (best-effort -- a disconnect here is silently swallowed,
// since mep_poll_events has nothing useful to report beyond "nothing
// new"), then hands back (as the array *out) and clears everything queued so far.
static void mep_socket_drain_events(MepSocket *s, JsonValue *out) {
    mep_socket_drain_available_non_blocking(s);
    json_set_array(out);
    for (size_t i = 0; i < s->events.len; i++) {
        *json_array_push(out) = s->events.items[i];
    }
    array_clear(&s->events);
}

// --- Tool table --------------------------------------------------------
// One entry per hand-written MCP tool (the CAD/FEM tools are generated
// separately, below). `input_schema` is a literal JSON Schema object (as
// literal text, parsed into JSON when tools/list is answered); every default value (button="left",
// clicks=1, steps=12, ...) is applied by the mep-side handler itself
// (ui_agent.c's RegisterUiAutomationMethods, agent_rpc_methods.c's dispatch), not
// here, so omitting an optional argument is always safe. `rpc_method`
// empty means "handled locally, never reaches mep's socket" -- only
// mep_poll_events does this (see handle_tools_call).
typedef struct ToolSpec {
    const char *name;
    const char *rpc_method;
    const char *description;
    const char *input_schema;  // JSON Schema, as literal text
    bool read_only;            // never auto-nudges the status badge (see announce_working)
} ToolSpec;

#define kNoInput "{\"type\":\"object\"}"

static const ToolSpec kTools[] = {
    {"mep_identify", "session.identify",
     "Set your own display name, shown at your cursor and in mep's tab-bar participant list (with a robot icon, "
     "since you're an AI agent) so the human can see who's editing what. Called automatically once when this MCP "
     "server starts (default name from MEP_AGENT_NAME, else \"Claude\") -- call this again any time to rename "
     "yourself mid-session.",
     "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"}},\"required\":[\"name\"]}", false},
    {"mep_set_status", "session.setStatus",
     "Report what you're currently doing, shown as a small badge on your tab-bar chip so the human can tell at a "
     "glance without reading your output: \"thinking\" (reasoning, no edits yet), \"writing\" (set automatically by "
     "mep_buffer_insert_text/set_line/replace_lines too), \"awaiting_input\" (you've asked the human a question and "
     "are waiting on their reply), \"done\" (finished this task), or \"idle\" (clear the badge). Your next real "
     "action after \"done\" auto-clears the badge to \"thinking\" if you forget to call this yourself.",
     "{\"type\":\"object\",\"properties\":{\"status\":{\"type\":\"string\",\"enum\":[\"idle\",\"thinking\",\"writing\",\"awaiting_input\",\"done\"]}},\"required\":[\"status\"]}",
     false},
    {"mep_list_participants", "session.listParticipants",
     "List everyone currently present in this mep instance -- other connected AI agents and human :CollabJoin "
     "peers -- with each one's name, kind, buffer_id/cursor (if positioned), and status badge (agents only).",
     kNoInput, true},
    {"mep_cursor_get", "cursor.get", "Get your own cursor's position (0-indexed row/col) and which buffer it's in.",
     kNoInput, true},
    {"mep_cursor_set", "cursor.set",
     "Move your own cursor to a specific position (0-indexed row/col), optionally in a different buffer_id -- does "
     "not affect the human's real cursor or any other participant's.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\",\"description\":\"defaults to wherever your cursor already is\"},\"row\":{\"type\":\"integer\"},\"col\":{\"type\":\"integer\"}},\"required\":[\"row\",\"col\"]}",
     false},
    {"mep_buffer_insert_text", "buffer.insertText",
     "Insert text at your own cursor position, as if typed, and advance your cursor past it -- does not touch the "
     "human's real cursor or type into whatever buffer they currently have open.",
     "{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\",\"description\":\"Text to insert; use \\n for newlines\"}},\"required\":[\"text\"]}",
     false},
    {"mep_buffer_set_line", "buffer.setLine",
     "Replace one line (0-indexed) of the buffer your own cursor is currently in with new text.",
     "{\"type\":\"object\",\"properties\":{\"row\":{\"type\":\"integer\"},\"text\":{\"type\":\"string\"}},\"required\":[\"row\",\"text\"]}",
     false},
    {"mep_buffer_replace_lines", "buffer.replaceLines",
     "Replace lines [start, end) (0-indexed, end exclusive) of the buffer your own cursor is currently in with the "
     "given lines -- a general multi-line splice.",
     "{\"type\":\"object\",\"properties\":{\"start\":{\"type\":\"integer\"},\"end\":{\"type\":\"integer\"},\"lines\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}}},\"required\":[\"start\",\"end\",\"lines\"]}",
     false},
    {"mep_buffer_set_lines", "buffer.setLines",
     "Replace a specific buffer's *entire* content by id, regardless of which pane is active -- for writing to a "
     "buffer you aren't currently viewing. Does not create undo history.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"lines\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}}},\"required\":[\"buffer_id\",\"lines\"]}",
     false},
    {"mep_buffer_switch", "buffer.switch",
     "Move your own cursor to a different buffer by id (does not change what the human's real pane is showing).",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}", false},
    {"mep_buffer_create", "buffer.create", "Create a new empty buffer without switching any pane to it. Returns its buffer_id.",
     kNoInput, false},
    {"mep_buffer_filename", "buffer.filename", "Get a buffer's filename by id (empty string for an unsaved/terminal buffer).",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}", true},
    {"mep_buffer_list", "buffer.list",
     "List open buffers: id, filename, modified flag, line count, workspace_id. Scoped to the active workspace by "
     "default; pass workspace: \"all\" for every workspace, or a workspace id for one specific workspace.",
     "{\"type\":\"object\",\"properties\":{\"workspace\":{\"description\":\"an integer workspace id, or \\\"all\\\"\"}}}", true},
    {"mep_workspace_list", "workspace.list",
     "List the active project's workspaces: id, name, root directory, git branch, primary flag, creating flag (git "
     "worktree still being added), active flag.",
     kNoInput, true},
    {"mep_workspace_switch", "workspace.switch",
     "Switch to a workspace by id or name. Changes the working directory to that workspace's root (its git worktree).",
     "{\"type\":\"object\",\"properties\":{\"id\":{\"type\":\"integer\"},\"name\":{\"type\":\"string\"}}}", false},
    {"mep_workspace_create", "workspace.create",
     "Create a workspace. On a git project this adds a worktree on a new branch of the same name (asynchronously: "
     "the reply has creating=true until git finishes -- poll mep_workspace_list, or watch mep_poll_events). "
     "attach=true attaches to an existing branch instead of creating one.",
     "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"},\"attach\":{\"type\":\"boolean\"}},\"required\":[\"name\"]}",
     false},
    {"mep_workspace_delete", "workspace.delete",
     "Delete a workspace by id or name (removes its git worktree; the branch is kept). Refuses the primary "
     "workspace, and one with unsaved buffers unless force=true.",
     "{\"type\":\"object\",\"properties\":{\"id\":{\"type\":\"integer\"},\"name\":{\"type\":\"string\"},\"force\":{\"type\":\"boolean\"}}}",
     false},
    {"mep_project_list", "project.list", "List the loaded projects: id, name, root, is_git, workspace_count, active flag.",
     kNoInput, true},
    {"mep_project_switch", "project.switch", "Switch to a loaded project by id or name.",
     "{\"type\":\"object\",\"properties\":{\"id\":{\"type\":\"integer\"},\"name\":{\"type\":\"string\"}}}", false},
    {"mep_project_open", "project.open",
     "Load a directory as a project (or switch to it if already loaded) and make it active; its saved "
     "workspaces/tabs are restored.",
     "{\"type\":\"object\",\"properties\":{\"root\":{\"type\":\"string\"}},\"required\":[\"root\"]}", false},
    {"mep_buffer_get_lines", "buffer.getLines",
     "Read a range of lines [start, end) (0-indexed, end exclusive) from a buffer by id. Omit start/end for the "
     "whole buffer.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"start\":{\"type\":\"integer\"},\"end\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}",
     true},
    {"mep_file_open", "file.open", "Open a file by path (creates it, same as :e in vim, if it doesn't exist yet).",
     "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}", false},
    {"mep_file_save", "file.save", "Save a buffer to disk. Omit path to save the active buffer to its own existing filename.",
     "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}}}", false},
    {"mep_pane_split", "pane.split", "Split the active pane, focusing the new one. Returns the new pane's id.",
     "{\"type\":\"object\",\"properties\":{\"dir\":{\"type\":\"string\",\"enum\":[\"horizontal\",\"vertical\"],\"description\":\"default horizontal\"},\"file\":{\"type\":\"string\",\"description\":\"file to open in the new pane; default reuses the current buffer\"}}}",
     false},
    {"mep_pane_close", "pane.close", "Close the active pane.", kNoInput, false},
    {"mep_pane_resize", "pane.resize", "Nudge the active pane's split-tree share in a direction.",
     "{\"type\":\"object\",\"properties\":{\"direction\":{\"type\":\"string\",\"description\":\"e.g. \\\"left\\\"/\\\"right\\\"/\\\"up\\\"/\\\"down\\\"\"},\"step\":{\"type\":\"number\"}},\"required\":[\"direction\"]}",
     false},
    {"mep_pane_focus", "pane.focus", "Make a specific pane (by id) the active one within its tab.",
     "{\"type\":\"object\",\"properties\":{\"pane_id\":{\"type\":\"integer\"}},\"required\":[\"pane_id\"]}", false},
    {"mep_pane_split_with_buffer", "pane.splitWithBuffer",
     "Move a buffer tab from one pane into a new split off another pane (drag-and-drop-onto-an-edge equivalent).",
     "{\"type\":\"object\",\"properties\":{\"source_pane_id\":{\"type\":\"integer\"},\"buffer_id\":{\"type\":\"integer\"},\"dest_pane_id\":{\"type\":\"integer\"},\"dir\":{\"type\":\"string\",\"enum\":[\"horizontal\",\"vertical\"]},\"before\":{\"type\":\"boolean\",\"description\":\"place the new split before (left/top of) dest_pane_id, else after\"}},\"required\":[\"source_pane_id\",\"buffer_id\",\"dest_pane_id\",\"dir\",\"before\"]}",
     false},
    {"mep_pane_get", "pane.get", "Get one pane's id/buffer_id/cursor/selection/scroll. Omit pane_id for the active pane.",
     "{\"type\":\"object\",\"properties\":{\"pane_id\":{\"type\":\"integer\"}}}", true},
    {"mep_command_run", "command.run",
     "Run any mep `:` ex-command (without the leading colon), e.g. \"w\", \"s/foo/bar/g\", \"split\", \"qa!\". The "
     "general escape hatch for anything not covered by a more specific tool.",
     "{\"type\":\"object\",\"properties\":{\"cmd\":{\"type\":\"string\"}},\"required\":[\"cmd\"]}", false},
    {"mep_session_info", "session.info",
     "Get this mep instance's pid, working directory (== the active workspace's root), active project/workspace "
     "names, workspace_root, git branch, and list of open file paths -- useful for telling multiple running "
     "instances apart.",
     kNoInput, true},
    {"mep_state_dump", "state.dump",
     "Full editor state snapshot: every open buffer (id/filename/modified/line count), every tab's complete pane "
     "split-tree (layout, per-pane buffer/cursor/selection/scroll), and which tab/pane is active.",
     kNoInput, true},
    {"mep_poll_events", "",
     "Drain and return every editor event (cursor moved, buffer changed, pane focus changed, mode changed, a "
     "notification fired) queued since the last call to this tool -- this connection's own event backlog, not a "
     "live stream. Call it periodically, or right after taking an action, to see what happened in the editor "
     "(including the human user's own activity, not just this agent's own actions) since you last checked.",
     kNoInput, true},
    {"mep_screenshot", "ui.screenshot",
     "Capture mep's current window as a PNG and return its file path (read the file to see it). Takes no "
     "arguments. Coordinates in every other mep_mouse_*/mep_scroll tool are in this same pixel space.",
     kNoInput, true},
    {"mep_mouse_move", "ui.mouse_move", "Move the mouse pointer to (x, y) in mep's window (no click).",
     "{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"integer\"},\"y\":{\"type\":\"integer\"}},\"required\":[\"x\",\"y\"]}", false},
    {"mep_mouse_click", "ui.mouse_click",
     "Move to (x, y) and click a mouse button there. Use clicks:2 for a double-click. For a plain "
     "click-and-hold-a-modifier (e.g. Shift-click), call mep_key_down first, then this, then mep_key_up.",
     "{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"integer\"},\"y\":{\"type\":\"integer\"},\"button\":{\"type\":\"string\",\"enum\":[\"left\",\"middle\",\"right\"],\"default\":\"left\"},\"clicks\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":3,\"default\":1}},\"required\":[\"x\",\"y\"]}",
     false},
    {"mep_mouse_down", "ui.mouse_down",
     "Press (and hold) a mouse button at (x, y). Pair with mep_mouse_up -- use this instead of mep_mouse_click to "
     "drag by hand with your own mep_mouse_move calls in between.",
     "{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"integer\"},\"y\":{\"type\":\"integer\"},\"button\":{\"type\":\"string\",\"enum\":[\"left\",\"middle\",\"right\"],\"default\":\"left\"}},\"required\":[\"x\",\"y\"]}",
     false},
    {"mep_mouse_up", "ui.mouse_up", "Release a mouse button at (x, y). See mep_mouse_down.",
     "{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"integer\"},\"y\":{\"type\":\"integer\"},\"button\":{\"type\":\"string\",\"enum\":[\"left\",\"middle\",\"right\"],\"default\":\"left\"}},\"required\":[\"x\",\"y\"]}",
     false},
    {"mep_mouse_drag", "ui.mouse_drag",
     "Press a button at (x1, y1), move smoothly to (x2, y2) in `steps` increments, then release -- one call for a "
     "paint stroke, a slider drag, a selection drag, etc.",
     "{\"type\":\"object\",\"properties\":{\"x1\":{\"type\":\"integer\"},\"y1\":{\"type\":\"integer\"},\"x2\":{\"type\":\"integer\"},\"y2\":{\"type\":\"integer\"},\"button\":{\"type\":\"string\",\"enum\":[\"left\",\"middle\",\"right\"],\"default\":\"left\"},\"steps\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":200,\"default\":12}},\"required\":[\"x1\",\"y1\",\"x2\",\"y2\"]}",
     false},
    {"mep_scroll", "ui.scroll",
     "Scroll the mouse wheel at (x, y). Positive delta scrolls up, negative scrolls down; each unit is one wheel click.",
     "{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"integer\"},\"y\":{\"type\":\"integer\"},\"delta\":{\"type\":\"integer\"}},\"required\":[\"x\",\"y\",\"delta\"]}",
     false},
    {"mep_key_press", "ui.key_press",
     "Press and release one key: a single character (\"e\", \"[\", \"?\") or an X11 keysym name for anything "
     "without one (\"Escape\", \"Return\", \"Tab\", \"BackSpace\", \"Left\"/\"Right\"/\"Up\"/\"Down\", "
     "\"F1\"..\"F12\", \"Control_L\", \"Shift_L\", \"Alt_L\"). For an uppercase letter or shifted symbol, either "
     "pass it directly (Shift is applied automatically) or wrap with mep_key_down(\"Shift_L\")/mep_key_up(\"Shift_L\") "
     "for a held modifier across other calls (e.g. a Ctrl-click).",
     "{\"type\":\"object\",\"properties\":{\"key\":{\"type\":\"string\"}},\"required\":[\"key\"]}", false},
    {"mep_key_down", "ui.key_down",
     "Press and hold one key (see mep_key_press for name syntax) without releasing it -- for held modifiers "
     "(\"Shift_L\", \"Control_L\", \"Alt_L\") spanning other mep_mouse_*/mep_key_* calls. Pair with mep_key_up.",
     "{\"type\":\"object\",\"properties\":{\"key\":{\"type\":\"string\"}},\"required\":[\"key\"]}", false},
    {"mep_key_up", "ui.key_up", "Release a key previously held with mep_key_down.",
     "{\"type\":\"object\",\"properties\":{\"key\":{\"type\":\"string\"}},\"required\":[\"key\"]}", false},
    {"mep_type_text", "ui.type_text",
     "Type a string one keystroke at a time (printable ASCII only; auto-shifts uppercase letters and symbols). For "
     "most editing, mep_buffer_insert_text is far more direct -- reach for this only when you specifically need "
     "real keystrokes, e.g. exercising mep's own key handling or a text field with no buffer-level API.",
     "{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\"}},\"required\":[\"text\"]}", false},

    // --- In-pane 3D modeler (MODEL3D.md) -- unlike the raster image editor
    // (UI-automation only, no structured API), this gives you a real
    // scene-authoring surface: build/inspect/transform a scene with these
    // tools alone, no mep_mouse_*/mep_screenshot needed. Either open a
    // model file with mep_file_open (.obj/.gltf/.glb/.iqm/.vox/.m3d/.blend
    // -- lands directly in the 3D modeler) or start from nothing with
    // mep_model_new, then use `buffer_id` from mep_state_dump/
    // mep_session_info/mep_model_new's own return value. See
    // MEP_AGENT_API.md's "in-pane 3D modeler" section for a worked example.
    {"mep_model_new", "model.new",
     "Create a fresh, empty 3D-modeler scene (no source file needed) and switch to it -- the "
     "\"build from scratch\" entry point. Returns the new buffer's id.",
     kNoInput, false},
    {"mep_model_list_objects", "model.listObjects",
     "List every object in a 3D-modeler scene: id, name, visibility, position/rotation/scale, base color, and "
     "triangle count.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}", true},
    {"mep_model_scene_stats", "model.sceneStats", "Get a 3D-modeler scene's object count and total triangle count.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}", true},
    // --- The 2D sketcher (plans/CAD_FEM_PLAN.md Part D) -----------------
    {"mep_sketch_new", "sketch.new",
     "Open a new, empty 2D CAD sketch in the current pane and return its buffer_id. A sketch is "
     "constrained geometry, not drawing: place points/lines/arcs/circles roughly, then apply "
     "constraints and let the solver put them where they belong. Every sketch starts with a fixed "
     "origin point (id 0) so it cannot drift.",
     "{\"type\":\"object\",\"properties\":{}}",
     false},
    {"mep_sketch_list", "sketch.list",
     "List a sketch's points, entities and constraints with their ids -- what you need before "
     "constraining anything, since every constraint refers to geometry by id.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}",
     true},
    {"mep_sketch_add_point", "sketch.addPoint",
     "Add a free point. fixed=true anchors it so the solver may not move it.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"fixed\":{\"type\":\"boolean\"}},\"required\":[\"buffer_id\",\"x\",\"y\"]}",
     false},
    {"mep_sketch_add_line", "sketch.addLine",
     "Add a line between two new points. Returns the line's entity_id; use sketch.list to find the "
     "two point ids it created, which is what you constrain to join it to anything else. "
     "construction=true makes it a reference line, excluded from profiles.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"x0\":{\"type\":\"number\"},\"y0\":{\"type\":\"number\"},\"x1\":{\"type\":\"number\"},\"y1\":{\"type\":\"number\"},\"construction\":{\"type\":\"boolean\"}},\"required\":[\"buffer_id\",\"x0\",\"y0\",\"x1\",\"y1\"]}",
     false},
    {"mep_sketch_add_rectangle", "sketch.addRectangle",
     "Add four lines sharing their corner points, already constrained horizontal/vertical. Prefer "
     "this to four separate lines: the corners are shared points, so dragging one moves both edges "
     "that meet there, and no coincidence constraints are needed.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"x0\":{\"type\":\"number\"},\"y0\":{\"type\":\"number\"},\"x1\":{\"type\":\"number\"},\"y1\":{\"type\":\"number\"},\"construction\":{\"type\":\"boolean\"}},\"required\":[\"buffer_id\",\"x0\",\"y0\",\"x1\",\"y1\"]}",
     false},
    {"mep_sketch_add_circle", "sketch.addCircle",
     "Add a circle. Its radius is a solver parameter, so a radius/diameter constraint or an equal "
     "constraint against another circle will change it.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"cx\":{\"type\":\"number\"},\"cy\":{\"type\":\"number\"},\"radius\":{\"type\":\"number\"},\"construction\":{\"type\":\"boolean\"}},\"required\":[\"buffer_id\",\"cx\",\"cy\",\"radius\"]}",
     false},
    {"mep_sketch_add_arc", "sketch.addArc",
     "Add an arc about a centre, through a start and an end point. The endpoints are placed on a "
     "common circle for you. ccw (default true) picks which of the two arcs between them is meant.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"cx\":{\"type\":\"number\"},\"cy\":{\"type\":\"number\"},\"sx\":{\"type\":\"number\"},\"sy\":{\"type\":\"number\"},\"ex\":{\"type\":\"number\"},\"ey\":{\"type\":\"number\"},\"ccw\":{\"type\":\"boolean\"},\"construction\":{\"type\":\"boolean\"}},\"required\":[\"buffer_id\",\"cx\",\"cy\",\"sx\",\"sy\",\"ex\",\"ey\"]}",
     false},
    {"mep_sketch_add_ellipse", "sketch.addEllipse",
     "Add an ellipse. Its major/minor axes and rotation are solver parameters.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"cx\":{\"type\":\"number\"},\"cy\":{\"type\":\"number\"},\"major\":{\"type\":\"number\"},\"minor\":{\"type\":\"number\"},\"rotation\":{\"type\":\"number\",\"description\":\"radians\"},\"construction\":{\"type\":\"boolean\"}},\"required\":[\"buffer_id\",\"cx\",\"cy\",\"major\",\"minor\"]}",
     false},
    {"mep_sketch_constrain", "sketch.constrain",
     "Apply a constraint and re-solve. Which arguments each kind takes: coincident takes two points; "
     "horizontal/vertical take two points or one line entity; parallel/perpendicular/angle/equal take "
     "two line entities; tangent takes a line and a circle/arc, or two circles/arcs (value<0 means "
     "internal tangency); concentric takes two circles/arcs; collinear takes two lines; symmetric "
     "takes two points and a line; point_on_object takes a point and an entity; distance/"
     "horizontal_distance/vertical_distance take two points and a value; radius/diameter take a "
     "circle or arc and a value. Fails rather than silently doing nothing if the selection does not "
     "fit. Angles are in radians.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"kind\":{\"type\":\"string\",\"enum\":[\"coincident\",\"horizontal\",\"vertical\",\"parallel\",\"perpendicular\",\"tangent\",\"equal\",\"concentric\",\"collinear\",\"symmetric\",\"point_on_object\",\"distance\",\"horizontal_distance\",\"vertical_distance\",\"angle\",\"radius\",\"diameter\"]},\"points\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},\"entities\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},\"value\":{\"type\":\"number\"}},\"required\":[\"buffer_id\",\"kind\"]}",
     false},
    {"mep_sketch_remove_constraint", "sketch.removeConstraint",
     "Remove a constraint and re-solve. The usual fix when sketch.solve reports a conflict.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"constraint_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\",\"constraint_id\"]}",
     false},
    {"mep_sketch_delete_entity", "sketch.deleteEntity",
     "Delete an entity, along with any point only it used and any constraint that named either.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"entity_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\",\"entity_id\"]}",
     false},
    {"mep_sketch_set_point", "sketch.setPoint",
     "Move a point outright, without solving -- for nudging geometry into a better starting position "
     "before constraining it. Use sketch.dragPoint instead to move a point while honouring the "
     "constraints.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"point_id\":{\"type\":\"integer\"},\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"}},\"required\":[\"buffer_id\",\"point_id\",\"x\",\"y\"]}",
     false},
    {"mep_sketch_set_point_fixed", "sketch.setPointFixed",
     "Anchor a point so the solver may not move it, or release it.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"point_id\":{\"type\":\"integer\"},\"fixed\":{\"type\":\"boolean\"}},\"required\":[\"buffer_id\",\"point_id\",\"fixed\"]}",
     false},
    {"mep_sketch_set_construction", "sketch.setConstruction",
     "Mark an entity as construction geometry (excluded from profiles) or stop.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"entity_id\":{\"type\":\"integer\"},\"construction\":{\"type\":\"boolean\"}},\"required\":[\"buffer_id\",\"entity_id\",\"construction\"]}",
     false},
    {"mep_sketch_set_constraint_value", "sketch.setConstraintValue",
     "Change a dimensional constraint's value and re-solve -- how a parametric change is made.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"constraint_id\":{\"type\":\"integer\"},\"value\":{\"type\":\"number\"}},\"required\":[\"buffer_id\",\"constraint_id\",\"value\"]}",
     false},
    {"mep_sketch_drag_point", "sketch.dragPoint",
     "Move a point toward a target while honouring the constraints -- it goes as far as the sketch's "
     "remaining freedom allows rather than refusing an unreachable target outright.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"point_id\":{\"type\":\"integer\"},\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"}},\"required\":[\"buffer_id\",\"point_id\",\"x\",\"y\"]}",
     false},
    {"mep_sketch_select", "sketch.select",
     "Replace the sketcher's selection. What a constraint keystroke in the sketch pane acts on, and the "
     "way to apply a constraint the same way a user would rather than naming the geometry in the call.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"points\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},\"entities\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}}},\"required\":[\"buffer_id\"]}",
     false},
    {"mep_sketch_selection", "sketch.selection",
     "What is currently selected in the sketch pane.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}",
     true},
    {"mep_sketch_solve", "sketch.solve",
     "Re-solve and report the verdict: status is solved / under_constrained / redundant / conflicting "
     "/ not_converged, with degrees_of_freedom and the ids of any redundant or conflicting "
     "constraints. 'redundant' means the extra constraints agree and the sketch still solves; "
     "'conflicting' means they disagree and nothing satisfies them -- different problems with "
     "different fixes.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}",
     false},
    {"mep_sketch_diagnosis", "sketch.diagnosis",
     "The last solve's verdict, without re-solving.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}",
     true},
    {"mep_sketch_profiles", "sketch.profiles",
     "The closed regions the sketch's non-construction geometry bounds, each with its exact area and "
     "how many holes it has. A washer drawn as two circles is one profile with one hole, not two "
     "profiles -- which is the distinction an extrude needs.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}",
     true},
    {"mep_model_primitive_info", "model.primitiveInfo",
     "Look up a primitive kind's pivot point and default dimensions (e.g. cylinder/cone are base-pivoted and extend "
     "+Y, not centered) -- pass kind for just that one, or omit it to get every kind at once. No buffer_id needed, "
     "this is static reference data, not scene state. Use this before stacking parts instead of having to already "
     "know or go re-read MEP_AGENT_API.md's pivot table.",
     "{\"type\":\"object\",\"properties\":{\"kind\":{\"type\":\"string\",\"enum\":[\"cube\",\"sphere\",\"cylinder\",\"cone\",\"plane\",\"torus\",\"wedge\"]}}}",
     true},
    {"mep_model_add_primitive", "model.addPrimitive",
     "Add a procedurally generated primitive object (cube/sphere/cylinder/cone/plane/torus/wedge) to a 3D-modeler "
     "scene, optionally setting its initial transform. Returns the new object's id.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"kind\":{\"type\":\"string\",\"enum\":[\"cube\",\"sphere\",\"cylinder\",\"cone\",\"plane\",\"torus\",\"wedge\"]},\"transform\":{\"type\":\"object\",\"description\":\"optional position/rotation/scale, each an optional {x,y,z}; rotation in degrees\",\"properties\":{\"position\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"rotation\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"scale\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}}}}},\"required\":[\"buffer_id\",\"kind\"]}",
     false},
    {"mep_model_add_lathe", "model.addLathe",
     "Add a lathed/revolved object to a 3D-modeler scene: a 2D profile (ordered [radius, height] "
     "pairs) is swept around the Y axis to build a smooth, closed, welded mesh with real per-vertex "
     "UVs (u = angle around, v = normalized profile height) -- the tool for any turned form a fixed "
     "primitive can't express (chess pieces, bottles, bowls, table legs). cap_top/cap_bottom (default "
     "true) fan-triangulate a flat disc at each end unless that end's own radius is already ~0 (a "
     "natural point needs no cap). Returns the new object's id.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"profile\":{\"type\":\"array\",\"description\":\"ordered [radius, height] pairs, e.g. [[0.5,0.0],[0.3,0.5],[0.0,1.0]] for a simple cone-topped shape\",\"items\":{\"type\":\"array\",\"items\":{\"type\":\"number\"},\"minItems\":2,\"maxItems\":2}},\"segments\":{\"type\":\"integer\",\"description\":\"angular resolution around the axis, default 24\"},\"cap_top\":{\"type\":\"boolean\",\"description\":\"default true\"},\"cap_bottom\":{\"type\":\"boolean\",\"description\":\"default true\"},\"transform\":{\"type\":\"object\",\"description\":\"optional position/rotation/scale, each an optional {x,y,z}; rotation in degrees\",\"properties\":{\"position\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"rotation\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"scale\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}}}}},\"required\":[\"buffer_id\",\"profile\"]}",
     false},
    {"mep_model_add_custom_mesh", "model.addCustomMesh",
     "Add an object built from an arbitrary hand-authored vertex/triangle list -- the escape hatch "
     "for geometry no primitive or mep_model_add_lathe combination can produce (e.g. an asymmetric "
     "shape like a chess knight's head). vertices is a flat list of [x,y,z] points; triangles is a "
     "list of [i,j,k] vertex-index triples (0-indexed into vertices, 3 per triangle, winding matters "
     "for which side is the visible front face -- counter-clockwise when viewed from outside, same "
     "convention every other mep_model_* mesh uses). Normals are computed automatically (smooth, "
     "area-weighted) -- do not pass your own. uvs is optional: a flat list of [u,v] pairs, one per "
     "vertex in the same order as `vertices` -- give it and the object can sample a wrapped texture "
     "via mep_model_set_texture like any other mesh; omit it and the object renders with a solid "
     "color/roughness/metallic from mep_model_set_material instead. Returns the new object's id.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"vertices\":{\"type\":\"array\",\"description\":\"flat list of [x,y,z] points\",\"items\":{\"type\":\"array\",\"items\":{\"type\":\"number\"},\"minItems\":3,\"maxItems\":3}},\"triangles\":{\"type\":\"array\",\"description\":\"list of [i,j,k] 0-indexed vertex-index triples, CCW winding from outside\",\"items\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"},\"minItems\":3,\"maxItems\":3}},\"uvs\":{\"type\":\"array\",\"description\":\"optional, one [u,v] pair per vertex (same order/length as vertices) -- omit for a solid-color object\",\"items\":{\"type\":\"array\",\"items\":{\"type\":\"number\"},\"minItems\":2,\"maxItems\":2}},\"name\":{\"type\":\"string\",\"description\":\"object/mesh name shown in the Outliner, default \\\"CustomMesh\\\"\"},\"transform\":{\"type\":\"object\",\"description\":\"optional position/rotation/scale, each an optional {x,y,z}; rotation in degrees\",\"properties\":{\"position\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"rotation\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"scale\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}}}}},\"required\":[\"buffer_id\",\"vertices\",\"triangles\"]}",
     false},
    {"mep_model_delete_object", "model.deleteObject",
     "Delete an object from a 3D-modeler scene. cascade (default false) also deletes every transitive "
     "descendant (Scene::Descendants) instead of just un-parenting them -- a real 'delete this group "
     "and everything in it.'",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"cascade\":{\"type\":\"boolean\"}},\"required\":[\"buffer_id\",\"object_id\"]}",
     false},
    {"mep_model_duplicate_object", "model.duplicateObject",
     "Duplicate an object (same mesh, transform, and material) in a 3D-modeler scene. Returns the new "
     "object's id. cascade (default false) also duplicates every transitive descendant, re-parented to "
     "mirror the original hierarchy under the new copy -- a real 'duplicate this group and everything "
     "in it,' rather than just the one top-level node (whose children would otherwise still point at "
     "the original).",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"cascade\":{\"type\":\"boolean\"}},\"required\":[\"buffer_id\",\"object_id\"]}",
     false},
    {"mep_model_set_transform", "model.setTransform",
     "Set an object's position/rotation/scale in a 3D-modeler scene -- each of the three is optional, only the "
     "ones given are changed.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"position\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"rotation\":{\"type\":\"object\",\"description\":\"Euler XYZ, degrees\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"scale\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}}},\"required\":[\"buffer_id\",\"object_id\"]}",
     false},
    {"mep_model_set_material", "model.setMaterial",
     "Set an object's base color (0..1 floats; a defaults to 1.0) in a 3D-modeler scene, plus "
     "optional roughness/metallic scalars (each 0..1; omitted means leave the object's current value "
     "alone, not reset to 0) feeding the renderer's simplified metallic-roughness shading -- low "
     "roughness + high metallic gives a tight, color-tinted specular highlight (shiny metal); high "
     "roughness + low metallic gives a soft/matte look (e.g. unfinished wood, stone).",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"color\":{\"type\":\"object\",\"properties\":{\"r\":{\"type\":\"number\"},\"g\":{\"type\":\"number\"},\"b\":{\"type\":\"number\"},\"a\":{\"type\":\"number\"}},\"required\":[\"r\",\"g\",\"b\"]},\"roughness\":{\"type\":\"number\",\"description\":\"0 (mirror-smooth) .. 1 (fully matte); omit to leave unchanged\"},\"metallic\":{\"type\":\"number\",\"description\":\"0 (dielectric) .. 1 (metal); omit to leave unchanged\"}},\"required\":[\"buffer_id\",\"object_id\",\"color\"]}",
     false},
    {"mep_model_add_light", "model.addLight",
     "Add a light to a 3D-modeler scene (MULTILIGHT_ANIMATION_PLAN.md Part A) -- real scene content, "
     "undo-aware like any object, not a view-only setting. type is \"directional\" (a world-space "
     "direction, like sunlight -- no falloff) or \"point\" (a world-space position with distance "
     "falloff over its range). Starts white, intensity 1, with mep_model_set_light needed afterward to "
     "actually position/color/aim it -- defaults alone reproduce the renderer's old single hardcoded "
     "key light. A scene with zero lights renders exactly as before this feature existed; adding one "
     "light replaces that implicit fallback, so add a second if you still want the original angle "
     "alongside a new one rather than instead of it.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"type\":{\"type\":\"string\",\"enum\":[\"directional\",\"point\"],\"description\":\"default \\\"directional\\\"\"}},\"required\":[\"buffer_id\"]}",
     false},
    {"mep_model_set_light", "model.setLight",
     "Update a light in a 3D-modeler scene, applying only the fields given (omitted fields keep their "
     "current value). direction (Directional lights) is world-space and points FROM a lit surface "
     "TOWARD the light, matching mep_model_camera_set's own convention, not the direction light "
     "travels. position (Point lights) is world-space. color is 0..1 floats like "
     "mep_model_set_material's own (a defaults to 1.0). intensity multiplies color (>1.0 is a "
     "legitimate bright light, not clamped). range only affects Point lights: a simple linear falloff "
     "to zero at that distance, not physically-based inverse-square.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"light_id\":{\"type\":\"integer\"},\"type\":{\"type\":\"string\",\"enum\":[\"directional\",\"point\"]},\"position\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"direction\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"color\":{\"type\":\"object\",\"properties\":{\"r\":{\"type\":\"number\"},\"g\":{\"type\":\"number\"},\"b\":{\"type\":\"number\"},\"a\":{\"type\":\"number\"}}},\"intensity\":{\"type\":\"number\"},\"range\":{\"type\":\"number\",\"description\":\"Point lights only\"},\"visible\":{\"type\":\"boolean\"}},\"required\":[\"buffer_id\",\"light_id\"]}",
     false},
    {"mep_model_delete_light", "model.deleteLight", "Remove a light from a 3D-modeler scene.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"light_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\",\"light_id\"]}",
     false},
    {"mep_model_list_lights", "model.listLights", "List every light in a 3D-modeler scene with its full current state.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}", true},
    {"mep_model_set_texture", "model.setTexture",
     "Set (or, with an empty path, clear) one texture map slot on an object in a 3D-modeler scene, "
     "loaded from an image file (PNG/JPG/BMP/...). kind (default \"albedo\") selects which slot: "
     "\"albedo\" is the base color (sampled and tinted by the object's own mep_model_set_material "
     "color, same as glTF's baseColorTexture + baseColorFactor), \"normal\" is a tangent-space normal "
     "map, \"roughness\"/\"metallic\" are single-channel maps multiplied by the corresponding "
     "mep_model_set_material scalar.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"path\":{\"type\":\"string\",\"description\":\"image file path, or empty string to clear\"},\"kind\":{\"type\":\"string\",\"enum\":[\"albedo\",\"normal\",\"roughness\",\"metallic\"],\"description\":\"defaults to \\\"albedo\\\"\"}},\"required\":[\"buffer_id\",\"object_id\",\"path\"]}",
     false},
    {"mep_model_rename_object", "model.renameObject", "Rename an object in a 3D-modeler scene.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"name\":{\"type\":\"string\"}},\"required\":[\"buffer_id\",\"object_id\",\"name\"]}",
     false},
    {"mep_model_set_visible", "model.setVisible", "Show or hide an object in a 3D-modeler scene (kept, not deleted).",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"visible\":{\"type\":\"boolean\"}},\"required\":[\"buffer_id\",\"object_id\",\"visible\"]}",
     false},
    {"mep_model_select", "model.select",
     "Replace the current selection in a 3D-modeler scene (silently drops any object_id that doesn't exist). Not "
     "an undoable edit.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_ids\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}}},\"required\":[\"buffer_id\",\"object_ids\"]}",
     false},
    {"mep_model_get_selection", "model.getSelection", "Get the currently selected object ids in a 3D-modeler scene.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}", true},
    {"mep_model_camera_set", "model.cameraSet",
     "Update a 3D-modeler pane's orbit camera (target/yaw/pitch/distance/fov) -- each field is optional, only the "
     "ones given are changed. Not an undoable edit.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"target\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"yaw\":{\"type\":\"number\",\"description\":\"degrees\"},\"pitch\":{\"type\":\"number\",\"description\":\"degrees, clamped to [-89,89]\"},\"distance\":{\"type\":\"number\"},\"fov\":{\"type\":\"number\",\"description\":\"degrees\"}},\"required\":[\"buffer_id\"]}",
     false},
    {"mep_model_camera_get", "model.cameraGet", "Get a 3D-modeler pane's current orbit camera state.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}", true},
    {"mep_model_anim_add_camera_keyframe", "model.animAddCameraKeyframe",
     "Add (or replace, if one already exists at the same time) a camera keyframe -- the low-level building "
     "block behind mep_model_anim_orbit_camera's convenience wrapper, for a custom (non-orbit) camera move. "
     "Keyframes are linearly interpolated by time; not an undoable edit.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"time\":{\"type\":\"number\",\"description\":\"seconds\"},\"target\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"yaw\":{\"type\":\"number\",\"description\":\"degrees\"},\"pitch\":{\"type\":\"number\",\"description\":\"degrees\"},\"distance\":{\"type\":\"number\"},\"fov\":{\"type\":\"number\",\"description\":\"degrees, default 45\"}},\"required\":[\"buffer_id\",\"time\",\"target\",\"yaw\",\"pitch\",\"distance\"]}",
     false},
    {"mep_model_anim_clear_camera", "model.animClearCamera",
     "Remove every camera keyframe from a 3D-modeler scene, turning its camera back into a plain unanimated "
     "orbit camera.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}", false},
    {"mep_model_anim_orbit_camera", "model.animOrbitCamera",
     "Replace any existing camera keyframes with an evenly-spaced full orbit around target: yaw sweeps from "
     "start_yaw through start_yaw + revolutions*360 over duration seconds, at constant pitch/distance/fov -- "
     "the one-call way to get \"pan the camera around the scene once,\" without hand-authoring keyframes. "
     "Preview it with mep_model_anim_set_camera_time before spending time on mep_model_render_animation_to_video.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"target\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"distance\":{\"type\":\"number\",\"description\":\"default 6\"},\"pitch\":{\"type\":\"number\",\"description\":\"degrees, default 30\"},\"fov\":{\"type\":\"number\",\"description\":\"degrees, default 45\"},\"duration\":{\"type\":\"number\",\"description\":\"seconds, default 4\"},\"start_yaw\":{\"type\":\"number\",\"description\":\"degrees, default 0\"},\"revolutions\":{\"type\":\"number\",\"description\":\"default 1, i.e. once around\"}},\"required\":[\"buffer_id\",\"target\"]}",
     false},
    {"mep_model_anim_set_camera_time", "model.animSetCameraTime",
     "Sample a scene's camera keyframes at the given time (linear interpolation, clamped to the first/last "
     "keyframe outside that range) and apply the result to the pane's live camera -- for previewing/scrubbing "
     "an animation (e.g. with mep_model_render_to_image after each call) before exporting it. No-op if the "
     "scene has no camera keyframes.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"time\":{\"type\":\"number\",\"description\":\"seconds\"}},\"required\":[\"buffer_id\",\"time\"]}",
     false},
    {"mep_model_anim_add_object_keyframe", "model.animAddObjectKeyframe",
     "Add (or replace, if one already exists at the same time) a keyframe on one object's animation track -- "
     "the low-level building block behind mep_model_anim_move_object's convenience wrapper, for a custom "
     "(non-linear-move) animation involving rotation/scale too. Keyframes are linearly interpolated by time; "
     "not an undoable edit. No-op if object_id doesn't exist in the scene.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"time\":{\"type\":\"number\",\"description\":\"seconds\"},\"position\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"rotation\":{\"type\":\"object\",\"description\":\"Euler XYZ, degrees\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"scale\":{\"type\":\"object\",\"description\":\"default {x:1,y:1,z:1}\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}}},\"required\":[\"buffer_id\",\"object_id\",\"time\",\"position\",\"rotation\"]}",
     false},
    {"mep_model_anim_clear_object_keyframes", "model.animClearObjectKeyframes",
     "Remove every keyframe from one object's animation track, turning it back into an unanimated object.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\",\"object_id\"]}",
     false},
    {"mep_model_anim_set_object_time", "model.animSetObjectTime",
     "Sample one object's animation track at the given time and apply the result to that object's live "
     "position/rotation/scale -- for previewing/scrubbing before exporting (e.g. with "
     "mep_model_render_to_image after each call). No-op if object_id has no keyframe track. Note: unlike "
     "camera scrubbing, this changes the object's real (normally-saved) transform -- a mep_file_save while "
     "scrubbed captures the scrubbed pose, not the object's original one.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"time\":{\"type\":\"number\",\"description\":\"seconds\"}},\"required\":[\"buffer_id\",\"object_id\",\"time\"]}",
     false},
    {"mep_model_anim_move_object", "model.animMoveObject",
     "Replace an object's keyframes with a simple two-keyframe linear move from `from` to `to` over duration "
     "seconds (position only -- rotation/scale hold the object's current values throughout) -- the one-call "
     "way to animate a piece moving across a scene, mirroring mep_model_anim_orbit_camera's role for objects. "
     "For anything beyond a straight linear move (rotation, multiple waypoints, easing), use "
     "mep_model_anim_add_object_keyframe directly instead.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"from\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"to\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"duration\":{\"type\":\"number\",\"description\":\"seconds, default 2\"}},\"required\":[\"buffer_id\",\"object_id\",\"from\",\"to\"]}",
     false},
    {"mep_model_render_animation_to_video", "model.renderAnimationToVideo",
     "Render a 3D-modeler scene's animation to a real, standard Motion-JPEG .mov file -- camera-keyframe "
     "animation (mep_model_anim_orbit_camera/mep_model_anim_add_camera_keyframe), object animation "
     "(mep_model_anim_move_object/mep_model_anim_add_object_keyframe), or both together; only fails if the "
     "scene has neither (a static single render has no reason to go through this instead of "
     "mep_model_render_to_image). Duration is the longest of the camera track and every object track -- a "
     "shorter track just holds its last value for the rest. Samples at fps intervals, offscreen (like "
     "mep_model_render_to_image, independent of the live viewport). Needs the real GUI window (same "
     "requirement as mep_model_render_to_image). Play the result back inside mep itself with mep_file_open "
     "(opens a .mov path into a video-playback pane), or with any standard external player. Each frame is "
     "rendered at width*supersample x height*supersample and box-downsampled to width x height for "
     "anti-aliasing (CHESS_REALISM_PLAN.md Phase 2) -- costs render time roughly with the square of "
     "supersample, so drop it to 1 for a fast draft pass.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"path\":{\"type\":\"string\",\"description\":\"destination .mov path\"},\"fps\":{\"type\":\"integer\",\"description\":\"default 30, clamped to [1,120]\"},\"width\":{\"type\":\"integer\",\"description\":\"default 1024, clamped to [16,4096]\"},\"height\":{\"type\":\"integer\",\"description\":\"default 768, clamped to [16,4096]\"},\"quality\":{\"type\":\"integer\",\"description\":\"JPEG quality 1-100, default 85\"},\"show_grid\":{\"type\":\"boolean\",\"description\":\"default: the pane's own current grid setting\"},\"wireframe\":{\"type\":\"boolean\",\"description\":\"default: the pane's own current wireframe setting\"},\"show_textures\":{\"type\":\"boolean\",\"description\":\"default: the pane's own current setting\"},\"unlit\":{\"type\":\"boolean\",\"description\":\"default: the pane's own current setting\"},\"supersample\":{\"type\":\"integer\",\"description\":\"anti-aliasing render-scale factor, default 2, clamped to [1,4]\"}},\"required\":[\"buffer_id\",\"path\"]}",
     true},
    {"mep_model_undo", "model.undo", "Undo the last edit in a 3D-modeler scene.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}", false},
    {"mep_model_redo", "model.redo", "Redo the last undone edit in a 3D-modeler scene.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}", false},
    {"mep_model_render_to_image", "model.renderToImage",
     "Render a 3D-modeler scene's viewport to a PNG file -- a clean render (no selection outline, no "
     "menubar/sidebars) at whatever resolution you ask for, unlike mep_screenshot which always captures the "
     "whole mep window. Needs the real GUI window (same requirement as mep_screenshot/mep_mouse_*). Rendered "
     "at width*supersample x height*supersample and box-downsampled to width x height for anti-aliasing "
     "(CHESS_REALISM_PLAN.md Phase 2).",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"path\":{\"type\":\"string\",\"description\":\"destination PNG path\"},\"width\":{\"type\":\"integer\",\"description\":\"default 1024, clamped to [16,4096]\"},\"height\":{\"type\":\"integer\",\"description\":\"default 768, clamped to [16,4096]\"},\"transparent\":{\"type\":\"boolean\",\"description\":\"clear to a transparent background instead of the theme background; default false\"},\"show_grid\":{\"type\":\"boolean\",\"description\":\"default: the pane's own current grid setting\"},\"wireframe\":{\"type\":\"boolean\",\"description\":\"default: the pane's own current wireframe setting\"},\"show_textures\":{\"type\":\"boolean\",\"description\":\"default: the pane's own current setting; false falls back to plain per-object colors instead of sampling texture maps\"},\"unlit\":{\"type\":\"boolean\",\"description\":\"default: the pane's own current setting; true skips lighting entirely and outputs raw textured/tinted color\"},\"supersample\":{\"type\":\"integer\",\"description\":\"anti-aliasing render-scale factor, default 2, clamped to [1,4]\"}},\"required\":[\"buffer_id\",\"path\"]}",
     true},
    {"mep_model_set_view", "model.setView",
     "Set a 3D-modeler pane's grid/wireframe/snap/textures/lighting view toggles -- each field optional, only the "
     "ones given are changed. Not an undoable edit. The same thing the tool sidebar's Grid/Wireframe buttons and "
     "the View menu's Toggle Textures/Toggle Lighting items do, exposed for scripting. snap makes subsequent "
     "Move/Rotate/Scale gizmo and free drags round to a fixed grid step (0.25 units), angle step (15 degrees), or "
     "scale step (0.25); it does not affect mep_model_set_transform, which always sets the exact value given. "
     "show_textures=false forces every object to its plain color, ignoring any texture maps it has assigned -- "
     "does not affect roughness/metallic scalars, which still shade normally. unlit=true skips the renderer's "
     "lighting math entirely (Lambertian diffuse + Blinn-Phong specular) and outputs the raw textured/tinted "
     "color, the flat look the renderer had before basic PBR lighting was added.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"show_grid\":{\"type\":\"boolean\"},\"wireframe\":{\"type\":\"boolean\"},\"snap\":{\"type\":\"boolean\"},\"show_textures\":{\"type\":\"boolean\"},\"unlit\":{\"type\":\"boolean\"}},\"required\":[\"buffer_id\"]}",
     false},
    {"mep_model_frame_all", "model.frameAll",
     "Reframe a 3D-modeler pane's orbit camera (target + distance) to fit the whole scene's true world bounds "
     "-- yaw/pitch are left as they are. Not an undoable edit.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}", false},
    {"mep_model_set_transforms", "model.setTransforms",
     "Set position/rotation/scale on many objects in one call (each entry's fields are independently "
     "optional, only given ones are changed) -- for repositioning several objects without one round-trip "
     "per object. Returns how many updates were actually applied.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"updates\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{\"object_id\":{\"type\":\"integer\"},\"position\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"rotation\":{\"type\":\"object\",\"description\":\"Euler XYZ, degrees\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}},\"scale\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}}}},\"required\":[\"object_id\"]}}},\"required\":[\"buffer_id\",\"updates\"]}",
     false},
    {"mep_model_set_materials", "model.setMaterials",
     "Set base color on many objects in one call. Returns how many updates were actually applied.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"updates\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{\"object_id\":{\"type\":\"integer\"},\"color\":{\"type\":\"object\",\"properties\":{\"r\":{\"type\":\"number\"},\"g\":{\"type\":\"number\"},\"b\":{\"type\":\"number\"},\"a\":{\"type\":\"number\"}},\"required\":[\"r\",\"g\",\"b\"]}},\"required\":[\"object_id\",\"color\"]}}},\"required\":[\"buffer_id\",\"updates\"]}",
     false},
    {"mep_model_delete_objects", "model.deleteObjects",
     "Delete many objects from a 3D-modeler scene in one call. Returns how many were actually deleted. "
     "Optional cascade (default false, applied to every object_id) also deletes each one's whole "
     "descendant subtree, same as mep_model_delete_object's own cascade flag.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_ids\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},\"cascade\":{\"type\":\"boolean\"}},\"required\":[\"buffer_id\",\"object_ids\"]}",
     false},
    {"mep_model_duplicate_mirrored", "model.duplicateMirrored",
     "Duplicate an object with its position mirrored across the given world axis through the origin, "
     "reflecting the copy's own rotation to match (exact for a simple single-axis rotation -- a compound "
     "rotation may need a manual touch-up afterward). Returns the new object's id.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"axis\":{\"type\":\"string\",\"enum\":[\"x\",\"y\",\"z\"]}},\"required\":[\"buffer_id\",\"object_id\",\"axis\"]}",
     false},
    {"mep_model_radial_array", "model.radialArray",
     "Duplicate an object count-1 times, evenly spaced in a ring around the given axis through the origin -- "
     "e.g. a fin offset on X, arrayed 4x around Y, lands one at each 90-degree step, each still facing "
     "outward the way the original did. The original object is left as-is and not counted. Returns the new "
     "objects' ids, in order.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"count\":{\"type\":\"integer\",\"description\":\"total copies including the original -- this many minus one new objects are created\"},\"axis\":{\"type\":\"string\",\"enum\":[\"x\",\"y\",\"z\"]}},\"required\":[\"buffer_id\",\"object_id\",\"count\",\"axis\"]}",
     false},
    {"mep_model_group_objects", "model.groupObjects",
     "Create a new empty group node (no mesh, invisible in the viewport, positioned at the centroid of "
     "the grouped objects) and parent every object in object_ids under it. Object3D.parent is purely an "
     "organizational/group-move link -- it is never composed into a child's own transform, so grouping "
     "does not move or change how anything renders. Returns the new group's object id.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_ids\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}}},\"required\":[\"buffer_id\",\"object_ids\"]}",
     false},
    {"mep_model_set_parent", "model.setParent",
     "Set (or clear) one object's parent, for Outliner grouping/nesting and Move-tool group-drag "
     "cascading. Fails (ok: false) on a nonexistent object/parent, parent_id == object_id, or a "
     "parent_id that's already a descendant of object_id (would create a cycle).",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"parent_id\":{\"type\":\"integer\",\"description\":\"-1 (or omit) to clear/un-parent\"}},\"required\":[\"buffer_id\",\"object_id\"]}",
     false},
    {"mep_model_list_vertices", "model.listVertices",
     "List every vertex of an object's mesh: index, local-space (pre-object-transform) x/y/z, and (when "
     "the mesh has normals) nx/ny/nz. The first real vertex-level mesh-editing primitive -- combine "
     "with mep_model_set_vertex_position to nudge individual vertices instead of only whole-object "
     "transforms.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\",\"object_id\"]}",
     true},
    {"mep_model_list_triangles", "model.listTriangles",
     "List every triangle of an object's mesh: index and the vertex-unit indices (a/b/c) of its 3 "
     "corners. Read-only mesh-connectivity introspection -- without this, there's no way to discover "
     "which vertices actually form a triangle together (the thing mep_model_subdivide_faces/"
     "extrude_faces/inset_faces/dissolve_vertex all key off of) besides positions alone. Combine with "
     "mep_model_list_vertices to find, e.g., which vertex triples share the same position (candidates "
     "for mep_model_merge_vertices) or which edges only appear in one triangle (a mesh boundary).",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\",\"object_id\"]}",
     true},
    {"mep_model_set_vertex_position", "model.setVertexPosition",
     "Set one vertex's local-space (pre-object-transform) position on an object's mesh. If the "
     "object currently shares its mesh with another object (a radial array, a mirrored duplicate, a "
     "multi-object import), it's transparently given its own private copy first, so this never "
     "deforms other objects. vertex_index is in vertex units (from mep_model_list_vertices or "
     "mep_model_list_objects' own vertex_count), not a raw float offset.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"vertex_index\":{\"type\":\"integer\"},\"position\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}},\"required\":[\"x\",\"y\",\"z\"]}},\"required\":[\"buffer_id\",\"object_id\",\"vertex_index\",\"position\"]}",
     false},
    {"mep_model_delete_vertices", "model.deleteVertices",
     "Delete the given vertices (vertex-units indices) and every triangle referencing any of them "
     "from an object's mesh -- leaves a hole rather than retriangulating/filling it, and does not "
     "attempt to reconnect the surrounding geometry. Safely clones a shared mesh first, same as "
     "mep_model_set_vertex_position. Out-of-range/duplicate indices are harmless no-ops.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"vertex_indices\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}}},\"required\":[\"buffer_id\",\"object_id\",\"vertex_indices\"]}",
     false},
    {"mep_model_merge_vertices", "model.mergeVertices",
     "Weld the given vertices (vertex-units indices) of an object's mesh into a single vertex at their "
     "averaged position/normal/texcoord -- any triangle that becomes degenerate as a result (two or "
     "more of its corners now the same vertex) is dropped rather than kept as zero-area. Safely clones "
     "a shared mesh first, same as mep_model_set_vertex_position. Out-of-range/duplicate indices are "
     "harmless no-ops; fewer than 2 distinct valid indices is a no-op (nothing to merge).",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"vertex_indices\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}}},\"required\":[\"buffer_id\",\"object_id\",\"vertex_indices\"]}",
     false},
    {"mep_model_recalculate_normals", "model.recalculateNormals",
     "Recompute an object's mesh's per-vertex normals from its current triangle geometry (smooth -- "
     "each vertex's normal is the normalized, area-weighted average of every adjacent triangle's own "
     "normal). Has zero visible effect on this app's own rendering (its default shaders never read "
     "vertex normals) -- use it to fix up normals left stale by mep_model_set_vertex_position/"
     "delete_vertices/merge_vertices before exporting for a tool that does read them, e.g. Blender or a "
     "glTF viewer with real lighting. Safely clones a shared mesh first, same as "
     "mep_model_set_vertex_position.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\",\"object_id\"]}",
     false},
    {"mep_model_subdivide_faces", "model.subdivideFaces",
     "Centroid-subdivide every triangle of an object's mesh whose all 3 corners are in vertex_indices -- "
     "this app's stand-in for real face-selection tooling (same convention as merge/extrude): a 'face' "
     "here just means whichever triangles are fully covered by the given vertex set. Each such triangle "
     "gets one new vertex at its centroid and is replaced by 3 new triangles fanning out to it; a "
     "triangle with fewer than all 3 corners selected is left untouched. Safely clones a shared mesh "
     "first, same as mep_model_set_vertex_position. Returns the newly-created centroid vertex indices "
     "(empty if no triangle was fully covered).",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"vertex_indices\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}}},\"required\":[\"buffer_id\",\"object_id\",\"vertex_indices\"]}",
     false},
    {"mep_model_extrude_faces", "model.extrudeFaces",
     "Extrude the face formed by every triangle of an object's mesh whose all 3 corners are in "
     "vertex_indices (same 'face' convention as mep_model_subdivide_faces), by distance along that "
     "face's own geometrically-derived normal -- not read from stored per-vertex normals, which may be "
     "stale or absent. Every vertex used by a selected triangle is duplicated and offset; the selected "
     "triangles are re-pointed at the duplicates (lifting the cap into place) while a wall quad connects "
     "the untouched original ring to the new one along each *boundary* edge of the selected group (an "
     "edge shared between two selected triangles, e.g. a face's own diagonal, is correctly left un-"
     "walled). A vertex also used by a triangle outside the selection (e.g. a cube's adjacent side face "
     "sharing a top corner) naturally stays attached there too. Extrusion follows actual mesh "
     "*connectivity*, not spatial adjacency -- a raylib-generated primitive's unwelded per-face vertices "
     "(see mep_model_merge_vertices) mean selecting an entire such mesh extrudes each of its faces "
     "independently; weld first if that's not wanted. Safely clones a shared mesh first, same as "
     "mep_model_set_vertex_position. Returns the new cap vertex indices (empty if no triangle was fully "
     "covered, or the selection was degenerate/zero-area) so the caller can immediately continue editing "
     "the just-extruded face.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"vertex_indices\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},\"distance\":{\"type\":\"number\"}},\"required\":[\"buffer_id\",\"object_id\",\"vertex_indices\",\"distance\"]}",
     false},
    {"mep_model_dissolve_vertex", "model.dissolveVertex",
     "Remove one vertex from an object's mesh and patch the surrounding faces back together, unlike "
     "mep_model_delete_vertices' own deliberately-left hole. Only works cleanly on a proper interior "
     "vertex whose incident triangles form a single closed fan around it; when they don't (a mesh-"
     "boundary vertex, a non-manifold fan, or an isolated vertex with no incident triangles) this "
     "silently falls back to the same hole-leaving removal mep_model_delete_vertices does, rather than "
     "risk a malformed retriangulation -- there's no way to tell from the response which path was taken "
     "besides comparing triangle counts before/after. The retriangulation is a simple fan (not a "
     "'nicest possible' one), so a very non-convex surrounding ring can produce a visibly thin sliver "
     "triangle or two. Safely clones a shared mesh first, same as mep_model_set_vertex_position.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"vertex_index\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\",\"object_id\",\"vertex_index\"]}",
     false},
    {"mep_model_inset_faces", "model.insetFaces",
     "Inset the face formed by every triangle of an object's mesh whose all 3 corners are in "
     "vertex_indices (same 'face' convention as mep_model_subdivide_faces/mep_model_extrude_faces): "
     "every vertex the face uses is duplicated and moved toward the face group's own centroid (the "
     "average position of every vertex it uses) by amount, a 0..1 fraction (clamped) -- 0 is a "
     "degenerate zero-width inset, 1 fully collapses the new cap onto the centroid. The selected "
     "triangles are re-pointed at the duplicates (shrinking the cap in place, no lift along any normal, "
     "unlike mep_model_extrude_faces), and a wall quad connects the untouched original ring to the new "
     "shrunk one along each boundary edge of the group (an edge shared between two selected triangles, "
     "e.g. a face's own diagonal, is correctly left un-walled). Safely clones a shared mesh first, same "
     "as mep_model_set_vertex_position. Returns the new cap vertex indices (empty if no triangle was "
     "fully covered) -- chain straight into mep_model_extrude_faces on the returned indices for a "
     "raised-platform-with-border look.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"vertex_indices\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},\"amount\":{\"type\":\"number\"}},\"required\":[\"buffer_id\",\"object_id\",\"vertex_indices\",\"amount\"]}",
     false},
    {"mep_model_add_vertex", "model.addVertex",
     "Append one new, isolated vertex to an object's mesh at the given local-space (pre-object-"
     "transform) position -- no triangle references it, so it won't render until connected via "
     "mep_model_make_face or similar. The deliberate counterpart to subdivide/extrude/inset (which all "
     "work on existing triangles): this is how to build genuinely new geometry from scratch. Safely "
     "clones a shared mesh first, same as mep_model_set_vertex_position. Returns the new vertex's index "
     "(vertex units), or -1 if the object doesn't exist or has no mesh.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"position\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},\"z\":{\"type\":\"number\"}},\"required\":[\"x\",\"y\",\"z\"]}},\"required\":[\"buffer_id\",\"object_id\",\"position\"]}",
     false},
    {"mep_model_make_face", "model.makeFace",
     "Create new triangle(s) of an object's mesh connecting existing vertices -- fan-triangulated from "
     "the first of vertex_indices (3 vertices become 1 new triangle, 4 become 2, a pentagon 3), "
     "Blender's own 'Make Edge/Face' (F key) in spirit. Unlike mep_model_subdivide_faces/extrude_faces/"
     "inset_faces, the given vertices don't need to already form a triangle -- this is how to connect "
     "vertices (including ones just added via mep_model_add_vertex) that aren't adjacent yet. No new "
     "vertices are created, and no check is made for whether the resulting triangle(s) duplicate or "
     "overlap ones that already exist; winding (and so which side ends up 'front') follows the given "
     "vertex order. Safely clones a shared mesh first, same as mep_model_set_vertex_position. Returns "
     "false if fewer than 3 distinct valid vertices remain after filtering duplicates/out-of-range "
     "entries.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"vertex_indices\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}}},\"required\":[\"buffer_id\",\"object_id\",\"vertex_indices\"]}",
     false},
    {"mep_model_merge_by_distance", "model.mergeByDistance",
     "Automatically weld every group of an object's mesh's vertices whose positions are all mutually "
     "within threshold of each other -- Blender's own 'Merge by Distance'/'Remove Doubles', and the "
     "'just fix all of them' counterpart to mep_model_merge_vertices (which needs the caller to already "
     "know which indices are duplicates). Especially useful right after importing/generating a "
     "primitive, since raylib's own generated meshes emit unwelded duplicate vertices at every shared "
     "corner. threshold=0 welds only exact (bit-identical) position duplicates; grouping is transitive "
     "through a chain of close-enough pairs. Each group is welded to its averaged position/normal/"
     "texcoord, and a triangle that becomes degenerate as a result is dropped, same as "
     "mep_model_merge_vertices. Safely clones a shared mesh first, same as "
     "mep_model_set_vertex_position. Returns how many vertices were removed (0 if nothing was within "
     "threshold of anything else).",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"},\"threshold\":{\"type\":\"number\"}},\"required\":[\"buffer_id\",\"object_id\",\"threshold\"]}",
     false},
    {"mep_model_flip_normals", "model.flipNormals",
     "Reverse every triangle's winding and negate every vertex normal of an object's mesh, flipping "
     "which side renders as 'front' -- the fix for geometry that came out inside-out, e.g. a "
     "mep_model_make_face call given vertices in the wrong order, or some imported files. Operates on "
     "the whole mesh, not a selection. Safely clones a shared mesh first, same as "
     "mep_model_set_vertex_position.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"object_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\",\"object_id\"]}",
     false},

    // --- Image editor: headless procedural texture generation
    // (CHESS_SET_BENCHMARK_PLAN.md Phase 4). Unlike the by-hand paint
    // tools (Pencil/Line/Rectangle/... -- still only reachable via
    // mep_mouse_*/mep_key_press UI automation, see "The in-pane image
    // editor" in this file's own doc comment / MEP_AGENT_API.md), these
    // create/fill a buffer directly, no window or synthetic input
    // needed -- the same "headless, buffer_id-addressed" shape as the
    // model.* tools above. color_a/color_b are {r,g,b,a} 0..255 ints (a
    // optional, defaults 255) -- ImageEditorLayer's own RGBA8
    // convention, unlike the 3D modeler's 0..1-float mep_model_set_material.
    {"mep_image_new", "image.new",
     "Create a brand-new image-editor buffer headlessly (no source file needed), seeded with one "
     "opaque layer filled with `color` (default opaque white). Returns the new buffer_id -- pass it "
     "to every other mep_image_* tool, and to mep_model_set_texture's path after mep_image_export_png.",
     "{\"type\":\"object\",\"properties\":{\"width\":{\"type\":\"integer\"},\"height\":{\"type\":\"integer\"},\"color\":{\"type\":\"object\",\"properties\":{\"r\":{\"type\":\"integer\"},\"g\":{\"type\":\"integer\"},\"b\":{\"type\":\"integer\"},\"a\":{\"type\":\"integer\"}}}},\"required\":[\"width\",\"height\"]}",
     false},
    {"mep_image_info", "image.info", "Get an image-editor buffer's width/height, active layer index, and each layer's name/visible/opacity.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\"]}", true},
    {"mep_image_new_layer", "image.newLayer",
     "Add a new blank (fully transparent) layer above the active layer and make it the active one. "
     "Returns the new layer's index.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"name\":{\"type\":\"string\",\"description\":\"optional; defaults to \\\"Layer N\\\"\"}},\"required\":[\"buffer_id\"]}",
     false},
    {"mep_image_set_active_layer", "image.setActiveLayer",
     "Select which layer subsequent mep_image_fill_*/mep_image_blur calls apply to (by index, from "
     "mep_image_info's layers array or mep_image_new_layer's own return value).",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"layer_index\":{\"type\":\"integer\"}},\"required\":[\"buffer_id\",\"layer_index\"]}",
     false},
    {"mep_image_export_png", "image.exportPng",
     "Flatten an image-editor buffer's visible layers and write the result as a PNG file -- the "
     "usual next step before mep_model_set_texture.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"path\":{\"type\":\"string\"}},\"required\":[\"buffer_id\",\"path\"]}",
     false},
    {"mep_image_fill_gradient", "image.fillGradient",
     "Fill a layer with a linear or radial gradient between two colors. Linear's angle (degrees, "
     "default 0) is the gradient direction, 0 = left-to-right; radial is centered on the buffer, "
     "radius = half the smaller dimension.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"mode\":{\"type\":\"string\",\"enum\":[\"linear\",\"radial\"],\"description\":\"defaults to \\\"linear\\\"\"},\"color_a\":{\"type\":\"object\",\"properties\":{\"r\":{\"type\":\"integer\"},\"g\":{\"type\":\"integer\"},\"b\":{\"type\":\"integer\"},\"a\":{\"type\":\"integer\"}}},\"color_b\":{\"type\":\"object\",\"properties\":{\"r\":{\"type\":\"integer\"},\"g\":{\"type\":\"integer\"},\"b\":{\"type\":\"integer\"},\"a\":{\"type\":\"integer\"}}},\"angle\":{\"type\":\"number\",\"description\":\"linear mode only, degrees, default 0\"},\"layer_index\":{\"type\":\"integer\",\"description\":\"defaults to the active layer\"}},\"required\":[\"buffer_id\",\"color_a\",\"color_b\"]}",
     false},
    {"mep_image_fill_noise", "image.fillNoise",
     "Fill a layer with fractal value noise (fBm) mapped between two colors -- a general mottled/"
     "grainy texture base. scale controls frequency (higher = finer grain), octaves controls detail "
     "layering (more = rougher/more detailed), seed selects a specific deterministic pattern.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"color_a\":{\"type\":\"object\",\"properties\":{\"r\":{\"type\":\"integer\"},\"g\":{\"type\":\"integer\"},\"b\":{\"type\":\"integer\"},\"a\":{\"type\":\"integer\"}}},\"color_b\":{\"type\":\"object\",\"properties\":{\"r\":{\"type\":\"integer\"},\"g\":{\"type\":\"integer\"},\"b\":{\"type\":\"integer\"},\"a\":{\"type\":\"integer\"}}},\"scale\":{\"type\":\"number\",\"description\":\"default 0.05\"},\"octaves\":{\"type\":\"integer\",\"description\":\"default 4\"},\"seed\":{\"type\":\"integer\",\"description\":\"default 0\"},\"layer_index\":{\"type\":\"integer\",\"description\":\"defaults to the active layer\"}},\"required\":[\"buffer_id\",\"color_a\",\"color_b\"]}",
     false},
    {"mep_image_fill_wood", "image.fillWood",
     "Fill a layer with a procedural wood cross-section texture: concentric rings around the "
     "buffer's center, warped by noise, banded between two colors -- what a tree's end grain looks "
     "like face-on (a round tabletop, a piece's flat cap). Do NOT use this for a mep_model_add_lathe "
     "object's sides -- wrapping concentric rings around a cylinder by angle produces a spiral/"
     "barber-pole look, not wood grain; use mep_image_fill_wood_turned for that instead. ring_scale "
     "controls ring spacing (higher = tighter rings), warp controls grain waviness (0 = perfect "
     "circles), seed selects a specific deterministic pattern.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"color_a\":{\"type\":\"object\",\"properties\":{\"r\":{\"type\":\"integer\"},\"g\":{\"type\":\"integer\"},\"b\":{\"type\":\"integer\"},\"a\":{\"type\":\"integer\"}}},\"color_b\":{\"type\":\"object\",\"properties\":{\"r\":{\"type\":\"integer\"},\"g\":{\"type\":\"integer\"},\"b\":{\"type\":\"integer\"},\"a\":{\"type\":\"integer\"}}},\"ring_scale\":{\"type\":\"number\",\"description\":\"default 0.3\"},\"warp\":{\"type\":\"number\",\"description\":\"default 6.0\"},\"seed\":{\"type\":\"integer\",\"description\":\"default 0\"},\"layer_index\":{\"type\":\"integer\",\"description\":\"defaults to the active layer\"}},\"required\":[\"buffer_id\",\"color_a\",\"color_b\"]}",
     false},
    {"mep_image_fill_wood_turned", "image.fillWoodTurned",
     "Fill a layer with a procedural wood-grain texture for a surface UV-wrapped circumferentially "
     "around a cylinder -- u=angle/2pi, v=length, exactly the convention mep_model_add_lathe's own "
     "meshes use. Grain streaks run lengthwise along v (the way real wood-turning grain looks, since "
     "a log's growth rings run parallel to the lathe axis) and are seamless across the u=0/u=1 wrap, "
     "so it applies cleanly as an albedo texture (mep_model_set_texture) on a lathed object with no "
     "visible seam. ring_scale controls how many grain streaks wrap around; warp controls how much "
     "each streak wanders along its own length (0 = perfectly straight streaks); seed selects a "
     "specific deterministic pattern.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"color_a\":{\"type\":\"object\",\"properties\":{\"r\":{\"type\":\"integer\"},\"g\":{\"type\":\"integer\"},\"b\":{\"type\":\"integer\"},\"a\":{\"type\":\"integer\"}}},\"color_b\":{\"type\":\"object\",\"properties\":{\"r\":{\"type\":\"integer\"},\"g\":{\"type\":\"integer\"},\"b\":{\"type\":\"integer\"},\"a\":{\"type\":\"integer\"}}},\"ring_scale\":{\"type\":\"number\",\"description\":\"default 4.0\"},\"warp\":{\"type\":\"number\",\"description\":\"default 3.0\"},\"seed\":{\"type\":\"integer\",\"description\":\"default 0\"},\"layer_index\":{\"type\":\"integer\",\"description\":\"defaults to the active layer\"}},\"required\":[\"buffer_id\",\"color_a\",\"color_b\"]}",
     false},
    {"mep_image_fill_checkerboard", "image.fillCheckerboard",
     "Fill a layer with an alternating-color checkerboard, squares_x by squares_y tiles (default "
     "8x8, a chess/checkers board), color_a in the (0,0) corner tile. Useful as a board texture on a "
     "single plane object instead of placing 64 separate tile objects.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"color_a\":{\"type\":\"object\",\"properties\":{\"r\":{\"type\":\"integer\"},\"g\":{\"type\":\"integer\"},\"b\":{\"type\":\"integer\"},\"a\":{\"type\":\"integer\"}}},\"color_b\":{\"type\":\"object\",\"properties\":{\"r\":{\"type\":\"integer\"},\"g\":{\"type\":\"integer\"},\"b\":{\"type\":\"integer\"},\"a\":{\"type\":\"integer\"}}},\"squares_x\":{\"type\":\"integer\",\"description\":\"default 8\"},\"squares_y\":{\"type\":\"integer\",\"description\":\"default 8\"},\"layer_index\":{\"type\":\"integer\",\"description\":\"defaults to the active layer\"}},\"required\":[\"buffer_id\",\"color_a\",\"color_b\"]}",
     false},
    {"mep_image_fill_marble", "image.fillMarble",
     "Fill a layer with a procedural marble texture: fBm turbulence fed through a sine wave, banded "
     "between two colors -- the classic marble-vein recipe. scale controls base vein frequency, "
     "turbulence controls how much noise distorts the veins (0 = plain straight bands), seed selects "
     "a specific deterministic pattern.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"color_a\":{\"type\":\"object\",\"properties\":{\"r\":{\"type\":\"integer\"},\"g\":{\"type\":\"integer\"},\"b\":{\"type\":\"integer\"},\"a\":{\"type\":\"integer\"}}},\"color_b\":{\"type\":\"object\",\"properties\":{\"r\":{\"type\":\"integer\"},\"g\":{\"type\":\"integer\"},\"b\":{\"type\":\"integer\"},\"a\":{\"type\":\"integer\"}}},\"scale\":{\"type\":\"number\",\"description\":\"default 0.03\"},\"turbulence\":{\"type\":\"number\",\"description\":\"default 6.0\"},\"seed\":{\"type\":\"integer\",\"description\":\"default 0\"},\"layer_index\":{\"type\":\"integer\",\"description\":\"defaults to the active layer\"}},\"required\":[\"buffer_id\",\"color_a\",\"color_b\"]}",
     false},
    {"mep_image_blur", "image.blur",
     "Box-blur a layer in place (separable, edge-clamped) -- softens raw mep_image_fill_noise output "
     "or any other layer content.",
     "{\"type\":\"object\",\"properties\":{\"buffer_id\":{\"type\":\"integer\"},\"radius\":{\"type\":\"integer\",\"description\":\"blur radius in pixels, default 2\"},\"layer_index\":{\"type\":\"integer\",\"description\":\"defaults to the active layer\"}},\"required\":[\"buffer_id\"]}",
     false},
};

static const ToolSpec *find_tool(StrView name) {
    for (size_t i = 0; i < sizeof kTools / sizeof kTools[0]; i++) {
        if (sv_eq_cstr(name, kTools[i].name)) return &kTools[i];
    }
    return NULL;
}

// --- MCP request handling -----------------------------------------------

static void tool_text_result(JsonValue *out, StrView text) {
    json_set_object(out);
    JsonValue *content = json_object_set(out, SV_LIT("content"));
    json_set_array(content);
    JsonValue *block = json_array_push(content);
    json_set_object(block);
    json_set_string(json_object_set(block, SV_LIT("type")), SV_LIT("text"));
    json_set_string(json_object_set(block, SV_LIT("text")), text);
}

static void tool_result(JsonValue *out, const JsonValue *value) {
    Str text = STR_INIT;
    json_dump(&text, value);
    tool_text_result(out, str_view(&text));
    str_free(&text);
}

static void tool_error_result(JsonValue *out, StrView message) {
    tool_text_result(out, message);
    json_set_bool(json_object_set(out, SV_LIT("isError")), true);
}

// An error a failed call reported, as its message reached the result: up
// to its first NUL byte (the C++ passed std::runtime_error::what() on).
static void tool_call_error_result(JsonValue *out, const Str *err) {
    tool_error_result(out, sv_from_cstr(str_cstr(err)));
}

// The status this bridge last reported: auto-nudges the tab-bar status
// badge to "thinking" the moment any non-read-only tool runs right after
// a stale "done"/unset status, and tracks buffer.insertText/setLine/
// replaceLines as an implicit "writing" the same way mep's agent RPC
// server's own per-connection status auto-transition does. Why it exists (a reported
// bug): after "done", the badge never moved again on the next question
// in the same conversation, because nothing forces the model to remember
// calling mep_set_status("thinking") itself first. Read-only tools
// (introspection) deliberately leave "done" alone.
static Str g_last_status = STR_INIT;

// --- CAD and FEM tools (plans/CAD_FEM_PLAN.md Part K.3) --------------------
//
// GENERATED FROM `cad_fem_methods()`, not listed above. The table in
// src/cad_fem_api.h already carries every method's name, summary,
// parameters, types and which of them are required -- which is exactly
// what a JSON Schema needs -- so writing thirty more `ToolSpec` literals
// here would be transcribing it, and a transcription drifts. The Lua
// bindings and the agent-RPC dispatch are generated from the same table
// for the same reason.
//
// The tool name is the method with its dot replaced and `mep_` in front,
// matching every other tool here: `fem.solve` becomes `mep_fem_solve`.
static void cad_fem_tool_name(Str *out, const char *method) {
    str_set(out, SV_LIT("mep_"));
    str_append_cstr(out, method);
    for (size_t i = 0; i < out->len; i++) {
        if (out->ptr[i] == '.') out->ptr[i] = '_';
    }
}

// The method behind CAD/FEM tool `tool`, or NULL.
static const CadFemMethod *cad_fem_rpc_method(StrView tool) {
    size_t count = 0;
    const CadFemMethod *methods = cad_fem_methods(&count);
    Str name = STR_INIT;
    const CadFemMethod *found = NULL;
    for (size_t i = 0; i < count && !found; i++) {
        cad_fem_tool_name(&name, methods[i].name);
        if (sv_eq(str_view(&name), tool)) found = &methods[i];
    }
    str_free(&name);
    return found;
}

static void cad_fem_tool_json(JsonValue *out, const CadFemMethod *method) {
    JsonValue properties, required;
    json_init(&properties);
    json_init(&required);
    json_set_object(&properties);
    json_set_array(&required);
    for (size_t i = 0; i < method->param_count; i++) {
        const CadFemParameter *parameter = &method->params[i];
        JsonValue *one = json_object_set(&properties, sv_from_cstr(parameter->name));
        json_set_object(one);
        // An array parameter here is always an array of numbers -- a
        // point, a direction, a list of handles -- so saying so costs
        // nothing and stops a model sending strings.
        json_set_string(json_object_set(one, SV_LIT("type")),
                        strcmp(parameter->type, "bool") == 0 ? SV_LIT("boolean") : sv_from_cstr(parameter->type));
        json_set_string(json_object_set(one, SV_LIT("description")), sv_from_cstr(parameter->summary));
        if (parameter->required) json_set_string(json_array_push(&required), sv_from_cstr(parameter->name));
    }
    JsonValue schema;
    json_init(&schema);
    json_set_object(&schema);
    json_set_string(json_object_set(&schema, SV_LIT("type")), SV_LIT("object"));
    *json_object_set(&schema, SV_LIT("properties")) = properties;
    if (json_size(&required) > 0) *json_object_set(&schema, SV_LIT("required")) = required;
    else json_free(&required);
    json_set_object(out);
    Str text = STR_INIT;
    cad_fem_tool_name(&text, method->name);
    json_set_string(json_object_set(out, SV_LIT("name")), str_view(&text));
    str_set(&text, sv_from_cstr(method->summary));
    str_append(&text, SV_LIT(" Returns "));
    str_append_cstr(&text, method->returns);
    str_append(&text, SV_LIT("."));
    json_set_string(json_object_set(out, SV_LIT("description")), str_view(&text));
    str_free(&text);
    *json_object_set(out, SV_LIT("inputSchema")) = schema;
}

// Tells the human's editor that the agent has started doing something,
// if it does not already think so. Best effort: if mep is unreachable,
// the real call that follows fails too and surfaces that normally.
static void announce_working(void) {
    const StrView last = str_view(&g_last_status);
    const bool is_stale = sv_eq_cstr(last, "done") || last.len == 0 || sv_eq_cstr(last, "idle");
    if (!is_stale) return;
    JsonValue params, result;
    json_init(&params);
    json_init(&result);
    json_set_object(&params);
    json_set_string(json_object_set(&params, SV_LIT("status")), SV_LIT("thinking"));
    Str err = STR_INIT;
    if (mep_socket_call(&g_mep, SV_LIT("session.setStatus"), &params, &result, &err))
        str_set(&g_last_status, SV_LIT("thinking"));
    str_free(&err);
    json_free(&params);
    json_free(&result);
}

static void handle_tools_call(JsonValue *out, StrView name, const JsonValue *arguments) {
    if (sv_eq_cstr(name, "mep_poll_events")) {
        JsonValue events;
        json_init(&events);
        mep_socket_drain_events(&g_mep, &events);
        tool_result(out, &events);
        json_free(&events);
        return;
    }

    JsonValue result;
    json_init(&result);
    Str err = STR_INIT;
    const ToolSpec *spec = find_tool(name);
    if (!spec) {
        const CadFemMethod *declared = cad_fem_rpc_method(name);
        if (!declared) {
            Str message = STR_INIT;
            str_set(&message, SV_LIT("unknown tool: "));
            str_append(&message, name);
            tool_error_result(out, str_view(&message));
            str_free(&message);
            return;
        }
        if (!declared->read_only) announce_working();
        if (mep_socket_call(&g_mep, sv_from_cstr(declared->name), arguments, &result, &err)) tool_result(out, &result);
        else tool_call_error_result(out, &err);
        json_free(&result);
        str_free(&err);
        return;
    }

    const StrView method = sv_from_cstr(spec->rpc_method);
    if (!sv_eq_cstr(method, "session.setStatus") && !spec->read_only) announce_working();
    if (mep_socket_call(&g_mep, method, arguments, &result, &err)) {
        if (sv_eq_cstr(method, "session.setStatus")) {
            const JsonValue *status = json_object_get(arguments, SV_LIT("status"));
            if (status) {
                if (status->type == JSON_STRING) str_set(&g_last_status, str_view(&status->string));
                else str_clear(&g_last_status);
            }
        } else if (sv_eq_cstr(method, "buffer.insertText") || sv_eq_cstr(method, "buffer.setLine") ||
                   sv_eq_cstr(method, "buffer.replaceLines")) {
            str_set(&g_last_status, SV_LIT("writing"));
        }
        tool_result(out, &result);
    } else {
        tool_call_error_result(out, &err);
    }
    json_free(&result);
    str_free(&err);
}

static void tool_spec_to_json(JsonValue *out, const ToolSpec *spec) {
    JsonValue schema;
    json_init(&schema);
    if (!json_parse(sv_from_cstr(spec->input_schema), &schema))
        json_parse(SV_LIT(kNoInput), &schema);  // shouldn't happen -- every literal above is valid JSON
    json_set_object(out);
    json_set_string(json_object_set(out, SV_LIT("name")), sv_from_cstr(spec->name));
    json_set_string(json_object_set(out, SV_LIT("description")), sv_from_cstr(spec->description));
    *json_object_set(out, SV_LIT("inputSchema")) = schema;
}

// Writes one newline-delimited JSON-RPC message to stdout and flushes --
// MCP's stdio transport frames messages by line, so nothing else in this
// process may ever write to stdout (stray output would look like a
// malformed extra message to the client); diagnostics go to stderr only.
static void write_message(const JsonValue *msg) {
    Str text = STR_INIT;
    json_dump(&text, msg);
    str_push(&text, '\n');
    fwrite(text.ptr, 1, text.len, stdout);
    fflush(stdout);
    str_free(&text);
}

static StrView string_or(const JsonValue *v, StrView fallback) {
    return v && v->type == JSON_STRING ? str_view(&v->string) : fallback;
}

static void handle_message(const JsonValue *req) {
    const JsonValue *method_value = json_object_get(req, SV_LIT("method"));
    Str method = STR_INIT;
    str_set(&method, string_or(method_value, SV_LIT("")));
    const JsonValue *id = json_object_get(req, SV_LIT("id"));
    const bool has_id = id != NULL;
    const StrView m = str_view(&method);

    if (sv_eq_cstr(m, "notifications/initialized") || sv_eq_cstr(m, "notifications/cancelled")) {  // nothing to do, no reply
        str_free(&method);
        return;
    }

    JsonValue result;
    json_init(&result);
    bool is_error = false;
    const int error_code = -32601;

    if (sv_eq_cstr(m, "initialize")) {
        json_set_object(&result);
        // Echo the client's requested version back rather than asserting a
        // fixed one of our own -- this bridge speaks a small enough subset
        // of MCP (tools only, no resources/prompts/sampling) that it has no
        // version-specific behavior to negotiate.
        const JsonValue *params = json_object_get(req, SV_LIT("params"));
        const JsonValue *version = params ? json_object_get(params, SV_LIT("protocolVersion")) : NULL;
        json_set_string(json_object_set(&result, SV_LIT("protocolVersion")), string_or(version, SV_LIT("2024-11-05")));
        JsonValue *capabilities = json_object_set(&result, SV_LIT("capabilities"));
        json_set_object(capabilities);
        json_set_object(json_object_set(capabilities, SV_LIT("tools")));
        JsonValue *server_info = json_object_set(&result, SV_LIT("serverInfo"));
        json_set_object(server_info);
        json_set_string(json_object_set(server_info, SV_LIT("name")), SV_LIT("mep-agent"));
        json_set_string(json_object_set(server_info, SV_LIT("version")), SV_LIT("0.1.0"));
    } else if (sv_eq_cstr(m, "ping")) {
        json_set_object(&result);
    } else if (sv_eq_cstr(m, "tools/list")) {
        json_set_object(&result);
        JsonValue *tools = json_object_set(&result, SV_LIT("tools"));
        json_set_array(tools);
        for (size_t i = 0; i < sizeof kTools / sizeof kTools[0]; i++) tool_spec_to_json(json_array_push(tools), &kTools[i]);
        size_t count = 0;
        const CadFemMethod *methods = cad_fem_methods(&count);
        for (size_t i = 0; i < count; i++) cad_fem_tool_json(json_array_push(tools), &methods[i]);
    } else if (sv_eq_cstr(m, "tools/call")) {
        const JsonValue *params = json_object_get(req, SV_LIT("params"));
        const JsonValue *name = params ? json_object_get(params, SV_LIT("name")) : NULL;
        const JsonValue *arguments = params ? json_object_get(params, SV_LIT("arguments")) : NULL;
        JsonValue empty;
        json_init(&empty);
        json_set_object(&empty);
        handle_tools_call(&result, string_or(name, SV_LIT("")), arguments ? arguments : &empty);
        json_free(&empty);
    } else {
        is_error = true;
    }

    if (!has_id) {  // a notification we don't otherwise recognize -- no reply, ever
        json_free(&result);
        str_free(&method);
        return;
    }

    JsonValue response;
    json_init(&response);
    json_set_object(&response);
    json_set_string(json_object_set(&response, SV_LIT("jsonrpc")), SV_LIT("2.0"));
    json_copy(json_object_set(&response, SV_LIT("id")), id);
    if (is_error) {
        JsonValue *error = json_object_set(&response, SV_LIT("error"));
        json_set_object(error);
        json_set_number(json_object_set(error, SV_LIT("code")), error_code);
        Str message = STR_INIT;
        str_set(&message, SV_LIT("method not found: "));
        str_append(&message, m);
        json_set_string(json_object_set(error, SV_LIT("message")), str_view(&message));
        str_free(&message);
        json_free(&result);
    } else {
        *json_object_set(&response, SV_LIT("result")) = result;
    }
    write_message(&response);
    json_free(&response);
    str_free(&method);
}

// Best-effort self-identification at startup: a failure here (mep not running yet, ambiguous
// socket) is logged to stderr but never fatal -- the first real tool
// call surfaces the same error to the model clearly enough on its own.
static void identify_at_startup(void) {
    JsonValue params, result;
    json_init(&params);
    json_init(&result);
    json_set_object(&params);
    const char *name_env = getenv("MEP_AGENT_NAME");
    json_set_string(json_object_set(&params, SV_LIT("name")), sv_from_cstr(name_env ? name_env : "Claude"));
    const char *term_env = getenv("MEP_TERMINAL_BUFFER");
    if (term_env) {
        char *end = NULL;
        long value = strtol(term_env, &end, 10);
        if (end != term_env && *end == '\0' && value >= 0)
            json_set_number(json_object_set(&params, SV_LIT("terminal_buffer_id")), (int)value);
    }
    Str err = STR_INIT;
    if (!mep_socket_call(&g_mep, SV_LIT("session.identify"), &params, &result, &err))
        fprintf(stderr, "mep-agent: session.identify failed at startup: %s\n", str_cstr(&err));
    str_free(&err);
    json_free(&params);
    json_free(&result);
}

int main(void) {
    identify_at_startup();
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, stdin)) >= 0) {
        size_t len = (size_t)n;
        if (len > 0 && line[len - 1] == '\n') len--;
        if (len == 0) continue;
        JsonValue request;
        json_init(&request);
        // Malformed -- nothing sane to reply with, since we may not even have an id.
        if (json_parse(sv_make(line, len), &request)) handle_message(&request);
        json_free(&request);
    }
    free(line);
    mep_socket_disconnect(&g_mep);
    return 0;
}
