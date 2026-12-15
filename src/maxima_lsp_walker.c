#include "maxima_lsp_walker.h"

#include "maxima_lsp_vocab.h"

typedef struct Walker {
    const MxDocument *parse;
    MxLspIndex *index;
    int quote_depth;
} Walker;

#define DIAG(walker, range, severity, code, ...)                                                                       \
    mx_lsp_index_diagnostic((walker)->index, range, severity, SV_LIT(code), (const StrView[]){__VA_ARGS__},                    \
                            sizeof((const StrView[]){__VA_ARGS__}) / sizeof(StrView))

// --- The walker -------------------------------------------------------

// Functions that bind a variable over one of their arguments. The value
// is the index of the argument that names the variable -- `makelist(expr,
// i, 1, 10)` binds argument 1 (`i`) over argument 0 (`expr`).
typedef struct BinderSpec {
    const char *name;
    int var_arg;
    int body_arg;
} BinderSpec;
static const BinderSpec kBinders[] = {
    {"makelist", 1, 0}, {"create_list", 1, 0}, {"sum", 1, 0},         {"product", 1, 0},  {"lsum", 1, 0},
    {"nusum", 1, 0},    {"unsum", 1, 0},       {"sumcontract", 1, 0}, {"treillis", 1, 0}, {"genmatrix", 1, 0},
};

/** @brief Finds the binder spec for a call, or null. */
static const BinderSpec *find_binder(StrView name) {
    for (size_t i = 0; i < sizeof(kBinders) / sizeof(kBinders[0]); ++i) {
        if (sv_eq_cstr(name, kBinders[i].name)) return &kBinders[i];
    }
    return NULL;
}

// Calls that take an expression and do something other than evaluate it:
// translate it to another language, use it as a rewrite-rule template,
// print it. `f(x)` inside one of these is a piece of syntax, so the
// argument count Maxima would insist on at a real call does not apply --
// gentran's own demo file writes `gentran(while f(x) >= 0 do ...)` for an
// `f` defined with four parameters.
static const char *const kUnevaluatedArgFunctions[] = {
    "gentran",  "buildq", "quote",   "tellsimp", "tellsimpafter", "defrule",      "defmatch", "let",
    "letsimp",  "texput", "tex",     "grind",    "string",        "fundef",       "dispfun",  "disprule",
    "funmake",  "trace",  "untrace", "timer",    "untimer",       "dependencies", "romberg",  "quad_qags",
    "quad_qag", "plot2d", "plot3d",  "draw2d",   "draw3d",
};

/** @brief Reports whether a call leaves its arguments unevaluated. */
static bool takes_unevaluated_args(StrView name) {
    for (size_t i = 0; i < sizeof(kUnevaluatedArgFunctions) / sizeof(kUnevaluatedArgFunctions[0]); ++i) {
        if (sv_eq_cstr(name, kUnevaluatedArgFunctions[i])) return true;
    }
    return false;
}

// Calls that make the document's names unknowable from its own text: a
// package this server has no name list for, a file read at run time, a
// name built out of a string. `undefined`-style reporting switches off
// for a document that does any of them, which is r_lsp.h's own rule and
// for the same reason.
static const char *const kOpaqueFunctions[] = {
    "eval_string", "parse_string", "concat",   "sconcat",     "symbol",    "funmake",      "apply",
    "read",        "readonly",     "readline", "with_stdout", "translate", "compile_file",
};

/** @brief Reports whether a call makes the rest of the document's names unknowable. */
static bool is_opaque_call(StrView name) {
    for (size_t i = 0; i < sizeof(kOpaqueFunctions) / sizeof(kOpaqueFunctions[0]); ++i) {
        if (sv_eq_cstr(name, kOpaqueFunctions[i])) return true;
    }
    return false;
}

static int lookup_local(Walker *walker, StrView name, int scope);
static bool is_return_call(Walker *walker, int node);
static void walk_statement(Walker *walker, int node, int scope);
static void walk(Walker *walker, int node, int scope);
static void walk_binary(Walker *walker, int node, int scope);
static void walk_definition(Walker *walker, int node, int lhs, int rhs, int scope, bool macro);
static void walk_assignment(Walker *walker, int node, int lhs, int rhs, int scope);
static void walk_index(Walker *walker, int node, int scope, bool as_write);
static void mark_shadowed(Walker *walker, StrView name, int scope);
static void walk_call(Walker *walker, int node, int scope);
static void walk_block_like(Walker *walker, int node, int scope, bool lambda, bool reads_outer);
static void check_statement_value(Walker *walker, int node, bool is_last);
static void walk_binder_call(Walker *walker, int node, int scope, const BinderSpec *spec);
static void walk_do(Walker *walker, int node, int scope);

