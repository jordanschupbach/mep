// The embedded JS engine's builtin globals: console, timers, events,
// Promise, fetch/XMLHttpRequest, RegExp, Map/Set, Symbol, Proxy, errors,
// Date, Reflect, JSON, Array/String/Object/Number/Math, customElements,
// WebAssembly.validate, and the DOM `document`/`window` objects.

#include <ctype.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base/mem.h"
#include "base/sort.h"
#include "js_engine_internal.h"
#include "json.h"
#include "platform_compat.h"
#include "url_util.h"

static bool is_fn(JsValue v) { return v.type == JS_OBJECT && v.obj && v.obj->is_function; }
static JsValue arg_or_undef(const JsVals *args, size_t i) { return i < args->len ? args->items[i] : js_undef(); }
static void err_set(Str *err, const char *msg) { str_set(err, sv_from_cstr(msg)); }
static void err_display(Str *err, JsValue v) {
    str_clear(err);
    js_display_append(err, v);
}
static JsObject *new_promise(void) {
    JsObject *p = js_obj_new();
    p->is_promise = true;
    return p;
}

typedef struct GlobalCap {
    JsInterp *interp;
    HtmlDoc *doc;
    int which;
    void (*log)(void *ctx, StrView line);
    void *log_ctx;
    JsObject *obj, *obj2, *obj3;
    JsValue val;
    JsStr *str;
    int64_t origin;
} GlobalCap;

static GlobalCap *gcap(JsInterp *interp, HtmlDoc *doc, int which) {
    GlobalCap *cap = JS_CAP(GlobalCap);
    cap->interp = interp;
    cap->doc = doc;
    cap->which = which;
    return cap;
}

static JsValue noop_native(void *cap, JsVals *args, bool *threw, Str *err) {
    (void)cap;
    (void)args;
    (void)threw;
    (void)err;
    return js_undef();
}

static JsValue json_to_value(const JsonValue *json) {
    switch (json->type) {
        case JSON_NULL:
            return js_null();
        case JSON_BOOL:
            return js_bool(json->boolean);
        case JSON_NUMBER:
            return js_num(json->number);
        case JSON_STRING:
            return js_strs(&json->string);
        default:
            break;
    }
    JsObject *object = js_obj_new();
    if (json->type == JSON_ARRAY) {
        object->is_array = true;
        for (size_t i = 0; i < json->len; ++i) {
            char buf[24];
            JsValue v = json_to_value(&json->items[i]);
            js_props_set(&object->props, js_index_key((long)i, buf), v);
        }
        js_put(object, "length", js_num((double)json->len));
    } else {
        for (size_t i = 0; i < json->nmembers; i++) {
            JsValue v = json_to_value(&json->members[i].value);
            js_props_set(&object->props, str_view(&json->members[i].key), v);
        }
    }
    return js_obj_val(object);
}

// Json::Parse: false on malformed input.
static bool parse_json(StrView text, JsValue *out) {
    JsonValue c;
    json_init(&c);
    if (!json_parse(text, &c)) {
        json_free(&c);
        return false;
    }
    *out = json_to_value(&c);
    json_free(&c);
    return true;
}

// ---- console -------------------------------------------------------------------

static JsValue console_log(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    GlobalCap *cap = (GlobalCap *)cap_;
    Str line = STR_INIT;
    if (cap->str) str_append(&line, js_sv(cap->str));  // "[level] " prefix
    for (size_t i = 0; i < args->len; i++) {
        if (i) str_push(&line, ' ');
        js_display_append(&line, args->items[i]);
        // An Error's own stack says where it came from.
        if (cap->str && args->items[i].type == JS_OBJECT && args->items[i].obj && js_has_own(args->items[i].obj, "stack") &&
            js_has_own(args->items[i].obj, "message")) {
            JsStr *stack = js_display(js_get(args->items[i].obj, "stack"));
            if (sv_find_char(js_sv(stack), '\n', 0) != SV_NPOS) {
                str_push(&line, '\n');
                str_append(&line, js_sv(stack));
            }
        }
    }
    cap->log(cap->log_ctx, str_view(&line));
    str_free(&line);
    return js_undef();
}

// ---- timers ----------------------------------------------------------------------

enum { T_QUEUE_MICROTASK, T_SET_TIMEOUT, T_SET_INTERVAL, T_CLEAR, T_RAF };

static JsValue timer_native(void *cap_, JsVals *args, bool *threw, Str *error) {
    GlobalCap *cap = (GlobalCap *)cap_;
    JsInterp *interp = cap->interp;
    switch (cap->which) {
        case T_QUEUE_MICROTASK:
            if (args->len == 0 || !is_fn(args->items[0])) {
                *threw = true;
                err_set(error, "queueMicrotask requires a function");
                return js_undef();
            }
            js_ptrs_push(&interp->microtasks, args->items[0].obj);
            return js_undef();
        case T_SET_TIMEOUT:
        case T_SET_INTERVAL: {
            if (args->len == 0 || !is_fn(args->items[0])) {
                *threw = true;
                err_set(error, "timer requires a function");
                return js_undef();
            }
            const double requested = args->len > 1 ? js_to_number(args->items[1]) : 0;
            long delay = 0;
            if (isfinite(requested)) {
                delay = js_d2l(requested);
                if (delay < 0) delay = 0;
            }
            JsTimer timer;
            memset(&timer, 0, sizeof timer);
            timer.id = interp->next_timer_id++;
            timer.callback = args->items[0].obj;
            timer.repeat = cap->which == T_SET_INTERVAL;
            timer.interval_ms = delay;
            // steady_clock::now() + milliseconds(delay): the C++ duration arithmetic wrapped like this too.
            timer.deadline_ns = (int64_t)((uint64_t)js_steady_now_ns() + (uint64_t)delay * 1000000u);
            for (size_t i = 2; i < args->len; ++i) js_vals_push(&timer.args, args->items[i]);
            js_timers_push(interp, &timer);
            return js_num((double)(interp->next_timer_id - 1));
        }
        case T_CLEAR:
            if (args->len) {
                long id = js_d2l(js_to_number(args->items[0]));
                for (size_t i = 0; i < interp->ntimers; i++)
                    if (interp->timers[i].id == id) interp->timers[i].canceled = true;
            }
            return js_undef();
        default: {
            if (args->len == 0 || !is_fn(args->items[0])) {
                *threw = true;
                err_set(error, "requestAnimationFrame requires a function");
                return js_undef();
            }
            JsTimer timer;
            memset(&timer, 0, sizeof timer);
            timer.id = interp->next_timer_id++;
            timer.callback = args->items[0].obj;
            timer.animation_frame = true;
            timer.deadline_ns = js_steady_now_ns();
            js_timers_push(interp, &timer);
            return js_num((double)(interp->next_timer_id - 1));
        }
    }
}

// ---- event constructors ------------------------------------------------------------

enum { E_EVENT, E_CUSTOM, E_MOUSE, E_KEYBOARD };

static JsValue event_ctor(void *cap_, JsVals *args, bool *threw, Str *error) {
    GlobalCap *cap = (GlobalCap *)cap_;
    static const char *const kNeed[] = {"Event requires a type", "CustomEvent requires a type", "MouseEvent requires a type", "KeyboardEvent requires a type"};
    if (args->len == 0) {
        *threw = true;
        err_set(error, kNeed[cap->which]);
        return js_undef();
    }
    JsObject *event = js_obj_new();
    js_put(event, "type", js_str_val(js_display(args->items[0])));
    js_put(event, "bubbles", js_bool(false));
    js_put(event, "cancelable", js_bool(false));
    JsObject *init = args->len > 1 && args->items[1].type == JS_OBJECT && args->items[1].obj ? args->items[1].obj : NULL;
    switch (cap->which) {
        case E_EVENT:
            if (init) {
                js_put(event, "bubbles", js_bool(js_truthy(js_get(init, "bubbles"))));
                js_put(event, "cancelable", js_bool(js_truthy(js_get(init, "cancelable"))));
            }
            break;
        case E_CUSTOM:
            js_put(event, "detail", js_null());
            if (init) {
                js_put(event, "bubbles", js_bool(js_truthy(js_get(init, "bubbles"))));
                js_put(event, "cancelable", js_bool(js_truthy(js_get(init, "cancelable"))));
                JsValue detail = js_get(init, "detail");
                if (detail.type != JS_UNDEFINED) js_put(event, "detail", detail);
            }
            break;
        case E_MOUSE: {
            js_put(event, "clientX", js_num(0));
            js_put(event, "clientY", js_num(0));
            js_put(event, "button", js_num(0));
            js_put(event, "ctrlKey", js_bool(false));
            js_put(event, "shiftKey", js_bool(false));
            static const char *const kNames[] = {"clientX", "clientY", "button", "ctrlKey", "shiftKey", "bubbles", "cancelable"};
            if (init)
                for (size_t i = 0; i < sizeof kNames / sizeof kNames[0]; i++) {
                    JsValue value = js_get(init, kNames[i]);
                    if (value.type != JS_UNDEFINED) js_put(event, kNames[i], value);
                }
            break;
        }
        default: {
            js_put(event, "key", js_strc(""));
            js_put(event, "code", js_strc(""));
            js_put(event, "ctrlKey", js_bool(false));
            js_put(event, "shiftKey", js_bool(false));
            js_put(event, "altKey", js_bool(false));
            js_put(event, "metaKey", js_bool(false));
            static const char *const kNames[] = {"key", "code", "ctrlKey", "shiftKey", "altKey", "metaKey", "bubbles", "cancelable"};
            if (init)
                for (size_t i = 0; i < sizeof kNames / sizeof kNames[0]; i++) {
                    JsValue value = js_get(init, kNames[i]);
                    if (value.type != JS_UNDEFINED) js_put(event, kNames[i], value);
                }
            break;
        }
    }
    return js_obj_val(event);
}

// ---- Promise -------------------------------------------------------------------------

typedef struct SettleCap {
    JsInterp *interp;
    JsObject *promise;
    int state;
} SettleCap;

static JsValue settle_native(void *cap_, JsVals *values, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    SettleCap *cap = (SettleCap *)cap_;
    js_settle_promise(cap->interp, cap->promise, cap->state, values->len == 0 ? js_undef() : values->items[0]);
    return js_undef();
}

static JsObject *settle_fn(JsInterp *interp, JsObject *promise, int state) {
    SettleCap *cap = JS_CAP(SettleCap);
    cap->interp = interp;
    cap->promise = promise;
    cap->state = state;
    return js_make_native(settle_native, cap).obj;
}

static JsValue promise_ctor_native(void *cap_, JsVals *args, bool *threw, Str *error) {
    GlobalCap *cap = (GlobalCap *)cap_;
    JsInterp *interp = cap->interp;
    JsObject *promise = new_promise();
    if (args->len == 0 || !is_fn(args->items[0])) {
        *threw = true;
        err_set(error, "Promise resolver is not a function");
        return js_undef();
    }
    JsObject *resolve = settle_fn(interp, promise, 1);
    JsObject *reject = settle_fn(interp, promise, 2);
    JsVals executor_args = {NULL, 0, 0};
    js_vals_push(&executor_args, js_obj_val(resolve));
    js_vals_push(&executor_args, js_obj_val(reject));
    JsCompletion ran = js_call_function(interp, args->items[0].obj, &executor_args, NULL);
    if (ran.type == JS_C_THROW) js_settle_promise(interp, promise, 2, ran.value);
    return js_obj_val(promise);
}

static JsValue promise_settled(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    GlobalCap *cap = (GlobalCap *)cap_;
    JsObject *promise = new_promise();
    js_settle_promise(cap->interp, promise, cap->which, arg_or_undef(args, 0));
    return js_obj_val(promise);
}

// Promise.all / allSettled bookkeeping, shared by every element's reactions.
typedef struct AllState {
    JsInterp *interp;
    JsObject *result;
    JsObject *values;
    long remaining;
    bool settled_form;  // allSettled
} AllState;

typedef struct AllCap {
    AllState *all;
    long index;
    int state;
} AllCap;

static void all_record(AllState *all, long index, int state, JsValue value) {
    if (all->result->promise_state) return;
    char buf[24];
    if (all->settled_form) {
        JsObject *entry = js_obj_new();
        js_put(entry, "status", js_strc(state == 1 ? "fulfilled" : "rejected"));
        js_put(entry, state == 1 ? "value" : "reason", value);
        js_props_set(&all->values->props, js_index_key(index, buf), js_obj_val(entry));
    } else {
        js_props_set(&all->values->props, js_index_key(index, buf), value);
    }
    if (--all->remaining == 0) js_settle_promise(all->interp, all->result, 1, js_obj_val(all->values));
}

static JsValue all_reaction(void *cap_, JsVals *values, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    AllCap *cap = (AllCap *)cap_;
    all_record(cap->all, cap->index, cap->state, values->len == 0 ? js_undef() : values->items[0]);
    return js_undef();
}

static void subscribe(JsInterp *interp, JsObject *source, JsObject *fulfilled, JsObject *rejected) {
    JsObject *next = new_promise();
    if (source->promise_state) js_schedule_promise_reaction(interp, source, fulfilled, rejected, next);
    else {
        js_ptrs_push(&source->promise_reactions, fulfilled);
        js_ptrs_push(&source->promise_reactions, rejected);
        js_ptrs_push(&source->promise_reactions, next);
    }
}

enum { P_ALL, P_RACE, P_ALL_SETTLED };

