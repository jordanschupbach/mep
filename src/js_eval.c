// The embedded JS engine's expression and statement evaluators and
// declaration-pattern binding (see js_engine_internal.h).

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "js_engine_internal.h"
#include "url_util.h"

static bool is_fn(JsValue v) { return v.type == JS_OBJECT && v.obj && v.obj->is_function; }

static JsCompletion c_label(JsCompletionType type, const Str *label) {
    JsCompletion c = {type, js_undef(), label->len ? js_str_from_str(label) : NULL};
    return c;
}
static bool label_empty(const JsCompletion *c) { return js_str_len(c->label) == 0; }
static bool label_is(const JsCompletion *c, const Str *name) { return sv_eq(js_sv(c->label), str_view(name)); }

static JsValue object_prototype(JsInterp *interp) {
    JsValue *object_ctor = js_env_find(interp->global, SV_LIT("Object"));
    if (object_ctor && object_ctor->type == JS_OBJECT && object_ctor->obj) return js_get(object_ctor->obj, "prototype");
    return js_undef();
}

static bool window_has(JsInterp *interp, StrView name) {
    return interp->window_object && (js_has_property(interp->window_object, name) || js_get_prop(interp->window_object, name).type != JS_UNDEFINED);
}

#if defined(MEP_JS_COROUTINES)
typedef struct AwaitCap {
    JsInterp *interp;
    JsObject *adopted;
    JsCoroutine *co;
    int mode;
} AwaitCap;

static JsValue await_settle(void *cap_, JsVals *values, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    AwaitCap *cap = (AwaitCap *)cap_;
    js_settle_promise(cap->interp, cap->adopted, cap->mode, values->len == 0 ? js_undef() : values->items[0]);
    return js_undef();
}
#endif

static JsCompletion eval_await(JsInterp *interp, const JsAst *n, JsEnv *env);
static JsCompletion eval_yield(JsInterp *interp, const JsAst *n, JsEnv *env);
static JsCompletion eval_new(JsInterp *interp, const JsAst *n, JsEnv *env);

static bool assign_to(JsInterp *interp, const JsAst *target, JsValue val, JsEnv *env, JsCompletion *out);
static JsCompletion assign_pattern(JsInterp *interp, const JsAst *target, JsValue value, JsEnv *env);

