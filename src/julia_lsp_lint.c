#include "julia_lsp_lint.h"

#include <ctype.h>

enum { WARNING = 2, INFORMATION = 3, HINT = 4, INFIX_FLAG = 1u << 3 };

void julia_lsp_lint_facts_init(JuliaLspLintFacts *facts) {
    *facts = (JuliaLspLintFacts){0};
    strmap_init(&facts->maybe_defined, sizeof(bool));
}

void julia_lsp_lint_facts_free(JuliaLspLintFacts *facts) {
    array_free(&facts->arguments);
    array_free(&facts->unused_type_params);
    for (size_t i = 0; i < facts->soft_assignments.len; ++i) str_free(&facts->soft_assignments.items[i].name);
    array_free(&facts->soft_assignments);
    strmap_free(&facts->maybe_defined);
}

void julia_lsp_lint_add_arguments(JuliaLspLintFacts *facts, int scope, const int *vars, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        JuliaLspLintArgument item = {scope, vars[i]};
        array_push(&facts->arguments, item);
    }
}

void julia_lsp_lint_add_type_param(JuliaLspLintFacts *facts, int var) {
    array_push(&facts->unused_type_params, var);
}

void julia_lsp_lint_add_soft_assignment(JuliaLspLintFacts *facts, int node, int scope, StrView name) {
    JuliaLspSoftAssignment item = {node, scope, str_from(name)};
    array_push(&facts->soft_assignments, item);
}

static void variable_lint(const JuliaLspNavigation *nav, JuliaLspDiagnosticsStore *store, const JuliaLspVariable *var,
                          int severity, StrView code, StrView prefix, StrView suffix, bool unnecessary) {
    Str message = str_from(prefix);
    str_append(&message, str_view(&var->name));
    str_append(&message, suffix);
    julia_lsp_diagnostic_add(store, nav->source, var->b, var->e, severity, code, str_view(&message), unnecessary);
    str_free(&message);
}

static void unused_bindings(const JuliaLspNavigation *nav, const JuliaLspLintFacts *facts,
                            JuliaLspDiagnosticsStore *store) {
    for (size_t i = 0; i < nav->vars->len; ++i) {
        const JuliaLspVariable *var = &nav->vars->items[i];
        if (var->underscore || var->reads > 0 || var->from_macro || var->destructured) continue;
        const JuliaLspScope *scope = &nav->scopes->items[var->scope];
        if (scope->has_eval || scope->kind == JL_SCOPE_MODULE) continue;
        if (var->kind == JL_VAR_LOCAL || var->kind == JL_VAR_LET_VAR)
            variable_lint(nav, store, var, WARNING, SV_LIT("unused-local"), SV_LIT("local variable `"),
                          SV_LIT("` is assigned but never used"), true);
    }
    for (size_t i = 0; i < facts->arguments.len; ++i) {
        JuliaLspLintArgument item = facts->arguments.items[i];
        if (nav->scopes->items[item.scope].has_eval) continue;
        const JuliaLspVariable *var = &nav->vars->items[item.variable];
        // Typed arguments are for dispatch, and splats can be catch-alls.
        if (var->underscore || var->reads > 0 || !var->name.len || var->type.len || var->splat) continue;
        variable_lint(nav, store, var, HINT, SV_LIT("unused-argument"), SV_LIT("argument `"), SV_LIT("` is never used"), true);
    }
    for (size_t i = 0; i < facts->unused_type_params.len; ++i) {
        const JuliaLspVariable *var = &nav->vars->items[facts->unused_type_params.items[i]];
        variable_lint(nav, store, var, WARNING, SV_LIT("unused-type-parameter"),
                      SV_LIT("method definition declares type variable "), SV_LIT(" but does not use it"), false);
    }
}

static bool equals_no_case(StrView a, StrView b) {
    if (a.len != b.len) return false;
    for (size_t i = 0; i < a.len; ++i)
        if (tolower((unsigned char)a.ptr[i]) != tolower((unsigned char)b.ptr[i])) return false;
    return true;
}

