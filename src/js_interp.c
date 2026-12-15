// The embedded JS engine's tree-walking interpreter: function calls,
// generator/async coroutines, timers, promises, assignment, operators,
// JSON.stringify, iteration, and the expression/statement evaluators
// (property reads on values are in js_member.c).

#if !defined(__APPLE__) && !defined(_WIN32) && !defined(__EMSCRIPTEN__)
// for MAP_ANONYMOUS / MAP_NORESERVE under -std=c17
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#endif

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base/mem.h"
#include "base/sort.h"
#include "js_engine_internal.h"
#include "platform_compat.h"
#include "url_util.h"

#if defined(MEP_JS_COROUTINES)
#include <sys/mman.h>
#include <ucontext.h>
#endif

MEP_TLS_DEFINE(, JsInterp *, g_js_active_interp)
MEP_TLS_DEFINE(, HtmlDoc *, g_js_active_doc)

JsCompletion js_c_thr(const char *msg) { return js_c_thr_val(js_strc(msg)); }
JsCompletion js_c_thr_sv(StrView msg) { return js_c_thr_val(js_strv(msg)); }
JsCompletion js_c_thr_take(Str *msg) { return js_c_thr_val(js_str_take(msg)); }

JsValue js_wrap_thrown(JsInterp *interp, JsValue thrown) {
    if (!interp->wrap_thrown || thrown.type != JS_STRING) return thrown;
    JsVals args = {NULL, 0, 0};
    js_vals_push(&args, thrown);
    bool threw = false;
    Str err = STR_INIT;
    JsValue boxed = interp->wrap_thrown->native(interp->wrap_thrown->native_cap, &args, &threw, &err);
    str_free(&err);
    return boxed;
}

/**
 * @brief Increments the interpreter's step counter and checks it against the max-steps limit, guarding against
 * infinite loops/unbounded execution; true (with *out set to the step-limit Throw) once exceeded.
 */
bool js_step_guard(JsInterp *interp, JsCompletion *out) {
    if (++interp->steps > JS_MAX_STEPS) {
        *out = js_c_thr("script exceeded step limit (possible infinite loop)");
        return true;
    }
    return false;
}

void js_timers_push(JsInterp *interp, const JsTimer *t) {
    if (interp->ntimers == interp->timers_cap) {
        size_t cap = interp->timers_cap ? interp->timers_cap * 2 : 8;
        JsTimer *items = (JsTimer *)js_gc_alloc(cap * sizeof(JsTimer), JS_GC_SCANNED);
        if (interp->ntimers) memcpy(items, interp->timers, interp->ntimers * sizeof(JsTimer));
        interp->timers = items;
        interp->timers_cap = cap;
    }
    interp->timers[interp->ntimers++] = *t;
}

void js_timers_erase(JsInterp *interp, size_t at) {
    memmove(interp->timers + at, interp->timers + at + 1, (interp->ntimers - at - 1) * sizeof(JsTimer));
    interp->ntimers--;
}

// ---- clocks ------------------------------------------------------------------

#if defined(_WIN32)
#include <windows.h>
static int64_t default_steady(void) {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (int64_t)((double)c.QuadPart * 1e9 / (double)f.QuadPart);
}
static int64_t default_system(void) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;  // 100 ns since 1601
    return (int64_t)(t - 116444736000000000ULL) * 100;
}
#else
static int64_t default_steady(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}
static int64_t default_system(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}
#endif

JsClockFn g_js_steady_clock = NULL;
JsClockFn g_js_system_clock = NULL;
int64_t js_steady_now_ns(void) { return g_js_steady_clock ? g_js_steady_clock() : default_steady(); }
int64_t js_system_now_ns(void) { return g_js_system_clock ? g_js_system_clock() : default_system(); }

// One-pass function hoisting: a direct-child `function foo(){}` in this
// block is bound before any statement runs, so sibling statements
// (including ones textually *before* it) can call it -- matches the
// common "helper defined lower in the same script" pattern real JS
// hoisting also allows, without implementing full hoisting semantics
// for var declarations too (those stay bound at their own statement,
// per this engine's own header comment on var/let/const).
/**
 * @brief Executes a block's statement list against the given scope, first hoisting any direct-child function
 * declarations so they're callable before their own textual position.
 * @return Normal on falling off the end of the list, or the first abrupt completion produced by a statement.
 */
JsCompletion js_exec_block_body(JsInterp *interp, const JsAstList *stmts, JsEnv *env) {
    for (size_t i = 0; i < stmts->len; i++) {
        const JsAst *s = stmts->items[i];
        if (s->kind == AST_FUNCTION_DECL) {
            JsObject *obj = js_obj_new();
            obj->is_function = true;
            obj->is_generator_function = s->is_generator;
            obj->is_async_function = s->is_async;
            obj->fn_node = s;
            obj->closure = env;
            js_env_define(env, str_view(&s->name), js_obj_val(obj));
        }
    }
    for (size_t i = 0; i < stmts->len; i++) {
        JsCompletion c;
        if (js_step_guard(interp, &c)) return c;
        c = js_exec_stmt(interp, stmts->items[i], env);
        if (js_c_abrupt(c)) return c;
    }
    return js_c_norm0();
}

/**
 * @brief Re-raises a callback's abrupt completion from the native function that called it: a thrown value is parked
 * in pending_throw (which js_call_function rethrows as-is) and *err gets its display string (or a break/continue's label).
 */
void js_rethrow_from_native(JsInterp *interp, JsCompletion abrupt, bool *threw, Str *err) {
    *threw = true;
    str_clear(err);
    if (abrupt.type != JS_C_THROW) {
        str_append(err, js_sv(abrupt.label));
        return;
    }
    js_display_append(err, abrupt.value);
    interp->pending_throw = abrupt.value;
    interp->has_pending_throw = true;
}

// ---- coroutines ------------------------------------------------------------
// A generator or async function body runs on its own native stack so that
// `yield`/`await` can stop it mid-expression and a later next()/promise
// settlement can carry on from exactly there. The tree-walking evaluator
// keeps its state in C frames, so switching stacks (ucontext) is what
// makes that possible without rewriting it in continuation-passing style.
#if defined(MEP_JS_COROUTINES)
struct JsCoroutine {
    ucontext_t context;
    ucontext_t resumer;
    void *stack;
    size_t stack_size;
    JsCoroutineBody body;
    void *body_ctx;
    bool started;
    bool finished;
    bool running;
    bool is_async;
    // Generator protocol: what the consumer sent in and how (next/throw/return).
    JsValue sent;
    int sent_mode;  // 0 next(value), 1 throw(value), 2 return(value)
    JsValue yielded;
    JsCompletion result;
    int call_depth;
    JsCoroutine *resumed_by;
    void (*on_finish)(void *ctx);  // async: settle the function's promise
    void *on_finish_ctx;
    JsStackSeg seg;  // for the collector: this stack's used extent while suspended
};

MEP_TLS_DEFINE(, JsCoroutine *, g_js_current_coroutine)
MEP_TLS_DEFINE(static, JsCoroutine *, g_starting_coroutine)
#ifdef __TINYC__
#define g_starting_coroutine (*g_starting_coroutine_slot())
#endif

static void coroutine_release_stack(JsCoroutine *co) {
    if (!co->stack) return;
    js_gc_unregister_coroutine(co);
    munmap(co->stack, co->stack_size);
    co->stack = NULL;
}

