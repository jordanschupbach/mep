// The embedded JS engine's runtime and public API (js_engine.h): starting
// a page's scripts, ES modules, pumping timers/microtasks, and host events.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "base/sort.h"
#include "embed/js/prelude.js.h"
#include "js_engine.h"
#include "js_engine_internal.h"
#include "url_util.h"

// Style-cascade dirty flag (see js_engine.h). The mutation sites call
// js_mark_html_style_dirty(); the host polls js_take_html_style_dirty().
static bool g_html_style_dirty = false;
void js_mark_html_style_dirty(void) { g_html_style_dirty = true; }
bool js_take_html_style_dirty(void) {
    bool d = g_html_style_dirty;
    g_html_style_dirty = false;
    return d;
}

// An ES module: its program, scope, namespace and how loading went.
typedef struct JsModule {
    JsStr *url;
    const JsAst *program;
    JsEnv *env;
    JsObject *namespace_object;
    int state;  // 0 created, 1 linking/evaluating, 2 done, 3 failed
    JsValue failure;
    JsProps resolved;  // specifier -> absolute URL (string values)
} JsModule;

// Everything a page's scripts need to keep running after load: the
// interpreter (globals, timers, microtasks, suspended coroutines), the
// parsed programs its function objects point into, and the host callbacks.
// Heap-allocated and never moved: native closures hold pointers into it.
// The whole struct is a GC root range.
struct JsRuntime {
    HtmlDoc *doc;
    JsInterp interp;
    JsAstPool programs;  // every node this runtime parsed
    Str **sources;       // what each program's nodes quote in errors
    size_t nsources, sources_cap;
    JsPtrs modules;  // JsModule*
    JsLineFn on_console_log;
    void *log_ctx;
    JsLineFn on_error;
    void *error_ctx;
    bool dom_dirty;
};

static const Str *add_source(JsRuntime *runtime, StrView text) {
    if (runtime->nsources == runtime->sources_cap) {
        runtime->sources_cap = runtime->sources_cap ? runtime->sources_cap * 2 : 8;
        runtime->sources = (Str **)xrealloc(runtime->sources, runtime->sources_cap * sizeof(Str *));
    }
    Str *s = (Str *)xmalloc(sizeof(Str));
    *s = str_from(text);
    runtime->sources[runtime->nsources++] = s;
    return s;
}

static void on_error_msg(JsRuntime *runtime, const Str *msg) { runtime->on_error(runtime->error_ctx, str_view(msg)); }

// Scopes g_js_active_interp/g_js_active_doc (and the AST pool) to one entry into script code.
typedef struct ActiveRuntime {
    JsInterp *saved_interp;
    HtmlDoc *saved_doc;
    JsAstPool *saved_pool;
} ActiveRuntime;

static ActiveRuntime active_enter(JsRuntime *runtime) {
    ActiveRuntime a = {g_js_active_interp, g_js_active_doc, g_js_ast_pool};
    g_js_active_interp = &runtime->interp;
    g_js_active_doc = runtime->doc;
    g_js_ast_pool = &runtime->programs;
    return a;
}

static void active_leave(ActiveRuntime a) {
    g_js_active_interp = a.saved_interp;
    g_js_active_doc = a.saved_doc;
    g_js_ast_pool = a.saved_pool;
}

static void report_abrupt(JsRuntime *runtime, const char *what, JsCompletion completion) {
    if (completion.type != JS_C_THROW) return;
    Str msg = str_from_cstr(what);
    str_append_cstr(&msg, ": ");
    js_display_append(&msg, js_wrap_thrown(&runtime->interp, completion.value));
    on_error_msg(runtime, &msg);
    str_free(&msg);
}

static void report_event_error(JsRuntime *runtime, const Str *error) {
    Str msg = str_from_cstr("event error: ");
    str_append(&msg, str_view(error));
    on_error_msg(runtime, &msg);
    str_free(&msg);
}

