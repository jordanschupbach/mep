// mep's Julia language server, analysis half.
//
// The reader is mep's port of JuliaSyntax (julia_parse.h), so syntax errors
// are Julia's own (Meta.parseall's), message and position. Over its tree:
//
//   * a scope analysis after Julia's rules: modules
//     are global scopes that see Base (and what they `using`), functions,
//     `->`, `do`, macros and struct bodies are hard local scopes, loops,
//     `try`, `let` and comprehensions soft ones; an assignment in a local
//     scope makes a new local unless an enclosing local scope already has
//     the name -- decided per scope before any read is resolved, since a
//     later assignment makes a name local for the whole scope;
//   * the errors Julia raises when *lowering* a file (duplicate argument
//     names, `break` outside a loop, `local`/`global` conflicts, duplicate
//     struct fields or keyword arguments, local `const`), with lowering's
//     messages, checked against Meta.lower over the corpus
//     (tools/julia_lower_check.jl);
//   * lints calibrated on Julia's own base/stdlib and registry packages
//     (`just lsp-lint-corpus julia`): unused locals, unused arguments (a
//     hint: methods implement an interface), unused type parameters (Julia
//     warns about those itself), soft-scope ambiguity, `== nothing`,
//     unreachable code, and undefined names only where the file can tell.

#include "julia_lsp_document.h"
#include "julia_package_collect.h"

typedef struct Analyzer {
    JuliaWireDocument *doc;
    JuliaLspLintFacts *lint;
    JuliaLspPendingReads pending_reads, pending_macros, soft_reads;
    int loop_depth, macro_depth;
} Analyzer;

static const JuliaLspNode *syntax_node(const Analyzer *a, int id) { return &a->doc->syntax.nodes.items[id]; }
static uint32_t child_count(const Analyzer *a, int id) { return syntax_node(a, id)->nkid; }
static int child_id(const Analyzer *a, int id, uint32_t i) {
    return (int)a->doc->syntax.kids.items[syntax_node(a, id)->kid0 + i];
}
static JuliaLspScope *scope_at(const Analyzer *a, int id) { return &a->doc->scopes.items[id]; }
static JuliaLspVariable *variable_at(const Analyzer *a, int id) { return &a->doc->vars.items[id]; }
static StrView node_text(const Analyzer *a, int id) {
    const JuliaLspNode *node = syntax_node(a, id);
    return sv_sub(str_view(&a->doc->source.text), node->b, node->e - node->b);
}
static bool is_identifier(const Analyzer *a, int id) {
    return id >= 0 && (syntax_node(a, id)->k == JULIA_LSP_NODE_Ident || syntax_node(a, id)->k == JULIA_LSP_NODE_Var);
}
static StrView identifier_name(const Analyzer *a, int id) {
    return julia_lsp_syntax_name(&a->doc->syntax, str_view(&a->doc->source.text), id);
}

static void read_expression(Analyzer *a, int node, int scope);
static void macro_ref(Analyzer *a, int node, int scope);
static void call_args(Analyzer *a, int node, int scope);
static void quoted(Analyzer *a, int node, int scope);
static void macro_call_node(Analyzer *a, int node, int scope, bool statement);
static void statement(Analyzer *a, int node, int scope);
static bool const_of_declared_global(Analyzer *a, int node, int scope);
static void analyze_body(Analyzer *a, int node, int scope);
static bool in_struct_body(Analyzer *a, int scope);
static void prebind(Analyzer *a, int node, int scope);
static void assign_node(Analyzer *a, int node, int scope, JuliaLspVariableKind kind);
static JuliaLspAssignment assignment_context(Analyzer *a);
static void declaration(Analyzer *a, int node, int scope, bool global);
static void function_def(Analyzer *a, int node, int scope);
static void method(Analyzer *a, int def, int sig, int body, int scope, int name_scope);
static void type_params(Analyzer *a, int node, int fs, JuliaLspArguments *out);
static void check_type_params(Analyzer *a, const JuliaLspArguments *tparams, int sig, const JuliaLspArguments *wheres);
static void bound_idents(Analyzer *a, int node, StrMap *out);
static void collect_idents(Analyzer *a, int node, StrMap *out);
static void duplicate_args(Analyzer *a, const JuliaLspArguments *args);
static void argument(Analyzer *a, int node, int scope, JuliaLspArguments *args, JuliaLspVariableKind kind);
static void macro_def(Analyzer *a, int node, int scope);
static void arrow_def(Analyzer *a, int node, int scope);
static void do_def(Analyzer *a, int node, int scope);
static void struct_def(Analyzer *a, int node, int scope);
static void type_decl(Analyzer *a, int node, int scope, JuliaLspVariableKind kind);
static void scoped_statement(Analyzer *a, int node, int scope);
static void queue_read(Analyzer *a, JuliaLspPendingReads *queue, int node, int scope, StrView name);
static void lowering(Analyzer *a, int node, StrView msg, StrView code, uint32_t b, uint32_t e);

static void read_callback(void *context, int id, int scope) { read_expression(context, id, scope); }
static void statement_callback(void *context, int id, int scope) { statement(context, id, scope); }
static void body_callback(void *context, int id, int scope) { analyze_body(context, id, scope); }
static void method_callback(void *context, int def, int sig, int body_id, int scope, int name_scope) {
    method(context, def, sig, body_id, scope, name_scope);
}
static void lowering_callback(void *context, uint32_t begin, uint32_t end, StrView message, const char *code) {
    lowering(context, -1, message, sv_from_cstr(code), begin, end);
}