static void coroutine_fin(void *cell) { coroutine_release_stack((JsCoroutine *)cell); }

JsCoroutine *js_coroutine_new(JsCoroutineBody body, void *ctx) {
    JsCoroutine *co = (JsCoroutine *)js_gc_alloc_finalized(sizeof(JsCoroutine), coroutine_fin);
    co->body = body;
    co->body_ctx = ctx;
    return co;
}

// Switches stacks, first recording where the stack being left ends (a local
// of this frame, below every caller's). Its registers land in `save`, which
// lives in a coroutine record the collector scans.
static JS_NOINLINE void swap_out(ucontext_t *save, ucontext_t *to, JsStackSeg *leaving) {
    volatile char marker = 0;
    leaving->saved_sp = (char *)&marker;
    swapcontext(save, to);
}

static void coroutine_entry(void) {
    JsCoroutine *self = g_starting_coroutine;
    g_starting_coroutine = NULL;
    self->result = self->body(self->body_ctx);
    self->finished = true;
    self->body = NULL;
    self->body_ctx = NULL;
    js_gc_set_current_seg(self->seg.resumer);
    swap_out(&self->context, &self->resumer, &self->seg);
}

// Runs the coroutine until it next suspends or finishes.
void js_resume_coroutine(JsInterp *interp, JsCoroutine *co) {
    if (co->finished || co->running) return;
    const int outer_depth = interp->call_depth;
    if (!co->started) {
        co->started = true;
        co->stack_size = 8u * 1024u * 1024u;  // address space only; pages commit on touch
        void *mapped = mmap(NULL, co->stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (mapped == MAP_FAILED) {
            co->finished = true;
            co->result = js_c_thr("out of memory starting a coroutine");
            return;
        }
        co->stack = mapped;
        getcontext(&co->context);
        co->context.uc_stack.ss_sp = co->stack;
        co->context.uc_stack.ss_size = co->stack_size;
        co->context.uc_link = NULL;
        makecontext(&co->context, coroutine_entry, 0);
        g_starting_coroutine = co;
        co->call_depth = 0;
        co->seg.top = (char *)co->stack + co->stack_size;
        co->seg.saved_sp = co->seg.top;
        js_gc_register_coroutine(co, &co->seg);
    }
    co->resumed_by = g_js_current_coroutine;
    g_js_current_coroutine = co;
    co->running = true;
    interp->call_depth = co->call_depth;
    JsStackSeg *here = js_gc_current_seg();
    co->seg.resumer = here;
    js_gc_set_current_seg(&co->seg);
    swap_out(&co->resumer, &co->context, here);
    co->running = false;
    co->call_depth = interp->call_depth;
    interp->call_depth = outer_depth;
    g_js_current_coroutine = co->resumed_by;
    if (co->finished) coroutine_release_stack(co);
}

// Called on the coroutine's own stack: hand control back to whoever resumed it.
void js_suspend_coroutine(JsCoroutine *co) {
    js_gc_set_current_seg(co->seg.resumer);
    swap_out(&co->context, &co->resumer, &co->seg);
}

bool js_coroutine_is_async(const JsCoroutine *co) { return co->is_async; }
JsValue js_coroutine_sent(const JsCoroutine *co, int *mode) {
    *mode = co->sent_mode;
    return co->sent;
}
void js_coroutine_send(JsCoroutine *co, JsValue value, int mode) {
    co->sent = value;
    co->sent_mode = mode;
}
void js_coroutine_yield_value(JsCoroutine *co, JsValue value) { co->yielded = value; }
void js_coroutine_run_on_finish(JsCoroutine *co) {
    if (co->finished && co->on_finish) {
        void (*done)(void *) = co->on_finish;
        void *ctx = co->on_finish_ctx;
        co->on_finish = NULL;
        co->on_finish_ctx = NULL;
        done(ctx);
    }
}

typedef struct GenDriveCap {
    JsInterp *interp;
    JsCoroutine *co;
    int mode;
} GenDriveCap;

static JsValue gen_drive(void *cap_, JsVals *args, bool *threw, Str *error) {
    GenDriveCap *cap = (GenDriveCap *)cap_;
    JsInterp *interp = cap->interp;
    JsCoroutine *co = cap->co;
    const int mode = cap->mode;
    JsValue argument = args->len == 0 ? js_undef() : args->items[0];
    if (co->running) {
        *threw = true;
        str_set(error, SV_LIT("generator is already running"));
        return js_undef();
    }
    if (!co->started && mode != 0) {
        // Never started: throw()/return() finish it without running the body.
        co->started = true;
        co->finished = true;
        co->body = NULL;
        co->body_ctx = NULL;
        if (mode == 1) {
            *threw = true;
            str_clear(error);
            js_display_append(error, argument);
            interp->pending_throw = argument;
            interp->has_pending_throw = true;
            return js_undef();
        }
        return js_make_iter_result(argument, true);
    }
    if (co->finished) {
        if (mode == 1) {
            *threw = true;
            str_clear(error);
            js_display_append(error, argument);
            interp->pending_throw = argument;
            interp->has_pending_throw = true;
            return js_undef();
        }
        return js_make_iter_result(mode == 2 ? argument : js_undef(), true);
    }
    co->sent = argument;
    co->sent_mode = mode;
    js_resume_coroutine(interp, co);
    if (!co->finished) return js_make_iter_result(co->yielded, false);
    if (co->result.type == JS_C_THROW) {
        *threw = true;
        str_clear(error);
        js_display_append(error, co->result.value);
        interp->pending_throw = co->result.value;
        interp->has_pending_throw = true;
        return js_undef();
    }
    return js_make_iter_result(co->result.value, true);
}

static JsValue native_this_fn(void *cap, JsVals *args, bool *threw, Str *err) {
    (void)cap;
    (void)args;
    (void)threw;
    (void)err;
    return js_native_this();
}

// The object a generator function call returns: next/throw/return drive the coroutine.
static JsValue make_generator_object(JsInterp *interp, JsCoroutineBody body, void *ctx) {
    JsCoroutine *co = js_coroutine_new(body, ctx);
    JsObject *generator = js_obj_new();
    generator->is_list_iterator = true;  // its own [Symbol.iterator]() is itself
    static const char *const kNames[] = {"next", "throw", "return"};
    for (int mode = 0; mode < 3; mode++) {
        GenDriveCap *cap = JS_CAP(GenDriveCap);
        cap->interp = interp;
        cap->co = co;
        cap->mode = mode;
        js_put(generator, kNames[mode], js_make_native(gen_drive, cap));
    }
    js_put(generator, "@@iterator", js_make_native(native_this_fn, NULL));
    for (int i = 0; i < 3; i++) js_nonenum_add(generator, sv_from_cstr(kNames[i]));
    return js_obj_val(generator);
}

typedef struct CallBodyCtx {
    JsInterp *interp;
    JsObject *body;
    JsVals call_args;
    JsValue receiver;
    bool has_this;
} CallBodyCtx;

static JsCompletion call_body(void *ctx_) {
    CallBodyCtx *ctx = (CallBodyCtx *)ctx_;
    return js_call_function(ctx->interp, ctx->body, &ctx->call_args, ctx->has_this ? &ctx->receiver : NULL);
}

typedef struct AsyncFinishCtx {
    JsInterp *interp;
    JsObject *promise;
    JsCoroutine *raw;
} AsyncFinishCtx;

static void async_finish(void *ctx_) {
    AsyncFinishCtx *ctx = (AsyncFinishCtx *)ctx_;
    JsInterp *interp = ctx->interp;
    size_t held = SIZE_MAX;
    for (size_t i = 0; i < interp->live_coroutines.len; i++)
        if (interp->live_coroutines.items[i] == ctx->raw) {
            held = i;
            break;
        }
    if (held == SIZE_MAX) return;
    JsCoroutine *keep = (JsCoroutine *)interp->live_coroutines.items[held];
    js_ptrs_erase(&interp->live_coroutines, held);
    js_settle_promise(interp, ctx->promise, keep->result.type == JS_C_THROW ? 2 : 1, keep->result.value);
}
#endif  // MEP_JS_COROUTINES

typedef struct SimpleGenState {
    bool started;
    size_t index;
    JsVals values;
} SimpleGenState;

typedef struct SimpleGenCap {
    JsInterp *interp;
    SimpleGenState *state;
    JsObject *body;
    JsVals args;
    JsValue receiver;
} SimpleGenCap;

static JsValue simple_gen_next(void *cap_, JsVals *unused, bool *threw, Str *err) {
    (void)unused;
    SimpleGenCap *cap = (SimpleGenCap *)cap_;
    JsInterp *interp = cap->interp;
    SimpleGenState *state = cap->state;
    if (!state->started) {
        state->started = true;
        JsVals call_args;
        js_vals_copy(&call_args, &cap->args);
        JsVals *previous = interp->yield_values;
        interp->yield_values = &state->values;
        JsCompletion ran = js_call_function(interp, cap->body, &call_args, &cap->receiver);
        interp->yield_values = previous;
        if (js_c_abrupt(ran)) {
            js_rethrow_from_native(interp, ran, threw, err);
            return js_undef();
        }
    }
    JsObject *result = js_obj_new();
    if (state->index < state->values.len) {
        js_put(result, "value", state->values.items[state->index++]);
        js_put(result, "done", js_bool(false));
    } else {
        js_put(result, "value", js_undef());
        js_put(result, "done", js_bool(true));
    }
    return js_obj_val(result);
}

typedef struct SuperCap {
    JsInterp *interp;
    JsEnv *scope;
    JsObject *base_class;
    JsObject *base_method;
} SuperCap;

static JsValue super_constructor(void *cap_, JsVals *super_args, bool *threw, Str *err) {
    SuperCap *cap = (SuperCap *)cap_;
    JsObject *base_class = cap->base_class;
    JsValue base_constructor = base_class->is_class ? js_get(base_class, "constructor") : js_obj_val(base_class);
    JsValue *receiver = js_env_find(cap->scope, SV_LIT("this"));
    if (base_constructor.type != JS_OBJECT || !base_constructor.obj || !base_constructor.obj->is_function || !receiver) {
        *threw = true;
        str_set(err, SV_LIT("super constructor is unavailable"));
        return js_undef();
    }
    JsCompletion called = js_call_function(cap->interp, base_constructor.obj, super_args, receiver);
    if (js_c_abrupt(called)) {
        *threw = true;
        str_clear(err);
        js_display_append(err, called.value);
        return js_undef();
    }
    // A native base (Error, ...) builds its own object: adopt its fields.
    if (base_constructor.obj->native && called.value.type == JS_OBJECT && called.value.obj && receiver->type == JS_OBJECT && receiver->obj) {
        JsObject *from = called.value.obj, *to = receiver->obj;
        for (size_t i = 0; i < from->props.len; i++) {
            if (!from->props.entries[i].alive) continue;
            JsStr *k = from->props.entries[i].key;
            JsValue v = from->props.entries[i].value;
            *js_props_slot_str(&to->props, k) = v;
        }
    }
    return called.value;
}

static JsValue super_method(void *cap_, JsVals *method_args, bool *threw, Str *err) {
    SuperCap *cap = (SuperCap *)cap_;
    JsValue *receiver = js_env_find(cap->scope, SV_LIT("this"));
    if (!receiver) {
        *threw = true;
        str_set(err, SV_LIT("super method receiver is unavailable"));
        return js_undef();
    }
    JsCompletion called = js_call_function(cap->interp, cap->base_method, method_args, receiver);
    if (js_c_abrupt(called)) {
        js_rethrow_from_native(cap->interp, called, threw, err);
        return js_undef();
    }
    return called.value;
}

/**
 * @brief Invokes a callable object (native or user-defined) with the given arguments, enforcing the max call-depth
 * guard for user-defined functions and translating a concise arrow body's expression result or a block body's
 * Return completion into the call's result.
 * @return Normal with the call's result value, or a Throw completion (not callable, call-depth exceeded, or an
 * exception propagated from the callee).
 */
JsCompletion js_call_function(JsInterp *interp, JsObject *fn, JsVals *args, const JsValue *this_value) {
    if (fn->native) {
        bool threw = false;
        Str err = STR_INIT;
        const JsValue *saved_this = g_js_native_this;
        g_js_native_this = this_value;
        interp->has_pending_throw = false;
        JsValue v = fn->native(fn->native_cap, args, &threw, &err);
        g_js_native_this = saved_this;
        if (threw && interp->has_pending_throw) {
            interp->has_pending_throw = false;
            str_free(&err);
            return js_c_thr_val(interp->pending_throw);
        }
        if (threw) return js_c_thr_take(&err);
        str_free(&err);
        return js_c_norm(v);
    }
    if (!fn->fn_node) return js_c_thr("value is not callable");
#if defined(MEP_JS_COROUTINES)
    if (fn->is_async_function && !fn->is_generator_function) {
        // Runs synchronously up to its first `await`, which suspends the
        // coroutine; the awaited promise's settlement resumes it.
        JsObject *body = js_obj_clone(fn);
        body->is_async_function = false;
        JsObject *promise = js_obj_new();
        promise->is_promise = true;
        CallBodyCtx *ctx = JS_CAP(CallBodyCtx);
        ctx->interp = interp;
        ctx->body = body;
        js_vals_copy(&ctx->call_args, args);
        ctx->has_this = this_value != NULL;
        ctx->receiver = ctx->has_this ? *this_value : js_undef();
        JsCoroutine *co = js_coroutine_new(call_body, ctx);
        co->is_async = true;
        js_ptrs_push(&interp->live_coroutines, co);
        js_resume_coroutine(interp, co);
        AsyncFinishCtx *finish = JS_CAP(AsyncFinishCtx);
        finish->interp = interp;
        finish->promise = promise;
        finish->raw = co;
        if (co->finished) async_finish(finish);
        else {
            co->on_finish = async_finish;
            co->on_finish_ctx = finish;
        }
        return js_c_norm(js_obj_val(promise));
    }
    if (fn->is_generator_function) {
        JsObject *body = js_obj_clone(fn);
        body->is_generator_function = false;
        body->is_async_function = false;
        CallBodyCtx *ctx = JS_CAP(CallBodyCtx);
        ctx->interp = interp;
        ctx->body = body;
        js_vals_copy(&ctx->call_args, args);
        ctx->has_this = this_value != NULL;
        ctx->receiver = ctx->has_this ? *this_value : js_undef();
        return js_c_norm(make_generator_object(interp, call_body, ctx));
    }
#endif
    if (fn->is_async_function) {
        JsObject *body = js_obj_clone(fn);
        body->is_async_function = false;
        JsCompletion executed = js_call_function(interp, body, args, this_value);
        JsObject *promise = js_obj_new();
        promise->is_promise = true;
        js_settle_promise(interp, promise, executed.type == JS_C_THROW ? 2 : 1, executed.value);
        return js_c_norm(js_obj_val(promise));
    }
    if (fn->is_generator_function) {
        SimpleGenCap *cap = JS_CAP(SimpleGenCap);
        cap->interp = interp;
        cap->state = (SimpleGenState *)js_gc_alloc(sizeof(SimpleGenState), JS_GC_SCANNED);
        cap->body = js_obj_clone(fn);
        cap->body->is_generator_function = false;
        cap->receiver = this_value ? *this_value : js_undef();
        js_vals_copy(&cap->args, args);
        JsObject *iterator = js_obj_new();
        js_put(iterator, "next", js_make_native(simple_gen_next, cap));
        return js_c_norm(js_obj_val(iterator));
    }
    if (++interp->call_depth > JS_MAX_CALL_DEPTH) {
        interp->call_depth--;
        return js_c_thr("script exceeded maximum call depth (possible unbounded recursion)");
    }
    JsEnv *scope = js_env_new(fn->closure);
    scope->is_function_scope = true;
    // An arrow function has no `this`/`arguments` of its own: leaving them
    // undefined here lets the lookup reach the enclosing function's.
    if (!fn->is_arrow_function) {
        // A plain call sees the window object in sloppy code, undefined in strict code.
        js_env_define(scope, SV_LIT("this"),
                      this_value ? *this_value : (interp->window_object && !fn->fn_node->is_strict ? js_obj_val(interp->window_object) : js_undef()));
        if (fn->fn_node->uses_arguments) {
            JsObject *arguments = js_obj_new();
            arguments->is_array = true;
            for (size_t i = 0; i < args->len; ++i) {
                char buf[24];
                js_props_set(&arguments->props, js_index_key((long)i, buf), args->items[i]);
            }
            js_put(arguments, "length", js_num((double)args->len));
            js_env_define(scope, SV_LIT("arguments"), js_obj_val(arguments));
        }
    }
    if (fn->super_class) {
        JsObject *base_class = fn->super_class;
        SuperCap *cap = JS_CAP(SuperCap);
        cap->interp = interp;
        cap->scope = scope;
        cap->base_class = base_class;
        JsValue super_value = js_make_native(super_constructor, cap);
        // `super.method()` is a method lookup on a receiver-bound facade,
        // while bare `super(...)` remains the base constructor call above.
        JsObject *base_instance_proto = base_class->prototype;
        if (!base_class->is_class) {
            JsValue base_proto = js_get(base_class, "prototype");
            base_instance_proto = base_proto.type == JS_OBJECT ? base_proto.obj : NULL;
        }
        for (JsObject *proto = base_instance_proto; proto; proto = proto->prototype) {
            for (size_t i = 0; i < proto->props.len; i++) {
                const JsPropEntry *entry = &proto->props.entries[i];
                if (!entry->alive) continue;
                if (js_props_has(&super_value.obj->props, js_sv(entry->key))) continue;
                if (entry->value.type != JS_OBJECT || !entry->value.obj || !entry->value.obj->is_function) continue;
                SuperCap *method_cap = JS_CAP(SuperCap);
                method_cap->interp = interp;
                method_cap->scope = scope;
                method_cap->base_method = entry->value.obj;
                JsStr *key = entry->key;
                JsValue method = js_make_native(super_method, method_cap);
                *js_props_slot_str(&super_value.obj->props, key) = method;
            }
        }
        js_env_define(scope, SV_LIT("super"), super_value);
    }
    const JsAst *def = fn->fn_node;
    for (size_t i = 0; i < def->params.len; i++) {
        JsValue value = i < args->len ? args->items[i] : js_undef();
        if (i < def->param_patterns.len && def->param_patterns.items[i]) {
            JsCompletion bound = js_bind_pattern(interp, def->param_patterns.items[i], value, scope);
            if (js_c_abrupt(bound)) {
                interp->call_depth--;
                return bound;
            }
            continue;
        }
        if (value.type == JS_UNDEFINED && i < def->param_defaults.len && def->param_defaults.items[i]) {
            JsCompletion fallback = js_eval_expr(interp, def->param_defaults.items[i], scope);
            if (js_c_abrupt(fallback)) {
                interp->call_depth--;
                return fallback;
            }
            value = fallback.value;
        }
        js_env_define(scope, str_view(&def->params.items[i]), value);
    }
    if (def->rest_param.len) {
        JsObject *rest = js_obj_new();
        rest->is_array = true;
        size_t rest_index = 0;
        for (size_t i = def->params.len; i < args->len; ++i) {
            char buf[24];
            js_props_set(&rest->props, js_index_key((long)rest_index++, buf), args->items[i]);
        }
        js_put(rest, "length", js_num((double)rest_index));
        js_env_define(scope, str_view(&def->rest_param), js_obj_val(rest));
    }
    if (def->arrow_expr_body) {
        // A concise arrow body's expression value *is* the return value --
        // unlike a block body, there's no explicit `return` to produce a
        // Return completion, so this returns straight from the expression's
        // own (already-Normal-or-Throw) completion rather than falling
        // through to the Return-completion check below, which would never
        // match and silently discard the value as undefined.
        JsCompletion body_result = js_eval_expr(interp, def->body.items[0], scope);
        interp->call_depth--;
        if (body_result.type == JS_C_THROW) return body_result;
        return js_c_norm(body_result.value);
    }
    js_hoist_vars(def, &def->body, scope);
    JsCompletion result = js_exec_block_body(interp, &def->body, scope);
    interp->call_depth--;
    if (result.type == JS_C_RETURN) return js_c_norm(result.value);
    if (result.type == JS_C_THROW) return result;
    return js_c_norm0();
}

// Microtasks deliberately share the interpreter and global scope of the
// script that queued them.  Drain the complete FIFO queue: a job may queue
// another job, which must run before control returns to the document loop.
JsCompletion js_drain_microtasks(JsInterp *interp) {
    size_t next = 0;
    while (next < interp->microtasks.len) {
        JsObject *job = (JsObject *)interp->microtasks.items[next++];
        JsVals args = {NULL, 0, 0};
        JsCompletion result = js_call_function(interp, job, &args, NULL);
        if (js_c_abrupt(result)) {
            interp->microtasks.len = 0;
            return result;
        }
    }
    interp->microtasks.len = 0;
    return js_c_norm0();
}

typedef struct DueTimer {
    int64_t deadline;
    long id;
} DueTimer;

static int due_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const DueTimer *x = (const DueTimer *)a, *y = (const DueTimer *)b;
    if (x->deadline != y->deadline) return x->deadline < y->deadline ? -1 : 1;
    if (x->id != y->id) return x->id < y->id ? -1 : 1;
    return 0;
}

