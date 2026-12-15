// --- LSP client (NVIM_PARITY_PLAN.md Part V Phase 20) ----------------------
//
// A Content-Length-framed JSON-RPC 2.0 client over Phase 1's Job
// subsystem, using Job's *raw* (unsplit) stdout mode rather than its
// line-buffered one. Line buffering was the first approach tried, on the
// theory that a compact-JSON message body never contains a raw newline
// byte so it'd always arrive as exactly one "line" -- true, but it missed
// that the *wire format itself* has no trailing newline after a body, so
// back-to-back messages sent with no gap (lua-language-server sends
// several notifications immediately on startup) get silently concatenated
// by line-splitting into one corrupt, unparseable "line": message 1's
// body immediately followed by message 2's "Content-Length: N" header,
// both on what line-splitting sees as a single line. Caught during
// verification (a debug trace of the exact bytes crossing the pipe showed
// the concatenation directly). Fixed by parsing Content-Length framing
// against a raw byte accumulator instead, which is what a byte-count-
// framed protocol actually calls for.
//
// The same client speaks DAP (mep.lsp_start's `dap` opt, mep.lsp_connect)
// and runs over a process's stdio (job.h) or a TCP socket (tcp_client.h).

#include "lua_bind_lsp.h"

#include "base/map.h"
#include "base/sort.h"
#include "job.h"
#include "json.h"
#include "lua_env.h"
#include "lua_json.h"
#include "tcp_client.h"

#include "lauxlib.h"
#include "lua.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

typedef struct LspClient {
    size_t refs;  // the registry's entry and the transport callbacks
    LuaEnvState *env;
    int client_id;  // set right after job_manager_spawn (l_lsp_start) or tcp_manager_connect (l_lsp_connect)
    Str buffer;     // raw bytes accumulated, header+body(es) consumed as they complete
    int expected_len;  // -1 = still accumulating headers for the next message
    int next_request_id;
    IntMap pending;            // request id -> Lua callback ref (int)
    StrMap notification_refs;  // method -> Lua callback ref (int)
    // method -> Lua callback ref, for server-initiated *requests* (they
    // carry both "id" and "method", unlike a plain notification) -- e.g.
    // DAP's runInTerminal. See dispatch_lsp_message's request branch.
    StrMap request_refs;
    // True for a DAP client (mep.lsp_start/lsp_connect's `dap` opt).
    // Real-adapter testing (spawning an actual lldb-dap and sending it a
    // JSON-RPC-2.0-shaped `initialize`) turned up a genuine protocol
    // mismatch: only the Content-Length *header* framing is shared between
    // LSP and DAP -- the JSON body underneath is a completely different
    // shape. LSP: {jsonrpc, id, method, params} requests, responses keyed
    // by "id". DAP: {seq, type: "request", command, arguments} requests;
    // {seq, type: "response", request_seq, success, command, body}
    // responses; {seq, type: "event", event, body} server-initiated events.
    // l_lsp_request/dispatch_lsp_message branch on this flag; framing,
    // buffering, the callback maps and the transport are shared.
    bool dap_mode;
} LspClient;

// client id -> LspClient * (the registry holds one reference).
static IntMap clients;
static bool clients_ready;

static IntMap *client_map(void) {
    if (!clients_ready) {
        intmap_init(&clients, sizeof(LspClient *));
        clients_ready = true;
    }
    return &clients;
}

static LspClient *client_new(LuaEnvState *env, bool dap_mode) {
    LspClient *c = (LspClient *)calloc(1, sizeof *c);
    if (!c) abort();
    c->refs = 1;
    c->env = env;
    c->expected_len = -1;
    c->next_request_id = 1;
    c->dap_mode = dap_mode;
    intmap_init(&c->pending, sizeof(int));
    strmap_init(&c->notification_refs, sizeof(int));
    strmap_init(&c->request_refs, sizeof(int));
    return c;
}