static int edit_distance(StrView a, StrView b, int cap) {
    size_t difference = a.len > b.len ? a.len - b.len : b.len - a.len;
    if (difference > (size_t)cap) return cap + 1;
    int *rows = xmalloc(xmul(xmul(b.len + 1, 2), sizeof(*rows)));
    int *previous = rows, *current = rows + b.len + 1;
    for (size_t j = 0; j <= b.len; ++j) previous[j] = (int)j;
    int result = cap + 1;
    for (size_t i = 1; i <= a.len; ++i) {
        current[0] = (int)i;
        int best = current[0];
        for (size_t j = 1; j <= b.len; ++j) {
            int distance = previous[j] + 1;
            if (current[j - 1] + 1 < distance) distance = current[j - 1] + 1;
            int substitution = previous[j - 1] + (a.ptr[i - 1] != b.ptr[j - 1]);
            if (substitution < distance) distance = substitution;
            current[j] = distance;
            if (distance < best) best = distance;
        }
        if (best > cap) goto done;
        int *swap = previous;
        previous = current;
        current = swap;
    }
    result = previous[b.len];
done:
    free(rows);
    return result;
}

static bool builtin_name(StrView name) {
    static const char *const names[] = {
        "nothing", "missing", "true", "false", "ccall", "cglobal", "llvmcall", "Base", "Core", "Main", "new",
        "__source__", "__module__", "end", "begin", "isdefined", "Vararg", "Union", "Any", "Tuple", "NamedTuple",
        "var", "include", "eval", "ans", "err", "splatnew", "__init__", "Expr", "Symbol", "@__dot__", "@__MODULE__",
        "@__FILE__", "@__LINE__", "@__DIR__", "@doc", "@cmd", "@int128_str", "@uint128_str", "@big_str",
        "@generated", "@goto", "@label",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i)
        if (sv_eq_cstr(name, names[i])) return true;
    return false;
}

static StrView near_binding(const JuliaLspScopes *scopes, int scope, StrView name) {
    StrView best = SV_LIT("");
    int best_distance = 3;
    for (int id = scope; id >= 0; id = scopes->items[id].parent) {
        const JuliaLspScope *current = &scopes->items[id];
        for (size_t i = 0; i < strmap_len(&current->names); ++i) {
            StrView candidate = strmap_key_at(&current->names, i);
            if (candidate.len < 3 || sv_eq(candidate, name)) continue;
            int distance = edit_distance(name, candidate, 2);
            if (distance < best_distance || (distance == best_distance && sv_cmp(candidate, best) < 0)) {
                best = candidate;
                best_distance = distance;
            }
        }
        if (current->kind == JL_SCOPE_MODULE) break;
    }
    if (best_distance > 1 && name.len < 6) return SV_LIT("");
    return best;
}

static void undefined_names(const JuliaLspNavigation *nav, const JuliaLspLintFacts *facts,
                            JuliaLspDiagnosticsStore *store) {
    StrMap reported;
    strmap_init(&reported, sizeof(bool));
    for (size_t i = 0; i < nav->occurrences->len; ++i) {
        const JuliaLspOccurrence *occ = &nav->occurrences->items[i];
        if (occ->var >= 0 || occ->def || occ->write) continue;
        StrView name = str_view(&occ->name);
        if (name.len < 3 || name.ptr[0] == '@' || builtin_name(name) || strmap_has(&facts->maybe_defined, name)) continue;
        int module = nav->scopes->items[occ->scope].module;
        const JuliaLspScope *scope = &nav->scopes->items[module];
        // The names are knowable only in explicit modules without dynamically loaded names.
        if (scope->parent < 0 || scope->opaque || scope->unknown_usings.len || julia_lsp_scoped_vocab(nav, module, name))
            continue;
        StrView best = near_binding(nav->scopes, occ->scope, name);
        if (!best.len || equals_no_case(name, best)) continue;

        Str key = str_from(name);
        str_appendf(&key, "@%u", occ->b);
        bool added;
        strmap_put(&reported, str_view(&key), &added);
        str_free(&key);
        if (!added) continue;

        Str message = str_from(SV_LIT("`"));
        str_append(&message, name);
        str_append(&message, SV_LIT("` is not defined; did you mean `"));
        str_append(&message, best);
        str_append(&message, SV_LIT("`?"));
        julia_lsp_diagnostic_add(store, nav->source, occ->b, occ->e, WARNING, SV_LIT("undefined-name"),
                                 str_view(&message), false);
        str_free(&message);
    }
    strmap_free(&reported);
}