JsCompletion js_run_due_timers(JsInterp *interp, bool *ran_any) {
    const int64_t now = js_steady_now_ns();
    // Snapshot what is due, oldest deadline first; a callback may add or
    // clear timers, so each one is looked up again by id when its turn comes.
    DueTimer *due = NULL;
    size_t ndue = 0;
    for (size_t i = 0; i < interp->ntimers; i++) {
        const JsTimer *timer = &interp->timers[i];
        if (!timer->canceled && timer->deadline_ns <= now) {
            due = (DueTimer *)xrealloc(due, (ndue + 1) * sizeof(DueTimer));
            due[ndue].deadline = timer->deadline_ns;
            due[ndue].id = timer->id;
            ndue++;
        }
    }
    if (ndue > 1) sort_stable(due, ndue, sizeof(DueTimer), due_cmp, NULL);
    {
        size_t kept = 0;
        for (size_t i = 0; i < interp->ntimers; i++)
            if (!interp->timers[i].canceled) interp->timers[kept++] = interp->timers[i];
        interp->ntimers = kept;
    }
    for (size_t d = 0; d < ndue; d++) {
        size_t it = SIZE_MAX;
        for (size_t i = 0; i < interp->ntimers; i++)
            if (interp->timers[i].id == due[d].id) {
                it = i;
                break;
            }
        if (it == SIZE_MAX || interp->timers[it].canceled) continue;
        JsObject *callback = interp->timers[it].callback;
        JsVals args;
        js_vals_copy(&args, &interp->timers[it].args);
        if (interp->timers[it].animation_frame) {
            const int64_t microseconds = now / 1000;
            js_vals_push(&args, js_num((double)microseconds / 1000.0));
        }
        if (interp->timers[it].repeat) {
            int64_t interval = interp->timers[it].interval_ms > 4 ? interp->timers[it].interval_ms : 4;
            // now + milliseconds(interval): wraps like the C++ chrono arithmetic did.
            interp->timers[it].deadline_ns = (int64_t)((uint64_t)now + (uint64_t)interval * 1000000u);
        } else
            js_timers_erase(interp, it);
        if (ran_any) *ran_any = true;
        interp->steps = 0;
        JsCompletion result = js_call_function(interp, callback, &args, NULL);
        if (result.type == JS_C_THROW) {
            free(due);
            return result;
        }
        JsCompletion microtasks = js_drain_microtasks(interp);
        if (microtasks.type == JS_C_THROW) {
            free(due);
            return microtasks;
        }
    }
    free(due);
    return js_c_norm0();
}