static const MxAstNode *at(Walker *walker, int node) {
    static const MxAstNode empty = {0};
    return node < 0 || (size_t)node >= walker->parse->nodes.len ? &empty : &walker->parse->nodes.items[node];
}

// `(x)` is `x`: Maxima's reader collapses a one-expression
// parenthesis away, so an assignment or a definition written
// `(f)(x) := ...` binds `f` like any other.
static int unwrap(Walker *walker, int node) {
    int current = node;
    while (at(walker, current)->kind == MX_READER_PAREN && at(walker, current)->kids.len == 1)
        current = at(walker, current)->kids.items[0];
    return current;
}

static int bind(Walker *walker, StrView name, MxLspBindKind kind, MxLexRange range, int scope) {
    return mx_lsp_bind(walker->index, name, kind, range, scope);
}

static int lookup(Walker *walker, StrView name, int scope) { return mx_lsp_lookup(walker->index, name, scope); }

static void use(Walker *walker, StrView name, MxLexRange range, int scope, bool is_write, bool is_call, int argc) {
    mx_lsp_use(walker->index,
               (MxLspOccurrence){name, range, -1, scope, argc, is_write, is_call, walker->quote_depth > 0});
}

// --- Statements ---------------------------------------------------

static void walk_statement(Walker *walker, int node, int scope) {
    const MxAstNode *n = at(walker, node);
    if (n->kind == MX_READER_LABEL) {
        // `name && expr` -- the tag names the statement, it is not a
        // use of anything.
        if (n->kids.len == 2) walk_statement(walker, n->kids.items[1], scope);
        return;
    }
    walk(walker, node, scope);
}

// --- Expressions --------------------------------------------------

static void walk(Walker *walker, int node, int scope) {
    if (node < 0) return;
    const MxAstNode *n = at(walker, node);
    switch (n->kind) {
        case MX_READER_IDENT:
            use(walker, n->text, n->range, scope, false, false, 0);
            return;
        case MX_READER_NUM:
        case MX_READER_STR:
        case MX_READER_LISP:
        case MX_READER_LISP_ESC:
        case MX_READER_ERROR:
            return;
        case MX_READER_QUOTE:
            // `'expr` is the expression as written, not as evaluated:
            // the names in it are symbols, and resolving them would
            // report every `'x` as a use of a variable that the
            // author deliberately did not want evaluated. `''expr`
            // is the opposite and is walked normally.
            if (sv_eq_cstr(n->text, "''") && n->kids.len != 0) walk(walker, n->kids.items[0], scope);
            return;
        case MX_READER_BINARY:
            walk_binary(walker, node, scope);
            return;
        case MX_READER_CALL:
            walk_call(walker, node, scope);
            return;
        case MX_READER_INDEX:
            walk_index(walker, node, scope, false);
            return;
        case MX_READER_DO:
            walk_do(walker, node, scope);
            return;
        case MX_READER_IF:
        case MX_READER_LIST:
        case MX_READER_SET:
        case MX_READER_PAREN:
        case MX_READER_UNARY:
        case MX_READER_POSTFIX:
        case MX_READER_LABEL:
        default:
            break;
    }
    for (size_t i = 0; i < n->kids.len; ++i) walk(walker, n->kids.items[i], scope);
    for (size_t i = 0; i < n->args.len; ++i) walk(walker, n->args.items[i].value, scope);
}

static void walk_binary(Walker *walker, int node, int scope) {
    const MxAstNode *n = at(walker, node);
    if (n->kids.len != 2) return;
    const int lhs = n->kids.items[0];
    const int rhs = n->kids.items[1];
    if (sv_eq_cstr(n->text, ":=") || sv_eq_cstr(n->text, "::=")) {
        walk_definition(walker, node, unwrap(walker, lhs), rhs, scope, sv_eq_cstr(n->text, "::="));
        return;
    }
    if (sv_eq_cstr(n->text, ":")) {
        walk_assignment(walker, node, unwrap(walker, lhs), rhs, scope);
        return;
    }
    // `a :: b` assigns to whatever `a` evaluates to, so `a` is read
    // rather than written -- the one assignment operator whose left
    // side is not a binding.
    walk(walker, lhs, scope);
    walk(walker, rhs, scope);
}