// The Lua refs a client still holds are left as the C++ client left them
// (its maps went without unreferencing them).
static void client_release(void *ctx) {
    LspClient *c = (LspClient *)ctx;
    if (--c->refs > 0) return;
    str_free(&c->buffer);
    intmap_free(&c->pending);
    strmap_free(&c->notification_refs);
    strmap_free(&c->request_refs);
    free(c);
}

static LspClient *client_find(int id) {
    LspClient **slot = (LspClient **)intmap_get(client_map(), (uint64_t)(int64_t)id);
    return slot ? *slot : NULL;
}

static void client_register(int id, LspClient *c) {
    c->refs++;
    bool added = false;
    LspClient **slot = (LspClient **)intmap_put(client_map(), (uint64_t)(int64_t)id, &added);
    if (!added) client_release(*slot);
    *slot = c;
}

static void client_unregister(int id) {
    LspClient *old = NULL;
    if (intmap_remove(client_map(), (uint64_t)(int64_t)id, &old)) client_release(old);
}

// --- JSON helpers with the C++ Json class's accessor semantics -----------

static const JsonValue *get(const JsonValue *msg, const char *key) { return json_object_get(msg, sv_from_cstr(key)); }

static StrView as_string(const JsonValue *v) {
    return v && v->type == JSON_STRING ? sv_make(v->string.ptr ? v->string.ptr : "", v->string.len) : sv_make("", 0);
}

// static_cast<int> of the double, with x86's result (INT_MIN) where that
// cast is undefined (NaN, out of range).
static int as_int(const JsonValue *v, int fallback) {
    if (!v || v->type != JSON_NUMBER) return fallback;
    const double d = v->number;
    return d > -2147483649.0 && d < 2147483648.0 ? (int)d : INT_MIN;
}

static void set_copy(JsonValue *obj, const char *key, const JsonValue *value) {
    json_copy(json_object_set(obj, sv_from_cstr(key)), value);
}

static void set_string(JsonValue *obj, const char *key, StrView value) {
    json_set_string(json_object_set(obj, sv_from_cstr(key)), value);
}

static void set_number(JsonValue *obj, const char *key, double value) {
    json_set_number(json_object_set(obj, sv_from_cstr(key)), value);
}

static void set_empty_object(JsonValue *obj, const char *key) { json_set_object(json_object_set(obj, sv_from_cstr(key))); }

// --- Calling Lua --------------------------------------------------------

static void call_ref_with_json(LuaEnvState *env, int ref, const JsonValue *arg) {
    if (lua_env_ref_is_empty(ref)) return;
    lua_rawgeti(env->L, LUA_REGISTRYINDEX, ref);
    lua_push_json(env->L, arg);
    if (lua_pcall(env->L, 1, 0, 0) != LUA_OK) lua_env_report_error(env);
}

// The function's result as JSON into `out`, {} when it returned nothing or
// failed.
static void call_ref_with_json_returning_json(LuaEnvState *env, int ref, const JsonValue *arg, JsonValue *out) {
    json_set_object(out);
    if (lua_env_ref_is_empty(ref)) return;
    lua_rawgeti(env->L, LUA_REGISTRYINDEX, ref);
    lua_push_json(env->L, arg);
    if (lua_pcall(env->L, 1, 1, 0) != LUA_OK) {
        lua_env_report_error(env);
        return;
    }
    if (!lua_isnoneornil(env->L, -1)) lua_to_json(env->L, -1, out);
    lua_pop(env->L, 1);
}

// --- The wire -------------------------------------------------------------

static void send_raw(int client_id, StrView framed) {
    if (client_id >= TCP_CLIENT_ID_BASE) tcp_manager_send(client_id, framed);
    else job_manager_write_stdin(client_id, framed);
}

static void send_message(int client_id, const JsonValue *msg) {
    Str body = STR_INIT;
    json_dump(&body, msg);
    Str framed = str_printf("Content-Length: %zu\r\n\r\n", body.len);
    str_append(&framed, sv_make(body.ptr, body.len));
    send_raw(client_id, sv_make(framed.ptr, framed.len));
    str_free(&framed);
    str_free(&body);
}

static int ref_in(const StrMap *map, StrView key) {
    const int *slot = (const int *)strmap_get(map, key);
    return slot ? *slot : -1;
}