typedef struct ReactionCap {
    JsInterp *interp;
    JsObject *promise;
    JsObject *on_fulfilled, *on_rejected, *next;
} ReactionCap;

static JsValue reaction_job(void *cap_, JsVals *unused, bool *threw, Str *err) {
    (void)unused;
    (void)threw;
    (void)err;
    ReactionCap *cap = (ReactionCap *)cap_;
    JsObject *promise = cap->promise;
    JsObject *handler = promise->promise_state == 1 ? cap->on_fulfilled : cap->on_rejected;
    JsObject *next = cap->next;
    if (!handler) {
        js_settle_promise(cap->interp, next, promise->promise_state, promise->promise_value);
        return js_undef();
    }
    JsVals args = {NULL, 0, 0};
    js_vals_push(&args, promise->promise_value);
    JsCompletion called = js_call_function(cap->interp, handler, &args, NULL);
    if (called.type == JS_C_THROW) js_settle_promise(cap->interp, next, 2, called.value);
    else js_settle_promise(cap->interp, next, 1, called.value);
    return js_undef();
}

void js_schedule_promise_reaction(JsInterp *interp, JsObject *promise, JsObject *on_fulfilled, JsObject *on_rejected, JsObject *next) {
    ReactionCap *cap = JS_CAP(ReactionCap);
    cap->interp = interp;
    cap->promise = promise;
    cap->on_fulfilled = on_fulfilled;
    cap->on_rejected = on_rejected;
    cap->next = next;
    js_ptrs_push(&interp->microtasks, js_make_native(reaction_job, cap).obj);
}