static void fire_lifecycle_event(JsRuntime *runtime, DomNode *target, const char *type, bool bubbles) {
    if (!target) return;
    JsVals args = {NULL, 0, 0};
    js_vals_push(&args, js_make_synthetic_event(sv_from_cstr(type), bubbles, false));
    bool threw = false;
    Str error = STR_INIT;
    runtime->interp.steps = 0;
    (void)js_dispatch_dom_event(&runtime->interp, runtime->doc, target, &args, &threw, &error);
    if (threw) report_event_error(runtime, &error);
    str_free(&error);
    report_abrupt(runtime, "microtask error", js_drain_microtasks(&runtime->interp));
}

// ---- modules ----------------------------------------------------------------------

static bool read_module_source(StrView url, Str *out, Str *error) {
    if (url_is_http(url)) {
        if (!html_have_url_fetcher()) {
            str_set(error, SV_LIT("no network access for "));
            str_append(error, url);
            return false;
        }
        HtmlFetchResponse got;
        html_fetch_response_init(&got);
        html_fetch_url(url, &got);
        if (got.error.len || got.status < 200 || got.status >= 300) {
            str_set(error, SV_LIT("Failed to fetch module "));
            str_append(error, url);
            if (!got.error.len) str_appendf(error, " (%d)", got.status);
            else {
                str_append_cstr(error, ": ");
                str_append(error, str_view(&got.error));
            }
            html_fetch_response_free(&got);
            return false;
        }
        str_free(out);
        *out = got.body;
        str_init(&got.body);
        html_fetch_response_free(&got);
        return true;
    }
    if (sv_starts_with(url, SV_LIT("file://"))) {
        Str path = str_from(sv_tail(url, 7));
        bool ok = js_read_file(str_cstr(&path), out);
        str_free(&path);
        if (!ok) {
            str_set(error, SV_LIT("Failed to read module "));
            str_append(error, url);
            return false;
        }
        return true;
    }
    str_set(error, SV_LIT("unsupported module URL "));
    str_append(error, url);
    return false;
}

static JsModule *find_module(JsRuntime *runtime, StrView url) {
    for (size_t i = 0; i < runtime->modules.len; i++) {
        JsModule *m = (JsModule *)runtime->modules.items[i];
        if (sv_eq(js_sv(m->url), url)) return m;
    }
    return NULL;
}

// module.resolved[specifier] (the empty string when it was never resolved).
static StrView resolved_url(JsModule *module, StrView specifier) {
    JsValue *v = js_props_get(&module->resolved, specifier);
    return v ? js_sv(v->str) : sv_make("", 0);
}

// Where `name` exported by `module` really lives: the environment and local
// binding, following `export ... from` chains and `export *`.
static bool resolve_module_export(JsRuntime *runtime, JsModule *module, StrView name, JsEnv **out_env, JsStr **out_name, int depth) {
    if (depth > 32) return false;
    const JsModuleExportList *exports = &module->program->module_exports;
    for (size_t i = 0; i < exports->len; i++) {
        const JsModuleExport *entry = &exports->items[i];
        if (!sv_eq(str_view(&entry->exported), name)) continue;
        if (!entry->from_specifier.len) {
            *out_env = module->env;
            *out_name = js_str_from_str(&entry->local);
            return true;
        }
        JsModule *dep = find_module(runtime, resolved_url(module, str_view(&entry->from_specifier)));
        if (!dep) return false;
        if (sv_eq_cstr(str_view(&entry->from_name), "*")) {
            Str ns_name = str_from_cstr("*ns:");
            str_append(&ns_name, str_view(&entry->exported));
            str_push(&ns_name, '*');
            *out_env = module->env;
            *out_name = js_str_from_str(&ns_name);
            str_free(&ns_name);
            return true;
        }
        return resolve_module_export(runtime, dep, str_view(&entry->from_name), out_env, out_name, depth + 1);
    }
    if (sv_eq_cstr(name, "default")) return false;
    for (size_t i = 0; i < exports->len; i++) {
        const JsModuleExport *entry = &exports->items[i];
        if (!sv_eq_cstr(str_view(&entry->exported), "*")) continue;
        JsModule *dep = find_module(runtime, resolved_url(module, str_view(&entry->from_specifier)));
        if (dep && resolve_module_export(runtime, dep, name, out_env, out_name, depth + 1)) return true;
    }
    return false;
}

