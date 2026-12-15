#ifndef MEP_AGENT_RPC_TEST_HARNESS_H
#define MEP_AGENT_RPC_TEST_HARNESS_H

// The bits every "spawn a real mep and drive its agent socket" test needs:
// connecting to the Unix socket, one Content-Length-framed JSON-RPC round
// trip, and a CHECK that survives a Release build.
//
// Extracted from agent_rpc_test.cpp when the sketcher (plans/
// CAD_FEM_PLAN.md Part D.5) needed the same harness. Kept as one unit
// rather than copied, so that the NDEBUG trap documented below is fixed
// in one place if it is ever got wrong again: plain assert() compiles to
// nothing under NDEBUG, and a live test that silently checks nothing in a
// Release build is worse than none.
//
// C (C_MIGRATION_PLAN.md Stage 10): the bodies live in
// agent_rpc_test_harness.c, which each live-test executable compiles in.
// Besides the transport, it carries the few JSON helpers the tests share
// (tjson_*): lenient getters with the C++ Json's fallbacks (a missing key
// or a wrong type reads as the fallback, never as an error) and builders
// for request parameters.

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include "base/str.h"
#include "json.h"

#ifdef __cplusplus
#define MEP_AGENT_TEST_NORETURN [[noreturn]]
extern "C" {
#else
#define MEP_AGENT_TEST_NORETURN _Noreturn
#endif

/**
 * @brief Prints "CHECK FAILED: <expr> at <file>:<line>" (and, when the
 * formatted context is not empty, a "  context: ..." line) to stderr and
 * aborts. Always active regardless of NDEBUG.
 */
MEP_AGENT_TEST_NORETURN void agent_test_check_failed(const char *expr, const char *file, int line, const char *fmt,
                                                     ...) MEP_PRINTF(4, 5);

/** @brief Connects one Unix-domain stream socket to `path`: its fd, or -1. */
int agent_test_connect_once(const char *path);

/**
 * @brief Sends one framed JSON-RPC request ({"jsonrpc","id","method","params"})
 * on `fd` and blocks for the response with the same id, skipping any
 * event.* notifications (no "id") that arrive first -- each is appended to
 * the `events_out` array when that is not NULL. A response with another id,
 * a parse failure, EOF or a framing violation fails a CHECK. `read_buf` is
 * the connection's not-yet-framed bytes, kept across calls. `*response` is
 * replaced (it must be initialised).
 */
void agent_test_call(int fd, int id, const char *method, const JsonValue *params, Str *read_buf, JsonValue *events_out,
                     JsonValue *response);

/**
 * @brief Collects every notification that arrives within `timeout_ms` of
 * the previous one into the `events_out` array (see agent_rpc_test.cpp for
 * why responses and their events need not share a read). A message with an
 * "id" here fails a CHECK.
 */
void agent_test_drain_events(int fd, Str *read_buf, JsonValue *events_out, int timeout_ms);

/** @brief persist_agent_socket_dir()/<pid>.sock: where a mep spawned with this process's environment listens. */
Str agent_test_socket_path(pid_t pid);

/**
 * @brief Up to `attempts` tries, 100 ms apart, to connect to `path` once it
 * exists: the fd, or -1.
 */
int agent_test_wait_connect(const char *path, int attempts);

void agent_test_sleep_ms(int ms);
/** @brief A monotonic clock, in seconds. */
double agent_test_now(void);
/** @brief Writes `text` to `path` (binary). False if it cannot be opened. */
bool agent_test_write_file(const char *path, const char *text);

// --- JSON helpers -----------------------------------------------------------

/** @brief The member `key` of an object, or a shared null when absent / not an object. Never NULL. */
const JsonValue *tjson_get(const JsonValue *v, const char *key);
/** @brief Element `i` of an array, or a shared null. Never NULL. */
const JsonValue *tjson_at(const JsonValue *v, size_t i);
bool tjson_has(const JsonValue *v, const char *key);
/** @brief Elements of an array (0 for anything else, objects included). */
size_t tjson_len(const JsonValue *v);
/** @brief The number truncated to int, or `fallback` if not a number. */
int tjson_int(const JsonValue *v, int fallback);
double tjson_num(const JsonValue *v, double fallback);
bool tjson_bool(const JsonValue *v, bool fallback);
/** @brief The string's text, or `fallback` if not a string. */
const char *tjson_str(const JsonValue *v, const char *fallback);
/** @brief A malloc'd copy of `v` as compact JSON text. */
char *tjson_dump(const JsonValue *v);
/** @brief Moves member `key` out of `obj` (leaving null behind): a null value when absent. */
JsonValue tjson_take(JsonValue *obj, const char *key);
/** @brief tjson_int / num / bool / str of member `key`, with the same fallbacks. */
int tjson_get_int(const JsonValue *v, const char *key, int fallback);
double tjson_get_num(const JsonValue *v, const char *key, double fallback);
bool tjson_get_bool(const JsonValue *v, const char *key, bool fallback);
const char *tjson_get_str(const JsonValue *v, const char *key, const char *fallback);
/** @brief Parses `text`; false (with `*out` untouched) when it is not JSON. */
bool tjson_parse(const char *text, JsonValue *out);

JsonValue tjson_object(void);
JsonValue tjson_array(void);
JsonValue tjson_string(const char *s);
JsonValue tjson_number(double n);
JsonValue tjson_boolean(bool b);
/** @brief Sets member `key` (replacing an existing one), moving `*value` in. */
void tjson_set(JsonValue *obj, const char *key, JsonValue value);
void tjson_set_int(JsonValue *obj, const char *key, int n);
void tjson_set_num(JsonValue *obj, const char *key, double n);
void tjson_set_str(JsonValue *obj, const char *key, const char *s);
void tjson_set_bool(JsonValue *obj, const char *key, bool b);
/** @brief Appends `value` to an array, moving it in. */
void tjson_push(JsonValue *arr, JsonValue value);
void tjson_push_int(JsonValue *arr, int n);
void tjson_push_str(JsonValue *arr, const char *s);

#ifdef __cplusplus
}
#endif

