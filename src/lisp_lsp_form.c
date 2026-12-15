#include "lisp_lsp_form.h"

static const char *const dynamic_definers[] = {
    "EVAL", "LOAD", "COMPILE", "USE-PACKAGE", "IMPORT", "SHADOWING-IMPORT", "IN-READTABLE", "COMPILE-FILE",
    "LOAD-SYSTEM", "QUICKLOAD", "OOS", "OPERATE", "SET-MACRO-CHARACTER", "SET-DISPATCH-MACRO-CHARACTER",
};

static const LispReaderNode *at(const LispFormWalk *w, int id) {
    static const LispReaderNode empty;
    const LispReaderTree *tree = w->expression->local->tree;
    return id >= 0 && (size_t)id < tree->nodes.len ? &tree->nodes.items[id] : &empty;
}

static int kid(const LispFormWalk *w, int form, size_t i) {
    const LispReaderNode *node = at(w, form);
    return i < node->kids.len ? node->kids.items[i] : -1;
}

static void *context(const LispFormWalk *w) { return w->expression->local->context; }
static bool is_symbol(const LispFormWalk *w, int id) { return at(w, id)->kind == LISP_READER_SYMBOL; }
static bool is_list(const LispFormWalk *w, int id) { return at(w, id)->kind == LISP_READER_LIST; }
static bool checked(const LispFormWalk *w) { return !*w->expression->checks_off; }
static bool conditional(const LispFormWalk *w) { return *w->expression->conditional > 0; }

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

static void walk(const LispFormWalk *w, int node, int scope) { lisp_lsp_walk_expression(w->expression, node, scope); }

static void walk_args(const LispFormWalk *w, int form, size_t from, int scope) {
    const LispReaderNode *node = at(w, form);
    for (size_t i = from; i < node->kids.len; ++i) walk(w, node->kids.items[i], scope);
}

static void walk_unchecked_args(const LispFormWalk *w, int form, size_t from, int scope) {
    ++*w->expression->checks_off;
    walk_args(w, form, from, scope);
    --*w->expression->checks_off;
}

static int new_scope(const LispFormWalk *w, int outer, int form) {
    return lisp_scope_add(w->expression->local->index, outer, at(w, form)->range);
}

static void body(const LispFormWalk *w, int form, size_t from, int scope, bool allow_doc, bool tagbody) {
    lisp_lsp_walk_body(w->expression->local, form, from, scope, allow_doc, tagbody, true);
}

static void lambda(const LispFormWalk *w, int form, size_t list, size_t start, int scope,
                   StrView origin, LispLambdaBindingKind kind, int name) {
    lisp_lsp_walk_lambda(w->expression->local, form, list, start, scope, origin, kind, name, conditional(w));
}

static void bind(const LispFormWalk *w, int node, int scope, LispFormBindingKind kind, StrView origin, bool unused) {
    w->bind(context(w), node, scope, kind, origin, unused);
}

static void diagnostic(const LispFormWalk *w, LispReaderRange range, LispCallSeverity severity,
                       const char *code, StrView message) {
    if (checked(w)) w->diagnose(context(w), range, severity, code, message);
}

static Str lower(StrView word) {
    Str text = str_from(word);
    str_ascii_lower(&text);
    return text;
}

static int definition_name(const LispFormWalk *w, int form) {
    int name = kid(w, form, 1);
    if (is_list(w, name) && at(w, name)->kids.len == 2) return kid(w, name, 1);
    return name;
}