// `f(x) := body`, `f[i] := body`, `x := body`.
static void walk_definition(Walker *walker, int node, int lhs, int rhs, int scope, bool macro) {
    const MxAstNode *target = at(walker, lhs);
    if (target->kind == MX_READER_CALL || target->kind == MX_READER_INDEX) {
        const int name_node = target->kids.len == 0 ? -1 : target->kids.items[0];
        const MxAstNode *name = at(walker, name_node);
        const int body_scope = mx_lsp_new_scope(walker->index, scope);
        int arity = 0;
        int min_arity = 0;
        bool variadic = false;
        Str signature = STR_INIT;
        for (size_t i = 0; i < target->args.len; ++i) {
            const MxAstArg arg = target->args.items[i];
            const MxAstNode *param = at(walker, arg.value);
            StrView param_name = {0};
            bool has_default = false;
            if (param->kind == MX_READER_IDENT) {
                param_name = param->text;
            } else if (param->kind == MX_READER_LIST && param->kids.len == 1 &&
                       at(walker, param->kids.items[0])->kind == MX_READER_IDENT) {
                // `f([L]) := ...` takes any number of arguments and
                // collects them into the list `L`.
                param_name = at(walker, param->kids.items[0])->text;
                variadic = true;
            } else if (param->kind == MX_READER_BINARY && sv_eq_cstr(param->text, ":") && param->kids.len == 2 &&
                       at(walker, param->kids.items[0])->kind == MX_READER_IDENT) {
                // `f(x, y : 1) := ...` gives `y` a default, so a call
                // may leave it out.
                param_name = at(walker, param->kids.items[0])->text;
                has_default = true;
                walk(walker, param->kids.items[1], scope);
            } else {
                walk(walker, arg.value, scope);
            }
            if (param_name.len != 0) {
                if (signature.len != 0) str_append_cstr(&signature, ", ");
                str_append(&signature, param_name);
                const int existing = lookup_local(walker, param_name, body_scope);
                if (existing >= 0) {
                    DIAG(walker, param->range, MX_LSP_WARNING, "duplicate-parameter", SV_LIT("`"), param_name,
                         SV_LIT("` is already a parameter of this definition."));
                }
                mark_shadowed(walker, param_name, scope);
                bind(walker, param_name, MX_BIND_PARAM, param->range, body_scope);
                arity++;
                if (!has_default) min_arity++;
            }
        }
        if (name->kind == MX_READER_IDENT) {
            // `local(f)` then `f(x) := ...` is the declaration doing
            // its job, not a leftover.
            const StrView spelling = name->text;
            mark_shadowed(walker, spelling, scope);
            const MxLspBindKind kind =
                macro ? MX_BIND_MACRO : (target->kind == MX_READER_INDEX ? MX_BIND_ARRAY_FUN : MX_BIND_FUNCTION);
            const int id = bind(walker, spelling, kind, name->range, scope);
            MxLspBinding *b = &walker->index->bindings.items[id];
            b->def_range = at(walker, node)->range;
            b->arity = arity;
            b->min_arity = min_arity;
            b->variadic = variadic;
            const bool indexed = target->kind == MX_READER_INDEX;
            Str form = STR_INIT;
            str_append(&form, spelling);
            str_push(&form, indexed ? '[' : '(');
            str_append(&form, str_view(&signature));
            str_push(&form, indexed ? ']' : ')');
            mx_lsp_set_signature(walker->index, id, str_view(&form));
            str_free(&form);
            b->writes++;
            if (maxima_lsp_is_protected_name(spelling.ptr, spelling.len)) {
                DIAG(walker, name->range, MX_LSP_WARNING, "redefines-builtin", SV_LIT("`"), spelling,
                     SV_LIT("` is one of Maxima's own names; redefining it changes what the rest of "
                            "the session means by it."));
            }
        } else {
            walk(walker, name_node, scope);
        }
        str_free(&signature);
        walk(walker, rhs, body_scope);
        return;
    }
    if (target->kind == MX_READER_IDENT) {
        // `x := expr` defines a function of no arguments, which is
        // legal but almost always a `:` that was mistyped -- the two
        // differ in whether the right side is evaluated now or at
        // every call.
        const int id = bind(walker, target->text, MX_BIND_FUNCTION, target->range, scope);
        walker->index->bindings.items[id].arity = 0;
        walker->index->bindings.items[id].min_arity = 0;
        Str signature = STR_INIT;
        str_append(&signature, target->text);
        str_append_cstr(&signature, "()");
        mx_lsp_set_signature(walker->index, id, str_view(&signature));
        str_free(&signature);
        walker->index->bindings.items[id].def_range = at(walker, node)->range;
        walker->index->bindings.items[id].writes++;
        walk(walker, rhs, scope);
        return;
    }
    DIAG(walker, target->range, MX_LSP_ERROR, "bad-definition-lhs",
         SV_LIT("The left side of `:=` has to be a name, `f(args)` or `f[args]`; Maxima refuses any other shape."));
    walk(walker, lhs, scope);
    walk(walker, rhs, scope);
}

