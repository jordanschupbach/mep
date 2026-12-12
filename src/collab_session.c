#include "collab_session.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/thread.h"
#include "frame_activity.h"
#include "json.h"
#include "text_diff.h"

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#else
#include "collab_websocket.h"
#endif

struct CollabSess {
    Str url, name;
    Crdt *document;
    Str last_text;
#if defined(__EMSCRIPTEN__)
    int web_handle;
#else
    Thread worker;
    bool worker_started;
    Mutex send_mu;
    WebSock *socket;  // the worker's, while connected
#endif
    bool stopping, connected, announced;
    int last_presence_row, last_presence_col;
    Str error;
    Mutex mu;
    CrdtOps received;
    bool received_sync_request;
    StrMap collaborators;  // id -> CollabPeer
};

// --- Messages ----------------------------------------------------------------------

// A protocol message carrying a list of CRDT operations, as text.
static void operations_message(Str *out, const char *type, const CrdtOps *ops) {
    JsonValue message;
    json_init(&message);
    json_set_object(&message);
    json_set_string(json_object_set(&message, SV_LIT("type")), sv_from_cstr(type));
    JsonValue *list = json_object_set(&message, SV_LIT("ops"));
    json_set_array(list);
    for (size_t i = 0; i < ops->len; i++) crdt_op_to_json(&ops->items[i], json_array_push(list));
    str_clear(out);
    json_dump(out, &message);
    json_free(&message);
}

// The full sequence of operations (including tombstoning deletes) that
// replays the document's current state.
static void state_operations(const Crdt *document, CrdtOps *out) {
    JsonValue snapshot;
    json_init(&snapshot);
    crdt_snapshot(document, &snapshot);
    const JsonValue *nodes = json_object_get(&snapshot, SV_LIT("nodes"));
    for (size_t i = 0; nodes && nodes->type == JSON_ARRAY && i < nodes->len; i++) {
        const JsonValue *entry = &nodes->items[i];
        CrdtOp op;
        memset(&op, 0, sizeof op);
        if (!crdt_op_from_json(entry, &op)) continue;
        array_push(out, op);
        const JsonValue *del = json_object_get(entry, SV_LIT("deleted"));
        if (del && del->type == JSON_BOOL && del->boolean) {
            CrdtOp d;
            memset(&d, 0, sizeof d);
            d.kind = CRDT_DELETE;
            d.id.actor = str_from(str_view(&op.id.actor));
            d.id.counter = op.id.counter;
            array_push(out, d);
        }
    }
    json_free(&snapshot);
}

// Percent-encodes a display name for a URL query string, passing
// alphanumerics, '-' and '_' through unescaped.
static void encode_name(Str *out, StrView name) {
    static const char hex[] = "0123456789ABCDEF";
    for (size_t i = 0; i < name.len; i++) {
        const unsigned char c = (unsigned char)name.ptr[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_') {
            str_push(out, (char)c);
        } else {
            str_push(out, '%');
            str_push(out, hex[c >> 4]);
            str_push(out, hex[c & 15]);
        }
    }
}

// The URL to connect to: the capability link plus `name=`.
static void connect_url(const CollabSess *s, Str *out) {
    str_set(out, str_view(&s->url));
    str_append(out, sv_find_char(str_view(&s->url), '?', 0) == SV_NPOS ? SV_LIT("?name=") : SV_LIT("&name="));
    encode_name(out, str_view(&s->name));
}

// --- The diff -------------------------------------------------------------------------

typedef struct Lines {
    StrView *items;
    size_t len, cap;
} Lines;

typedef struct Offsets {
    size_t *items;
    size_t len, cap;
} Offsets;