static JsValue promise_combinator(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    GlobalCap *cap = (GlobalCap *)cap_;
    JsInterp *interp = cap->interp;
    JsObject *result = new_promise();
    const bool array_arg = args->len && args->items[0].type == JS_OBJECT && args->items[0].obj && args->items[0].obj->is_array;
    char buf[24];
    if (cap->which == P_RACE) {
        if (!array_arg) return js_obj_val(result);
        JsObject *list = args->items[0].obj;
        for (long i = 0; i < js_array_length(list); ++i) {
            JsValue input = js_get_prop(list, js_index_key(i, buf));
            if (input.type != JS_OBJECT || !input.obj || !input.obj->is_promise) {
                js_settle_promise(interp, result, 1, input);
                break;
            }
            subscribe(interp, input.obj, settle_fn(interp, result, 1), settle_fn(interp, result, 2));
        }
        return js_obj_val(result);
    }
    if (!array_arg) {
        js_settle_promise(interp, result, 2, js_strc(cap->which == P_ALL ? "Promise.all requires an array" : "Promise.allSettled requires an array"));
        return js_obj_val(result);
    }
    JsObject *list = args->items[0].obj;
    const long length = js_array_length(list);
    AllState *all = (AllState *)js_gc_alloc(sizeof(AllState), JS_GC_SCANNED);
    all->interp = interp;
    all->result = result;
    all->values = js_obj_new();
    all->values->is_array = true;
    js_put(all->values, "length", js_num((double)length));
    all->remaining = length;
    all->settled_form = cap->which == P_ALL_SETTLED;
    if (length == 0) {
        js_settle_promise(interp, result, 1, js_obj_val(all->values));
        return js_obj_val(result);
    }
    for (long i = 0; i < length; ++i) {
        JsValue input = js_get_prop(list, js_index_key(i, buf));
        if (input.type != JS_OBJECT || !input.obj || !input.obj->is_promise) {
            all_record(all, i, 1, input);
            continue;
        }
        AllCap *fulfilled = JS_CAP(AllCap);
        fulfilled->all = all;
        fulfilled->index = i;
        fulfilled->state = 1;
        JsObject *on_fulfilled = js_make_native(all_reaction, fulfilled).obj;
        JsObject *on_rejected;
        if (all->settled_form) {
            AllCap *rejected = JS_CAP(AllCap);
            rejected->all = all;
            rejected->index = i;
            rejected->state = 2;
            on_rejected = js_make_native(all_reaction, rejected).obj;
        } else {
            on_rejected = settle_fn(interp, result, 2);
        }
        subscribe(interp, input.obj, on_fulfilled, on_rejected);
    }
    return js_obj_val(result);
}

// ---- fetch / XMLHttpRequest -------------------------------------------------------------

typedef struct BodyCap {
    JsInterp *interp;
    JsStr *body;
    bool json;
} BodyCap;

static JsValue response_body(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)args;
    (void)threw;
    (void)err;
    BodyCap *cap = (BodyCap *)cap_;
    JsObject *result = new_promise();
    if (!cap->json) {
        js_settle_promise(cap->interp, result, 1, js_str_val(cap->body));
        return js_obj_val(result);
    }
    JsValue parsed;
    if (!parse_json(js_sv(cap->body), &parsed)) js_settle_promise(cap->interp, result, 2, js_strc("invalid JSON response"));
    else js_settle_promise(cap->interp, result, 1, parsed);
    return js_obj_val(result);
}

static void put_body_methods(JsInterp *interp, JsObject *response, JsStr *body) {
    for (int json = 0; json < 2; json++) {
        BodyCap *cap = JS_CAP(BodyCap);
        cap->interp = interp;
        cap->body = body;
        cap->json = json != 0;
        js_put(response, json ? "json" : "text", js_make_native(response_body, cap));
    }
}

enum { H_GET, H_HAS, H_ENTRIES };

static JsValue headers_method(void *cap_, JsVals *values, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    GlobalCap *cap = (GlobalCap *)cap_;
    JsObject *headers = cap->obj;
    if (cap->which == H_ENTRIES) {
        JsObject *entries = js_obj_new();
        entries->is_array = true;
        JsObject *pair = js_obj_new();
        pair->is_array = true;
        js_put(pair, "0", js_strc("content-type"));
        js_put(pair, "1", js_get(headers, "content-type"));
        js_put(pair, "length", js_num(2));
        js_put(entries, "0", js_obj_val(pair));
        js_put(entries, "length", js_num(1));
        return js_obj_val(entries);
    }
    if (values->len == 0) return cap->which == H_GET ? js_null() : js_bool(false);
    Str key = js_str_to_str(js_display(values->items[0]));
    js_lower_ascii(&key);
    JsValue value = js_get_prop(headers, str_view(&key));
    str_free(&key);
    if (cap->which == H_HAS) return js_bool(value.type != JS_UNDEFINED);
    return value.type == JS_UNDEFINED ? js_null() : value;
}

static JsObject *make_headers(StrView url) {
    JsObject *headers = js_obj_new();
    const bool json = sv_ends_with(url, SV_LIT(".json"));
    js_put(headers, "content-type", js_strc(json ? "application/json" : "text/plain"));
    static const char *const kNames[] = {"get", "has", "entries"};
    for (int i = 0; i < 3; i++) {
        GlobalCap *cap = gcap(NULL, NULL, i);
        cap->obj = headers;
        js_put(headers, kNames[i], js_make_native(headers_method, cap));
    }
    return headers;
}

static bool same_origin_fetch(HtmlDoc *doc, StrView absolute, HtmlFetchResponse *fetched) {
    if (!html_have_url_fetcher() || !url_same_origin(absolute, str_view(&doc->resource_base_url))) return false;
    html_fetch_url(absolute, fetched);
    return true;
}

static JsValue fetch_native(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    GlobalCap *cap = (GlobalCap *)cap_;
    JsInterp *interp = cap->interp;
    HtmlDoc *doc = cap->doc;
    JsObject *promise = new_promise();
    if (args->len == 0 || args->items[0].type != JS_STRING || (!doc->resource_base_dir.len && !doc->resource_base_url.len)) {
        js_settle_promise(interp, promise, 2, js_strc("fetch requires a local document resource"));
        return js_obj_val(promise);
    }
    JsStr *url = args->items[0].str ? args->items[0].str : js_str_new(NULL, 0);
    if (doc->resource_base_url.len) {
        // A network document: resolve against its URL and go through the
        // host's fetcher hook. Same-origin only -- the page may talk to
        // the server it came from, nothing else (no CORS machinery here).
        Str absolute = url_resolve(str_view(&doc->resource_base_url), js_sv(url));
        HtmlFetchResponse fetched;
        html_fetch_response_init(&fetched);
        if (!same_origin_fetch(doc, str_view(&absolute), &fetched)) {
            js_settle_promise(interp, promise, 2, js_strc("fetch URL is outside the document origin"));
        } else if (fetched.status == 0) {
            Str msg = str_from_cstr("Failed to fetch: ");
            str_append(&msg, str_view(&fetched.error));
            js_settle_promise(interp, promise, 2, js_str_take(&msg));
        } else {
            JsObject *response = js_obj_new();
            js_put(response, "ok", js_bool(fetched.status >= 200 && fetched.status < 300));
            js_put(response, "status", js_num(fetched.status));
            js_put(response, "statusText", js_strc(fetched.status == 200 ? "OK" : (fetched.status == 404 ? "Not Found" : "")));
            js_put(response, "url", js_strs(fetched.url.len ? &fetched.url : &absolute));
            JsObject *headers = make_headers(str_view(&absolute));
            if (fetched.content_type.len) js_put(headers, "content-type", js_strs(&fetched.content_type));
            js_put(response, "headers", js_obj_val(headers));
            put_body_methods(interp, response, js_str_from_str(&fetched.body));
            js_settle_promise(interp, promise, 1, js_obj_val(response));
        }
        html_fetch_response_free(&fetched);
        str_free(&absolute);
        return js_obj_val(promise);
    }
    Str path = STR_INIT;
    if (!js_resolve_document_resource(str_view(&doc->resource_base_dir), js_sv(url), &path)) {
        str_free(&path);
        js_settle_promise(interp, promise, 2, js_strc("fetch URL is outside the document resource base"));
        return js_obj_val(promise);
    }
    Str body = STR_INIT;
    bool read = js_read_file(str_cstr(&path), &body);
    str_free(&path);
    JsObject *response = js_obj_new();
    if (!read) {
        js_put(response, "ok", js_bool(false));
        js_put(response, "status", js_num(404));
        js_put(response, "statusText", js_strc("Not Found"));
        js_put(response, "url", js_str_val(url));
        js_put(response, "headers", js_obj_val(make_headers(js_sv(url))));
        js_settle_promise(interp, promise, 1, js_obj_val(response));
        str_free(&body);
        return js_obj_val(promise);
    }
    js_put(response, "ok", js_bool(true));
    js_put(response, "status", js_num(200));
    js_put(response, "statusText", js_strc("OK"));
    js_put(response, "url", js_str_val(url));
    js_put(response, "headers", js_obj_val(make_headers(js_sv(url))));
    JsStr *body_str = js_str_from_str(&body);
    str_free(&body);
    put_body_methods(interp, response, body_str);
    js_settle_promise(interp, promise, 1, js_obj_val(response));
    return js_obj_val(promise);
}

enum { ES_CLOSE = 100 };

static JsValue event_source_close(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)args;
    (void)threw;
    (void)err;
    GlobalCap *cap = (GlobalCap *)cap_;
    js_put(cap->obj, "readyState", js_num(2));
    return js_undef();
}

// EventSource: Server-Sent Events aren't supported (no background streaming
// in this renderer). Return an inert, spec-shaped object so a page's SSE /
// live-reload client constructs without a ReferenceError and simply never
// receives events, instead of throwing on line 1 and killing the rest of its
// <script>. `new` on a native fn uses its return value (same as XHR below).
static JsValue event_source_ctor(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)cap_;
    (void)threw;
    (void)err;
    JsObject *es = js_obj_new();
    js_put(es, "url", args->len == 0 ? js_strc("") : js_str_val(js_display(args->items[0])));
    js_put(es, "readyState", js_num(0));  // CONNECTING -- never advances
    js_put(es, "withCredentials", js_bool(false));
    js_put(es, "addEventListener", js_make_native(noop_native, NULL));
    js_put(es, "removeEventListener", js_make_native(noop_native, NULL));
    GlobalCap *cap = gcap(NULL, NULL, ES_CLOSE);
    cap->obj = es;
    js_put(es, "close", js_make_native(event_source_close, cap));
    return js_obj_val(es);
}

enum { X_OPEN, X_SET_HEADER, X_ABORT, X_SEND };

static bool xhr_notify(JsInterp *interp, JsObject *xhr, const char *name, bool *threw, Str *error) {
    JsValue callback = js_get(xhr, name);
    if (!is_fn(callback)) return true;
    JsVals callback_args = {NULL, 0, 0};
    JsCompletion result = js_call_function(interp, callback.obj, &callback_args, NULL);
    if (!js_c_abrupt(result)) return true;
    *threw = true;
    err_display(error, result.value);
    return false;
}

static bool response_type_is_json(JsObject *xhr) {
    JsValue t = js_get(xhr, "responseType");
    return t.type == JS_STRING && sv_eq_cstr(js_sv(t.str), "json");
}

static JsValue xhr_method(void *cap_, JsVals *args, bool *threw, Str *error) {
    GlobalCap *cap = (GlobalCap *)cap_;
    JsInterp *interp = cap->interp;
    HtmlDoc *doc = cap->doc;
    JsObject *xhr = cap->obj;
    switch (cap->which) {
        case X_OPEN:
            if (args->len < 2) {
                *threw = true;
                err_set(error, "XMLHttpRequest.open requires method and URL");
                return js_undef();
            }
            js_put(xhr, "method", js_str_val(js_display(args->items[0])));
            js_put(xhr, "url", js_str_val(js_display(args->items[1])));
            js_put(xhr, "readyState", js_num(1));
            return js_undef();
        case X_SET_HEADER:
            return js_undef();
        case X_ABORT: {
            js_put(xhr, "readyState", js_num(0));
            js_put(xhr, "status", js_num(0));
            JsValue callback = js_get(xhr, "onabort");
            if (is_fn(callback)) {
                JsVals callback_args = {NULL, 0, 0};
                JsCompletion result = js_call_function(interp, callback.obj, &callback_args, NULL);
                if (js_c_abrupt(result)) {
                    *threw = true;
                    err_display(error, result.value);
                }
            }
            return js_undef();
        }
        default: {
            JsValue url = js_get(xhr, "url");
            Str path = STR_INIT;
            if (url.type == JS_STRING && doc->resource_base_url.len) {
                // Network document: same resolution and same-origin rule as fetch().
                Str absolute = url_resolve(str_view(&doc->resource_base_url), js_sv(url.str));
                HtmlFetchResponse fetched;
                html_fetch_response_init(&fetched);
                same_origin_fetch(doc, str_view(&absolute), &fetched);
                js_put(xhr, "status", js_num(fetched.status));
                js_put(xhr, "readyState", js_num(4));
                if (fetched.status != 0) {
                    js_put(xhr, "responseText", js_strs(&fetched.body));
                    js_put(xhr, "response", js_strs(&fetched.body));
                    if (response_type_is_json(xhr)) {
                        JsValue parsed;
                        if (parse_json(str_view(&fetched.body), &parsed)) js_put(xhr, "response", parsed);
                    }
                }
                html_fetch_response_free(&fetched);
                str_free(&absolute);
            } else if (url.type != JS_STRING || !js_resolve_document_resource(str_view(&doc->resource_base_dir), js_sv(url.str), &path)) {
                js_put(xhr, "status", js_num(0));
                js_put(xhr, "readyState", js_num(4));
            } else {
                Str body = STR_INIT;
                if (!js_read_file(str_cstr(&path), &body)) {
                    js_put(xhr, "status", js_num(404));
                    js_put(xhr, "readyState", js_num(4));
                } else {
                    js_put(xhr, "status", js_num(200));
                    js_put(xhr, "responseText", js_strs(&body));
                    js_put(xhr, "response", js_strs(&body));
                    js_put(xhr, "readyState", js_num(4));
                    if (response_type_is_json(xhr)) {
                        JsValue parsed;
                        if (parse_json(str_view(&body), &parsed)) js_put(xhr, "response", parsed);
                    }
                }
                str_free(&body);
            }
            str_free(&path);
            if (!xhr_notify(interp, xhr, "onreadystatechange", threw, error)) return js_undef();
            JsValue status = js_get(xhr, "status");
            if (status.type == JS_NUMBER && js_get(xhr, "status").num >= 200 && js_get(xhr, "status").num < 300) xhr_notify(interp, xhr, "onload", threw, error);
            else xhr_notify(interp, xhr, "onerror", threw, error);
            return js_undef();
        }
    }
}

static JsValue xhr_ctor(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)args;
    (void)threw;
    (void)err;
    GlobalCap *ctor = (GlobalCap *)cap_;
    JsObject *xhr = js_obj_new();
    js_put(xhr, "readyState", js_num(0));
    js_put(xhr, "status", js_num(0));
    js_put(xhr, "responseText", js_strc(""));
    js_put(xhr, "response", js_null());
    js_put(xhr, "responseType", js_strc(""));
    static const char *const kNames[] = {"open", "setRequestHeader", "abort", "send"};
    for (int i = 0; i < 4; i++) {
        GlobalCap *cap = gcap(ctor->interp, ctor->doc, i);
        cap->obj = xhr;
        js_put(xhr, kNames[i], js_make_native(xhr_method, cap));
    }
    return js_obj_val(xhr);
}

