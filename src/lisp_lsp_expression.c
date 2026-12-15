#include "lisp_lsp_expression.h"

#include "lisp_lsp_features.h"
#include "lisp_lsp_cl_names.h"

static const LispReaderNode *at(const LispReaderTree *tree, int id) {
    static const LispReaderNode empty;
    return id >= 0 && (size_t)id < tree->nodes.len ? &tree->nodes.items[id] : &empty;
}

static int kid(const LispReaderNode *node, size_t i) {
    return i < node->kids.len ? node->kids.items[i] : -1;
}

static bool keyword(const LispReaderNode *node) {
    return node->kind == LISP_READER_SYMBOL && sv_eq_cstr(str_view(&node->package), "KEYWORD");
}

static bool cl_package(StrView package) {
    return !package.len || sv_eq_cstr(package, "CL") || sv_eq_cstr(package, "COMMON-LISP");
}

static StrView cl_name(const LispReaderNode *node) {
    if (node->kind != LISP_READER_SYMBOL || node->uninterned || !cl_package(str_view(&node->package))) return SV_LIT("");
    return str_view(&node->name);
}

static LispReaderRange name_range(const LispReaderNode *node) {
    LispReaderRange range = node->range;
    if (node->kind == LISP_READER_SYMBOL) range.col = node->name_col;
    return range;
}

static LispAnalysisNode feature_node(const void *tree, int id) {
    const LispReaderNode *node = at(tree, id);
    return (LispAnalysisNode){node->kind, str_view(&node->name), node->kids.items, node->kids.len, node->dotted};
}

static LispFeatureState feature_state(const LispReaderTree *tree, const LispReaderNode *node) {
    if (!node->kids.len) return LISP_FEATURE_DEAD;
    return lisp_lsp_feature_state(tree, feature_node, kid(node, 0), sv_eq_cstr(str_view(&node->text), "#-"));
}

static int lookup(const LispExpressionWalk *w, StrView name, LispScopeNamespace ns, int scope) {
    return lisp_scope_lookup(w->local->index, w->local->context, w->binding_at, name, ns, scope, true);
}

int lisp_lsp_use(const LispExpressionWalk *w, int id, LispScopeNamespace ns, int scope, bool write, bool call) {
    const LispReaderNode *node = at(w->local->tree, id);
    LispOccurrence occ = {
        .node = id, .ns = ns, .range = name_range(node), .binding = -1, .scope = scope,
        .write = write, .call = call, .checked = !*w->checks_off && !*w->conditional,
    };
    StrView package = str_view(&node->package);
    if (ns != LISP_SCOPE_DATA && !node->uninterned && (cl_package(package) || strmap_has(w->own_packages, package)))
        occ.binding = lookup(w, str_view(&node->name), ns, scope);
    if (occ.binding >= 0) lisp_scope_count_use(w->local->index, occ.binding, write, occ.checked);
    return lisp_scope_add_occurrence(w->local->index, occ);
}

void lisp_lsp_def_occurrence(const LispExpressionWalk *w, int form, int name) {
    const int *binding = intmap_get(w->definition_forms, (uint64_t)form);
    if (!binding || name < 0) return;
    LispBindingName def = w->binding_at(w->local->context, *binding);
    LispOccurrence occurrence = {
        .node = name, .ns = def.ns, .range = name_range(at(w->local->tree, name)), .binding = *binding,
        .def = true, .checked = !*w->checks_off,
    };
    lisp_scope_add_occurrence(w->local->index, occurrence);
}

static void use_data(const LispExpressionWalk *w, int id, bool in_template) {
    const LispReaderNode *node = at(w->local->tree, id);
    if (node->kind != LISP_READER_SYMBOL || keyword(node)) return;
    LispOccurrence occ = {
        .node = id, .ns = LISP_SCOPE_DATA, .range = name_range(node), .binding = -1,
        .in_template = in_template || *w->macro_body > 0,
    };
    lisp_scope_add_occurrence(w->local->index, occ);
}

void lisp_lsp_walk_data(const LispExpressionWalk *w, int id) {
    if (id < 0) return;
    LispReaderIndices stack = {0};
    array_push(&stack, id);
    while (stack.len) {
        int current = array_pop(&stack);
        const LispReaderNode *node = at(w->local->tree, current);
        if (node->kind == LISP_READER_SYMBOL) use_data(w, current, false);
        for (size_t i = node->kids.len; i > 0; --i) array_push(&stack, kid(node, i - 1));
    }
    array_free(&stack);
}