/**
 * @brief Splits `text` into lines on '\n' (the delimiter is dropped; a text with no trailing newline still ends
 * in one final line), recording each line's starting byte offset so a Myers-diff hunk's line range can be
 * translated back into a byte range. editor.cpp/main.cpp each keep their own similarly-shaped splitter rather
 * than share one (see editor.cpp's SplitIntoLines comment) since collab_session.c links neither -- this one
 * follows that same precedent, kept file-local since only collab_diff_into_crdt below needs it.
 * @param text The text to split.
 * @param offsets Out parameter set to each line's starting byte offset, plus a trailing sentinel equal to
 * `text.size()`.
 * @param lines Out parameter set to the text's lines (views into `text`), with newlines removed.
 */
static void split_lines_for_diff(StrView text, Lines *lines, Offsets *offsets) {
    lines->len = offsets->len = 0;
    size_t start = 0;
    for (;;) {
        array_push(offsets, start);
        const size_t newline = sv_find_char(text, '\n', start);
        if (newline == SV_NPOS) {
            array_push(lines, sv_tail(text, start));
            break;
        }
        array_push(lines, sv_make(text.ptr + start, newline - start));
        start = newline + 1;
    }
    array_push(offsets, text.len);
}

void collab_diff_into_crdt(Crdt *document, StrView old_text, StrView new_text, CrdtOps *out) {
    if (sv_eq(old_text, new_text)) return;
    Lines old_lines = {NULL, 0, 0}, new_lines = {NULL, 0, 0};
    Offsets old_offsets = {NULL, 0, 0}, new_offsets = {NULL, 0, 0};
    split_lines_for_diff(old_text, &old_lines, &old_offsets);
    split_lines_for_diff(new_text, &new_lines, &new_offsets);
    TextDiffHunks hunks = {NULL, 0, 0};
    text_diff_myers(old_lines.items, old_lines.len, new_lines.items, new_lines.len, &hunks);
    // Hunks are localized in the original old_text/new_text's coordinate space and, since text_diff_myers walks
    // its edit script left to right, come out sorted by position -- so a running byte delta (net bytes inserted
    // minus erased by hunks already applied) is enough to keep translating each later hunk's offset into
    // `document`'s live, shifting coordinate space correctly.
    long long delta = 0;
    for (size_t h = 0; h < hunks.len; h++) {
        const TextDiffHunk *hunk = &hunks.items[h];
        const size_t old_start = (size_t)(hunk->old_start - 1), new_start = (size_t)(hunk->new_start - 1);
        const size_t old_from = old_offsets.items[old_start];
        const size_t old_to = old_offsets.items[old_start + (size_t)hunk->old_count];
        const size_t new_from = new_offsets.items[new_start];
        const size_t new_to = new_offsets.items[new_start + (size_t)hunk->new_count];
        // Narrow further to the exact changed characters within this hunk (common prefix/suffix), so e.g. a
        // single-character edit inside a long line only erases/reinserts that character, not the whole line.
        const size_t max_prefix = old_to - old_from < new_to - new_from ? old_to - old_from : new_to - new_from;
        size_t prefix = 0;
        while (prefix < max_prefix && old_text.ptr[old_from + prefix] == new_text.ptr[new_from + prefix]) ++prefix;
        size_t old_end = old_to, new_end = new_to;
        while (old_end > old_from + prefix && new_end > new_from + prefix && old_text.ptr[old_end - 1] == new_text.ptr[new_end - 1]) {
            --old_end;
            --new_end;
        }
        const size_t erase_at = old_from + prefix;
        const size_t erase_len = old_end - erase_at;
        const StrView insert_text = sv_make(new_text.ptr + new_from + prefix, new_end - (new_from + prefix));
        if (erase_len == 0 && insert_text.len == 0) continue;
        const size_t doc_at = (size_t)((long long)erase_at + delta);
        if (erase_len > 0) crdt_erase(document, doc_at, erase_len, out);
        if (insert_text.len) crdt_insert(document, doc_at, insert_text, out);
        delta += (long long)insert_text.len - (long long)erase_len;
    }
    array_free(&hunks);
    array_free(&old_lines);
    array_free(&new_lines);
    array_free(&old_offsets);
    array_free(&new_offsets);
}