// ---- RegExp, Map/Set, Symbol, Proxy -----------------------------------------------

static JsValue regexp_ctor(void *cap_, JsVals *args, bool *threw, Str *err) {
    GlobalCap *cap = (GlobalCap *)cap_;
    JsStr *pattern = args->len == 0 ? js_str_new(NULL, 0) : js_display(args->items[0]);
    JsStr *flags = args->len < 2 || args->items[1].type == JS_UNDEFINED ? js_str_new(NULL, 0) : js_display(args->items[1]);
    if (args->len && args->items[0].type == JS_OBJECT && args->items[0].obj && args->items[0].obj->is_regexp) {
        pattern = js_display(js_get(args->items[0].obj, "source"));
        if (args->len < 2 || args->items[1].type == JS_UNDEFINED) flags = js_display(js_get(args->items[0].obj, "flags"));
    }
    return js_new_regexp(cap->obj, js_sv(pattern), js_sv(flags), false, threw, err);
}

static JsValue collection_ctor(void *cap_, JsVals *args, bool *threw, Str *err) {
    GlobalCap *cap = (GlobalCap *)cap_;
    const bool set = cap->which != 0;
    JsObject *collection = js_obj_new();
    collection->is_map = !set;
    collection->is_set = set;
    if (args->len && args->items[0].type != JS_NULL && args->items[0].type != JS_UNDEFINED) {
        if (args->items[0].type != JS_OBJECT || !args->items[0].obj || !args->items[0].obj->is_array) {
            *threw = true;
            err_set(err, "collection initializer requires an array");
            return js_undef();
        }
        JsObject *list = args->items[0].obj;
        for (long i = 0; i < js_array_length(list); ++i) {
            char buf[24];
            JsValue entry = js_get_prop(list, js_index_key(i, buf));
            JsVals *entries = &collection->collection_entries;
            if (set) {
                bool exists = false;
                for (size_t k = 0; k + 1 < entries->len; k += 2)
                    if (js_strict_equals(entries->items[k], entry)) exists = true;
                if (!exists) {
                    js_vals_push(entries, entry);
                    js_vals_push(entries, entry);
                }
            } else if (entry.type == JS_OBJECT && entry.obj && entry.obj->is_array) {
                JsValue key = js_get(entry.obj, "0");
                JsValue value = js_get(entry.obj, "1");
                js_vals_push(entries, key);
                js_vals_push(entries, value);
            }
        }
    }
    return js_obj_val(collection);
}

static JsValue symbol_ctor(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)cap_;
    (void)threw;
    (void)err;
    JsObject *value = js_obj_new();
    value->is_symbol = true;
    js_put(value, "description", args->len == 0 ? js_strc("") : js_str_val(js_display(args->items[0])));
    return js_obj_val(value);
}

static JsValue symbol_registry_native(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    GlobalCap *cap = (GlobalCap *)cap_;
    JsProps *registry = (JsProps *)(void *)cap->obj;  // name -> symbol
    if (cap->which == 0) {  // Symbol.for
        JsStr *name = args->len == 0 ? js_str_from_cstr("undefined") : js_display(args->items[0]);
        JsValue *entry = js_props_slot_str(registry, name);
        if (!entry->obj) {
            JsObject *symbol = js_obj_new();
            symbol->is_symbol = true;
            Str key = str_from_cstr("@@for:");
            str_append(&key, js_sv(name));
            symbol->symbol_key = js_str_from_str(&key);
            str_free(&key);
            js_put(symbol, "description", js_str_val(name));
            entry = js_props_slot_str(registry, name);
            *entry = js_obj_val(symbol);
        }
        return js_obj_val(entry->obj);
    }
    if (args->len && args->items[0].type == JS_OBJECT)
        for (size_t i = 0; i < registry->len; i++)
            if (registry->entries[i].alive && registry->entries[i].value.obj == args->items[0].obj) return js_str_val(registry->entries[i].key);
    return js_undef();
}

static JsValue proxy_ctor(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)cap_;
    if (args->len < 2 || args->items[0].type != JS_OBJECT || !args->items[0].obj || args->items[1].type != JS_OBJECT || !args->items[1].obj) {
        *threw = true;
        err_set(err, "Proxy requires target and handler objects");
        return js_undef();
    }
    JsObject *proxy = js_obj_new();
    proxy->proxy_target = args->items[0].obj;
    proxy->proxy_handler = args->items[1].obj;
    return js_obj_val(proxy);
}

// ---- errors ------------------------------------------------------------------------

static JsValue error_ctor(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    GlobalCap *cap = (GlobalCap *)cap_;
    JsObject *error = js_obj_new();
    error->prototype = cap->obj;
    js_put(error, "name", js_str_val(cap->str));
    JsStr *message = args->len == 0 ? js_str_new(NULL, 0) : js_display(args->items[0]);
    js_put(error, "message", js_str_val(message));
    Str stack = js_str_to_str(cap->str);
    str_append_cstr(&stack, ": ");
    str_append(&stack, js_sv(args->len == 0 ? NULL : js_display(args->items[0])));
    js_put(error, "stack", js_str_take(&stack));
    return js_obj_val(error);
}

static JsValue make_error(JsObject *error_root, const char *name) {
    JsObject *proto = error_root;
    if (strcmp(name, "Error") != 0) {
        proto = js_obj_new();
        proto->prototype = error_root;
    }
    js_put(proto, "name", js_strc(name));
    GlobalCap *cap = gcap(NULL, NULL, 0);
    cap->obj = proto;
    cap->str = js_str_from_cstr(name);
    JsValue ctor = js_make_native(error_ctor, cap);
    js_put(ctor.obj, "prototype", js_obj_val(proto));
    js_put(proto, "constructor", ctor);
    return ctor;
}

// Engine failures are raised as bare message strings; at a catch site they
// become the Error object script code expects (JsInterp.wrap_thrown).
static JsValue wrap_thrown_native(void *cap_, JsVals *args, bool *threw, Str *err) {
    GlobalCap *cap = (GlobalCap *)cap_;
    JsValue thrown = args->items[0];
    StrView message = js_sv(thrown.str);
    JsObject *ctor = sv_find(message, SV_LIT("is not defined"), 0) != SV_NPOS ? cap->obj3
                     : (sv_find(message, SV_LIT("is not a"), 0) != SV_NPOS || sv_find(message, SV_LIT("not callable"), 0) != SV_NPOS ||
                        sv_find(message, SV_LIT("of non-object"), 0) != SV_NPOS || sv_find(message, SV_LIT("of undefined"), 0) != SV_NPOS ||
                        sv_find(message, SV_LIT("of null"), 0) != SV_NPOS)
                         ? cap->obj2
                         : cap->obj;
    return ctor->native(ctor->native_cap, args, threw, err);
}

// ---- small globals -------------------------------------------------------------------

enum { G_IS_NAN, G_IS_FINITE, G_STRING, G_FROM_CHAR_CODE, G_BOOLEAN, G_FUNCTION, G_ENCODE_URI, G_DECODE_URI };

static uint32_t d2u32(double d) {
    // static_cast<uint32_t>(double): x86-64 clang converts through int64.
    if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0)) return 0;
    return (uint32_t)(uint64_t)(int64_t)d;
}

static JsValue small_global(void *cap_, JsVals *args, bool *threw, Str *err) {
    GlobalCap *cap = (GlobalCap *)cap_;
    switch (cap->which) {
        case G_IS_NAN:
            return js_bool(args->len == 0 || isnan(js_to_number(args->items[0])));
        case G_IS_FINITE:
            return js_bool(args->len && isfinite(js_to_number(args->items[0])));
        case G_STRING:
            return args->len == 0 ? js_strc("") : js_str_val(js_display(args->items[0]));
        case G_FROM_CHAR_CODE: {
            Str out = STR_INIT;
            for (size_t i = 0; i < args->len; i++) {
                const uint32_t cp = d2u32(js_to_number(args->items[i]));
                if (cp < 0x80) str_push(&out, (char)cp);
                else if (cp < 0x800) {
                    str_push(&out, (char)(0xC0 | (cp >> 6)));
                    str_push(&out, (char)(0x80 | (cp & 0x3F)));
                } else {
                    str_push(&out, (char)(0xE0 | (cp >> 12)));
                    str_push(&out, (char)(0x80 | ((cp >> 6) & 0x3F)));
                    str_push(&out, (char)(0x80 | (cp & 0x3F)));
                }
            }
            return js_str_take(&out);
        }
        case G_BOOLEAN:
            return js_bool(args->len && js_truthy(args->items[0]));
        case G_FUNCTION:
            *threw = true;
            err_set(err, "Function() from source text is not supported");
            return js_undef();
        case G_ENCODE_URI:
        default: {
            JsStr *in_str = args->len == 0 ? js_str_from_cstr("undefined") : js_display(args->items[0]);
            StrView in = js_sv(in_str);
            Str out = STR_INIT;
            if (cap->which == G_ENCODE_URI) {
                static const char *hex = "0123456789ABCDEF";
                for (size_t i = 0; i < in.len; i++) {
                    const char raw = in.ptr[i];
                    const unsigned char c = (unsigned char)raw;
                    if (isalnum(c) || (raw && strchr("-_.!~*'()", raw))) str_push(&out, raw);
                    else {
                        str_push(&out, '%');
                        str_push(&out, hex[c >> 4]);
                        str_push(&out, hex[c & 15]);
                    }
                }
            } else {
                for (size_t i = 0; i < in.len; ++i) {
                    if (in.ptr[i] == '%' && i + 2 < in.len && isxdigit((unsigned char)in.ptr[i + 1]) && isxdigit((unsigned char)in.ptr[i + 2])) {
                        char hexbuf[3] = {in.ptr[i + 1], in.ptr[i + 2], 0};
                        str_push(&out, (char)strtol(hexbuf, NULL, 16));
                        i += 2;
                    } else
                        str_push(&out, in.ptr[i]);
                }
            }
            return js_str_take(&out);
        }
    }
}

// ---- Date ------------------------------------------------------------------------------

static double now_ms(void) { return (double)(js_system_now_ns() / 1000000); }

static int wrap_sub_1900(int year) { return (int)((unsigned)year - 1900u); }

static JsValue date_ctor(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    GlobalCap *cap = (GlobalCap *)cap_;
    if (cap->which == 1) return js_num(now_ms());  // Date.now
    JsObject *date = js_obj_new();
    date->is_date = true;
    date->prototype = cap->obj;
    if (args->len == 0) date->date_ms = now_ms();
    else if (args->len == 1 && args->items[0].type == JS_STRING) {
        struct tm tm;
        memset(&tm, 0, sizeof tm);
        int ms = 0;
        StrView text = js_sv(args->items[0].str);
        int y = 0, mo = 1, d = 1, h = 0, mi = 0, sec = 0;
        const int got = sscanf(text.ptr, "%d-%d-%dT%d:%d:%d.%d", &y, &mo, &d, &h, &mi, &sec, &ms);
        if (got >= 3) {
            tm.tm_year = wrap_sub_1900(y);
            tm.tm_mon = (int)((unsigned)mo - 1u);
            tm.tm_mday = d;
            tm.tm_hour = h;
            tm.tm_min = mi;
            tm.tm_sec = sec;
            const bool utc = got == 3 || (text.len && text.ptr[text.len - 1] == 'Z');
            tm.tm_isdst = -1;
            const time_t t = utc ? timegm(&tm) : mktime(&tm);
            date->date_ms = (double)t * 1000.0 + ms;
        } else
            date->date_ms = nan("");
    } else if (args->len == 1)
        date->date_ms = js_to_number(args->items[0]);
    else {
        struct tm tm;
        memset(&tm, 0, sizeof tm);
        tm.tm_year = wrap_sub_1900(js_d2i(js_to_number(args->items[0])));
        tm.tm_mon = js_d2i(js_to_number(args->items[1]));
        tm.tm_mday = args->len > 2 ? js_d2i(js_to_number(args->items[2])) : 1;
        tm.tm_hour = args->len > 3 ? js_d2i(js_to_number(args->items[3])) : 0;
        tm.tm_min = args->len > 4 ? js_d2i(js_to_number(args->items[4])) : 0;
        tm.tm_sec = args->len > 5 ? js_d2i(js_to_number(args->items[5])) : 0;
        tm.tm_isdst = -1;
        date->date_ms = (double)mktime(&tm) * 1000.0 + (args->len > 6 ? js_to_number(args->items[6]) : 0);
    }
    return js_obj_val(date);
}

// ---- Reflect, JSON ----------------------------------------------------------------------

enum { R_GET, R_SET, R_HAS, R_DELETE, R_OWN_KEYS, J_PARSE, J_STRINGIFY };

static bool obj_arg(const JsVals *args, size_t i) { return args->len > i && args->items[i].type == JS_OBJECT && args->items[i].obj; }