static void walk_template(const LispExpressionWalk *w, int id, int scope, int depth) {
    const LispReaderNode *node = at(w->local->tree, id);
    switch (node->kind) {
        case LISP_READER_UNQUOTE:
        case LISP_READER_SPLICE:
            if (node->kids.len) {
                if (depth <= 1) lisp_lsp_walk_expression(w, kid(node, 0), scope);
                else walk_template(w, kid(node, 0), scope, depth - 1);
            }
            return;
        case LISP_READER_BACKQUOTE:
            if (node->kids.len) walk_template(w, kid(node, 0), scope, depth + 1);
            return;
        case LISP_READER_SYMBOL:
            use_data(w, id, true);
            return;
        default:
            for (size_t i = 0; i < node->kids.len; ++i) walk_template(w, kid(node, i), scope, depth);
            return;
    }
}

static void walk_quote(const LispExpressionWalk *w, const LispReaderNode *node) {
    int quoted = kid(node, 0);
    if (quoted < 0) return;
    const LispReaderNode *value = at(w->local->tree, quoted);
    bool self = keyword(value) || value->kind == LISP_READER_NUMBER ||
                value->kind == LISP_READER_STRING || value->kind == LISP_READER_CHARACTER;
    if (self && !*w->conditional && !*w->checks_off) {
        Str msg = str_from_cstr("`");
        str_append(&msg, str_view(&value->text));
        str_append_cstr(&msg, "` evaluates to itself; the quote does nothing.");
        w->hint(w->local->context, node->range, "quoted-self-evaluating", str_view(&msg));
        str_free(&msg);
    }
    lisp_lsp_walk_data(w, quoted);
}

void lisp_lsp_walk_expression(const LispExpressionWalk *w, int id, int scope) {
    if (id < 0) return;
    const LispReaderTree *tree = w->local->tree;
    const LispReaderNode *node = at(tree, id);
    int first = kid(node, 0);
    switch (node->kind) {
        case LISP_READER_SYMBOL: {
            if (keyword(node) || node->uninterned) return;
            StrView name = cl_name(node);
            if (!sv_eq_cstr(name, "T") && !sv_eq_cstr(name, "NIL"))
                lisp_lsp_use(w, id, LISP_SCOPE_VAR, scope, false, false);
            return;
        }
        case LISP_READER_QUOTE:
            walk_quote(w, node);
            return;
        case LISP_READER_BACKQUOTE:
            if (first >= 0) walk_template(w, first, scope, 1);
            return;
        case LISP_READER_UNQUOTE:
        case LISP_READER_SPLICE:
            lisp_lsp_walk_expression(w, first, scope);
            return;
        case LISP_READER_FUNCTION:
            if (first >= 0) lisp_lsp_walk_function_ref(w, first, scope);
            return;
        case LISP_READER_READ_EVAL:
            ++*w->checks_off;
            ++*w->macro_body;
            lisp_lsp_walk_expression(w, first, scope);
            --*w->macro_body;
            --*w->checks_off;
            // Read-time code may generate an expression that refers to a lexical variable.
            if (at(tree, first)->kind == LISP_READER_LIST) array_push(&w->local->index->read_evals, node->range);
            return;
        case LISP_READER_FEATURE: {
            if (node->kids.len < 2) return;
            LispFeatureState state = feature_state(tree, node);
            if (state == LISP_FEATURE_DEAD) return;
            if (state == LISP_FEATURE_OTHER) {
                ++*w->checks_off;
                ++*w->conditional;
            }
            lisp_lsp_walk_expression(w, kid(node, 1), scope);
            if (state == LISP_FEATURE_OTHER) {
                --*w->conditional;
                --*w->checks_off;
            }
            return;
        }
        case LISP_READER_DISPATCH:
            if (sv_ends_with(str_view(&node->text), SV_LIT(":"))) {
                // A package-local reader invocation evaluates in that package.
                ++*w->checks_off;
                for (size_t i = 0; i < node->kids.len; ++i) lisp_lsp_walk_expression(w, kid(node, i), scope);
                --*w->checks_off;
                return;
            }
            lisp_lsp_walk_data(w, id);
            return;
        case LISP_READER_VECTOR:
            lisp_lsp_walk_data(w, id);
            return;
        case LISP_READER_LIST:
            w->walk_form(w->local->context, id, scope);
            return;
        default:
            return;
    }
}