JsCompletion js_eval_expr(JsInterp *interp, const JsAst *n, JsEnv *env) {
    JsCompletion guard;
    if (js_step_guard(interp, &guard)) return guard;

    switch (n->kind) {
        case AST_NUMBER_LIT:
            return js_c_norm(js_num(n->num));
        case AST_STRING_LIT:
            return js_c_norm(js_strs(&n->str));
        case AST_BOOL_LIT:
            return js_c_norm(js_bool(n->boolean));
        case AST_NULL_LIT:
            return js_c_norm(js_null());
        case AST_UNDEFINED_LIT:
            return js_c_norm0();
        case AST_AWAIT:
            return eval_await(interp, n, env);
        case AST_TEMPLATE_LIT: {
            JsStr *out = NULL;
            size_t expr_i = 0;
            for (size_t i = 0; i < n->is_expr_part.len; i++) {
                if (!n->is_expr_part.items[i]) {
                    out = js_str_concat(out, js_str_from_str(&n->template_texts.items[i]));
                } else {
                    JsCompletion c = js_eval_expr(interp, n->template_exprs.items[expr_i++], env);
                    if (js_c_abrupt(c)) return c;
                    out = js_str_concat(out, js_display(c.value));
                }
            }
            return js_c_norm(js_str_val(out ? out : js_str_new(NULL, 0)));
        }
        case AST_ARRAY_LIT: {
            JsObject *obj = js_obj_new();
            obj->is_array = true;
            size_t out_index = 0;
            char buf[24];
            for (size_t i = 0; i < n->elements.len; i++) {
                JsCompletion c = js_eval_expr(interp, n->elements.items[i], env);
                if (js_c_abrupt(c)) return c;
                const bool spread = i < n->element_spread.len && n->element_spread.items[i];
                if (spread) {
                    JsVals spread_values = {NULL, 0, 0};
                    Str spread_error = STR_INIT;
                    if (!js_iterate_values(interp, c.value, &spread_values, &spread_error)) return js_c_thr_take(&spread_error);
                    str_free(&spread_error);
                    for (size_t k = 0; k < spread_values.len; k++) js_props_set(&obj->props, js_index_key((long)out_index++, buf), spread_values.items[k]);
                } else {
                    js_props_set(&obj->props, js_index_key((long)out_index++, buf), c.value);
                }
            }
            js_put(obj, "length", js_num((double)out_index));
            return js_c_norm(js_obj_val(obj));
        }
        case AST_OBJECT_LIT: {
            JsObject *obj = js_obj_new();
            JsValue prototype = object_prototype(interp);
            if (prototype.type == JS_OBJECT) obj->prototype = prototype.obj;
            for (size_t i = 0; i < n->obj_props.len; ++i) {
                const JsAstNamed *kv = &n->obj_props.items[i];
                const bool spread = i < n->obj_prop_spread.len && n->obj_prop_spread.items[i];
                if (spread) {
                    JsCompletion source = js_eval_expr(interp, kv->node, env);
                    if (js_c_abrupt(source)) return source;
                    if (source.value.type != JS_OBJECT || !source.value.obj) return js_c_thr("object spread requires an object");
                    JsPtrs keys;
                    js_enumerable_keys(source.value.obj, &keys);
                    for (size_t k = 0; k < keys.len; k++) {
                        JsStr *spread_key = (JsStr *)keys.items[k];
                        JsValue v = js_get_prop(source.value.obj, js_sv(spread_key));
                        *js_props_slot_str(&obj->props, spread_key) = v;
                    }
                    continue;
                }
                JsStr *key = NULL;
                if (i < n->obj_prop_key_exprs.len && n->obj_prop_key_exprs.items[i]) {
                    JsCompletion key_completion = js_eval_expr(interp, n->obj_prop_key_exprs.items[i], env);
                    if (js_c_abrupt(key_completion)) return key_completion;
                    key = js_property_key_str(key_completion.value);
                } else {
                    key = js_str_from_str(&kv->name);
                }
                JsCompletion c = js_eval_expr(interp, kv->node, env);
                if (js_c_abrupt(c)) return c;
                const int accessor = i < n->obj_prop_accessor.len ? n->obj_prop_accessor.items[i] : 0;
                if (accessor != 0 && c.value.type == JS_OBJECT && c.value.obj) {
                    js_accessor_set(accessor == 1 ? &obj->getters : &obj->setters, js_sv(key), c.value.obj);
                    continue;
                }
                *js_props_slot_str(&obj->props, key) = c.value;
            }
            return js_c_norm(js_obj_val(obj));
        }
        case AST_IDENT: {
            const JsValue *slot = js_env_find(env, str_view(&n->name));
            if (slot) return js_c_norm(*slot);
            if (window_has(interp, str_view(&n->name))) return js_c_norm(js_get_prop(interp->window_object, str_view(&n->name)));
            Str msg = STR_INIT;
            str_push(&msg, '\'');
            str_append(&msg, str_view(&n->name));
            str_append_cstr(&msg, "' is not defined");
            js_source_excerpt(n, &msg);
            return js_c_thr_take(&msg);
        }
        case AST_YIELD:
            return eval_yield(interp, n, env);
        case AST_IMPORT_DECL:
            return js_c_norm0();
        case AST_EXPORT_DEFAULT: {
            JsCompletion value = js_eval_expr(interp, n->a, env);
            if (js_c_abrupt(value)) return value;
            js_env_define(js_env_function_scope(env), SV_LIT("*default*"), value.value);
            return js_c_norm0();
        }
        case AST_IMPORT_META: {
            JsObject *meta = js_obj_new();
            const JsValue *url = js_env_find(env, SV_LIT("*module-url*"));
            js_put(meta, "url", url ? *url : js_strs(&interp->document_url));
            return js_c_norm(js_obj_val(meta));
        }
        case AST_DYNAMIC_IMPORT: {
            JsCompletion specifier = js_eval_expr(interp, n->a, env);
            if (js_c_abrupt(specifier)) return specifier;
            const JsValue *base = js_env_find(env, SV_LIT("*module-url*"));
            JsStr *base_str = base ? js_display(*base) : NULL;
            JsStr *spec_str = js_display(specifier.value);
            Str url = url_resolve(base ? js_sv(base_str) : str_view(&interp->document_url), js_sv(spec_str));
            JsObject *promise = js_obj_new();
            promise->is_promise = true;
            JsCompletion loaded = interp->load_module ? interp->load_module(interp->load_module_ctx, str_view(&url)) : js_c_thr("import() is unavailable here");
            str_free(&url);
            js_settle_promise(interp, promise, loaded.type == JS_C_THROW ? 2 : 1, loaded.type == JS_C_THROW ? js_wrap_thrown(interp, loaded.value) : loaded.value);
            return js_c_norm(js_obj_val(promise));
        }
        case AST_SEQUENCE: {
            JsCompletion last = js_c_norm0();
            for (size_t i = 0; i < n->body.len; i++) {
                last = js_eval_expr(interp, n->body.items[i], env);
                if (js_c_abrupt(last)) return last;
            }
            return last;
        }
        case AST_REGEX_LIT: {
            bool threw = false;
            Str err = STR_INIT;
            JsValue prototype = js_builtin_proto_lookup_object(interp, "RegExp");
            JsValue value = js_new_regexp(prototype.type == JS_OBJECT ? prototype.obj : NULL, str_view(&n->str), str_view(&n->op), true, &threw, &err);
            if (threw) return js_c_thr_take(&err);
            str_free(&err);
            return js_c_norm(value);
        }
        case AST_UNARY: {
            if (js_ast_op_is(n, "typeof") && n->a->kind == AST_IDENT && !js_env_find(env, str_view(&n->a->name)) && !window_has(interp, str_view(&n->a->name))) {
                return js_c_norm(js_strc("undefined"));  // never a ReferenceError
            }
            if (js_ast_op_is(n, "delete")) {
                if (n->a->kind != AST_MEMBER) return js_c_norm(js_bool(true));
                JsCompletion target = js_eval_expr(interp, n->a->a, env);
                if (js_c_abrupt(target)) return target;
                if (target.value.type != JS_OBJECT || !target.value.obj) return js_c_norm(js_bool(true));
                JsStr *key;
                if (n->a->computed) {
                    JsCompletion keyc = js_eval_expr(interp, n->a->b, env);
                    if (js_c_abrupt(keyc)) return keyc;
                    key = js_property_key_str(keyc.value);
                } else {
                    key = js_str_from_str(&n->a->prop_name);
                }
                if (target.value.obj->frozen) return js_c_norm(js_bool(false));
                js_props_erase(&target.value.obj->props, js_sv(key));
                if (target.value.obj->getters) js_props_erase(target.value.obj->getters, js_sv(key));
                if (target.value.obj->setters) js_props_erase(target.value.obj->setters, js_sv(key));
                return js_c_norm(js_bool(true));
            }
            JsCompletion c = js_eval_expr(interp, n->a, env);
            if (js_c_abrupt(c)) return c;
            if (js_ast_op_is(n, "void")) return js_c_norm0();
            if (js_ast_op_is(n, "~")) return js_c_norm(js_num(~js_to_int32(js_to_number(c.value))));
            if (js_ast_op_is(n, "-")) return js_c_norm(js_num(-js_to_number(c.value)));
            if (js_ast_op_is(n, "+")) return js_c_norm(js_num(js_to_number(c.value)));
            if (js_ast_op_is(n, "!")) return js_c_norm(js_bool(!js_truthy(c.value)));
            if (js_ast_op_is(n, "typeof")) {
                switch (c.value.type) {
                    case JS_UNDEFINED:
                        return js_c_norm(js_strc("undefined"));
                    case JS_NULL:
                        return js_c_norm(js_strc("object"));
                    case JS_NUMBER:
                        return js_c_norm(js_strc("number"));
                    case JS_STRING:
                        return js_c_norm(js_strc("string"));
                    case JS_BOOLEAN:
                        return js_c_norm(js_strc("boolean"));
                    case JS_OBJECT:
                        if (c.value.obj && c.value.obj->is_symbol) return js_c_norm(js_strc("symbol"));
                        return js_c_norm(js_strc(c.value.obj && (c.value.obj->is_function || c.value.obj->is_class) ? "function" : "object"));
                }
            }
            return js_c_thr("unsupported unary operator");
        }
        case AST_UPDATE: {
            JsCompletion cur = js_eval_expr(interp, n->a, env);
            if (js_c_abrupt(cur)) return cur;
            double old_val = js_to_number(cur.value);
            double new_val = js_ast_op_is(n, "++") ? old_val + 1 : old_val - 1;
            JsCompletion out = js_c_norm0();
            if (!assign_to(interp, n->a, js_num(new_val), env, &out)) return out;
            // Prefix yields the updated value (n->boolean==true, see parse_unary);
            // postfix yields the pre-update value -- the one real behavioral
            // difference between `++i` and `i++` this engine bothers to model.
            return js_c_norm(js_num(n->boolean ? new_val : old_val));
        }
        case AST_LOGICAL: {
            JsCompletion l = js_eval_expr(interp, n->a, env);
            if (js_c_abrupt(l)) return l;
            if (js_ast_op_is(n, "&&")) return js_truthy(l.value) ? js_eval_expr(interp, n->b, env) : l;
            if (js_ast_op_is(n, "??")) return (l.value.type == JS_NULL || l.value.type == JS_UNDEFINED) ? js_eval_expr(interp, n->b, env) : l;
            return js_truthy(l.value) ? l : js_eval_expr(interp, n->b, env);
        }
        case AST_BINARY: {
            JsCompletion l = js_eval_expr(interp, n->a, env);
            if (js_c_abrupt(l)) return l;
            JsCompletion r = js_eval_expr(interp, n->b, env);
            if (js_c_abrupt(r)) return r;
            return js_apply_binary(str_cstr(&n->op), l.value, r.value);
        }
        case AST_ASSIGN: {
            JsCompletion rhs;
            if (js_ast_op_is(n, "=")) {
                rhs = js_eval_expr(interp, n->b, env);
            } else {
                JsCompletion cur = js_eval_expr(interp, n->a, env);
                if (js_c_abrupt(cur)) return cur;
                // Logical assignment short-circuits: the right side only
                // runs (and the target is only written) when it decides the result.
                if (js_ast_op_is(n, "&&=") && !js_truthy(cur.value)) return js_c_norm(cur.value);
                if (js_ast_op_is(n, "||=") && js_truthy(cur.value)) return js_c_norm(cur.value);
                if (js_ast_op_is(n, "?\?=") && cur.value.type != JS_NULL && cur.value.type != JS_UNDEFINED) return js_c_norm(cur.value);
                JsCompletion r = js_eval_expr(interp, n->b, env);
                if (js_c_abrupt(r)) return r;
                if (js_ast_op_is(n, "&&=") || js_ast_op_is(n, "||=") || js_ast_op_is(n, "?\?=")) rhs = js_c_norm(r.value);
                else {
                    char op[8];
                    size_t len = n->op.len - 1 < sizeof op - 1 ? n->op.len - 1 : sizeof op - 1;
                    memcpy(op, n->op.ptr, len);
                    op[len] = '\0';
                    rhs = js_apply_binary(op, cur.value, r.value);
                }
            }
            if (js_c_abrupt(rhs)) return rhs;
            if (js_ast_op_is(n, "=") && (n->a->kind == AST_ARRAY_LIT || n->a->kind == AST_OBJECT_LIT)) {
                JsCompletion assigned = assign_pattern(interp, n->a, rhs.value, env);
                if (js_c_abrupt(assigned)) return assigned;
                return js_c_norm(rhs.value);
            }
            JsCompletion out = js_c_norm0();
            if (!assign_to(interp, n->a, rhs.value, env, &out)) return out;
            return js_c_norm(rhs.value);
        }
        case AST_MEMBER: {
            JsCompletion objc = js_eval_expr(interp, n->a, env);
            if (js_c_abrupt(objc)) return objc;
            if (objc.value.type == JS_NULL || objc.value.type == JS_UNDEFINED) {
                if (n->optional) return js_c_norm0();
                Str msg = STR_INIT;
                str_append_cstr(&msg, "cannot read property '");
                if (n->computed) str_append_cstr(&msg, "[...]");
                else str_append(&msg, str_view(&n->prop_name));
                str_append_cstr(&msg, "' of ");
                js_display_append(&msg, objc.value);
                str_append_cstr(&msg, " (");
                js_describe_expr(n->a, &msg);
                str_push(&msg, ')');
                js_source_excerpt(n, &msg);
                return js_c_thr_take(&msg);
            }
            if (n->computed) {
                JsCompletion keyc = js_eval_expr(interp, n->b, env);
                if (js_c_abrupt(keyc)) return keyc;
                Str scratch = STR_INIT;
                StrView key = js_property_key(keyc.value, &scratch);
                JsCompletion r = js_member_get(interp, objc.value, key);
                str_free(&scratch);
                return r;
            }
            return js_member_get(interp, objc.value, str_view(&n->prop_name));
        }
        case AST_CALL: {
            JsCompletion calleec = js_eval_expr(interp, n->a, env);
            if (js_c_abrupt(calleec)) return calleec;
            // A method call: the Member evaluation just above left its base here.
            const bool has_receiver = n->a->kind == AST_MEMBER && calleec.value.type == JS_OBJECT && calleec.value.obj &&
                                      interp->member_receiver_fn == calleec.value.obj;
            JsValue receiver = has_receiver ? interp->member_receiver : js_undef();
            interp->member_receiver_fn = NULL;
            if (!is_fn(calleec.value)) {
                const bool chained_optional_member = n->a && n->a->kind == AST_MEMBER && n->a->optional;
                if ((n->optional || chained_optional_member) && (calleec.value.type == JS_NULL || calleec.value.type == JS_UNDEFINED)) {
                    return js_c_norm0();
                }
                Str msg = STR_INIT;
                js_describe_expr(n->a, &msg);
                str_append_cstr(&msg, " is not a function");
                js_source_excerpt(n, &msg);
                return js_c_thr_take(&msg);
            }
            JsVals args = {NULL, 0, 0};
            for (size_t i = 0; i < n->args.len; ++i) {
                JsCompletion c = js_eval_expr(interp, n->args.items[i], env);
                if (js_c_abrupt(c)) return c;
                const bool spread = i < n->arg_spread.len && n->arg_spread.items[i];
                if (spread) {
                    Str spread_error = STR_INIT;
                    if (!js_iterate_values(interp, c.value, &args, &spread_error)) return js_c_thr_take(&spread_error);
                    str_free(&spread_error);
                } else {
                    js_vals_push(&args, c.value);
                }
            }
            if (has_receiver) return js_call_function(interp, calleec.value.obj, &args, &receiver);
            return js_call_function(interp, calleec.value.obj, &args, NULL);
        }
        case AST_TAGGED_CALL: {
            JsCompletion callee = js_eval_expr(interp, n->a, env);
            if (js_c_abrupt(callee)) return callee;
            if (!is_fn(callee.value)) return js_c_thr("tag is not a function");
            const JsAst *template_node = n->b;
            JsObject *strings = js_obj_new();
            strings->is_array = true;
            size_t string_index = 0;
            char buf[24];
            for (size_t i = 0; i < template_node->is_expr_part.len; ++i)
                if (!template_node->is_expr_part.items[i])
                    js_props_set(&strings->props, js_index_key((long)string_index++, buf), js_strs(&template_node->template_texts.items[i]));
            js_put(strings, "length", js_num((double)string_index));
            JsVals args = {NULL, 0, 0};
            js_vals_push(&args, js_obj_val(strings));
            for (size_t i = 0; i < template_node->template_exprs.len; i++) {
                JsCompletion value = js_eval_expr(interp, template_node->template_exprs.items[i], env);
                if (js_c_abrupt(value)) return value;
                js_vals_push(&args, value.value);
            }
            return js_call_function(interp, callee.value.obj, &args, NULL);
        }
        case AST_NEW:
            return eval_new(interp, n, env);
        case AST_CONDITIONAL: {
            JsCompletion c = js_eval_expr(interp, n->a, env);
            if (js_c_abrupt(c)) return c;
            return js_truthy(c.value) ? js_eval_expr(interp, n->b, env) : js_eval_expr(interp, n->c, env);
        }
        case AST_FUNCTION_EXPR: {
            JsObject *obj = js_obj_new();
            obj->is_function = true;
            obj->is_generator_function = n->is_generator;
            obj->is_async_function = n->is_async;
            obj->is_arrow_function = n->is_arrow;
            obj->fn_node = n;
            obj->closure = env;
            return js_c_norm(js_obj_val(obj));
        }
        default:
            return js_c_thr("expression not supported in this context");
    }
}

