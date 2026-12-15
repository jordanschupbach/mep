#include "lisp_lsp_local.h"

#include "lisp_lsp_call.h"
#include "lisp_lsp_features.h"
#include "lisp_lsp_vocab.h"

static const LispReaderNode *at(const LispReaderTree *tree, int id) {
    static const LispReaderNode empty;
    return id >= 0 && (size_t)id < tree->nodes.len ? &tree->nodes.items[id] : &empty;
}

static int kid(const LispReaderNode *node, size_t i) {
    return i < node->kids.len ? node->kids.items[i] : -1;
}

static bool symbol(const LispLocalWalk *walker, int id) { return at(walker->tree, id)->kind == LISP_READER_SYMBOL; }

static StrView cl_name(const LispReaderNode *node) {
    if (node->kind != LISP_READER_SYMBOL || node->uninterned) return SV_LIT("");
    StrView package = str_view(&node->package);
    if (package.len && !sv_eq_cstr(package, "COMMON-LISP") && !sv_eq_cstr(package, "CL")) return SV_LIT("");
    return str_view(&node->name);
}

static LispAnalysisNode feature_node(const void *tree, int id) {
    const LispReaderNode *node = at(tree, id);
    return (LispAnalysisNode){node->kind, str_view(&node->name), node->kids.items, node->kids.len, node->dotted};
}

static void walk_children(const LispLocalWalk *w, const LispReaderNode *node, size_t from, int scope, bool suppress) {
    for (size_t i = from; i < node->kids.len; ++i) w->walk(w->context, kid(node, i), scope, suppress);
}

static void binding_error(const LispLocalWalk *w, const LispReaderNode *node, StrView message) {
    w->diagnose(w->context, node->range, false, "malformed-binding", message);
}

typedef struct Variable { int name, initial; } Variable;
typedef ARRAY(Variable) Variables;

static void add_variable(const LispLocalWalk *w, Variables *vars, Variable var, int scope,
                         const char *origin, bool sequential) {
    if (sequential) {
        w->walk(w->context, var.initial, scope, false);
        w->bind_lexical(w->context, var.name, scope, origin);
    } else {
        array_push(vars, var);
    }
}

static void bind_parallel(const LispLocalWalk *w, const Variables *vars, int outer, int scope, const char *origin) {
    for (size_t i = 0; i < vars->len; ++i) w->walk(w->context, vars->items[i].initial, outer, false);
    for (size_t i = 0; i < vars->len; ++i) w->bind_lexical(w->context, vars->items[i].name, scope, origin);
}

static void check_duplicates(const LispLocalWalk *w, const Variables *vars) {
    StrMap seen;
    strmap_init(&seen, 1);
    for (size_t i = 0; i < vars->len; ++i) {
        const LispReaderNode *node = at(w->tree, vars->items[i].name);
        bool added;
        strmap_put(&seen, str_view(&node->name), &added);
        if (added) continue;
        Str text = str_from_cstr("`");
        str_append(&text, str_view(&node->text));
        str_append_cstr(&text, "` is bound more than once in the same binding form.");
        w->diagnose(w->context, node->range, false, "duplicate-binding", str_view(&text));
        str_free(&text);
    }
    strmap_free(&seen);
}

