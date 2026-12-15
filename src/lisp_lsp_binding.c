#include "lisp_lsp_binding.h"

#include "lisp_lsp_definition_index.h"
#include "lisp_lsp_document.h"
#include "lisp_lsp_form.h"

typedef struct BindingWalker {
    LispBindingIndex result;
    const LispReaderTree *tree;
    const StrView *lines;
    size_t line_count;
    IntMap definition_forms;
    StrMap own_packages;
    LispReaderIndices pending_earmuffs;
    int checks_off, conditional, macro_body;
    bool dynamic_definitions;
    LispLocalWalk local;
    LispExpressionWalk expression;
    LispFormWalk form;
} BindingWalker;

static const LispReaderNode *at(const LispReaderTree *tree, int id) {
    static const LispReaderNode empty;
    return id >= 0 && (size_t)id < tree->nodes.len ? &tree->nodes.items[id] : &empty;
}

static int kid(const LispReaderNode *node, size_t i) {
    return i < node->kids.len ? node->kids.items[i] : -1;
}

static bool cl_package(StrView package) {
    return !package.len || sv_eq_cstr(package, "CL") || sv_eq_cstr(package, "COMMON-LISP");
}

static bool cl_symbol(const LispReaderNode *node, const char *name) {
    return node->kind == LISP_READER_SYMBOL && !node->uninterned && cl_package(str_view(&node->package)) &&
           sv_eq_cstr(str_view(&node->name), name);
}

LispBindingName lisp_lsp_binding_name_at(const void *bindings, int id) {
    const LispBinding *binding = &((const LispBinding *)bindings)[id];
    return (LispBindingName){str_view(&binding->name), binding->ns, binding->scope, binding->node};
}

static LispBindingName binding_name_at(const void *context, int id) {
    const BindingWalker *w = context;
    return lisp_lsp_binding_name_at(w->result.bindings.items, id);
}

static void report(void *context, LispReaderRange range, LispCallSeverity severity, const char *code, StrView message) {
    BindingWalker *w = context;
    LispBindingDiagnostic diag = {range, severity, code, str_from(message)};
    array_push(&w->result.diagnostics, diag);
}

static int bind(BindingWalker *w, int id, LispScopeNamespace ns, LispBindingKind kind, int scope, StrView origin) {
    const LispReaderNode *node = at(w->tree, id);
    LispBinding b = {
        .name = str_from(str_view(&node->name)), .origin = str_from(origin), .node = id, .scope = scope,
        .ns = ns, .kind = kind, .range = node->range, .def_range = node->range, .def_count = 1,
        .conditional = w->conditional > 0,
    };
    if (node->kind == LISP_READER_SYMBOL) b.range.col = node->name_col;
    int binding = (int)w->result.bindings.len;
    array_push(&w->result.bindings, b);
    lisp_scope_add_binding(&w->result.scopes, scope, binding);
    LispOccurrence occurrence = {
        .node = id, .ns = ns, .range = b.range, .binding = binding, .scope = scope,
        .def = true, .checked = !w->checks_off,
    };
    lisp_scope_add_occurrence(&w->result.scopes, occurrence);
    return binding;
}

static bool global_variable(const BindingWalker *w, StrView name, LispBindingKind kind) {
    const LispReaderIndices *globals = &w->result.scopes.scopes.items[0].bindings;
    for (size_t i = 0; i < globals->len; ++i) {
        const LispBinding *b = &w->result.bindings.items[globals->items[i]];
        if (b->ns == LISP_SCOPE_VAR && b->kind == kind && sv_eq(str_view(&b->name), name)) return true;
    }
    return false;
}

static void bind_variable(BindingWalker *w, int id, LispBindingKind kind, int scope, StrView origin, bool unused) {
    const LispReaderNode *node = at(w->tree, id);
    StrView name = str_view(&node->name), package = str_view(&node->package);
    const LispClDecl *decl = cl_package(package) ? lisp_lsp_find_cl(str_cstr(&node->name)) : NULL;
    if ((node->kind == LISP_READER_SYMBOL && sv_eq_cstr(package, "KEYWORD")) ||
        sv_eq_cstr(name, "T") || sv_eq_cstr(name, "NIL") ||
        (decl && lisp_lsp_cl_has_kind(decl, SV_LIT("constant"))) || global_variable(w, name, LISP_BIND_CONSTANT)) {
        if (!w->checks_off) {
            Str msg = str_from_cstr("`");
            str_append(&msg, str_view(&node->text));
            str_append_cstr(&msg, "` is a constant and cannot be bound as a variable.");
            report(w, node->range, LISP_CALL_ERROR, "bind-constant", str_view(&msg));
            str_free(&msg);
        }
        return;
    }

    int binding = bind(w, id, LISP_SCOPE_VAR, kind, scope, origin);
    LispBinding *b = &w->result.bindings.items[binding];
    bool earmuffed = name.len > 2 && name.ptr[0] == '*' && name.ptr[name.len - 1] == '*';
    b->declared_special = (decl && lisp_lsp_cl_has_kind(decl, SV_LIT("variable"))) ||
                          global_variable(w, name, LISP_BIND_GLOBAL);
    b->special = earmuffed || b->declared_special;
    bool checked = !w->checks_off && !w->conditional;
    b->check_unused = unused && checked && !b->special;
    if (earmuffed && !b->declared_special && kind == LISP_BIND_LEXICAL && checked && !package.len)
        array_push(&w->pending_earmuffs, binding);
}