#if defined(MEP_JS_COROUTINES)
static JsValue await_resume(void *cap_, JsVals *values, bool *threw, Str *err);
#endif

static JsCompletion eval_await(JsInterp *interp, const JsAst *n, JsEnv *env) {
    JsCompletion awaited = js_eval_expr(interp, n->a, env);
    if (js_c_abrupt(awaited)) return awaited;
#if defined(MEP_JS_COROUTINES)
    JsCoroutine *co = g_js_current_coroutine;
    if (co && js_coroutine_is_async(co)) {
        // Always a real suspension (even for a settled promise or a
        // plain value), which is what orders `await` after the
        // synchronous code and earlier microtasks.
        JsObject *promise;
        if (awaited.value.type == JS_OBJECT && awaited.value.obj && awaited.value.obj->is_promise) promise = awaited.value.obj;
        else {
            JsCompletion thenable = awaited.value.type == JS_OBJECT && awaited.value.obj ? js_member_get(interp, awaited.value, SV_LIT("then")) : js_c_norm0();
            promise = js_obj_new();
            promise->is_promise = true;
            if (!js_c_abrupt(thenable) && is_fn(thenable.value)) {
                JsVals then_args = {NULL, 0, 0};
                for (int mode = 1; mode <= 2; mode++) {
                    AwaitCap *cap = JS_CAP(AwaitCap);
                    cap->interp = interp;
                    cap->adopted = promise;
                    cap->mode = mode;
                    js_vals_push(&then_args, js_make_native(await_settle, cap));
                }
                JsCompletion subscribed = js_call_function(interp, thenable.value.obj, &then_args, &awaited.value);
                if (js_c_abrupt(subscribed)) return subscribed;
            } else
                js_settle_promise(interp, promise, 1, awaited.value);
        }
        JsCompletion then = js_member_get(interp, js_obj_val(promise), SV_LIT("then"));
        if (js_c_abrupt(then)) return then;
        JsVals reactions = {NULL, 0, 0};
        for (int mode = 0; mode < 2; mode++) {
            AwaitCap *cap = JS_CAP(AwaitCap);
            cap->interp = interp;
            cap->co = co;
            cap->mode = mode;
            js_vals_push(&reactions, js_make_native(await_resume, cap));
        }
        JsCompletion subscribed = js_call_function(interp, then.value.obj, &reactions, NULL);
        if (js_c_abrupt(subscribed)) return subscribed;
        js_suspend_coroutine(co);
        int sent_mode = 0;
        JsValue sent = js_coroutine_sent(co, &sent_mode);
        return sent_mode == 1 ? js_c_thr_val(sent) : js_c_norm(sent);
    }
#endif
    if (awaited.value.type != JS_OBJECT || !awaited.value.obj || !awaited.value.obj->is_promise) return awaited;
    if (awaited.value.obj->promise_state == 0) {
        JsCompletion checkpoint = js_drain_microtasks(interp);
        if (checkpoint.type == JS_C_THROW) return checkpoint;
    }
    if (awaited.value.obj->promise_state == 1) return js_c_norm(awaited.value.obj->promise_value);
    if (awaited.value.obj->promise_state == 2) return js_c_thr_val(awaited.value.obj->promise_value);
    return js_c_thr("await on a pending promise requires the persistent event loop");
}

