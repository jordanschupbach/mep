// mep-mcp-live-test: spawns a real mep instance AND the real `mep-mcp`
// bridge (src/mcp_bridge.c) wrapping it, then drives the bridge exactly
// as an MCP client (Claude Code, Claude Desktop, ...) would -- the
// initialize handshake, tools/list, and a series of tools/call requests
// checked against the real running editor. Same shape and reasoning as
// src/agent_rpc_test.cpp (real transport, no mocking, CHECKs that survive
// NDEBUG) one layer up the stack: this is the agent socket as seen
// through MCP's newline-delimited JSON-RPC stdio transport.
//
// Ported from the end-to-end test of the Deno/TypeScript MCP server that
// preceded mep-mcp; both have since been removed.
//
// Isolation: mep runs with --no-session and a throwaway, deliberately
// short $XDG_DATA_HOME (a Unix socket path has to fit in ~104 bytes on
// macOS), so its agent socket, project list and session files never mix
// with a real per-user mep the human may have running. The bridge is
// pointed at that socket with MEP_AGENT_SOCKET.
//
// Needs a live display (native `mep` requires one), so it lives in
// `just test-gui`, not `just test`.
//
// Usage: mep-mcp-live-test /path/to/mep [/path/to/mep-mcp]
//        (mep-mcp defaults to the binary next to mep)

#include "agent_rpc_test_harness.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "base/fs.h"

// Child-process plumbing for mep-mcp: its stdin is our request pipe, its
// stdout our response pipe (MCP's stdio transport: one JSON-RPC message
// per line), stderr inherited so its diagnostics land in the test log.
typedef struct Bridge {
    pid_t pid;
    int to_child;
    int from_child;
    Str read_buf;
    int next_id;
} Bridge;

static void write_line(Bridge *b, const JsonValue *msg) {
    Str line = STR_INIT;
    json_dump(&line, msg);
    str_push(&line, '\n');
    size_t off = 0;
    while (off < line.len) {
        const ssize_t n = write(b->to_child, line.ptr + off, line.len - off);
        CHECK_CTX(n > 0, "write to mep-mcp's stdin failed: %s", strerror(errno));
        off += (size_t)n;
    }
    str_free(&line);
}

// Reads one newline-terminated message from the bridge, failing the test
// rather than hanging forever if none arrives within `timeout_ms`.
static JsonValue read_line(Bridge *b, int timeout_ms) {
    const double deadline = agent_test_now() + timeout_ms / 1000.0;
    for (;;) {
        const char *nl = memchr(b->read_buf.ptr ? b->read_buf.ptr : "", '\n', b->read_buf.len);
        if (nl) {
            const size_t len = (size_t)(nl - b->read_buf.ptr);
            Str line = str_from(sv_make(b->read_buf.ptr, len));
            str_erase(&b->read_buf, 0, len + 1);
            JsonValue msg;
            json_init(&msg);
            CHECK_CTX(json_parse(str_view(&line), &msg), "mep-mcp wrote a line that is not JSON: [%s]", str_cstr(&line));
            str_free(&line);
            return msg;
        }
        // Whole milliseconds left, truncated (what duration_cast gave).
        const long long left = (long long)((deadline - agent_test_now()) * 1000.0);
        CHECK_CTX(left > 0, "timed out waiting for a line from mep-mcp");
        struct pollfd pfd = {b->from_child, POLLIN, 0};
        const int ready = poll(&pfd, 1, (int)left);
        if (ready <= 0) continue;
        static char chunk[65536];
        const ssize_t n = read(b->from_child, chunk, sizeof chunk);
        CHECK_CTX(n > 0, "mep-mcp closed its stdout (or the read failed) mid-session");
        str_append_n(&b->read_buf, chunk, (size_t)n);
    }
}

