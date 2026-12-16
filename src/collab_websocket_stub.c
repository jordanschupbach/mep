// A no-network stand-in for collab_websocket.c, compiled in place of it
// when the build has no OpenSSL to link against.
//
// Why this exists rather than an #ifdef inside collab_websocket.c: the
// real file's dependency is unconditional -- OpenSSL supplies the SHA-1
// the RFC 6455 upgrade handshake is defined in terms of, and the TLS for
// wss:// on top of that -- so there is no subset of it that builds
// without the library. Swapping the whole translation unit keeps that
// file free of a second, untestable configuration.
//
// Why a stub rather than dropping collaboration from the link: editor_collab.c
// creates a collab session unconditionally (one call site, in the
// :collab command's handler), so the session has to exist, and
// collab_session is written against this API. Every entry point here
// therefore fails the way a refused connection already does -- a path the
// session handles, because an unreachable or wrong relay URL has always
// been able to produce it. The user-visible result of running :collab is
// the same error the command already shows when the relay is down.
//
// The one honest gap: the message reports the ordinary failure rather
// than "this build has no WebSocket support". Making it say so would mean
// adding a distinguishable error path to the collab UI, which is more
// surface than a configuration this temporary should claim. See the
// Windows section of README.org for what enabling the real thing takes
// (an OpenSSL install, nothing in this tree).

#include "collab_websocket.h"

#include <string.h>

static void unsupported(Str *error) {
    if (error) str_set(error, SV_LIT("WebSocket support is not compiled into this build"));
}

void websock_init(WebSock *ws, int fd) {
    ws->fd = fd;
    ws->ssl = NULL;
    ws->ssl_ctx = NULL;
    ws->peer_frames_masked = true;
    ws->receive_buffer = (Str)STR_INIT;
}

// Nothing is ever opened, so there is never a descriptor or TLS object to
// release -- but the invariant websock_valid reports still has to hold.
void websock_close(WebSock *ws) {
    ws->fd = -1;
    ws->ssl = NULL;
    ws->ssl_ctx = NULL;
    str_clear(&ws->receive_buffer);
}

void websock_free(WebSock *ws) {
    websock_close(ws);
    str_free(&ws->receive_buffer);
}

bool websock_accept(WebSock *ws, Str *request_path, Str *error) {
    (void)ws;
    (void)request_path;
    unsupported(error);
    return false;
}

bool websock_connect(WebSock *out, const char *url, Str *error) {
    (void)url;
    websock_free(out);
    websock_init(out, -1);
    unsupported(error);
    return false;
}

bool websock_receive_text(WebSock *ws, Str *text, Str *error) {
    (void)ws;
    if (text) str_clear(text);
    unsupported(error);
    return false;
}

bool websock_send_text(WebSock *ws, StrView text) {
    (void)ws;
    (void)text;
    return false;
}

bool websock_send_close(WebSock *ws, uint16_t code, StrView reason) {
    (void)ws;
    (void)code;
    (void)reason;
    return false;
}

// Pure string handling with no transport involved, so this one is the
// real implementation rather than a stub -- the same code as
// collab_websocket.c's, so a caller cannot tell the two builds apart here.

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void collab_query_value(StrView path, StrView key, Str *out) {
    str_clear(out);
    const size_t question = sv_find_char(path, '?', 0);
    if (question == SV_NPOS) return;
    const StrView query = sv_tail(path, question + 1);
    size_t pos = 0;
    while (pos <= query.len) {
        const size_t amp = sv_find_char(query, '&', pos);
        const StrView item = sv_make(query.ptr + pos, (amp == SV_NPOS ? query.len : amp) - pos);
        const size_t equals = sv_find_char(item, '=', 0);
        if (equals != SV_NPOS && sv_eq(sv_make(item.ptr, equals), key)) {
            for (size_t i = equals + 1; i < item.len; ++i) {
                if (item.ptr[i] == '+') {
                    str_push(out, ' ');
                } else if (item.ptr[i] == '%' && i + 2 < item.len) {
                    const int a = hex_digit(item.ptr[i + 1]), b = hex_digit(item.ptr[i + 2]);
                    if (a < 0 || b < 0) {
                        str_clear(out);
                        return;
                    }
                    str_push(out, (char)((a << 4) | b));
                    i += 2;
                } else {
                    str_push(out, item.ptr[i]);
                }
            }
            return;
        }
        if (amp == SV_NPOS) break;
        pos = amp + 1;
    }
}