static void dispatch_dap_message(LspClient *c, const JsonValue *msg) {
    const StrView type = as_string(get(msg, "type"));
    if (sv_eq(type, SV_LIT("response"))) {
        const int request_seq = as_int(get(msg, "request_seq"), -1);
        int ref;
        if (!intmap_remove(&c->pending, (uint64_t)(int64_t)request_seq, &ref)) return;
        JsonValue normalized;
        json_init(&normalized);
        json_set_object(&normalized);
        const JsonValue *success = get(msg, "success");
        if (!success || success->type != JSON_BOOL || success->boolean) {
            const JsonValue *body = get(msg, "body");
            if (body) set_copy(&normalized, "result", body);
            else set_empty_object(&normalized, "result");
        } else {
            JsonValue *err = json_object_set(&normalized, SV_LIT("error"));
            json_set_object(err);
            const JsonValue *message = get(msg, "message");
            if (message) set_copy(err, "message", message);
            else set_string(err, "message", SV_LIT("DAP request failed"));
        }
        call_ref_with_json(c->env, ref, &normalized);
        lua_env_unref(c->env, ref);
        json_free(&normalized);
    } else if (sv_eq(type, SV_LIT("event"))) {
        const int ref = ref_in(&c->notification_refs, as_string(get(msg, "event")));
        if (ref != -1) {
            const JsonValue *body = get(msg, "body");
            JsonValue empty;
            json_init(&empty);
            json_set_object(&empty);
            call_ref_with_json(c->env, ref, body ? body : &empty);
            json_free(&empty);
        }
    } else if (sv_eq(type, SV_LIT("request"))) {
        // Server-initiated request (e.g. runInTerminal) -- DAP requires a
        // response here too, same reasoning as the LSP path's request
        // branch below: always answer, with {} if no handler is registered.
        Str command = str_from(as_string(get(msg, "command")));
        JsonValue arguments, result;
        json_init(&arguments);
        json_init(&result);
        const JsonValue *args = get(msg, "arguments");
        if (args) json_copy(&arguments, args);
        else json_set_object(&arguments);
        const int ref = ref_in(&c->request_refs, sv_make(command.ptr, command.len));
        if (ref != -1) call_ref_with_json_returning_json(c->env, ref, &arguments, &result);
        else json_set_object(&result);
        JsonValue response;
        json_init(&response);
        json_set_object(&response);
        set_number(&response, "seq", c->next_request_id++);
        set_string(&response, "type", SV_LIT("response"));
        const JsonValue *seq = get(msg, "seq");
        if (seq) set_copy(&response, "request_seq", seq);
        else set_number(&response, "request_seq", 0);
        json_set_bool(json_object_set(&response, SV_LIT("success")), true);
        set_string(&response, "command", sv_make(command.ptr, command.len));
        set_copy(&response, "body", &result);
        send_message(c->client_id, &response);
        json_free(&response);
        json_free(&result);
        json_free(&arguments);
        str_free(&command);
    }
}

static void dispatch_lsp_message(LspClient *c, StrView body) {
    JsonValue msg;
    json_init(&msg);
    if (!json_parse(body, &msg)) {
        json_free(&msg);
        return;
    }
    if (c->dap_mode) {
        dispatch_dap_message(c, &msg);
        json_free(&msg);
        return;
    }
    const JsonValue *id = get(&msg, "id");
    const JsonValue *method = get(&msg, "method");
    if (id && method) {
        // A server-initiated *request* (e.g. DAP's runInTerminal) -- unlike
        // a plain notification, the protocol requires a reply. Always
        // answer, even with an empty {} result, if no handler is
        // registered -- an unanswered request is worse than a no-op one.
        JsonValue params, result;
        json_init(&params);
        json_init(&result);
        const JsonValue *p = get(&msg, "params");
        if (p) json_copy(&params, p);
        else json_set_object(&params);
        const int ref = ref_in(&c->request_refs, as_string(method));
        if (ref != -1) call_ref_with_json_returning_json(c->env, ref, &params, &result);
        else json_set_object(&result);
        JsonValue response;
        json_init(&response);
        json_set_object(&response);
        set_string(&response, "jsonrpc", SV_LIT("2.0"));
        set_copy(&response, "id", get(&msg, "id"));
        set_copy(&response, "result", &result);
        send_message(c->client_id, &response);
        json_free(&response);
        json_free(&result);
        json_free(&params);
    } else if (id) {
        int ref;
        if (intmap_remove(&c->pending, (uint64_t)(int64_t)as_int(id, 0), &ref)) {
            call_ref_with_json(c->env, ref, &msg);
            lua_env_unref(c->env, ref);
        }
    } else if (method) {
        const int ref = ref_in(&c->notification_refs, as_string(method));
        if (ref != -1) {
            const JsonValue *params = get(&msg, "params");
            JsonValue null_value;
            json_init(&null_value);
            call_ref_with_json(c->env, ref, params ? params : &null_value);
        }
    }
    json_free(&msg);
}