void lisp_lsp_walk_let(const LispLocalWalk *w, int form, int outer, bool sequential, bool prog) {
    const LispReaderNode *node = at(w->tree, form);
    int bindings = kid(node, 1);
    const LispReaderNode *specs = at(w->tree, bindings);
    int scope = lisp_scope_add(w->index, outer, node->range);
    const char *origin = prog ? (sequential ? "prog*" : "prog") : (sequential ? "let*" : "let");
    Variables vars = {0};
    if (specs->kind == LISP_READER_LIST) {
        for (size_t i = 0; i < specs->kids.len; ++i) {
            int id = kid(specs, i);
            const LispReaderNode *spec = at(w->tree, id);
            Variable var = {id, -1};
            if (spec->kind == LISP_READER_LIST && symbol(w, kid(spec, 0)) &&
                lisp_lsp_uncertain_arguments(w->tree, id)) {
                // Platform-dependent initializers may provide more than one syntactic form.
                var.name = kid(spec, 0);
                walk_children(w, spec, 1, sequential ? scope : outer, true);
            } else if (spec->kind == LISP_READER_LIST && symbol(w, kid(spec, 0)) &&
                       spec->kids.len <= 2 && !spec->dotted) {
                var = (Variable){kid(spec, 0), kid(spec, 1)};
            } else if (spec->kind == LISP_READER_FEATURE) {
                w->walk(w->context, id, outer, true);
                continue;
            } else if (spec->kind != LISP_READER_SYMBOL) {
                binding_error(w, spec, SV_LIT("A binding must be a symbol, `(symbol)` or `(symbol init-form)`."));
                w->walk(w->context, id, outer, false);
                continue;
            }
            add_variable(w, &vars, var, scope, origin, sequential);
        }
    } else if (bindings >= 0 && specs->kind == LISP_READER_FEATURE) {
        w->walk(w->context, bindings, outer, true);
    } else if (bindings >= 0 && !sv_eq_cstr(cl_name(specs), "NIL")) {
        binding_error(w, specs, SV_LIT("The bindings of a `let` must be a list."));
    }
    if (!sequential) {
        check_duplicates(w, &vars);
        bind_parallel(w, &vars, outer, scope, origin);
    }
    array_free(&vars);
    lisp_lsp_walk_body(w, form, 2, scope, false, prog, true);
}

typedef struct LocalFunction { int form, name; } LocalFunction;
typedef ARRAY(LocalFunction) LocalFunctions;

static void bind_functions(const LispLocalWalk *w, const LocalFunctions *functions, int scope, LispLocalFunctionKind kind) {
    for (size_t i = 0; i < functions->len; ++i) {
        LocalFunction function = functions->items[i];
        if (function.name >= 0) w->bind_function(w->context, function.form, function.name, scope, kind);
    }
}

void lisp_lsp_walk_local_functions(const LispLocalWalk *w, int form, int outer, LispLocalFunctionKind kind) {
    const LispReaderNode *node = at(w->tree, form);
    const LispReaderNode *defs = at(w->tree, kid(node, 1));
    int scope = lisp_scope_add(w->index, outer, node->range);
    LocalFunctions functions = {0};
    if (defs->kind == LISP_READER_LIST) {
        for (size_t i = 0; i < defs->kids.len; ++i) {
            int id = kid(defs, i);
            const LispReaderNode *def = at(w->tree, id);
            if (def->kind != LISP_READER_LIST || !def->kids.len) continue;
            int name = kid(def, 0);
            const LispReaderNode *designator = at(w->tree, name);
            if (designator->kind == LISP_READER_LIST && designator->kids.len == 2) name = kid(designator, 1);
            LocalFunction entry = {id, symbol(w, name) ? name : -1};
            array_push(&functions, entry);
        }
    }
    if (kind == LISP_LOCAL_LABELS) bind_functions(w, &functions, scope, kind);
    int function_scope = kind == LISP_LOCAL_LABELS ? scope : outer;
    for (size_t i = 0; i < functions.len; ++i) {
        LocalFunction function = functions.items[i];
        w->walk_function(w->context, function.form, function.name, function_scope, kind);
    }
    if (kind != LISP_LOCAL_LABELS) bind_functions(w, &functions, scope, kind);
    array_free(&functions);
    lisp_lsp_walk_body(w, form, 2, scope, false, false, true);
}