// `x : expr`, `a[i] : expr`.
static void walk_assignment(Walker *walker, int node, int lhs, int rhs, int scope) {
    // The right side is evaluated in the scope the assignment is
    // written in, before the name is bound.
    walk(walker, rhs, scope);
    const MxAstNode *target = at(walker, lhs);
    if (target->kind == MX_READER_IDENT) {
        const StrView spelling = target->text;
        if (maxima_lsp_is_protected_name(spelling.ptr, spelling.len)) {
            DIAG(walker, target->range, MX_LSP_ERROR, "assign-to-protected", SV_LIT("`"), spelling,
                 SV_LIT("` is a Maxima constant; assigning to it fails at run time."));
        }
        const int existing = lookup(walker, spelling, scope);
        if (existing >= 0) {
            use(walker, spelling, target->range, scope, true, false, 0);
        } else {
            const int id = bind(walker, spelling, scope == 0 ? MX_BIND_GLOBAL : MX_BIND_LOCAL, target->range, scope);
            walker->index->bindings.items[id].writes++;
            walker->index->bindings.items[id].def_range = at(walker, node)->range;
        }
        return;
    }
    if (target->kind == MX_READER_INDEX) {
        // `a[i] : v` writes into `a` and reads `i`.
        walk_index(walker, lhs, scope, true);
        return;
    }
    if (target->kind == MX_READER_LIST) {
        // `[x1, x2] : assoc(...)` assigns to each name in turn --
        // Maxima's destructuring assignment, and the reason a
        // perfectly used variable would otherwise look unread.
        for (size_t i = 0; i < target->kids.len; ++i) {
            const int kid = target->kids.items[i];
            const MxAstNode *element = at(walker, kid);
            if (element->kind != MX_READER_IDENT) {
                walk(walker, kid, scope);
                continue;
            }
            const StrView spelling = element->text;
            if (lookup(walker, spelling, scope) >= 0) {
                use(walker, spelling, element->range, scope, true, false, 0);
                continue;
            }
            const int id = bind(walker, spelling, scope == 0 ? MX_BIND_GLOBAL : MX_BIND_LOCAL, element->range, scope);
            walker->index->bindings.items[id].writes++;
        }
        return;
    }
    walk(walker, lhs, scope);
}

static void walk_index(Walker *walker, int node, int scope, bool as_write) {
    const MxAstNode *n = at(walker, node);
    if (n->kids.len != 0) {
        const MxAstNode *obj = at(walker, n->kids.items[0]);
        if (obj->kind == MX_READER_IDENT) {
            const StrView spelling = obj->text;
            const int existing = lookup(walker, spelling, scope);
            if (as_write && existing < 0) {
                const int id = bind(walker, spelling, scope == 0 ? MX_BIND_GLOBAL : MX_BIND_LOCAL, obj->range, scope);
                walker->index->bindings.items[id].writes++;
            } else {
                use(walker, spelling, obj->range, scope, as_write, false, 0);
            }
        } else {
            walk(walker, n->kids.items[0], scope);
        }
    }
    for (size_t i = 0; i < n->args.len; ++i) walk(walker, n->args.items[i].value, scope);
}

