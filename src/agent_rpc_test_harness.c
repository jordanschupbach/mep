// See agent_rpc_test_harness.h.

#include "agent_rpc_test_harness.h"

#include <errno.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "base/fs.h"
#include "persist.h"
#include "rpc_framing.h"

void agent_test_check_failed(const char *expr, const char *file, int line, const char *fmt, ...) {
    Str context = STR_INIT;
    va_list ap;
    va_start(ap, fmt);
    str_vappendf(&context, fmt, ap);
    va_end(ap);
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, file, line);
    if (context.len > 0) fprintf(stderr, "  context: %s\n", str_cstr(&context));
    fflush(stderr);
    abort();
}

int agent_test_connect_once(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) == 0) return fd;
    close(fd);
    return -1;
}

// What rpc_pump_frames hands each message to while Call waits.
typedef struct CallWait {
    int id;
    JsonValue *events_out;
    JsonValue *response;
    bool got_one;
} CallWait;

static void call_on_message(void *ctx, StrView body) {
    CallWait *w = ctx;
    JsonValue msg;
    json_init(&msg);
    const bool parsed = json_parse(body, &msg);
    CHECK_CTX(parsed, "Json::Parse failed for a message while waiting on response to id=%d, raw body=[%.*s]", w->id,
              (int)body.len, body.ptr);
    if (!tjson_has(&msg, "id")) {
        // A pushed event.* notification, not our response: keep waiting.
        if (w->events_out) tjson_push(w->events_out, msg);
        else json_free(&msg);
        return;
    }
    CHECK_CTX(tjson_int(tjson_get(&msg, "id"), -1) == w->id, "response id mismatch: expected %d, got body=[%.*s]",
              w->id, (int)body.len, body.ptr);
    json_free(w->response);
    *w->response = msg;
    w->got_one = true;
}

void agent_test_call(int fd, int id, const char *method, const JsonValue *params, Str *read_buf, JsonValue *events_out,
                     JsonValue *response) {
    JsonValue req = tjson_object();
    tjson_set_str(&req, "jsonrpc", "2.0");
    tjson_set_int(&req, "id", id);
    tjson_set_str(&req, "method", method);
    JsonValue p;
    json_init(&p);
    json_copy(&p, params);
    tjson_set(&req, "params", p);
    Str body = STR_INIT;
    json_dump(&body, &req);
    json_free(&req);
    Str framed = STR_INIT;
    rpc_frame_message(&framed, str_view(&body));
    str_free(&body);
    size_t offset = 0;
    while (offset < framed.len) {
        const ssize_t n = send(fd, framed.ptr + offset, framed.len - offset, 0);
        CHECK_CTX(n > 0, "send() failed sending request id=%d", id);
        offset += (size_t)n;
    }
    str_free(&framed);
    CallWait w = {id, events_out, response, false};
    while (!w.got_one) {
        char chunk[4096];
        const ssize_t n = recv(fd, chunk, sizeof chunk, 0);
        CHECK_CTX(n > 0, "recv() failed/EOF waiting on response to id=%d", id);
        str_append_n(read_buf, chunk, (size_t)n);
        const bool ok = rpc_pump_frames(read_buf, call_on_message, &w);
        CHECK_CTX(ok, "fatal framing violation waiting on response to id=%d", id);
    }
}

static void drain_on_message(void *ctx, StrView body) {
    JsonValue *events_out = ctx;
    JsonValue msg;
    json_init(&msg);
    CHECK_CTX(json_parse(body, &msg), "Json::Parse failed while draining events, raw body=[%.*s]", (int)body.len,
              body.ptr);
    CHECK_CTX(!tjson_has(&msg, "id"),
              "DrainEvents saw a response-shaped message (has \"id\"), not a notification: [%.*s]", (int)body.len,
              body.ptr);
    tjson_push(events_out, msg);
}

void agent_test_drain_events(int fd, Str *read_buf, JsonValue *events_out, int timeout_ms) {
    struct pollfd pfd = {fd, POLLIN, 0};
    for (;;) {
        pfd.revents = 0;
        const int ready = poll(&pfd, 1, timeout_ms);
        if (ready <= 0) return;  // timed out (or a poll() error): nothing more arriving
        char chunk[4096];
        const ssize_t n = recv(fd, chunk, sizeof chunk, 0);
        CHECK(n > 0);
        str_append_n(read_buf, chunk, (size_t)n);
        const bool ok = rpc_pump_frames(read_buf, drain_on_message, events_out);
        CHECK(ok);
    }
}

Str agent_test_socket_path(pid_t pid) {
    Str path = persist_agent_socket_dir();
    str_appendf(&path, "/%ld.sock", (long)pid);
    return path;
}