void lisp_lsp_walk_do(const LispLocalWalk *w, int form, int outer, bool sequential) {
    const LispReaderNode *node = at(w->tree, form);
    const LispReaderNode *specs = at(w->tree, kid(node, 1));
    int scope = lisp_scope_add(w->index, outer, node->range);
    const char *origin = sequential ? "do*" : "do";
    Variables vars = {0};
    LispReaderIndices steps = {0};
    if (specs->kind == LISP_READER_LIST) {
        for (size_t i = 0; i < specs->kids.len; ++i) {
            int id = kid(specs, i);
            const LispReaderNode *spec = at(w->tree, id);
            Variable var = {id, -1};
            if (spec->kind == LISP_READER_LIST && symbol(w, kid(spec, 0)) && spec->kids.len <= 3) {
                var = (Variable){kid(spec, 0), kid(spec, 1)};
                if (spec->kids.len == 3) array_push(&steps, kid(spec, 2));
            } else if (spec->kind != LISP_READER_SYMBOL) {
                binding_error(w, spec, SV_LIT("A `do` variable must be `var`, `(var init)` or `(var init step)`."));
                continue;
            }
            add_variable(w, &vars, var, scope, origin, sequential);
        }
    }
    if (!sequential) bind_parallel(w, &vars, outer, scope, origin);
    for (size_t i = 0; i < steps.len; ++i) w->walk(w->context, steps.items[i], scope, false);
    array_free(&steps);
    array_free(&vars);
    const LispReaderNode *test = at(w->tree, kid(node, 2));
    if (test->kind == LISP_READER_LIST) walk_children(w, test, 0, scope, false);
    lisp_lsp_walk_body(w, form, 3, scope, false, true, true);
}

static bool declare_form(const LispLocalWalk *w, int id) {
    const LispReaderNode *node = at(w->tree, id);
    return node->kind == LISP_READER_LIST && sv_eq_cstr(cl_name(at(w->tree, kid(node, 0))), "DECLARE");
}

static void process_declarations(const LispLocalWalk *w, int id, int scope) {
    const LispReaderNode *form = at(w->tree, id);
    for (size_t i = 1; i < form->kids.len; ++i) {
        const LispReaderNode *spec = at(w->tree, kid(form, i));
        if (spec->kind != LISP_READER_LIST || !spec->kids.len) continue;
        const LispReaderNode *head = at(w->tree, kid(spec, 0));
        StrView name = head->kind == LISP_READER_SYMBOL ? str_view(&head->name) : SV_LIT("");
        bool ignore = sv_eq_cstr(name, "IGNORE"), ignorable = sv_eq_cstr(name, "IGNORABLE");
        bool special = sv_eq_cstr(name, "SPECIAL");
        bool known = ignore || ignorable || special || sv_eq_cstr(name, "TYPE") || sv_eq_cstr(name, "DYNAMIC-EXTENT") ||
                     (head->kind == LISP_READER_SYMBOL && lisp_lsp_find_cl(str_cstr(&head->name)));
        if (!known) continue;
        for (size_t j = 1; j < spec->kids.len; ++j) {
            int target = kid(spec, j);
            const LispReaderNode *node = at(w->tree, target);
            LispScopeNamespace ns = LISP_SCOPE_VAR;
            if (node->kind == LISP_READER_LIST && sv_eq_cstr(cl_name(at(w->tree, kid(node, 0))), "FUNCTION")) {
                target = kid(node, 1);
                node = at(w->tree, target);
                ns = LISP_SCOPE_FUNC;
            }
            if (node->kind != LISP_READER_SYMBOL) continue;
            int binding = w->lookup_local(w->context, str_view(&node->name), ns, scope);
            LispOccurrence occurrence = {
                .node = target, .ns = ns, .range = node->range, .binding = binding, .scope = scope,
            };
            occurrence.range.col = node->name_col;
            lisp_scope_add_occurrence(w->index, occurrence);
            if (binding < 0) continue;
            if (ignore) w->declare(w->context, binding, LISP_LOCAL_IGNORE);
            else if (ignorable) w->declare(w->context, binding, LISP_LOCAL_IGNORABLE);
            else if (special) w->declare(w->context, binding, LISP_LOCAL_SPECIAL);
        }
    }
}

