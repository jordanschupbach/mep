#ifndef MEP_HTTP_SERVER_H
#define MEP_HTTP_SERVER_H

// A minimal static-file HTTP server the editor can host in-process, so a
// web project can be served to http://localhost and opened in the browser
// pane (or any other browser) without leaving mep: `:Serve [dir] [port]`.
//
// Scope, deliberately small: GET and HEAD only, HTTP/1.1 with
// `Connection: close`, one request per connection. A request path is
// percent-decoded, resolved under the root and refused (403) if it would
// escape it; a directory serves its index.html, or a plain listing when it
// has none. Content types come from the file suffix. Responses are
// `Cache-Control: no-store`, since the point is to look at files that are
// being edited.
//
// It binds 127.0.0.1 only -- this is a development convenience, not a
// network service -- and runs its accept loop on a background thread,
// handling each connection on a short-lived detached worker; nothing here
// touches editor or Lua state, so no synchronisation with the UI thread is
// needed beyond http_server_stop.
//
// Not available on the wasm/emscripten build or Windows (no POSIX
// sockets): http_server_start returns false with an error there.

#include <stdbool.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct HttpServer HttpServer;

HttpServer *http_server_new(void);
/** @brief Stops (see http_server_stop) and releases. */
void http_server_free(HttpServer *s);
/**
 * @brief Serves `root` on 127.0.0.1:`port` (0 picks a free port; see http_server_port), restarting if running.
 * @return False with `*error` set when `root` is not a directory or the port cannot be bound.
 */
bool http_server_start(HttpServer *s, const char *root, int port, Str *error);
/** @brief Stops accepting and joins the accept loop (connections already handed to workers finish on their own). */
void http_server_stop(HttpServer *s);
/** @brief The bound port; 0 when stopped. */
int http_server_port(const HttpServer *s);
/** @brief The canonical root being served. */
const char *http_server_root(const HttpServer *s);
bool http_server_running(const HttpServer *s);
/** @brief Connections accepted so far. */
long http_server_request_count(const HttpServer *s);

/** @brief The Content-Type the server sends for a file, by its (case-insensitive) suffix. */
const char *http_content_type_for_path(StrView path);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>

#include "base/cxx_shim.h"

class HttpStaticServer {
public:
    HttpStaticServer() : s_(http_server_new()) {}
    ~HttpStaticServer() { http_server_free(s_); }
    HttpStaticServer(const HttpStaticServer &) = delete;
    HttpStaticServer &operator=(const HttpStaticServer &) = delete;
    bool Start(const std::string &root, int port, std::string *error) {
        Str e = STR_INIT;
        const bool ok = http_server_start(s_, root.c_str(), port, &e);
        if (!ok && error) *error = mepc::to_std(e);
        str_free(&e);
        root_ = http_server_root(s_);
        return ok;
    }
    void Stop() { http_server_stop(s_); }
    int Port() const { return http_server_port(s_); }
    const std::string &Root() const { return root_; }
    bool Running() const { return http_server_running(s_); }
    long RequestCount() const { return http_server_request_count(s_); }

private:
    HttpServer *s_;
    std::string root_;
};

inline std::string HttpContentTypeForPath(const std::string &path) { return http_content_type_for_path(mepc::sv(path)); }
#endif

#endif  // MEP_HTTP_SERVER_H