static bool strlist_has(const StrList *l, StrView s) {
    for (size_t i = 0; i < l->len; i++)
        if (sv_eq(str_view(&l->items[i]), s)) return true;
    return false;
}

static void collect_module_export_names(JsRuntime *runtime, JsModule *module, StrList *names, int depth) {
    if (depth > 32) return;
    const JsModuleExportList *exports = &module->program->module_exports;
    for (size_t i = 0; i < exports->len; i++) {
        const JsModuleExport *entry = &exports->items[i];
        if (!sv_eq_cstr(str_view(&entry->exported), "*")) {
            if (!strlist_has(names, str_view(&entry->exported))) strlist_push(names, str_view(&entry->exported));
            continue;
        }
        JsModule *dep = find_module(runtime, resolved_url(module, str_view(&entry->from_specifier)));
        if (!dep) continue;
        StrList inherited = {0};
        collect_module_export_names(runtime, dep, &inherited, depth + 1);
        for (size_t k = 0; k < inherited.len; k++) {
            StrView name = str_view(&inherited.items[k]);
            if (!sv_eq_cstr(name, "default") && !strlist_has(names, name)) strlist_push(names, name);
        }
        strlist_free(&inherited);
    }
}

typedef struct ExportCap {
    JsEnv *env;
    JsStr *name;
} ExportCap;

static JsValue export_getter(void *cap_, JsVals *args, bool *threw, Str *error) {
    (void)args;
    ExportCap *cap = (ExportCap *)cap_;
    JsValue *slot = js_env_find_own(cap->env, js_sv(cap->name), 0);
    if (!slot) {
        *threw = true;
        str_set(error, SV_LIT("Cannot access '"));
        str_append(error, js_sv(cap->name));
        str_append_cstr(error, "' before initialization");
        return js_undef();
    }
    return *slot;
}

static int str_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return sv_cmp(str_view((const Str *)a), str_view((const Str *)b));
}

// The module namespace object: one live accessor per export.
static JsObject *module_namespace(JsRuntime *runtime, JsModule *module) {
    if (module->namespace_object) return module->namespace_object;
    JsObject *ns = js_obj_new();
    module->namespace_object = ns;
    StrList names = {0};
    collect_module_export_names(runtime, module, &names, 0);
    // Distinct names: any sort gives std::sort's order.
    if (names.len > 1) sort_stable(names.items, names.len, sizeof(Str), str_cmp, NULL);
    for (size_t i = 0; i < names.len; i++) {
        JsEnv *env = NULL;
        JsStr *target = NULL;
        if (!resolve_module_export(runtime, module, str_view(&names.items[i]), &env, &target, 0)) continue;
        ExportCap *cap = JS_CAP(ExportCap);
        cap->env = env;
        cap->name = target;
        js_accessor_set(&ns->getters, str_view(&names.items[i]), js_make_native(export_getter, cap).obj);
    }
    strlist_free(&names);
    ns->frozen = true;
    return ns;
}

static JsCompletion module_fail(JsModule *module, JsValue reason) {
    module->state = 3;
    module->failure = reason;
    return js_c_thr_val(reason);
}

static JsCompletion module_fail_msg(JsModule *module, Str *msg) {
    JsValue reason = js_str_take(msg);
    return module_fail(module, reason);
}

