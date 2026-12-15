#include "python_lsp_diagnostics.h"

#include "python_lsp_flow.h"
#include "python_lsp_vocab.h"
#include "base/map.h"
#include "base/sort.h"

#include <string.h>

typedef struct {
    PythonLspSource source;
    PythonTreeDiagnostics out;
    const PyNode *func, *class;
    int loop_depth, func_depth;
    bool in_finally, in_expected_failure;
} Walker;

static void walk_statement(Walker *walker, const PyNode *node);
static void walk_expression(Walker *walker, const PyNode *node);
static void walk_function(Walker *walker, const PyNode *node);
static void check_self_parameter(Walker *walker, const PyNode *node);
static void check_comparison(Walker *walker, const PyNode *node);
static void check_no_effect(Walker *walker, const PyNode *node);
static void check_duplicate_keys(Walker *walker, const PyNode *node);

static void walk_expression_list(Walker *walker, const PyNodeArray *nodes) {
    for (size_t i = 0; i < nodes->len; ++i) walk_expression(walker, nodes->items[i]);
}

static void report_at_owned(Walker *walker, PyPos start, int end_col, PythonTreeSeverity severity,
                            const char *code, Str message) {
    PythonTreeDiagnostic item = {
        start.line, start.col, end_col > start.col ? end_col : start.col + 1, severity, code, message,
    };
    array_push(&walker->out, item);
}

static void report_node_owned(Walker *walker, const PyNode *node, PythonTreeSeverity severity, const char *code,
                              Str message) {
    int end_col = node->start.line == node->end.line ? node->end.col : node->start.col + 1;
    report_at_owned(walker, node->start, end_col, severity, code, message);
}

static void report(Walker *walker, const PyNode *node, PythonTreeSeverity severity, const char *code,
                   const char *message) {
    report_node_owned(walker, node, severity, code, str_from_cstr(message));
}

static void report_duplicate_parameter(Walker *walker, const PyNode *param) {
    report_at_owned(walker, param->name_pos, param->name_pos.col + (int)param->name.len, PY_DIAG_ERROR,
                    "duplicate-param", str_printf("Duplicate parameter '%s'", str_cstr(&param->name)));
}

static bool contains(const StrList *seen, StrView text) {
    for (size_t i = 0; i < seen->len; ++i) {
        if (sv_eq(str_view(&seen->items[i]), text)) return true;
    }
    return false;
}

static bool insert_unique(StrList *seen, StrView text) {
    if (contains(seen, text)) return false;
    strlist_push(seen, text);
    return true;
}

static bool expects_failure_text(StrView text) {
    return sv_find(text, SV_LIT("raises"), 0) != SV_NPOS || sv_find(text, SV_LIT("warns"), 0) != SV_NPOS ||
           sv_find(text, SV_LIT("Raises"), 0) != SV_NPOS || sv_find(text, SV_LIT("Warns"), 0) != SV_NPOS ||
           sv_find(text, SV_LIT("deprecated_call"), 0) != SV_NPOS;
}

static StrView key_text(const PyNode *key) {
    return str_view(key->kind == PY_NODE_STR ? &key->str_value : &key->name);
}

/** @brief Walks a suite, reporting unreachable code and recursing into each statement. */
static void walk_suite(Walker *walker, const PyNodeArray *body) {
    bool dead = false;
    for (size_t i = 0; i < body->len; ++i) {
        const PyNode *stmt = body->items[i];
        if (dead) {
            report(walker, stmt, PY_DIAG_HINT, "unreachable",
                   "Unreachable: the statement above always leaves this block");
            dead = false; // one report per suite is the useful amount
        }
        walk_statement(walker, stmt);
        if (python_lsp_is_terminator(stmt)) dead = true;
    }
}