void lisp_lsp_walk_function_ref(const LispExpressionWalk *w, int id, int scope) {
    const LispReaderNode *node = at(w->local->tree, id);
    if (node->kind == LISP_READER_SYMBOL) {
        int occurrence = lisp_lsp_use(w, id, LISP_SCOPE_FUNC, scope, false, false);
        lisp_lsp_note_unknown_operator(w, occurrence);
    } else if (node->kind == LISP_READER_LIST && sv_eq_cstr(cl_name(at(w->local->tree, kid(node, 0))), "LAMBDA")) {
        lisp_lsp_walk_lambda(w->local, id, 1, 2, scope, SV_LIT("lambda"), LISP_LAMBDA_ORDINARY, -1, *w->conditional > 0);
    } else {
        lisp_lsp_walk_data(w, id);
    }
}

void lisp_lsp_walk_functionish(const LispExpressionWalk *w, int node, int scope) {
    if (at(w->local->tree, node)->kind == LISP_READER_SYMBOL) lisp_lsp_use(w, node, LISP_SCOPE_FUNC, scope, false, false);
    else lisp_lsp_walk_expression(w, node, scope);
}

void lisp_lsp_sweep_macro_args(const LispExpressionWalk *w, int id, size_t from, int scope) {
    const LispReaderNode *form = at(w->local->tree, id);
    LispReaderIndices stack = {0};
    for (size_t i = from; i < form->kids.len; ++i) array_push(&stack, kid(form, i));
    while (stack.len) {
        const LispReaderNode *node = at(w->local->tree, array_pop(&stack));
        if (node->kind == LISP_READER_SYMBOL) {
            if (!cl_package(str_view(&node->package))) continue;
            StrView name = str_view(&node->name);
            int variable = lookup(w, name, LISP_SCOPE_VAR, scope);
            if (variable >= 0) lisp_scope_count_use(w->local->index, variable, false, false);
            int function = lookup(w, name, LISP_SCOPE_FUNC, scope);
            if (function >= 0 && w->binding_at(w->local->context, function).scope != 0)
                lisp_scope_count_use(w->local->index, function, false, false);
        } else {
            for (size_t i = 0; i < node->kids.len; ++i) array_push(&stack, kid(node, i));
        }
    }
    array_free(&stack);
}

bool lisp_lsp_walk_feature_clause(const LispExpressionWalk *w, int id, int scope) {
    const LispReaderNode *node = at(w->local->tree, id);
    if (node->kind != LISP_READER_FEATURE) return false;
    if (node->kids.len < 2 || feature_state(w->local->tree, node) == LISP_FEATURE_DEAD) return true;
    lisp_lsp_sweep_macro_args(w, id, 1, scope);
    ++*w->checks_off;
    ++*w->conditional;
    const LispReaderNode *clause = at(w->local->tree, kid(node, 1));
    if (clause->kind == LISP_READER_LIST) {
        for (size_t i = 0; i < clause->kids.len; ++i) lisp_lsp_walk_expression(w, kid(clause, i), scope);
    }
    --*w->conditional;
    --*w->checks_off;
    return true;
}