#if defined(MEP_JS_COROUTINES)
static JsValue await_resume(void *cap_, JsVals *values, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    AwaitCap *cap = (AwaitCap *)cap_;
    js_coroutine_send(cap->co, values->len == 0 ? js_undef() : values->items[0], cap->mode);
    js_resume_coroutine(cap->interp, cap->co);
    js_coroutine_run_on_finish(cap->co);
    return js_undef();
}

static JsCompletion hand_out(JsCoroutine *co, JsValue item) {
    js_coroutine_yield_value(co, item);
    js_suspend_coroutine(co);
    int sent_mode = 0;
    JsValue sent = js_coroutine_sent(co, &sent_mode);
    if (sent_mode == 1) return js_c_thr_val(sent);
    if (sent_mode == 2) return js_c_ret(sent);  // runs enclosing finally blocks on the way out
    return js_c_norm(sent);
}
#endif

static JsCompletion eval_yield(JsInterp *interp, const JsAst *n, JsEnv *env) {
    JsValue value = js_undef();
    if (n->a) {
        JsCompletion yielded = js_eval_expr(interp, n->a, env);
        if (js_c_abrupt(yielded)) return yielded;
        value = yielded.value;
    }
#if defined(MEP_JS_COROUTINES)
    JsCoroutine *co = g_js_current_coroutine;
    if (!co || js_coroutine_is_async(co)) return js_c_thr("yield outside a generator");
    if (n->boolean) {  // yield* iterable
        JsVals delegated = {NULL, 0, 0};
        Str iterate_error = STR_INIT;
        if (!js_iterate_values(interp, value, &delegated, &iterate_error)) return js_c_thr_take(&iterate_error);
        str_free(&iterate_error);
        for (size_t i = 0; i < delegated.len; i++) {
            JsCompletion resumed = hand_out(co, delegated.items[i]);
            if (js_c_abrupt(resumed)) return resumed;
        }
        return js_c_norm0();
    }
    return hand_out(co, value);
#else
    if (!interp->yield_values) return js_c_thr("yield outside generator");
    js_vals_push(interp->yield_values, value);
    return js_c_norm0();
#endif
}