/** @brief Walks one statement and everything under it. */
static void walk_statement(Walker *walker, const PyNode *n) {
    switch (n->kind) {
        case PY_NODE_FUNCTION_DEF:
            walk_function(walker, n);
            return;
        case PY_NODE_CLASS_DEF: {
            walk_expression_list(walker, &n->decorators);
            walk_expression_list(walker, &n->kids);
            const PyNode *outer_class = walker->class;
            const PyNode *outer_func = walker->func;
            const int outer_loops = walker->loop_depth;
            walker->class = n;
            walker->func = NULL;
            walker->loop_depth = 0;
            walk_suite(walker, &n->body);
            walker->class = outer_class;
            walker->func = outer_func;
            walker->loop_depth = outer_loops;
            return;
        }
        case PY_NODE_RETURN: {
            if (walker->func_depth == 0) {
                report(walker, n, PY_DIAG_ERROR, "return-outside-function", "'return' outside a function");
            } else if (walker->in_finally) {
                report(walker, n, PY_DIAG_WARNING, "return-in-finally",
                       "'return' in a 'finally' block swallows any exception still in flight");
            } else if (walker->func != NULL && sv_eq_cstr(str_view(&walker->func->name), "__init__") &&
                       n->kids.len && n->kids.items[0]->kind != PY_NODE_CONSTANT) {
                report(walker, n, PY_DIAG_WARNING, "init-returns-value",
                       "__init__ must return None; return the value from a classmethod or __new__ instead");
            }
            break;
        }
        case PY_NODE_BREAK:
        case PY_NODE_CONTINUE:
            if (walker->loop_depth == 0) {
                report(walker, n, PY_DIAG_ERROR, "outside-loop",
                       n->kind == PY_NODE_BREAK ? "'break' outside a loop" : "'continue' outside a loop");
            }
            break;
        case PY_NODE_NONLOCAL:
            if (walker->func_depth == 0) {
                report(walker, n, PY_DIAG_ERROR, "nonlocal-at-module",
                       "'nonlocal' is only meaningful inside a nested function");
            }
            break;
        case PY_NODE_FOR:
        case PY_NODE_WHILE: {
            walk_expression_list(walker, &n->kids);
            walk_expression_list(walker, &n->targets);
            walker->loop_depth++;
            walk_suite(walker, &n->body);
            walker->loop_depth--;
            walk_suite(walker, &n->orelse);
            return;
        }
        case PY_NODE_TRY: {
            walk_suite(walker, &n->body);
            StrList seen = {0};
            for (size_t i_h = 0; i_h < n->handlers.len; ++i_h) {
                const PyNode *h = n->handlers.items[i_h];
                if (!h->kids.len) {
                    report(walker, h, PY_DIAG_WARNING, "bare-except",
                           "Bare 'except:' also catches KeyboardInterrupt and SystemExit; "
                           "use 'except Exception:'");
                } else {
                    Str text = python_lsp_node_text(walker->source, h->kids.items[0]);
                    if (contains(&seen, str_view(&text))) {
                        report_node_owned(
                            walker, h, PY_DIAG_WARNING, "duplicate-except",
                            str_printf("'%s' is already handled by an earlier 'except' clause", str_cstr(&text)));
                    }
                    array_push(&seen, text);
                    walk_expression_list(walker, &h->kids);
                }
                walk_suite(walker, &h->body);
            }
            strlist_free(&seen);
            walk_suite(walker, &n->orelse);
            const bool outer_finally = walker->in_finally;
            walker->in_finally = true;
            walk_suite(walker, &n->finalbody);
            walker->in_finally = outer_finally;
            return;
        }
        case PY_NODE_ASSERT: {
            if (n->kids.len && n->kids.items[0]->kind == PY_NODE_TUPLE && n->kids.items[0]->kids.len) {
                report(walker, n, PY_DIAG_WARNING, "assert-tuple",
                       "Asserting a non-empty tuple is always true; drop the parentheses or use a comma");
            }
            break;
        }
        case PY_NODE_RAISE: {
            if (n->kids.len && n->kids.items[0]->kind == PY_NODE_NAME &&
                sv_eq_cstr(str_view(&n->kids.items[0]->name), "NotImplemented")) {
                report(walker, n->kids.items[0], PY_DIAG_WARNING, "raise-not-implemented",
                       "NotImplemented is a return value, not an exception; raise NotImplementedError");
            }
            break;
        }
        case PY_NODE_EXPR_STMT: {
            if (n->kids.len && !walker->in_expected_failure) check_no_effect(walker, n->kids.items[0]);
            break;
        }
        case PY_NODE_WITH: {
            // `with pytest.raises(TypeError): arr + ts` is a whole
            // test idiom built on an expression statement whose
            // *only* job is to blow up, so the no-effect check has to
            // recognize it rather than call every such test a bug.
            bool expects_failure = walker->in_expected_failure;
            for (size_t i_item = 0; i_item < n->kids.len; ++i_item) {
                const PyNode *item = n->kids.items[i_item];
                Str text = python_lsp_node_text(walker->source, item->kids.len ? item->kids.items[0] : NULL);
                expects_failure = expects_failure || expects_failure_text(str_view(&text));
                str_free(&text);
                walk_expression_list(walker, &item->kids);
                walk_expression_list(walker, &item->targets);
            }
            const bool outer = walker->in_expected_failure;
            walker->in_expected_failure = expects_failure;
            walk_suite(walker, &n->body);
            walker->in_expected_failure = outer;
            return;
        }
        default:
            break;
    }
    const PyNodeArray *groups[] = {&n->kids, &n->targets, &n->decorators};
    for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); ++i) {
        walk_expression_list(walker, groups[i]);
    }
    walk_suite(walker, &n->body);
    walk_suite(walker, &n->orelse);
    walk_suite(walker, &n->finalbody);
    for (size_t i_h = 0; i_h < n->handlers.len; ++i_h) {
        const PyNode *h = n->handlers.items[i_h];
        walk_suite(walker, &h->body);
    }
}