// A loop that rebinds a name the enclosing block already declared
// (`block([i], ..., for i : 1 thru n do ...)`) is *why* that
// declaration is there -- it keeps the loop's variable from leaking
// into the global environment. Declaring it and then looping over it
// is the idiom, not a leftover, so the loop counts as writing it.
static void mark_shadowed(Walker *walker, StrView name, int scope) {
    const int existing = lookup(walker, name, scope);
    if (existing < 0) return;
    walker->index->bindings.items[existing].writes++;
}

/** @brief Finds a binding declared directly in `scope`, or -1. */
static int lookup_local(Walker *walker, StrView name, int scope) {
    return mx_lsp_lookup_local(walker->index, name, scope);
}

static void walk_call(Walker *walker, int node, int scope) {
    const MxAstNode *n = at(walker, node);
    const int callee_node = n->kids.len == 0 ? -1 : n->kids.items[0];
    const MxAstNode *callee = at(walker, callee_node);
    const StrView name = callee->kind == MX_READER_IDENT ? callee->text : (StrView){0};

    if (sv_eq_cstr(name, "block") || sv_eq_cstr(name, "lambda") || sv_eq_cstr(name, "buildq")) {
        // `buildq([a, b : x], template)` binds names over a template
        // the same way a block binds them over a body -- the only
        // difference is that the template is substituted into rather
        // than evaluated, which is what walker->quote_depth records.
        const bool quoting = sv_eq_cstr(name, "buildq");
        if (quoting) walker->quote_depth++;
        walk_block_like(walker, node, scope, sv_eq_cstr(name, "lambda"), quoting);
        if (quoting) walker->quote_depth--;
        return;
    }
    if (sv_eq_cstr(name, "local")) {
        // `local(a, b)` inside a block declares those names local to
        // it -- the one declaration form that is a call.
        for (size_t i = 0; i < n->args.len; ++i) {
            const MxAstArg arg = n->args.items[i];
            const MxAstNode *a = at(walker, arg.value);
            if (a->kind == MX_READER_IDENT) {
                mark_shadowed(walker, a->text, scope);
                bind(walker, a->text, MX_BIND_LOCAL, a->range, scope);
            } else {
                walk(walker, arg.value, scope);
            }
        }
        use(walker, name, callee->range, scope, false, true, (int)n->args.len);
        return;
    }
    if (sv_eq_cstr(name, "define") && n->args.len == 2) {
        // `define(f(x), body)` is `f(x) := body` with the body
        // evaluated first -- the same binding, written the other way.
        // `define(funmake('f, vars), body)` is not: the name and the
        // parameter list are both computed, and nothing here can say
        // what they come out as.
        const MxAstNode *head = at(walker, n->args.items[0].value);
        const MxAstNode *head_callee = head->kids.len == 0 ? at(walker, -1) : at(walker, head->kids.items[0]);
        const bool computed_head =
            head_callee->kind == MX_READER_IDENT &&
            (sv_eq_cstr(head_callee->text, "funmake") || sv_eq_cstr(head_callee->text, "apply") ||
             sv_eq_cstr(head_callee->text, "concat") || sv_eq_cstr(head_callee->text, "ev"));
        if ((head->kind == MX_READER_CALL || head->kind == MX_READER_INDEX) && !computed_head) {
            walk_definition(walker, node, n->args.items[0].value, n->args.items[1].value, scope, false);
            return;
        }
        if (computed_head) walker->index->opaque = true;
    }
    const BinderSpec *spec = find_binder(name);
    if (spec != NULL) {
        walk_binder_call(walker, node, scope, spec);
        return;
    }
    if (is_opaque_call(name)) walker->index->opaque = true;

    if (name.len != 0) {
        use(walker, name, callee->range, scope, false, true, (int)n->args.len);
    } else {
        walk(walker, callee_node, scope);
    }

    const bool unevaluated = takes_unevaluated_args(name);
    if (unevaluated) walker->quote_depth++;
    for (size_t i = 0; i < n->args.len; ++i) walk(walker, n->args.items[i].value, scope);
    if (unevaluated) walker->quote_depth--;
}