static int new_scope(Analyzer *a, JuliaLspScopeKind kind, int parent, int node) {
    uint32_t begin = node >= 0 ? syntax_node(a, node)->b : 0;
    uint32_t end = node >= 0 ? syntax_node(a, node)->e : (uint32_t)a->doc->source.text.len;
    return julia_lsp_scope_add(&a->doc->scopes, kind, parent, node, begin, end);
}

static int new_var(Analyzer *a, StrView name, JuliaLspVariableKind kind, int scope, int node, int def_node) {
    uint32_t begin = node >= 0 ? syntax_node(a, node)->b : 0;
    uint32_t end = node >= 0 ? syntax_node(a, node)->e : 0;
    return julia_lsp_bind_variable(&a->doc->scopes, &a->doc->vars, scope, name, kind, begin, end, def_node);
}

static void occur(Analyzer *a, int node, StrView name, int var, bool def, bool write, int scope) {
    julia_lsp_record_occurrence(&a->doc->occs, &a->doc->vars, syntax_node(a, node)->b, syntax_node(a, node)->e, var, scope, def, write, name);
}

// ---- the local-scope rule ------------------------------------------------

static bool is_local_scope(Analyzer *a, int s) { return scope_at(a, s)->kind != JL_SCOPE_MODULE; }

static int assign(Analyzer *a, int scope, int node, StrView name, JuliaLspVariableKind kind, int def_node) {
    uint32_t begin = node >= 0 ? syntax_node(a, node)->b : 0;
    uint32_t end = node >= 0 ? syntax_node(a, node)->e : 0;
    return julia_lsp_assign_variable(&a->doc->scopes, &a->doc->vars, scope, name, kind, begin, end, def_node);
}

// ---- reading ------------------------------------------------------------

static void read_expression(Analyzer *a, int node, int scope) {
    if (node < 0) return;
    const JuliaLspNode *n = syntax_node(a, node);
    switch (n->k) {
    case JULIA_LSP_NODE_Ident:
    case JULIA_LSP_NODE_Var: {
        StrView name = identifier_name(a, node);
        if (!name.len) return;
        queue_read(a, &a->pending_reads, node, scope, name);
        return;
    }
    case JULIA_LSP_NODE_Quote:
        quoted(a, node, scope);
        return;
    case JULIA_LSP_NODE_Inert:
        return;
    case JULIA_LSP_NODE_MacroName:
    case JULIA_LSP_NODE_StrMacroName:
        macro_ref(a, node, scope);
        return;
    case JULIA_LSP_NODE_Dot:
        // a.b: `b` is a field name, not a variable.
        if (child_count(a, node) >= 1) read_expression(a, child_id(a, node, 0), scope);
        for (uint32_t k = 1; k < child_count(a, node); ++k) {
            const int c = child_id(a, node, k);
            if (syntax_node(a, c)->k == JULIA_LSP_NODE_Quote || syntax_node(a, c)->k == JULIA_LSP_NODE_Inert) {
                continue;
            }
            if (syntax_node(a, c)->k == JULIA_LSP_NODE_Ident || syntax_node(a, c)->k == JULIA_LSP_NODE_MacroName) continue;
            read_expression(a, c, scope);
        }
        return;
    case JULIA_LSP_NODE_Call:
    case JULIA_LSP_NODE_DotCall:
        call_args(a, node, scope);
        return;
    case JULIA_LSP_NODE_MacroCall:
        macro_call_node(a, node, scope, false);
        return;
    case JULIA_LSP_NODE_Tuple:
    case JULIA_LSP_NODE_Parens:
        // Named tuple keys `(a = 1, b = 2)` and `(; a = 1)` are not variables.
        for (uint32_t k = 0; k < child_count(a, node); ++k) {
            const int c = child_id(a, node, k);
            if (syntax_node(a, c)->k == JULIA_LSP_NODE_Assign && syntax_node(a, node)->k == JULIA_LSP_NODE_Tuple) {
                if (child_count(a, c) == 2) read_expression(a, child_id(a, c, 1), scope);
            } else if (syntax_node(a, c)->k == JULIA_LSP_NODE_Parameters) {
                for (uint32_t j = 0; j < child_count(a, c); ++j) {
                    const int p = child_id(a, c, j);
                    if (syntax_node(a, p)->k == JULIA_LSP_NODE_Assign && child_count(a, p) == 2) read_expression(a, child_id(a, p, 1), scope);
                    else read_expression(a, p, scope);
                }
            } else {
                statement(a, c, scope);
            }
        }
        return;
    default:
        break;
    }
    if (n->leaf) return;
    statement(a, node, scope);
}

static void macro_ref(Analyzer *a, int node, int scope) {
    StrView text = node_text(a, node);
    if (!text.len) return;
    Str name = STR_INIT;
    if (text.ptr[0] != '@') str_push(&name, '@');
    str_append(&name, text);
    queue_read(a, &a->pending_macros, node, scope, str_view(&name));
    str_free(&name);
}

static void read_kids(Analyzer *a, int node, int scope) {
    for (uint32_t k = 0; k < child_count(a, node); ++k) read_expression(a, child_id(a, node, k), scope);
}