// Fetches, parses, links and evaluates the module at `url` (once), its
// dependencies first. Returns its namespace object.
static JsCompletion load_module(JsRuntime *runtime, StrView url, const Str *inline_source) {
    JsInterp *interp = &runtime->interp;
    JsModule *existing = find_module(runtime, url);
    if (existing) {
        if (existing->state == 3) return js_c_thr_val(existing->failure);
        return js_c_norm(js_obj_val(module_namespace(runtime, existing)));  // also the answer inside an import cycle
    }
    JsModule *module = (JsModule *)js_gc_alloc(sizeof(JsModule), JS_GC_SCANNED);
    module->url = js_str_from_sv(url);
    js_ptrs_push(&runtime->modules, module);

    Str source = STR_INIT;
    if (inline_source) str_set(&source, str_view(inline_source));
    else {
        Str error = STR_INIT;
        if (!read_module_source(url, &source, &error)) {
            str_free(&source);
            return module_fail_msg(module, &error);
        }
        str_free(&error);
    }
    g_js_parse_source = add_source(runtime, str_view(&source));
    g_js_parse_pos = 0;
    JsParser *parser = js_parser_new(str_view(&source));
    js_parser_set_strict(parser);  // module code is always strict
    JsAst *program = js_parser_parse_program(parser);
    g_js_parse_source = NULL;
    str_free(&source);
    if (!js_parser_ok(parser)) {
        Str msg = str_from_cstr("SyntaxError in ");
        str_append(&msg, url);
        str_append_cstr(&msg, ": ");
        str_append(&msg, str_view(js_parser_error(parser)));
        js_parser_free(parser);
        return module_fail_msg(module, &msg);
    }
    js_parser_free(parser);
    module->program = program;
    module->state = 1;
    module->env = js_env_new(interp->global);
    module->env->is_function_scope = true;
    js_env_define(module->env, SV_LIT("this"), js_undef());
    js_env_define(module->env, SV_LIT("*module-url*"), js_strv(url));

    // Dependencies first, in source order (imports and re-exports alike).
    StrList specifiers = {0};
    for (size_t i = 0; i < program->module_imports.len; i++) {
        StrView spec = str_view(&program->module_imports.items[i].specifier);
        if (!strlist_has(&specifiers, spec)) strlist_push(&specifiers, spec);
    }
    for (size_t i = 0; i < program->module_exports.len; i++) {
        StrView spec = str_view(&program->module_exports.items[i].from_specifier);
        if (spec.len && !strlist_has(&specifiers, spec)) strlist_push(&specifiers, spec);
    }
    for (size_t i = 0; i < specifiers.len; i++) {
        StrView specifier = str_view(&specifiers.items[i]);
        const bool relative = sv_starts_with(specifier, SV_LIT("./")) || sv_starts_with(specifier, SV_LIT("../")) || sv_starts_with(specifier, SV_LIT("/")) ||
                              url_has_scheme(specifier);
        if (!relative) {
            Str msg = str_from_cstr("Failed to resolve module specifier \"");
            str_append(&msg, specifier);
            str_append_cstr(&msg, "\" (bare specifiers need an import map)");
            strlist_free(&specifiers);
            return module_fail_msg(module, &msg);
        }
        Str resolved = url_resolve(url, specifier);
        js_props_set(&module->resolved, specifier, js_strs(&resolved));
        str_free(&resolved);
        JsCompletion dependency = load_module(runtime, resolved_url(module, specifier), NULL);
        if (dependency.type == JS_C_THROW) {
            strlist_free(&specifiers);
            return module_fail(module, dependency.value);
        }
    }
    strlist_free(&specifiers);
    // Link: every import becomes an alias of the exporter's binding.
    for (size_t i = 0; i < program->module_imports.len; i++) {
        const JsModuleImport *entry = &program->module_imports.items[i];
        if (!entry->imported.len) continue;
        JsModule *dependency = find_module(runtime, resolved_url(module, str_view(&entry->specifier)));
        if (sv_eq_cstr(str_view(&entry->imported), "*")) {
            js_env_define(module->env, str_view(&entry->local), js_obj_val(module_namespace(runtime, dependency)));
            continue;
        }
        JsEnv *target_env = NULL;
        JsStr *target_name = NULL;
        if (!resolve_module_export(runtime, dependency, str_view(&entry->imported), &target_env, &target_name, 0)) {
            Str msg = str_from_cstr("SyntaxError: The requested module '");
            str_append(&msg, str_view(&entry->specifier));
            str_append_cstr(&msg, "' does not provide an export named '");
            str_append(&msg, str_view(&entry->imported));
            str_push(&msg, '\'');
            return module_fail_msg(module, &msg);
        }
        js_env_add_alias(module->env, str_view(&entry->local), target_env, js_sv(target_name));
    }
    for (size_t i = 0; i < program->module_exports.len; i++) {
        const JsModuleExport *entry = &program->module_exports.items[i];
        if (sv_eq_cstr(str_view(&entry->from_name), "*") && !sv_eq_cstr(str_view(&entry->exported), "*")) {
            Str ns_name = str_from_cstr("*ns:");
            str_append(&ns_name, str_view(&entry->exported));
            str_push(&ns_name, '*');
            JsModule *dep = find_module(runtime, resolved_url(module, str_view(&entry->from_specifier)));
            js_env_define(module->env, str_view(&ns_name), js_obj_val(module_namespace(runtime, dep)));
            str_free(&ns_name);
        }
    }
    interp->steps = 0;
    js_hoist_vars(program, &program->body, module->env);
    JsCompletion ran = js_exec_block_body(interp, &program->body, module->env);
    if (ran.type == JS_C_THROW) return module_fail(module, ran.value);
    module->state = 2;
    return js_c_norm(js_obj_val(module_namespace(runtime, module)));
}