void lisp_lsp_walk_body(const LispLocalWalk *w, int form, size_t from, int scope, bool allow_doc,
                        bool tagbody, bool allow_declare) {
    const LispReaderNode *node = at(w->tree, form);
    size_t i = from;
    bool doc_seen = false;
    for (; i < node->kids.len; ++i) {
        int child = kid(node, i);
        const LispReaderNode *entry = at(w->tree, child);
        if (allow_doc && !doc_seen && entry->kind == LISP_READER_STRING && i + 1 < node->kids.len) {
            doc_seen = true;
        } else if (allow_declare && declare_form(w, child)) {
            process_declarations(w, child, scope);
        } else if (allow_declare && entry->kind == LISP_READER_READ_EVAL) {
            // A read-time computation can produce another declaration.
            w->walk(w->context, child, scope, false);
        } else if (allow_declare && entry->kind == LISP_READER_FEATURE && entry->kids.len >= 2 &&
                   declare_form(w, kid(entry, 1))) {
            bool negated = sv_eq_cstr(str_view(&entry->text), "#-");
            if (lisp_lsp_feature_state(w->tree, feature_node, kid(entry, 0), negated) == LISP_FEATURE_ACTIVE)
                process_declarations(w, kid(entry, 1), scope);
        } else {
            break;
        }
    }
    if (tagbody) lisp_lsp_walk_tagbody(w, form, i, scope);
    else walk_children(w, node, i, scope, false);
}

void lisp_lsp_walk_tagbody(const LispLocalWalk *w, int form, size_t from, int scope) {
    const LispReaderNode *node = at(w->tree, form);
    for (size_t i = from; i < node->kids.len; ++i) {
        int tag = kid(node, i);
        if (symbol(w, tag)) w->bind_tag(w->context, tag, scope);
    }
    for (size_t i = from; i < node->kids.len; ++i) {
        int child = kid(node, i);
        LispReaderNodeKind kind = at(w->tree, child)->kind;
        if (kind != LISP_READER_SYMBOL && kind != LISP_READER_NUMBER) w->walk(w->context, child, scope, false);
    }
}

typedef enum ParameterState {
    REQUIRED, OPTIONAL, REST, REST_DONE, KEYWORD, ALLOW_OTHER_KEYS, AUXILIARY,
} ParameterState;

typedef struct ParameterWalk {
    const LispLocalWalk *walker;
    StrMap names;
    StrView origin, parameter_origin;
    LispLambdaBindingKind kind;
    int scope;
    bool conditional;
} ParameterWalk;

static void parameter_diagnostic(const ParameterWalk *params, const LispReaderNode *node, bool suppress,
                                 bool informational, const char *code, StrView message) {
    if (!suppress) params->walker->diagnose(params->walker->context, node->range, informational, code, message);
}

static void malformed_parameter(const ParameterWalk *params, const LispReaderNode *node,
                                bool suppress, StrView message) {
    parameter_diagnostic(params, node, suppress, false, "malformed-lambda-list", message);
}

static void bind_parameter(ParameterWalk *params, int id, StrView origin, bool unused, bool auxiliary, bool suppress) {
    const LispLocalWalk *w = params->walker;
    const LispReaderNode *node = at(w->tree, id);
    if (node->kind != LISP_READER_SYMBOL) return;
    // Auxiliary variables may shadow earlier parameters and auxiliary variables.
    if (!auxiliary) {
        bool added;
        strmap_put(&params->names, str_view(&node->name), &added);
        if (!added && !suppress) {
            Str text = str_from_cstr("`");
            str_append(&text, str_view(&node->text));
            str_append_cstr(&text, "` is bound more than once in the same lambda list.");
            parameter_diagnostic(params, node, false, false, "duplicate-parameter", str_view(&text));
            str_free(&text);
        }
    }
    if (params->kind != LISP_LAMBDA_GENERIC)
        w->bind_parameter(w->context, id, params->scope, origin, unused && params->kind != LISP_LAMBDA_METHOD, suppress);
}

static bool has_reader_error(const LispReaderTree *tree, const LispReaderNode *list) {
    LispReaderIndices pending = {0};
    for (size_t i = 0; i < list->kids.len; ++i) array_push(&pending, kid(list, i));
    bool found = false;
    while (pending.len && !found) {
        const LispReaderNode *node = at(tree, array_pop(&pending));
        found = node->kind == LISP_READER_ERROR;
        for (size_t i = 0; i < node->kids.len; ++i) array_push(&pending, kid(node, i));
    }
    array_free(&pending);
    return found;
}