static void bind_form_variable(void *context, int node, int scope, LispFormBindingKind kind, StrView origin, bool unused) {
    BindingWalker *w = context;
    switch (kind) {
        case LISP_FORM_LEXICAL: bind_variable(w, node, LISP_BIND_LEXICAL, scope, origin, unused); break;
        case LISP_FORM_PARAM: bind_variable(w, node, LISP_BIND_PARAM, scope, origin, unused); break;
        case LISP_FORM_SYMBOL_MACRO: bind(w, node, LISP_SCOPE_VAR, LISP_BIND_SYMBOL_MACRO, scope, origin); break;
        case LISP_FORM_ITERATOR_MACRO: bind(w, node, LISP_SCOPE_FUNC, LISP_BIND_LOCAL_MACRO, scope, origin); break;
        case LISP_FORM_LOOP_VAR: bind_variable(w, node, LISP_BIND_LOOP_VAR, scope, origin, unused); break;
    }
}

static StrView function_origin(LispLocalFunctionKind kind) {
    switch (kind) {
        case LISP_LOCAL_FLET: return SV_LIT("flet");
        case LISP_LOCAL_LABELS: return SV_LIT("labels");
        case LISP_LOCAL_MACROLET: return SV_LIT("macrolet");
    }
    return SV_LIT("");
}

static Str local_doc(const LispReaderTree *tree, const LispReaderNode *def) {
    for (size_t i = 2; i < def->kids.len; ++i) {
        const LispReaderNode *node = at(tree, kid(def, i));
        if (node->kind == LISP_READER_STRING) {
            if (i + 1 < def->kids.len) return str_from(str_view(&node->name));
            break;
        }
        if (node->kind != LISP_READER_LIST || !cl_symbol(at(tree, kid(node, 0)), "DECLARE")) break;
    }
    return (Str){0};
}

static void bind_local_function(void *context, int definition, int name, int scope, LispLocalFunctionKind kind) {
    BindingWalker *w = context;
    bool macro = kind == LISP_LOCAL_MACROLET;
    int id = bind(w, name, LISP_SCOPE_FUNC, macro ? LISP_BIND_LOCAL_MACRO : LISP_BIND_LOCAL_FUNCTION,
                  scope, function_origin(kind));
    LispBinding *b = &w->result.bindings.items[id];
    const LispReaderNode *def = at(w->tree, definition);
    if (at(w->tree, kid(def, 0))->kind == LISP_READER_LIST) {
        str_insert(&b->name, 0, SV_LIT("(SETF "));
        str_push(&b->name, ')');
    }
    int ll = kid(def, 1);
    const LispReaderNode *list = at(w->tree, ll);
    b->has_shape = list->kind == LISP_READER_LIST || cl_symbol(list, "NIL");
    b->shape = lisp_lsp_lambda_node(w->tree, lisp_lsp_analysis_reader_node, ll);
    b->lambda_text = list->kind == LISP_READER_LIST ? lisp_lsp_source_text(w->lines, w->line_count, list->range) :
                     str_from_cstr("()");
    b->check_keys = !macro;
    b->def_range = def->range;
    b->check_unused = !macro && !w->checks_off && !w->conditional;
    b->doc = local_doc(w->tree, def);
}

static void walk_local_function(void *context, int definition, int name, int scope, LispLocalFunctionKind kind) {
    BindingWalker *w = context;
    bool macro = kind == LISP_LOCAL_MACROLET;
    if (macro) ++w->macro_body;
    lisp_lsp_walk_lambda(&w->local, definition, 1, 2, scope, function_origin(kind),
                        macro ? LISP_LAMBDA_MACRO : LISP_LAMBDA_ORDINARY, name, w->conditional > 0);
    if (macro) --w->macro_body;
}

static void walk_local(void *context, int node, int scope, bool suppress) {
    BindingWalker *w = context;
    if (suppress) ++w->checks_off;
    lisp_lsp_walk_expression(&w->expression, node, scope);
    if (suppress) --w->checks_off;
}

static void walk_data(void *context, int node) {
    BindingWalker *w = context;
    lisp_lsp_walk_data(&w->expression, node);
}