static void call_args(Analyzer *a, int node, int scope) {
    const JuliaLspAssignment analysis = assignment_context(a);
    julia_lsp_read_call(&analysis, node, scope);
}

static void quoted(Analyzer *a, int node, int scope) {
    const JuliaLspAssignment analysis = assignment_context(a);
    julia_lsp_read_quote(&analysis, node, scope);
}

// ---- macro calls ---------------------------------------------------------

static void macro_call_node(Analyzer *a, int node, int scope, bool statement) {
    const JuliaLspAssignment analysis = assignment_context(a);
    julia_lsp_macro_call(&analysis, node, scope, statement, &a->macro_depth, &a->soft_reads, &a->lint->maybe_defined,
                         statement_callback);
}

// ---- statements ---------------------------------------------------------

static void block(Analyzer *a, int node, int scope) {
    for (uint32_t k = 0; k < child_count(a, node); ++k) statement(a, child_id(a, node, k), scope);
}

static void statement(Analyzer *a, int node, int scope) {
    if (node < 0) return;
    const JuliaLspNode *n = syntax_node(a, node);
    switch (n->k) {
    case JULIA_LSP_NODE_Toplevel:
    case JULIA_LSP_NODE_Block:
        block(a, node, scope);
        return;
    case JULIA_LSP_NODE_Doc:
        // A docstring then its object.
        for (uint32_t k = 0; k < child_count(a, node); ++k) statement(a, child_id(a, node, k), scope);
        return;
    case JULIA_LSP_NODE_Function:
        function_def(a, node, scope);
        return;
    case JULIA_LSP_NODE_Macro:
        macro_def(a, node, scope);
        return;
    case JULIA_LSP_NODE_Arrow:
        arrow_def(a, node, scope);
        return;
    case JULIA_LSP_NODE_Do:
        do_def(a, node, scope);
        return;
    case JULIA_LSP_NODE_Struct:
        struct_def(a, node, scope);
        return;
    case JULIA_LSP_NODE_Abstract:
    case JULIA_LSP_NODE_Primitive:
        type_decl(a, node, scope, n->k == JULIA_LSP_NODE_Abstract ? JL_VAR_ABSTRACT_TYPE : JL_VAR_PRIMITIVE_TYPE);
        return;
    case JULIA_LSP_NODE_Module:
        scoped_statement(a, node, scope);
        return;
    case JULIA_LSP_NODE_Assign:
        assign_node(a, node, scope, JL_VAR_LOCAL);
        return;
    case JULIA_LSP_NODE_OpAssign:
    case JULIA_LSP_NODE_DotAssign:
        // x += 1 reads and writes x; x .= y mutates x (a read).
        if (child_count(a, node) >= 2) {
            const int lhs = child_id(a, node, 0);
            if (n->k == JULIA_LSP_NODE_OpAssign && is_identifier(a, lhs)) {
                StrView name = identifier_name(a, lhs);
                queue_read(a, &a->pending_reads, lhs, scope, name);
                const int v = assign(a, scope, lhs, name, JL_VAR_LOCAL, -1);
                occur(a, lhs, name, v, false, true, scope);
            } else {
                read_expression(a, lhs, scope);
            }
            for (uint32_t k = 1; k < child_count(a, node); ++k) read_expression(a, child_id(a, node, k), scope);
        }
        return;
    case JULIA_LSP_NODE_Local:
    case JULIA_LSP_NODE_Global:
        declaration(a, node, scope, n->k == JULIA_LSP_NODE_Global);
        return;
    case JULIA_LSP_NODE_Const:
        if (is_local_scope(a, scope) && !in_struct_body(a, scope) &&
            !(child_count(a, node) == 1 && syntax_node(a, child_id(a, node, 0))->k == JULIA_LSP_NODE_Global) && !const_of_declared_global(a, node, scope))
            lowering(a, node, SV_LIT("unsupported `const` declaration on local variable"), SV_LIT("local-const"), 0, 0);
        for (uint32_t k = 0; k < child_count(a, node); ++k) {
            const int c = child_id(a, node, k);
            if (syntax_node(a, c)->k == JULIA_LSP_NODE_Assign) assign_node(a, c, scope, JL_VAR_CONST);
            else if (syntax_node(a, c)->k == JULIA_LSP_NODE_Global || syntax_node(a, c)->k == JULIA_LSP_NODE_Local) declaration(a, c, scope, syntax_node(a, c)->k == JULIA_LSP_NODE_Global);
            else read_expression(a, c, scope);
        }
        return;
    case JULIA_LSP_NODE_Let:
    case JULIA_LSP_NODE_For:
    case JULIA_LSP_NODE_While:
    case JULIA_LSP_NODE_Try:
        scoped_statement(a, node, scope);
        return;
    case JULIA_LSP_NODE_If:
    case JULIA_LSP_NODE_Elseif:
        for (uint32_t k = 0; k < child_count(a, node); ++k) {
            const int c = child_id(a, node, k);
            if (k == 0) read_expression(a, c, scope);
            else statement(a, c, scope);
        }
        return;
    case JULIA_LSP_NODE_Else:
        block(a, node, scope);
        return;
    case JULIA_LSP_NODE_Break:
    case JULIA_LSP_NODE_Continue:
        if (a->loop_depth == 0 && a->macro_depth == 0)
            lowering(a, node, SV_LIT("break or continue outside loop"), SV_LIT("break-outside-loop"), 0, 0);
        return;
    case JULIA_LSP_NODE_Return:
        read_kids(a, node, scope);
        return;
    case JULIA_LSP_NODE_Using:
    case JULIA_LSP_NODE_Import:
        julia_lsp_import(a->doc, node, scope, n->k == JULIA_LSP_NODE_Using);
        return;
    case JULIA_LSP_NODE_Export:
    case JULIA_LSP_NODE_Public:
        return;
    case JULIA_LSP_NODE_MacroCall:
        macro_call_node(a, node, scope, true);
        return;
    case JULIA_LSP_NODE_Comprehension:
    case JULIA_LSP_NODE_Generator:
        scoped_statement(a, node, scope);
        return;
    case JULIA_LSP_NODE_Quote:
        quoted(a, node, scope);
        return;
    case JULIA_LSP_NODE_Error:
        read_kids(a, node, scope);
        return;
    case JULIA_LSP_NODE_Tuple:
        read_expression(a, node, scope);  // `(a = 1, b = 2)` is a named tuple
        return;
    case JULIA_LSP_NODE_Call:
        // eval(...) / include(...) make a module's names unknowable.
        if (child_count(a, node) > 0 && is_identifier(a, child_id(a, node, 0))) {
            StrView f = identifier_name(a, child_id(a, node, 0));
            if (sv_eq_cstr(f, "include") || sv_eq_cstr(f, "eval") || sv_eq_cstr(f, "include_dependency")) {
                scope_at(a, scope_at(a, scope)->module)->opaque = true;
                if (sv_eq_cstr(f, "eval")) julia_lsp_scope_mark_eval(&a->doc->scopes, scope);
            }
        }
        call_args(a, node, scope);
        return;
    default:
        if (n->k == JULIA_LSP_NODE_Ident || n->k == JULIA_LSP_NODE_Var) {
            read_expression(a, node, scope);
            return;
        }
        if (n->leaf) return;  // literals, operators, keywords
        // Expressions: every child is read (generators inside open their own scope).
        for (uint32_t k = 0; k < child_count(a, node); ++k) {
            const int c = child_id(a, node, k);
            const JuliaLspNodeKind ck = syntax_node(a, c)->k;
            if (ck == JULIA_LSP_NODE_Comprehension || ck == JULIA_LSP_NODE_Generator || ck == JULIA_LSP_NODE_Arrow || ck == JULIA_LSP_NODE_Function ||
                ck == JULIA_LSP_NODE_Do || ck == JULIA_LSP_NODE_Let || ck == JULIA_LSP_NODE_MacroCall || ck == JULIA_LSP_NODE_Quote || ck == JULIA_LSP_NODE_Assign ||
                ck == JULIA_LSP_NODE_Block || ck == JULIA_LSP_NODE_If || ck == JULIA_LSP_NODE_For || ck == JULIA_LSP_NODE_While || ck == JULIA_LSP_NODE_Try ||
                ck == JULIA_LSP_NODE_OpAssign || ck == JULIA_LSP_NODE_Local || ck == JULIA_LSP_NODE_Global || ck == JULIA_LSP_NODE_Const || ck == JULIA_LSP_NODE_Return ||
                ck == JULIA_LSP_NODE_Break || ck == JULIA_LSP_NODE_Continue)
                statement(a, c, scope);
            else
                read_expression(a, c, scope);
        }
        return;
    }
}