/** @brief Checks a `def`: its parameters, its `self`, and its body. */
static void walk_function(Walker *walker, const PyNode *n) {
    walk_expression_list(walker, &n->decorators);
    StrList seen = {0};
    for (size_t i_p = 0; i_p < n->params.len; ++i_p) {
        const PyNode *p = n->params.items[i_p];
        if (p->name.len && !insert_unique(&seen, str_view(&p->name))) {
            report_duplicate_parameter(walker, p);
        }
        if (p->kids.len > 1 && python_lsp_mutable_default(p->kids.items[1])) {
            report(walker, p->kids.items[1], PY_DIAG_WARNING, "mutable-default",
                   "A mutable default is created once and shared by every call; use None and build it in "
                   "the body");
        }
        walk_expression_list(walker, &p->kids);
    }
    strlist_free(&seen);
    check_self_parameter(walker, n);
    const PyNode *outer_func = walker->func;
    const PyNode *outer_class = walker->class;
    const int outer_loops = walker->loop_depth;
    walker->func = n;
    walker->class = NULL;
    walker->loop_depth = 0;
    walker->func_depth++;
    walk_suite(walker, &n->body);
    walker->func_depth--;
    walker->loop_depth = outer_loops;
    walker->class = outer_class;
    walker->func = outer_func;
}

/** @brief Reports a method whose first parameter is not the instance (or the class, for a classmethod). */
static void check_self_parameter(Walker *walker, const PyNode *fn) {
    if (walker->class == NULL || walker->func != NULL) return; // not a method
    bool is_static = false;
    bool is_class_method = false;
    for (size_t i_d = 0; i_d < fn->decorators.len; ++i_d) {
        const PyNode *d = fn->decorators.items[i_d];
        Str text = python_lsp_decorator_text(walker->source, d);
        if (sv_eq_cstr(str_view(&text), "staticmethod")) is_static = true;
        if (sv_eq_cstr(str_view(&text), "classmethod")) is_class_method = true;
        str_free(&text);
    }
    if (is_static) return;
    // A metaclass's methods take `cls`, and so does __new__ and
    // __init_subclass__/__class_getitem__ (implicit classmethods).
    if (sv_eq_cstr(str_view(&fn->name), "__new__") || sv_eq_cstr(str_view(&fn->name), "__init_subclass__") ||
        sv_eq_cstr(str_view(&fn->name), "__class_getitem__"))
        return;
    if (!fn->params.len) {
        report_at_owned(walker, fn->name_pos, fn->name_pos.col + (int)fn->name.len, PY_DIAG_WARNING, "no-self",
                        str_printf("Method '%s' takes no 'self' parameter; add one or mark it @staticmethod",
                                   str_cstr(&fn->name)));
        return;
    }
    const PyNode *param = fn->params.items[0];
    StrView first = str_view(&param->name);
    if (!first.len || param->str_value.len) return;
    const char *want = is_class_method ? "cls" : "self";
    if (sv_eq_cstr(first, want) || sv_eq_cstr(first, is_class_method ? "_cls" : "_self") ||
        sv_eq_cstr(first, "mcs") || sv_eq_cstr(first, "mcls") || sv_eq_cstr(first, "metacls"))
        return;
    if (!is_class_method && sv_eq_cstr(first, "cls")) return;
    report_at_owned(walker, param->name_pos, param->name_pos.col + (int)first.len, PY_DIAG_HINT, "self-name",
                    str_printf("By convention the first parameter of a %s is called '%s'",
                               is_class_method ? "classmethod" : "method", want));
}