void js_settle_promise(JsInterp *interp, JsObject *promise, int state, JsValue value) {
    if (!promise || !promise->is_promise || promise->promise_state != 0) return;
    // Adopting another promise preserves the one-way settlement invariant.
    if (state == 1 && value.type == JS_OBJECT && value.obj && value.obj->is_promise) {
        JsObject *adopted = value.obj;
        if (adopted == promise) {
            js_settle_promise(interp, promise, 2, js_strc("promise resolved with itself"));
            return;
        }
        if (adopted->promise_state) js_settle_promise(interp, promise, adopted->promise_state, adopted->promise_value);
        else {
            js_ptrs_push(&adopted->promise_reactions, NULL);
            js_ptrs_push(&adopted->promise_reactions, NULL);
            js_ptrs_push(&adopted->promise_reactions, promise);
        }
        return;
    }
    promise->promise_state = state;
    promise->promise_value = value;
    for (size_t i = 0; i + 2 < promise->promise_reactions.len; i += 3) {
        void **r = promise->promise_reactions.items + i;
        js_schedule_promise_reaction(interp, promise, (JsObject *)r[0], (JsObject *)r[1], (JsObject *)r[2]);
    }
    promise->promise_reactions.len = 0;
}

// Source-ish text for an expression, for error messages ("a.b.c is not a function").
void js_source_excerpt(const JsAst *n, Str *out) {
    if (!n->source) return;
    const Str *src = n->source;
    size_t at = (size_t)(n->pos > 0 ? n->pos : 0);
    if (at > src->len) at = src->len;
    size_t line = 1;
    for (size_t k = 0; k < at; ++k)
        if (src->ptr[k] == '\n') ++line;
    size_t from = at > 60 ? at - 60 : 0;
    size_t count = (at > 60 ? 60 : at) + 40;
    if (from + count > src->len) count = src->len - from;
    str_appendf(out, " [line %zu: `", line);
    size_t start = out->len;
    str_append(out, sv_make(src->ptr ? src->ptr + from : "", count));
    for (size_t k = start; k < out->len; k++)
        if (out->ptr[k] == '\n' || out->ptr[k] == '\r' || out->ptr[k] == '\t') out->ptr[k] = ' ';
    str_append_cstr(out, "`]");
}

void js_describe_expr(const JsAst *n, Str *out) {
    if (n->kind == AST_IDENT) {
        str_append(out, str_view(&n->name));
        return;
    }
    if (n->kind == AST_MEMBER && n->a) {
        js_describe_expr(n->a, out);
        if (n->computed) str_append_cstr(out, "[...]");
        else {
            str_push(out, '.');
            str_append(out, str_view(&n->prop_name));
        }
        return;
    }
    if (n->kind == AST_CALL && n->a) {
        js_describe_expr(n->a, out);
        str_append_cstr(out, "(...)");
        return;
    }
    str_append_cstr(out, "expression");
}

// ---- dates -------------------------------------------------------------------

typedef struct DateCap {
    JsObject *date;
    int which;
} DateCap;