static JsCompletion load_module_hook(void *ctx, StrView url) { return load_module((JsRuntime *)ctx, url, NULL); }

// ---- public API ----------------------------------------------------------------------

static JS_NOINLINE JsRuntime *start_scripts(HtmlDoc *doc, JsLineFn on_console_log, void *log_ctx, JsLineFn on_error, void *error_ctx) {
    JsRuntime *runtime = (JsRuntime *)xcalloc(1, sizeof(JsRuntime));
    js_gc_add_root(runtime, sizeof *runtime);
    runtime->doc = doc;
    runtime->on_console_log = on_console_log;
    runtime->log_ctx = log_ctx;
    runtime->on_error = on_error;
    runtime->error_ctx = error_ctx;
    JsInterp *interp = &runtime->interp;
    interp->next_timer_id = 1;
    interp->global = js_env_new(NULL);
    interp->global->is_function_scope = true;
    ActiveRuntime active = active_enter(runtime);
    js_install_globals(interp, doc, interp->global, on_console_log, log_ctx);
    {
        // The JavaScript half of the standard library (src/embed/js/prelude.js):
        // the parts clearer written in JavaScript than as C natives. It runs
        // on the engine it extends, so it stays ES5-plain.
        JsParser *prelude_parser = js_parser_new(sv_from_cstr(kEmbed_js_prelude_js));
        JsAst *prelude = js_parser_parse_program(prelude_parser);
        if (!js_parser_ok(prelude_parser)) {
            Str msg = str_from_cstr("prelude parse error: ");
            str_append(&msg, str_view(js_parser_error(prelude_parser)));
            on_error_msg(runtime, &msg);
            str_free(&msg);
        } else {
            JsEnv *scope = interp->global;
            js_hoist_vars(prelude, &prelude->body, scope);
            report_abrupt(runtime, "prelude error", js_exec_block_body(interp, &prelude->body, scope));
        }
        js_parser_free(prelude_parser);
    }
    // All script tags in one document share the same global scope, and each
    // parsed program stays alive with the runtime: function objects point
    // into its AST and may be called long after the script finished.
    str_set(&interp->document_url, str_view(&doc->document_url));
    interp->load_module = load_module_hook;
    interp->load_module_ctx = runtime;
    for (size_t script_index = 0; script_index < doc->scripts.len; ++script_index) {
        if (script_index < doc->script_info.len && doc->script_info.items[script_index].is_module) continue;  // deferred: below
        StrView script = str_view(&doc->scripts.items[script_index]);
        g_js_parse_source = add_source(runtime, script);
        g_js_parse_pos = 0;
        JsParser *parser = js_parser_new(script);
        JsAst *program = js_parser_parse_program(parser);
        g_js_parse_source = NULL;
        if (!js_parser_ok(parser)) {
            Str msg = str_from_cstr("script parse error: ");
            str_append(&msg, str_view(js_parser_error(parser)));
            on_error_msg(runtime, &msg);
            str_free(&msg);
            js_parser_free(parser);
            continue;
        }
        js_parser_free(parser);
        JsEnv *scope = interp->global;
        interp->steps = 0;
        js_hoist_vars(program, &program->body, scope);
        report_abrupt(runtime, "script error", js_exec_block_body(interp, &program->body, scope));
        report_abrupt(runtime, "microtask error", js_drain_microtasks(interp));
    }
    // Module scripts are deferred: they run once the classic ones have, in
    // document order, each in its own scope with its imports linked first.
    size_t inline_count = 0;
    for (size_t script_index = 0; script_index < doc->scripts.len && script_index < doc->script_info.len; ++script_index) {
        const HtmlScriptInfo *info = &doc->script_info.items[script_index];
        if (!info->is_module) continue;
        Str url = STR_INIT;
        if (!info->url.len) {
            str_set(&url, str_view(&doc->document_url));
            str_appendf(&url, "#inline-module-%zu", ++inline_count);
        } else
            str_set(&url, str_view(&info->url));
        Str module_source = str_from(str_view(&doc->scripts.items[script_index]));
        report_abrupt(runtime, "module error", load_module(runtime, str_view(&url), &module_source));
        report_abrupt(runtime, "microtask error", js_drain_microtasks(interp));
        str_free(&module_source);
        str_free(&url);
    }
    // The document is parsed and its scripts have run: the two lifecycle
    // events pages hang their start-up code on.
    JsValue *document = js_env_find(interp->global, SV_LIT("document"));
    if (document && document->type == JS_OBJECT && document->obj) js_put(document->obj, "readyState", js_strc("interactive"));
    fire_lifecycle_event(runtime, doc->root, "DOMContentLoaded", true);
    document = js_env_find(interp->global, SV_LIT("document"));
    if (document && document->type == JS_OBJECT && document->obj) js_put(document->obj, "readyState", js_strc("complete"));
    fire_lifecycle_event(runtime, &js_dom_event_state(doc)->window_node, "load", false);
    bool ran = false;
    report_abrupt(runtime, "timer error", js_run_due_timers(interp, &ran));
    // Attribute/class/tree mutations can affect inherited and selector based
    // styles. Layout reads ComputedStyle directly, so refresh it once after
    // the document's synchronous script sequence completes.
    html_compute_styles(doc);
    active_leave(active);
    return runtime;
}