// --- The session ----------------------------------------------------------------------

void collab_peers_free(CollabPeers *peers) {
    for (size_t i = 0; i < peers->len; i++) {
        str_free(&peers->items[i].id);
        str_free(&peers->items[i].name);
    }
    array_free(peers);
}

CollabSess *collab_session_new(const char *url, const char *name, StrView initial_text) {
    CollabSess *s = (CollabSess *)xcalloc(1, sizeof *s);
    str_set(&s->url, sv_from_cstr(url));
    str_set(&s->name, name && name[0] ? sv_from_cstr(name) : SV_LIT("Anonymous"));
    s->document = crdt_new(SV_LIT(""));
    str_set(&s->last_text, initial_text);
    s->last_presence_row = s->last_presence_col = -1;
    mutex_init(&s->mu);
    strmap_init(&s->collaborators, sizeof(CollabPeer));
#if !defined(__EMSCRIPTEN__)
    mutex_init(&s->send_mu);
#endif
    CrdtOps ignored = {NULL, 0, 0};
    crdt_insert(s->document, 0, initial_text, &ignored);
    crdt_ops_free(&ignored);
    return s;
}

static void clear_collaborators(StrMap *m) {
    for (size_t i = 0; i < strmap_len(m); i++) {
        CollabPeer *p = (CollabPeer *)strmap_value_at(m, i);
        str_free(&p->id);
        str_free(&p->name);
    }
    strmap_clear(m);
}

void collab_session_free(CollabSess *s) {
    if (!s) return;
    collab_session_stop(s);
    clear_collaborators(&s->collaborators);
    strmap_free(&s->collaborators);
    crdt_ops_free(&s->received);
    crdt_free(s->document);
    str_free(&s->url);
    str_free(&s->name);
    str_free(&s->last_text);
    str_free(&s->error);
    mutex_destroy(&s->mu);
#if !defined(__EMSCRIPTEN__)
    mutex_destroy(&s->send_mu);
#endif
    free(s);
}

const char *collab_session_url(const CollabSess *s) { return str_cstr(&s->url); }

bool collab_session_connected(CollabSess *s) {
    mutex_lock(&s->mu);
    const bool c = s->connected;
    mutex_unlock(&s->mu);
    return c;
}

void collab_session_error(CollabSess *s, Str *out) {
    mutex_lock(&s->mu);
    str_set(out, str_view(&s->error));
    mutex_unlock(&s->mu);
}

static const JsonValue *member(const JsonValue *obj, const char *key) { return json_object_get(obj, sv_from_cstr(key)); }

static StrView member_string(const JsonValue *obj, const char *key) {
    const JsonValue *v = member(obj, key);
    return v && v->type == JSON_STRING ? str_view(&v->string) : SV_LIT("");
}

// as_int(): a number truncated (saturated, where the C++'s cast was UB), else 0.
static int member_int(const JsonValue *obj, const char *key) {
    const JsonValue *v = member(obj, key);
    if (!v || v->type != JSON_NUMBER || v->number != v->number) return 0;
    if (v->number >= 2147483647.0) return INT_MAX;
    if (v->number <= -2147483648.0) return INT_MIN;
    return (int)v->number;
}

static CollabPeer *peer_slot(CollabSess *s, StrView id) {
    bool added = false;
    CollabPeer *p = (CollabPeer *)strmap_put(&s->collaborators, id, &added);
    if (added) str_set(&p->id, id);
    return p;
}