/** @brief Reports an expression statement that computes something and throws it away. */
static void check_no_effect(Walker *walker, const PyNode *e) {
    switch (e->kind) {
        case PY_NODE_COMPARE:
            report(walker, e, PY_DIAG_WARNING, "no-effect",
                   "This comparison's result is discarded; did you mean '=' instead of '=='?");
            return;
        case PY_NODE_NAME:
        case PY_NODE_NUMBER:
        case PY_NODE_BIN_OP:
        case PY_NODE_BOOL_OP:
        case PY_NODE_UNARY_OP:
        case PY_NODE_LIST:
        case PY_NODE_DICT:
        case PY_NODE_SET:
            report(walker, e, PY_DIAG_HINT, "no-effect", "This expression's result is discarded");
            return;
        default:
            return; // a call, an await, a yield, `...`, a docstring: all have a point
    }
}

/** @brief Walks an expression, reporting the checks that are about expressions. */
static void walk_expression(Walker *walker, const PyNode *n) {
    if (n == NULL) return;
    switch (n->kind) {
        case PY_NODE_COMPARE:
            check_comparison(walker, n);
            break;
        case PY_NODE_F_STRING:
            if (!n->kids.len) {
                report(walker, n, PY_DIAG_HINT, "f-string-without-placeholders",
                       "This f-string has no '{...}' placeholders");
            }
            break;
        case PY_NODE_DICT:
            check_duplicate_keys(walker, n);
            break;
        case PY_NODE_LAMBDA: {
            StrList seen = {0};
            for (size_t i_p = 0; i_p < n->params.len; ++i_p) {
                const PyNode *p = n->params.items[i_p];
                if (p->name.len && !insert_unique(&seen, str_view(&p->name))) {
                    report_duplicate_parameter(walker, p);
                }
            }
            strlist_free(&seen);
            break;
        }
        case PY_NODE_AWAIT:
            if (walker->func == NULL || !walker->func->is_async) {
                report(walker, n, PY_DIAG_ERROR, "await-outside-async",
                       "'await' is only allowed inside an 'async def'");
            }
            break;
        case PY_NODE_YIELD:
        case PY_NODE_YIELD_FROM:
            if (walker->func_depth == 0) {
                report(walker, n, PY_DIAG_ERROR, "yield-outside-function", "'yield' outside a function");
            }
            break;
        default:
            break;
    }
    const PyNodeArray *groups[] = {&n->kids, &n->targets, &n->params};
    for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); ++i) {
        walk_expression_list(walker, groups[i]);
    }
    walk_suite(walker, &n->body);
}

/** @brief Reports identity tests against literals and equality tests against singletons. */
static void check_comparison(Walker *walker, const PyNode *n) {
    StrView remaining = str_view(&n->name);
    for (size_t i = 0; remaining.len && i + 1 < n->kids.len; ++i) {
        StrView op;
        sv_split_next(&remaining, ' ', &op);
        if ((sv_eq_cstr(op, "not") || sv_eq_cstr(op, "is")) && remaining.len) {
            StrView next;
            sv_split_next(&remaining, ' ', &next);
            op.len += 1 + next.len;
        }
        const PyNode *left = n->kids.items[i];
        const PyNode *right = n->kids.items[i + 1];
        if (sv_eq_cstr(op, "is") || sv_eq_cstr(op, "is not")) {
            const PyNode *literal =
                python_lsp_identity_unsafe(right) ? right : (python_lsp_identity_unsafe(left) ? left : NULL);
            if (literal != NULL) {
                report_node_owned(
                    walker, literal, PY_DIAG_WARNING, "is-literal",
                    str_printf("'%s' compares identity, which is not guaranteed for literals; use '%s'",
                               sv_eq_cstr(op, "is") ? "is" : "is not", sv_eq_cstr(op, "is") ? "==" : "!="));
            }
            continue;
        }
        if (!sv_eq_cstr(op, "==") && !sv_eq_cstr(op, "!=")) continue;
        const PyNode *singleton = NULL;
        if (right->kind == PY_NODE_CONSTANT) singleton = right;
        if (left->kind == PY_NODE_CONSTANT) singleton = left;
        if (singleton != NULL && !sv_eq_cstr(str_view(&singleton->name), "...")) {
            report_node_owned(walker, singleton, PY_DIAG_HINT, "compare-to-singleton",
                              str_printf("Compare to %s with '%s'", str_cstr(&singleton->name),
                                         sv_eq_cstr(op, "==") ? "is" : "is not"));
            continue;
        }
        const bool type_call = left->kind == PY_NODE_CALL && left->kids.len &&
                               left->kids.items[0]->kind == PY_NODE_NAME &&
                               sv_eq_cstr(str_view(&left->kids.items[0]->name), "type");
        if (type_call) {
            report(walker, left, PY_DIAG_HINT, "type-comparison",
                   "Comparing type() results ignores subclasses; use isinstance()");
        }
    }
}