JsRuntime *js_start_scripts(HtmlDoc *doc, JsLineFn on_console_log, void *log_ctx, JsLineFn on_error, void *error_ctx) {
    char marker = 0;
    js_gc_enter(&marker);
    JsRuntime *runtime = start_scripts(doc, on_console_log, log_ctx, on_error, error_ctx);
    js_gc_leave();
    return runtime;
}

void js_runtime_free(JsRuntime *runtime) {
    if (!runtime) return;
    js_ast_pool_free(&runtime->programs);
    for (size_t i = 0; i < runtime->nsources; i++) {
        str_free(runtime->sources[i]);
        free(runtime->sources[i]);
    }
    free(runtime->sources);
    str_free(&runtime->interp.document_url);
    js_gc_remove_root(runtime);
    free(runtime);
    // What only this runtime kept alive goes now (the rest of the heap is
    // freed outright once nothing is rooted at all).
    js_gc_collect();
}

static JS_NOINLINE bool pump_scripts(JsRuntime *runtime) {
    ActiveRuntime active = active_enter(runtime);
    bool ran = runtime->interp.microtasks.len != 0;
    report_abrupt(runtime, "microtask error", js_drain_microtasks(&runtime->interp));
    report_abrupt(runtime, "timer error", js_run_due_timers(&runtime->interp, &ran));
    if (ran) html_compute_styles(runtime->doc);
    active_leave(active);
    return ran;
}