// Consumes as many complete Content-Length-framed messages as the buffer
// currently holds, leaving any trailing partial message buffered for the
// next chunk to complete.
static void pump(LspClient *c) {
    for (;;) {
        if (c->expected_len < 0) {
            const size_t header_end = sv_find(sv_make(c->buffer.ptr, c->buffer.len), SV_LIT("\r\n\r\n"), 0);
            if (header_end == SV_NPOS) return;  // headers incomplete, wait for more
            size_t pos = 0;
            while (pos < header_end) {
                size_t eol = sv_find(sv_make(c->buffer.ptr, c->buffer.len), SV_LIT("\r\n"), pos);
                if (eol == SV_NPOS || eol > header_end) eol = header_end;
                if (c->buffer.len - pos >= 15 && memcmp(c->buffer.ptr + pos, "Content-Length:", 15) == 0)
                    c->expected_len = atoi(str_cstr(&c->buffer) + pos + 15);
                pos = eol + 2;
            }
            str_erase(&c->buffer, 0, header_end + 4);
            if (c->expected_len < 0) return;  // malformed: no Content-Length header seen
        }
        if (c->buffer.len < (size_t)c->expected_len) return;  // body incomplete
        Str body = str_from(sv_make(c->buffer.ptr, (size_t)c->expected_len));
        str_erase(&c->buffer, 0, (size_t)c->expected_len);
        c->expected_len = -1;
        dispatch_lsp_message(c, sv_make(body.ptr ? body.ptr : "", body.len));
        str_free(&body);
    }
}

static void client_on_raw(void *ctx, StrView chunk) {
    LspClient *c = (LspClient *)ctx;
    str_append(&c->buffer, chunk);
    pump(c);
}