/** @brief Reports a dict literal that gives the same constant key twice. */
static void check_duplicate_keys(Walker *walker, const PyNode *n) {
    for (size_t i = 0; i + 1 < n->kids.len; i += 2) {
        const PyNode *key = n->kids.items[i];
        if (key->kind != PY_NODE_STR && key->kind != PY_NODE_NUMBER) continue;
        StrView text = key_text(key);
        for (size_t j = 0; j < i; j += 2) {
            const PyNode *previous = n->kids.items[j];
            if (previous->kind != key->kind || !sv_eq(key_text(previous), text)) continue;
            report(walker, key, PY_DIAG_WARNING, "duplicate-key",
                   "Duplicate key in this dict literal; the later value wins");
            break;
        }
    }
}

PythonTreeDiagnostics python_lsp_tree_diagnostics(PythonLspSource source, const PyNode *module) {
    Walker walker = {.source = source};
    walk_suite(&walker, &module->body);
    return walker.out;
}

void python_lsp_tree_diagnostics_free(PythonTreeDiagnostics *diagnostics) {
    for (size_t i = 0; i < diagnostics->len; ++i) str_free(&diagnostics->items[i].message);
    array_free(diagnostics);
}

static void diagnostic(PythonTreeDiagnostics *out, PyPos pos, int end_col, PythonTreeSeverity severity,
                       const char *code, Str message) {
    PythonTreeDiagnostic entry = {pos.line, pos.col, end_col, severity, code, message};
    array_push(out, entry);
}

static bool implicit_name(StrView name) {
    static const char *const names[] = {
        "__all__", "__annotations__", "__build_class__", "__builtins__", "__class__", "__debug__",
        "__dict__", "__doc__", "__file__", "__import__", "__loader__", "__module__", "__name__",
        "__package__", "__path__", "__qualname__", "__slots__", "__spec__", "_",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (sv_eq_cstr(name, names[i])) return true;
    }
    return false;
}

static void undefined_names(PythonTreeDiagnostics *out, const PythonUses *reads) {
    for (size_t i = 0; i < reads->len; ++i) {
        const PythonUse *use = &reads->items[i];
        StrView name = str_view(&use->name);
        if (use->binding >= 0 || use->soft || python_lsp_is_builtin(name) || implicit_name(name)) continue;
        diagnostic(out, use->pos, use->end_col, PY_DIAG_ERROR, "undefined-name",
                   str_printf("'%s' is not defined in any enclosing scope", str_cstr(&use->name)));
    }
}

static void star_imports(PythonTreeDiagnostics *out, const PyNode *module) {
    for (size_t i = 0; i < module->body.len; ++i) {
        const PyNode *stmt = module->body.items[i];
        if (stmt->kind != PY_NODE_IMPORT_FROM) continue;
        bool star = false;
        for (size_t j = 0; j < stmt->kids.len; ++j) {
            if (sv_eq_cstr(str_view(&stmt->kids.items[j]->name), "*")) star = true;
        }
        if (!star) continue;
        int end_col = stmt->end.line == stmt->start.line ? stmt->end.col : stmt->start.col + 4;
        diagnostic(out, stmt->start, end_col, PY_DIAG_INFORMATION, "star-import",
                   str_printf("'from %s import *' hides what this module defines; "
                              "undefined-name checking is off for this file", str_cstr(&stmt->name)));
    }
}