// One message from the relay: queued operations, a sync request, or roster
// and presence changes. Called on the worker thread (or the browser's).
static void receive_message(CollabSess *s, StrView text) {
    JsonValue message;
    json_init(&message);
    if (!json_parse(text, &message) || message.type != JSON_OBJECT) {
        json_free(&message);
        return;
    }
    const StrView type = member_string(&message, "type");
    const StrView peer = member_string(&message, "peer");
    mutex_lock(&s->mu);
    if (sv_eq_cstr(type, "update") || sv_eq_cstr(type, "sync_response")) {
        const JsonValue *ops = member(&message, "ops");
        for (size_t i = 0; ops && ops->type == JSON_ARRAY && i < ops->len; i++) {
            CrdtOp op;
            memset(&op, 0, sizeof op);
            if (crdt_op_from_json(&ops->items[i], &op)) array_push(&s->received, op);
            else crdt_op_free(&op);
        }
    } else if (sv_eq_cstr(type, "sync_request")) {
        s->received_sync_request = true;
    } else if (sv_eq_cstr(type, "welcome")) {
        const JsonValue *peers = member(&message, "peers");
        for (size_t i = 0; peers && peers->type == JSON_ARRAY && i < peers->len; i++) {
            const StrView id = member_string(&peers->items[i], "peer");
            if (id.len == 0) continue;
            CollabPeer *p = peer_slot(s, id);
            str_set(&p->name, member_string(&peers->items[i], "name"));
            p->row = p->col = 0;
            p->has_location = false;
        }
    } else if (sv_eq_cstr(type, "peer_join") || sv_eq_cstr(type, "presence")) {
        if (peer.len) {
            CollabPeer *other = peer_slot(s, peer);
            const JsonValue *name = member(&message, "name");
            if (name && name->type == JSON_STRING) str_set(&other->name, str_view(&name->string));
            if (sv_eq_cstr(type, "presence")) {
                other->row = member_int(&message, "row");
                other->col = member_int(&message, "col");
                other->has_location = true;
            }
        }
    } else if (sv_eq_cstr(type, "peer_leave")) {
        CollabPeer gone;
        if (strmap_remove(&s->collaborators, peer, &gone)) {
            str_free(&gone.id);
            str_free(&gone.name);
        }
    }
    mutex_unlock(&s->mu);
    json_free(&message);
}

static void send_text(CollabSess *s, StrView text);

static void send_operations(CollabSess *s, const char *type, const CrdtOps *ops) {
    Str text = STR_INIT;
    operations_message(&text, type, ops);
    send_text(s, str_view(&text));
    str_free(&text);
}

bool collab_session_synchronize(CollabSess *s, StrView local_text, Str *merged_text) {
    CrdtOps remote = {NULL, 0, 0};
    mutex_lock(&s->mu);
    remote = s->received;
    s->received = (CrdtOps){NULL, 0, 0};
    const bool answer_sync = s->received_sync_request;
    s->received_sync_request = false;
    mutex_unlock(&s->mu);
    // Multi-hunk: local_text may carry more than one disjoint edit since the last call (e.g. two far-apart
    // keystrokes coalesced into one tick, or two separate agent-RPC calls) -- diffing line-by-line first
    // localizes each changed region so unrelated unchanged content between them isn't needlessly deleted and
    // reinserted as brand-new CRDT nodes (CRDT_PERFORMANCE_PLAN.md Phase 3).
    CrdtOps local = {NULL, 0, 0};
    if (!sv_eq(local_text, str_view(&s->last_text))) collab_diff_into_crdt(s->document, str_view(&s->last_text), local_text, &local);
    if (remote.len) crdt_apply_all(s->document, &remote);
    // The first advert makes a newly-created room usable; later snapshot
    // replies let clients which join after us merge our complete operation
    // history instead of receiving a destructive whole-document overwrite.
    if (!s->announced && collab_session_connected(s)) {
        CrdtOps state = {NULL, 0, 0};
        state_operations(s->document, &state);
        send_operations(s, "update", &state);
        crdt_ops_free(&state);
        s->announced = true;
    }
    if (answer_sync) {
        CrdtOps state = {NULL, 0, 0};
        state_operations(s->document, &state);
        send_operations(s, "sync_response", &state);
        crdt_ops_free(&state);
    }
    if (local.len) send_operations(s, "update", &local);
    Str current = STR_INIT;
    crdt_text(s->document, &current);
    const bool changed = !sv_eq(str_view(&current), local_text);
    str_free(&s->last_text);
    s->last_text = current;
    if (changed && merged_text) str_set(merged_text, str_view(&s->last_text));
    crdt_ops_free(&remote);
    crdt_ops_free(&local);
    return changed;
}