static void bind_parameters(ParameterWalk *params, int id, bool suppress);

static void bind_required(ParameterWalk *params, int id, bool suppress) {
    const LispLocalWalk *w = params->walker;
    const LispReaderNode *node = at(w->tree, id);
    if (node->kind == LISP_READER_SYMBOL) {
        bind_parameter(params, id, params->parameter_origin, true, false, suppress);
    } else if (node->kind == LISP_READER_LIST && params->kind == LISP_LAMBDA_METHOD) {
        bind_parameter(params, kid(node, 0), params->parameter_origin, false, false, suppress);
        int specializer = kid(node, 1);
        const LispReaderNode *spec = at(w->tree, specializer);
        if (spec->kind == LISP_READER_LIST && sv_eq_cstr(cl_name(at(w->tree, kid(spec, 0))), "EQL"))
            w->walk(w->context, kid(spec, 1), params->scope, suppress);
        else
            w->walk_data(w->context, specializer);
    } else if (node->kind == LISP_READER_LIST && params->kind == LISP_LAMBDA_MACRO) {
        bind_parameters(params, id, suppress);
    } else if (params->kind != LISP_LAMBDA_GENERIC) {
        malformed_parameter(params, node, suppress, SV_LIT("A required parameter must be a symbol."));
    }
}

static void bind_with_default(ParameterWalk *params, int id, ParameterState state, bool suppress) {
    const LispLocalWalk *w = params->walker;
    const LispReaderNode *node = at(w->tree, id);
    bool auxiliary = state == AUXILIARY;
    if (node->kind == LISP_READER_SYMBOL) {
        bind_parameter(params, id, params->parameter_origin, true, auxiliary, suppress);
        return;
    }
    if (node->kind != LISP_READER_LIST || !node->kids.len) return;
    int variable = kid(node, 0);
    const LispReaderNode *name = at(w->tree, variable);
    if (state == KEYWORD && name->kind == LISP_READER_LIST) {
        variable = kid(name, 1);
        name = at(w->tree, variable);
    }
    if (node->kids.len > 1 && params->kind != LISP_LAMBDA_GENERIC)
        w->walk(w->context, kid(node, 1), params->scope, suppress);
    if (name->kind == LISP_READER_SYMBOL)
        bind_parameter(params, variable, params->parameter_origin, true, auxiliary, suppress);
    else if (name->kind == LISP_READER_LIST && params->kind == LISP_LAMBDA_MACRO)
        bind_parameters(params, variable, suppress);
    if (!auxiliary && node->kids.len > 2)
        bind_parameter(params, kid(node, 2), params->parameter_origin, true, false, suppress);
}

static bool parameter_keyword(ParameterWalk *params, const LispReaderNode *node, ParameterState *state,
                              bool *skip_next, bool *optional_seen, bool suppress) {
    StrView keyword = str_view(&node->name);
    ParameterState next;
    if (sv_eq_cstr(keyword, "&OPTIONAL")) {
        next = OPTIONAL;
        *optional_seen = true;
    } else if (sv_eq_cstr(keyword, "&REST") || sv_eq_cstr(keyword, "&BODY")) {
        next = REST;
    } else if (sv_eq_cstr(keyword, "&KEY")) {
        next = KEYWORD;
        if (*optional_seen && params->kind != LISP_LAMBDA_GENERIC && !params->conditional)
            parameter_diagnostic(params, node, suppress, true, "optional-and-key",
                SV_LIT("`&optional` together with `&key`: a call that leaves an optional out passes its "
                       "first keyword as that optional instead."));
    } else if (sv_eq_cstr(keyword, "&ALLOW-OTHER-KEYS")) {
        if (*state != KEYWORD)
            malformed_parameter(params, node, suppress, SV_LIT("`&allow-other-keys` must follow `&key`."));
        next = ALLOW_OTHER_KEYS;
    } else if (sv_eq_cstr(keyword, "&AUX")) {
        next = AUXILIARY;
    } else if (sv_eq_cstr(keyword, "&WHOLE") || sv_eq_cstr(keyword, "&ENVIRONMENT")) {
        *skip_next = true;
        return true;
    } else {
        // The rest of the list is implementation-specific.
        return false;
    }
    if (next < *state || (next == *state && next != REQUIRED && next != ALLOW_OTHER_KEYS) ||
        (*state == REST && next != REST)) {
        if (*state == REST) {
            malformed_parameter(params, node, suppress, SV_LIT("`&rest`/`&body` must be followed by exactly one variable."));
        } else if (!suppress) {
            Str message = str_from(keyword);
            str_ascii_lower(&message);
            str_insert(&message, 0, SV_LIT("`"));
            str_append_cstr(&message, "` is out of order: lambda-list keywords go "
                                      "&optional, &rest, &key, &allow-other-keys, &aux.");
            malformed_parameter(params, node, false, str_view(&message));
            str_free(&message);
        }
    }
    *state = next;
    return true;
}