static void variable_hint(const LispFormWalk *w, int name_id, StrView op) {
    if (!is_symbol(w, name_id) || conditional(w) || !checked(w)) return;
    const LispReaderNode *node = at(w, name_id);
    StrView name = str_view(&node->name);
    bool constant = sv_eq_cstr(op, "DEFCONSTANT");
    char delimiter = constant ? '+' : '*';
    if (name.len > 2 && name.ptr[0] == delimiter && name.ptr[name.len - 1] == delimiter) return;
    Str lower_name = lower(name);
    Str msg = {0};
    if (constant) {
        str_append_cstr(&msg, "Constants are conventionally named with plus signs: `+");
        str_append(&msg, str_view(&lower_name));
        str_append_cstr(&msg, "+`.");
        diagnostic(w, node->range, LISP_CALL_HINT, "defconstant-naming", str_view(&msg));
    } else {
        Str lower_op = lower(op);
        str_push(&msg, '`');
        str_append(&msg, str_view(&lower_op));
        str_append_cstr(&msg, "` makes `");
        str_append(&msg, str_view(&node->text));
        str_append_cstr(&msg, "` special everywhere, even in `let` and parameter lists; the *earmuffs* convention (`*");
        str_append(&msg, str_view(&lower_name));
        str_append_cstr(&msg, "*`) is what keeps that visible.");
        diagnostic(w, node->range, LISP_CALL_HINT, "defvar-naming", str_view(&msg));
        str_free(&lower_op);
    }
    str_free(&msg);
    str_free(&lower_name);
}

static void check_case_key(const LispFormWalk *w, int id) {
    const LispReaderNode *node = at(w, id);
    bool quoted = node->kind == LISP_READER_QUOTE;
    if (node->kind == LISP_READER_LIST) {
        for (size_t i = 0; i < node->kids.len; ++i)
            if (at(w, node->kids.items[i])->kind == LISP_READER_QUOTE) quoted = true;
    }
    if (quoted)
        diagnostic(w, node->range, LISP_CALL_WARNING, "quoted-case-key",
                   SV_LIT("`case` keys are not evaluated, so `'a` here is the list `(quote a)` and matches the symbols "
                          "`quote` and `a`. Drop the quote."));
}

static void duplicate_binding(const LispFormWalk *w, int node, StrMap *seen) {
    const LispReaderNode *symbol = at(w, node);
    bool added;
    strmap_put(seen, str_view(&symbol->name), &added);
    if (added || !checked(w)) return;
    Str msg = str_from_cstr("`");
    str_append(&msg, str_view(&symbol->text));
    str_append_cstr(&msg, "` is bound more than once in the same binding form.");
    diagnostic(w, symbol->range, LISP_CALL_ERROR, "duplicate-binding", str_view(&msg));
    str_free(&msg);
}

static bool is_dynamic_definer(StrView op) {
    for (size_t i = 0; i < sizeof(dynamic_definers) / sizeof(*dynamic_definers); ++i)
        if (sv_eq_cstr(op, dynamic_definers[i])) return true;
    return false;
}