#ifndef __cplusplus
// The context is a printf format plus its arguments, evaluated only when the
// check fails.
#define CHECK(cond) ((cond) ? (void)0 : agent_test_check_failed(#cond, __FILE__, __LINE__, "%s", ""))
#define CHECK_CTX(cond, ...) ((cond) ? (void)0 : agent_test_check_failed(#cond, __FILE__, __LINE__, __VA_ARGS__))
#endif

#ifdef __cplusplus
// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller
// (agent_rpc_test.cpp) does. The old names and std::string/Json
// signatures over the C bodies above. The standard headers are the ones
// the C++ header pulled in, which agent_rpc_test.cpp relies on.
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "base/cxx_shim.h"
#include "persist.h"
#include "rpc_framing.h"

namespace {

[[noreturn]] inline void CheckFailed(const char *expr, const char *file, int line, const std::string &context) {
    agent_test_check_failed(expr, file, line, "%s", context.c_str());
}
#define CHECK(cond) ((cond) ? (void)0 : CheckFailed(#cond, __FILE__, __LINE__, ""))
#define CHECK_CTX(cond, context) ((cond) ? (void)0 : CheckFailed(#cond, __FILE__, __LINE__, (context)))

inline int ConnectOnce(const std::string &path) { return agent_test_connect_once(path.c_str()); }

inline Json Call(int fd, int id, const std::string &method, const Json &params, std::string *read_buf,
                 std::vector<Json> *events_out = nullptr) {
    JsonValue c_params = params.ToC();
    JsonValue events;
    json_init(&events);
    json_set_array(&events);
    JsonValue response;
    json_init(&response);
    Str buf = str_from(mepc::sv(*read_buf));
    agent_test_call(fd, id, method.c_str(), &c_params, &buf, events_out ? &events : nullptr, &response);
    *read_buf = mepc::take_std(buf);
    if (events_out)
        for (size_t i = 0; i < events.len; i++) events_out->push_back(Json::FromC(events.items[i]));
    Json out = Json::FromC(response);
    json_free(&response);
    json_free(&events);
    json_free(&c_params);
    return out;
}

inline void DrainEvents(int fd, std::string *read_buf, std::vector<Json> *events_out, int timeout_ms = 500) {
    JsonValue events;
    json_init(&events);
    json_set_array(&events);
    Str buf = str_from(mepc::sv(*read_buf));
    agent_test_drain_events(fd, &buf, &events, timeout_ms);
    *read_buf = mepc::take_std(buf);
    for (size_t i = 0; i < events.len; i++) events_out->push_back(Json::FromC(events.items[i]));
    json_free(&events);
}

}  // namespace
#endif

#endif  // MEP_AGENT_RPC_TEST_HARNESS_H