static JsValue reflect_json(void *cap_, JsVals *args, bool *threw, Str *err) {
    GlobalCap *cap = (GlobalCap *)cap_;
    switch (cap->which) {
        case R_GET:
            return args->len < 2 || !obj_arg(args, 0) ? js_undef() : js_get_prop(args->items[0].obj, js_sv(js_display(args->items[1])));
        case R_SET:
            if (args->len < 3 || !obj_arg(args, 0)) return js_bool(false);
            js_set_prop(args->items[0].obj, js_sv(js_display(args->items[1])), args->items[2]);
            return js_bool(true);
        case R_HAS:
            if (args->len < 2 || !obj_arg(args, 0)) return js_bool(false);
            return js_bool(js_get_prop(args->items[0].obj, js_sv(js_display(args->items[1]))).type != JS_UNDEFINED);
        case R_DELETE:
            if (args->len < 2 || !obj_arg(args, 0) || args->items[0].obj->frozen) return js_bool(false);
            js_props_erase(&args->items[0].obj->props, js_sv(js_display(args->items[1])));
            return js_bool(true);
        case R_OWN_KEYS: {
            JsObject *result = js_obj_new();
            result->is_array = true;
            if (obj_arg(args, 0)) {
                size_t index = 0;
                JsObject *o = args->items[0].obj;
                for (size_t i = 0; i < o->props.len; i++) {
                    if (!o->props.entries[i].alive) continue;
                    char buf[24];
                    js_props_set(&result->props, js_index_key((long)index++, buf), js_str_val(o->props.entries[i].key));
                }
                js_put(result, "length", js_num((double)index));
            } else
                js_put(result, "length", js_num(0));
            return js_obj_val(result);
        }
        case J_PARSE: {
            if (args->len == 0) {
                *threw = true;
                err_set(err, "JSON.parse requires text");
                return js_undef();
            }
            JsValue parsed;
            if (!parse_json(js_sv(js_display(args->items[0])), &parsed)) {
                *threw = true;
                err_set(err, "invalid JSON");
                return js_undef();
            }
            return parsed;
        }
        default: {
            if (args->len == 0) return js_undef();
            Str indent = STR_INIT;
            if (args->len > 2) {
                if (args->items[2].type == JS_NUMBER) {
                    size_t n = (size_t)js_maxd(0.0, js_mind(10.0, args->items[2].num));
                    for (size_t i = 0; i < n; i++) str_push(&indent, ' ');
                } else if (args->items[2].type == JS_STRING) {
                    StrView s = js_sv(args->items[2].str);
                    str_append(&indent, sv_make(s.ptr, s.len < 10 ? s.len : 10));
                }
            }
            Str out = STR_INIT;
            bool ok = js_json_stringify(cap->interp, args->items[0], str_view(&indent), SV_LIT(""), &out, threw, err, 0);
            str_free(&indent);
            if (!ok) {
                str_free(&out);
                return js_undef();
            }
            return js_str_take(&out);
        }
    }
}

// ---- Array ---------------------------------------------------------------------------

enum { A_CTOR, A_IS_ARRAY, A_OF, A_FROM };

static JsValue array_native(void *cap_, JsVals *args, bool *threw, Str *error) {
    GlobalCap *cap = (GlobalCap *)cap_;
    switch (cap->which) {
        case A_CTOR:
            // Array(n) makes n holes; any other argument list is the elements.
            if (args->len == 1 && args->items[0].type == JS_NUMBER) {
                JsObject *array = js_obj_new();
                array->is_array = true;
                js_put(array, "length", js_num(js_maxd(0.0, floor(args->items[0].num))));
                return js_obj_val(array);
            }
            return js_make_array(args->items, args->len);
        case A_IS_ARRAY:
            return js_bool(obj_arg(args, 0) && args->items[0].obj->is_array);
        case A_OF:
            return js_make_array(args->items, args->len);
        default: {
            JsInterp *interp = cap->interp;
            JsVals items = {NULL, 0, 0};
            JsObject *o = obj_arg(args, 0) ? args->items[0].obj : NULL;
            if (o && !o->is_array && !o->is_map && !o->is_set && !o->is_list_iterator && js_get(o, "@@iterator").type == JS_UNDEFINED &&
                js_get(o, "next").type == JS_UNDEFINED) {
                // Array-like: {length, 0: ..., 1: ...}
                const double length = js_to_number(js_get(o, "length"));
                const long n = js_d2l(isnan(length) ? 0 : length);
                for (long i = 0; i < n; ++i) {
                    char buf[24];
                    js_vals_push(&items, js_get_prop(o, js_index_key(i, buf)));
                }
            } else if (args->len && args->items[0].type != JS_UNDEFINED && args->items[0].type != JS_NULL) {
                if (!js_iterate_values(interp, args->items[0], &items, error)) {
                    *threw = true;
                    return js_undef();
                }
            }
            if (args->len > 1 && is_fn(args->items[1])) {
                for (size_t i = 0; i < items.len; ++i) {
                    JsVals call_args = {NULL, 0, 0};
                    js_vals_push(&call_args, items.items[i]);
                    js_vals_push(&call_args, js_num((double)i));
                    JsCompletion mapped = js_call_function(interp, args->items[1].obj, &call_args, NULL);
                    if (js_c_abrupt(mapped)) {
                        *threw = true;
                        err_display(error, mapped.value);
                        return js_undef();
                    }
                    items.items[i] = mapped.value;
                }
            }
            return js_make_array(items.items, items.len);
        }
    }
}

// X.prototype.method: re-enters the builtin member lookup with the call's
// receiver, so `Array.prototype.slice.call(arguments, 1)` and
// `String.prototype.trim.call(s)` reach the same code `a.slice(1)` does.
static JsValue shim_method(void *cap_, JsVals *args, bool *threw, Str *error) {
    GlobalCap *cap = (GlobalCap *)cap_;
    const JsValue self = js_native_this();
    JsCompletion method = js_member_get(cap->interp, self, js_sv(cap->str));
    if (js_c_abrupt(method) || !is_fn(method.value) || !method.value.obj->native) {
        *threw = true;
        str_set(error, js_sv(cap->str));
        str_append_cstr(error, " called on an incompatible receiver");
        return js_undef();
    }
    JsCompletion called = js_call_function(cap->interp, method.value.obj, args, &self);
    if (js_c_abrupt(called)) {
        *threw = true;
        err_display(error, called.value);
        return js_undef();
    }
    return called.value;
}

static JsObject *make_shim_proto(JsInterp *interp, const char *const *names, size_t n) {
    JsObject *proto = js_obj_new();
    for (size_t i = 0; i < n; i++) {
        GlobalCap *cap = gcap(interp, NULL, 0);
        cap->str = js_str_from_cstr(names[i]);
        js_put(proto, names[i], js_make_native(shim_method, cap));
        js_nonenum_add(proto, sv_from_cstr(names[i]));
    }
    return proto;
}

// ---- Object ----------------------------------------------------------------------------

enum {
    O_CTOR,
    O_KEYS,
    O_VALUES,
    O_ENTRIES,
    O_ASSIGN,
    O_CREATE,
    O_GET_PROTOTYPE_OF,
    O_SET_PROTOTYPE_OF,
    O_FREEZE,
    O_DEFINE_PROPERTY,
    O_DEFINE_PROPERTIES,
    O_GET_OWN_PROPERTY_DESCRIPTOR,
    O_FROM_ENTRIES,
    O_GET_OWN_PROPERTY_NAMES,
    O_GET_OWN_PROPERTY_SYMBOLS,
    O_IS,
    O_IS_FROZEN,
    O_SEAL,
    O_IS_EXTENSIBLE,
    OP_HAS_OWN_PROPERTY,
    OP_PROPERTY_IS_ENUMERABLE,
    OP_IS_PROTOTYPE_OF,
    OP_TO_STRING,
    OP_VALUE_OF,
};

static JsValue object_native(void *cap_, JsVals *args, bool *threw, Str *error) {
    GlobalCap *cap = (GlobalCap *)cap_;
    JsInterp *interp = cap->interp;
    char buf[24];
    switch (cap->which) {
        case O_CTOR:
            if (obj_arg(args, 0)) return args->items[0];
            return js_obj_val(js_obj_new());
        case O_KEYS:
        case O_VALUES:
        case O_ENTRIES: {
            JsVals values = {NULL, 0, 0};
            if (obj_arg(args, 0)) {
                JsObject *o = args->items[0].obj;
                JsPtrs keys;
                js_enumerable_keys(o, &keys);
                for (size_t k = 0; k < keys.len; k++) {
                    JsStr *key = (JsStr *)keys.items[k];
                    JsValue value = js_get_prop(o, js_sv(key));
                    if (cap->which == O_KEYS) js_vals_push(&values, js_str_val(key));
                    else if (cap->which == O_VALUES) js_vals_push(&values, value);
                    else {
                        JsValue pair[2] = {js_str_val(key), value};
                        js_vals_push(&values, js_make_array(pair, 2));
                    }
                }
            }
            return js_make_array(values.items, values.len);
        }
        case O_ASSIGN:
            if (!obj_arg(args, 0)) return js_undef();
            for (size_t i = 1; i < args->len; ++i)
                if (args->items[i].type == JS_OBJECT && args->items[i].obj) {
                    JsPtrs keys;
                    js_enumerable_keys(args->items[i].obj, &keys);
                    for (size_t k = 0; k < keys.len; k++) {
                        JsStr *key = (JsStr *)keys.items[k];
                        js_set_prop(args->items[0].obj, js_sv(key), js_get_prop(args->items[i].obj, js_sv(key)));
                    }
                }
            return args->items[0];
        case O_CREATE: {
            JsObject *object = js_obj_new();
            if (args->len && args->items[0].type == JS_OBJECT) object->prototype = args->items[0].obj;
            return js_obj_val(object);
        }
        case O_GET_PROTOTYPE_OF: {
            if (!obj_arg(args, 0)) return js_null();
            JsObject *o = args->items[0].obj;
            if (o->prototype && !o->is_class) return js_obj_val(o->prototype);
            if (o->is_class) return o->super_class ? js_obj_val(o->super_class) : js_builtin_proto_lookup_object(interp, "Function");
            if (o->is_array) return js_builtin_proto_lookup_object(interp, "Array");
            if (o->is_function) return js_builtin_proto_lookup_object(interp, "Function");
            return js_null();
        }
        case O_SET_PROTOTYPE_OF:
            if (args->len < 2 || !obj_arg(args, 0)) return js_undef();
            args->items[0].obj->prototype = args->items[1].type == JS_OBJECT ? args->items[1].obj : NULL;
            return args->items[0];
        case O_FREEZE:
            if (obj_arg(args, 0)) args->items[0].obj->frozen = true;
            return args->len == 0 ? js_undef() : args->items[0];
        case O_DEFINE_PROPERTY: {
            if (args->len < 3 || !obj_arg(args, 0)) return js_undef();
            JsStr *key_str = js_property_key_str(args->items[1]);
            StrView key = js_sv(key_str);
            JsObject *target = args->items[0].obj;
            if (args->items[2].type == JS_OBJECT && args->items[2].obj) {
                JsObject *descriptor = args->items[2].obj;
                if (!js_truthy(js_get(descriptor, "enumerable"))) js_nonenum_add(target, key);
                else js_nonenum_erase(target, key);
                if (js_has_own(descriptor, "value") && js_get(descriptor, "value").type == JS_UNDEFINED) *js_props_slot_str(&target->props, key_str) = js_undef();
                JsValue getter = js_get(descriptor, "get"), setter = js_get(descriptor, "set");
                if (is_fn(getter)) js_accessor_set(&target->getters, key, getter.obj);
                if (is_fn(setter)) js_accessor_set(&target->setters, key, setter.obj);
                JsValue value = js_get(descriptor, "value");
                if (value.type != JS_UNDEFINED) js_set_prop(target, key, value);
            }
            return args->items[0];
        }
        case O_DEFINE_PROPERTIES: {
            if (args->len < 2 || !obj_arg(args, 0) || !obj_arg(args, 1)) return js_undef();
            JsObject *target = args->items[0].obj, *source = args->items[1].obj;
            for (size_t i = 0; i < source->props.len; i++) {
                if (!source->props.entries[i].alive) continue;
                JsValue entry = source->props.entries[i].value;
                JsStr *key = source->props.entries[i].key;
                if (entry.type != JS_OBJECT || !entry.obj) continue;
                JsValue getter = js_get(entry.obj, "get"), setter = js_get(entry.obj, "set"), value = js_get(entry.obj, "value");
                if (is_fn(getter)) js_accessor_set(&target->getters, js_sv(key), getter.obj);
                if (is_fn(setter)) js_accessor_set(&target->setters, js_sv(key), setter.obj);
                if (value.type != JS_UNDEFINED) js_set_prop(target, js_sv(key), value);
            }
            return args->items[0];
        }
        case O_GET_OWN_PROPERTY_DESCRIPTOR: {
            if (args->len < 2 || !obj_arg(args, 0)) return js_undef();
            JsObject *o = args->items[0].obj;
            JsStr *key_str = js_display(args->items[1]);
            StrView key = js_sv(key_str);
            JsValue *value = js_props_get(&o->props, key);
            JsObject *getter = js_accessor_get(o->getters, key), *setter = js_accessor_get(o->setters, key);
            bool has_getter = o->getters && js_props_has(o->getters, key), has_setter = o->setters && js_props_has(o->setters, key);
            if (!value && !has_getter && !has_setter) return js_undef();
            JsObject *descriptor = js_obj_new();
            if (value) js_put(descriptor, "value", *value);
            if (has_getter) js_put(descriptor, "get", js_obj_val(getter));
            if (has_setter) js_put(descriptor, "set", js_obj_val(setter));
            js_put(descriptor, "enumerable", js_bool(!js_nonenum_has(o, key)));
            js_put(descriptor, "writable", js_bool(!o->frozen));
            js_put(descriptor, "configurable", js_bool(!o->frozen));
            return js_obj_val(descriptor);
        }
        case O_FROM_ENTRIES: {
            JsObject *result = js_obj_new();
            JsVals pairs = {NULL, 0, 0};
            if (args->len && !js_iterate_values(interp, args->items[0], &pairs, error)) {
                *threw = true;
                return js_undef();
            }
            for (size_t i = 0; i < pairs.len; i++)
                if (pairs.items[i].type == JS_OBJECT && pairs.items[i].obj) {
                    JsValue value = js_get(pairs.items[i].obj, "1");
                    JsStr *key = js_property_key_str(js_get(pairs.items[i].obj, "0"));
                    *js_props_slot_str(&result->props, key) = value;
                }
            return js_obj_val(result);
        }
        case O_GET_OWN_PROPERTY_NAMES: {
            JsVals names = {NULL, 0, 0};
            if (obj_arg(args, 0)) {
                JsObject *o = args->items[0].obj;
                for (size_t i = 0; i < o->props.len; i++)
                    if (o->props.entries[i].alive && !js_is_hidden_key(js_sv(o->props.entries[i].key))) js_vals_push(&names, js_str_val(o->props.entries[i].key));
            }
            return js_make_array(names.items, names.len);
        }
        case O_GET_OWN_PROPERTY_SYMBOLS:
            return js_make_array(NULL, 0);
        case O_IS: {
            const JsValue a = arg_or_undef(args, 0), b = arg_or_undef(args, 1);
            if (a.type == JS_NUMBER && b.type == JS_NUMBER) {
                if (isnan(a.num) && isnan(b.num)) return js_bool(true);
                if (a.num == 0 && b.num == 0) return js_bool(!signbit(a.num) == !signbit(b.num));
            }
            return js_bool(js_strict_equals(a, b));
        }
        case O_IS_FROZEN:
            return js_bool(args->len == 0 || args->items[0].type != JS_OBJECT || !args->items[0].obj || args->items[0].obj->frozen);
        case O_SEAL:
            return args->len == 0 ? js_undef() : args->items[0];
        case O_IS_EXTENSIBLE:
            return js_bool(obj_arg(args, 0) && !args->items[0].obj->frozen);
        case OP_HAS_OWN_PROPERTY: {
            const JsValue self = js_native_this();
            if (args->len == 0 || self.type != JS_OBJECT || !self.obj) return js_bool(false);
            Str scratch = STR_INIT;
            StrView key = js_property_key(args->items[0], &scratch);
            bool has = js_props_has(&self.obj->props, key) || (self.obj->getters && js_props_has(self.obj->getters, key)) ||
                       (self.obj->setters && js_props_has(self.obj->setters, key));
            str_free(&scratch);
            return js_bool(has);
        }
        case OP_PROPERTY_IS_ENUMERABLE: {
            const JsValue self = js_native_this();
            if (args->len == 0 || self.type != JS_OBJECT || !self.obj) return js_bool(false);
            Str scratch = STR_INIT;
            StrView key = js_property_key(args->items[0], &scratch);
            bool result = js_props_has(&self.obj->props, key) && !js_nonenum_has(self.obj, key);
            str_free(&scratch);
            return js_bool(result);
        }
        case OP_IS_PROTOTYPE_OF: {
            const JsValue self = js_native_this();
            if (!obj_arg(args, 0) || self.type != JS_OBJECT) return js_bool(false);
            for (JsObject *cur = args->items[0].obj->prototype; cur; cur = cur->prototype)
                if (cur == self.obj) return js_bool(true);
            return js_bool(false);
        }
        case OP_TO_STRING: {
            const JsValue self = js_native_this();
            switch (self.type) {
                case JS_UNDEFINED:
                    return js_strc("[object Undefined]");
                case JS_NULL:
                    return js_strc("[object Null]");
                case JS_NUMBER:
                    return js_strc("[object Number]");
                case JS_STRING:
                    return js_strc("[object String]");
                case JS_BOOLEAN:
                    return js_strc("[object Boolean]");
                case JS_OBJECT:
                    break;
            }
            if (!self.obj) return js_strc("[object Object]");
            if (self.obj->is_array) return js_strc("[object Array]");
            if (self.obj->is_function || self.obj->is_class) return js_strc("[object Function]");
            if (self.obj->is_date) return js_strc("[object Date]");
            if (self.obj->is_regexp) return js_strc("[object RegExp]");
            if (js_has_own(self.obj, "message") && js_has_own(self.obj, "stack")) return js_strc("[object Error]");
            return js_strc("[object Object]");
        }
        default:
            (void)buf;
            return js_native_this();
    }
}