static JsValue date_method(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    DateCap *cap = (DateCap *)cap_;
    JsObject *date = cap->date;
    const int which = cap->which;
    const double ms = date->date_ms;
    if (which == 14) {
        date->date_ms = args->len == 0 ? nan("") : js_to_number(args->items[0]);
        return js_num(date->date_ms);
    }
    if (which == 9) return js_num(ms);
    if (which == 10) {
        Str s = STR_INIT;
        js_date_to_iso(&s, ms);
        return js_str_take(&s);
    }
    if (isnan(ms)) return which >= 11 ? js_strc("Invalid Date") : js_num(ms);
    const time_t seconds = js_d2time(floor(ms / 1000.0));
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    localtime_r(&seconds, &tm);
    char buf[96];
    switch (which) {
        case 0:
            return js_num(tm.tm_year + 1900);
        case 1:
            return js_num(tm.tm_mon);
        case 2:
            return js_num(tm.tm_mday);
        case 3:
            return js_num(tm.tm_wday);
        case 4:
            return js_num(tm.tm_hour);
        case 5:
            return js_num(tm.tm_min);
        case 6:
            return js_num(tm.tm_sec);
        case 7:
            return js_num(ms - floor(ms / 1000.0) * 1000.0);
        // tm_gmtoff is a POSIX extension MSVC's struct tm lacks; the
        // helper reconstructs the same number there.
        case 8:
            return js_num(-(double)platform_gmt_offset_seconds(&tm) / 60.0);
        case 12:
            strftime(buf, sizeof buf, "%a %b %d %Y", &tm);
            return js_strc(buf);
        case 13:
            strftime(buf, sizeof buf, "%H:%M:%S", &tm);
            return js_strc(buf);
        default:
            strftime(buf, sizeof buf, "%a %b %d %Y %H:%M:%S GMT%z", &tm);
            return js_strc(buf);
    }
}

// Date.prototype methods, bound to their receiver (natives get no `this`).
bool js_date_member(JsObject *date, StrView key, JsValue *out) {
    static const struct {
        const char *name;
        int which;
    } kFields[] = {{"getFullYear", 0},        {"getMonth", 1},     {"getDate", 2},          {"getDay", 3},         {"getHours", 4},
                   {"getMinutes", 5},         {"getSeconds", 6},   {"getMilliseconds", 7},  {"getTimezoneOffset", 8}, {"getTime", 9},
                   {"valueOf", 9},            {"toISOString", 10}, {"toJSON", 10},          {"toString", 11},      {"toLocaleString", 11},
                   {"toLocaleDateString", 12}, {"toDateString", 12}, {"toLocaleTimeString", 13}, {"toTimeString", 13}, {"setTime", 14}};
    int which = -1;
    for (size_t i = 0; i < sizeof kFields / sizeof kFields[0]; i++)
        if (sv_eq_cstr(key, kFields[i].name)) {
            which = kFields[i].which;
            break;
        }
    if (which < 0) return false;
    DateCap *cap = JS_CAP(DateCap);
    cap->date = date;
    cap->which = which;
    *out = js_make_native(date_method, cap);
    return true;
}

// ---- operator semantics shared by Binary and compound assignment -------

int32_t js_to_int32(double d) {
    if (!isfinite(d)) return 0;
    double m = fmod(trunc(d), 4294967296.0);
    if (m < 0) m += 4294967296.0;
    return (int32_t)(uint32_t)m;
}
uint32_t js_to_uint32(double d) { return (uint32_t)js_to_int32(d); }

// Abstract (==) equality: same-type falls back to ===, null == undefined,
// number/string/boolean compare numerically, an object against a
// primitive compares through its string form.
bool js_loose_equals(JsValue a, JsValue b) {
    if (a.type == b.type) return js_strict_equals(a, b);
    const bool a_nullish = a.type == JS_NULL || a.type == JS_UNDEFINED;
    const bool b_nullish = b.type == JS_NULL || b.type == JS_UNDEFINED;
    if (a_nullish || b_nullish) return a_nullish && b_nullish;
    if (a.type == JS_OBJECT || b.type == JS_OBJECT) {
        JsValue object = a.type == JS_OBJECT ? a : b;
        JsValue primitive = a.type == JS_OBJECT ? b : a;
        if (primitive.type == JS_NUMBER) return js_to_number(object) == primitive.num;
        return js_str_eq(js_display(object), js_display(primitive));
    }
    return js_to_number(a) == js_to_number(b);
}

// Whether `key` is reachable on `obj` (own data/accessor, or up the prototype chain).
bool js_has_property(JsObject *obj, StrView key) {
    for (JsObject *cur = obj; cur; cur = cur->prototype) {
        if (js_props_has(&cur->props, key) || (cur->getters && js_props_has(cur->getters, key)) || (cur->setters && js_props_has(cur->setters, key)))
            return true;
    }
    return false;
}

// `value instanceof ctor`: ctor's prototype object somewhere on value's chain.
// A class keeps its instances' prototype in its own [[Prototype]] slot (see
// AST_NEW); an ordinary function exposes it as the `prototype` property.
bool js_instance_of(JsValue value, JsValue ctor) {
    if (value.type != JS_OBJECT || !value.obj || ctor.type != JS_OBJECT || !ctor.obj) return false;
    JsObject *target = NULL;
    if (ctor.obj->is_class) target = ctor.obj->prototype;
    else {
        JsValue proto = js_get(ctor.obj, "prototype");
        if (proto.type == JS_OBJECT) target = proto.obj;
    }
    if (!target) return false;
    for (JsObject *cur = value.obj->prototype; cur; cur = cur->prototype) {
        if (cur == target) return true;
    }
    return false;
}

static int str_compare(JsStr *a, JsStr *b) {
    StrView x = js_sv(a), y = js_sv(b);
    size_t n = x.len < y.len ? x.len : y.len;
    int c = n ? memcmp(x.ptr, y.ptr, n) : 0;
    if (c) return c;
    return x.len < y.len ? -1 : x.len > y.len ? 1 : 0;
}