bool js_pump_scripts(JsRuntime *runtime) {
    char marker = 0;
    js_gc_enter(&marker);
    bool ran = pump_scripts(runtime);
    js_gc_leave();
    return ran;
}

double js_scripts_next_wake_ms(const JsRuntime *runtime) {
    if (runtime->interp.microtasks.len) return 0;
    double soonest = -1;
    const int64_t now = js_steady_now_ns();
    for (size_t i = 0; i < runtime->interp.ntimers; i++) {
        const JsTimer *timer = &runtime->interp.timers[i];
        if (timer->canceled) continue;
        const int64_t diff = (int64_t)((uint64_t)timer->deadline_ns - (uint64_t)now);
        const double wait = js_maxd(0.0, (double)diff / 1000000.0);
        if (soonest < 0 || wait < soonest) soonest = wait;
    }
    return soonest;
}

static JS_NOINLINE bool scripts_click(JsRuntime *runtime, DomNode *node) {
    ActiveRuntime active = active_enter(runtime);
    bool threw = false;
    Str error = STR_INIT;
    runtime->interp.steps = 0;
    const bool proceed = js_activate_dom_node(runtime->doc, node, &threw, &error);
    if (threw) report_event_error(runtime, &error);
    str_free(&error);
    report_abrupt(runtime, "microtask error", js_drain_microtasks(&runtime->interp));
    html_compute_styles(runtime->doc);
    active_leave(active);
    return proceed && !threw;
}

bool js_scripts_click(JsRuntime *runtime, DomNode *node) {
    if (!node) return false;
    char marker = 0;
    js_gc_enter(&marker);
    bool r = scripts_click(runtime, node);
    js_gc_leave();
    return r;
}

static JS_NOINLINE bool scripts_dispatch_event(JsRuntime *runtime, DomNode *node, StrView type, bool bubbles) {
    ActiveRuntime active = active_enter(runtime);
    bool threw = false;
    Str error = STR_INIT;
    runtime->interp.steps = 0;
    const bool proceed = js_fire_dom_event(runtime->doc, node, type, bubbles, &threw, &error);
    if (threw) report_event_error(runtime, &error);
    str_free(&error);
    report_abrupt(runtime, "microtask error", js_drain_microtasks(&runtime->interp));
    html_compute_styles(runtime->doc);
    active_leave(active);
    return proceed;
}

bool js_scripts_dispatch_event(JsRuntime *runtime, DomNode *node, StrView type, bool bubbles) {
    if (!node) return true;
    char marker = 0;
    js_gc_enter(&marker);
    bool r = scripts_dispatch_event(runtime, node, type, bubbles);
    js_gc_leave();
    return r;
}

typedef struct KeyArgs {
    StrView type, key, code;
    bool shift, ctrl, alt, meta;
    bool with_code;  // ScriptsDispatchKey's event shape (code/repeat/isTrusted)
} KeyArgs;