// One MCP request/response round trip. The bridge is strictly
// request/response (it never sends server-initiated notifications), so
// the next line must be the answer to this id. Frees `params`.
static JsonValue request(Bridge *b, const char *method, JsonValue params) {
    const int id = b->next_id++;
    JsonValue req = tjson_object();
    tjson_set_str(&req, "jsonrpc", "2.0");
    tjson_set_int(&req, "id", id);
    tjson_set_str(&req, "method", method);
    tjson_set(&req, "params", params);
    write_line(b, &req);
    json_free(&req);
    JsonValue resp = read_line(b, 15000);
    CHECK_CTX(strcmp(tjson_get_str(&resp, "jsonrpc", ""), "2.0") == 0, "response lacks jsonrpc 2.0: %s",
              tjson_dump(&resp));
    CHECK_CTX(tjson_get_int(&resp, "id", -1) == id, "response id mismatch for %s: %s", method, tjson_dump(&resp));
    return resp;
}

// tools/call: returns the MCP CallToolResult ({content, isError?}). A
// JSON-RPC-level error here (as opposed to a tool error result) is
// always a bug in the bridge. Frees `args`.
static JsonValue call_tool(Bridge *b, const char *name, JsonValue args) {
    JsonValue params = tjson_object();
    tjson_set_str(&params, "name", name);
    tjson_set(&params, "arguments", args);
    JsonValue resp = request(b, "tools/call", params);
    CHECK_CTX(tjson_has(&resp, "result"), "tools/call %s got a JSON-RPC error: %s", name, tjson_dump(&resp));
    JsonValue result = tjson_take(&resp, "result");
    json_free(&resp);
    return result;
}

static bool is_error(const JsonValue *result) { return tjson_get_bool(result, "isError", false); }

static void assert_not_error(const JsonValue *result, const char *label) {
    CHECK_CTX(!is_error(result), "%s returned a tool error: %s", label, tjson_dump(result));
}

// call_tool() whose result must not be a tool error, and is not needed.
static void call_tool_ok(Bridge *b, const char *name, JsonValue args, const char *label) {
    JsonValue r = call_tool(b, name, args);
    assert_not_error(&r, label);
    json_free(&r);
}

// The first text block of a tool result, parsed as JSON -- every
// successful mep-mcp result is the RPC result serialized into one text
// block. Frees `result`.
static JsonValue parse_tool_json(JsonValue result, const char *label) {
    assert_not_error(&result, label);
    const JsonValue *content = tjson_get(&result, "content");
    for (size_t i = 0; i < tjson_len(content); i++) {
        const JsonValue *block = tjson_at(content, i);
        if (strcmp(tjson_get_str(block, "type", ""), "text") != 0) continue;
        JsonValue parsed;
        json_init(&parsed);
        CHECK_CTX(tjson_parse(tjson_get_str(block, "text", ""), &parsed), "%s: text content is not JSON: %s", label,
                  tjson_dump(&result));
        json_free(&result);
        return parsed;
    }
    CHECK_CTX(false, "%s: tool result had no text content: %s", label, tjson_dump(&result));
    json_free(&result);
    return tjson_object();
}

// parse_tool_json(call_tool(...)).
static JsonValue tool_json(Bridge *b, const char *name, JsonValue args, const char *label) {
    return parse_tool_json(call_tool(b, name, args), label);
}

static JsonValue args1_str(const char *key, const char *value) {
    JsonValue a = tjson_object();
    tjson_set_str(&a, key, value);
    return a;
}

static const JsonValue *find_by(const JsonValue *arr, const char *key, const char *value) {
    for (size_t i = 0; i < tjson_len(arr); i++) {
        const JsonValue *item = tjson_at(arr, i);
        if (strcmp(tjson_get_str(item, key, ""), value) == 0) return item;
    }
    return NULL;
}

static JsonValue cursor_origin(void) {
    JsonValue at = tjson_object();
    tjson_set_int(&at, "row", 0);
    tjson_set_int(&at, "col", 0);
    return at;
}

// CHECK aborts; make sure neither child outlives a failed run.
static volatile pid_t g_cleanup_bridge = -1;
static volatile pid_t g_cleanup_mep = -1;
static volatile sig_atomic_t g_cleanup_armed;

static void on_abort(int sig) {
    (void)sig;
    if (g_cleanup_armed) {
        if (g_cleanup_bridge > 0) kill(g_cleanup_bridge, SIGKILL);
        kill(g_cleanup_mep, SIGKILL);
    }
    signal(SIGABRT, SIG_DFL);
    abort();
}

static Bridge g_bridge = {-1, -1, -1, STR_INIT, 1};
static Str g_self_id;