static int compare_ints(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

// NVIM_PARITY_PLAN.md Phase 20 gap: a request pending when the server
// process/connection dies used to never fire its callback at all. Fires
// each with a synthetic JSON-RPC error response (the shape a real error
// reply has, so callers already checking `.error` need no new path) and
// drops the client from the registry, as l_lsp_stop does. The C++ client
// fired them in unordered_map order; this fires them by request id. A
// request a callback issues meanwhile is dropped without a call, as the
// final clear() did.
static void client_on_exit(void *ctx, int code) {
    (void)code;
    LspClient *c = (LspClient *)ctx;
    const size_t n = intmap_len(&c->pending);
    int *ids = (int *)malloc(sizeof(int) * (n ? n : 1));
    if (!ids) abort();
    for (size_t i = 0; i < n; i++) ids[i] = (int)(int64_t)intmap_key_at(&c->pending, i);
    sort_stable(ids, n, sizeof(int), compare_ints, NULL);
    for (size_t i = 0; i < n; i++) {
        const int *slot = (const int *)intmap_get(&c->pending, (uint64_t)(int64_t)ids[i]);
        if (!slot) continue;
        const int ref = *slot;
        JsonValue err;
        json_init(&err);
        json_set_object(&err);
        set_string(&err, "jsonrpc", SV_LIT("2.0"));
        set_number(&err, "id", ids[i]);
        JsonValue *err_obj = json_object_set(&err, SV_LIT("error"));
        json_set_object(err_obj);
        set_number(err_obj, "code", -32000);
        set_string(err_obj, "message", SV_LIT("LSP/DAP server exited"));
        call_ref_with_json(c->env, ref, &err);
        lua_env_unref(c->env, ref);
        json_free(&err);
    }
    free(ids);
    intmap_clear(&c->pending);
    if (c->client_id != 0) client_unregister(c->client_id);
}

// What l_lsp_start collects, in a box so a later argument error leaks nothing.
typedef struct LspStartArgs {
    StrList argv;
    Str cwd;
} LspStartArgs;

static void free_start_args(void *payload) {
    LspStartArgs *a = (LspStartArgs *)payload;
    strlist_free(&a->argv);
    str_free(&a->cwd);
}

/**
 * @brief Implements mep.lsp_start(argv[, opts]): spawns an LSP server process and registers it as a tracked client.
 * @param L Lua state; arg 1 is a Lua array of argv strings for the server command, optional arg 2 is an {cwd=, dap=} options table.
 * @return Number of values pushed (1: the new client id, or 0 if the spawn failed).
 */
int l_lsp_start(lua_State *L) {
    const int top = lua_gettop(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_Integer n = (lua_Integer)lua_rawlen(L, 1);
    for (lua_Integer i = 1; i <= n; i++) {  // every element checked before anything is allocated
        lua_rawgeti(L, 1, i);
        luaL_checkstring(L, -1);
        lua_pop(L, 1);
    }
    LspStartArgs *args = (LspStartArgs *)lua_env_box_new(L, sizeof(LspStartArgs), free_start_args);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        strlist_push_cstr(&args->argv, luaL_checkstring(L, -1));
        lua_pop(L, 1);
    }
    bool dap_mode = false;
    if (top >= 2 && lua_istable(L, 2)) {
        lua_getfield(L, 2, "cwd");
        if (lua_isstring(L, -1)) str_set(&args->cwd, sv_from_cstr(lua_tostring(L, -1)));
        lua_pop(L, 1);
        lua_getfield(L, 2, "dap");
        dap_mode = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    LspClient *c = client_new(lua_env_from_state(L), dap_mode);
    JobCallbacks cb;
    memset(&cb, 0, sizeof cb);
    // Raw stdout: append the chunk to the byte accumulator and dispatch
    // every complete message it now holds.
    cb.on_stdout_raw = client_on_raw;
    // The process died: fail its pending requests and forget the client.
    cb.on_exit = client_on_exit;
    cb.ctx = c;
    cb.ctx_free = client_release;
    const size_t argc = args->argv.len;
    const char **argv = (const char **)malloc(sizeof(char *) * (argc ? argc : 1));
    if (!argv) abort();
    for (size_t i = 0; i < argc; i++) argv[i] = str_cstr(&args->argv.items[i]);
    const int id = job_manager_spawn(argv, argc, str_cstr(&args->cwd), &cb, false, NULL, 0, false);
    free(argv);
    lua_env_box_free(args);
    if (id != 0) {
        c->client_id = id;
        client_register(id, c);
    }
    lua_pushinteger(L, id);
    return 1;
}

// mep.lsp_connect(host, port) -> client_id (always in the kTcpClientIdBase+
// range; never 0). A TCP-transport sibling of mep.lsp_start for DAP
// adapters that speak JSON-RPC over a raw socket instead of stdio (R's
// vscDebugger: mep.dap_start spawns the R process itself separately via
// mep.term_start, waits for it to start listening, then calls this to
// open the actual DAP channel). The returned id works with every other
// mep.lsp_* function exactly like a mep.lsp_start id does -- g_lsp_clients/
// LspClientState/DispatchLspMessage don't know or care which transport
// backs a given client.
/**
 * @brief Implements mep.lsp_connect(host, port): opens a TCP connection and registers it as a tracked JSON-RPC client.
 * @param L Lua state; arg 1 is the host, arg 2 is the port.
 * @return Number of values pushed (1: the new client id, always in the kTcpClientIdBase+ range).
 */
int l_lsp_connect(lua_State *L) {
    const char *host = luaL_checkstring(L, 1);
    int port = (int)luaL_checkinteger(L, 2);
    // Its only consumer today (kBuiltinDap's R/vscDebugger path) is DAP
    // over TCP -- always DAP-shaped messages.
    LspClient *c = client_new(lua_env_from_state(L), true);
    TcpCallbacks cb;
    memset(&cb, 0, sizeof cb);
    cb.on_data_raw = client_on_raw;
    cb.on_exit = client_on_exit;
    cb.ctx = c;
    cb.ctx_free = client_release;
    const int id = tcp_manager_connect(host, port, &cb);
    c->client_id = id;
    client_register(id, c);
    lua_pushinteger(L, id);
    return 1;
}

// mep.lsp_request(client_id, method, params [, callback]) -> request id (or
// -1 if the client doesn't exist). `callback(message)` is invoked once
// with the full JSON-RPC response object (check `.error`/`.result`
// yourself) -- omit for a fire-and-forget request nobody needs a reply to.
/**
 * @brief Implements mep.lsp_request(client_id, method, params [, callback]): sends a JSON-RPC request to an LSP client, optionally registering a callback for its reply.
 * @param L Lua state; arg 1 is the client id, arg 2 is the method name, arg 3 is the params value (or nil), optional arg 4 is a callback function invoked with the full response.
 * @return Number of values pushed (1: the request id, or -1 if the client doesn't exist).
 */
int l_lsp_request(lua_State *L) {
    int client_id = (int)luaL_checkinteger(L, 1);
    const char *method = luaL_checkstring(L, 2);
    JsonValue params;
    json_init(&params);
    if (lua_gettop(L) >= 3 && !lua_isnil(L, 3)) lua_to_json(L, 3, &params);
    else json_set_object(&params);
    int cb_ref = 0;
    if (lua_gettop(L) >= 4 && lua_isfunction(L, 4)) {
        lua_pushvalue(L, 4);
        cb_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    LspClient *c = client_find(client_id);
    if (!c) {
        json_free(&params);
        lua_pushinteger(L, -1);
        return 1;
    }
    const int req_id = c->next_request_id++;
    if (cb_ref != 0) *(int *)intmap_put(&c->pending, (uint64_t)(int64_t)req_id, NULL) = cb_ref;
    JsonValue msg;
    json_init(&msg);
    json_set_object(&msg);
    if (c->dap_mode) {
        // Real DAP wire shape -- confirmed against an actually-spawned
        // lldb-dap: it rejects a JSON-RPC-2.0 {jsonrpc, id, method, params}
        // message outright ("DAP session error: missing value at (root).type").
        set_number(&msg, "seq", req_id);
        set_string(&msg, "type", SV_LIT("request"));
        set_string(&msg, "command", sv_from_cstr(method));
        set_copy(&msg, "arguments", &params);
    } else {
        set_string(&msg, "jsonrpc", SV_LIT("2.0"));
        set_number(&msg, "id", req_id);
        set_string(&msg, "method", sv_from_cstr(method));
        set_copy(&msg, "params", &params);
    }
    send_message(client_id, &msg);
    json_free(&msg);
    json_free(&params);
    lua_pushinteger(L, req_id);
    return 1;
}

/**
 * @brief Implements mep.lsp_notify(client_id, method, params): sends a fire-and-forget JSON-RPC notification to an LSP client.
 * @param L Lua state; arg 1 is the client id, arg 2 is the method name, arg 3 is the params value (or nil).
 * @return Number of values pushed (0).
 */
int l_lsp_notify(lua_State *L) {
    int client_id = (int)luaL_checkinteger(L, 1);
    const char *method = luaL_checkstring(L, 2);
    JsonValue params;
    json_init(&params);
    if (lua_gettop(L) >= 3 && !lua_isnil(L, 3)) lua_to_json(L, 3, &params);
    else json_set_object(&params);
    if (client_find(client_id)) {
        JsonValue msg;
        json_init(&msg);
        json_set_object(&msg);
        set_string(&msg, "jsonrpc", SV_LIT("2.0"));
        set_string(&msg, "method", sv_from_cstr(method));
        set_copy(&msg, "params", &params);
        send_message(client_id, &msg);
        json_free(&msg);
    }
    json_free(&params);
    return 0;
}

// mep.lsp_write_pending(client_id) -> bytes: what mep has written to the
// server that the server has not read yet (its stdin pipe is full, so the
// rest waits in Job's queue rather than blocking the UI). mep.lsp_did_change
// holds the next full-text change back while this is non-zero, so a busy
// server is sent only the latest text (plans/PERFORMANCE_PLAN.md E1).
int l_lsp_write_pending(lua_State *L) {
    const int client_id = (int)luaL_checkinteger(L, 1);
    lua_pushinteger(L, (lua_Integer)job_manager_stdin_pending(client_id));
    return 1;
}

// Registers `fn` (argument 3) in `map` under `method`, replacing (and
// unreferencing) an earlier one.
static int set_handler(lua_State *L, bool requests) {
    int client_id = (int)luaL_checkinteger(L, 1);
    const char *method = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    LspClient *c = client_find(client_id);
    if (!c) return 0;
    lua_pushvalue(L, 3);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    int *slot = (int *)strmap_put(requests ? &c->request_refs : &c->notification_refs, sv_from_cstr(method), NULL);
    if (*slot != 0) lua_env_unref(lua_env_from_state(L), *slot);
    *slot = ref;
    return 0;
}

// mep.lsp_on_request(client_id, method, fn): like mep.lsp_on_notification,
// but for a server-initiated *request* (has both "id" and "method") --
// DAP's runInTerminal is the motivating case. fn(params) is called and
// whatever it returns (a table, or nothing) becomes the JSON-RPC
// response's `result`; DispatchLspMessage sends {} automatically if no
// handler is registered for a given method, so a request is never simply
// left unanswered.
/**
 * @brief Implements mep.lsp_on_request(client_id, method, fn): registers fn(params) to run each time the server sends a given request, replying with fn's return value; a second registration for the same method replaces the first.
 * @param L Lua state; arg 1 is the client id, arg 2 is the request method name, arg 3 is the handler function.
 * @return Number of values pushed (0).
 */
int l_lsp_on_request(lua_State *L) { return set_handler(L, true); }

// mep.lsp_on_notification(client_id, method, fn): fn(params) each time the
// server sends that notification (e.g. "textDocument/publishDiagnostics").
// One handler per method per client -- registering again replaces it.
/**
 * @brief Implements mep.lsp_on_notification(client_id, method, fn): registers fn(params) to run each time the server sends a given notification; a second registration for the same method replaces the first.
 * @param L Lua state; arg 1 is the client id, arg 2 is the notification method name, arg 3 is the handler function.
 * @return Number of values pushed (0).
 */
int l_lsp_on_notification(lua_State *L) { return set_handler(L, false); }

/**
 * @brief Implements mep.lsp_stop(client_id): kills an LSP server process and removes its tracked client state.
 * @param L Lua state; arg 1 is the client id to stop.
 * @return Number of values pushed (0).
 */
int l_lsp_stop(lua_State *L) {
    int client_id = (int)luaL_checkinteger(L, 1);
    if (client_id >= TCP_CLIENT_ID_BASE) tcp_manager_close(client_id);
    else job_manager_kill(client_id);
    client_unregister(client_id);
    return 0;
}

/**
 * @brief Implements mep.lsp_is_running(client_id): checks whether an LSP client's server process/connection is still running.
 * @param L Lua state; arg 1 is the client id to check.
 * @return Number of values pushed (1: boolean, whether the process/connection is running).
 */
int l_lsp_is_running(lua_State *L) {
    int client_id = (int)luaL_checkinteger(L, 1);
    const bool running =
        client_id >= TCP_CLIENT_ID_BASE ? tcp_manager_is_running(client_id) : job_manager_is_running(client_id);
    lua_pushboolean(L, running);
    return 1;
}