static JS_NOINLINE bool scripts_dispatch_key(JsRuntime *runtime, DomNode *node, const KeyArgs *k) {
    ActiveRuntime active = active_enter(runtime);
    bool threw = false;
    Str error = STR_INIT;
    runtime->interp.steps = 0;
    JsValue event = js_make_synthetic_event(k->type, true, true);
    if (k->with_code) {
        js_put(event.obj, "key", js_strv(k->key));
        js_put(event.obj, "code", js_strv(k->code));
        js_put(event.obj, "shiftKey", js_bool(k->shift));
        js_put(event.obj, "ctrlKey", js_bool(k->ctrl));
        js_put(event.obj, "altKey", js_bool(k->alt));
        js_put(event.obj, "metaKey", js_bool(false));
        js_put(event.obj, "repeat", js_bool(false));
        js_put(event.obj, "isTrusted", js_bool(true));
    } else {
        // A KeyboardEvent the way pages read it: `key` plus the modifier flags
        // (the `(e.ctrlKey||e.metaKey) && e.key === 'k'` global-shortcut idiom).
        js_put(event.obj, "key", js_strv(k->key));
        js_put(event.obj, "ctrlKey", js_bool(k->ctrl));
        js_put(event.obj, "shiftKey", js_bool(k->shift));
        js_put(event.obj, "altKey", js_bool(k->alt));
        js_put(event.obj, "metaKey", js_bool(k->meta));
    }
    JsVals args = {NULL, 0, 0};
    js_vals_push(&args, event);
    const JsValue result = js_dispatch_dom_event(&runtime->interp, runtime->doc, node, &args, &threw, &error);
    const bool proceed = threw ? false : js_truthy(result);
    if (threw) report_event_error(runtime, &error);
    str_free(&error);
    report_abrupt(runtime, "microtask error", js_drain_microtasks(&runtime->interp));
    html_compute_styles(runtime->doc);
    active_leave(active);
    return proceed;
}

bool js_scripts_dispatch_key(JsRuntime *runtime, DomNode *node, StrView type, StrView key, StrView code, bool shift, bool ctrl, bool alt) {
    if (!node) return true;
    KeyArgs k = {type, key, code, shift, ctrl, alt, false, true};
    char marker = 0;
    js_gc_enter(&marker);
    bool r = scripts_dispatch_key(runtime, node, &k);
    js_gc_leave();
    return r;
}

bool js_scripts_dispatch_key_event(JsRuntime *runtime, DomNode *node, StrView type, StrView key, bool ctrl, bool shift, bool alt, bool meta) {
    if (!node) return true;
    KeyArgs k = {type, key, sv_make("", 0), shift, ctrl, alt, meta, false};
    char marker = 0;
    js_gc_enter(&marker);
    bool r = scripts_dispatch_key(runtime, node, &k);
    js_gc_leave();
    return r;
}

static JS_NOINLINE void scripts_dispatch_window_event(JsRuntime *runtime, StrView type) {
    ActiveRuntime active = active_enter(runtime);
    bool threw = false;
    Str error = STR_INIT;
    runtime->interp.steps = 0;
    JsVals args = {NULL, 0, 0};
    js_vals_push(&args, js_make_synthetic_event(type, /*bubbles=*/false, /*cancelable=*/false));
    (void)js_dispatch_dom_event(&runtime->interp, runtime->doc, &js_dom_event_state(runtime->doc)->window_node, &args, &threw, &error);
    if (threw) report_event_error(runtime, &error);
    str_free(&error);
    report_abrupt(runtime, "microtask error", js_drain_microtasks(&runtime->interp));
    // No style recompute here, deliberately: `scroll` fires on every scrolled
    // frame and its listeners are rAF-throttled anyway -- class mutations
    // they make raise the style-dirty flag, which the host's per-frame
    // restyle already consumes.
    active_leave(active);
}

void js_scripts_dispatch_window_event(JsRuntime *runtime, StrView type) {
    char marker = 0;
    js_gc_enter(&marker);
    scripts_dispatch_window_event(runtime, type);
    js_gc_leave();
}

bool js_scripts_have_listeners(JsRuntime *runtime) {
    char marker = 0;
    js_gc_enter(&marker);
    JsDomEventState *state = js_dom_event_state(runtime->doc);
    bool any = state->listeners.count != 0 || state->property_handlers.count != 0;
    js_gc_leave();
    return any;
}

void js_run_scripts(HtmlDoc *doc, JsLineFn on_console_log, void *log_ctx, JsLineFn on_error, void *error_ctx) {
    // One-shot form: run to the end of load and let the runtime go. Nodes
    // keep no pointers into it (listeners live in doc->js_event_state, which
    // the caller should treat as dead once this returns).
    JsRuntime *runtime = js_start_scripts(doc, on_console_log, log_ctx, on_error, error_ctx);
    html_doc_reset_js_event_state(doc);
    js_runtime_free(runtime);
}