static Str status_of_self(void) {
    JsonValue ps = tool_json(&g_bridge, "mep_list_participants", tjson_object(), "mep_list_participants");
    const JsonValue *me = find_by(&ps, "id", str_cstr(&g_self_id));
    CHECK_CTX(me != NULL, "lost our own participant %s: %s", str_cstr(&g_self_id), tjson_dump(&ps));
    Str status = str_from_cstr(tjson_get_str(me, "status", ""));
    json_free(&ps);
    return status;
}

static bool status_is(const char *want) {
    Str status = status_of_self();
    const bool same = strcmp(str_cstr(&status), want) == 0;
    str_free(&status);
    return same;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: mep-mcp-live-test /path/to/mep [/path/to/mep-mcp]\n");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);  // a dead bridge should fail a CHECK, not kill us silently
    const char *mep_path = argv[1];
    Str bridge_path = argc > 2 ? str_from_cstr(argv[2])
                               : path_join(path_dirname(sv_from_cstr(mep_path)), sv_from_cstr("mep-mcp"));
    CHECK_CTX(fs_exists(str_cstr(&bridge_path)), "mep-mcp not found at %s (build the mep-mcp target)",
              str_cstr(&bridge_path));

    // Short on purpose -- see the top comment on the socket path limit.
    char data_home_tmpl[] = "/tmp/mepmcp.XXXXXX";
    CHECK(mkdtemp(data_home_tmpl) != NULL);
    const char *data_home = data_home_tmpl;

    // --- mep ----------------------------------------------------------------
    // stdout/stderr go to /dev/null: nothing reads them, and mep's boot
    // logging into an unread pipe would eventually block mep itself.
    pid_t mep_pid = fork();
    CHECK(mep_pid >= 0);
    if (mep_pid == 0) {
        setenv("XDG_DATA_HOME", data_home, 1);
        const int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
        }
        execl(mep_path, mep_path, "--no-session", (char *)NULL);
        _exit(127);
    }
    Str socket_path = str_printf("%s/mep/agent-sockets/%ld.sock", data_home, (long)mep_pid);
    g_cleanup_mep = mep_pid;
    g_cleanup_armed = 1;
    signal(SIGABRT, on_abort);

    bool bound = false;
    for (int i = 0; i < 150 && !bound; i++) {
        if (fs_exists(str_cstr(&socket_path))) {
            const int probe = agent_test_connect_once(str_cstr(&socket_path));
            if (probe >= 0) {
                close(probe);
                bound = true;
                break;
            }
        }
        agent_test_sleep_ms(100);
    }
    CHECK_CTX(bound, "mep never bound its agent socket at %s within 15s", str_cstr(&socket_path));

    // --- mep-mcp ------------------------------------------------------------
    int in_pipe[2];   // test -> bridge stdin
    int out_pipe[2];  // bridge stdout -> test
    CHECK(pipe(in_pipe) == 0);
    CHECK(pipe(out_pipe) == 0);
    g_bridge.pid = fork();
    CHECK(g_bridge.pid >= 0);
    if (g_bridge.pid == 0) {
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        close(in_pipe[0]);
        close(in_pipe[1]);
        close(out_pipe[0]);
        close(out_pipe[1]);
        setenv("MEP_AGENT_SOCKET", str_cstr(&socket_path), 1);
        setenv("XDG_DATA_HOME", data_home, 1);
        unsetenv("MEP_AGENT_NAME");
        unsetenv("MEP_TERMINAL_BUFFER");
        execl(str_cstr(&bridge_path), str_cstr(&bridge_path), (char *)NULL);
        _exit(127);
    }
    g_cleanup_bridge = g_bridge.pid;
    close(in_pipe[0]);
    close(out_pipe[1]);
    g_bridge.to_child = in_pipe[1];
    g_bridge.from_child = out_pipe[0];
    Bridge *bridge = &g_bridge;

    // --- MCP handshake ------------------------------------------------------
    {
        JsonValue params = tjson_object();
        tjson_set_str(&params, "protocolVersion", "2025-06-18");
        tjson_set(&params, "capabilities", tjson_object());
        JsonValue client_info = tjson_object();
        tjson_set_str(&client_info, "name", "mep-mcp-live-test");
        tjson_set_str(&client_info, "version", "0.0.1");
        tjson_set(&params, "clientInfo", client_info);
        JsonValue init = request(bridge, "initialize", params);
        CHECK_CTX(tjson_has(&init, "result"), "initialize failed: %s", tjson_dump(&init));
        const JsonValue *r = tjson_get(&init, "result");
        CHECK_CTX(strcmp(tjson_get_str(r, "protocolVersion", ""), "2025-06-18") == 0,
                  "initialize should echo the protocol version: %s", tjson_dump(&init));
        CHECK_CTX(tjson_has(tjson_get(r, "capabilities"), "tools"), "initialize should advertise tools: %s",
                  tjson_dump(&init));
        CHECK_CTX(tjson_get_str(tjson_get(r, "serverInfo"), "name", "")[0] != '\0',
                  "initialize lacks serverInfo.name: %s", tjson_dump(&init));
        json_free(&init);
        JsonValue note = tjson_object();
        tjson_set_str(&note, "jsonrpc", "2.0");
        tjson_set_str(&note, "method", "notifications/initialized");
        write_line(bridge, &note);  // a notification: no reply expected
        json_free(&note);
        JsonValue ping = request(bridge, "ping", tjson_object());
        CHECK_CTX(tjson_has(&ping, "result"), "ping failed: %s", tjson_dump(&ping));
        json_free(&ping);
        JsonValue bogus = request(bridge, "no/such/method", tjson_object());
        CHECK_CTX(tjson_has(&bogus, "error") && tjson_get_int(tjson_get(&bogus, "error"), "code", 0) == -32601,
                  "an unknown MCP method should be JSON-RPC error -32601: %s", tjson_dump(&bogus));
        json_free(&bogus);
    }

    // --- tools/list ---------------------------------------------------------
    {
        JsonValue list = request(bridge, "tools/list", tjson_object());
        CHECK_CTX(tjson_has(&list, "result"), "tools/list failed: %s", tjson_dump(&list));
        const JsonValue *tools = tjson_get(tjson_get(&list, "result"), "tools");
        StrList names = STRLIST_INIT;
        for (size_t i = 0; i < tjson_len(tools); i++) {
            const JsonValue *t = tjson_at(tools, i);
            strlist_push_cstr(&names, tjson_get_str(t, "name", ""));
            CHECK_CTX(strcmp(tjson_get_str(tjson_get(t, "inputSchema"), "type", ""), "object") == 0,
                      "tool without an object inputSchema: %s", tjson_dump(t));
            CHECK_CTX(tjson_get_str(t, "description", "")[0] != '\0', "tool without a description: %s", tjson_dump(t));
        }
        Str joined = STR_INIT;
        for (size_t i = 0; i < names.len; i++) {
            str_append(&joined, str_view(&names.items[i]));
            str_push(&joined, ' ');
        }
        static const char *const kExpected[] = {
            "mep_cursor_set",       "mep_identify",         "mep_workspace_list", "mep_workspace_switch",
            "mep_workspace_create", "mep_workspace_delete", "mep_project_list",   "mep_project_switch",
            "mep_project_open",     "mep_poll_events",      "mep_set_status",     "mep_list_participants"};
        for (size_t e = 0; e < sizeof kExpected / sizeof kExpected[0]; e++) {
            bool has = false;
            for (size_t i = 0; i < names.len; i++) {
                if (sv_eq_cstr(str_view(&names.items[i]), kExpected[e])) has = true;
            }
            CHECK_CTX(has, "expected %s among tools: %s", kExpected[e], str_cstr(&joined));
        }
        CHECK_CTX(names.len >= 31, "expected at least 31 tools, got %zu: %s", names.len, str_cstr(&joined));
        strlist_sort(&names);
        bool duplicate = false;
        for (size_t i = 1; i < names.len; i++) {
            if (sv_eq(str_view(&names.items[i - 1]), str_view(&names.items[i]))) duplicate = true;
        }
        CHECK_CTX(!duplicate, "duplicate tool names: %s", str_cstr(&joined));
        str_free(&joined);
        strlist_free(&names);
        json_free(&list);
    }

    // --- Workspaces (WORKSPACES_PLAN.md Phase 11): the freshly launched
    // instance has exactly one project with one primary "main" workspace;
    // session.info and buffer.list carry the workspace fields.
    {
        JsonValue ws = tool_json(bridge, "mep_workspace_list", tjson_object(), "mep_workspace_list");
        CHECK_CTX(json_size(&ws) == 1 && strcmp(tjson_get_str(tjson_at(&ws, 0), "name", ""), "main") == 0 &&
                      tjson_get_bool(tjson_at(&ws, 0), "primary", false) &&
                      tjson_get_bool(tjson_at(&ws, 0), "active", false),
                  "expected a single active primary \"main\" workspace, got: %s", tjson_dump(&ws));
        json_free(&ws);
        JsonValue projects = tool_json(bridge, "mep_project_list", tjson_object(), "mep_project_list");
        CHECK_CTX(json_size(&projects) == 1 && tjson_get_int(tjson_at(&projects, 0), "workspace_count", -1) == 1 &&
                      tjson_get_bool(tjson_at(&projects, 0), "active", false),
                  "expected one active project with one workspace, got: %s", tjson_dump(&projects));
        JsonValue info = tool_json(bridge, "mep_session_info", tjson_object(), "mep_session_info");
        CHECK_CTX(strcmp(tjson_get_str(&info, "workspace", ""), "main") == 0 &&
                      strcmp(tjson_get_str(&info, "workspace_root", ""), tjson_get_str(&info, "cwd", "?")) == 0 &&
                      strcmp(tjson_get_str(&info, "project", ""),
                             tjson_get_str(tjson_at(&projects, 0), "name", "?")) == 0,
                  "session.info should describe the main workspace (cwd == workspace_root), got: %s",
                  tjson_dump(&info));
        CHECK_CTX(tjson_get_int(&info, "pid", -1) == (int)mep_pid, "session.info pid should be the mep we spawned: %s",
                  tjson_dump(&info));
        json_free(&info);
        json_free(&projects);
        JsonValue scoped = tool_json(bridge, "mep_buffer_list", tjson_object(), "mep_buffer_list");
        JsonValue all = tool_json(bridge, "mep_buffer_list", args1_str("workspace", "all"), "mep_buffer_list all");
        CHECK_CTX(json_size(&scoped) > 0 && json_size(&all) >= json_size(&scoped),
                  "buffer.list scoping looks wrong: scoped=%s all=%s", tjson_dump(&scoped), tjson_dump(&all));
        json_free(&scoped);
        json_free(&all);
        JsonValue no_ws = call_tool(bridge, "mep_workspace_switch", args1_str("name", "no-such-workspace"));
        CHECK_CTX(is_error(&no_ws), "switching to a nonexistent workspace should be a tool error, got: %s",
                  tjson_dump(&no_ws));
        json_free(&no_ws);
    }

    // mep-mcp auto-identifies on startup (default name "Claude" unless
    // MEP_AGENT_NAME is set -- unset above) -- confirm that participant
    // exists, and that mep_identify renames that same participant.
    {
        JsonValue before =
            tool_json(bridge, "mep_list_participants", tjson_object(), "mep_list_participants (startup)");
        CHECK_CTX(find_by(&before, "name", "Claude") != NULL,
                  "expected the startup identify to register \"Claude\": %s", tjson_dump(&before));
        json_free(&before);
        JsonValue identify = tool_json(bridge, "mep_identify", args1_str("name", "Test Agent"), "mep_identify");
        CHECK_CTX(strcmp(tjson_get_str(&identify, "name", ""), "Test Agent") == 0,
                  "expected mep_identify to report the new name, got: %s", tjson_dump(&identify));
        json_free(&identify);
    }

    // --- Own cursor + editing -------------------------------------------------
    {
        call_tool_ok(bridge, "mep_cursor_set", cursor_origin(), "mep_cursor_set");
        call_tool_ok(bridge, "mep_buffer_insert_text", args1_str("text", "mcp test"), "mep_buffer_insert_text");
        JsonValue cursor = tool_json(bridge, "mep_cursor_get", tjson_object(), "mep_cursor_get");
        CHECK_CTX(tjson_get_int(&cursor, "col", -1) == 8 && tjson_get_int(&cursor, "row", -1) == 0,
                  "expected cursor at 0:8 after inserting \"mcp test\", got %s", tjson_dump(&cursor));
        const int buffer_id = tjson_get_int(&cursor, "buffer_id", -1);
        json_free(&cursor);
        JsonValue lines_args = tjson_object();
        tjson_set_int(&lines_args, "buffer_id", buffer_id);
        tjson_set_int(&lines_args, "start", 0);
        tjson_set_int(&lines_args, "end", 1);
        JsonValue lines = tool_json(bridge, "mep_buffer_get_lines", lines_args, "mep_buffer_get_lines");
        char *dumped = tjson_dump(&lines);
        CHECK_CTX(strstr(dumped, "mcp test") != NULL, "inserted text should be in the buffer: %s", dumped);
        free(dumped);
        json_free(&lines);
    }

    {
        JsonValue dump = tool_json(bridge, "mep_state_dump", tjson_object(), "mep_state_dump");
        CHECK_CTX(tjson_get(&dump, "buffers")->type == JSON_ARRAY && json_size(tjson_get(&dump, "buffers")) >= 1,
                  "expected state.dump to report at least one buffer, got: %s", tjson_dump(&dump));
        json_free(&dump);
    }

    // --- Pane split + the bridge's own event queue ----------------------------
    {
        JsonValue drained = tool_json(bridge, "mep_poll_events", tjson_object(), "mep_poll_events (drain)");
        json_free(&drained);
        call_tool_ok(bridge, "mep_pane_split", args1_str("dir", "vertical"), "mep_pane_split");
        // Events can lag a frame or two behind the response (same reasoning
        // as agent_rpc_test.cpp's DrainEvents); retry briefly rather than
        // racing a single fixed sleep.
        bool saw_focus = false;
        JsonValue collected = tjson_array();
        for (int i = 0; i < 20 && !saw_focus; i++) {
            agent_test_sleep_ms(150);
            JsonValue events = tool_json(bridge, "mep_poll_events", tjson_object(), "mep_poll_events");
            CHECK_CTX(events.type == JSON_ARRAY, "mep_poll_events should return an array: %s", tjson_dump(&events));
            for (size_t k = 0; k < tjson_len(&events); k++) {
                const JsonValue *e = tjson_at(&events, k);
                JsonValue copy;
                json_init(&copy);
                json_copy(&copy, e);
                tjson_push(&collected, copy);
                if (strcmp(tjson_get_str(e, "method", ""), "event.paneFocusChanged") == 0) saw_focus = true;
            }
            json_free(&events);
        }
        CHECK_CTX(saw_focus, "expected event.paneFocusChanged among polled events after pane.split, got: %s",
                  tjson_dump(&collected));
        json_free(&collected);
    }

    // --- Error results for bad input ------------------------------------------
    {
        JsonValue args = tjson_object();
        tjson_set_int(&args, "buffer_id", 9999);
        JsonValue bad_buffer = call_tool(bridge, "mep_buffer_get_lines", args);
        CHECK_CTX(is_error(&bad_buffer), "expected a bad buffer_id to be a tool error, got: %s",
                  tjson_dump(&bad_buffer));
        json_free(&bad_buffer);
        JsonValue bad_tool = call_tool(bridge, "mep_no_such_tool", tjson_object());
        CHECK_CTX(is_error(&bad_tool), "expected an unknown tool name to be a tool error, got: %s",
                  tjson_dump(&bad_tool));
        json_free(&bad_tool);
    }

    // --- Participants & status (COLLAB_CURSORS_PLAN.md Phase 1g) ---------------
    // mep_buffer_insert_text above should already have auto-set the status
    // to "writing".
    {
        JsonValue ps = tool_json(bridge, "mep_list_participants", tjson_object(), "mep_list_participants");
        const JsonValue *self = find_by(&ps, "name", "Test Agent");
        CHECK_CTX(self != NULL, "expected to find \"Test Agent\" in mep_list_participants, got: %s", tjson_dump(&ps));
        CHECK_CTX(strcmp(tjson_get_str(self, "status", ""), "writing") == 0,
                  "expected auto-status \"writing\" after an edit, got: %s", tjson_dump(self));
        str_set(&g_self_id, sv_from_cstr(tjson_get_str(self, "id", "")));
        CHECK_CTX(g_self_id.len > 0, "participant has no string id: %s", tjson_dump(self));
        CHECK_CTX(find_by(&ps, "name", "Claude") == NULL,
                  "the rename should not have left a second \"Claude\" participant: %s", tjson_dump(&ps));
        json_free(&ps);
    }
    call_tool_ok(bridge, "mep_set_status", args1_str("status", "awaiting_input"), "mep_set_status");
    CHECK_CTX(status_is("awaiting_input"), "expected mep_set_status(\"awaiting_input\") to stick");
    {
        JsonValue bad_status = call_tool(bridge, "mep_set_status", args1_str("status", "not-a-real-status"));
        CHECK_CTX(is_error(&bad_status), "expected an unknown status to be a tool error, got: %s",
                  tjson_dump(&bad_status));
        json_free(&bad_status);
    }

    // Status auto-nudge: "done" must survive pure introspection
    // (mep_state_dump, mep_list_participants), but the next real action
    // clears it to "thinking" even if the model forgets to say so itself.
    call_tool_ok(bridge, "mep_set_status", args1_str("status", "done"), "mep_set_status done");
    call_tool_ok(bridge, "mep_state_dump", tjson_object(), "mep_state_dump");  // read-only
    call_tool_ok(bridge, "mep_cursor_get", tjson_object(), "mep_cursor_get");  // read-only
    CHECK_CTX(status_is("done"), "read-only tool calls should not clear a \"done\" status");
    call_tool_ok(bridge, "mep_cursor_set", cursor_origin(), "mep_cursor_set after done");
    CHECK_CTX(status_is("thinking"), "expected a real action after \"done\" to auto-nudge status to \"thinking\"");

    // --- Quit through the bridge ------------------------------------------------
    call_tool_ok(bridge, "mep_command_run", args1_str("cmd", "qa!"), "mep_command_run qa!");

    int status = 0;
    const double deadline = agent_test_now() + 20.0;
    for (;;) {
        const pid_t waited = waitpid(mep_pid, &status, WNOHANG);
        if (waited == mep_pid) break;
        CHECK_CTX(agent_test_now() < deadline, "mep was still running 20s after :qa! via mep_command_run");
        agent_test_sleep_ms(50);
    }
    CHECK_CTX(WIFEXITED(status) && WEXITSTATUS(status) == 0, "mep exited abnormally (status %d)", status);
    CHECK_CTX(!fs_exists(str_cstr(&socket_path)), "mep's socket %s should have been unlinked on clean exit",
              str_cstr(&socket_path));

    // With mep gone, a tool call must come back as a tool error, not wedge
    // or crash the bridge -- it outlives the editor it talks to.
    {
        JsonValue gone = call_tool(bridge, "mep_session_info", tjson_object());
        CHECK_CTX(is_error(&gone), "a tool call with mep gone should be a tool error, got: %s", tjson_dump(&gone));
        json_free(&gone);
    }

    // EOF on stdin is how an MCP client ends a stdio server.
    close(bridge->to_child);
    int bridge_status = 0;
    const double bridge_deadline = agent_test_now() + 5.0;
    for (;;) {
        const pid_t waited = waitpid(bridge->pid, &bridge_status, WNOHANG);
        if (waited == bridge->pid) break;
        CHECK_CTX(agent_test_now() < bridge_deadline, "mep-mcp did not exit on stdin EOF");
        agent_test_sleep_ms(20);
    }
    g_cleanup_armed = 0;
    CHECK_CTX(WIFEXITED(bridge_status) && WEXITSTATUS(bridge_status) == 0, "mep-mcp exited abnormally (status %d)",
              bridge_status);
    close(bridge->from_child);
    fs_remove_all(data_home);

    printf("mcp_live_test passed (initialize, tools/list, workspaces/projects/session, identify, cursor/insert, "
           "state dump, pane split + events, error results, participant status incl. done-nudge, quit via MCP)\n");
    str_free(&g_self_id);
    str_free(&bridge->read_buf);
    str_free(&socket_path);
    str_free(&bridge_path);
    return 0;
}