static JsCompletion eval_new(JsInterp *interp, const JsAst *n, JsEnv *env) {
    JsCompletion class_value = js_eval_expr(interp, n->a, env);
    if (js_c_abrupt(class_value)) return class_value;
    if (class_value.value.type != JS_OBJECT || !class_value.value.obj) return js_c_thr("value is not a class constructor");
    JsVals args = {NULL, 0, 0};
    for (size_t i = 0; i < n->args.len; ++i) {
        JsCompletion argument = js_eval_expr(interp, n->args.items[i], env);
        if (js_c_abrupt(argument)) return argument;
        js_vals_push(&args, argument.value);
    }
    JsObject *klass = class_value.value.obj;
    if (!klass->is_class) {
        if (!klass->is_function) return js_c_thr("value is not a constructor");
        JsObject *ctor = klass;
        // Natives (Map, Date, Error, ...) build their own result.
        if (ctor->native || !ctor->fn_node || ctor->is_arrow_function) return js_call_function(interp, ctor, &args, NULL);
        JsObject *created = js_obj_new();
        JsValue proto = js_get(ctor, "prototype");
        if (proto.type == JS_OBJECT && proto.obj) created->prototype = proto.obj;
        JsValue receiver = js_obj_val(created);
        JsCompletion constructed = js_call_function(interp, ctor, &args, &receiver);
        if (js_c_abrupt(constructed)) return constructed;
        // An object returned from the constructor replaces the new instance.
        if (constructed.value.type == JS_OBJECT && constructed.value.obj) return constructed;
        return js_c_norm(receiver);
    }
    JsObject *instance = js_obj_new();
    instance->prototype = klass->prototype;
    JsEnv *field_scope = js_env_new(env);
    js_env_define(field_scope, SV_LIT("this"), js_obj_val(instance));
    for (size_t i = 0; i < klass->private_field_names.len; ++i) {
        JsValue initial = js_undef();
        if (klass->class_node && i < klass->class_node->class_private_initializers.len && klass->class_node->class_private_initializers.items[i]) {
            JsCompletion initialized = js_eval_expr(interp, klass->class_node->class_private_initializers.items[i], field_scope);
            if (js_c_abrupt(initialized)) return initialized;
            initial = initialized.value;
        }
        js_set_prop(instance, js_sv((JsStr *)klass->private_field_names.items[i]), initial);
    }
    // Public instance fields, base class first.
    {
        JsPtrs chain = {NULL, 0, 0};
        for (JsObject *k = klass; k && k->class_node; k = k->super_class) js_ptrs_push(&chain, (void *)k->class_node);
        for (size_t c = chain.len; c-- > 0;) {
            const JsAst *node = (const JsAst *)chain.items[c];
            for (size_t f = 0; f < node->class_instance_fields.len; f++) {
                const JsAstNamed *field = &node->class_instance_fields.items[f];
                JsValue initial = js_undef();
                if (field->node) {
                    JsCompletion initialized = js_eval_expr(interp, field->node, field_scope);
                    if (js_c_abrupt(initialized)) return initialized;
                    initial = initialized.value;
                }
                js_props_set(&instance->props, str_view(&field->name), initial);
            }
        }
    }
    JsValue instance_value = js_obj_val(instance);
    JsValue constructor = js_get(klass, "constructor");
    if (is_fn(constructor)) {
        JsCompletion constructed = js_call_function(interp, constructor.obj, &args, &instance_value);
        if (js_c_abrupt(constructed)) return constructed;
        // An inherited native constructor (class X extends Error {}) returns its own object.
        if (constructor.obj->native && constructed.value.type == JS_OBJECT && constructed.value.obj) {
            JsObject *from = constructed.value.obj;
            for (size_t i = 0; i < from->props.len; i++) {
                if (!from->props.entries[i].alive) continue;
                JsStr *k = from->props.entries[i].key;
                JsValue v = from->props.entries[i].value;
                *js_props_slot_str(&instance->props, k) = v;
            }
        }
    }
    return js_c_norm(instance_value);
}

// ---- assignment targets ---------------------------------------------------------

/**
 * @brief Assigns a value to an assignment target: a bare identifier (updating an existing binding or creating a
 * global) or a member expression (a.b / a[expr], via js_set_prop). Returns false (with *out set to the abrupt
 * completion) when that fails or the target isn't assignable.
 */
static bool assign_to(JsInterp *interp, const JsAst *target, JsValue val, JsEnv *env, JsCompletion *out) {
    if (target->kind == AST_IDENT) {
        JsValue *slot = js_env_find(env, str_view(&target->name));
        if (slot) {
            *slot = val;
        } else {
            js_env_define(interp->global, str_view(&target->name), val);  // undeclared assignment creates a global, matching non-strict-mode JS
        }
        return true;
    }
    if (target->kind == AST_MEMBER) {
        JsCompletion objc = js_eval_expr(interp, target->a, env);
        if (js_c_abrupt(objc)) {
            *out = objc;
            return false;
        }
        if (objc.value.type != JS_OBJECT || !objc.value.obj) {
            Str msg = STR_INIT;
            str_append_cstr(&msg, "cannot set property '");
            if (target->computed) str_append_cstr(&msg, "[...]");
            else str_append(&msg, str_view(&target->prop_name));
            str_append_cstr(&msg, "' of ");
            js_display_append(&msg, objc.value);
            str_append_cstr(&msg, " (");
            js_describe_expr(target->a, &msg);
            str_push(&msg, ')');
            *out = js_c_thr_take(&msg);
            return false;
        }
        JsStr *key;
        if (target->computed) {
            JsCompletion keyc = js_eval_expr(interp, target->b, env);
            if (js_c_abrupt(keyc)) {
                *out = keyc;
                return false;
            }
            key = js_property_key_str(keyc.value);
        } else {
            key = js_str_from_str(&target->prop_name);
        }
        if (objc.value.obj->proxy_target) {
            JsValue trap = objc.value.obj->proxy_handler ? js_get(objc.value.obj->proxy_handler, "set") : js_undef();
            if (is_fn(trap)) {
                JsVals trap_args = {NULL, 0, 0};
                js_vals_push(&trap_args, js_obj_val(objc.value.obj->proxy_target));
                js_vals_push(&trap_args, js_str_val(key));
                js_vals_push(&trap_args, val);
                js_vals_push(&trap_args, objc.value);
                JsCompletion called = js_call_function(interp, trap.obj, &trap_args, NULL);
                if (js_c_abrupt(called)) {
                    *out = called;
                    return false;
                }
                return true;
            }
            objc.value.obj = objc.value.obj->proxy_target;
        }
        JsObject *setter = js_find_accessor(objc.value.obj, js_sv(key), true);
        if (setter) {
            JsVals args = {NULL, 0, 0};
            js_vals_push(&args, val);
            JsCompletion called = js_call_function(interp, setter, &args, &objc.value);
            if (js_c_abrupt(called)) {
                *out = called;
                return false;
            }
            return true;
        }
        if (objc.value.obj == interp->window_object && !sv_eq_cstr(js_sv(key), "location")) {  // `window.location = url` navigates (js_set_prop)
            JsValue *global_slot = js_env_vars_get(interp->global, js_sv(key));
            if (global_slot) *global_slot = val;
        }
        js_set_prop(objc.value.obj, js_sv(key), val);
        return true;
    }
    *out = js_c_thr("invalid assignment target");
    return false;
}

// The parser represents a destructuring assignment's left side with its
// ordinary array/object literal nodes.  Interpret those nodes as assignment
// patterns here, preserving member targets and defaults without introducing a
// second expression grammar just for the assignment form.
static JsCompletion assign_pattern(JsInterp *interp, const JsAst *target, JsValue value, JsEnv *env) {
    const JsAst *destination = target;
    if (target->kind == AST_ASSIGN && js_ast_op_is(target, "=")) {
        if (value.type == JS_UNDEFINED) {
            JsCompletion fallback = js_eval_expr(interp, target->b, env);
            if (js_c_abrupt(fallback)) return fallback;
            value = fallback.value;
        }
        destination = target->a;
    }
    if (destination->kind == AST_ARRAY_LIT) {
        if (value.type != JS_OBJECT || !value.obj || !value.obj->is_array) return js_c_thr("array destructuring requires an array");
        for (size_t i = 0; i < destination->elements.len; ++i) {
            if (!destination->elements.items[i]) continue;
            char buf[24];
            JsCompletion assigned = assign_pattern(interp, destination->elements.items[i], js_get_prop(value.obj, js_index_key((long)i, buf)), env);
            if (js_c_abrupt(assigned)) return assigned;
        }
        return js_c_norm0();
    }
    if (destination->kind == AST_OBJECT_LIT) {
        if (value.type != JS_OBJECT || !value.obj) return js_c_thr("object destructuring requires an object");
        for (size_t i = 0; i < destination->obj_props.len; i++) {
            const JsAstNamed *property = &destination->obj_props.items[i];
            JsCompletion assigned = assign_pattern(interp, property->node, js_get_prop(value.obj, str_view(&property->name)), env);
            if (js_c_abrupt(assigned)) return assigned;
        }
        return js_c_norm0();
    }
    JsCompletion out = js_c_norm0();
    if (!assign_to(interp, destination, value, env, &out)) return out;
    return js_c_norm0();
}