// `global x; const x = 1` in a local scope is a global constant.
static bool const_of_declared_global(Analyzer *a, int node, int scope) {
    if (child_count(a, node) != 1 || syntax_node(a, child_id(a, node, 0))->k != JULIA_LSP_NODE_Assign || child_count(a, child_id(a, node, 0)) != 2) return false;
    int lhs = child_id(a, child_id(a, node, 0), 0);
    if (syntax_node(a, lhs)->k == JULIA_LSP_NODE_DColon && child_count(a, lhs) == 2) lhs = child_id(a, lhs, 0);
    if (!is_identifier(a, lhs)) return false;
    return strmap_has(&scope_at(a, scope)->declared_globals, julia_lsp_syntax_name(&a->doc->syntax, str_view(&a->doc->source.text), lhs));
}

static bool in_struct_body(Analyzer *a, int scope) { return scope_at(a, scope)->kind == JL_SCOPE_STRUCT; }

// A scope's body: its assignments are collected first (they make names
// local for the whole scope), then the statements are walked.
static void analyze_body(Analyzer *a, int node, int scope) {
    prebind(a, node, scope);
    statement(a, node, scope);
}

static void prebind(Analyzer *a, int node, int scope) {
    julia_lsp_prebind_locals(&a->doc->syntax, str_view(&a->doc->source.text), &a->doc->scopes, &a->doc->vars, a->lint,
                             node, scope, a->macro_depth == 0);
}

// ---- assignments ----------------------------------------------------------

static void assign_node(Analyzer *a, int node, int scope, JuliaLspVariableKind kind) {
    if (child_count(a, node) != 2) {
        read_kids(a, node, scope);
        return;
    }
    const int lhs = child_id(a, node, 0);
    const int rhs = child_id(a, node, 1);
    const JuliaLspNodeKind lk = syntax_node(a, lhs)->k;
    // f(x) = body, f(x)::T = body, f(x) where T = body: a method.
    if (lk == JULIA_LSP_NODE_Call || lk == JULIA_LSP_NODE_Where ||
        (lk == JULIA_LSP_NODE_DColon && child_count(a, lhs) == 2 &&
         (syntax_node(a, child_id(a, lhs, 0))->k == JULIA_LSP_NODE_Call || syntax_node(a, child_id(a, lhs, 0))->k == JULIA_LSP_NODE_Where))) {
        method(a, node, lhs, rhs, scope, -1);
        return;
    }
    read_expression(a, rhs, scope);
    const JuliaLspAssignment assignment = assignment_context(a);
    julia_lsp_bind_assignment(&assignment, lhs, scope, kind, node);
}