static void soft_assignments(const JuliaLspNavigation *nav, const JuliaLspLintFacts *facts,
                             JuliaLspDiagnosticsStore *store) {
    for (size_t i = 0; i < facts->soft_assignments.len; ++i) {
        const JuliaLspSoftAssignment *assignment = &facts->soft_assignments.items[i];
        StrView name = str_view(&assignment->name);
        int module = nav->scopes->items[assignment->scope].module;
        int binding = julia_lsp_scope_binding(&nav->scopes->items[module], name);
        if (binding < 0) continue;
        JuliaLspVariableKind kind = nav->vars->items[binding].kind;
        if (kind != JL_VAR_GLOBAL && kind != JL_VAR_CONST) continue;

        Str message = str_from(SV_LIT("assignment to `"));
        str_append(&message, name);
        str_append(&message, SV_LIT("` in soft scope is ambiguous because a global variable by the same name exists: `"));
        str_append(&message, name);
        str_append(&message, SV_LIT("` will be treated as a new local. Disambiguate by using `local "));
        str_append(&message, name);
        str_append(&message, SV_LIT("` to suppress this warning or `global "));
        str_append(&message, name);
        str_append(&message, SV_LIT("` to assign to the existing global variable."));
        const JuliaLspNode *node = &nav->syntax->nodes.items[assignment->node];
        julia_lsp_diagnostic_add(store, nav->source, node->b, node->e, WARNING, SV_LIT("soft-scope"),
                                 str_view(&message), false);
        str_free(&message);
    }
}

static const JuliaLspNode *child(const JuliaLspSyntax *syntax, const JuliaLspNode *node, uint32_t index) {
    return &syntax->nodes.items[syntax->kids.items[node->kid0 + index]];
}

static bool spells(const JuliaLspNode *node, StrView text, const char *word) {
    return sv_eq_cstr(sv_sub(text, node->b, node->e - node->b), word);
}

static void compare_nothing(const JuliaLspNavigation *nav, StrView text, JuliaLspDiagnosticsStore *store) {
    const JuliaLspSyntax *syntax = nav->syntax;
    for (size_t i = 0; i < syntax->nodes.len; ++i) {
        const JuliaLspNode *node = &syntax->nodes.items[i];
        if (node->k != JULIA_LSP_NODE_Call || node->nkid != 3 || !(node->flags & INFIX_FLAG)) continue;
        const JuliaLspNode *op = child(syntax, node, 1);
        bool equality = spells(op, text, "==");
        if (!equality && !spells(op, text, "!=")) continue;
        if (!spells(child(syntax, node, 0), text, "nothing") && !spells(child(syntax, node, 2), text, "nothing")) continue;
        Str message = STR_INIT;
        str_appendf(&message, "comparison with `nothing`: use `%s` or `isnothing` (`==` may call a user-defined method)",
                    equality ? "===" : "!==");
        julia_lsp_diagnostic_add(store, nav->source, node->b, node->e, INFORMATION, SV_LIT("compare-nothing"),
                                 str_view(&message), false);
        str_free(&message);
    }
}

static bool can_reach_tail(const JuliaLspSyntax *syntax, const JuliaLspNode *block, uint32_t start, StrView text) {
    for (uint32_t i = start; i < block->nkid; ++i) {
        const JuliaLspNode *node = child(syntax, block, i);
        if (node->k == JULIA_LSP_NODE_MacroCall && node->nkid && spells(child(syntax, node, 0), text, "@label"))
            return true;
    }
    for (int id = block->parent; id >= 0; id = syntax->nodes.items[id].parent)
        if (syntax->nodes.items[id].k == JULIA_LSP_NODE_Quote) return true;
    return false;
}