// ---- Math, Number ----------------------------------------------------------------------

enum {
    M_ABS,
    M_FLOOR,
    M_CEIL,
    M_ROUND,
    M_MIN,
    M_MAX,
    M_SQRT,
    M_CBRT,
    M_SIN,
    M_COS,
    M_TAN,
    M_ASIN,
    M_ACOS,
    M_ATAN,
    M_EXP,
    M_LOG,
    M_LOG2,
    M_LOG10,
    M_TRUNC,
    M_SIGN,
    M_ATAN2,
    M_POW,
    M_HYPOT,
    M_RANDOM,
    N_IS_NAN,
    N_IS_FINITE,
    N_IS_INTEGER,
    N_PARSE_INT,
    N_PARSE_FLOAT,
    N_CTOR,
    N_IS_SAFE_INTEGER,
};

static JsValue math_native(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    GlobalCap *cap = (GlobalCap *)cap_;
    const int which = cap->which;
    if (which <= M_SIGN && which != M_MIN && which != M_MAX) {
        if (args->len == 0) return js_num(nan(""));
        double v = js_to_number(args->items[0]);
        switch (which) {
            case M_ABS: return js_num(fabs(v));
            case M_FLOOR: return js_num(floor(v));
            case M_CEIL: return js_num(ceil(v));
            case M_ROUND: return js_num(floor(v + 0.5));
            case M_SQRT: return js_num(sqrt(v));
            case M_CBRT: return js_num(cbrt(v));
            case M_SIN: return js_num(sin(v));
            case M_COS: return js_num(cos(v));
            case M_TAN: return js_num(tan(v));
            case M_ASIN: return js_num(asin(v));
            case M_ACOS: return js_num(acos(v));
            case M_ATAN: return js_num(atan(v));
            case M_EXP: return js_num(exp(v));
            case M_LOG: return js_num(log(v));
            case M_LOG2: return js_num(log2(v));
            case M_LOG10: return js_num(log10(v));
            case M_TRUNC: return js_num(trunc(v));
            default: return js_num(isnan(v) ? v : (v > 0 ? 1.0 : (v < 0 ? -1.0 : v)));
        }
    }
    switch (which) {
        case M_MIN: {
            double result = HUGE_VAL;
            for (size_t i = 0; i < args->len; i++) result = js_mind(result, js_to_number(args->items[i]));
            return js_num(result);
        }
        case M_MAX: {
            double result = -HUGE_VAL;
            for (size_t i = 0; i < args->len; i++) result = js_maxd(result, js_to_number(args->items[i]));
            return js_num(result);
        }
        case M_ATAN2:
            return js_num(args->len < 2 ? nan("") : atan2(js_to_number(args->items[0]), js_to_number(args->items[1])));
        case M_POW:
            return js_num(args->len < 2 ? nan("") : pow(js_to_number(args->items[0]), js_to_number(args->items[1])));
        case M_HYPOT: {
            double sum = 0;
            for (size_t i = 0; i < args->len; i++) {
                double v = js_to_number(args->items[i]);
                sum += v * v;
            }
            return js_num(sqrt(sum));
        }
        case M_RANDOM:
            return js_num((double)rand() / ((double)RAND_MAX + 1.0));
        case N_IS_NAN:
            return js_bool(args->len && args->items[0].type == JS_NUMBER && isnan(args->items[0].num));
        case N_IS_FINITE:
            return js_bool(args->len && args->items[0].type == JS_NUMBER && isfinite(args->items[0].num));
        case N_IS_INTEGER:
            return js_bool(args->len && args->items[0].type == JS_NUMBER && isfinite(args->items[0].num) && floor(args->items[0].num) == args->items[0].num);
        case N_IS_SAFE_INTEGER:
            return js_bool(args->len && args->items[0].type == JS_NUMBER && isfinite(args->items[0].num) && floor(args->items[0].num) == args->items[0].num &&
                           fabs(args->items[0].num) <= 9007199254740991.0);
        case N_PARSE_INT:
        case N_PARSE_FLOAT: {
            if (args->len == 0) return js_num(nan(""));
            JsStr *text_str = js_display(args->items[0]);
            const char *text = js_str_chars(text_str);
            char *end = NULL;
            double value;
            if (which == N_PARSE_INT) {
                int radix = args->len > 1 ? js_d2i(js_to_number(args->items[1])) : 10;
                value = (double)strtol(text, &end, radix);
            } else
                value = strtod(text, &end);
            return end == text ? js_num(nan("")) : js_num(value);
        }
        default:
            return js_num(args->len == 0 ? 0 : js_to_number(args->items[0]));
    }
}

// ---- customElements, WebAssembly -----------------------------------------------------

static JsValue custom_elements_native(void *cap_, JsVals *args, bool *threw, Str *error) {
    GlobalCap *cap = (GlobalCap *)cap_;
    JsProps *definitions = (JsProps *)(void *)cap->obj;
    if (cap->which == 0) {
        if (args->len < 2 || args->items[0].type != JS_STRING || sv_find_char(js_sv(args->items[0].str), '-', 0) == SV_NPOS) {
            *threw = true;
            err_set(error, "customElements.define requires a hyphenated name and constructor");
            return js_undef();
        }
        if (js_props_has(definitions, js_sv(args->items[0].str))) {
            *threw = true;
            err_set(error, "custom element already defined");
            return js_undef();
        }
        js_props_set(definitions, js_sv(args->items[0].str), args->items[1]);
        return js_undef();
    }
    if (args->len == 0 || args->items[0].type != JS_STRING) return js_undef();
    JsValue *it = js_props_get(definitions, js_sv(args->items[0].str));
    return it ? *it : js_undef();
}

static bool read_leb(const unsigned char *bytes, size_t *pos, size_t end, uint32_t *out) {
    *out = 0;
    unsigned shift = 0;
    while (*pos < end && shift < 35) {
        unsigned char byte = bytes[(*pos)++];
        *out |= (uint32_t)((byte & 0x7fU) << shift);
        if (!(byte & 0x80U)) return true;
        shift += 7;
    }
    return false;
}

// Structural validation of a WebAssembly binary: magic/version, well-formed
// LEB128 section sizes that fit the buffer, custom-section names, the
// spec's mandatory section order, one occurrence per known section, and a
// function/code count match. It deliberately does not type-check function
// bodies -- that is the job of a real runtime, which mep does not have --
// so validate() answers "is this a plausibly loadable module" rather than
// "is this fully valid"; pages feature-detecting WASM get an honest yes/no
// on real binaries while garbage is still rejected.
static bool validate_wasm_module_structure(const unsigned char *bytes, size_t n) {
    static const unsigned char kHeader[] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    if (n < sizeof kHeader || memcmp(kHeader, bytes, sizeof kHeader) != 0) return false;
    // Section ids in the order the spec requires them to appear.
    static const unsigned char kOrder[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 12, 10, 11};
    int last_rank = -1;
    uint32_t function_count = 0, code_count = 0;
    bool has_functions = false, has_code = false;
    size_t pos = sizeof kHeader;
    while (pos < n) {
        unsigned char id = bytes[pos++];
        uint32_t size = 0;
        if (!read_leb(bytes, &pos, n, &size) || size > n - pos) return false;
        size_t end = pos + size;
        if (id == 0) {
            uint32_t name_len = 0;
            if (!read_leb(bytes, &pos, end, &name_len) || name_len > end - pos) return false;
        } else {
            int this_rank = -1;
            for (int k = 0; k < (int)sizeof kOrder; k++)
                if (kOrder[k] == id) {
                    this_rank = k;
                    break;
                }
            if (this_rank < 0) return false;
            if (this_rank <= last_rank) return false;
            last_rank = this_rank;
            if (id == 3 || id == 10) {
                size_t count_pos = pos;
                uint32_t count = 0;
                if (!read_leb(bytes, &count_pos, end, &count)) return false;
                if (id == 3) {
                    function_count = count;
                    has_functions = true;
                } else {
                    code_count = count;
                    has_code = true;
                }
            }
        }
        pos = end;
    }
    if (pos != n) return false;
    if (has_functions != has_code && (function_count > 0 || code_count > 0)) return false;
    return function_count == code_count;
}

static JsValue wasm_validate(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)cap_;
    (void)threw;
    (void)err;
    if (!obj_arg(args, 0) || !args->items[0].obj->is_array) return js_bool(false);
    long len = js_array_length(args->items[0].obj);
    size_t length = (size_t)(len > 0 ? len : 0);
    unsigned char *bytes = (unsigned char *)xmalloc(length ? length : 1);
    for (size_t i = 0; i < length; ++i) {
        char buf[24];
        JsValue byte = js_get_prop(args->items[0].obj, js_index_key((long)i, buf));
        if (byte.type != JS_NUMBER || byte.num < 0 || byte.num > 255 || byte.num != floor(byte.num)) {
            free(bytes);
            return js_bool(false);
        }
        bytes[i] = (unsigned char)byte.num;
    }
    bool valid = validate_wasm_module_structure(bytes, length);
    free(bytes);
    return js_bool(valid);
}

// ---- document -------------------------------------------------------------------------

enum {
    D_GET_ELEMENT_BY_ID,
    D_QUERY_SELECTOR,
    D_QUERY_SELECTOR_ALL,
    D_CREATE_ELEMENT,
    D_CREATE_ELEMENT_NS,
    D_CREATE_TEXT_NODE,
    D_BY_TAG,
    D_BY_CLASS,
    D_CREATE_FRAGMENT,
    D_CREATE_COMMENT,
    D_ADD_LISTENER,
    D_REMOVE_LISTENER,
    D_DISPATCH_EVENT,
};

static JsValue adopt_detached(HtmlDoc *doc, DomNode *node) {
    dom_node_list_push(&doc->detached_nodes, node);
    return js_wrap_dom_node(doc, node);
}

