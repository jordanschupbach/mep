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

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <map>
#include <string>

#include "base/cxx_shim.h"

struct HttpResponse {
    bool ok = false;
    int status = 0;
    std::string status_text;
    std::string url;
    std::map<std::string, std::string> headers;  // names lower-cased
    std::string body;
    std::string error;
    std::string ContentType() const {
        auto it = headers.find("content-type");
        if (it == headers.end()) return "";
        HttpReply r;
        http_reply_init(&r);
        *static_cast<Str *>(strmap_put(&r.headers, SV_LIT("content-type"), nullptr)) = str_from(mepc::sv(it->second));
        Str t = STR_INIT;
        http_reply_content_type(&r, &t);
        http_reply_free(&r);
        return mepc::take_std(t);
    }
};

inline HttpResponse HttpGet(const std::string &url, int timeout_ms = 10000) {
    HttpReply r;
    http_reply_init(&r);
    http_get(url.c_str(), timeout_ms, &r);
    HttpResponse out;
    out.ok = r.ok;
    out.status = r.status;
    out.status_text = mepc::to_std(r.status_text);
    out.url = mepc::to_std(r.url);
    for (size_t i = 0; i < strmap_len(&r.headers); i++)
        out.headers[mepc::to_std(strmap_key_at(&r.headers, i))] =
            mepc::to_std(*static_cast<const Str *>(strmap_value_at(&r.headers, i)));
    out.body = mepc::take_std(r.body);
    out.error = mepc::to_std(r.error);
    http_reply_free(&r);
    return out;
}
#endif

#endif  // MEP_HTTP_CLIENT_H
