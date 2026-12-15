#ifndef MEP_AGENT_RPC_H
#define MEP_AGENT_RPC_H

// External AI-agent control channel: a Unix domain socket, one per running
// native mep instance, speaking Content-Length-framed JSON-RPC 2.0 (see
// rpc_framing.h) -- lets an external process (an MCP server, a script, a
// human with `socat`) drive an *already open* editor window: move the
// cursor, edit buffers, split/focus panes, run any `:` ex-command. Every
// RPC method is a thin wrapper around an editor function that already
// exists for the embedded-Lua `mep.*` API -- this module adds no new
// editor behavior, only a second way to reach the same primitives from
// outside the process.
//
// The transport (socket, accept/reader threads, framing, outbound queues,
// the ui.* registry) is agent_transport.c; the methods are
// agent_rpc_methods.c (core, dispatch), agent_rpc_dump.c (state.dump's
// areas), agent_rpc_cad.c, agent_rpc_model.c, agent_rpc_image.c, and
// agent_rpc_events.c (event.* notifications, start/stop/poll).
//
// Threading: a background thread owns accept()/read() per connection and
// only ever *parses* bytes into JSON-RPC request objects, queuing them for
// the main thread -- it never touches the editor. agent_rpc_poll_once
// (called once per frame) drains that queue and dispatches into the
// editor on the main thread, matching this codebase's rule that the
// editor -- a single global with no locking anywhere -- is only ever
// mutated from the main thread, once per frame.
//
// Unavailable on the wasm/Emscripten build (no Unix sockets or threads in
// a browser sandbox) and on Windows for now (no AF_UNIX story wired up
// here yet) -- every function below is a no-op there, so callers need no
// #ifdef of their own.

#include <stdbool.h>
#include <stddef.h>

#include "agent_transport.h"
#include "base/str.h"
#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

struct EditorState;

/** @brief Binds this instance's socket (`<agent socket dir>/<pid>.sock`) and starts its accept thread; a bind failure just leaves the feature unavailable. */
void agent_rpc_start(void);
/** @brief Closes the listener, joins every connection's reader thread, and unlinks the socket file. */
void agent_rpc_stop(void);
/** @brief Dispatches every connected agent's pending requests against `editor`, sends the responses, then pushes event.* notifications; call once per frame. */
void agent_rpc_poll_once(struct EditorState *editor);
/** @brief The bound socket's absolute path into `out`, or "" if the socket isn't up. */
void agent_rpc_socket_path(Str *out);

/**
 * @brief agent_server_poll_once's dispatcher (`ctx` is the EditorState): runs
 * one request -- the CAD/FEM kernel's table, the built-in methods, then a
 * registered ui.* method. False with a JSON-RPC error code and message.
 */
bool agent_rpc_dispatch(void *ctx, AgentConn *conn, StrView method, const JsonValue *params, JsonValue *result,
                        int *error_code, Str *error_message);
/** @brief agent_server_poll_once's after-hook: the event.* notifications for what changed since the last poll. */
void agent_rpc_flush_events(void *ctx, AgentConn *const *conns, size_t count);

#ifdef __cplusplus
}  // extern "C"
#endif

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// main.cpp (Start/Stop/PollOnce/RegisterUiMethod), editor.cpp
// (SocketPath) and editor_collab.cpp (AgentParticipants).
#ifdef __cplusplus
#include <exception>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

class Editor;

namespace mep::agent {

// A "ui.*" automation method's handler: takes the request's params,
// returns the JSON-RPC result (a thrown std::exception becomes the error).
using UiMethodHandler = std::function<Json(const Json &params)>;

// One connected agent's identity + its own independent virtual cursor
// (COLLAB_CURSORS_PLAN.md). `status` is "" (never reported) | "idle" |
// "thinking" | "writing" | "awaiting_input" | "done"; `terminal_buffer_id`
// is the `:terminal` buffer the agent said it runs inside, or -1.
struct AgentParticipant {
    std::string id;
    std::string name;
    int buffer_id = -1;
    int row = 0, col = 0;
    bool has_location = false;
    std::string status;
    int terminal_buffer_id = -1;
};

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)

namespace shim_detail {
// The editor methods behind a dispatch are still partly C++ (through
// editor_bridge.h), and HEAD answered an exception from one -- a
// std::stoi in a :command, say -- with a -32000 error carrying what().
// This keeps that until those methods are C.
inline bool DispatchCatching(void *ctx, AgentConn *conn, StrView method, const JsonValue *params, JsonValue *result,
                             int *error_code, Str *error_message) {
    try {
        return agent_rpc_dispatch(ctx, conn, method, params, result, error_code, error_message);
    } catch (const std::exception &ex) {
        json_set_null(result);
        *error_code = -32000;
        str_set(error_message, sv_from_cstr(ex.what()));
    }
    return false;
}
struct UiHandlerBox {
    UiMethodHandler handler;
};
inline bool CallUiHandler(void *ctx, const JsonValue *params, JsonValue *result, Str *error) {
    try {
        static_cast<UiHandlerBox *>(ctx)->handler(Json::FromC(*params)).FillC(result);
        return true;
    } catch (const std::exception &ex) {
        str_set(error, sv_from_cstr(ex.what()));
    }
    return false;
}
inline void FreeUiHandler(void *ctx) { delete static_cast<UiHandlerBox *>(ctx); }
}  // namespace shim_detail

inline void Start() { agent_rpc_start(); }
inline void Stop() { agent_rpc_stop(); }
template <class E>
inline void PollOnce(E &editor) {
    agent_server_poll_once(shim_detail::DispatchCatching, agent_rpc_flush_events, static_cast<EditorState *>(&editor));
}
inline std::string SocketPath() {
    Str path = STR_INIT;
    agent_rpc_socket_path(&path);
    return mepc::take_std(path);
}
inline std::vector<AgentParticipant> AgentParticipants() {
    AgentParticipantList list = {nullptr, 0, 0};
    agent_server_participants(&list);
    std::vector<AgentParticipant> result;
    result.reserve(list.len);
    for (size_t i = 0; i < list.len; i++) {
        const AgentParticipantInfo &c = list.items[i];
        AgentParticipant p;
        p.id = mepc::to_std(c.id);
        p.name = mepc::to_std(c.name);
        p.buffer_id = c.buffer_id;
        p.row = c.row;
        p.col = c.col;
        p.has_location = c.has_location;
        p.status = mepc::to_std(c.status);
        p.terminal_buffer_id = c.terminal_buffer_id;
        result.push_back(std::move(p));
    }
    agent_participant_list_free(&list);
    return result;
}
// Registers a handler for a "ui.*" automation RPC method that dispatch
// falls through to when no built-in method matches its name. These need
// the platform/renderer layer, so main.cpp registers them at startup;
// re-registering a name replaces the previous handler.
inline void RegisterUiMethod(const std::string &name, UiMethodHandler handler) {
    agent_ui_method_register(mepc::sv(name), AgentUiMethod{shim_detail::CallUiHandler,
                                                           new shim_detail::UiHandlerBox{std::move(handler)},
                                                           shim_detail::FreeUiHandler});
}

#else

inline void Start() {}
inline void Stop() {}
inline void PollOnce(Editor &) {}
inline std::string SocketPath() { return ""; }
inline std::vector<AgentParticipant> AgentParticipants() { return {}; }
inline void RegisterUiMethod(const std::string &, UiMethodHandler) {}

#endif

}  // namespace mep::agent

#endif  // __cplusplus

#endif  // MEP_AGENT_RPC_H