static void unreachable_code(const JuliaLspNavigation *nav, StrView text, JuliaLspDiagnosticsStore *store) {
    const JuliaLspSyntax *syntax = nav->syntax;
    for (size_t i = 0; i < syntax->nodes.len; ++i) {
        const JuliaLspNode *block = &syntax->nodes.items[i];
        if (block->k != JULIA_LSP_NODE_Block) continue;
        for (uint32_t k = 0; k + 1 < block->nkid; ++k) {
            const JuliaLspNode *node = child(syntax, block, k);
            bool stops = node->k == JULIA_LSP_NODE_Return || node->k == JULIA_LSP_NODE_Break ||
                         node->k == JULIA_LSP_NODE_Continue ||
                         (node->k == JULIA_LSP_NODE_Call && node->nkid && spells(child(syntax, node, 0), text, "throw"));
            if (!stops) continue;
            if (!can_reach_tail(syntax, block, k + 1, text))
                julia_lsp_diagnostic_add(store, nav->source, child(syntax, block, k + 1)->b,
                                         child(syntax, block, block->nkid - 1)->e, HINT,
                                         SV_LIT("unreachable"), SV_LIT("unreachable code"), true);
            break;
        }
    }
}

void julia_lsp_lint_run(const JuliaLspNavigation *nav, const JuliaLspLintFacts *facts, JuliaLspDiagnosticsStore *store) {
    if (store->syntax_errors) return;
    unused_bindings(nav, facts, store);
    undefined_names(nav, facts, store);
    soft_assignments(nav, facts, store);
    StrView text = str_view(&nav->source->text);
    compare_nothing(nav, text, store);
    unreachable_code(nav, text, store);
    julia_lsp_diagnostics_sort(store);
}

static int child_id(const JuliaLspSyntax *syntax, const JuliaLspNode *node, uint32_t index) {
    return (int)syntax->kids.items[node->kid0 + index];
}

static bool is_identifier(const JuliaLspNode *node) {
    return node->k == JULIA_LSP_NODE_Ident || node->k == JULIA_LSP_NODE_Var;
}

static int function_name(const JuliaLspSyntax *syntax, int id) {
    while (id >= 0) {
        const JuliaLspNode *node = &syntax->nodes.items[id];
        if (node->k == JULIA_LSP_NODE_Where || node->k == JULIA_LSP_NODE_DColon) {
            if (!node->nkid || (node->k == JULIA_LSP_NODE_DColon && node->nkid == 1)) return -1;
            id = child_id(syntax, node, 0);
            continue;
        }
        if (node->k == JULIA_LSP_NODE_Call) {
            if (!node->nkid) return -1;
            id = child_id(syntax, node, 0);
        }
        return is_identifier(&syntax->nodes.items[id]) ? id : -1;
    }
    return -1;
}

