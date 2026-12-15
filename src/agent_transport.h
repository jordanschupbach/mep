#ifndef MEP_AGENT_TRANSPORT_H
#define MEP_AGENT_TRANSPORT_H

// The agent-control socket's transport and method registry (agent_rpc.h is
// the C++ face): a per-instance Unix socket, an accept thread, one reader
// thread per connection framing Content-Length messages into a queue of
// parsed requests, a non-blocking outbound queue per connection, and the
// "ui.*" method registry. What a request *does* is the dispatcher's
// business (agent_rpc.cpp's editor methods, handed in to
// agent_server_poll_once); this file never touches the editor.
//
// Threading: the accept and reader threads only ever parse bytes into a
// connection's `pending` queue (under its mutex) and append connections
// (under the server mutex). Everything else -- dispatch, sends, the
// participant fields -- is main-thread only.
//
// Native only: on wasm and Windows these are stubs (no socket).

#include <stdbool.h>
#include <stddef.h>

#include "base/closure.h"
#include "base/str.h"
#include "base/thread.h"
#include "editor_layout_state.h"
#include "json.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
#define MEP_AGENT_FIELD(cxx, c) cxx
#else
#define MEP_AGENT_FIELD(cxx, c) c
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Unsent backlog past which queued notifications are shed, and past which
// undroppable responses close the connection.
#define AGENT_OUTBOX_SOFT_BYTES ((size_t)256 * 1024)
#define AGENT_OUTBOX_HARD_BYTES ((size_t)8 * 1024 * 1024)

// One complete framed message waiting to be written.
typedef struct AgentOutbound {
    Str bytes;
    bool droppable;  // an event.* notification (no "id"), not a response
} AgentOutbound;

typedef struct AgentOutbox {
    AgentOutbound *items;
    size_t len, cap;
    size_t head;  // items[head..len) are queued
} AgentOutbox;

typedef struct AgentRequestQueue {
    JsonValue *items;
    size_t len, cap;
} AgentRequestQueue;

// One connected client.
typedef struct AgentConn {
    int fd;
    Thread reader;
    AtomicInt closed;  // set by either side; the main thread prunes closed connections
    Str read_buffer;   // reader thread only
    Mutex mutex;       // guards `pending`
    AgentRequestQueue pending;

    // --- Participant identity + independent cursor (COLLAB_CURSORS_PLAN.md);
    // main thread only (the dispatcher's).
    MEP_AGENT_FIELD(mep_cxx::StrField, Str) participant_id;  // "agent-N", assigned at accept
    MEP_AGENT_FIELD(mep_cxx::StrField, Str) display_name;    // "AI Agent" until session.identify names it
    // -1 = not yet positioned; seeded on first use (see agent_rpc.cpp's
    // EnsureConnCursorInitialized), independent of the human's cursor after.
    int cursor_buffer_id;
    CursorPos cursor;
    // "" (no badge), "writing" (set by buffer edits), or whatever
    // session.setStatus last said.
    MEP_AGENT_FIELD(mep_cxx::StrField, Str) status;
    // The terminal buffer this agent runs in (session.identify), or -1.
    int terminal_buffer_id;

    // --- Outbound queue (main thread only). Writes never block: send() is
    // MSG_DONTWAIT, and whatever the kernel won't take now waits here for a
    // later frame. A notification is droppable once the backlog passes
    // AGENT_OUTBOX_SOFT_BYTES (never a partly written one: that would break
    // the framing); responses never are, and past AGENT_OUTBOX_HARD_BYTES
    // of them the connection is closed.
    AgentOutbox outbox;
    size_t outbox_bytes;         // sum of every queued entry's size
    size_t outbox_front_offset;  // bytes of the front entry already written
    size_t dropped_events;       // diagnostics only
} AgentConn;

/** @brief Queues `message` (framed) and writes as much of the backlog as the socket takes now; false once the peer is gone. */
bool agent_conn_send(AgentConn *conn, const JsonValue *message);
/** @brief Non-blocking drain of the outbound queue; false once a hard send error closed the connection. */
bool agent_conn_flush(AgentConn *conn);
bool agent_conn_is_closed(const AgentConn *conn);

// Runs one request against the editor. Returns true with `*result` filled,
// or false with `*error_code`/`*error_message` (a JSON-RPC error).
typedef bool (*AgentDispatchFn)(void *ctx, AgentConn *conn, StrView method, const JsonValue *params, JsonValue *result,
                                int *error_code, Str *error_message);
// Called once per poll after the requests ran, with every live connection.
typedef void (*AgentAfterPollFn)(void *ctx, AgentConn *const *conns, size_t count);

/** @brief Binds this instance's agent socket (<data dir>/agent-sockets/<pid>.sock) and starts accepting. */
void agent_server_start(void);
/** @brief Stops accepting, closes every connection, unlinks the socket. */
void agent_server_stop(void);
/** @brief Dispatches every connection's queued requests and sends the replies; then `after` (may be NULL); then drops closed connections. Call once per frame. */
void agent_server_poll_once(AgentDispatchFn dispatch, AgentAfterPollFn after, void *ctx);
/** @brief The bound socket's path ("" before start or after a failed bind). */
void agent_server_socket_path(Str *out);

typedef struct AgentParticipantInfo {
    Str id, name;
    int buffer_id;
    int row, col;
    bool has_location;
    Str status;
    int terminal_buffer_id;
} AgentParticipantInfo;

typedef struct AgentParticipantList {
    AgentParticipantInfo *items;
    size_t len, cap;
} AgentParticipantList;

/** @brief Appends every connected agent's identity, cursor and status. */
void agent_server_participants(AgentParticipantList *out);
void agent_participant_list_free(AgentParticipantList *list);

// --- "ui.*" methods (screenshot, synthetic input) the UI registers ---------
// Returns true with `*result` set, or false with `*error` (an -32000 error).
typedef bool (*AgentUiMethodFn)(void *ctx, const JsonValue *params, JsonValue *result, Str *error);
typedef struct AgentUiMethod {
    AgentUiMethodFn fn;
    void *ctx;
    ClosureFreeFn ctx_free;  // may be NULL
} AgentUiMethod;

/** @brief Registers (or replaces, freeing the old ctx) the handler for `name`. */
void agent_ui_method_register(StrView name, AgentUiMethod method);
/** @brief The handler registered for `name`, or NULL. */
const AgentUiMethod *agent_ui_method_find(StrView name);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // MEP_AGENT_TRANSPORT_H