// Bind a declaration pattern recursively.  Defaults are evaluated lazily in
// the surrounding declaration scope, after earlier names in the same pattern
// have been established, which covers the useful JavaScript idiom
// `var [a, b = a] = values`.
JsCompletion js_bind_pattern(JsInterp *interp, const JsPattern *pattern, JsValue value, JsEnv *env) {
    if (value.type == JS_UNDEFINED && pattern->default_value) {
        JsCompletion fallback = js_eval_expr(interp, pattern->default_value, env);
        if (js_c_abrupt(fallback)) return fallback;
        value = fallback.value;
    }
    char buf[24];
    switch (pattern->kind) {
        case PAT_IDENT:
            js_env_define(env, str_view(&pattern->name), value);
            return js_c_norm0();
        case PAT_ARRAY: {
            if (value.type != JS_OBJECT || !value.obj || !value.obj->is_array) {
                JsVals drained = {NULL, 0, 0};
                Str iterate_error = STR_INIT;
                if (!js_iterate_values(interp, value, &drained, &iterate_error)) return js_c_thr_take(&iterate_error);
                str_free(&iterate_error);
                value = js_make_array(drained.items, drained.len);
            }
            for (size_t i = 0; i < pattern->elements.len; ++i) {
                if (!pattern->elements.items[i]) continue;
                JsCompletion bound = js_bind_pattern(interp, pattern->elements.items[i], js_get_prop(value.obj, js_index_key((long)i, buf)), env);
                if (js_c_abrupt(bound)) return bound;
            }
            if (pattern->rest) {
                JsObject *rest = js_obj_new();
                rest->is_array = true;
                long out_index = 0;
                for (long i = (long)pattern->elements.len; i < js_array_length(value.obj); ++i) {
                    JsValue v = js_get_prop(value.obj, js_index_key(i, buf));
                    js_props_set(&rest->props, js_index_key(out_index++, buf), v);
                }
                js_put(rest, "length", js_num((double)out_index));
                return js_bind_pattern(interp, pattern->rest, js_obj_val(rest), env);
            }
            return js_c_norm0();
        }
        case PAT_OBJECT:
            if (value.type != JS_OBJECT || !value.obj) return js_c_thr("object destructuring requires an object");
            for (size_t i = 0; i < pattern->properties.len; i++) {
                const JsPatternNamed *property = &pattern->properties.items[i];
                JsCompletion bound = js_bind_pattern(interp, property->pattern, js_get_prop(value.obj, str_view(&property->name)), env);
                if (js_c_abrupt(bound)) return bound;
            }
            if (pattern->rest) {
                JsObject *rest = js_obj_new();
                JsObject *from = value.obj;
                for (size_t e = 0; e < from->props.len; e++) {
                    if (!from->props.entries[e].alive) continue;
                    JsStr *k = from->props.entries[e].key;
                    bool taken = false;
                    for (size_t i = 0; i < pattern->properties.len; i++) taken = taken || sv_eq(str_view(&pattern->properties.items[i].name), js_sv(k));
                    if (!taken) {
                        JsValue v = from->props.entries[e].value;
                        *js_props_slot_str(&rest->props, k) = v;
                    }
                }
                return js_bind_pattern(interp, pattern->rest, js_obj_val(rest), env);
            }
            return js_c_norm0();
    }
    return js_c_thr("invalid binding pattern");
}

// ---- statements --------------------------------------------------------------------

static JsCompletion run_simple(JsInterp *interp, const JsAst *n, const JsAstNamed *d, JsEnv *env, JsEnv *target) {
    if (!d->node) {
        // `var x;` re-declares without resetting; `let x;` starts undefined.
        if (!n->boolean || !js_env_vars_get(target, str_view(&d->name))) js_env_define(target, str_view(&d->name), js_undef());
        return js_c_norm0();
    }
    JsCompletion c = js_eval_expr(interp, d->node, env);
    if (js_c_abrupt(c)) return c;
    js_env_define(target, str_view(&d->name), c.value);
    return js_c_norm0();
}

static JsCompletion run_pattern(JsInterp *interp, const JsPatternInit *d, JsEnv *env, JsEnv *target) {
    JsValue v = js_undef();
    if (d->init) {
        JsCompletion c = js_eval_expr(interp, d->init, env);
        if (js_c_abrupt(c)) return c;
        v = c.value;
    }
    return js_bind_pattern(interp, d->pattern, v, target);
}

// One pass of a for-of/for-in body for one value. `*stop` is set when the
// loop is over (break, or an abrupt completion to propagate).
static JsCompletion for_run_body(JsInterp *interp, const JsAst *n, JsEnv *loop_env, JsValue value, bool *stop) {
    JsCompletion guard;
    if (js_step_guard(interp, &guard)) {
        *stop = true;
        return guard;
    }
    JsEnv *iteration_env = js_env_new(loop_env);
    if (n->pattern_declarators.len) {
        JsCompletion bound = js_bind_pattern(interp, n->pattern_declarators.items[0].pattern, value, iteration_env);
        if (js_c_abrupt(bound)) {
            *stop = true;
            return bound;
        }
    } else if (n->boolean) {
        js_env_define(iteration_env, str_view(&n->name), value);
    } else {
        JsValue *slot = js_env_find(loop_env, str_view(&n->name));
        if (slot) *slot = value;
        else js_env_define(interp->global, str_view(&n->name), value);
    }
    JsCompletion body = js_exec_stmt(interp, n->then_branch, iteration_env);
    if (body.type == JS_C_BREAK) {
        *stop = true;
        return (label_empty(&body) || label_is(&body, &n->name)) ? js_c_norm0() : body;
    }
    if (body.type == JS_C_CONTINUE && !label_empty(&body) && !label_is(&body, &n->name)) {
        *stop = true;
        return body;
    }
    if (body.type == JS_C_RETURN || body.type == JS_C_THROW) {
        *stop = true;
        return body;
    }
    return js_c_norm0();
}