static bool walk_special(const LispFormWalk *w, int form, StrView op, int scope) {
    const LispExpressionWalk *e = w->expression;
    const LispLocalWalk *local = e->local;
    const LispReaderNode *node = at(w, form);
    const int *k = node->kids.items;
    size_t n = node->kids.len;
    int first = kid(w, form, 1), second = kid(w, form, 2);
    if (sv_eq_cstr(op, "QUOTE")) {
        lisp_lsp_walk_data(e, first);
        return true;
    }
    if (sv_eq_cstr(op, "FUNCTION")) {
        if (first >= 0) lisp_lsp_walk_function_ref(e, first, scope);
        return true;
    }
    if (sv_eq_cstr(op, "DECLARE")) {
        diagnostic(w, node->range, LISP_CALL_ERROR, "misplaced-declare",
                   SV_LIT("A `declare` is only allowed at the start of a body that accepts declarations (defun, let, "
                          "lambda, ...), before any other form."));
        return true;
    }
    bool places = sv_eq_cstr(op, "SETF") || sv_eq_cstr(op, "PSETF");
    if (places || sv_eq_cstr(op, "SETQ") || sv_eq_cstr(op, "PSETQ")) {
        if (checked(w)) lisp_lsp_check_special_call(local->tree, form, op, w->diagnose, context(w));
        for (size_t i = 1; i < n; i += 2) {
            if (places) lisp_lsp_walk_place(e, k[i], scope, false);
            else lisp_lsp_write_variable(e, k[i], scope, false);
            if (i + 1 < n) walk(w, k[i + 1], scope);
        }
        return true;
    }
    if (sv_eq_cstr(op, "INCF") || sv_eq_cstr(op, "DECF") || sv_eq_cstr(op, "POP") || sv_eq_cstr(op, "REMF")) {
        if (first >= 0) lisp_lsp_walk_place(e, first, scope, true);
        walk_args(w, form, 2, scope);
        return true;
    }
    if (sv_eq_cstr(op, "PUSH") || sv_eq_cstr(op, "PUSHNEW")) {
        walk(w, first, scope);
        if (second >= 0) lisp_lsp_walk_place(e, second, scope, true);
        walk_args(w, form, 3, scope);
        return true;
    }
    if (sv_eq_cstr(op, "SHIFTF") || sv_eq_cstr(op, "ROTATEF")) {
        bool shift = sv_eq_cstr(op, "SHIFTF");
        for (size_t i = 1; i < n; ++i) {
            if (shift && i + 1 == n) walk(w, k[i], scope);
            else lisp_lsp_walk_place(e, k[i], scope, true);
        }
        return true;
    }
    if (sv_eq_cstr(op, "MULTIPLE-VALUE-SETQ")) {
        const LispReaderNode *vars = at(w, first);
        if (vars->kind == LISP_READER_LIST) {
            for (size_t i = 0; i < vars->kids.len; ++i)
                lisp_lsp_write_variable(e, vars->kids.items[i], scope, false);
        }
        walk_args(w, form, 2, scope);
        return true;
    }
    if (sv_eq_cstr(op, "IF") || sv_eq_cstr(op, "EQ")) {
        if (checked(w)) lisp_lsp_check_special_call(local->tree, form, op, w->diagnose, context(w));
        walk_args(w, form, 1, scope);
        return true;
    }
    if (sv_eq_cstr(op, "LET") || sv_eq_cstr(op, "LET*") || sv_eq_cstr(op, "PROG") || sv_eq_cstr(op, "PROG*")) {
        lisp_lsp_walk_let(local, form, scope, sv_ends_with(op, SV_LIT("*")), sv_starts_with(op, SV_LIT("PROG")));
        return true;
    }
    if (sv_eq_cstr(op, "FLET") || sv_eq_cstr(op, "LABELS") || sv_eq_cstr(op, "MACROLET")) {
        LispLocalFunctionKind kind = sv_eq_cstr(op, "LABELS") ? LISP_LOCAL_LABELS :
                                     sv_eq_cstr(op, "MACROLET") ? LISP_LOCAL_MACROLET : LISP_LOCAL_FLET;
        lisp_lsp_walk_local_functions(local, form, scope, kind);
        return true;
    }
    if (sv_eq_cstr(op, "SYMBOL-MACROLET")) {
        int inner = new_scope(w, scope, form);
        const LispReaderNode *bindings = at(w, first);
        if (bindings->kind == LISP_READER_LIST) {
            for (size_t i = 0; i < bindings->kids.len; ++i) {
                int binding = bindings->kids.items[i];
                int name = kid(w, binding, 0);
                if (is_list(w, binding) && is_symbol(w, name)) {
                    walk(w, kid(w, binding, 1), scope);
                    bind(w, name, inner, LISP_FORM_SYMBOL_MACRO, SV_LIT("symbol-macrolet"), false);
                }
            }
        }
        body(w, form, 2, inner, false, false);
        return true;
    }
    if (sv_eq_cstr(op, "LAMBDA")) {
        lambda(w, form, 1, 2, scope, SV_LIT("lambda"), LISP_LAMBDA_ORDINARY, -1);
        return true;
    }
    if (sv_eq_cstr(op, "DEFUN") || sv_eq_cstr(op, "DEFMACRO") || sv_eq_cstr(op, "DEFINE-COMPILER-MACRO") ||
        sv_eq_cstr(op, "DEFINE-SETF-EXPANDER") || sv_eq_cstr(op, "DEFTYPE")) {
        int name = definition_name(w, form);
        lisp_lsp_def_occurrence(e, form, name);
        bool macro = !sv_eq_cstr(op, "DEFUN");
        if (macro) ++*e->macro_body;
        Str origin = lower(op);
        lambda(w, form, 2, 3, scope, str_view(&origin), macro ? LISP_LAMBDA_MACRO : LISP_LAMBDA_ORDINARY,
               is_symbol(w, name) ? name : -1);
        str_free(&origin);
        if (macro) --*e->macro_body;
        return true;
    }
    if (sv_eq_cstr(op, "DEFSETF")) {
        lisp_lsp_def_occurrence(e, form, first);
        if (n > 3 && is_list(w, second) && is_list(w, k[3])) {
            int inner = new_scope(w, scope, form);
            lisp_lsp_bind_lambda_list(local, second, inner, LISP_LAMBDA_ORDINARY, SV_LIT("defsetf"), conditional(w));
            const LispReaderNode *vars = at(w, k[3]);
            for (size_t i = 0; i < vars->kids.len; ++i) {
                int v = vars->kids.items[i];
                if (is_symbol(w, v)) bind(w, v, inner, LISP_FORM_PARAM, SV_LIT("defsetf store variable"), true);
            }
            body(w, form, 4, inner, true, false);
        } else {
            lisp_lsp_walk_data(e, form);
        }
        return true;
    }
    if (sv_eq_cstr(op, "DEFGENERIC")) {
        lisp_lsp_def_occurrence(e, form, is_list(w, first) ? kid(w, first, 1) : first);
        int inner = new_scope(w, scope, form);
        lisp_lsp_bind_lambda_list(local, second, inner, LISP_LAMBDA_GENERIC, SV_LIT("defgeneric"), conditional(w));
        for (size_t i = 3; i < n; ++i) {
            const LispReaderNode *head = at(w, kid(w, k[i], 0));
            if (is_list(w, k[i]) && keyword(head) && sv_eq_cstr(str_view(&head->name), "METHOD"))
                lisp_lsp_walk_method(local, k[i], 1, scope, first, conditional(w));
            else
                lisp_lsp_walk_data(e, k[i]);
        }
        return true;
    }
    if (sv_eq_cstr(op, "DEFMETHOD")) {
        int name = definition_name(w, form);
        lisp_lsp_def_occurrence(e, form, name);
        lisp_lsp_walk_method(local, form, 2, scope, is_symbol(w, name) ? name : -1, conditional(w));
        return true;
    }
    if (sv_eq_cstr(op, "DEFVAR") || sv_eq_cstr(op, "DEFPARAMETER") || sv_eq_cstr(op, "DEFCONSTANT") ||
        sv_eq_cstr(op, "DEFINE-SYMBOL-MACRO")) {
        lisp_lsp_def_occurrence(e, form, first);
        if (!sv_eq_cstr(op, "DEFINE-SYMBOL-MACRO")) variable_hint(w, first, op);
        walk(w, second, scope);
        return true;
    }
    if (sv_eq_cstr(op, "DEFCLASS") || sv_eq_cstr(op, "DEFINE-CONDITION")) {
        lisp_lsp_walk_class(e, form, scope);
        return true;
    }
    if (sv_eq_cstr(op, "DEFSTRUCT")) {
        lisp_lsp_walk_struct(e, form, scope);
        return true;
    }
    if (sv_eq_cstr(op, "DEFINE-MODIFY-MACRO")) {
        lisp_lsp_def_occurrence(e, form, first);
        if (n > 3 && is_symbol(w, k[3])) lisp_lsp_use(e, k[3], LISP_SCOPE_FUNC, scope, false, false);
        return true;
    }
    if (sv_eq_cstr(op, "DEFPACKAGE") || sv_eq_cstr(op, "IN-PACKAGE") || sv_eq_cstr(op, "DECLAIM") ||
        sv_eq_cstr(op, "TRACE") || sv_eq_cstr(op, "UNTRACE") || sv_eq_cstr(op, "DEFINE-METHOD-COMBINATION") ||
        sv_eq_cstr(op, "FORMATTER") || sv_eq_cstr(op, "DEFINE-SETF-METHOD")) {
        lisp_lsp_walk_data(e, form);
        return true;
    }
    if (sv_eq_cstr(op, "BLOCK")) {
        int inner = new_scope(w, scope, form);
        if (is_symbol(w, first)) local->bind_block(context(w), first, inner, SV_LIT("block"));
        walk_args(w, form, 2, inner);
        return true;
    }
    if (sv_eq_cstr(op, "RETURN-FROM")) {
        if (is_symbol(w, first)) lisp_lsp_use(e, first, LISP_SCOPE_BLOCK, scope, false, false);
        walk_args(w, form, 2, scope);
        return true;
    }
    if (sv_eq_cstr(op, "TAGBODY")) {
        int inner = new_scope(w, scope, form);
        lisp_lsp_walk_tagbody(local, form, 1, inner);
        return true;
    }
    if (sv_eq_cstr(op, "GO")) {
        if (is_symbol(w, first)) lisp_lsp_use(e, first, LISP_SCOPE_TAG, scope, false, false);
        return true;
    }
    if (sv_eq_cstr(op, "DO") || sv_eq_cstr(op, "DO*")) {
        lisp_lsp_walk_do(local, form, scope, sv_eq_cstr(op, "DO*"));
        return true;
    }
    if (sv_eq_cstr(op, "DOLIST") || sv_eq_cstr(op, "DOTIMES") || sv_eq_cstr(op, "DO-SYMBOLS") ||
        sv_eq_cstr(op, "DO-EXTERNAL-SYMBOLS") || sv_eq_cstr(op, "DO-ALL-SYMBOLS")) {
        int inner = new_scope(w, scope, form);
        if (is_list(w, first)) {
            walk(w, kid(w, first, 1), scope);
            int variable = kid(w, first, 0);
            if (is_symbol(w, variable)) {
                Str origin = lower(op);
                bind(w, variable, inner, LISP_FORM_LOOP_VAR, str_view(&origin), false);
                str_free(&origin);
            }
            walk_args(w, first, 2, inner);
        }
        body(w, form, 2, inner, false, true);
        return true;
    }
    if (sv_eq_cstr(op, "COND")) {
        for (size_t i = 1; i < n; ++i) {
            int clause = k[i];
            if (lisp_lsp_walk_feature_clause(e, clause, scope)) continue;
            if (is_list(w, clause)) walk_args(w, clause, 0, scope);
            else walk(w, clause, scope);
        }
        return true;
    }
    if (sv_eq_cstr(op, "CASE") || sv_eq_cstr(op, "ECASE") || sv_eq_cstr(op, "CCASE") ||
        sv_eq_cstr(op, "TYPECASE") || sv_eq_cstr(op, "ETYPECASE") || sv_eq_cstr(op, "CTYPECASE")) {
        walk(w, first, scope);
        bool types = sv_ends_with(op, SV_LIT("TYPECASE"));
        for (size_t i = 2; i < n; ++i) {
            int clause = k[i];
            if (lisp_lsp_walk_feature_clause(e, clause, scope) || !is_list(w, clause)) continue;
            int key = kid(w, clause, 0);
            if (key < 0) continue;
            if (!types) check_case_key(w, key);
            lisp_lsp_walk_data(e, key);
            walk_args(w, clause, 1, scope);
        }
        return true;
    }
    if (sv_eq_cstr(op, "HANDLER-CASE")) {
        walk(w, first, scope);
        for (size_t i = 2; i < n; ++i) {
            int clause = k[i];
            if (lisp_lsp_walk_feature_clause(e, clause, scope) || !is_list(w, clause)) continue;
            int type = kid(w, clause, 0);
            if (type < 0) continue;
            const LispReaderNode *designator = at(w, type);
            if (keyword(designator) && sv_eq_cstr(str_view(&designator->name), "NO-ERROR")) {
                lambda(w, clause, 1, 2, scope, SV_LIT("handler-case :no-error clause"), LISP_LAMBDA_ORDINARY, -1);
                continue;
            }
            lisp_lsp_walk_data(e, type);
            int inner = new_scope(w, scope, clause);
            const LispReaderNode *vars = at(w, kid(w, clause, 1));
            if (vars->kind == LISP_READER_LIST) {
                for (size_t j = 0; j < vars->kids.len; ++j) {
                    int variable = vars->kids.items[j];
                    if (is_symbol(w, variable))
                        bind(w, variable, inner, LISP_FORM_LEXICAL, SV_LIT("handler-case clause"), true);
                }
            }
            body(w, clause, 2, inner, false, false);
        }
        return true;
    }
    if (sv_eq_cstr(op, "HANDLER-BIND") || sv_eq_cstr(op, "RESTART-BIND")) {
        const LispReaderNode *bindings = at(w, first);
        if (bindings->kind == LISP_READER_LIST) {
            for (size_t i = 0; i < bindings->kids.len; ++i) {
                int binding = bindings->kids.items[i];
                if (!is_list(w, binding)) continue;
                lisp_lsp_walk_data(e, kid(w, binding, 0));
                walk_args(w, binding, 1, scope);
            }
        }
        walk_args(w, form, 2, scope);
        return true;
    }
    if (sv_eq_cstr(op, "RESTART-CASE")) {
        walk(w, first, scope);
        for (size_t i = 2; i < n; ++i) {
            int clause = k[i];
            if (lisp_lsp_walk_feature_clause(e, clause, scope) || !is_list(w, clause)) continue;
            const LispReaderNode *entry = at(w, clause);
            if (entry->kids.len < 2) continue;
            int inner = new_scope(w, scope, clause);
            lisp_lsp_bind_lambda_list(local, kid(w, clause, 1), inner, LISP_LAMBDA_ORDINARY,
                                      SV_LIT("restart parameter"), conditional(w));
            size_t start = 2;
            while (start + 1 < entry->kids.len && keyword(at(w, entry->kids.items[start]))) {
                lisp_lsp_walk_functionish(e, entry->kids.items[start + 1], scope);
                start += 2;
            }
            body(w, clause, start, inner, false, false);
        }
        return true;
    }
    if (sv_eq_cstr(op, "DESTRUCTURING-BIND")) {
        walk(w, second, scope);
        int inner = new_scope(w, scope, form);
        lisp_lsp_bind_lambda_list(local, first, inner, LISP_LAMBDA_MACRO, SV_LIT("destructuring-bind"), conditional(w));
        body(w, form, 3, inner, false, false);
        return true;
    }
    if (sv_eq_cstr(op, "MULTIPLE-VALUE-BIND")) {
        walk(w, second, scope);
        int inner = new_scope(w, scope, form);
        StrMap seen;
        strmap_init(&seen, 1);
        const LispReaderNode *vars = at(w, first);
        if (vars->kind == LISP_READER_LIST) {
            for (size_t i = 0; i < vars->kids.len; ++i) {
                int variable = vars->kids.items[i];
                if (!is_symbol(w, variable)) continue;
                duplicate_binding(w, variable, &seen);
                bind(w, variable, inner, LISP_FORM_LEXICAL, SV_LIT("multiple-value-bind"), true);
            }
        }
        strmap_free(&seen);
        body(w, form, 3, inner, false, false);
        return true;
    }
    if (sv_eq_cstr(op, "WITH-SLOTS") || sv_eq_cstr(op, "WITH-ACCESSORS")) {
        walk(w, second, scope);
        int inner = new_scope(w, scope, form);
        const LispReaderNode *vars = at(w, first);
        bool accessor = sv_eq_cstr(op, "WITH-ACCESSORS");
        StrView origin = accessor ? SV_LIT("with-accessors") : SV_LIT("with-slots");
        if (vars->kind == LISP_READER_LIST) {
            for (size_t i = 0; i < vars->kids.len; ++i) {
                int var = vars->kids.items[i];
                if (is_symbol(w, var)) {
                    bind(w, var, inner, LISP_FORM_SYMBOL_MACRO, origin, false);
                } else if (is_list(w, var) && is_symbol(w, kid(w, var, 0))) {
                    bind(w, kid(w, var, 0), inner, LISP_FORM_SYMBOL_MACRO, origin, false);
                    int slot = kid(w, var, 1);
                    if (accessor && is_symbol(w, slot)) lisp_lsp_use(e, slot, LISP_SCOPE_FUNC, scope, false, false);
                    else lisp_lsp_walk_data(e, slot);
                }
            }
        }
        body(w, form, 3, inner, false, false);
        return true;
    }
    bool iterator = sv_eq_cstr(op, "WITH-HASH-TABLE-ITERATOR") || sv_eq_cstr(op, "WITH-PACKAGE-ITERATOR");
    bool pprint = sv_eq_cstr(op, "PPRINT-LOGICAL-BLOCK");
    if (iterator || pprint || sv_eq_cstr(op, "WITH-OPEN-FILE") || sv_eq_cstr(op, "WITH-OPEN-STREAM") ||
        sv_eq_cstr(op, "WITH-INPUT-FROM-STRING") || sv_eq_cstr(op, "WITH-OUTPUT-TO-STRING")) {
        int inner = new_scope(w, scope, form);
        if (is_list(w, first)) {
            walk_args(w, first, 1, scope);
            int variable = kid(w, first, 0);
            if (is_symbol(w, variable)) {
                // The pprint stream symbol names the outer stream as well as its local binding.
                if (pprint) walk(w, variable, scope);
                if (!sv_eq_cstr(cl_name(at(w, variable)), "NIL")) {
                    Str origin = lower(op);
                    bind(w, variable, inner, iterator ? LISP_FORM_ITERATOR_MACRO : LISP_FORM_LEXICAL,
                         str_view(&origin), false);
                    str_free(&origin);
                }
            }
        }
        body(w, form, 2, inner, false, false);
        return true;
    }
    bool compilation = sv_eq_cstr(op, "WITH-COMPILATION-UNIT"), simple_restart = sv_eq_cstr(op, "WITH-SIMPLE-RESTART");
    if (compilation || simple_restart || sv_eq_cstr(op, "PRINT-UNREADABLE-OBJECT") ||
        sv_eq_cstr(op, "WITH-CONDITION-RESTARTS")) {
        if (is_list(w, first)) walk_args(w, first, simple_restart ? 1 : 0, scope);
        lisp_lsp_walk_body(local, form, 2, scope, false, false, compilation);
        return true;
    }
    if (sv_eq_cstr(op, "ASSERT")) {
        walk(w, first, scope);
        const LispReaderNode *places_list = at(w, second);
        if (places_list->kind == LISP_READER_LIST) {
            for (size_t i = 0; i < places_list->kids.len; ++i)
                lisp_lsp_walk_place(e, places_list->kids.items[i], scope, true);
        }
        walk_args(w, form, 3, scope);
        return true;
    }
    if (sv_eq_cstr(op, "CHECK-TYPE")) {
        walk(w, first, scope);
        lisp_lsp_walk_data(e, second);
        walk_args(w, form, 3, scope);
        return true;
    }
    if (sv_eq_cstr(op, "THE") || sv_eq_cstr(op, "EVAL-WHEN")) {
        lisp_lsp_walk_data(e, first);
        walk_args(w, form, 2, scope);
        return true;
    }
    if (sv_eq_cstr(op, "LOCALLY")) {
        body(w, form, 1, new_scope(w, scope, form), false, false);
        return true;
    }
    if (sv_eq_cstr(op, "LOOP")) {
        lisp_lsp_walk_loop(local, form, scope);
        return true;
    }
    if (sv_eq_cstr(op, "SET")) {
        walk_args(w, form, 1, scope);
        return true;
    }
    bool readtable = sv_eq_cstr(op, "SET-MACRO-CHARACTER") || sv_eq_cstr(op, "SET-DISPATCH-MACRO-CHARACTER");
    if (readtable || sv_eq_cstr(op, "EVAL") || sv_eq_cstr(op, "LOAD") || sv_eq_cstr(op, "COMPILE") ||
        sv_eq_cstr(op, "USE-PACKAGE") || sv_eq_cstr(op, "IMPORT") || sv_eq_cstr(op, "SHADOWING-IMPORT")) {
        *e->dynamic_definitions = true;
        if (readtable) *w->custom_readtable = true;
    }
    return false;
}