void collab_session_set_presence(CollabSess *s, int row, int col) {
    if (!collab_session_connected(s)) return;
    if (row == s->last_presence_row && col == s->last_presence_col) return;
    s->last_presence_row = row;
    s->last_presence_col = col;
    JsonValue message;
    json_init(&message);
    json_set_object(&message);
    json_set_string(json_object_set(&message, SV_LIT("type")), SV_LIT("presence"));
    json_set_number(json_object_set(&message, SV_LIT("row")), row);
    json_set_number(json_object_set(&message, SV_LIT("col")), col);
    Str text = STR_INIT;
    json_dump(&text, &message);
    send_text(s, str_view(&text));
    str_free(&text);
    json_free(&message);
}

void collab_session_collaborators(CollabSess *s, CollabPeers *out) {
    mutex_lock(&s->mu);
    size_t *order = strmap_sorted_order(&s->collaborators);
    for (size_t i = 0; i < strmap_len(&s->collaborators); i++) {
        const CollabPeer *p = (const CollabPeer *)strmap_value_at(&s->collaborators, order[i]);
        CollabPeer copy;
        copy.id = str_from(str_view(&p->id));
        copy.name = str_from(str_view(&p->name));
        copy.row = p->row;
        copy.col = p->col;
        copy.has_location = p->has_location;
        array_push(out, copy);
    }
    free(order);
    mutex_unlock(&s->mu);
}

#if !defined(__EMSCRIPTEN__)

// --- Native transport: a worker thread that owns the socket -----------------------------

static void send_text(CollabSess *s, StrView text) {
    mutex_lock(&s->send_mu);
    if (s->socket) websock_send_text(s->socket, text);
    mutex_unlock(&s->send_mu);
}

static void run(void *arg) {
    CollabSess *s = (CollabSess *)arg;
    Str url = STR_INIT, conn_error = STR_INIT, text = STR_INIT;
    connect_url(s, &url);
    WebSock socket;
    websock_init(&socket, -1);
    if (!websock_connect(&socket, str_cstr(&url), &conn_error)) {
        mutex_lock(&s->mu);
        str_set(&s->error, str_view(&conn_error));
        mutex_unlock(&s->mu);
    } else {
        mutex_lock(&s->send_mu);
        s->socket = &socket;
        mutex_unlock(&s->send_mu);
        mutex_lock(&s->mu);
        s->connected = true;
        mutex_unlock(&s->mu);
        send_text(s, SV_LIT("{\"type\":\"sync_request\"}"));
        while (websock_receive_text(&socket, &text, &conn_error)) {
            receive_message(s, str_view(&text));
            activity_note();
            activity_wake_main_loop();
        }
        mutex_lock(&s->send_mu);
        s->socket = NULL;
        mutex_unlock(&s->send_mu);
        mutex_lock(&s->mu);
        s->connected = false;
        if (!s->stopping && conn_error.len) str_set(&s->error, str_view(&conn_error));
        mutex_unlock(&s->mu);
    }
    websock_free(&socket);
    str_free(&url);
    str_free(&conn_error);
    str_free(&text);
}

void collab_session_start(CollabSess *s) { s->worker_started = thread_start(&s->worker, run, s); }

void collab_session_stop(CollabSess *s) {
    mutex_lock(&s->mu);
    const bool already = s->stopping;
    s->stopping = true;
    mutex_unlock(&s->mu);
    if (already) return;
    mutex_lock(&s->send_mu);
    if (s->socket) websock_close(s->socket);
    mutex_unlock(&s->send_mu);
    if (s->worker_started) {
        thread_join(&s->worker);
        s->worker_started = false;
    }
}