JsCompletion js_apply_binary(const char *op, JsValue lv, JsValue rv) {
    if (!strcmp(op, "+")) {
        if (lv.type == JS_STRING || rv.type == JS_STRING || lv.type == JS_OBJECT || rv.type == JS_OBJECT) {
            return js_c_norm(js_str_val(js_str_concat(js_display(lv), js_display(rv))));
        }
        return js_c_norm(js_num(js_to_number(lv) + js_to_number(rv)));
    }
    if (!strcmp(op, "-")) return js_c_norm(js_num(js_to_number(lv) - js_to_number(rv)));
    if (!strcmp(op, "*")) return js_c_norm(js_num(js_to_number(lv) * js_to_number(rv)));
    if (!strcmp(op, "/")) return js_c_norm(js_num(js_to_number(lv) / js_to_number(rv)));
    if (!strcmp(op, "%")) return js_c_norm(js_num(fmod(js_to_number(lv), js_to_number(rv))));
    if (!strcmp(op, "**")) return js_c_norm(js_num(pow(js_to_number(lv), js_to_number(rv))));
    if (!strcmp(op, "===")) return js_c_norm(js_bool(js_strict_equals(lv, rv)));
    if (!strcmp(op, "!==")) return js_c_norm(js_bool(!js_strict_equals(lv, rv)));
    if (!strcmp(op, "==")) return js_c_norm(js_bool(js_loose_equals(lv, rv)));
    if (!strcmp(op, "!=")) return js_c_norm(js_bool(!js_loose_equals(lv, rv)));
    if (!strcmp(op, "&")) return js_c_norm(js_num(js_to_int32(js_to_number(lv)) & js_to_int32(js_to_number(rv))));
    if (!strcmp(op, "|")) return js_c_norm(js_num(js_to_int32(js_to_number(lv)) | js_to_int32(js_to_number(rv))));
    if (!strcmp(op, "^")) return js_c_norm(js_num(js_to_int32(js_to_number(lv)) ^ js_to_int32(js_to_number(rv))));
    if (!strcmp(op, "<<")) return js_c_norm(js_num((int32_t)(js_to_uint32(js_to_number(lv)) << (js_to_uint32(js_to_number(rv)) & 31u))));
    if (!strcmp(op, ">>")) return js_c_norm(js_num(js_to_int32(js_to_number(lv)) >> (js_to_uint32(js_to_number(rv)) & 31u)));
    if (!strcmp(op, ">>>")) return js_c_norm(js_num(js_to_uint32(js_to_number(lv)) >> (js_to_uint32(js_to_number(rv)) & 31u)));
    if (!strcmp(op, "<") || !strcmp(op, ">") || !strcmp(op, "<=") || !strcmp(op, ">=")) {
        bool result;
        if (lv.type == JS_STRING && rv.type == JS_STRING) {
            int c = str_compare(lv.str, rv.str);
            result = !strcmp(op, "<") ? c < 0 : !strcmp(op, ">") ? c > 0 : !strcmp(op, "<=") ? c <= 0 : c >= 0;
        } else {
            double a = js_to_number(lv), b = js_to_number(rv);
            result = !strcmp(op, "<") ? a < b : !strcmp(op, ">") ? a > b : !strcmp(op, "<=") ? a <= b : a >= b;
        }
        return js_c_norm(js_bool(result));
    }
    if (!strcmp(op, "instanceof")) return js_c_norm(js_bool(js_instance_of(lv, rv)));
    if (!strcmp(op, "in")) {
        if (rv.type != JS_OBJECT || !rv.obj) return js_c_thr("right-hand side of 'in' is not an object");
        Str scratch = STR_INIT;
        const StrView key = js_property_key(lv, &scratch);
        JsCompletion r;
        long index = 0;
        // Event handler properties exist (as null) on every event target:
        // frameworks probe `'oninput' in document` to detect event support.
        if ((rv.obj->dom_node || rv.obj->is_document || rv.obj->is_window) && key.len > 2 && key.ptr[0] == 'o' && key.ptr[1] == 'n') r = js_c_norm(js_bool(true));
        else if (rv.obj->is_array && js_is_array_index_key(key, &index)) r = js_c_norm(js_bool(js_props_has(&rv.obj->props, key)));
        else r = js_c_norm(js_bool(js_has_property(rv.obj, key) || js_get_prop(rv.obj, key).type != JS_UNDEFINED));
        str_free(&scratch);
        return r;
    }
    Str msg = STR_INIT;
    str_appendf(&msg, "unsupported binary operator '%s'", op);
    return js_c_thr_take(&msg);
}

// `var` names a function body (or program) declares, not descending into
// nested functions/classes -- cached on the owning node.
static void collect_pattern_names(const JsPattern *pattern, StrList *out) {
    if (pattern->kind == PAT_IDENT) {
        strlist_push(out, str_view(&pattern->name));
        return;
    }
    for (size_t i = 0; i < pattern->elements.len; i++)
        if (pattern->elements.items[i]) collect_pattern_names(pattern->elements.items[i], out);
    for (size_t i = 0; i < pattern->properties.len; i++)
        if (pattern->properties.items[i].pattern) collect_pattern_names(pattern->properties.items[i].pattern, out);
    if (pattern->rest) collect_pattern_names(pattern->rest, out);
}

static void collect_var_names(const JsAst *n, StrList *out) {
    if (n->kind == AST_FUNCTION_DECL || n->kind == AST_FUNCTION_EXPR || n->kind == AST_CLASS) return;
    if (n->kind == AST_VAR_DECL && n->boolean) {
        for (size_t i = 0; i < n->declarators.len; i++) strlist_push(out, str_view(&n->declarators.items[i].name));
        for (size_t i = 0; i < n->pattern_declarators.len; i++)
            if (n->pattern_declarators.items[i].pattern) collect_pattern_names(n->pattern_declarators.items[i].pattern, out);
    }
    if (n->kind == AST_FOR && n->boolean && n->name.len) strlist_push(out, str_view(&n->name));
    for (size_t i = 0; i < n->body.len; i++)
        if (n->body.items[i]) collect_var_names(n->body.items[i], out);
    const JsAst *children[] = {n->init, n->then_branch, n->else_branch, n->c};
    for (size_t i = 0; i < 4; i++)
        if (children[i]) collect_var_names(children[i], out);
    for (size_t i = 0; i < n->switch_cases.len; i++)
        for (size_t k = 0; k < n->switch_cases.items[i].body.len; k++)
            if (n->switch_cases.items[i].body.items[k]) collect_var_names(n->switch_cases.items[i].body.items[k], out);
}

void js_hoist_vars(const JsAst *owner, const JsAstList *body, JsEnv *scope) {
    JsAst *mut = (JsAst *)owner;  // the cache is logically const (C++ `mutable`)
    if (!owner->hoisted_computed) {
        for (size_t i = 0; i < body->len; i++)
            if (body->items[i]) collect_var_names(body->items[i], &mut->hoisted_vars);
        mut->hoisted_computed = true;
    }
    for (size_t i = 0; i < owner->hoisted_vars.len; i++) {
        StrView name = str_view(&owner->hoisted_vars.items[i]);
        if (!js_env_vars_get(scope, name)) js_env_define(scope, name, js_undef());
    }
}

void js_json_quote(StrView text, Str *out) {
    str_push(out, '"');
    for (size_t i = 0; i < text.len; i++) {
        const char raw = text.ptr[i];
        const unsigned char c = (unsigned char)raw;
        switch (raw) {
            case '"':
                str_append_cstr(out, "\\\"");
                break;
            case '\\':
                str_append_cstr(out, "\\\\");
                break;
            case '\n':
                str_append_cstr(out, "\\n");
                break;
            case '\r':
                str_append_cstr(out, "\\r");
                break;
            case '\t':
                str_append_cstr(out, "\\t");
                break;
            case '\b':
                str_append_cstr(out, "\\b");
                break;
            case '\f':
                str_append_cstr(out, "\\f");
                break;
            default:
                if (c < 0x20) str_appendf(out, "\\u%04x", c);
                else str_push(out, raw);
        }
    }
    str_push(out, '"');
}