static JsValue document_method(void *cap_, JsVals *args, bool *threw, Str *error) {
    GlobalCap *cap = (GlobalCap *)cap_;
    HtmlDoc *doc = cap->doc;
    switch (cap->which) {
        case D_GET_ELEMENT_BY_ID: {
            // document.getElementById(id): finds the first element with matching id in doc's tree and wraps it, or
            // returns null if none matches or the argument isn't a string.
            if (args->len == 0 || args->items[0].type != JS_STRING) return js_null();
            DomNode *found = doc->root ? js_find_by_id(doc->root, js_sv(args->items[0].str)) : NULL;
            if (!found) return js_null();
            return js_wrap_dom_node(doc, found);
        }
        case D_QUERY_SELECTOR: {
            if (args->len == 0 || args->items[0].type != JS_STRING) return js_null();
            DomNode *found = doc->root ? html_query_selector(doc->root, js_sv(args->items[0].str)) : NULL;
            if (!found) return js_null();
            return js_wrap_dom_node(doc, found);
        }
        case D_QUERY_SELECTOR_ALL: {
            JsObject *array = js_obj_new();
            array->is_array = true;
            if (args->len == 0 || args->items[0].type != JS_STRING || !doc->root) {
                js_put(array, "length", js_num(0));
                return js_obj_val(array);
            }
            DomNodePtrList matches = {NULL, 0, 0};
            html_query_selector_all(doc->root, js_sv(args->items[0].str), &matches);
            for (size_t i = 0; i < matches.len; ++i) {
                char buf[24];
                JsValue w = js_wrap_dom_node(doc, matches.items[i]);
                js_props_set(&array->props, js_index_key((long)i, buf), w);
            }
            js_put(array, "length", js_num((double)matches.len));
            free(matches.items);
            return js_obj_val(array);
        }
        case D_CREATE_ELEMENT:
            if (args->len == 0 || args->items[0].type != JS_STRING || !js_str_len(args->items[0].str)) {
                *threw = true;
                err_set(error, "createElement requires a tag name");
                return js_undef();
            }
            return adopt_detached(doc, dom_node_new_element(js_sv(args->items[0].str)));
        case D_CREATE_ELEMENT_NS: {
            if (args->len < 2 || args->items[1].type != JS_STRING || !js_str_len(args->items[1].str)) {
                *threw = true;
                err_set(error, "createElementNS requires namespace and tag name");
                return js_undef();
            }
            DomNode *node = dom_node_new_element(js_sv(args->items[1].str));
            js_lower_ascii(&node->tag);
            if (args->items[0].type == JS_STRING) umap_set(&node->attrs, SV_LIT("xmlns"), js_sv(args->items[0].str));
            return adopt_detached(doc, node);
        }
        case D_CREATE_TEXT_NODE:
            return adopt_detached(doc, dom_node_new_text(args->len == 0 ? SV_LIT("") : js_sv(js_display(args->items[0]))));
        case D_BY_TAG:
            return js_elements_by(doc, doc->root, false, args->len == 0 ? SV_LIT("*") : js_sv(js_display(args->items[0])));
        case D_BY_CLASS:
            return js_elements_by(doc, doc->root, true, args->len == 0 ? SV_LIT("") : js_sv(js_display(args->items[0])));
        case D_CREATE_FRAGMENT:
            return adopt_detached(doc, dom_node_new_element(SV_LIT("#document-fragment")));
        case D_CREATE_COMMENT: {
            DomNode *node = dom_node_new();
            node->type = DOM_TEXT;
            return adopt_detached(doc, node);
        }
        case D_ADD_LISTENER:
        case D_REMOVE_LISTENER: {
            if (!doc->root) return js_undef();
            JsObject *root = js_wrap_dom_node(doc, doc->root).obj;
            JsObject *fn = js_props_slot(&root->props, cap->which == D_ADD_LISTENER ? SV_LIT("addEventListener") : SV_LIT("removeEventListener"))->obj;
            return fn->native(fn->native_cap, args, threw, error);
        }
        default:
            if (!doc->root) return js_bool(true);
            return js_dispatch_dom_event(cap->interp, doc, doc->root, args, threw, error);
    }
}

// ---- DOM interfaces ---------------------------------------------------------------------

static JsValue illegal_constructor(void *cap_, JsVals *args, bool *threw, Str *error) {
    (void)args;
    GlobalCap *cap = (GlobalCap *)cap_;
    *threw = true;
    str_set(error, SV_LIT("Illegal constructor: "));
    str_append(error, js_sv(cap->str));
    return js_undef();
}

static DomNode *this_node(void) {
    const JsValue self = js_native_this();
    return self.type == JS_OBJECT && self.obj ? self.obj->dom_node : NULL;
}

enum { I_VALUE_GET, I_VALUE_SET, I_CHECKED_GET, I_CHECKED_SET };

static JsValue interface_accessor(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    GlobalCap *cap = (GlobalCap *)cap_;
    DomNode *n = this_node();
    switch (cap->which) {
        case I_VALUE_GET:
            if (!n) return js_undef();
            return js_dom_form_value(n);
        case I_VALUE_SET:
            if (n) {
                JsStr *text = args->len == 0 ? js_str_new(NULL, 0) : js_display(args->items[0]);
                js_dom_set_form_value(n, js_sv(text));
            }
            return js_undef();
        case I_CHECKED_GET:
            return js_bool(n && n->form_checked);
        default:
            if (n) n->form_checked = args->len && js_truthy(args->items[0]);
            return js_undef();
    }
}

// ---- window ----------------------------------------------------------------------------

enum { W_GET_COMPUTED_STYLE, W_ADD_LISTENER, W_REMOVE_LISTENER, W_DISPATCH, W_MATCH_MEDIA, W_PERFORMANCE_NOW, W_RESOLVE_URL };

static void color_string(unsigned char r, unsigned char g, unsigned char b, char out[8]) { snprintf(out, 8, "#%02x%02x%02x", r, g, b); }

static JsValue window_method(void *cap_, JsVals *args, bool *threw, Str *error) {
    GlobalCap *cap = (GlobalCap *)cap_;
    HtmlDoc *doc = cap->doc;
    switch (cap->which) {
        case W_GET_COMPUTED_STYLE: {
            JsObject *result = js_obj_new();
            if (!obj_arg(args, 0) || !args->items[0].obj->dom_node) return js_obj_val(result);
            const ComputedStyle *style = &args->items[0].obj->dom_node->style;
            char value[8];
            if (style->has_color) {
                color_string(style->color_r, style->color_g, style->color_b, value);
                js_put(result, "color", js_strc(value));
            }
            if (style->has_bg) {
                color_string(style->bg_r, style->bg_g, style->bg_b, value);
                js_put(result, "backgroundColor", js_strc(value));
            }
            js_put(result, "display", js_strc(style->display_none ? "none" : (style->block ? "block" : "inline")));
            js_put(result, "fontWeight", js_strc(style->bold ? "bold" : "normal"));
            js_put(result, "fontStyle", js_strc(style->italic ? "italic" : "normal"));
            return js_obj_val(result);
        }
        case W_ADD_LISTENER: {
            if (args->len < 2 || args->items[0].type != JS_STRING || !is_fn(args->items[1])) return js_undef();
            bool capture = args->len > 2 && args->items[2].type == JS_BOOLEAN && args->items[2].boolean;
            JsDomEventState *state = js_dom_event_state(doc);
            JsListenerList *listeners = js_listener_list(state, &state->window_node, js_sv(args->items[0].str), true);
            for (size_t i = 0; i < listeners->len; i++)
                if (listeners->items[i].callback == args->items[1].obj && listeners->items[i].capture == capture) return js_undef();
            JsListener listener = {args->items[1].obj, capture, false};
            js_listener_push(listeners, listener);
            return js_undef();
        }
        case W_REMOVE_LISTENER: {
            if (args->len < 2 || args->items[0].type != JS_STRING || args->items[1].type != JS_OBJECT) return js_undef();
            JsDomEventState *state = js_dom_event_state(doc);
            // operator[]: removing makes the (empty) entry, as the C++ did.
            JsListenerList *listeners = js_listener_list(state, &state->window_node, js_sv(args->items[0].str), true);
            size_t kept = 0;
            for (size_t i = 0; i < listeners->len; i++)
                if (listeners->items[i].callback != args->items[1].obj) listeners->items[kept++] = listeners->items[i];
            listeners->len = kept;
            return js_undef();
        }
        case W_DISPATCH:
            return js_dispatch_dom_event(cap->interp, doc, &js_dom_event_state(doc)->window_node, args, threw, error);
        case W_MATCH_MEDIA: {
            // Real matchMedia, answered by the same evaluator the @media gate uses
            // (html_set_css_media_context supplies the viewport + color scheme) --
            // the standard theme-restore head script's `matchMedia('(prefers-
            // color-scheme: dark)')` must see the desktop's actual preference or
            // every page opens in the wrong theme. Change listeners are accepted
            // and ignored (the context is per-frame; a flip re-runs the cascade anyway).
            JsStr *query = args->len == 0 ? js_str_new(NULL, 0) : js_display(args->items[0]);
            JsObject *mql = js_obj_new();
            js_put(mql, "media", js_str_val(query));
            js_put(mql, "matches", js_bool(html_css_eval_media_query(js_sv(query))));
            static const char *const kFns[] = {"addEventListener", "removeEventListener", "addListener", "removeListener"};
            for (size_t i = 0; i < 4; i++) js_put(mql, kFns[i], js_make_native(noop_native, NULL));
            return js_obj_val(mql);
        }
        case W_PERFORMANCE_NOW:
            return js_num((double)(js_steady_now_ns() - cap->origin) / 1000000.0);
        default: {
            JsStr *base = args->len == 0 ? js_str_new(NULL, 0) : js_display(args->items[0]);
            JsStr *ref = args->len < 2 ? js_str_new(NULL, 0) : js_display(args->items[1]);
            if (url_has_scheme(js_sv(ref))) {
                Str r = url_resolve(js_sv(ref), js_sv(ref));
                return js_str_take(&r);
            }
            Str resolved_base = STR_INIT;
            if (js_str_len(base)) resolved_base = url_resolve(str_view(&doc->document_url), js_sv(base));
            Str r = url_resolve(js_str_len(base) ? str_view(&resolved_base) : str_view(&doc->document_url), js_sv(ref));
            str_free(&resolved_base);
            return js_str_take(&r);
        }
    }
}

// ---- Storage ----------------------------------------------------------------------------

static JsValue storage_method(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    GlobalCap *cap = (GlobalCap *)cap_;
    JsProps *values = (JsProps *)(void *)cap->obj;  // key -> string
    switch (cap->which) {
        case 0: {
            if (args->len == 0) return js_null();
            JsValue *found = js_props_get(values, js_sv(js_display(args->items[0])));
            return found ? *found : js_null();
        }
        case 1:
            if (args->len >= 2) {
                JsStr *key = js_display(args->items[0]);
                JsStr *value = js_display(args->items[1]);
                *js_props_slot_str(values, key) = js_str_val(value);
            }
            return js_undef();
        case 2:
            if (args->len) js_props_erase(values, js_sv(js_display(args->items[0])));
            return js_undef();
        default:
            js_props_clear(values);
            return js_undef();
    }
}

static JsObject *make_storage(void) {
    JsProps *values = (JsProps *)js_gc_alloc(sizeof(JsProps), JS_GC_SCANNED);
    JsObject *storage = js_obj_new();
    static const char *const kNames[] = {"getItem", "setItem", "removeItem", "clear"};
    for (int i = 0; i < 4; i++) {
        GlobalCap *cap = gcap(NULL, NULL, i);
        cap->obj = (JsObject *)(void *)values;
        js_put(storage, kNames[i], js_make_native(storage_method, cap));
    }
    return storage;
}

// ---- location / history ------------------------------------------------------------------

typedef struct History {
    JsInterp *interp;
    JsObject *window, *history, *location;
    JsVals entries;  // state, url pairs
    size_t index;
} History;

typedef struct HistoryCap {
    History *h;
    int which;
} HistoryCap;

static void apply_location(History *h, JsValue url) { js_set(h->location, "href", url); }

static void history_pop(History *h, size_t index) {
    h->index = index;
    js_put(h->history, "state", h->entries.items[2 * index]);
    apply_location(h, h->entries.items[2 * index + 1]);
    JsObject *event = js_obj_new();
    js_put(event, "type", js_strc("popstate"));
    js_put(event, "state", h->entries.items[2 * index]);
    JsValue callback = js_get(h->window, "onpopstate");
    if (is_fn(callback)) {
        JsVals args = {NULL, 0, 0};
        js_vals_push(&args, js_obj_val(event));
        (void)js_call_function(h->interp, callback.obj, &args, NULL);
    }
    HtmlDoc *active = g_js_active_doc;
    if (active) {
        JsVals args = {NULL, 0, 0};
        js_vals_push(&args, js_obj_val(event));
        bool threw = false;
        Str error = STR_INIT;
        (void)js_dispatch_dom_event(h->interp, active, &js_dom_event_state(active)->window_node, &args, &threw, &error);
        str_free(&error);
    }
}

enum { HS_ASSIGN, HS_REPLACE, HS_RELOAD, HS_PUSH, HS_REPLACE_STATE, HS_BACK, HS_FORWARD, HS_GO };

static JsValue history_method(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    HistoryCap *cap = (HistoryCap *)cap_;
    History *h = cap->h;
    switch (cap->which) {
        case HS_ASSIGN:
        case HS_REPLACE:
            if (args->len) apply_location(h, args->items[0]);
            return js_undef();
        case HS_RELOAD:
            return js_undef();
        case HS_PUSH: {
            JsValue state = args->len == 0 ? js_null() : args->items[0];
            JsStr *url = args->len > 2 ? js_display(args->items[2]) : js_display(js_get(h->location, "href"));
            h->entries.len = 2 * (h->index + 1);
            js_vals_push(&h->entries, state);
            js_vals_push(&h->entries, js_str_val(url));
            h->index = h->entries.len / 2 - 1;
            js_put(h->history, "state", state);
            js_put(h->history, "length", js_num((double)(h->entries.len / 2)));
            apply_location(h, js_str_val(url));
            return js_undef();
        }
        case HS_REPLACE_STATE: {
            JsValue state = args->len == 0 ? js_null() : args->items[0];
            JsValue url = args->len > 2 ? js_str_val(js_display(args->items[2])) : h->entries.items[2 * h->index + 1];
            h->entries.items[2 * h->index] = state;
            h->entries.items[2 * h->index + 1] = url;
            js_put(h->history, "state", state);
            apply_location(h, url);
            return js_undef();
        }
        case HS_BACK:
            if (h->index > 0) history_pop(h, h->index - 1);
            return js_undef();
        case HS_FORWARD:
            if (h->index + 1 < h->entries.len / 2) history_pop(h, h->index + 1);
            return js_undef();
        default: {
            long offset = args->len == 0 ? 0 : js_d2l(js_to_number(args->items[0]));
            long target = (long)h->index + offset;
            if (target >= 0 && (size_t)target < h->entries.len / 2) history_pop(h, (size_t)target);
            return js_undef();
        }
    }
}

static JsValue history_native(History *h, int which) {
    HistoryCap *cap = JS_CAP(HistoryCap);
    cap->h = h;
    cap->which = which;
    return js_make_native(history_method, cap);
}

// ---- installation -------------------------------------------------------------------------

static JsValue native_with(JsNativeFn fn, JsInterp *interp, HtmlDoc *doc, int which) { return js_make_native(fn, gcap(interp, doc, which)); }

static JsObject *make_interface(JsInterp *interp, JsDomEventState *state, JsEnv *global, const char *name, const char *parent) {
    (void)interp;
    JsObject *proto = js_obj_new();
    if (parent) proto->prototype = js_props_slot(&state->interface_protos, sv_from_cstr(parent))->obj;
    GlobalCap *cap = gcap(NULL, NULL, 0);
    cap->str = js_str_from_cstr(name);
    JsValue ctor = js_make_native(illegal_constructor, cap);
    js_put(ctor.obj, "prototype", js_obj_val(proto));
    js_put(proto, "constructor", ctor);
    js_nonenum_add(proto, SV_LIT("constructor"));
    js_props_set(&state->interface_protos, sv_from_cstr(name), js_obj_val(proto));
    js_env_define(global, sv_from_cstr(name), ctor);
    return proto;
}