static JuliaLspAssignment assignment_context(Analyzer *a) {
    return (JuliaLspAssignment){
        .syntax = &a->doc->syntax, .text = str_view(&a->doc->source.text), .scopes = &a->doc->scopes,
        .vars = &a->doc->vars, .occurrences = &a->doc->occs, .context = a,
        .read = read_callback,
        .method = method_callback,
        .lowering = lowering_callback,
        .inside_macro = a->macro_depth > 0,
    };
}

static void declaration(Analyzer *a, int node, int scope, bool global) {
    const JuliaLspAssignment assignment = assignment_context(a);
    julia_lsp_declaration(&assignment, node, scope, global);
}

// ---- definitions ----------------------------------------------------------

// `function sig body end`, `function f end`, `function (x) ... end`.
static void function_def(Analyzer *a, int node, int scope) {
    if (child_count(a, node) == 0) return;
    const int sig = child_id(a, node, 0);
    const int body = child_count(a, node) >= 2 ? child_id(a, node, 1) : -1;
    if (is_identifier(a, sig)) {
        // function f end: a generic function with no methods.
        StrView name = identifier_name(a, sig);
        const int v = assign(a, scope, sig, name, JL_VAR_FUNCTION, node);
        occur(a, sig, name, v, true, true, scope);
        return;
    }
    method(a, node, sig, body, scope, -1);
}

// A method: binds its name in @p scope, its arguments and static
// parameters in a new function scope, and walks the body there.
// @p name_scope: where the method's name binds (`global f(x) = ...` in a
// let binds it in the module, while the body still sees the let's names).
static void method(Analyzer *a, int def, int sig, int body, int scope, int name_scope) {
    const int fs = new_scope(a, JL_SCOPE_FUNCTION, scope, def);
    // Peel `where` and `::T` from the signature.
    JuliaLspArguments wheres = ARRAY_INIT;
    int rettype = -1;
    int s = sig;
    while (s >= 0) {
        const JuliaLspNode *n = syntax_node(a, s);
        if (n->k == JULIA_LSP_NODE_Where && child_count(a, s) >= 1) {
            for (uint32_t k = 1; k < child_count(a, s); ++k) array_push(&wheres, child_id(a, s, k));
            s = child_id(a, s, 0);
        } else if (n->k == JULIA_LSP_NODE_DColon && child_count(a, s) == 2 &&
                   (syntax_node(a, child_id(a, s, 0))->k == JULIA_LSP_NODE_Call || syntax_node(a, child_id(a, s, 0))->k == JULIA_LSP_NODE_Where ||
                    syntax_node(a, child_id(a, s, 0))->k == JULIA_LSP_NODE_Tuple)) {
            rettype = child_id(a, s, 1);
            s = child_id(a, s, 0);
        } else {
            break;
        }
    }
    // Static parameters (outermost `where` binds first).
    JuliaLspArguments tparams = ARRAY_INIT;
    for (size_t i = wheres.len; i > 0; --i) type_params(a, wheres.items[i - 1], fs, &tparams);
    JuliaLspArguments args = ARRAY_INIT;
    if (s >= 0 && syntax_node(a, s)->k == JULIA_LSP_NODE_Call && child_count(a, s) >= 1) {
        const int callee = child_id(a, s, 0);
        if (is_identifier(a, callee)) {
            StrView name = identifier_name(a, callee);
            int target = name_scope >= 0 ? name_scope : scope;
            const int v = assign(a, target, callee, name, JL_VAR_FUNCTION, def);
            if (variable_at(a, v)->kind == JL_VAR_LOCAL || variable_at(a, v)->kind == JL_VAR_GLOBAL) {
                // first seen as a method
                if (variable_at(a, v)->defs.len <= 1) variable_at(a, v)->kind = JL_VAR_FUNCTION;
            }
            occur(a, callee, name, v, true, true, scope);
        } else if (syntax_node(a, callee)->k == JULIA_LSP_NODE_DColon) {
            // (f::Foo)(x) = ...: a callable object; `f` is an argument.
            if (child_count(a, callee) == 2) {
                argument(a, child_id(a, callee, 0), fs, &args, JL_VAR_ARGUMENT);
                read_expression(a, child_id(a, callee, 1), fs);
            } else if (child_count(a, callee) == 1) {
                read_expression(a, child_id(a, callee, 0), fs);
            }
        } else if (syntax_node(a, callee)->k == JULIA_LSP_NODE_Curly) {
            // S{T}(x) where T: a constructor of S.
            read_kids(a, callee, fs);
        } else {
            read_expression(a, callee, scope);  // Base.show, operators
        }
        for (uint32_t k = 1; k < child_count(a, s); ++k) argument(a, child_id(a, s, k), fs, &args, JL_VAR_ARGUMENT);
    } else if (s >= 0 && (syntax_node(a, s)->k == JULIA_LSP_NODE_Tuple || syntax_node(a, s)->k == JULIA_LSP_NODE_Parens)) {
        for (uint32_t k = 0; k < child_count(a, s); ++k) argument(a, child_id(a, s, k), fs, &args, JL_VAR_ARGUMENT);
    } else if (s >= 0 && syntax_node(a, s)->k == JULIA_LSP_NODE_DotCall) {
        read_kids(a, s, scope);
    } else if (s >= 0) {
        argument(a, s, fs, &args, JL_VAR_ARGUMENT);
    }
    if (rettype >= 0) read_expression(a, rettype, fs);
    // Julia warns about a static parameter no argument type mentions.
    if (a->macro_depth == 0) check_type_params(a, &tparams, s, &wheres);
    duplicate_args(a, &args);
    if (body >= 0) {
        const int saved_loop = a->loop_depth;
        a->loop_depth = 0;
        analyze_body(a, body, fs);
        a->loop_depth = saved_loop;
    }
    julia_lsp_lint_add_arguments(a->lint, fs, args.items, args.len);
    julia_lsp_arguments_free(&wheres);
    julia_lsp_arguments_free(&tparams);
    julia_lsp_arguments_free(&args);
}