static void bind_parameters(ParameterWalk *params, int id, bool suppress) {
    const LispLocalWalk *w = params->walker;
    const LispReaderNode *list = at(w->tree, id);
    if (sv_eq_cstr(cl_name(list), "NIL")) return;
    if (list->kind == LISP_READER_SYMBOL && params->kind == LISP_LAMBDA_MACRO) {
        bind_parameter(params, id, params->origin, true, false, suppress);
        return;
    }
    if (list->kind == LISP_READER_FEATURE) {
        if (list->kids.len >= 2) bind_parameters(params, kid(list, 1), true);
        return;
    }
    if (list->kind != LISP_READER_LIST) {
        malformed_parameter(params, list, suppress, SV_LIT("A lambda list must be a list."));
        return;
    }
    // An unknown reader macro can change the shape of this list.
    suppress = suppress || has_reader_error(w->tree, list);
    ParameterState state = REQUIRED;
    bool skip_next = false, optional_seen = false;
    for (size_t i = 0; i < list->kids.len; ++i) {
        int entry = kid(list, i);
        const LispReaderNode *node = at(w->tree, entry);
        if (list->dotted && i + 1 == list->kids.len) {
            bind_parameter(params, entry, params->parameter_origin, true, false, suppress);
            break;
        }
        if (node->kind == LISP_READER_FEATURE) {
            w->walk(w->context, entry, params->scope, true);
            continue;
        }
        if (skip_next) {
            skip_next = false;
            if (node->kind == LISP_READER_SYMBOL)
                bind_parameter(params, entry, params->parameter_origin, false, false, suppress);
            else if (node->kind == LISP_READER_LIST && params->kind == LISP_LAMBDA_MACRO)
                bind_parameters(params, entry, suppress);
            continue;
        }
        StrView name = str_view(&node->name);
        if (node->kind == LISP_READER_SYMBOL && name.len && name.ptr[0] == '&') {
            if (!parameter_keyword(params, node, &state, &skip_next, &optional_seen, suppress)) return;
            continue;
        }
        switch (state) {
            case REQUIRED:
                bind_required(params, entry, suppress);
                break;
            case OPTIONAL:
            case KEYWORD:
            case AUXILIARY:
                bind_with_default(params, entry, state, suppress);
                break;
            case REST:
                if (node->kind == LISP_READER_SYMBOL)
                    bind_parameter(params, entry, params->parameter_origin, true, false, suppress);
                else if (node->kind == LISP_READER_LIST && params->kind == LISP_LAMBDA_MACRO)
                    bind_parameters(params, entry, suppress);
                state = REST_DONE;
                break;
            case REST_DONE:
                malformed_parameter(params, node, suppress, SV_LIT("Only one variable may follow `&rest`/`&body`."));
                break;
            case ALLOW_OTHER_KEYS:
                malformed_parameter(params, node, suppress, SV_LIT("Nothing but `&aux` may follow `&allow-other-keys`."));
                break;
        }
    }
    if (state == REST && !skip_next)
        malformed_parameter(params, list, suppress, SV_LIT("`&rest`/`&body` must be followed by a variable."));
}