#else

// --- Browser transport: the page's own WebSocket ----------------------------------------

// Sessions by web handle, for the JS callbacks to find.
static IntMap g_sessions;  // handle -> CollabSess *
static int g_next_handle = 1;

static CollabSess *session_for(int handle) {
    if (g_sessions.core.cap == 0) return NULL;
    CollabSess **slot = (CollabSess **)intmap_get(&g_sessions, (uint64_t)handle);
    return slot ? *slot : NULL;
}

// JS glue: opens a browser WebSocket for `handle` and wires its
// open/message/error/close events to mep_collab_web_event and
// mep_collab_web_message.
EM_JS(void, mep_collab_web_connect, (int handle, const char *url), {
    if (!Module.mepCollabSockets) Module.mepCollabSockets = {};
    try {
        const socket = new WebSocket(UTF8ToString(url)); Module.mepCollabSockets[handle] = socket;
        socket.onopen = () => Module._mep_collab_web_event(handle, 1);
        socket.onmessage = event => { if (typeof event.data === 'string') { const p = stringToNewUTF8(event.data); Module._mep_collab_web_message(handle, p); } };
        socket.onerror = () => Module._mep_collab_web_event(handle, -1);
        socket.onclose = () => { delete Module.mepCollabSockets[handle]; Module._mep_collab_web_event(handle, 0); };
    } catch (_) { Module._mep_collab_web_event(handle, -1); }
});

// JS glue: sends `text` on the open browser WebSocket for `handle`, if any.
EM_JS(void, mep_collab_web_send, (int handle, const char *text), {
    const socket = Module.mepCollabSockets && Module.mepCollabSockets[handle]; if (socket && socket.readyState === WebSocket.OPEN) socket.send(UTF8ToString(text));
});

// JS glue: closes the browser WebSocket registered for `handle`, if any.
EM_JS(void, mep_collab_web_close, (int handle), {
    const socket = Module.mepCollabSockets && Module.mepCollabSockets[handle]; if (socket) socket.close();
});

EMSCRIPTEN_KEEPALIVE void mep_collab_web_message(int handle, char *text) {
    CollabSess *s = session_for(handle);
    if (s) receive_message(s, sv_from_cstr(text ? text : ""));
    free(text);
}

EMSCRIPTEN_KEEPALIVE void mep_collab_web_event(int handle, int state) {
    CollabSess *s = session_for(handle);
    if (!s) return;
    mutex_lock(&s->mu);
    s->connected = state == 1;
    if (state < 0) str_set(&s->error, SV_LIT("browser WebSocket connection failed"));
    else if (state == 0 && !s->stopping) str_set(&s->error, SV_LIT("relay disconnected"));
    mutex_unlock(&s->mu);
}

static void send_text(CollabSess *s, StrView text) {
    if (!s->web_handle) return;
    Str t = str_from(text);
    mep_collab_web_send(s->web_handle, str_cstr(&t));
    str_free(&t);
}

void collab_session_start(CollabSess *s) {
    if (g_sessions.core.cap == 0) intmap_init(&g_sessions, sizeof(CollabSess *));
    s->web_handle = g_next_handle++;
    *(CollabSess **)intmap_put(&g_sessions, (uint64_t)s->web_handle, NULL) = s;
    Str url = STR_INIT;
    connect_url(s, &url);
    mep_collab_web_connect(s->web_handle, str_cstr(&url));
    str_free(&url);
}

void collab_session_stop(CollabSess *s) {
    if (!s->web_handle) return;
    mutex_lock(&s->mu);
    s->stopping = true;
    s->connected = false;
    mutex_unlock(&s->mu);
    mep_collab_web_close(s->web_handle);
    intmap_remove(&g_sessions, (uint64_t)s->web_handle, NULL);
    s->web_handle = 0;
}

#endif
