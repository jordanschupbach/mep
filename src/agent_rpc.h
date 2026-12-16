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

#endif  // MEP_AGENT_RPC_H
