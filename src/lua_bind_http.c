// mep.http_get and the static file servers (mep.http_serve/http_stop/
// http_servers) over http_client.h and http_server.h.

#include "lua_bind_http.h"

#include "base/array.h"
#include "base/fs.h"
#include "http_client.h"
#include "http_server.h"

#include "lauxlib.h"
#include "lua.h"

#include <stdlib.h>
#include <string.h>

static void set_lstring(lua_State *L, const char *field, const Str *s) {
    lua_pushlstring(L, str_cstr(s), s->len);
    lua_setfield(L, -2, field);
}

// --- The browser pane's networking surface ---------------------------------
// mep.http_get(url [, timeout_ms]) -> {ok=, status=, status_text=, url=,
// content_type=, body=, error=}: a blocking GET (http_client.h). What
// :Browse uses to load a page from a URL -- plain sockets for http://
// (so a page served from localhost needs nothing but mep), curl for
// https://. `ok` is "a response arrived", whatever its status.
/**
 * @brief Implements mep.http_get(url, timeout_ms): performs a blocking HTTP GET.
 * @param L Lua state; arg 1 the URL, optional arg 2 the timeout in milliseconds (default 10000).
 * @return Number of values pushed (1: the response table).
 */
int l_http_get(lua_State *L) {
    const char *url = luaL_checkstring(L, 1);
    const int timeout_ms = (int)luaL_optinteger(L, 2, 10000);
    HttpReply response;
    http_reply_init(&response);
    http_get(url, timeout_ms, &response);
    Str content_type = STR_INIT;
    http_reply_content_type(&response, &content_type);
    lua_createtable(L, 0, 7);
    lua_pushboolean(L, response.ok);
    lua_setfield(L, -2, "ok");
    lua_pushinteger(L, response.status);
    lua_setfield(L, -2, "status");
    set_lstring(L, "status_text", &response.status_text);
    set_lstring(L, "url", &response.url);
    set_lstring(L, "content_type", &content_type);
    set_lstring(L, "body", &response.body);
    set_lstring(L, "error", &response.error);
    str_free(&content_type);
    http_reply_free(&response);
    return 1;
}

// The running static servers, in start order. A server's root is captured
// when it starts. They live until mep.http_stop or exit, whatever
// buffer/workspace is active -- they serve files, they don't belong to a pane.
typedef struct LuaHttpServer {
    HttpServer *server;
    Str root;
} LuaHttpServer;

static ARRAY(LuaHttpServer) servers;

static void free_server(LuaHttpServer *s) {
    http_server_free(s->server);
    str_free(&s->root);
}

static void free_all_servers(void) {
    for (size_t i = 0; i < servers.len; i++) free_server(&servers.items[i]);
    array_free(&servers);
}

// mep.http_serve(dir [, port]) -> port | nil, err: serves `dir` on
// 127.0.0.1 (http_server.h). Port 0/omitted lets the OS pick a free one;
// asking again for a directory that is already being served returns that
// server's port instead of starting a second one.
/**
 * @brief Implements mep.http_serve(dir, port): starts an in-process static file server on 127.0.0.1.
 * @param L Lua state; arg 1 the directory, optional arg 2 the port (0 = any free port).
 * @return Number of values pushed (1: the bound port; or 2: nil and an error message).
 */
int l_http_serve(lua_State *L) {
    const char *dir = luaL_checkstring(L, 1);
    const int port = (int)luaL_optinteger(L, 2, 0);
    Str canonical = STR_INIT;
    if (!fs_weakly_canonical(dir, &canonical)) str_clear(&canonical);
    for (size_t i = 0; i < servers.len; i++) {
        const LuaHttpServer *s = &servers.items[i];
        if (http_server_running(s->server) && s->root.len == canonical.len &&
            memcmp(str_cstr(&s->root), str_cstr(&canonical), canonical.len) == 0 &&
            (port == 0 || port == http_server_port(s->server))) {
            str_free(&canonical);
            lua_pushinteger(L, http_server_port(s->server));
            return 1;
        }
    }
    str_free(&canonical);
    LuaHttpServer entry = {http_server_new(), STR_INIT};
    Str error = STR_INIT;
    const bool ok = http_server_start(entry.server, dir, port, &error);
    entry.root = str_from_cstr(http_server_root(entry.server));
    if (!ok) {
        lua_pushnil(L);
        lua_pushlstring(L, str_cstr(&error), error.len);
        str_free(&error);
        free_server(&entry);
        return 2;
    }
    str_free(&error);
    lua_pushinteger(L, http_server_port(entry.server));
    // The C++ registry this replaces was a function-local static whose
    // destructor freed every server at exit; this keeps that.
    static bool registered;
    if (!registered) registered = atexit(free_all_servers) == 0;
    array_push(&servers, entry);
    return 1;
}

/**
 * @brief Implements mep.http_stop(port): stops the server on `port`, or every server when omitted/0.
 * @param L Lua state; optional arg 1 the port.
 * @return Number of values pushed (1: how many servers were stopped).
 */
int l_http_stop(lua_State *L) {
    const int port = (int)luaL_optinteger(L, 1, 0);
    int stopped = 0;
    size_t kept = 0;
    for (size_t i = 0; i < servers.len; i++) {
        LuaHttpServer *s = &servers.items[i];
        if (port == 0 || http_server_port(s->server) == port) {
            http_server_stop(s->server);
            free_server(s);
            stopped++;
        } else {
            servers.items[kept++] = *s;
        }
    }
    servers.len = kept;
    lua_pushinteger(L, stopped);
    return 1;
}

/**
 * @brief Implements mep.http_servers(): lists the running static servers.
 * @param L Lua state.
 * @return Number of values pushed (1: array of {port=, root=, requests=}).
 */
int l_http_servers(lua_State *L) {
    lua_createtable(L, (int)servers.len, 0);
    int index = 1;
    for (size_t i = 0; i < servers.len; i++) {
        const LuaHttpServer *s = &servers.items[i];
        if (!http_server_running(s->server)) continue;
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, http_server_port(s->server));
        lua_setfield(L, -2, "port");
        set_lstring(L, "root", &s->root);
        lua_pushinteger(L, (lua_Integer)http_server_request_count(s->server));
        lua_setfield(L, -2, "requests");
        lua_rawseti(L, -2, index++);
    }
    return 1;
}