static void walk_macro_args(const LispFormWalk *w, int form, int scope) {
    lisp_lsp_sweep_macro_args(w->expression, form, 1, scope);
    walk_unchecked_args(w, form, 1, scope);
}

static void capture_macro(const LispFormWalk *w, const LispReaderNode *form, StrView name) {
    if (sv_starts_with(name, SV_LIT("WITH-")) || sv_starts_with(name, SV_LIT("DO-")))
        array_push(&w->expression->local->index->capturing_calls, form->range);
}

void lisp_lsp_walk_form(const LispFormWalk *w, int form, int scope) {
    const LispExpressionWalk *e = w->expression;
    const LispReaderNode *node = at(w, form);
    int head = kid(w, form, 0);
    if (head < 0) return;
    const LispReaderNode *h = at(w, head);
    if (h->kind == LISP_READER_LIST) {
        if (sv_eq_cstr(cl_name(at(w, kid(w, head, 0))), "LAMBDA")) {
            lambda(w, head, 1, 2, scope, SV_LIT("lambda"), LISP_LAMBDA_ORDINARY, -1);
            walk_args(w, form, 1, scope);
        } else {
            // A macro may treat lists in operator position as data.
            walk_unchecked_args(w, form, 0, scope);
        }
        return;
    }
    if (h->kind == LISP_READER_FEATURE) {
        walk_unchecked_args(w, form, 0, scope);
        return;
    }
    if (h->kind != LISP_READER_SYMBOL || keyword(h)) {
        walk_args(w, form, 1, scope);
        return;
    }
    StrView op = str_view(&h->name);
    if (!cl_package(str_view(&h->package))) {
        lisp_lsp_use(e, head, LISP_SCOPE_FUNC, scope, false, true);
        capture_macro(w, node, op);
        walk_macro_args(w, form, scope);
        return;
    }
    LispScopeIndex *index = e->local->index;
    if (!checked(w)) {
        int var = lisp_scope_lookup(index, context(w), e->binding_at, op, LISP_SCOPE_VAR, scope, true);
        if (var >= 0) lisp_scope_count_use(index, var, false, false);
    }
    if (sv_eq_cstr(op, "DECLARE")) {
        walk_special(w, form, op, scope);
        return;
    }
    int local = lisp_scope_lookup(index, context(w), e->binding_at, op, LISP_SCOPE_FUNC, scope, true);
    if (local >= 0 && e->binding_at(context(w), local).scope != 0) {
        lisp_lsp_use(e, head, LISP_SCOPE_FUNC, scope, false, true);
        if (w->is_macro(context(w), local)) walk_macro_args(w, form, scope);
        else {
            w->check_binding_call(context(w), form, local, op, false);
            walk_args(w, form, 1, scope);
        }
        return;
    }
    const LispClDecl *cl = lisp_lsp_find_cl(str_cstr(&h->name));
    if (lisp_lsp_cl_is_operator(cl) && !h->uninterned) {
        lisp_lsp_use(e, head, LISP_SCOPE_FUNC, scope, false, true);
        if (checked(w) && !conditional(w)) lisp_lsp_check_cl_call(e->local->tree, form, cl, op, w->diagnose, context(w));
        if (!walk_special(w, form, op, scope)) walk_args(w, form, 1, scope);
        return;
    }
    int occurrence = lisp_lsp_use(e, head, LISP_SCOPE_FUNC, scope, false, true);
    int global = index->occurrences.items[occurrence].binding;
    if (global >= 0) {
        w->check_binding_call(context(w), form, global, op, true);
        if (w->is_macro(context(w), global)) walk_macro_args(w, form, scope);
        else walk_args(w, form, 1, scope);
        return;
    }
    lisp_lsp_note_unknown_operator(e, occurrence);
    if (checked(w) && !conditional(w) && is_dynamic_definer(op)) *e->dynamic_definitions = true;
    capture_macro(w, node, op);
    walk_macro_args(w, form, scope);
}