static JsCompletion exec_for_of_in(JsInterp *interp, const JsAst *n, JsEnv *loop_env) {
    JsCompletion source = js_eval_expr(interp, n->a, loop_env);
    if (js_c_abrupt(source)) return source;
    const bool builtin_iterable =
        source.value.type == JS_STRING || (source.value.type == JS_OBJECT && source.value.obj && (source.value.obj->is_array || source.value.obj->is_map || source.value.obj->is_set));
    const bool is_of = js_ast_op_is(n, "of");
    if (is_of && !builtin_iterable) {
        // The iterator protocol, one step per pass: a generator
        // may be infinite, and leaving early must call return().
        if (source.value.type != JS_OBJECT || !source.value.obj) {
            Str msg = STR_INIT;
            js_display_append(&msg, source.value);
            str_append_cstr(&msg, " is not iterable");
            return js_c_thr_take(&msg);
        }
        JsValue iterator = source.value;
        JsCompletion factory = js_member_get(interp, source.value, SV_LIT("@@iterator"));
        if (js_c_abrupt(factory)) return factory;
        if (is_fn(factory.value)) {
            JsVals no_args = {NULL, 0, 0};
            JsCompletion made = js_call_function(interp, factory.value.obj, &no_args, &source.value);
            if (js_c_abrupt(made)) return made;
            iterator = made.value;
        }
        if (iterator.type != JS_OBJECT || !iterator.obj) return js_c_thr("object is not iterable");
        JsValue next = js_get(iterator.obj, "next");
        if (!is_fn(next)) return js_c_thr("object is not iterable");
        for (;;) {
            JsVals no_args = {NULL, 0, 0};
            JsCompletion step = js_call_function(interp, next.obj, &no_args, &iterator);
            if (js_c_abrupt(step)) return step;
            if (step.value.type != JS_OBJECT || !step.value.obj) return js_c_thr("iterator result is not an object");
            if (js_truthy(js_get(step.value.obj, "done"))) return js_c_norm0();
            bool stop = false;
            JsCompletion pass = for_run_body(interp, n, loop_env, js_get(step.value.obj, "value"), &stop);
            if (stop) {
                JsValue closer = js_get(iterator.obj, "return");
                if (is_fn(closer)) {
                    JsVals close_args = {NULL, 0, 0};
                    (void)js_call_function(interp, closer.obj, &close_args, &iterator);
                }
                return pass;
            }
        }
    }
    JsVals values = {NULL, 0, 0};
    if (is_of) {
        Str iterate_error = STR_INIT;
        if (!js_iterate_values(interp, source.value, &values, &iterate_error)) return js_c_thr_take(&iterate_error);
        str_free(&iterate_error);
    } else if (source.value.type == JS_OBJECT && source.value.obj) {
        // Own keys, then each prototype's, never the same name twice.
        JsStrSet seen;
        memset(&seen, 0, sizeof seen);
        for (JsObject *cur = source.value.obj; cur; cur = cur->prototype) {
            JsPtrs keys;
            js_enumerable_keys(cur, &keys);
            for (size_t k = 0; k < keys.len; k++) {
                JsStr *key = (JsStr *)keys.items[k];
                if (js_props_has(&seen, js_sv(key))) continue;
                (void)js_props_slot_str(&seen, key);
                js_vals_push(&values, js_str_val(key));
            }
        }
    }
    for (size_t i = 0; i < values.len; i++) {
        bool stop = false;
        JsCompletion pass = for_run_body(interp, n, loop_env, values.items[i], &stop);
        if (stop) return pass;
    }
    return js_c_norm0();
}

static JsCompletion exec_class(JsInterp *interp, const JsAst *n, JsEnv *env) {
    JsObject *base_class = NULL;
    if (n->a) {
        JsCompletion base = js_eval_expr(interp, n->a, env);
        if (js_c_abrupt(base)) return base;
        if (base.value.type != JS_OBJECT || !base.value.obj || !(base.value.obj->is_class || base.value.obj->is_function))
            return js_c_thr("class extends requires a constructor");
        base_class = base.value.obj;
    }
    JsObject *klass = js_obj_new();
    klass->is_class = true;
    klass->class_node = n;
    klass->super_class = base_class;
    for (size_t i = 0; i < n->class_private_fields.len; i++) js_ptrs_push(&klass->private_field_names, js_str_from_str(&n->class_private_fields.items[i]));
    klass->prototype = js_obj_new();
    if (base_class) {
        if (base_class->is_class) klass->prototype->prototype = base_class->prototype;
        else {
            JsValue base_proto = js_get(base_class, "prototype");
            if (base_proto.type == JS_OBJECT) klass->prototype->prototype = base_proto.obj;
        }
    }
    for (size_t f = 0; f < n->class_static_fields.len; f++) {
        const JsAstNamed *field = &n->class_static_fields.items[f];
        JsValue initial = js_undef();
        if (field->node) {
            JsCompletion initialized = js_eval_expr(interp, field->node, env);
            if (js_c_abrupt(initialized)) return initialized;
            initial = initialized.value;
        }
        js_set_prop(klass, str_view(&field->name), initial);
    }
    for (size_t i = 0; i < n->body.len; ++i) {
        JsObject *method = js_obj_new();
        method->is_function = true;
        method->is_generator_function = n->body.items[i]->is_generator;
        method->fn_node = n->body.items[i];
        method->closure = env;
        method->super_class = base_class;
        const bool is_static = i < n->class_method_static.len && n->class_method_static.items[i];
        JsObject *holder = is_static ? klass : klass->prototype;
        const int accessor = i < n->class_method_accessor.len ? n->class_method_accessor.items[i] : 0;
        StrView name = str_view(&n->class_method_names.items[i]);
        if (accessor == 1) js_accessor_set(&holder->getters, name, method);
        else if (accessor == 2) js_accessor_set(&holder->setters, name, method);
        else js_set_prop(holder, name, js_obj_val(method));
    }
    js_env_define(env, str_view(&n->name), js_obj_val(klass));
    return js_c_norm0();
}

/**
 * @brief Executes a statement AST node, dispatching on the node's kind, falling back to expression evaluation for
 * any other node kind.
 * @return Normal after a non-control-flow statement, or the abrupt completion produced by (or propagated through)
 * it: Return, Break, Continue, or Throw.
 */