int agent_test_wait_connect(const char *path, int attempts) {
    int fd = -1;
    for (int i = 0; i < attempts && fd < 0; i++) {
        if (fs_exists(path)) fd = agent_test_connect_once(path);
        if (fd < 0) agent_test_sleep_ms(100);
    }
    return fd;
}

void agent_test_sleep_ms(int ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

double agent_test_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

bool agent_test_write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    const size_t len = strlen(text);
    const bool ok = fwrite(text, 1, len, f) == len;
    return fclose(f) == 0 && ok;
}

// --- JSON helpers -----------------------------------------------------------

static const JsonValue kNull;  // zero-initialised: JSON_NULL

const JsonValue *tjson_get(const JsonValue *v, const char *key) {
    const JsonValue *found = json_object_get(v, sv_from_cstr(key));
    return found ? found : &kNull;
}

const JsonValue *tjson_at(const JsonValue *v, size_t i) {
    if (v->type != JSON_ARRAY || i >= v->len) return &kNull;
    return &v->items[i];
}

bool tjson_has(const JsonValue *v, const char *key) { return json_object_get(v, sv_from_cstr(key)) != NULL; }

size_t tjson_len(const JsonValue *v) { return v->type == JSON_ARRAY ? v->len : 0; }

int tjson_int(const JsonValue *v, int fallback) { return v->type == JSON_NUMBER ? (int)v->number : fallback; }

double tjson_num(const JsonValue *v, double fallback) { return v->type == JSON_NUMBER ? v->number : fallback; }

bool tjson_bool(const JsonValue *v, bool fallback) { return v->type == JSON_BOOL ? v->boolean : fallback; }

const char *tjson_str(const JsonValue *v, const char *fallback) {
    return v->type == JSON_STRING ? str_cstr(&v->string) : fallback;
}

char *tjson_dump(const JsonValue *v) {
    Str out = STR_INIT;
    json_dump(&out, v);
    return str_take(&out);
}

JsonValue tjson_take(JsonValue *obj, const char *key) {
    JsonValue out;
    json_init(&out);
    if (obj->type != JSON_OBJECT) return out;
    for (size_t i = 0; i < obj->nmembers; i++) {
        if (sv_eq(str_view(&obj->members[i].key), sv_from_cstr(key))) {
            out = obj->members[i].value;
            json_init(&obj->members[i].value);
            return out;
        }
    }
    return out;
}

int tjson_get_int(const JsonValue *v, const char *key, int fallback) { return tjson_int(tjson_get(v, key), fallback); }
double tjson_get_num(const JsonValue *v, const char *key, double fallback) {
    return tjson_num(tjson_get(v, key), fallback);
}
bool tjson_get_bool(const JsonValue *v, const char *key, bool fallback) {
    return tjson_bool(tjson_get(v, key), fallback);
}
const char *tjson_get_str(const JsonValue *v, const char *key, const char *fallback) {
    return tjson_str(tjson_get(v, key), fallback);
}

bool tjson_parse(const char *text, JsonValue *out) { return json_parse(sv_from_cstr(text), out); }

JsonValue tjson_object(void) {
    JsonValue v;
    json_init(&v);
    json_set_object(&v);
    return v;
}

JsonValue tjson_array(void) {
    JsonValue v;
    json_init(&v);
    json_set_array(&v);
    return v;
}

JsonValue tjson_string(const char *s) {
    JsonValue v;
    json_init(&v);
    json_set_string(&v, sv_from_cstr(s));
    return v;
}

JsonValue tjson_number(double n) {
    JsonValue v;
    json_init(&v);
    json_set_number(&v, n);
    return v;
}

JsonValue tjson_boolean(bool b) {
    JsonValue v;
    json_init(&v);
    json_set_bool(&v, b);
    return v;
}

void tjson_set(JsonValue *obj, const char *key, JsonValue value) {
    JsonValue *slot = json_object_set(obj, sv_from_cstr(key));
    json_free(slot);
    *slot = value;
}

void tjson_set_int(JsonValue *obj, const char *key, int n) { tjson_set(obj, key, tjson_number((double)n)); }
void tjson_set_num(JsonValue *obj, const char *key, double n) { tjson_set(obj, key, tjson_number(n)); }
void tjson_set_str(JsonValue *obj, const char *key, const char *s) { tjson_set(obj, key, tjson_string(s)); }
void tjson_set_bool(JsonValue *obj, const char *key, bool b) { tjson_set(obj, key, tjson_boolean(b)); }

void tjson_push(JsonValue *arr, JsonValue value) {
    JsonValue *slot = json_array_push(arr);
    json_free(slot);
    *slot = value;
}

void tjson_push_int(JsonValue *arr, int n) { tjson_push(arr, tjson_number((double)n)); }
void tjson_push_str(JsonValue *arr, const char *s) { tjson_push(arr, tjson_string(s)); }
