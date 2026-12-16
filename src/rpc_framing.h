#ifndef MEP_RPC_FRAMING_H
#define MEP_RPC_FRAMING_H

// rpc_pump_frames consumes as many complete Content-Length-framed messages
// ("Content-Length: N\r\n\r\n" followed by N raw bytes -- JSON-RPC 2.0's
// own wire framing, byte-count- rather than line-delimited so a JSON body
// with no trailing newline can't get concatenated with the next message)
// as `buffer` currently holds, invoking `on_message` with each message
// body in arrival order and erasing consumed bytes from `buffer` as it
// goes. Any trailing partial message is left in `buffer` for a later call
// (after more bytes have been appended) to complete -- callers don't need
// to track an `expected_len` of their own across calls, since an
// incomplete message's header bytes are left untouched and simply
// re-scanned (cheap: a `Content-Length:` line is a couple dozen bytes)
// the next time this runs.
//
// Returns false on an unrecoverable framing violation (no Content-Length
// header where a blank-line-terminated header block was expected, or a
// header/body big enough to smell like a stuck/hostile peer rather than a
// real message -- see the size caps below): once a byte-count-framed
// stream loses sync with the sender there is no general way to
// resynchronize with the *next* message's boundary (unlike a line-
// oriented protocol, there's no delimiter to resync on), so the right
// move is for the caller to drop the connection, not keep parsing
// garbage. Returns true otherwise, including "no complete message yet,
// still waiting for more bytes" -- that's normal, not an error.
//
// New consumers of a Content-Length-framed JSON-RPC stream (src/
// agent_transport.c's agent-control socket, which -- unlike the LSP client
// below -- talks to an arbitrary external process rather than one of a
// handful of vetted language-server binaries, so it can't assume a
// well-behaved peer) should use this rather than hand-rolling the header-
// parsing loop a second time. lua_bind_lsp.c's own LSP-client copy
// (PumpLspBuffer/LspClientState) predates this extraction and is left
// as-is rather than migrated, to avoid touching a working, recently-
// stabilized code path without its own test coverage.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

typedef enum RpcFrameStatus {
    RPC_FRAME_NEED_MORE = 0,  // no complete message yet: wait for more bytes
    RPC_FRAME_READY = 1,      // *body is a whole message; drop *consumed bytes
    RPC_FRAME_ERROR = -1,     // framing lost: drop the connection
} RpcFrameStatus;

/**
 * @brief Looks for one complete message at the start of `buffer`. On
 * RPC_FRAME_READY, `*body` views the message body inside `buffer` and
 * `*consumed` is how many bytes (header and body) it occupies.
 */
RpcFrameStatus rpc_next_frame(StrView buffer, size_t *consumed, StrView *body);

typedef void (*RpcMessageFn)(void *ctx, StrView body);

/**
 * @brief Consumes every complete message `buffer` holds, in arrival order,
 * erasing each from `buffer` before calling on_message(ctx, body) with a
 * copy of its body. False on an unrecoverable framing violation (the
 * caller should drop the connection); true otherwise, including "no
 * complete message yet".
 */
bool rpc_pump_frames(Str *buffer, RpcMessageFn on_message, void *ctx);

/** @brief Appends `body` framed with its "Content-Length: N\r\n\r\n" header to `out`. */
void rpc_frame_message(Str *out, StrView body);

#endif  // MEP_RPC_FRAMING_H