static void type_params(Analyzer *a, int node, int fs, JuliaLspArguments *out) {
    const JuliaLspNode *n = syntax_node(a, node);
    if (n->k == JULIA_LSP_NODE_Braces) {
        for (uint32_t k = 0; k < child_count(a, node); ++k) type_params(a, child_id(a, node, k), fs, out);
        return;
    }
    if ((n->k == JULIA_LSP_NODE_Subtype || n->k == JULIA_LSP_NODE_Supertype) && child_count(a, node) == 2 && is_identifier(a, child_id(a, node, 0))) {
        read_expression(a, child_id(a, node, 1), fs);
        type_params(a, child_id(a, node, 0), fs, out);
        return;
    }
    // `lb <: T <: ub` parses as a comparison
    if (n->k == JULIA_LSP_NODE_Other && child_count(a, node) == 5 && is_identifier(a, child_id(a, node, 2))) {
        read_expression(a, child_id(a, node, 0), fs);
        read_expression(a, child_id(a, node, 4), fs);
        type_params(a, child_id(a, node, 2), fs, out);
        return;
    }
    if (is_identifier(a, node)) {
        StrView name = identifier_name(a, node);
        const int v = new_var(a, name, JL_VAR_TYPE_PARAM, fs, node, -1);
        occur(a, node, name, v, true, true, fs);
        array_push(out, v);
        return;
    }
    read_expression(a, node, fs);
}

// Julia warns about a static parameter that neither the signature (the
// argument types, or the callee `(s::S{T})(x)` / `S{T}(x)`) nor another
// parameter's bound (`where {T, A<:AbstractArray{T}}`) mentions.
static void check_type_params(Analyzer *a, const JuliaLspArguments *tparams, int sig, const JuliaLspArguments *wheres) {
    if (!tparams->len || sig < 0) return;
    StrMap mentioned;
    strmap_init(&mentioned, sizeof(bool));
    collect_idents(a, sig, &mentioned);
    for (size_t i = 0; i < wheres->len; ++i) bound_idents(a, wheres->items[i], &mentioned);
    for (size_t i = 0; i < tparams->len; ++i) {
        int var = tparams->items[i];
        if (!strmap_has(&mentioned, str_view(&variable_at(a, var)->name))) julia_lsp_lint_add_type_param(a->lint, var);
    }
    strmap_free(&mentioned);
}

static void bound_idents(Analyzer *a, int node, StrMap *out) {
    const JuliaLspNode *n = syntax_node(a, node);
    if (n->k == JULIA_LSP_NODE_Braces) {
        for (uint32_t k = 0; k < child_count(a, node); ++k) bound_idents(a, child_id(a, node, k), out);
    } else if ((n->k == JULIA_LSP_NODE_Subtype || n->k == JULIA_LSP_NODE_Supertype) && child_count(a, node) == 2) {
        collect_idents(a, child_id(a, node, 1), out);
    } else if (n->k == JULIA_LSP_NODE_Other && child_count(a, node) == 5) {
        collect_idents(a, child_id(a, node, 0), out);
        collect_idents(a, child_id(a, node, 4), out);
    }
}

static void collect_idents(Analyzer *a, int node, StrMap *out) {
    if (is_identifier(a, node)) {
        strmap_put(out, identifier_name(a, node), NULL);
        return;
    }
    for (uint32_t k = 0; k < child_count(a, node); ++k) collect_idents(a, child_id(a, node, k), out);
}

static void duplicate_args(Analyzer *a, const JuliaLspArguments *args) {
    const JuliaLspAssignment assignment = assignment_context(a);
    julia_lsp_check_duplicate_arguments(&assignment, args);
}

static void argument(Analyzer *a, int node, int scope, JuliaLspArguments *args, JuliaLspVariableKind kind) {
    const JuliaLspAssignment assignment = assignment_context(a);
    julia_lsp_argument(&assignment, node, scope, args, kind);
}