static void bind_lexical(void *context, int node, int scope, const char *origin) {
    bind_variable(context, node, LISP_BIND_LEXICAL, scope, sv_from_cstr(origin), true);
}

static void bind_tag(void *context, int node, int scope) {
    bind(context, node, LISP_SCOPE_TAG, LISP_BIND_TAG_NAME, scope, SV_LIT("tagbody tag"));
}

static void bind_loop_variable(void *context, int node, int scope) {
    bind_variable(context, node, LISP_BIND_LOOP_VAR, scope, SV_LIT("loop"), false);
}

static void bind_block(void *context, int node, int scope, StrView origin) {
    bind(context, node, LISP_SCOPE_BLOCK, LISP_BIND_BLOCK_NAME, scope, origin);
}

static void bind_parameter(void *context, int node, int scope, StrView origin, bool unused, bool suppress) {
    BindingWalker *w = context;
    if (suppress) ++w->checks_off;
    bind_variable(w, node, LISP_BIND_PARAM, scope, origin, unused);
    if (suppress) --w->checks_off;
}

static void local_diagnostic(void *context, LispReaderRange range, bool informational, const char *code, StrView msg) {
    const BindingWalker *w = context;
    if (!w->checks_off) report(context, range, informational ? LISP_CALL_INFORMATION : LISP_CALL_ERROR, code, msg);
}

static int lookup_local(void *context, StrView name, LispScopeNamespace ns, int scope) {
    BindingWalker *w = context;
    return lisp_scope_lookup(&w->result.scopes, w, binding_name_at, name, ns, scope, false);
}

static void apply_declaration(void *context, int id, LispLocalDeclaration declaration) {
    BindingWalker *w = context;
    LispBinding *b = &w->result.bindings.items[id];
    switch (declaration) {
        case LISP_LOCAL_IGNORE: b->ignored = true; break;
        case LISP_LOCAL_IGNORABLE: b->ignorable = true; break;
        case LISP_LOCAL_SPECIAL:
            b->special = b->declared_special = true;
            b->check_unused = false;
            break;
    }
}

static void walk_form(void *context, int form, int scope) {
    BindingWalker *w = context;
    lisp_lsp_walk_form(&w->form, form, scope);
}

static void expression_hint(void *context, LispReaderRange range, const char *code, StrView message) {
    report(context, range, LISP_CALL_HINT, code, message);
}

static bool is_macro(void *context, int id) {
    BindingWalker *w = context;
    LispBindingKind kind = w->result.bindings.items[id].kind;
    return kind == LISP_BIND_MACRO || kind == LISP_BIND_LOCAL_MACRO;
}

static void check_binding_call(void *context, int form, int id, StrView name, bool global) {
    BindingWalker *w = context;
    const LispBinding *b = &w->result.bindings.items[id];
    if (w->checks_off || w->conditional || !b->has_shape || (global && b->def_count != 1)) return;
    const LispLspLambdaShape *shape = &b->shape;
    ARRAY(StrView) keys = {0};
    if (b->check_keys && !shape->allow_other_keys && shape->keys.len) {
        array_reserve(&keys, shape->keys.len);
        for (size_t i = 0; i < shape->keys.len; ++i) array_push(&keys, str_view(&shape->keys.items[i]));
    }
    LispCallShape call_shape = {shape->required, shape->optional, shape->rest, shape->key,
                                shape->allow_other_keys, keys.items, keys.len};
    lisp_lsp_check_call(w->tree, form, call_shape, name, b->check_keys, report, w);
    array_free(&keys);
}