static bool is_import(PythonBindKind kind) {
    return kind == PY_BIND_IMPORT || kind == PY_BIND_IMPORT_FROM;
}

static void binding_diagnostics(PythonTreeDiagnostics *out, const PythonLspAnalysis *analysis, bool package_init) {
    const PythonBindings *bindings = &analysis->bindings.bound;
    for (size_t i = 0; i < bindings->len; ++i) {
        const PythonBinding *binding = &bindings->items[i];
        const char *name = str_cstr(&binding->name);
        bool future = binding->node && binding->node->kind == PY_NODE_ALIAS &&
                      sv_starts_with(str_view(&binding->detail), SV_LIT("from __future__ "));
        if (is_import(binding->kind) && !binding->used && !package_init && !future) {
            diagnostic(out, binding->pos, binding->end_col, PY_DIAG_WARNING, "unused-import",
                       str_printf("'%s' is imported but never used", name));
        }
        PythonScopeKind owner = analysis->scopes.items[binding->scope].kind;
        bool local = owner == PY_SCOPE_FUNCTION || owner == PY_SCOPE_LAMBDA;
        bool public_name = binding->name.len && name[0] != '_';
        if (local && binding->kind == PY_BIND_VARIABLE && !binding->used && !binding->augmented &&
            !binding->annotation_only && !binding->unpacked && public_name) {
            diagnostic(out, binding->pos, binding->end_col, PY_DIAG_HINT, "unused-variable",
                       str_printf("Local variable '%s' is assigned but never used", name));
        }
        if (binding->name.len == 1 && (name[0] == 'l' || name[0] == 'I' || name[0] == 'O')) {
            diagnostic(out, binding->pos, binding->end_col, PY_DIAG_HINT, "ambiguous-name",
                       str_printf("'%s' is easy to misread as a digit; pick a longer name", name));
        }
        bool shadowable = binding->kind == PY_BIND_VARIABLE || binding->kind == PY_BIND_FUNCTION ||
                          binding->kind == PY_BIND_CLASS;
        if (shadowable && owner != PY_SCOPE_CLASS && public_name && python_lsp_is_builtin(str_view(&binding->name))) {
            diagnostic(out, binding->pos, binding->end_col, PY_DIAG_HINT, "shadow-builtin",
                       str_printf("'%s' shadows the builtin of the same name in this scope", name));
        }
    }
}

static bool has_redefinition_decorator(PythonLspSource source, const PyNode *node) {
    if (!node) return false;
    for (size_t i = 0; i < node->decorators.len; ++i) {
        Str decorator = python_lsp_decorator_text(source, node->decorators.items[i]);
        const char *text = str_cstr(&decorator);
        bool found = strstr(text, ".setter") || strstr(text, ".getter") || strstr(text, ".deleter") ||
                     strstr(text, ".register") || strstr(text, "overload");
        str_free(&decorator);
        if (found) return true;
    }
    return false;
}

static bool submodule_of(StrView child, StrView parent) {
    return child.len > parent.len && child.ptr[parent.len] == '.' && sv_starts_with(child, parent);
}

static bool related_imports(const PythonBinding *first, const PythonBinding *second) {
    if (first->kind != PY_BIND_IMPORT || second->kind != PY_BIND_IMPORT || !first->node || !second->node) return false;
    StrView a = str_view(&first->node->name), b = str_view(&second->node->name);
    return submodule_of(a, b) || submodule_of(b, a);
}

static bool pos_less(PyPos a, PyPos b) {
    return a.line < b.line || (a.line == b.line && a.col < b.col);
}

static bool read_between(const PythonBindingTable *table, const PythonBinding *prev, const PythonBinding *now) {
    for (size_t i = 0; i < table->reads.len; ++i) {
        const PythonUse *use = &table->reads.items[i];
        if (use->binding < 0 || !sv_eq(str_view(&use->name), str_view(&now->name))) continue;
        if (table->bound.items[use->binding].scope == now->scope &&
            !pos_less(use->pos, prev->pos) && pos_less(use->pos, now->pos)) return true;
    }
    return false;
}