// `block([a, b : 1], body...)`, `lambda([x, y], body...)` and
// `buildq([a, b : x], template)`.
static void walk_block_like(Walker *walker, int node, int scope, bool lambda, bool reads_outer) {
    const MxAstNode *n = at(walker, node);
    if (n->args.len == 0) return;
    const MxAstNode *first = at(walker, n->args.items[0].value);
    size_t body_start = 0;
    int body_scope = scope;
    if (first->kind == MX_READER_LIST) {
        body_scope = mx_lsp_new_scope(walker->index, scope);
        body_start = 1;
        for (size_t i = 0; i < first->kids.len; ++i) {
            const int kid = first->kids.items[i];
            const MxAstNode *decl = at(walker, kid);
            StrView local_name;
            bool initialized = false;
            MxLexRange range = decl->range;
            if (decl->kind == MX_READER_IDENT) {
                local_name = decl->text;
                // A bare name in a `buildq` list means "substitute
                // what this name holds out here", so it is a read of
                // the enclosing binding as well as a new one.
                if (reads_outer) use(walker, local_name, decl->range, scope, false, false, 0);
            } else if (decl->kind == MX_READER_BINARY && sv_eq_cstr(decl->text, ":") && decl->kids.len == 2 &&
                       at(walker, decl->kids.items[0])->kind == MX_READER_IDENT) {
                local_name = at(walker, decl->kids.items[0])->text;
                range = at(walker, decl->kids.items[0])->range;
                initialized = true;
                // The initializer is evaluated outside the block, in
                // the scope the block itself was written in.
                walk(walker, decl->kids.items[1], scope);
            } else {
                walk(walker, kid, scope);
                continue;
            }
            if (lookup_local(walker, local_name, body_scope) >= 0) {
                DIAG(walker, range, MX_LSP_WARNING, "duplicate-local", SV_LIT("`"), local_name,
                     SV_LIT("` is declared twice in this "), lambda ? SV_LIT("lambda.") : SV_LIT("block."));
            }
            mark_shadowed(walker, local_name, scope);
            const int id = bind(walker, local_name, lambda ? MX_BIND_PARAM : MX_BIND_LOCAL, range, body_scope);
            walker->index->bindings.items[id].initialized = initialized;
        }
    } else if (lambda) {
        // `lambda` without a parameter list is a syntax mistake
        // Maxima catches at run time rather than at read time.
        DIAG(walker, at(walker, n->args.items[0].value)->range, MX_LSP_WARNING, "lambda-without-parameters",
             SV_LIT("`lambda` takes its parameters as a list first: lambda([x], body)."));
    }
    bool returned = false;
    for (size_t i = body_start; i < n->args.len; i++) {
        const int body_node = n->args.items[i].value;
        if (returned) {
            DIAG(walker, at(walker, body_node)->range, MX_LSP_INFORMATION, "unreachable-after-return",
                 SV_LIT("`return` above has already left this block, so this is never evaluated."));
            returned = false; // one report per block is enough
        }
        check_statement_value(walker, body_node, i + 1 == n->args.len);
        walk(walker, body_node, body_scope);
        if (is_return_call(walker, body_node)) returned = true;
    }
}

/** @brief Reports whether a body expression is a bare `return(...)` call. */
static bool is_return_call(Walker *walker, int node) {
    const MxAstNode *n = at(walker, node);
    if (n->kind != MX_READER_CALL || n->kids.len == 0) return false;
    const MxAstNode *callee = at(walker, n->kids.items[0]);
    return callee->kind == MX_READER_IDENT && sv_eq_cstr(callee->text, "return");
}

// A body expression whose value is thrown away and which changes
// nothing: `x = 1` in the middle of a block is the classic Maxima
// slip, because `=` builds an equation and `:` is the assignment.
static void check_statement_value(Walker *walker, int node, bool is_last) {
    if (is_last) return;
    const MxAstNode *n = at(walker, node);
    if (n->kind != MX_READER_BINARY || !sv_eq_cstr(n->text, "=")) return;
    if (n->kids.len == 0) return;
    const MxAstNode *lhs = at(walker, n->kids.items[0]);
    if (lhs->kind != MX_READER_IDENT) return;
    DIAG(walker, n->range, MX_LSP_INFORMATION, "equation-as-statement",
         SV_LIT("`=` builds an equation and this one is discarded; assignment is `"), lhs->text, SV_LIT(" : ...`."));
}