static void collect_globals(BindingWalker *w) {
    LispGlobalDefinitions global = lisp_lsp_collect_definitions(w->tree, w->lines, w->line_count);
    w->dynamic_definitions = global.dynamic;
    w->own_packages = global.packages;
    w->definition_forms = global.forms;
    global.packages = (StrMap){0};
    global.forms = (IntMap){0};

    static const LispBindingKind kinds[] = {
        LISP_BIND_GLOBAL, LISP_BIND_CONSTANT, LISP_BIND_GLOBAL_SYMBOL_MACRO, LISP_BIND_FUNCTION, LISP_BIND_MACRO,
        LISP_BIND_GENERIC, LISP_BIND_ACCESSOR, LISP_BIND_STRUCT_FN, LISP_BIND_SETF_FN, LISP_BIND_TYPE_NAME,
    };
    array_reserve(&w->result.bindings, global.bindings.len);
    for (size_t i = 0; i < global.bindings.len; ++i) {
        LispGlobalDefinition *def = &global.bindings.items[i];
        LispBinding binding = {
            .name = def->name, .origin = def->origin, .lambda_text = def->lambda_text, .doc = str_from(def->doc),
            .ns = def->ns, .kind = kinds[def->kind], .node = def->node, .def_count = def->count,
            .range = def->range, .def_range = def->form_range, .shape = def->shape,
            .conditional = def->conditional, .has_shape = def->has_shape, .check_keys = def->check_keys,
        };
        *def = (LispGlobalDefinition){0};
        array_push(&w->result.bindings, binding);
        lisp_scope_add_binding(&w->result.scopes, 0, (int)i);
    }
    for (size_t i = 0; i < global.redefinitions.len; ++i) {
        const LispGlobalRedefinition *diag = &global.redefinitions.items[i];
        const LispBinding *first = &w->result.bindings.items[diag->first];
        const LispBinding *replacement = &w->result.bindings.items[diag->replacement];
        Str msg = str_from(str_view(&replacement->name));
        str_ascii_lower(&msg);
        str_insert(&msg, 0, SV_LIT("`"));
        str_append_cstr(&msg, "` is already defined by the ");
        str_append(&msg, str_view(&first->origin));
        str_appendf(&msg, " on line %d; this definition replaces it.", first->range.line + 1);
        report(w, replacement->range, LISP_CALL_WARNING, "redefinition", str_view(&msg));
        str_free(&msg);
    }
    lisp_lsp_definitions_free(&global);
}

static void warn_earmuffs(BindingWalker *w) {
    if (!w->result.package.names_known || w->result.package.cl_user) return;
    for (size_t i = 0; i < w->pending_earmuffs.len; ++i) {
        const LispBinding *b = &w->result.bindings.items[w->pending_earmuffs.items[i]];
        if (b->declared_special) continue;
        Str msg = str_from(str_view(&b->name));
        str_ascii_lower(&msg);
        str_insert(&msg, 0, SV_LIT("`"));
        str_append_cstr(&msg, "` has *earmuffs* but nothing declares it special, so this binding is "
                             "lexical: functions called from here will not see it.");
        report(w, b->range, LISP_CALL_INFORMATION, "lexical-earmuffs", str_view(&msg));
        str_free(&msg);
    }
}

LispBindingIndex lisp_lsp_binding_index(const LispReaderTree *tree, const StrView *lines, size_t count) {
    BindingWalker w = {.tree = tree, .lines = lines, .line_count = count};
    w.result.package = lisp_lsp_package_context(tree);
    w.local = (LispLocalWalk){
        .tree = tree, .index = &w.result.scopes, .context = &w, .walk = walk_local,
        .bind_lexical = bind_lexical, .bind_tag = bind_tag, .bind_loop_variable = bind_loop_variable,
        .bind_block = bind_block, .bind_function = bind_local_function, .walk_function = walk_local_function,
        .diagnose = local_diagnostic, .walk_data = walk_data, .bind_parameter = bind_parameter,
        .lookup_local = lookup_local, .declare = apply_declaration,
    };
    w.expression = (LispExpressionWalk){
        .local = &w.local, .definition_forms = &w.definition_forms, .own_packages = &w.own_packages,
        .binding_at = binding_name_at, .checks_off = &w.checks_off, .conditional = &w.conditional,
        .macro_body = &w.macro_body, .dynamic_definitions = &w.dynamic_definitions,
        .walk_form = walk_form, .hint = expression_hint,
    };
    w.form = (LispFormWalk){
        .expression = &w.expression, .custom_readtable = &w.result.package.custom_readtable,
        .bind = bind_form_variable, .is_macro = is_macro, .check_binding_call = check_binding_call, .diagnose = report,
    };

    lisp_scope_add(&w.result.scopes, -1, (LispReaderRange){0, 0, (int)count, 0});
    collect_globals(&w);
    for (size_t i = 0; i < tree->top.len; ++i) lisp_lsp_walk_expression(&w.expression, tree->top.items[i], 0);
    lisp_scope_resolve(&w.result.scopes, tree, &w.own_packages, &w, binding_name_at);
    if (w.dynamic_definitions) w.result.package.names_known = false;
    warn_earmuffs(&w);

    intmap_free(&w.definition_forms);
    strmap_free(&w.own_packages);
    array_free(&w.pending_earmuffs);
    return w.result;
}

void lisp_lsp_binding_index_free(LispBindingIndex *index) {
    for (size_t i = 0; i < index->bindings.len; ++i) {
        LispBinding *b = &index->bindings.items[i];
        str_free(&b->name);
        str_free(&b->origin);
        str_free(&b->doc);
        str_free(&b->lambda_text);
        strlist_free(&b->shape.keys);
    }
    for (size_t i = 0; i < index->diagnostics.len; ++i) str_free(&index->diagnostics.items[i].message);
    array_free(&index->bindings);
    array_free(&index->diagnostics);
    lisp_scope_index_free(&index->scopes);
    strmap_free(&index->package.extra_known);
}