static void collect_assignments(const JuliaLspSyntax *syntax, StrView text, int id,
                                JuliaLspTargetNodes *targets, StrMap *globals) {
    if (id < 0) return;
    const JuliaLspNode *node = &syntax->nodes.items[id];
    switch (node->k) {
    case JULIA_LSP_NODE_Function:
        if (node->nkid) {
            int name = function_name(syntax, child_id(syntax, node, 0));
            if (name >= 0) array_push(targets, name);
        }
        return;
    case JULIA_LSP_NODE_Macro: case JULIA_LSP_NODE_Arrow: case JULIA_LSP_NODE_Do:
    case JULIA_LSP_NODE_Struct: case JULIA_LSP_NODE_Module: case JULIA_LSP_NODE_Let:
    case JULIA_LSP_NODE_For: case JULIA_LSP_NODE_While: case JULIA_LSP_NODE_Try:
    case JULIA_LSP_NODE_Comprehension: case JULIA_LSP_NODE_Generator: case JULIA_LSP_NODE_Quote:
    case JULIA_LSP_NODE_Local:
        return;
    case JULIA_LSP_NODE_Global:
        for (uint32_t i = 0; i < node->nkid; ++i) {
            int name = child_id(syntax, node, i);
            const JuliaLspNode *value = &syntax->nodes.items[name];
            if (value->k == JULIA_LSP_NODE_Assign && value->nkid) {
                name = child_id(syntax, value, 0);
                value = &syntax->nodes.items[name];
            }
            if (value->k == JULIA_LSP_NODE_DColon && value->nkid) {
                name = child_id(syntax, value, 0);
                value = &syntax->nodes.items[name];
            }
            if (is_identifier(value)) strmap_put(globals, julia_lsp_syntax_name(syntax, text, name), NULL);
        }
        return;
    case JULIA_LSP_NODE_Assign:
        if (node->nkid == 2) {
            int lhs = child_id(syntax, node, 0);
            const JuliaLspNode *target = &syntax->nodes.items[lhs];
            if (target->k == JULIA_LSP_NODE_Call || target->k == JULIA_LSP_NODE_Where ||
                (target->k == JULIA_LSP_NODE_DColon && target->nkid == 2 &&
                 child(syntax, target, 0)->k == JULIA_LSP_NODE_Call)) {
                int name = function_name(syntax, lhs);
                if (name >= 0) array_push(targets, name);
            } else {
                julia_lsp_assignment_targets(syntax, lhs, targets);
            }
            collect_assignments(syntax, text, child_id(syntax, node, 1), targets, globals);
        }
        return;
    case JULIA_LSP_NODE_OpAssign:
        if (node->nkid && is_identifier(child(syntax, node, 0))) {
            int name = child_id(syntax, node, 0);
            array_push(targets, name);
        }
        for (uint32_t i = 1; i < node->nkid; ++i)
            collect_assignments(syntax, text, child_id(syntax, node, i), targets, globals);
        return;
    case JULIA_LSP_NODE_Call: case JULIA_LSP_NODE_DotCall: case JULIA_LSP_NODE_Tuple:
        for (uint32_t i = 0; i < node->nkid; ++i) {
            int argument = child_id(syntax, node, i);
            const JuliaLspNode *value = &syntax->nodes.items[argument];
            if (value->k == JULIA_LSP_NODE_Assign && value->nkid == 2)
                collect_assignments(syntax, text, child_id(syntax, value, 1), targets, globals);
            else if (value->k != JULIA_LSP_NODE_Parameters)
                collect_assignments(syntax, text, argument, targets, globals);
        }
        return;
    default:
        for (uint32_t i = 0; i < node->nkid; ++i)
            collect_assignments(syntax, text, child_id(syntax, node, i), targets, globals);
        return;
    }
}

static bool under_macro(const JuliaLspSyntax *syntax, int node, int top) {
    for (int id = syntax->nodes.items[node].parent; id >= 0 && id != top; id = syntax->nodes.items[id].parent)
        if (syntax->nodes.items[id].k == JULIA_LSP_NODE_MacroCall) return true;
    return false;
}

void julia_lsp_prebind_locals(const JuliaLspSyntax *syntax, StrView text, JuliaLspScopes *scopes,
                             JuliaLspVariables *vars, JuliaLspLintFacts *facts,
                             int node, int scope, bool permit_soft_scope_warning) {
    JuliaLspScope *current = &scopes->items[scope];
    if (current->kind == JL_SCOPE_MODULE) return;

    JuliaLspTargetNodes targets = ARRAY_INIT;
    StrMap globals;
    strmap_init(&globals, sizeof(bool));
    collect_assignments(syntax, text, node, &targets, &globals);

    bool warn = permit_soft_scope_warning && current->kind == JL_SCOPE_SOFT && current->parent >= 0 &&
                scopes->items[current->parent].kind == JL_SCOPE_MODULE;
    for (size_t i = 0; i < targets.len; ++i) {
        int id = targets.items[i];
        StrView name = julia_lsp_syntax_name(syntax, text, id);
        if (strmap_has(&globals, name) || julia_lsp_scope_binding(current, name) >= 0 ||
            julia_lsp_enclosing_local(scopes, scope, name) >= 0) continue;
        if (warn && !under_macro(syntax, id, node)) julia_lsp_lint_add_soft_assignment(facts, id, scope, name);
        const JuliaLspNode *target = &syntax->nodes.items[id];
        julia_lsp_bind_variable(scopes, vars, scope, name, JL_VAR_LOCAL, target->b, target->e, -1);
    }

    strmap_free(&globals);
    julia_lsp_target_nodes_free(&targets);
}