void lisp_lsp_bind_lambda_list(const LispLocalWalk *walker, int list, int scope, LispLambdaBindingKind kind,
                              StrView origin, bool conditional) {
    Str param_origin = str_from_cstr("parameter (");
    str_append(&param_origin, origin);
    str_push(&param_origin, ')');
    ParameterWalk params = {
        .walker = walker, .origin = origin, .parameter_origin = str_view(&param_origin),
        .kind = kind, .scope = scope, .conditional = conditional,
    };
    strmap_init(&params.names, 1);
    bind_parameters(&params, list, false);
    strmap_free(&params.names);
    str_free(&param_origin);
}

int lisp_lsp_walk_lambda(const LispLocalWalk *w, int form, size_t lambda_index, size_t body_index, int outer,
                         StrView origin, LispLambdaBindingKind kind, int block, bool conditional) {
    const LispReaderNode *node = at(w->tree, form);
    int scope = lisp_scope_add(w->index, outer, node->range);
    if (block >= 0) {
        w->bind_block(w->context, block, scope, origin);
        // The defining form supplies the occurrence of the name.
        lisp_scope_drop_occurrence(w->index);
    }
    int list = kid(node, lambda_index);
    if (list >= 0) lisp_lsp_bind_lambda_list(w, list, scope, kind, origin, conditional);
    lisp_lsp_walk_body(w, form, body_index, scope, true, false, true);
    return scope;
}

void lisp_lsp_walk_method(const LispLocalWalk *w, int form, size_t first, int outer, int name, bool conditional) {
    const LispReaderNode *node = at(w->tree, form);
    size_t lambda = first;
    while (lambda < node->kids.len) {
        const LispReaderNode *entry = at(w->tree, kid(node, lambda));
        if (entry->kind == LISP_READER_LIST || sv_eq_cstr(cl_name(entry), "NIL")) break;
        ++lambda;
    }
    lisp_lsp_walk_lambda(w, form, lambda, lambda + 1, outer, SV_LIT("defmethod"), LISP_LAMBDA_METHOD, name, conditional);
}

static const char *const extra_loop_words[] = {
    "EACH", "THE", "HASH-KEY", "HASH-KEYS", "HASH-VALUE", "HASH-VALUES", "SYMBOL", "SYMBOLS",
    "PRESENT-SYMBOL", "PRESENT-SYMBOLS", "EXTERNAL-SYMBOL", "EXTERNAL-SYMBOLS", "OF", "IT", "AND",
    "APPENDING", "NCONCING", "COUNTING", "MAXIMIZING", "MINIMIZING", "=",
};

static const char *const form_loop_words[] = {
    "IN", "ON", "ACROSS", "FROM", "UPFROM", "DOWNFROM", "TO", "UPTO", "DOWNTO", "BELOW", "ABOVE", "BY",
    "THEN", "=", "REPEAT", "WHILE", "UNTIL", "ALWAYS", "NEVER", "THEREIS", "RETURN", "COLLECT",
    "COLLECTING", "APPEND", "APPENDING", "NCONC", "NCONCING", "COUNT", "COUNTING", "SUM", "SUMMING",
    "MAXIMIZE", "MAXIMIZING", "MINIMIZE", "MINIMIZING", "IF", "WHEN", "UNLESS", "OF",
};

static const char *const iteration_subwords[] = {
    "IN", "ON", "ACROSS", "FROM", "UPFROM", "DOWNFROM", "TO", "UPTO",
    "DOWNTO", "BELOW", "ABOVE", "BY", "THEN", "=", "BEING", "THE", "EACH",
    "OF", "USING", "HASH-KEY", "HASH-KEYS", "HASH-VALUE", "HASH-VALUES",
    "SYMBOL", "SYMBOLS", "PRESENT-SYMBOL", "PRESENT-SYMBOLS",
    "EXTERNAL-SYMBOL", "EXTERNAL-SYMBOLS", "OF-TYPE"
};

static bool one_of(StrView name, const char *const *words, size_t count) {
    for (size_t i = 0; i < count; ++i)
        if (sv_eq_cstr(name, words[i])) return true;
    return false;
}