static void macro_def(Analyzer *a, int node, int scope) {
    if (child_count(a, node) == 0) return;
    const int sig = child_id(a, node, 0);
    const int body = child_count(a, node) >= 2 ? child_id(a, node, 1) : -1;
    const int ms = new_scope(a, JL_SCOPE_MACRO, scope, node);
    JuliaLspArguments args = ARRAY_INIT;
    if (syntax_node(a, sig)->k == JULIA_LSP_NODE_Call && child_count(a, sig) >= 1) {
        const int callee = child_id(a, sig, 0);
        if (is_identifier(a, callee)) {
            Str name = str_from(SV_LIT("@"));
            str_append(&name, identifier_name(a, callee));
            const int v = assign(a, scope_at(a, scope)->module, callee, str_view(&name), JL_VAR_MACRO, node);
            variable_at(a, v)->kind = JL_VAR_MACRO;
            occur(a, callee, str_view(&name), v, true, true, scope);
            str_free(&name);
        }
        for (uint32_t k = 1; k < child_count(a, sig); ++k) argument(a, child_id(a, sig, k), ms, &args, JL_VAR_ARGUMENT);
    }
    duplicate_args(a, &args);
    if (body >= 0) analyze_body(a, body, ms);
    julia_lsp_lint_add_arguments(a->lint, ms, args.items, args.len);
    julia_lsp_arguments_free(&args);
}

static void arrow_def(Analyzer *a, int node, int scope) {
    if (child_count(a, node) != 2) {
        read_kids(a, node, scope);
        return;
    }
    const int fs = new_scope(a, JL_SCOPE_FUNCTION, scope, node);
    JuliaLspArguments args = ARRAY_INIT;
    int sig = child_id(a, node, 0);
    JuliaLspArguments tparams = ARRAY_INIT;
    while (syntax_node(a, sig)->k == JULIA_LSP_NODE_Where && child_count(a, sig) >= 1) {
        for (uint32_t k = 1; k < child_count(a, sig); ++k) type_params(a, child_id(a, sig, k), fs, &tparams);
        sig = child_id(a, sig, 0);
    }
    if (syntax_node(a, sig)->k == JULIA_LSP_NODE_DColon && child_count(a, sig) == 2 && syntax_node(a, child_id(a, sig, 0))->k == JULIA_LSP_NODE_Tuple) {
        read_expression(a, child_id(a, sig, 1), fs);
        sig = child_id(a, sig, 0);
    }
    argument(a, sig, fs, &args, JL_VAR_ARGUMENT);
    duplicate_args(a, &args);
    const int saved_loop = a->loop_depth;
    a->loop_depth = 0;
    analyze_body(a, child_id(a, node, 1), fs);
    a->loop_depth = saved_loop;
    julia_lsp_arguments_free(&tparams);
    julia_lsp_arguments_free(&args);
}

// f(x) do a, b ... end: the call is read here; the block is a function of a, b.
static void do_def(Analyzer *a, int node, int scope) {
    if (child_count(a, node) == 0) return;
    read_expression(a, child_id(a, node, 0), scope);
    const int fs = new_scope(a, JL_SCOPE_FUNCTION, scope, node);
    JuliaLspArguments args = ARRAY_INIT;
    if (child_count(a, node) >= 2) argument(a, child_id(a, node, 1), fs, &args, JL_VAR_ARGUMENT);
    duplicate_args(a, &args);
    const int saved_loop = a->loop_depth;
    a->loop_depth = 0;
    if (child_count(a, node) >= 3) analyze_body(a, child_id(a, node, 2), fs);
    a->loop_depth = saved_loop;
    julia_lsp_arguments_free(&args);
}

static void struct_def(Analyzer *a, int node, int scope) {
    if (child_count(a, node) == 0) return;
    int head = child_id(a, node, 0);
    const int ss = new_scope(a, JL_SCOPE_STRUCT, scope, node);
    JuliaLspArguments tparams = ARRAY_INIT;
    if ((syntax_node(a, head)->k == JULIA_LSP_NODE_Subtype) && child_count(a, head) == 2) {
        read_expression(a, child_id(a, head, 1), ss);
        head = child_id(a, head, 0);
    }
    if (syntax_node(a, head)->k == JULIA_LSP_NODE_Curly && child_count(a, head) >= 1) {
        for (uint32_t k = 1; k < child_count(a, head); ++k) type_params(a, child_id(a, head, k), ss, &tparams);
        head = child_id(a, head, 0);
    }
    julia_lsp_arguments_free(&tparams);
    // The supertype was read before the parameters existed; re-read is harmless.
    if (is_identifier(a, head)) {
        StrView name = identifier_name(a, head);
        const int v = assign(a, scope, head, name, JL_VAR_STRUCT, node);
        variable_at(a, v)->kind = JL_VAR_STRUCT;
        occur(a, head, name, v, true, true, scope);
    }
    if (child_count(a, node) < 2) return;
    const int body = child_id(a, node, 1);
    // Fields first: `x`, `x::T`, `x::T = default` (@kwdef); methods are constructors.
    StrMap fields;
    strmap_init(&fields, sizeof(bool));
    for (uint32_t k = 0; k < child_count(a, body); ++k) {
        int c = child_id(a, body, k);
        int field = -1;
        if (is_identifier(a, c)) field = c;
        else if (syntax_node(a, c)->k == JULIA_LSP_NODE_DColon && child_count(a, c) == 2 && is_identifier(a, child_id(a, c, 0))) {
            field = child_id(a, c, 0);
            read_expression(a, child_id(a, c, 1), ss);
        } else if (syntax_node(a, c)->k == JULIA_LSP_NODE_Assign && child_count(a, c) == 2 && syntax_node(a, child_id(a, c, 0))->k != JULIA_LSP_NODE_Call &&
                   syntax_node(a, child_id(a, c, 0))->k != JULIA_LSP_NODE_Where &&
                   !(syntax_node(a, child_id(a, c, 0))->k == JULIA_LSP_NODE_DColon && child_count(a, child_id(a, c, 0)) == 2 &&
                     syntax_node(a, child_id(a, child_id(a, c, 0), 0))->k == JULIA_LSP_NODE_Call)) {
            // @kwdef default
            int f = child_id(a, c, 0);
            if (syntax_node(a, f)->k == JULIA_LSP_NODE_DColon && child_count(a, f) == 2) {
                read_expression(a, child_id(a, f, 1), ss);
                f = child_id(a, f, 0);
            }
            if (is_identifier(a, f)) field = f;
            read_expression(a, child_id(a, c, 1), ss);
        } else if (syntax_node(a, c)->k == JULIA_LSP_NODE_Const && child_count(a, c) == 1) {
            // Julia 1.8 `const` fields in a mutable struct.
            int f = child_id(a, c, 0);
            if (syntax_node(a, f)->k == JULIA_LSP_NODE_DColon && child_count(a, f) == 2) {
                read_expression(a, child_id(a, f, 1), ss);
                f = child_id(a, f, 0);
            }
            if (is_identifier(a, f)) field = f;
        } else {
            statement(a, c, ss);
            continue;
        }
        if (field >= 0) {
            StrView fname = identifier_name(a, field);
            bool added;
            strmap_put(&fields, fname, &added);
            if (!added) {
                Str message = str_from(SV_LIT("duplicate field name: \""));
                str_append(&message, fname);
                str_append(&message, SV_LIT("\" is not unique"));
                lowering(a, field, str_view(&message), SV_LIT("duplicate-field"), 0, 0);
                str_free(&message);
            }
        }
    }
    strmap_free(&fields);
}