static void walk_class_slots(const LispExpressionWalk *w, const LispReaderNode *slots, int scope) {
    const LispReaderTree *tree = w->local->tree;
    if (slots->kind != LISP_READER_LIST) return;
    for (size_t i = 0; i < slots->kids.len; ++i) {
        int id = kid(slots, i);
        const LispReaderNode *slot = at(tree, id);
        if (slot->kind != LISP_READER_LIST) {
            lisp_lsp_walk_data(w, id);
            continue;
        }
        lisp_lsp_walk_data(w, kid(slot, 0));
        for (size_t j = 1; j < slot->kids.len; j += 2) {
            const LispReaderNode *key = at(tree, kid(slot, j));
            StrView option = keyword(key) ? str_view(&key->name) : SV_LIT("");
            int value = kid(slot, j + 1);
            const LispReaderNode *value_node = at(tree, value);
            if (sv_eq_cstr(option, "INITFORM")) {
                lisp_lsp_walk_expression(w, value, scope);
            } else if (value_node->kind == LISP_READER_SYMBOL &&
                       (sv_eq_cstr(option, "ACCESSOR") || sv_eq_cstr(option, "READER") || sv_eq_cstr(option, "WRITER"))) {
                int binding = lisp_scope_first_global(w->local->index, w->local->context, w->binding_at,
                                                       str_view(&value_node->name), LISP_SCOPE_FUNC);
                LispOccurrence occurrence = {
                    .node = value, .ns = LISP_SCOPE_FUNC, .range = name_range(value_node), .binding = binding,
                    .def = binding >= 0 && w->binding_at(w->local->context, binding).node == value,
                };
                lisp_scope_add_occurrence(w->local->index, occurrence);
            } else {
                lisp_lsp_walk_data(w, value);
            }
        }
    }
}

void lisp_lsp_walk_class(const LispExpressionWalk *w, int id, int scope) {
    const LispReaderTree *tree = w->local->tree;
    const LispReaderNode *form = at(tree, id);
    lisp_lsp_def_occurrence(w, id, kid(form, 1));
    lisp_lsp_walk_data(w, kid(form, 2));
    walk_class_slots(w, at(tree, kid(form, 3)), scope);
    for (size_t i = 4; i < form->kids.len; ++i) {
        int opt = kid(form, i);
        const LispReaderNode *option = at(tree, opt);
        const LispReaderNode *head = at(tree, kid(option, 0));
        StrView name = option->kind == LISP_READER_LIST && keyword(head) ? str_view(&head->name) : SV_LIT("");
        if (sv_eq_cstr(name, "DEFAULT-INITARGS")) {
            for (size_t j = 2; j < option->kids.len; j += 2) lisp_lsp_walk_expression(w, kid(option, j), scope);
        } else if (sv_eq_cstr(name, "REPORT")) {
            lisp_lsp_walk_functionish(w, kid(option, 1), scope);
        } else {
            lisp_lsp_walk_data(w, opt);
        }
    }
}

void lisp_lsp_walk_struct(const LispExpressionWalk *w, int id, int scope) {
    const LispReaderTree *tree = w->local->tree;
    const LispReaderNode *form = at(tree, id);
    int designator = kid(form, 1);
    const LispReaderNode *head = at(tree, designator);
    lisp_lsp_def_occurrence(w, id, head->kind == LISP_READER_LIST ? kid(head, 0) : designator);
    if (head->kind == LISP_READER_LIST) {
        for (size_t i = 1; i < head->kids.len; ++i) {
            int opt = kid(head, i);
            const LispReaderNode *option = at(tree, opt);
            const LispReaderNode *key = at(tree, kid(option, 0));
            StrView name = option->kind == LISP_READER_LIST && keyword(key) ? str_view(&key->name) : SV_LIT("");
            if (sv_eq_cstr(name, "PRINT-FUNCTION") || sv_eq_cstr(name, "PRINT-OBJECT")) {
                lisp_lsp_walk_functionish(w, kid(option, 1), scope);
            } else if (sv_eq_cstr(name, "CONSTRUCTOR") && at(tree, kid(option, 2))->kind == LISP_READER_LIST) {
                int inner = lisp_scope_add(w->local->index, scope, option->range);
                ++*w->checks_off;
                lisp_lsp_bind_lambda_list(w->local, kid(option, 2), inner, LISP_LAMBDA_GENERIC,
                                          SV_LIT("constructor"), *w->conditional > 0);
                --*w->checks_off;
            } else {
                lisp_lsp_walk_data(w, opt);
            }
        }
    }
    for (size_t i = 2; i < form->kids.len; ++i) {
        int slot = kid(form, i);
        const LispReaderNode *node = at(tree, slot);
        if (node->kind == LISP_READER_LIST) {
            lisp_lsp_walk_data(w, kid(node, 0));
            lisp_lsp_walk_expression(w, kid(node, 1), scope);
            for (size_t j = 2; j < node->kids.len; ++j) lisp_lsp_walk_data(w, kid(node, j));
        } else if (node->kind != LISP_READER_STRING) {
            lisp_lsp_walk_data(w, slot);
        }
    }
}