static void walk_binder_call(Walker *walker, int node, int scope, const BinderSpec *spec) {
    const MxAstNode *n = at(walker, node);
    const MxAstNode *callee = at(walker, n->kids.len == 0 ? -1 : n->kids.items[0]);
    if (callee->kind == MX_READER_IDENT) {
        use(walker, callee->text, callee->range, scope, false, true, (int)n->args.len);
    }
    const int var_index = spec->var_arg;
    const int body_index = spec->body_arg;
    int body_scope = scope;
    if ((size_t)var_index < n->args.len) {
        const MxAstNode *var = at(walker, n->args.items[(size_t)var_index].value);
        if (var->kind == MX_READER_IDENT) {
            mark_shadowed(walker, var->text, scope);
            body_scope = mx_lsp_new_scope(walker->index, scope);
            bind(walker, var->text, MX_BIND_LOOP_VAR, var->range, body_scope);
        }
    }
    for (size_t i = 0; i < n->args.len; i++) {
        if ((int)i == var_index && body_scope != scope) continue;
        walk(walker, n->args.items[i].value, (int)i == body_index ? body_scope : scope);
    }
}

static void walk_do(Walker *walker, int node, int scope) {
    const MxAstNode *n = at(walker, node);
    int body_scope = scope;
    // Maxima's own clause-collision table (`def-collisions $do` in
    // src/nparse.lisp): a loop cannot say both where to start and
    // what to iterate over, and cannot step two ways at once.
    bool seen_for = false, seen_in = false, seen_from = false;
    bool seen_step = false, seen_next = false, seen_thru = false;
    for (size_t i = 0; i < n->args.len; ++i) {
        const MxAstArg arg = n->args.items[i];
        const StrView clause = arg.name;
        const char *conflict = NULL;
        if (sv_eq_cstr(clause, "for") && seen_for) conflict = "for";
        if (sv_eq_cstr(clause, "in") && (seen_in || seen_from || seen_step || seen_next || seen_thru)) {
            conflict = seen_in ? "in" : (seen_from ? "from" : (seen_step ? "step" : (seen_next ? "next" : "thru")));
        }
        if (sv_eq_cstr(clause, "from") && (seen_in || seen_from)) conflict = seen_in ? "in" : "from";
        if (sv_eq_cstr(clause, "step") && (seen_in || seen_step || seen_next)) {
            conflict = seen_in ? "in" : (seen_step ? "step" : "next");
        }
        if (sv_eq_cstr(clause, "next") && (seen_in || seen_step || seen_next)) {
            conflict = seen_in ? "in" : (seen_step ? "step" : "next");
        }
        if (sv_eq_cstr(clause, "thru") && (seen_in || seen_thru)) conflict = seen_in ? "in" : "thru";
        if (conflict != NULL) {
            DIAG(walker, arg.range, MX_LSP_ERROR, "loop-clause-conflict", SV_LIT("A loop cannot have both `"),
                 sv_from_cstr(conflict), SV_LIT("` and `"), clause, SV_LIT("`."));
        }
        seen_for |= sv_eq_cstr(clause, "for");
        seen_in |= sv_eq_cstr(clause, "in");
        seen_from |= sv_eq_cstr(clause, "from");
        seen_step |= sv_eq_cstr(clause, "step");
        seen_next |= sv_eq_cstr(clause, "next");
        seen_thru |= sv_eq_cstr(clause, "thru");

        if (sv_eq_cstr(clause, "for")) {
            const MxAstNode *var = at(walker, arg.value);
            if (var->kind == MX_READER_IDENT) {
                mark_shadowed(walker, var->text, body_scope);
                body_scope = mx_lsp_new_scope(walker->index, scope);
                bind(walker, var->text, MX_BIND_LOOP_VAR, var->range, body_scope);
                continue;
            }
        }
        walk(walker, arg.value, body_scope);
    }
}

void mx_lsp_walk(const MxDocument *parse, MxLspIndex *index) {
    Walker walker = {.parse = parse, .index = index};
    mx_lsp_new_scope(index, -1);
    for (size_t i = 0; i < parse->statements.len; ++i) {
        const int node = parse->statements.items[i].node;
        if (node >= 0) walk_statement(&walker, node, 0);
    }
    mx_lsp_resolve_pending(index);
}

void mx_lsp_build_index(MxLspIndex *index, const StrView *lines, size_t count) {
    MxDocument doc = {0};
    mx_parse_document(lines, count, &doc);
    mx_lsp_index_init(index);
    mx_lsp_walk(&doc, index);
    // Index strings are owned by the index, so the AST can be freed here.
    mx_document_free(&doc);
}