static void redefinitions(PythonTreeDiagnostics *out, PythonLspSource source, const PythonLspAnalysis *analysis) {
    StrMap previous;
    strmap_init(&previous, sizeof(int));
    for (size_t i = 0; i < analysis->scopes.len; ++i) {
        const PythonScope *scope = &analysis->scopes.items[i];
        strmap_clear(&previous);
        for (size_t j = 0; j < scope->bindings.len; ++j) {
            int index = scope->bindings.items[j];
            const PythonBinding *now = &analysis->bindings.bound.items[index];
            bool added;
            int *slot = strmap_put(&previous, str_view(&now->name), &added);
            int previous_index = added ? -1 : *slot;
            *slot = index;
            if (previous_index < 0) continue;
            const PythonBinding *prev = &analysis->bindings.bound.items[previous_index];
            bool definitional = prev->kind == PY_BIND_FUNCTION || prev->kind == PY_BIND_CLASS ||
                                is_import(prev->kind);
            if (!definitional || prev->conditional || now->conditional ||
                has_redefinition_decorator(source, prev->node) || has_redefinition_decorator(source, now->node) ||
                related_imports(prev, now) || read_between(&analysis->bindings, prev, now)) continue;
            diagnostic(out, now->pos, now->end_col, PY_DIAG_WARNING, "redefinition",
                       str_printf("Redefinition of '%s' from line %d, which nothing used",
                                  str_cstr(&now->name), prev->pos.line + 1));
        }
    }
    strmap_free(&previous);
}

static int diagnostic_order(const void *a, const void *b, void *context) {
    (void)context;
    const PythonTreeDiagnostic *left = a, *right = b;
    if (left->line != right->line) return left->line < right->line ? -1 : 1;
    return (left->col_start > right->col_start) - (left->col_start < right->col_start);
}

static void sort_and_dedup(PythonTreeDiagnostics *out) {
    sort_stable(out->items, out->len, sizeof(*out->items), diagnostic_order, NULL);
    size_t kept = 0, group = 0;
    for (size_t i = 0; i < out->len; ++i) {
        PythonTreeDiagnostic *entry = &out->items[i];
        if (kept && diagnostic_order(entry, &out->items[kept - 1], NULL)) group = kept;
        bool duplicate = false;
        for (size_t j = group; j < kept; ++j) {
            if (strcmp(entry->code, out->items[j].code) == 0) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) str_free(&entry->message);
        else out->items[kept++] = *entry;
    }
    out->len = kept;
}

PythonTreeDiagnostics python_lsp_diagnostics(PythonLspSource source, const PythonParseResult *parse,
                                             const PythonLspAnalysis *analysis, StrView file_name, int max_line_length) {
    PythonTreeDiagnostics out = {0};
    for (size_t i = 0; i < parse->lex.errors.len; ++i) {
        const PythonLexError *error = &parse->lex.errors.items[i];
        int end_col = error->start.col + 1;
        if (error->end.line == error->start.line && error->end.col > end_col) end_col = error->end.col;
        diagnostic(&out, (PyPos){error->start.line, error->start.col}, end_col, PY_DIAG_ERROR, error->code,
                   str_from(str_view(&error->message)));
    }
    // An incomplete parse may omit bindings, so suppress checks that depend on them.
    bool scope_checks = parse->lex.errors.len == 0;
    if (scope_checks && !analysis->star_import && !analysis->dynamic_namespace) {
        undefined_names(&out, &analysis->bindings.reads);
    }
    if (analysis->star_import) star_imports(&out, parse->module);
    if (scope_checks) {
        binding_diagnostics(&out, analysis, sv_eq_cstr(file_name, "__init__.py"));
        redefinitions(&out, source, analysis);
    }

    PythonTreeDiagnostics tree = python_lsp_tree_diagnostics(source, parse->module);
    for (size_t i = 0; i < tree.len; ++i) array_push(&out, tree.items[i]);
    array_free(&tree);
    if (max_line_length > 0) {
        for (size_t i = 0; i < source.count; ++i) {
            int width = (int)source.lines[i].len;
            if (width <= max_line_length) continue;
            diagnostic(&out, (PyPos){(int)i, max_line_length}, width, PY_DIAG_HINT, "line-too-long",
                       str_printf("Line is %d characters, over the %d-column limit", width, max_line_length));
        }
    }
    sort_and_dedup(&out);
    return out;
}