// JSON.stringify: own enumerable keys in order, toJSON() honoured,
// functions/undefined/symbols dropped (null inside arrays), optional indent.
// Returns false when the value has no JSON form at all.
bool js_json_stringify(JsInterp *interp, JsValue input, StrView indent, StrView current, Str *out, bool *threw, Str *error, int depth) {
    if (depth > 200) {
        *threw = true;
        str_set(error, SV_LIT("Converting circular structure to JSON"));
        return false;
    }
    JsValue value = input;
    if (value.type == JS_OBJECT && value.obj && !value.obj->is_function) {
        JsCompletion to_json = js_member_get(interp, value, SV_LIT("toJSON"));
        if (!js_c_abrupt(to_json) && to_json.value.type == JS_OBJECT && to_json.value.obj && to_json.value.obj->is_function) {
            JsVals no_args = {NULL, 0, 0};
            JsCompletion converted = js_call_function(interp, to_json.value.obj, &no_args, &value);
            if (js_c_abrupt(converted)) {
                *threw = true;
                str_clear(error);
                js_display_append(error, converted.value);
                return false;
            }
            value = converted.value;
        }
    }
    switch (value.type) {
        case JS_UNDEFINED:
            return false;
        case JS_NULL:
            str_append_cstr(out, "null");
            return true;
        case JS_BOOLEAN:
            str_append_cstr(out, value.boolean ? "true" : "false");
            return true;
        case JS_NUMBER:
            if (isfinite(value.num)) js_number_append(out, value.num);
            else str_append_cstr(out, "null");
            return true;
        case JS_STRING:
            js_json_quote(js_sv(value.str), out);
            return true;
        case JS_OBJECT:
            break;
    }
    if (!value.obj || value.obj->is_function || value.obj->is_symbol) return false;
    Str inner = str_from(current);
    str_append(&inner, indent);
    Str separator = STR_INIT;
    if (indent.len == 0) str_push(&separator, ',');
    else {
        str_append_cstr(&separator, ",\n");
        str_append(&separator, str_view(&inner));
    }
    bool first = true;
    bool ok = true;
    if (value.obj->is_array) {
        str_push(out, '[');
        for (long i = 0; i < js_array_length(value.obj); ++i) {
            if (first) {
                if (indent.len) {
                    str_push(out, '\n');
                    str_append(out, str_view(&inner));
                }
            } else
                str_append(out, str_view(&separator));
            first = false;
            char buf[24];
            if (!js_json_stringify(interp, js_get_prop(value.obj, js_index_key(i, buf)), indent, str_view(&inner), out, threw, error, depth + 1)) {
                if (*threw) {
                    ok = false;
                    goto done;
                }
                str_append_cstr(out, "null");
            }
        }
        if (!first && indent.len) {
            str_push(out, '\n');
            str_append(out, current);
        }
        str_push(out, ']');
        goto done;
    }
    str_push(out, '{');
    {
        JsPtrs keys;
        js_enumerable_keys(value.obj, &keys);
        for (size_t k = 0; k < keys.len; k++) {
            JsStr *key = (JsStr *)keys.items[k];
            Str member = STR_INIT;
            if (!js_json_stringify(interp, js_get_prop(value.obj, js_sv(key)), indent, str_view(&inner), &member, threw, error, depth + 1)) {
                str_free(&member);
                if (*threw) {
                    ok = false;
                    goto done;
                }
                continue;
            }
            if (first) {
                if (indent.len) {
                    str_push(out, '\n');
                    str_append(out, str_view(&inner));
                }
            } else
                str_append(out, str_view(&separator));
            first = false;
            js_json_quote(js_sv(key), out);
            str_append_cstr(out, indent.len == 0 ? ":" : ": ");
            str_append(out, str_view(&member));
            str_free(&member);
        }
    }
    if (!first && indent.len) {
        str_push(out, '\n');
        str_append(out, current);
    }
    str_push(out, '}');
done:
    str_free(&inner);
    str_free(&separator);
    return ok;
}

// Drains anything iterable into a list: arrays, strings, Map/Set, iterator
// objects, and objects with a [Symbol.iterator]() method.
bool js_iterate_values(JsInterp *interp, JsValue source, JsVals *out, Str *error) {
    if (source.type == JS_STRING) {
        StrView s = js_sv(source.str);
        for (size_t i = 0; i < s.len;) {
            const unsigned char lead = (unsigned char)s.ptr[i];
            const size_t width = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
            size_t take = i + width <= s.len ? width : s.len - i;
            js_vals_push(out, js_strv(sv_make(s.ptr + i, take)));
            s = js_sv(source.str);
            i += width;
        }
        return true;
    }
    if (source.type != JS_OBJECT || !source.obj) {
        str_clear(error);
        js_display_append(error, source);
        str_append_cstr(error, " is not iterable");
        return false;
    }
    JsObject *obj = source.obj;
    if (obj->is_array) {
        const long length = js_array_length(obj);
        for (long i = 0; i < length; ++i) {
            char buf[24];
            js_vals_push(out, js_get_prop(obj, js_index_key(i, buf)));
        }
        return true;
    }
    if (obj->is_set) {
        for (size_t i = 0; i + 1 < obj->collection_entries.len; i += 2) js_vals_push(out, obj->collection_entries.items[i]);
        return true;
    }
    if (obj->is_map) {
        for (size_t i = 0; i + 1 < obj->collection_entries.len; i += 2) js_vals_push(out, js_make_array(obj->collection_entries.items + i, 2));
        return true;
    }
    JsValue iterator = source;
    if (!obj->is_list_iterator) {
        JsCompletion factory = js_member_get(interp, source, SV_LIT("@@iterator"));
        if (js_c_abrupt(factory)) {
            str_clear(error);
            js_display_append(error, factory.value);
            return false;
        }
        if (factory.value.type == JS_OBJECT && factory.value.obj && factory.value.obj->is_function) {
            JsVals no_args = {NULL, 0, 0};
            JsCompletion made = js_call_function(interp, factory.value.obj, &no_args, &source);
            if (js_c_abrupt(made)) {
                str_clear(error);
                js_display_append(error, made.value);
                return false;
            }
            iterator = made.value;
        }
    }
    if (iterator.type != JS_OBJECT || !iterator.obj) {
        str_set(error, SV_LIT("object is not iterable"));
        return false;
    }
    JsValue next = js_get(iterator.obj, "next");
    if (next.type != JS_OBJECT || !next.obj || !next.obj->is_function) {
        str_set(error, SV_LIT("object is not iterable"));
        return false;
    }
    for (long guard = 0; guard < 10000000; ++guard) {
        JsVals no_args = {NULL, 0, 0};
        JsCompletion step = js_call_function(interp, next.obj, &no_args, &iterator);
        if (js_c_abrupt(step)) {
            str_clear(error);
            js_display_append(error, step.value);
            return false;
        }
        if (step.value.type != JS_OBJECT || !step.value.obj) {
            str_set(error, SV_LIT("iterator result is not an object"));
            return false;
        }
        if (js_truthy(js_get(step.value.obj, "done"))) return true;
        js_vals_push(out, js_get(step.value.obj, "value"));
    }
    str_set(error, SV_LIT("iterator did not finish"));
    return false;
}

// `key` on the builtin constructor's prototype object (String.prototype.x, ...).
JsValue js_builtin_proto_lookup(JsInterp *interp, const char *ctor_name, StrView key) {
    JsValue *ctor = js_env_find(interp->global, sv_from_cstr(ctor_name));
    if (!ctor || ctor->type != JS_OBJECT || !ctor->obj) return js_undef();
    JsValue *proto = js_own(ctor->obj, "prototype");
    if (!proto || proto->type != JS_OBJECT || !proto->obj) return js_undef();
    return js_get_prop(proto->obj, key);
}

// X.prototype itself, as a value (null when X isn't set up).
JsValue js_builtin_proto_lookup_object(JsInterp *interp, const char *ctor_name) {
    JsValue *ctor = js_env_find(interp->global, sv_from_cstr(ctor_name));
    if (!ctor || ctor->type != JS_OBJECT || !ctor->obj) return js_null();
    JsValue *proto = js_own(ctor->obj, "prototype");
    return proto ? *proto : js_null();
}
