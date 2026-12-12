#include "rpc_framing.h"

#include <stdlib.h>

// A real Content-Length header is a couple dozen bytes; a real message
// body is a small JSON-RPC call, not a bulk payload. Both caps are generous
// headroom over any legitimate use of this wire format, and exist only to
// bound how much unparseable/malicious input is buffered before giving up
// rather than growing the buffer without limit.
#define MAX_HEADER_BYTES ((size_t)8 * 1024)
#define MAX_BODY_BYTES ((size_t)64 * 1024 * 1024)

RpcFrameStatus rpc_next_frame(StrView buffer, size_t *consumed, StrView *body) {
    const size_t header_end = sv_find(buffer, SV_LIT("\r\n\r\n"), 0);
    if (header_end == SV_NPOS) {
        // Waiting for more, unless it has gone on far too long.
        return buffer.len <= MAX_HEADER_BYTES ? RPC_FRAME_NEED_MORE : RPC_FRAME_ERROR;
    }
    long expected_len = -1;
    size_t pos = 0;
    while (pos < header_end) {
        size_t eol = sv_find(buffer, SV_LIT("\r\n"), pos);
        if (eol == SV_NPOS || eol > header_end) eol = header_end;
        if (sv_starts_with(sv_tail(buffer, pos), SV_LIT("Content-Length:"))) {
            // atoi's rules: leading blanks, a sign, then digits up to the
            // first non-digit (the \r ending the line).
            size_t i = pos + 15;
            while (i < header_end && (buffer.ptr[i] == ' ' || buffer.ptr[i] == '\t')) i++;
            bool neg = false;
            if (i < header_end && (buffer.ptr[i] == '+' || buffer.ptr[i] == '-')) neg = buffer.ptr[i++] == '-';
            long v = 0;
            while (i < header_end && buffer.ptr[i] >= '0' && buffer.ptr[i] <= '9' && v <= (long)MAX_BODY_BYTES)
                v = v * 10 + (buffer.ptr[i++] - '0');
            expected_len = neg ? -v : v;
        }
        pos = eol + 2;
    }
    if (expected_len < 0 || (size_t)expected_len > MAX_BODY_BYTES) return RPC_FRAME_ERROR;  // malformed or implausible
    const size_t body_start = header_end + 4;
    if (buffer.len < body_start + (size_t)expected_len) return RPC_FRAME_NEED_MORE;  // body incomplete
    *body = sv_sub(buffer, body_start, (size_t)expected_len);
    *consumed = body_start + (size_t)expected_len;
    return RPC_FRAME_READY;
}

bool rpc_pump_frames(Str *buffer, RpcMessageFn on_message, void *ctx) {
    for (;;) {
        size_t consumed = 0;
        StrView body;
        const RpcFrameStatus status = rpc_next_frame(str_view(buffer), &consumed, &body);
        if (status == RPC_FRAME_ERROR) return false;
        if (status == RPC_FRAME_NEED_MORE) return true;
        Str message = str_from(body);
        str_erase(buffer, 0, consumed);
        on_message(ctx, str_view(&message));
        str_free(&message);
    }
}

void rpc_frame_message(Str *out, StrView body) {
    str_appendf(out, "Content-Length: %zu\r\n\r\n", body.len);
    str_append(out, body);
}