static StrView loop_word(const LispLocalWalk *w, int id) {
    const LispReaderNode *node = at(w->tree, id);
    if (node->kind != LISP_READER_SYMBOL) return SV_LIT("");
    StrView name = str_view(&node->name);
    if (lisp_lsp_find_loop_keyword(name) ||
        one_of(name, extra_loop_words, sizeof(extra_loop_words) / sizeof(*extra_loop_words)))
        return name;
    return SV_LIT("");
}

static void bind_loop_variables(const LispLocalWalk *w, int id, int scope, IntMap *skip) {
    const LispReaderNode *node = at(w->tree, id);
    intmap_put(skip, (uint64_t)id, NULL);
    if (node->kind == LISP_READER_SYMBOL) {
        if (!sv_eq_cstr(cl_name(node), "NIL")) w->bind_loop_variable(w->context, id, scope);
    } else if (node->kind == LISP_READER_LIST) {
        for (size_t i = 0; i < node->kids.len; ++i) bind_loop_variables(w, kid(node, i), scope, skip);
    }
}

static void collect_loop_bindings(const LispLocalWalk *w, const LispReaderNode *node, int scope, IntMap *skip) {
    bool have_binder = false;
    for (size_t i = 1; i < node->kids.len; ++i) {
        StrView word = loop_word(w, kid(node, i));
        if (!word.len) continue;
        bool iteration = sv_eq_cstr(word, "FOR") || sv_eq_cstr(word, "AS") || sv_eq_cstr(word, "WITH");
        bool conjunction = sv_eq_cstr(word, "AND"), accumulator = sv_eq_cstr(word, "INTO");
        if (iteration) have_binder = true;
        bool binds_next = iteration || accumulator || (conjunction && have_binder);
        if (!iteration && !conjunction &&
            !one_of(word, iteration_subwords, sizeof(iteration_subwords) / sizeof(*iteration_subwords))) have_binder = false;

        int next = kid(node, i + 1);
        if (next < 0) continue;
        if (binds_next) {
            bind_loop_variables(w, next, scope, skip);
            ++i;
            // Optional type specifier after a variable: for x fixnum = ...
            int type = kid(node, i + 1);
            if (!accumulator && symbol(w, type) && !loop_word(w, type).len) intmap_put(skip, (uint64_t)type, NULL);
        } else if (sv_eq_cstr(word, "USING")) {
            const LispReaderNode *using = at(w->tree, next);
            if (using->kind != LISP_READER_LIST) continue;
            intmap_put(skip, (uint64_t)next, NULL);
            int variable = kid(using, 1);
            if (using->kids.len == 2 && symbol(w, variable)) w->bind_loop_variable(w->context, variable, scope);
            ++i;
        } else if (sv_eq_cstr(word, "NAMED")) {
            if (symbol(w, next)) w->bind_block(w->context, next, scope, SV_LIT("loop named"));
            intmap_put(skip, (uint64_t)next, NULL);
            ++i;
        } else if (sv_eq_cstr(word, "OF-TYPE")) {
            intmap_put(skip, (uint64_t)next, NULL);
            ++i;
        }
    }
}

void lisp_lsp_walk_loop(const LispLocalWalk *w, int form, int outer) {
    const LispReaderNode *node = at(w->tree, form);
    int scope = lisp_scope_add(w->index, outer, node->range);
    IntMap skip;
    intmap_init(&skip, 1);
    // Bind the entire loop before walking clauses: FINALLY can precede INTO.
    collect_loop_bindings(w, node, scope, &skip);
    bool form_next = false;
    for (size_t i = 1; i < node->kids.len; ++i) {
        int child = kid(node, i);
        if (intmap_has(&skip, (uint64_t)child)) {
            w->walk_data(w->context, child);
            form_next = false;
            continue;
        }
        StrView word = loop_word(w, child);
        // A word such as COUNT can be a variable after a form-taking clause.
        if (word.len && (!form_next || sv_eq_cstr(word, "IT"))) {
            form_next = one_of(word, form_loop_words, sizeof(form_loop_words) / sizeof(*form_loop_words));
            continue;
        }
        form_next = false;
        w->walk(w->context, child, scope, false);
    }
    intmap_free(&skip);
}