static void type_decl(Analyzer *a, int node, int scope, JuliaLspVariableKind kind) {
    if (child_count(a, node) == 0) return;
    int head = child_id(a, node, 0);
    const int ts = new_scope(a, JL_SCOPE_STRUCT, scope, node);
    JuliaLspArguments tparams = ARRAY_INIT;
    if (syntax_node(a, head)->k == JULIA_LSP_NODE_Subtype && child_count(a, head) == 2) {
        read_expression(a, child_id(a, head, 1), ts);
        head = child_id(a, head, 0);
    }
    if (syntax_node(a, head)->k == JULIA_LSP_NODE_Curly && child_count(a, head) >= 1) {
        for (uint32_t k = 1; k < child_count(a, head); ++k) type_params(a, child_id(a, head, k), ts, &tparams);
        head = child_id(a, head, 0);
    }
    if (is_identifier(a, head)) {
        StrView name = identifier_name(a, head);
        const int v = assign(a, scope, head, name, kind, node);
        variable_at(a, v)->kind = kind;
        occur(a, head, name, v, true, true, scope);
    }
    for (uint32_t k = 1; k < child_count(a, node); ++k) read_expression(a, child_id(a, node, k), scope);  // primitive's bits
    julia_lsp_arguments_free(&tparams);
}

static void scoped_statement(Analyzer *a, int node, int scope) {
    const JuliaLspAssignment analysis = assignment_context(a);
    julia_lsp_scoped_statement(&analysis, node, scope, &a->loop_depth, &a->pending_reads,
                               body_callback, statement_callback);
}

// ---- resolution --------------------------------------------------------------

static void queue_read(Analyzer *a, JuliaLspPendingReads *queue, int node, int scope, StrView name) {
    julia_lsp_pending_read_add(queue, syntax_node(a, node)->b, syntax_node(a, node)->e, scope, name);
}

// ---- diagnostics ----------------------------------------------------------------

static void lowering(Analyzer *a, int node, StrView msg, StrView code, uint32_t b, uint32_t e) {
    // Macro arguments may never be lowered as written.
    if (a->doc->diags.syntax_errors || a->macro_depth > 0) return;
    if (node >= 0) {
        b = syntax_node(a, node)->b;
        e = syntax_node(a, node)->e;
    }
    julia_lsp_diagnostic_add(&a->doc->diags, &a->doc->source, b, e, 1,
                             code, msg, false);
}

static void run(Analyzer *a) {
    new_scope(a, JL_SCOPE_MODULE, -1, -1);
    if (a->doc->syntax.root >= 0) statement(a, a->doc->syntax.root, 0);
    julia_lsp_resolve_reads(&a->pending_reads, 0, &a->doc->scopes, &a->doc->vars, &a->doc->occs);
    julia_lsp_resolve_reads(&a->soft_reads, 0, &a->doc->scopes, &a->doc->vars, NULL);
    julia_lsp_resolve_reads(&a->pending_macros, 0, &a->doc->scopes, &a->doc->vars, &a->doc->occs);
    julia_lsp_occurrences_sort(&a->doc->occs);
}

void julia_lsp_analyze_document(JuliaWireDocument *document, JuliaLspLintFacts *facts) {
    Analyzer analyzer = {.doc = document, .lint = facts};
    run(&analyzer);
    julia_lsp_pending_reads_free(&analyzer.pending_reads);
    julia_lsp_pending_reads_free(&analyzer.pending_macros);
    julia_lsp_pending_reads_free(&analyzer.soft_reads);
}