JsCompletion js_exec_stmt(JsInterp *interp, const JsAst *n, JsEnv *env) {
    switch (n->kind) {
        case AST_BLOCK: {
            JsEnv *inner = js_env_new(env);
            return js_exec_block_body(interp, &n->body, inner);
        }
        case AST_EXPR_STMT:
            return js_eval_expr(interp, n->a, env);
        case AST_VAR_DECL: {
            // `var` binds in the enclosing function (or program) scope no
            // matter how deep the block; let/const bind right here.
            JsEnv *target = n->boolean ? js_env_function_scope(env) : env;
            // Declarators run in source order: `let [a] = f(), b = a + 1`.
            size_t simple_index = 0, pattern_index = 0;
            for (size_t k = 0; k < n->declarator_order.len; ++k) {
                JsCompletion done = n->declarator_order.items[k] ? run_pattern(interp, &n->pattern_declarators.items[pattern_index++], env, target)
                                                                 : run_simple(interp, n, &n->declarators.items[simple_index++], env, target);
                if (js_c_abrupt(done)) return done;
            }
            // Declarations built elsewhere (for-loop heads) carry no order list.
            for (; simple_index < n->declarators.len; ++simple_index) {
                JsCompletion done = run_simple(interp, n, &n->declarators.items[simple_index], env, target);
                if (js_c_abrupt(done)) return done;
            }
            for (; pattern_index < n->pattern_declarators.len; ++pattern_index) {
                JsCompletion done = run_pattern(interp, &n->pattern_declarators.items[pattern_index], env, target);
                if (js_c_abrupt(done)) return done;
            }
            return js_c_norm0();
        }
        case AST_FUNCTION_DECL:
            return js_c_norm0();  // already bound by js_exec_block_body's hoisting pass
        case AST_CLASS:
            return exec_class(interp, n, env);
        case AST_IF: {
            JsCompletion c = js_eval_expr(interp, n->cond, env);
            if (js_c_abrupt(c)) return c;
            if (js_truthy(c.value)) return js_exec_stmt(interp, n->then_branch, env);
            if (n->else_branch) return js_exec_stmt(interp, n->else_branch, env);
            return js_c_norm0();
        }
        case AST_WHILE: {
            for (;;) {
                JsCompletion guard;
                if (js_step_guard(interp, &guard)) return guard;
                JsCompletion c = js_eval_expr(interp, n->cond, env);
                if (js_c_abrupt(c)) return c;
                if (!js_truthy(c.value)) break;
                JsCompletion body = js_exec_stmt(interp, n->then_branch, env);
                if (body.type == JS_C_BREAK) {
                    if (label_empty(&body) || label_is(&body, &n->name)) break;
                    return body;
                }
                if (body.type == JS_C_CONTINUE && !label_empty(&body) && !label_is(&body, &n->name)) return body;
                if (body.type == JS_C_RETURN || body.type == JS_C_THROW) return body;
            }
            return js_c_norm0();
        }
        case AST_DO_WHILE: {
            for (;;) {
                JsCompletion guard;
                if (js_step_guard(interp, &guard)) return guard;
                JsCompletion body = js_exec_stmt(interp, n->then_branch, env);
                if (body.type == JS_C_BREAK) {
                    if (label_empty(&body) || label_is(&body, &n->name)) break;
                    return body;
                }
                if (body.type == JS_C_CONTINUE && !label_empty(&body) && !label_is(&body, &n->name)) return body;
                if (body.type == JS_C_RETURN || body.type == JS_C_THROW) return body;
                JsCompletion c = js_eval_expr(interp, n->cond, env);
                if (js_c_abrupt(c)) return c;
                if (!js_truthy(c.value)) break;
            }
            return js_c_norm0();
        }
        case AST_FOR: {
            JsEnv *loop_env = js_env_new(env);
            if (js_ast_op_is(n, "of") || js_ast_op_is(n, "in")) return exec_for_of_in(interp, n, loop_env);
            if (n->init) {
                JsCompletion c = js_exec_stmt(interp, n->init, loop_env);
                if (js_c_abrupt(c)) return c;
            }
            for (;;) {
                JsCompletion guard;
                if (js_step_guard(interp, &guard)) return guard;
                if (n->cond) {
                    JsCompletion c = js_eval_expr(interp, n->cond, loop_env);
                    if (js_c_abrupt(c)) return c;
                    if (!js_truthy(c.value)) break;
                }
                JsCompletion body = js_exec_stmt(interp, n->then_branch, loop_env);
                if (body.type == JS_C_BREAK) {
                    if (label_empty(&body) || label_is(&body, &n->name)) break;
                    return body;
                }
                if (body.type == JS_C_CONTINUE && !label_empty(&body) && !label_is(&body, &n->name)) return body;
                if (body.type == JS_C_RETURN || body.type == JS_C_THROW) return body;
                if (loop_env->count) {
                    JsEnv *next_env = js_env_new(env);
                    js_env_copy_vars(next_env, loop_env);
                    loop_env = next_env;
                }
                if (n->update) {
                    JsCompletion c = js_eval_expr(interp, n->update, loop_env);
                    if (js_c_abrupt(c)) return c;
                }
            }
            return js_c_norm0();
        }
        case AST_SWITCH: {
            JsCompletion discriminant = js_eval_expr(interp, n->cond, env);
            if (js_c_abrupt(discriminant)) return discriminant;
            size_t default_index = n->switch_cases.len;
            size_t start = n->switch_cases.len;
            for (size_t i = 0; i < n->switch_cases.len; ++i) {
                const JsSwitchCase *entry = &n->switch_cases.items[i];
                if (!entry->test) {
                    default_index = i;
                    continue;
                }
                JsCompletion test = js_eval_expr(interp, entry->test, env);
                if (js_c_abrupt(test)) return test;
                if (js_strict_equals(discriminant.value, test.value)) {
                    start = i;
                    break;
                }
            }
            if (start == n->switch_cases.len) start = default_index;
            if (start == n->switch_cases.len) return js_c_norm0();
            for (size_t i = start; i < n->switch_cases.len; ++i) {
                const JsAstList *body = &n->switch_cases.items[i].body;
                for (size_t k = 0; k < body->len; k++) {
                    JsCompletion result = js_exec_stmt(interp, body->items[k], env);
                    if (result.type == JS_C_BREAK) {
                        if (label_empty(&result)) return js_c_norm0();
                        return result;
                    }
                    if (result.type != JS_C_NORMAL) return result;
                }
            }
            return js_c_norm0();
        }
        case AST_LABEL: {
            JsCompletion result = js_exec_stmt(interp, n->then_branch, env);
            if (result.type == JS_C_BREAK && label_is(&result, &n->name)) return js_c_norm0();
            if (result.type == JS_C_CONTINUE && label_is(&result, &n->name)) return js_c_thr("continue label does not name a loop");
            return result;
        }
        case AST_THROW: {
            JsCompletion value = js_eval_expr(interp, n->a, env);
            if (js_c_abrupt(value)) return value;
            return js_c_thr_val(value.value);
        }
        case AST_TRY: {
            JsCompletion result = js_exec_stmt(interp, n->then_branch, env);
            if (result.type == JS_C_THROW && n->else_branch) {
                JsEnv *catch_scope = js_env_new(env);
                if (n->name.len) js_env_define(catch_scope, str_view(&n->name), js_wrap_thrown(interp, result.value));
                result = js_exec_stmt(interp, n->else_branch, catch_scope);
            }
            if (n->c) {
                JsCompletion finalizer = js_exec_stmt(interp, n->c, env);
                if (js_c_abrupt(finalizer)) return finalizer;
            }
            return result;
        }
        case AST_RETURN: {
            if (!n->a) return js_c_ret(js_undef());
            JsCompletion c = js_eval_expr(interp, n->a, env);
            if (js_c_abrupt(c)) return c;
            return js_c_ret(c.value);
        }
        case AST_BREAK:
            return c_label(JS_C_BREAK, &n->name);
        case AST_CONTINUE:
            return c_label(JS_C_CONTINUE, &n->name);
        default:
            return js_eval_expr(interp, n, env);
    }
}