/**
 * @brief Populates a global scope with this engine's entire DOM/console binding surface: console, document (with
 * getElementById and the magic .title property), window, and the builtin library.
 */
void js_install_globals(JsInterp *interp, HtmlDoc *doc, JsEnv *global, JsLineFn log, void *log_ctx) {
    JsObject *console = js_obj_new();
    // console.log(...args): stringifies and space-joins its arguments and forwards the line to the log callback.
    {
        GlobalCap *cap = gcap(interp, doc, 0);
        cap->log = log;
        cap->log_ctx = log_ctx;
        js_put(console, "log", js_make_native(console_log, cap));
    }
    static const char *const kLevels[] = {"error", "warn", "info", "debug", "trace"};
    for (size_t i = 0; i < 5; i++) {
        GlobalCap *cap = gcap(interp, doc, 0);
        cap->log = log;
        cap->log_ctx = log_ctx;
        Str prefix = str_from_cstr("[");
        str_append_cstr(&prefix, kLevels[i]);
        str_append_cstr(&prefix, "] ");
        cap->str = js_str_from_str(&prefix);
        str_free(&prefix);
        js_put(console, kLevels[i], js_make_native(console_log, cap));
    }
    static const char *const kIgnored[] = {"group", "groupCollapsed", "groupEnd", "time", "timeEnd", "table", "assert", "count", "clear"};
    for (size_t i = 0; i < sizeof kIgnored / sizeof kIgnored[0]; i++) js_put(console, kIgnored[i], js_make_native(noop_native, NULL));
    js_env_define(global, SV_LIT("console"), js_obj_val(console));
    js_env_define(global, SV_LIT("queueMicrotask"), native_with(timer_native, interp, doc, T_QUEUE_MICROTASK));
    js_env_define(global, SV_LIT("setTimeout"), native_with(timer_native, interp, doc, T_SET_TIMEOUT));
    js_env_define(global, SV_LIT("setInterval"), native_with(timer_native, interp, doc, T_SET_INTERVAL));
    js_env_define(global, SV_LIT("clearTimeout"), native_with(timer_native, interp, doc, T_CLEAR));
    js_env_define(global, SV_LIT("clearInterval"), native_with(timer_native, interp, doc, T_CLEAR));
    js_env_define(global, SV_LIT("requestAnimationFrame"), native_with(timer_native, interp, doc, T_RAF));
    js_env_define(global, SV_LIT("cancelAnimationFrame"), native_with(timer_native, interp, doc, T_CLEAR));
    js_env_define(global, SV_LIT("Event"), native_with(event_ctor, interp, doc, E_EVENT));
    js_env_define(global, SV_LIT("CustomEvent"), native_with(event_ctor, interp, doc, E_CUSTOM));
    js_env_define(global, SV_LIT("MouseEvent"), native_with(event_ctor, interp, doc, E_MOUSE));
    js_env_define(global, SV_LIT("KeyboardEvent"), native_with(event_ctor, interp, doc, E_KEYBOARD));
    JsObject *promise_ctor = native_with(promise_ctor_native, interp, doc, 0).obj;
    js_put(promise_ctor, "resolve", native_with(promise_settled, interp, doc, 1));
    js_put(promise_ctor, "reject", native_with(promise_settled, interp, doc, 2));
    js_put(promise_ctor, "all", native_with(promise_combinator, interp, doc, P_ALL));
    js_put(promise_ctor, "race", native_with(promise_combinator, interp, doc, P_RACE));
    js_put(promise_ctor, "allSettled", native_with(promise_combinator, interp, doc, P_ALL_SETTLED));
    js_env_define(global, SV_LIT("Promise"), js_obj_val(promise_ctor));
    js_env_define(global, SV_LIT("fetch"), native_with(fetch_native, interp, doc, 0));
    js_env_define(global, SV_LIT("EventSource"), js_make_native(event_source_ctor, NULL));
    js_env_define(global, SV_LIT("XMLHttpRequest"), native_with(xhr_ctor, interp, doc, 0));

    // RegExp.prototype: regexes inherit `constructor` (`re.constructor === RegExp`).
    JsObject *regexp_prototype = js_obj_new();
    {
        GlobalCap *cap = gcap(interp, doc, 0);
        cap->obj = regexp_prototype;
        js_env_define(global, SV_LIT("RegExp"), js_make_native(regexp_ctor, cap));
        JsValue *regexp_ctor_value = js_env_find(global, SV_LIT("RegExp"));
        if (regexp_ctor_value && regexp_ctor_value->obj) {
            JsValue ctor = *regexp_ctor_value;
            js_put(ctor.obj, "prototype", js_obj_val(regexp_prototype));
            js_put(regexp_prototype, "constructor", ctor);
            js_nonenum_add(regexp_prototype, SV_LIT("constructor"));
        }
    }

    js_env_define(global, SV_LIT("Map"), native_with(collection_ctor, interp, doc, 0));
    js_env_define(global, SV_LIT("Set"), native_with(collection_ctor, interp, doc, 1));
    // Values are reference-managed for the lifetime of a script today, so
    // WeakMap/WeakSet share Map/Set storage semantics while exposing the
    // standard weak-collection API surface.
    js_env_define(global, SV_LIT("WeakMap"), native_with(collection_ctor, interp, doc, 0));
    js_env_define(global, SV_LIT("WeakSet"), native_with(collection_ctor, interp, doc, 1));

    JsValue symbol = js_make_native(symbol_ctor, NULL);
    static const char *const kWellKnown[] = {"iterator", "asyncIterator", "hasInstance", "toStringTag", "toPrimitive", "species", "isConcatSpreadable", "unscopables"};
    for (size_t i = 0; i < sizeof kWellKnown / sizeof kWellKnown[0]; i++) {
        JsObject *known = js_obj_new();
        known->is_symbol = true;
        Str key = str_from_cstr("@@");
        str_append_cstr(&key, kWellKnown[i]);
        known->symbol_key = js_str_from_str(&key);
        str_free(&key);
        Str description = str_from_cstr("Symbol.");
        str_append_cstr(&description, kWellKnown[i]);
        js_put(known, "description", js_str_take(&description));
        js_put(symbol.obj, kWellKnown[i], js_obj_val(known));
    }
    {
        JsProps *registry = (JsProps *)js_gc_alloc(sizeof(JsProps), JS_GC_SCANNED);
        GlobalCap *for_cap = gcap(interp, doc, 0), *key_for_cap = gcap(interp, doc, 1);
        for_cap->obj = key_for_cap->obj = (JsObject *)(void *)registry;
        js_put(symbol.obj, "for", js_make_native(symbol_registry_native, for_cap));
        js_put(symbol.obj, "keyFor", js_make_native(symbol_registry_native, key_for_cap));
    }
    js_env_define(global, SV_LIT("Symbol"), symbol);
    js_env_define(global, SV_LIT("Proxy"), js_make_native(proxy_ctor, NULL));

    // Every error type shares Error.prototype at the root of its chain, so
    // `e instanceof Error` holds for a TypeError too.
    JsObject *error_root = js_obj_new();
    static const char *const kErrors[] = {"Error", "TypeError", "RangeError", "SyntaxError", "ReferenceError", "EvalError", "URIError"};
    for (size_t i = 0; i < sizeof kErrors / sizeof kErrors[0]; i++) js_env_define(global, sv_from_cstr(kErrors[i]), make_error(error_root, kErrors[i]));
    {
        // Engine failures are raised as bare message strings; at a catch
        // site they become the Error object script code expects.
        GlobalCap *cap = gcap(interp, doc, 0);
        cap->obj = js_env_find(global, SV_LIT("Error"))->obj;
        cap->obj2 = js_env_find(global, SV_LIT("TypeError"))->obj;
        cap->obj3 = js_env_find(global, SV_LIT("ReferenceError"))->obj;
        interp->wrap_thrown = js_make_native(wrap_thrown_native, cap).obj;
    }

    js_env_define(global, SV_LIT("NaN"), js_num(nan("")));
    js_env_define(global, SV_LIT("Infinity"), js_num(HUGE_VAL));
    js_env_define(global, SV_LIT("isNaN"), native_with(small_global, interp, doc, G_IS_NAN));
    js_env_define(global, SV_LIT("isFinite"), native_with(small_global, interp, doc, G_IS_FINITE));
    js_env_define(global, SV_LIT("String"), native_with(small_global, interp, doc, G_STRING));
    js_put(js_env_find(global, SV_LIT("String"))->obj, "fromCharCode", native_with(small_global, interp, doc, G_FROM_CHAR_CODE));
    js_env_define(global, SV_LIT("Boolean"), native_with(small_global, interp, doc, G_BOOLEAN));
    js_env_define(global, SV_LIT("Function"), native_with(small_global, interp, doc, G_FUNCTION));
    js_env_define(global, SV_LIT("encodeURIComponent"), native_with(small_global, interp, doc, G_ENCODE_URI));
    js_env_define(global, SV_LIT("decodeURIComponent"), native_with(small_global, interp, doc, G_DECODE_URI));

    // Date: a time value in ms since the epoch; fields read in local time.
    {
        JsObject *date_proto = js_obj_new();
        GlobalCap *cap = gcap(interp, doc, 0), *now_cap = gcap(interp, doc, 1);
        cap->obj = now_cap->obj = date_proto;
        JsValue date_ctor_value = js_make_native(date_ctor, cap);
        js_put(date_ctor_value.obj, "now", js_make_native(date_ctor, now_cap));
        js_put(date_ctor_value.obj, "prototype", js_obj_val(date_proto));
        js_put(date_proto, "constructor", date_ctor_value);
        js_env_define(global, SV_LIT("Date"), date_ctor_value);
    }

    JsObject *reflect = js_obj_new();
    static const char *const kReflect[] = {"get", "set", "has", "deleteProperty", "ownKeys"};
    for (int i = 0; i < 5; i++) js_put(reflect, kReflect[i], native_with(reflect_json, interp, doc, R_GET + i));
    js_env_define(global, SV_LIT("Reflect"), js_obj_val(reflect));

    JsObject *json = js_obj_new();
    js_put(json, "parse", native_with(reflect_json, interp, doc, J_PARSE));
    js_put(json, "stringify", native_with(reflect_json, interp, doc, J_STRINGIFY));
    js_env_define(global, SV_LIT("JSON"), js_obj_val(json));

    JsObject *array_ctor = js_obj_new();
    js_put(array_ctor, "isArray", native_with(array_native, interp, doc, A_IS_ARRAY));
    array_ctor->is_function = true;
    array_ctor->native = array_native;
    array_ctor->native_cap = gcap(interp, doc, A_CTOR);
    js_put(array_ctor, "of", native_with(array_native, interp, doc, A_OF));
    js_put(array_ctor, "from", native_with(array_native, interp, doc, A_FROM));
    static const char *const kArrayShims[] = {"push", "pop", "shift", "unshift", "slice", "splice", "concat", "join", "reverse", "sort", "indexOf", "includes", "flat",
                                              "map", "filter", "forEach", "some", "every", "find", "findIndex", "reduce", "flatMap", "keys", "values", "entries"};
    JsObject *array_proto = make_shim_proto(interp, kArrayShims, sizeof kArrayShims / sizeof kArrayShims[0]);
    js_put(array_ctor, "prototype", js_obj_val(array_proto));
    js_put(array_proto, "constructor", js_obj_val(array_ctor));
    js_nonenum_add(array_proto, SV_LIT("constructor"));
    js_env_define(global, SV_LIT("Array"), js_obj_val(array_ctor));
    {
        JsValue string_ctor = *js_env_find(global, SV_LIT("String"));
        static const char *const kStringShims[] = {"toUpperCase", "toLowerCase", "includes", "startsWith", "endsWith", "slice", "substring", "substr",
                                                   "trim", "trimStart", "trimEnd", "repeat", "padStart", "padEnd", "split", "replace", "replaceAll",
                                                   "match", "search", "indexOf", "lastIndexOf", "charAt", "charCodeAt", "codePointAt", "at", "concat",
                                                   "localeCompare", "toString", "valueOf"};
        JsObject *string_proto = make_shim_proto(interp, kStringShims, sizeof kStringShims / sizeof kStringShims[0]);
        js_put(string_ctor.obj, "prototype", js_obj_val(string_proto));
        js_put(string_proto, "constructor", string_ctor);
        js_nonenum_add(string_proto, SV_LIT("constructor"));
        JsValue function_ctor = *js_env_find(global, SV_LIT("Function"));
        static const char *const kFunctionShims[] = {"call", "apply", "bind"};
        JsObject *function_proto = make_shim_proto(interp, kFunctionShims, 3);
        js_put(function_ctor.obj, "prototype", js_obj_val(function_proto));
        JsValue boolean_ctor = *js_env_find(global, SV_LIT("Boolean"));
        js_put(boolean_ctor.obj, "prototype", js_obj_val(js_obj_new()));
    }

    JsObject *object_ctor = js_obj_new();
    JsObject *object_prototype = js_obj_new();
    js_put(object_ctor, "prototype", js_obj_val(object_prototype));
    static const struct {
        const char *name;
        int which;
    } kObject[] = {{"keys", O_KEYS},
                   {"values", O_VALUES},
                   {"entries", O_ENTRIES},
                   {"assign", O_ASSIGN},
                   {"create", O_CREATE},
                   {"getPrototypeOf", O_GET_PROTOTYPE_OF},
                   {"setPrototypeOf", O_SET_PROTOTYPE_OF},
                   {"freeze", O_FREEZE},
                   {"defineProperty", O_DEFINE_PROPERTY},
                   {"defineProperties", O_DEFINE_PROPERTIES},
                   {"getOwnPropertyDescriptor", O_GET_OWN_PROPERTY_DESCRIPTOR}};
    for (size_t i = 0; i < sizeof kObject / sizeof kObject[0]; i++) js_put(object_ctor, kObject[i].name, native_with(object_native, interp, doc, kObject[i].which));
    object_ctor->is_function = true;
    object_ctor->native = object_native;
    object_ctor->native_cap = gcap(interp, doc, O_CTOR);
    js_put(object_ctor, "fromEntries", native_with(object_native, interp, doc, O_FROM_ENTRIES));
    js_put(object_ctor, "getOwnPropertyNames", native_with(object_native, interp, doc, O_GET_OWN_PROPERTY_NAMES));
    js_put(object_ctor, "getOwnPropertySymbols", native_with(object_native, interp, doc, O_GET_OWN_PROPERTY_SYMBOLS));
    js_put(object_ctor, "is", native_with(object_native, interp, doc, O_IS));
    js_put(object_ctor, "isFrozen", native_with(object_native, interp, doc, O_IS_FROZEN));
    js_put(object_ctor, "isSealed", *js_own(object_ctor, "isFrozen"));
    js_put(object_ctor, "seal", native_with(object_native, interp, doc, O_SEAL));
    js_put(object_ctor, "preventExtensions", *js_own(object_ctor, "seal"));
    js_put(object_ctor, "isExtensible", native_with(object_native, interp, doc, O_IS_EXTENSIBLE));
    js_put(object_prototype, "hasOwnProperty", native_with(object_native, interp, doc, OP_HAS_OWN_PROPERTY));
    js_put(object_prototype, "propertyIsEnumerable", native_with(object_native, interp, doc, OP_PROPERTY_IS_ENUMERABLE));
    js_put(object_prototype, "isPrototypeOf", native_with(object_native, interp, doc, OP_IS_PROTOTYPE_OF));
    js_put(object_prototype, "toString", native_with(object_native, interp, doc, OP_TO_STRING));
    js_put(object_prototype, "valueOf", native_with(object_native, interp, doc, OP_VALUE_OF));
    js_put(object_prototype, "toLocaleString", *js_own(object_prototype, "toString"));
    for (size_t i = 0; i < object_prototype->props.len; i++)
        if (object_prototype->props.entries[i].alive) js_nonenum_add(object_prototype, js_sv(object_prototype->props.entries[i].key));
    js_put(object_prototype, "constructor", js_obj_val(object_ctor));
    js_nonenum_add(object_prototype, SV_LIT("constructor"));
    js_env_define(global, SV_LIT("Object"), js_obj_val(object_ctor));

    JsObject *math = js_obj_new();
    static const struct {
        const char *name;
        int which;
    } kMath[] = {{"abs", M_ABS},   {"floor", M_FLOOR}, {"ceil", M_CEIL},   {"round", M_ROUND}, {"min", M_MIN},     {"max", M_MAX},
                 {"sqrt", M_SQRT}, {"cbrt", M_CBRT},   {"sin", M_SIN},     {"cos", M_COS},     {"tan", M_TAN},     {"asin", M_ASIN},
                 {"acos", M_ACOS}, {"atan", M_ATAN},   {"exp", M_EXP},     {"log", M_LOG},     {"log2", M_LOG2},   {"log10", M_LOG10},
                 {"trunc", M_TRUNC}, {"sign", M_SIGN}, {"atan2", M_ATAN2}, {"pow", M_POW},     {"hypot", M_HYPOT}, {"random", M_RANDOM}};
    for (size_t i = 0; i < sizeof kMath / sizeof kMath[0]; i++) js_put(math, kMath[i].name, native_with(math_native, interp, doc, kMath[i].which));
    js_put(math, "PI", js_num(3.141592653589793));
    js_put(math, "E", js_num(2.718281828459045));
    js_put(math, "SQRT2", js_num(1.4142135623730951));
    js_put(math, "LN2", js_num(0.6931471805599453));
    js_put(math, "LN10", js_num(2.302585092994046));
    js_env_define(global, SV_LIT("Math"), js_obj_val(math));

    JsObject *number_ctor = js_obj_new();
    js_put(number_ctor, "isNaN", native_with(math_native, interp, doc, N_IS_NAN));
    js_put(number_ctor, "isFinite", native_with(math_native, interp, doc, N_IS_FINITE));
    js_put(number_ctor, "isInteger", native_with(math_native, interp, doc, N_IS_INTEGER));
    js_put(number_ctor, "parseInt", native_with(math_native, interp, doc, N_PARSE_INT));
    js_put(number_ctor, "parseFloat", native_with(math_native, interp, doc, N_PARSE_FLOAT));
    number_ctor->is_function = true;
    number_ctor->native = math_native;
    number_ctor->native_cap = gcap(interp, doc, N_CTOR);
    js_put(number_ctor, "MAX_SAFE_INTEGER", js_num(9007199254740991.0));
    js_put(number_ctor, "MIN_SAFE_INTEGER", js_num(-9007199254740991.0));
    js_put(number_ctor, "MAX_VALUE", js_num(DBL_MAX));
    js_put(number_ctor, "MIN_VALUE", js_num(4.9406564584124654e-324));
    js_put(number_ctor, "EPSILON", js_num(DBL_EPSILON));
    js_put(number_ctor, "POSITIVE_INFINITY", js_num(HUGE_VAL));
    js_put(number_ctor, "NEGATIVE_INFINITY", js_num(-HUGE_VAL));
    js_put(number_ctor, "NaN", js_num(nan("")));
    js_put(number_ctor, "isSafeInteger", native_with(math_native, interp, doc, N_IS_SAFE_INTEGER));
    js_put(number_ctor, "prototype", js_obj_val(js_obj_new()));
    js_env_define(global, SV_LIT("Number"), js_obj_val(number_ctor));
    js_env_define(global, SV_LIT("parseInt"), *js_props_slot(&number_ctor->props, SV_LIT("parseInt")));
    js_env_define(global, SV_LIT("parseFloat"), *js_props_slot(&number_ctor->props, SV_LIT("parseFloat")));

    // The registry is deliberately independent of individual elements.
    // Registering and looking up a custom-element definition is still
    // useful to library bootstrap code and provides the stable base for
    // upgrade callbacks.
    JsObject *custom_elements = js_obj_new();
    {
        JsProps *definitions = (JsProps *)js_gc_alloc(sizeof(JsProps), JS_GC_SCANNED);
        GlobalCap *define_cap = gcap(interp, doc, 0), *get_cap = gcap(interp, doc, 1);
        define_cap->obj = get_cap->obj = (JsObject *)(void *)definitions;
        js_put(custom_elements, "define", js_make_native(custom_elements_native, define_cap));
        js_put(custom_elements, "get", js_make_native(custom_elements_native, get_cap));
    }
    js_env_define(global, SV_LIT("customElements"), js_obj_val(custom_elements));

    JsObject *web_assembly = js_obj_new();
    js_put(web_assembly, "validate", js_make_native(wasm_validate, NULL));
    js_env_define(global, SV_LIT("WebAssembly"), js_obj_val(web_assembly));

    JsObject *document = js_obj_new();
    document->is_document = true;
    document->owner_doc = doc;
    static const struct {
        const char *name;
        int which;
    } kDocument[] = {{"getElementById", D_GET_ELEMENT_BY_ID},
                     {"querySelector", D_QUERY_SELECTOR},
                     {"querySelectorAll", D_QUERY_SELECTOR_ALL},
                     {"createElement", D_CREATE_ELEMENT},
                     {"createElementNS", D_CREATE_ELEMENT_NS},
                     {"createTextNode", D_CREATE_TEXT_NODE},
                     {"getElementsByTagName", D_BY_TAG},
                     {"getElementsByClassName", D_BY_CLASS},
                     {"createDocumentFragment", D_CREATE_FRAGMENT},
                     {"createComment", D_CREATE_COMMENT},
                     // The document is an event target too: its listeners hang off the root
                     // node, which every bubbling event reaches.
                     {"addEventListener", D_ADD_LISTENER},
                     {"removeEventListener", D_REMOVE_LISTENER},
                     {"dispatchEvent", D_DISPATCH_EVENT}};
    for (size_t i = 0; i < sizeof kDocument / sizeof kDocument[0]; i++) js_put(document, kDocument[i].name, native_with(document_method, interp, doc, kDocument[i].which));
    js_put(document, "readyState", js_strc("loading"));
    {
        // DOM interface objects: not constructible, but their prototypes
        // chain the way the platform's do and carry the accessors that
        // frameworks look up (React sets input values through
        // HTMLInputElement.prototype's `value` setter).
        JsDomEventState *state = js_dom_event_state(doc);
        make_interface(interp, state, global, "EventTarget", NULL);
        make_interface(interp, state, global, "Node", "EventTarget");
        make_interface(interp, state, global, "Element", "Node");
        make_interface(interp, state, global, "Text", "Node");
        make_interface(interp, state, global, "DocumentFragment", "Node");
        make_interface(interp, state, global, "Document", "Node");
        make_interface(interp, state, global, "HTMLElement", "Element");
        make_interface(interp, state, global, "SVGElement", "Element");
        static const char *const kElements[] = {"HTMLInputElement", "HTMLSelectElement", "HTMLTextAreaElement", "HTMLFormElement", "HTMLButtonElement",
                                                "HTMLAnchorElement", "HTMLImageElement", "HTMLIFrameElement", "HTMLOptionElement", "HTMLCanvasElement"};
        for (size_t i = 0; i < sizeof kElements / sizeof kElements[0]; i++) {
            JsObject *proto = make_interface(interp, state, global, kElements[i], "HTMLElement");
            const char *name = kElements[i];
            if (strcmp(name, "HTMLInputElement") != 0 && strcmp(name, "HTMLSelectElement") != 0 && strcmp(name, "HTMLTextAreaElement") != 0 &&
                strcmp(name, "HTMLOptionElement") != 0)
                continue;
            js_accessor_set(&proto->getters, SV_LIT("value"), native_with(interface_accessor, interp, doc, I_VALUE_GET).obj);
            js_accessor_set(&proto->setters, SV_LIT("value"), native_with(interface_accessor, interp, doc, I_VALUE_SET).obj);
            if (strcmp(name, "HTMLInputElement") != 0) continue;
            js_accessor_set(&proto->getters, SV_LIT("checked"), native_with(interface_accessor, interp, doc, I_CHECKED_GET).obj);
            js_accessor_set(&proto->setters, SV_LIT("checked"), native_with(interface_accessor, interp, doc, I_CHECKED_SET).obj);
        }
        document->prototype = js_props_slot(&state->interface_protos, SV_LIT("Document"))->obj;
    }
    js_dom_event_state(doc)->document_object = document;
    js_put(document, "nodeType", js_num(9));
    js_env_define(global, SV_LIT("document"), js_obj_val(document));

    // A plain, otherwise-inert object -- enough for the extremely common
    // "window.Foo = {...}" config-stashing pattern (MathJax's own
    // bootstrap script, among many others) to assign a property instead
    // of throwing ReferenceError, without pretending this engine has all
    // of the real BOM.
    JsObject *window = js_obj_new();
    window->is_window = true;
    js_put(window, "getComputedStyle", native_with(window_method, interp, doc, W_GET_COMPUTED_STYLE));
    js_put(document, "defaultView", js_obj_val(window));
    {
        DomNode *window_key = &js_dom_event_state(doc)->window_node;
        str_set(&window_key->tag, SV_LIT("#window"));
        js_put(window, "addEventListener", native_with(window_method, interp, doc, W_ADD_LISTENER));
        js_put(window, "removeEventListener", native_with(window_method, interp, doc, W_REMOVE_LISTENER));
        js_put(window, "dispatchEvent", native_with(window_method, interp, doc, W_DISPATCH));
    }
    js_put(window, "innerWidth", js_num(1024));
    js_put(window, "innerHeight", js_num(768));
    js_put(window, "devicePixelRatio", js_num(1));
    js_put(window, "matchMedia", native_with(window_method, interp, doc, W_MATCH_MEDIA));
    {
        JsObject *navigator = js_obj_new();
        js_put(navigator, "userAgent", js_strc("Mozilla/5.0 (mep) mep-html/1.0"));
        js_put(navigator, "language", js_strc("en-US"));
        js_put(navigator, "platform", js_strc("mep"));
        js_put(navigator, "onLine", js_bool(true));
        js_put(window, "navigator", js_obj_val(navigator));
        JsObject *performance = js_obj_new();
        GlobalCap *cap = gcap(interp, doc, W_PERFORMANCE_NOW);
        cap->origin = js_steady_now_ns();
        js_put(performance, "now", js_make_native(window_method, cap));
        js_put(window, "performance", js_obj_val(performance));
    }
    JsObject *local_storage = make_storage(), *session_storage = make_storage();
    js_put(window, "localStorage", js_obj_val(local_storage));
    js_put(window, "sessionStorage", js_obj_val(session_storage));
    js_env_define(global, SV_LIT("localStorage"), js_obj_val(local_storage));
    js_env_define(global, SV_LIT("sessionStorage"), js_obj_val(session_storage));
    JsObject *location = js_obj_new();
    location->is_location = true;
    js_put(location, "href", js_strc(""));
    js_put(location, "pathname", js_strc(""));
    js_put(location, "search", js_strc(""));
    js_put(location, "hash", js_strc(""));
    History *h = (History *)js_gc_alloc(sizeof(History), JS_GC_SCANNED);
    h->interp = interp;
    h->window = window;
    h->location = location;
    if (doc->document_url.len) apply_location(h, js_strs(&doc->document_url));
    js_put(location, "assign", history_native(h, HS_ASSIGN));
    js_put(location, "replace", history_native(h, HS_REPLACE));
    js_put(location, "reload", history_native(h, HS_RELOAD));
    JsObject *history = js_obj_new();
    h->history = history;
    js_put(history, "state", js_null());
    js_put(history, "length", js_num(1));
    js_vals_push(&h->entries, js_null());
    js_vals_push(&h->entries, js_strc(""));
    h->index = 0;
    js_put(history, "pushState", history_native(h, HS_PUSH));
    js_put(history, "replaceState", history_native(h, HS_REPLACE_STATE));
    js_put(history, "back", history_native(h, HS_BACK));
    js_put(history, "forward", history_native(h, HS_FORWARD));
    js_put(history, "go", history_native(h, HS_GO));
    interp->window_object = window;
    js_put(window, "location", js_obj_val(location));
    window->location_object = location;
    js_put(window, "history", js_obj_val(history));
    js_env_define(global, SV_LIT("location"), js_obj_val(location));
    js_env_define(global, SV_LIT("history"), js_obj_val(history));
    js_env_define(global, SV_LIT("window"), js_obj_val(window));
    js_put(window, "__mepResolveUrl", native_with(window_method, interp, doc, W_RESOLVE_URL));
    js_env_define(global, SV_LIT("globalThis"), js_obj_val(window));
    js_env_define(global, SV_LIT("self"), js_obj_val(window));
    js_env_define(global, SV_LIT("this"), js_obj_val(window));  // top-level `this`
}