void lisp_lsp_note_unknown_operator(const LispExpressionWalk *w, int id) {
    const LispOccurrence *occ = &w->local->index->occurrences.items[id];
    const LispReaderNode *node = at(w->local->tree, occ->node);
    if (occ->binding >= 0 || !occ->checked || node->package.len ||
        lisp_lsp_cl_is_operator(lisp_lsp_find_cl(str_cstr(&node->name)))) return;
    LispUnresolvedName unresolved = {occ->node, occ->range};
    array_push(&w->local->index->unknown_calls, unresolved);
}

void lisp_lsp_write_variable(const LispExpressionWalk *w, int id, int scope, bool read) {
    const LispReaderNode *node = at(w->local->tree, id);
    if (node->kind != LISP_READER_SYMBOL) {
        lisp_lsp_walk_expression(w, id, scope);
        return;
    }
    StrView name = str_view(&node->name);
    if (keyword(node) || (cl_package(str_view(&node->package)) && (sv_eq_cstr(name, "T") || sv_eq_cstr(name, "NIL")))) {
        if (!*w->checks_off) {
            Str text = str_from_cstr("`");
            str_append(&text, str_view(&node->text));
            str_append_cstr(&text, "` is a constant.");
            w->local->diagnose(w->local->context, node->range, false, "bind-constant", str_view(&text));
            str_free(&text);
        }
        return;
    }
    int index = lisp_lsp_use(w, id, LISP_SCOPE_VAR, scope, true, false);
    const LispOccurrence *occ = &w->local->index->occurrences.items[index];
    if (read && occ->binding >= 0) lisp_scope_count_use(w->local->index, occ->binding, false, occ->checked);
    bool earmuffed = name.len > 2 && name.ptr[0] == '*' && name.ptr[name.len - 1] == '*';
    if (occ->binding < 0 && occ->checked && !node->package.len && !earmuffed &&
        !lisp_lsp_cl_is_variable(lisp_lsp_find_cl(str_cstr(&node->name)))) {
        LispUnresolvedName unresolved = {id, occ->range};
        array_push(&w->local->index->unknown_writes, unresolved);
    }
}

void lisp_lsp_walk_place(const LispExpressionWalk *w, int id, int scope, bool read) {
    const LispReaderTree *tree = w->local->tree;
    const LispReaderNode *place = at(tree, id);
    if (place->kind == LISP_READER_SYMBOL) {
        lisp_lsp_write_variable(w, id, scope, read);
        return;
    }
    int head = kid(place, 0);
    const LispReaderNode *operator = at(tree, head);
    if (place->kind != LISP_READER_LIST || operator->kind != LISP_READER_SYMBOL) {
        lisp_lsp_walk_expression(w, id, scope);
        return;
    }
    StrView op = cl_name(operator);
    if (sv_eq_cstr(op, "THE") && place->kids.len == 3) {
        lisp_lsp_walk_place(w, kid(place, 2), scope, read);
        return;
    }
    if (sv_eq_cstr(op, "VALUES")) {
        for (size_t i = 1; i < place->kids.len; ++i) lisp_lsp_walk_place(w, kid(place, i), scope, read);
        return;
    }
    if (sv_eq_cstr(op, "FDEFINITION") || sv_eq_cstr(op, "SYMBOL-FUNCTION") || sv_eq_cstr(op, "MACRO-FUNCTION") ||
        sv_eq_cstr(op, "COMPILER-MACRO-FUNCTION")) *w->dynamic_definitions = true;

    // A place uses its accessor and any local SETF function by that name.
    lisp_lsp_use(w, head, LISP_SCOPE_FUNC, scope, false, false);
    Str setter = str_from_cstr("(SETF ");
    str_append(&setter, str_view(&operator->name));
    str_push(&setter, ')');
    int binding = lookup(w, str_view(&setter), LISP_SCOPE_FUNC, scope);
    str_free(&setter);
    if (binding >= 0) lisp_scope_count_use(w->local->index, binding, false, !*w->checks_off);
    for (size_t i = 1; i < place->kids.len; ++i) lisp_lsp_walk_expression(w, kid(place, i), scope);
}
