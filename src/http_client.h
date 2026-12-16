#ifndef MEP_HTTP_CLIENT_H
#define MEP_HTTP_CLIENT_H

// The browser pane's blocking HTTP GET. `http://` goes over a plain POSIX
// socket (HTTP/1.1, `Connection: close`, Content-Length or chunked bodies,
// a handful of redirects) -- everything a page served from localhost
// needs, with no external tool in the loop. `https://` is handed to a
// `curl` subprocess (spawned directly, never through a shell), in line
// with WEBKIT_PARITY_PLAN.md's decision not to grow an in-house TLS stack.
//
// Blocking is deliberate: the pane already parses, styles and runs a
// page's scripts synchronously when it opens, and a page's subresources
// (stylesheets, scripts in document order) must be in hand before its
// scripts run. Localhost answers in well under a millisecond; a remote
// host is bounded by `timeout_ms`.
//
// Not supported on the wasm build (no sockets in a browser sandbox): every
// request fails with an error message there.

#include <stdbool.h>

#include "base/map.h"
#include "base/str.h"

typedef struct HttpReply {
    bool ok;          // a response was received (any status); false = transport failure
    int status;       // HTTP status code
    Str status_text;
    Str url;          // final URL after redirects
    StrMap headers;   // name (lower-cased) -> Str value
    Str body;
    Str error;        // why `ok` is false
} HttpReply;

void http_reply_init(HttpReply *r);
void http_reply_free(HttpReply *r);
/** @brief The header's value, or NULL. `name` must be lower-case. */
const Str *http_reply_header(const HttpReply *r, StrView name);
/** @brief The Content-Type's media type, lower-cased, without parameters; "" when absent. */
void http_reply_content_type(const HttpReply *r, Str *out);
/**
 * @brief GET `url` (http or https), following up to five redirects, within `timeout_ms`.
 * @param out Replaced with the outcome (see HttpReply.ok / .error).
 */
void http_get(const char *url, int timeout_ms, HttpReply *out);

#endif  // MEP_HTTP_CLIENT_H
