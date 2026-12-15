#include "julia_lsp_navigation.h"

#include <ctype.h>

#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "julia_lsp_outline.h"
#include "julia_parse_kinds.h"

int julia_lsp_variable_add(JuliaLspVariables *vars, StrView name, JuliaLspVariableKind kind,
                           int scope, uint32_t begin, uint32_t end, int definition) {
    JuliaLspVariable var = {
        .name = str_from(name), .kind = kind, .scope = scope, .b = begin, .e = end,
        .underscore = name.len && name.ptr[0] == '_',
    };
    julia_lsp_variable_add_definition(&var, definition);
    int id = (int)vars->len;
    array_push(vars, var);
    return id;
}

int julia_lsp_variable_clone(JuliaLspVariables *vars, int id, uint32_t begin, uint32_t end) {
    const JuliaLspVariable *original = &vars->items[id];
    JuliaLspVariable var = *original;
    var.name = str_from(str_view(&original->name));
    var.type = str_from(str_view(&original->type));
    var.b = begin;
    var.e = end;
    var.declared_local = false;
    var.defs.items = NULL;
    var.defs.len = 0;
    var.defs.cap = 0;
    for (size_t i = 0; i < original->defs.len; ++i) array_push(&var.defs, original->defs.items[i]);
    int clone = (int)vars->len;
    array_push(vars, var);
    return clone;
}

void julia_lsp_variable_add_definition(JuliaLspVariable *var, int definition) {
    if (definition >= 0) array_push(&var->defs, definition);
}

void julia_lsp_variables_free(JuliaLspVariables *vars) {
    for (size_t i = 0; i < vars->len; ++i) {
        JuliaLspVariable *var = &vars->items[i];
        str_free(&var->name);
        str_free(&var->type);
        array_free(&var->defs);
    }
    array_free(vars);
}

const JuliaPackage *julia_lsp_package_named(const JuliaLspPackages *packages, StrView name) {
    for (size_t i = 0; i < packages->len; ++i)
        if (sv_eq_cstr(name, julia_package_name(packages->items[i]))) return packages->items[i];
    return NULL;
}

void julia_lsp_package_add(JuliaLspPackages *packages, StrView name, const JuliaPackage *package) {
    if (julia_lsp_package_named(packages, name)) julia_package_release(package);
    else array_push(packages, package);
}

void julia_lsp_packages_free(JuliaLspPackages *packages) {
    for (size_t i = 0; i < packages->len; ++i) julia_package_release(packages->items[i]);
    array_free(packages);
}

int julia_lsp_enclosing_local(const JuliaLspScopes *scopes, int scope, StrView name) {
    for (int id = scopes->items[scope].parent; id >= 0; id = scopes->items[id].parent) {
        if (scopes->items[id].kind == JL_SCOPE_MODULE) break;
        int binding = julia_lsp_scope_binding(&scopes->items[id], name);
        if (binding >= 0) return binding;
    }
    return -1;
}

int julia_lsp_bind_variable(JuliaLspScopes *scopes, JuliaLspVariables *vars, int scope, StrView name,
                           JuliaLspVariableKind kind, uint32_t begin, uint32_t end, int definition) {
    int id = julia_lsp_variable_add(vars, name, kind, scope, begin, end, definition);
    julia_lsp_scope_bind(&scopes->items[scope], name, id);
    return id;
}

int julia_lsp_assign_variable(JuliaLspScopes *scopes, JuliaLspVariables *vars, int scope, StrView name,
                             JuliaLspVariableKind kind, uint32_t begin, uint32_t end, int definition) {
    const JuliaLspScope *current = &scopes->items[scope];
    int binding = julia_lsp_scope_binding(current, name);
    if (binding >= 0) {
        julia_lsp_variable_add_definition(&vars->items[binding], definition);
        return binding;
    }
    if (current->kind != JL_SCOPE_MODULE) {
        int outer = julia_lsp_enclosing_local(scopes, scope, name);
        if (outer >= 0) return outer;
    } else if (kind == JL_VAR_LOCAL) {
        kind = JL_VAR_GLOBAL;
    }
    return julia_lsp_bind_variable(scopes, vars, scope, name, kind, begin, end, definition);
}

static bool identifier_node(const JuliaLspSyntax *syntax, int node) {
    JuliaLspNodeKind kind = syntax->nodes.items[node].k;
    return kind == JULIA_LSP_NODE_Ident || kind == JULIA_LSP_NODE_Var;
}

void julia_lsp_assignment_targets(const JuliaLspSyntax *syntax, int lhs, JuliaLspTargetNodes *targets) {
    const JuliaLspNode *node = &syntax->nodes.items[lhs];
    if (identifier_node(syntax, lhs)) {
        array_push(targets, lhs);
        return;
    }
    if (node->k == JULIA_LSP_NODE_Tuple || node->k == JULIA_LSP_NODE_Parameters || node->k == JULIA_LSP_NODE_Parens) {
        for (uint32_t i = 0; i < node->nkid; ++i)
            julia_lsp_assignment_targets(syntax, (int)syntax->kids.items[node->kid0 + i], targets);
    } else if ((node->k == JULIA_LSP_NODE_DColon && node->nkid == 2) ||
               (node->k == JULIA_LSP_NODE_Splat && node->nkid == 1) ||
               (node->k == JULIA_LSP_NODE_Curly && node->nkid)) {
        julia_lsp_assignment_targets(syntax, (int)syntax->kids.items[node->kid0], targets);
    }
}

void julia_lsp_target_nodes_free(JuliaLspTargetNodes *targets) { array_free(targets); }

static void bind_assignment(const JuliaLspAssignment *a, int lhs, int scope, JuliaLspVariableKind kind,
                             int definition, bool destructured) {
    const JuliaLspNode *node = &a->syntax->nodes.items[lhs];
    if (identifier_node(a->syntax, lhs)) {
        StrView name = julia_lsp_syntax_name(a->syntax, a->text, lhs);
        int binding = julia_lsp_assign_variable(a->scopes, a->vars, scope, name, kind, node->b, node->e, definition);
        JuliaLspVariable *var = &a->vars->items[binding];
        if (destructured) var->destructured = true;
        if (a->inside_macro && !var->reads && !var->writes) var->from_macro = true;
        julia_lsp_record_occurrence(a->occurrences, a->vars, node->b, node->e, binding, scope, false, true, name);
        return;
    }

    const uint32_t *kids = node->nkid ? a->syntax->kids.items + node->kid0 : NULL;
    if (node->k == JULIA_LSP_NODE_DColon && node->nkid == 2) {
        int target = (int)kids[0], annotation = (int)kids[1];
        bind_assignment(a, target, scope, kind, definition, destructured);
        a->read(a->context, annotation, scope);
        if (identifier_node(a->syntax, target)) {
            StrView name = julia_lsp_syntax_name(a->syntax, a->text, target);
            int binding = julia_lsp_scope_lookup(a->scopes, scope, name);
            const JuliaLspNode *type = &a->syntax->nodes.items[annotation];
            if (binding >= 0) str_set(&a->vars->items[binding].type, sv_sub(a->text, type->b, type->e - type->b));
        }
    } else if (node->k == JULIA_LSP_NODE_Tuple || node->k == JULIA_LSP_NODE_Parens || node->k == JULIA_LSP_NODE_Parameters) {
        for (uint32_t i = 0; i < node->nkid; ++i)
            bind_assignment(a, (int)kids[i], scope, kind, definition, true);
    } else if ((node->k == JULIA_LSP_NODE_Splat && node->nkid == 1) ||
               (node->k == JULIA_LSP_NODE_Curly && node->nkid && identifier_node(a->syntax, (int)kids[0]))) {
        bind_assignment(a, (int)kids[0], scope, kind, definition, destructured);
    } else if (node->k == JULIA_LSP_NODE_Const || node->k == JULIA_LSP_NODE_Global || node->k == JULIA_LSP_NODE_Local) {
        julia_lsp_declaration(a, lhs, scope, node->k == JULIA_LSP_NODE_Global);
    } else {
        a->read(a->context, lhs, scope);
    }
}

void julia_lsp_bind_assignment(const JuliaLspAssignment *assignment, int lhs, int scope,
                               JuliaLspVariableKind kind, int definition) {
    bind_assignment(assignment, lhs, scope, kind, definition, false);
}

static int assignment_child(const JuliaLspSyntax *syntax, const JuliaLspNode *node, uint32_t index) {
    return (int)syntax->kids.items[node->kid0 + index];
}

static void named_declaration_error(const JuliaLspAssignment *a, int node, StrView name, StrView prefix,
                                    StrView suffix, const char *code) {
    Str message = str_from(prefix);
    str_append(&message, name);
    str_append(&message, suffix);
    const JuliaLspNode *target = &a->syntax->nodes.items[node];
    a->lowering(a->context, target->b, target->e, str_view(&message), code);
    str_free(&message);
}

static void declaration_conflict(const JuliaLspAssignment *a, int node, StrView name) {
    named_declaration_error(a, node, name, SV_LIT("variable \""), SV_LIT("\" declared both local and global"),
                            "local-global-conflict");
}

static int declare_global(const JuliaLspAssignment *a, int node, int scope, StrView name, int definition) {
    JuliaLspScope *current = &a->scopes->items[scope];
    const JuliaLspNode *target = &a->syntax->nodes.items[node];
    if (current->kind != JL_SCOPE_MODULE) {
        int binding = julia_lsp_scope_binding(current, name);
        if (binding >= 0 && a->vars->items[binding].kind == JL_VAR_ARGUMENT)
            a->lowering(a->context, target->b, target->e, SV_LIT("misplaced \"global\" declaration"), "global-argument");
        else if (binding >= 0 && a->vars->items[binding].declared_local)
            declaration_conflict(a, node, name);
    }
    int module = current->module;
    int binding = julia_lsp_scope_binding(&a->scopes->items[module], name);
    if (binding < 0) {
        binding = julia_lsp_bind_variable(a->scopes, a->vars, module, name, JL_VAR_GLOBAL,
                                          target->b, target->e, definition);
    }
    if (current->kind != JL_SCOPE_MODULE) {
        julia_lsp_scope_bind(current, name, binding);
        strmap_put(&current->declared_globals, name, NULL);
    }
    return binding;
}

static int declare_local(const JuliaLspAssignment *a, int node, int scope, StrView name) {
    JuliaLspScope *current = &a->scopes->items[scope];
    bool local = current->kind != JL_SCOPE_MODULE;
    if (local && strmap_has(&current->declared_globals, name)) declaration_conflict(a, node, name);
    int binding = julia_lsp_scope_binding(current, name);
    if (binding >= 0 && a->vars->items[binding].kind == JL_VAR_ARGUMENT && current->kind == JL_SCOPE_FUNCTION)
        named_declaration_error(a, node, name, SV_LIT("local variable name \""),
                                SV_LIT("\" conflicts with an argument"), "local-argument-conflict");
    else if (binding < 0 || a->vars->items[binding].scope != scope) {
        const JuliaLspNode *target = &a->syntax->nodes.items[node];
        binding = julia_lsp_bind_variable(a->scopes, a->vars, scope, name, local ? JL_VAR_LOCAL : JL_VAR_GLOBAL,
                                          target->b, target->e, -1);
    }
    a->vars->items[binding].declared_local = true;
    return binding;
}

void julia_lsp_declaration(const JuliaLspAssignment *a, int id, int scope, bool global) {
    const JuliaLspSyntax *syntax = a->syntax;
    const JuliaLspNode *node = &syntax->nodes.items[id];
    JuliaLspTargetNodes targets = ARRAY_INIT;
    for (uint32_t i = 0; i < node->nkid; ++i) {
        int child = assignment_child(syntax, node, i);
        const JuliaLspNode *item = &syntax->nodes.items[child];
        int rhs = -1;
        if (item->k == JULIA_LSP_NODE_Assign && item->nkid == 2) {
            int lhs = assignment_child(syntax, item, 0);
            rhs = assignment_child(syntax, item, 1);
            item = &syntax->nodes.items[lhs];
            if (item->k == JULIA_LSP_NODE_Call || item->k == JULIA_LSP_NODE_Where) {
                a->method(a->context, child, lhs, rhs, scope, global ? a->scopes->items[scope].module : -1);
                continue;
            }
            child = lhs;
            a->read(a->context, rhs, scope);
        }
        targets.len = 0;
        julia_lsp_assignment_targets(syntax, child, &targets);
        if (item->k == JULIA_LSP_NODE_DColon && item->nkid == 2)
            a->read(a->context, assignment_child(syntax, item, 1), scope);

        for (size_t j = 0; j < targets.len; ++j) {
            int target = targets.items[j];
            StrView name = julia_lsp_syntax_name(syntax, a->text, target);
            int var = global ? declare_global(a, target, scope, name, rhs >= 0 ? id : -1)
                             : declare_local(a, target, scope, name);
            const JuliaLspNode *entry = &syntax->nodes.items[target];
            julia_lsp_record_occurrence(a->occurrences, a->vars, entry->b, entry->e, var, scope, rhs < 0, rhs >= 0, name);
        }
    }
    julia_lsp_target_nodes_free(&targets);
}

void julia_lsp_argument(const JuliaLspAssignment *a, int id, int scope, JuliaLspArguments *args,
                        JuliaLspVariableKind kind) {
    const JuliaLspSyntax *syntax = a->syntax;
    const JuliaLspNode *node = &syntax->nodes.items[id];
    if (identifier_node(syntax, id)) {
        StrView name = julia_lsp_syntax_name(syntax, a->text, id);
        int previous = julia_lsp_scope_binding(&a->scopes->items[scope], name);
        int var;
        if (previous >= 0 && a->vars->items[previous].scope == scope &&
            a->vars->items[previous].kind != JL_VAR_TYPE_PARAM)
            var = julia_lsp_variable_clone(a->vars, previous, node->b, node->e);
        else
            var = julia_lsp_bind_variable(a->scopes, a->vars, scope, name, kind, node->b, node->e, -1);
        julia_lsp_record_occurrence(a->occurrences, a->vars, node->b, node->e, var, scope, true, true, name);
        array_push(args, var);
        return;
    }

    switch (node->k) {
    case JULIA_LSP_NODE_DColon:
        if (node->nkid == 2) {
            int target = assignment_child(syntax, node, 0);
            int annotation = assignment_child(syntax, node, 1);
            julia_lsp_argument(a, target, scope, args, kind);
            a->read(a->context, annotation, scope);
            if (identifier_node(syntax, target) && args->len) {
                const JuliaLspNode *type = &syntax->nodes.items[annotation];
                int var = args->items[args->len - 1];
                str_set(&a->vars->items[var].type, sv_sub(a->text, type->b, type->e - type->b));
            }
        } else {
            for (uint32_t i = 0; i < node->nkid; ++i) a->read(a->context, assignment_child(syntax, node, i), scope);
        }
        return;
    case JULIA_LSP_NODE_Assign:
        if (node->nkid == 2) {
            a->read(a->context, assignment_child(syntax, node, 1), scope);
            julia_lsp_argument(a, assignment_child(syntax, node, 0), scope, args, kind);
        }
        return;
    case JULIA_LSP_NODE_Splat:
        if (node->nkid == 1) {
            size_t before = args->len;
            julia_lsp_argument(a, assignment_child(syntax, node, 0), scope, args, kind);
            if (args->len > before) a->vars->items[args->items[args->len - 1]].splat = true;
        }
        return;
    case JULIA_LSP_NODE_Parameters:
    case JULIA_LSP_NODE_Tuple:
    case JULIA_LSP_NODE_Parens:
        if (node->k == JULIA_LSP_NODE_Parameters) kind = JL_VAR_KW_ARGUMENT;
        for (uint32_t i = 0; i < node->nkid; ++i)
            julia_lsp_argument(a, assignment_child(syntax, node, i), scope, args, kind);
        return;
    case JULIA_LSP_NODE_MacroCall:
        if (node->nkid) a->read(a->context, assignment_child(syntax, node, 0), scope);
        for (uint32_t i = 1; i < node->nkid; ++i)
            julia_lsp_argument(a, assignment_child(syntax, node, i), scope, args, kind);
        return;
    case JULIA_LSP_NODE_Interp:
        for (uint32_t i = 0; i < node->nkid; ++i) a->read(a->context, assignment_child(syntax, node, i), scope);
        return;
    default:
        a->read(a->context, id, scope);
        return;
    }
}

void julia_lsp_check_duplicate_arguments(const JuliaLspAssignment *a, const JuliaLspArguments *args) {
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    for (size_t i = 0; i < args->len; ++i) {
        const JuliaLspVariable *var = &a->vars->items[args->items[i]];
        StrView name = str_view(&var->name);
        if (!name.len || sv_eq_cstr(name, "_")) continue;
        bool added;
        strmap_put(&seen, name, &added);
        if (added) continue;
        Str message = str_from(SV_LIT("function argument name not unique: \""));
        str_append(&message, name);
        str_push(&message, '"');
        a->lowering(a->context, var->b, var->e, str_view(&message), "duplicate-argument");
        str_free(&message);
    }
    strmap_free(&seen);
}

void julia_lsp_arguments_free(JuliaLspArguments *args) { array_free(args); }

static void note_keyword(const JuliaLspAssignment *a, const JuliaLspNode *call, int key, StrMap *seen) {
    StrView name = julia_lsp_syntax_name(a->syntax, a->text, key);
    bool added;
    strmap_put(seen, name, &added);
    if (added || call->k != JULIA_LSP_NODE_Call || !call->nkid) return;

    int callee = assignment_child(a->syntax, call, 0);
    const JuliaLspNode *node = &a->syntax->nodes.items[callee];
    StrView callee_name = identifier_node(a->syntax, callee) ? julia_lsp_syntax_name(a->syntax, a->text, callee)
                                                           : sv_sub(a->text, node->b, node->e - node->b);
    Str message = str_from(SV_LIT("keyword argument \""));
    str_append(&message, name);
    str_append(&message, SV_LIT("\" repeated in call to \""));
    str_append(&message, callee_name);
    str_push(&message, '"');
    const JuliaLspNode *target = &a->syntax->nodes.items[key];
    a->lowering(a->context, target->b, target->e, str_view(&message), "duplicate-keyword-argument");
    str_free(&message);
}

static void read_keyword(const JuliaLspAssignment *a, const JuliaLspNode *call, const JuliaLspNode *assign,
                         int scope, StrMap *seen) {
    int key = assignment_child(a->syntax, assign, 0);
    if (identifier_node(a->syntax, key)) note_keyword(a, call, key, seen);
    else a->read(a->context, key, scope);
    a->read(a->context, assignment_child(a->syntax, assign, 1), scope);
}

void julia_lsp_read_call(const JuliaLspAssignment *a, int id, int scope) {
    const JuliaLspNode *call = &a->syntax->nodes.items[id];
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    for (uint32_t i = 0; i < call->nkid; ++i) {
        int child = assignment_child(a->syntax, call, i);
        const JuliaLspNode *argument = &a->syntax->nodes.items[child];
        if (i && argument->k == JULIA_LSP_NODE_Assign && argument->nkid == 2) {
            read_keyword(a, call, argument, scope, &seen);
        } else if (argument->k == JULIA_LSP_NODE_Parameters) {
            for (uint32_t j = 0; j < argument->nkid; ++j) {
                int parameter = assignment_child(a->syntax, argument, j);
                const JuliaLspNode *item = &a->syntax->nodes.items[parameter];
                if (item->k == JULIA_LSP_NODE_Assign && item->nkid == 2) {
                    read_keyword(a, call, item, scope, &seen);
                } else {
                    // f(; x) passes x as x = x.
                    a->read(a->context, parameter, scope);
                    if (identifier_node(a->syntax, parameter)) note_keyword(a, call, parameter, &seen);
                }
            }
        } else {
            a->read(a->context, child, scope);
        }
    }
    strmap_free(&seen);
}

void julia_lsp_read_quote(const JuliaLspAssignment *a, int id, int scope) {
    const JuliaLspNode *quote = &a->syntax->nodes.items[id];
    for (uint32_t i = 0; i < quote->nkid; ++i) {
        int child = assignment_child(a->syntax, quote, i);
        if (quote->k == JULIA_LSP_NODE_Interp) a->read(a->context, child, scope);
        else julia_lsp_read_quote(a, child, scope);
    }
}

static bool interpolation_start(unsigned char c) { return c == '_' || isalpha(c) || c >= 0x80; }

static bool interpolation_byte(unsigned char c) { return interpolation_start(c) || isdigit(c) || c == '!'; }

static void interpolation_names(StrView text, int scope, JuliaLspPendingReads *reads) {
    for (size_t i = 0; i + 1 < text.len; ++i) {
        if (text.ptr[i] != '$') continue;
        size_t start = i + 1;
        if (text.ptr[start] == '(') {
            int depth = 0;
            size_t end = start;
            for (; end < text.len; ++end) {
                char c = text.ptr[end];
                if (c == '(') ++depth;
                else if (c == ')' && --depth == 0) break;
            }
            for (size_t at = start + 1; at < end;) {
                if (interpolation_start((unsigned char)text.ptr[at]) &&
                    !interpolation_byte((unsigned char)text.ptr[at - 1]) && text.ptr[at - 1] != '.') {
                    size_t next = at + 1;
                    while (next < end && interpolation_byte((unsigned char)text.ptr[next])) ++next;
                    julia_lsp_pending_read_add(reads, 0, 0, scope, sv_sub(text, at, next - at));
                    at = next;
                } else {
                    ++at;
                }
            }
            i = end;
        } else if (interpolation_start((unsigned char)text.ptr[start])) {
            size_t end = start + 1;
            while (end < text.len && interpolation_byte((unsigned char)text.ptr[end])) ++end;
            julia_lsp_pending_read_add(reads, 0, 0, scope, sv_sub(text, start, end - start));
            i = end - 1;
        }
    }
}

static void define_enum(const JuliaLspAssignment *a, int id, int scope) {
    const JuliaLspNode *node = &a->syntax->nodes.items[id];
    if (identifier_node(a->syntax, id)) {
        StrView name = julia_lsp_syntax_name(a->syntax, a->text, id);
        int module = a->scopes->items[scope].module;
        int var = julia_lsp_assign_variable(a->scopes, a->vars, module, name, JL_VAR_CONST, node->b, node->e, id);
        julia_lsp_record_occurrence(a->occurrences, a->vars, node->b, node->e, var, scope, true, true, name);
    } else if ((node->k == JULIA_LSP_NODE_DColon || node->k == JULIA_LSP_NODE_Assign) && node->nkid == 2) {
        define_enum(a, assignment_child(a->syntax, node, 0), scope);
        a->read(a->context, assignment_child(a->syntax, node, 1), scope);
    } else if (node->k == JULIA_LSP_NODE_Block) {
        for (uint32_t i = 0; i < node->nkid; ++i) define_enum(a, assignment_child(a->syntax, node, i), scope);
    }
}

void julia_lsp_macro_call(const JuliaLspAssignment *a, int id, int scope, bool statement,
                          int *depth, JuliaLspPendingReads *soft_reads, StrMap *maybe_defined,
                          void (*visit_statement)(void *context, int node, int scope)) {
    const JuliaLspNode *call = &a->syntax->nodes.items[id];
    if (!call->nkid) return;
    int head = assignment_child(a->syntax, call, 0);
    const JuliaLspNode *callee = &a->syntax->nodes.items[head];
    StrView name = sv_sub(a->text, callee->b, callee->e - callee->b);
    if (sv_starts_with(name, SV_LIT("@"))) name = sv_tail(name, 1);
    size_t dot = sv_rfind_char(name, '.');
    if (dot != SV_NPOS) name = sv_tail(name, dot + 1);
    if (sv_starts_with(name, SV_LIT("@"))) name = sv_tail(name, 1);

    a->read(a->context, head, scope);
    ++*depth;
    if (sv_eq_cstr(name, "eval")) {
        a->scopes->items[a->scopes->items[scope].module].opaque = true;
        julia_lsp_scope_mark_eval(a->scopes, scope);
    }
    if (sv_eq_cstr(name, "locals")) julia_lsp_scope_mark_eval(a->scopes, scope);
    if (sv_eq_cstr(name, "enum")) {
        for (uint32_t i = 1; i < call->nkid; ++i) define_enum(a, assignment_child(a->syntax, call, i), scope);
    } else if (!sv_eq_cstr(name, "goto") && !sv_eq_cstr(name, "label")) {
        if (callee->k == JULIA_LSP_NODE_StrMacroName || !strcmp(julia_kind_name(callee->kind), "core_@cmd")) {
            for (uint32_t i = 1; i < call->nkid; ++i) {
                const JuliaLspNode *argument = &a->syntax->nodes.items[assignment_child(a->syntax, call, i)];
                interpolation_names(sv_sub(a->text, argument->b, argument->e - argument->b), scope, soft_reads);
            }
        }
        for (uint32_t i = 1; i < call->nkid; ++i) {
            int argument = assignment_child(a->syntax, call, i);
            const JuliaLspNode *node = &a->syntax->nodes.items[argument];
            if (statement) {
                int binding = argument;
                if (node->k == JULIA_LSP_NODE_Call && node->nkid) binding = assignment_child(a->syntax, node, 0);
                if (identifier_node(a->syntax, binding))
                    strmap_put(maybe_defined, julia_lsp_syntax_name(a->syntax, a->text, binding), NULL);
            }
            visit_statement(a->context, argument, scope);
        }
    }
    --*depth;
}

static int scope_for_node(const JuliaLspAssignment *a, JuliaLspScopeKind kind, int parent, int id) {
    const JuliaLspNode *node = &a->syntax->nodes.items[id];
    return julia_lsp_scope_add(a->scopes, kind, parent, id, node->b, node->e);
}

static int bind_target(const JuliaLspAssignment *a, int id, int scope, JuliaLspVariableKind kind, int definition) {
    const JuliaLspNode *node = &a->syntax->nodes.items[id];
    StrView name = julia_lsp_syntax_name(a->syntax, a->text, id);
    return julia_lsp_bind_variable(a->scopes, a->vars, scope, name, kind, node->b, node->e, definition);
}

static void target_occurrence(const JuliaLspAssignment *a, int id, int var, int scope, bool def, bool write) {
    const JuliaLspNode *node = &a->syntax->nodes.items[id];
    julia_lsp_record_occurrence(a->occurrences, a->vars, node->b, node->e, var, scope, def, write,
                                 julia_lsp_syntax_name(a->syntax, a->text, id));
}

static void let_binding(const JuliaLspAssignment *a, int id, int scope, JuliaLspPendingReads *reads) {
    const JuliaLspNode *node = &a->syntax->nodes.items[id];
    if (node->k == JULIA_LSP_NODE_Assign && node->nkid == 2) {
        int lhs = assignment_child(a->syntax, node, 0), rhs = assignment_child(a->syntax, node, 1);
        const JuliaLspNode *target = &a->syntax->nodes.items[lhs];
        if (target->k == JULIA_LSP_NODE_Call) {
            a->method(a->context, id, lhs, rhs, scope, -1);
            return;
        }
        // Resolve before creating the new binding so let x = x reads the outer x.
        size_t mark = reads->len;
        a->read(a->context, rhs, scope);
        julia_lsp_resolve_reads(reads, mark, a->scopes, a->vars, a->occurrences);

        JuliaLspTargetNodes names = ARRAY_INIT;
        julia_lsp_assignment_targets(a->syntax, lhs, &names);
        bool parts = !identifier_node(a->syntax, lhs) && target->k != JULIA_LSP_NODE_DColon;
        for (size_t i = 0; i < names.len; ++i) {
            int name = names.items[i];
            int var = bind_target(a, name, scope, JL_VAR_LET_VAR, id);
            a->vars->items[var].destructured = parts;
            a->vars->items[var].from_macro = a->inside_macro;
            target_occurrence(a, name, var, scope, false, true);
        }
        julia_lsp_target_nodes_free(&names);
        if (target->k == JULIA_LSP_NODE_DColon && target->nkid == 2)
            a->read(a->context, assignment_child(a->syntax, target, 1), scope);
    } else if (identifier_node(a->syntax, id)) {
        int var = bind_target(a, id, scope, JL_VAR_LET_VAR, id);
        a->vars->items[var].destructured = true;
        target_occurrence(a, id, var, scope, true, false);
    } else {
        a->read(a->context, id, scope);
    }
}

static void iteration_spec(const JuliaLspAssignment *a, int id, int outer, int inner) {
    const JuliaLspNode *spec = &a->syntax->nodes.items[id];
    uint32_t rhs_index;
    if ((spec->k == JULIA_LSP_NODE_Assign || spec->k == JULIA_LSP_NODE_Other) && spec->nkid == 2) rhs_index = 1;
    else if (spec->k == JULIA_LSP_NODE_Other && spec->nkid == 3) rhs_index = 2;
    else {
        a->read(a->context, id, inner);
        return;
    }

    int lhs = assignment_child(a->syntax, spec, 0);
    const JuliaLspNode *target = &a->syntax->nodes.items[lhs];
    a->read(a->context, assignment_child(a->syntax, spec, rhs_index), outer);
    if (target->k == JULIA_LSP_NODE_Outer && target->nkid == 1) {
        a->read(a->context, assignment_child(a->syntax, target, 0), inner);
        return;
    }

    JuliaLspTargetNodes names = ARRAY_INIT;
    julia_lsp_assignment_targets(a->syntax, lhs, &names);
    for (size_t i = 0; i < names.len; ++i) {
        int name = names.items[i];
        int var = bind_target(a, name, inner, JL_VAR_LOOP_VAR, id);
        a->vars->items[var].destructured = names.len > 1;
        target_occurrence(a, name, var, inner, false, true);
    }
    julia_lsp_target_nodes_free(&names);
    if (target->k == JULIA_LSP_NODE_DColon && target->nkid == 2)
        a->read(a->context, assignment_child(a->syntax, target, 1), inner);
}

static void generator(const JuliaLspAssignment *a, int id, int scope) {
    const JuliaLspNode *node = &a->syntax->nodes.items[id];
    if (node->k == JULIA_LSP_NODE_Comprehension) {
        for (uint32_t i = 0; i < node->nkid; ++i) {
            int child = assignment_child(a->syntax, node, i);
            if (a->syntax->nodes.items[child].k == JULIA_LSP_NODE_Generator) generator(a, child, scope);
            else a->read(a->context, child, scope);
        }
        return;
    }
    if (!node->nkid) return;
    int inner = scope_for_node(a, JL_SCOPE_SOFT, scope, id);
    for (uint32_t i = 1; i < node->nkid; ++i) {
        int child = assignment_child(a->syntax, node, i);
        const JuliaLspNode *spec = &a->syntax->nodes.items[child];
        if (spec->k == JULIA_LSP_NODE_Filter && spec->nkid) {
            for (uint32_t j = 0; j + 1 < spec->nkid; ++j)
                iteration_spec(a, assignment_child(a->syntax, spec, j), inner, inner);
            a->read(a->context, assignment_child(a->syntax, spec, spec->nkid - 1), inner);
        } else if (spec->k == JULIA_LSP_NODE_CartIter) {
            for (uint32_t j = 0; j < spec->nkid; ++j)
                iteration_spec(a, assignment_child(a->syntax, spec, j), inner, inner);
        } else if (spec->k == JULIA_LSP_NODE_Generator) {
            generator(a, child, inner);
        } else {
            iteration_spec(a, child, inner, inner);
        }
    }
    a->read(a->context, assignment_child(a->syntax, node, 0), inner);
}

static void try_scopes(const JuliaLspAssignment *a, const JuliaLspNode *node, int scope, void (*body)(void *, int, int)) {
    for (uint32_t i = 0; i < node->nkid; ++i) {
        int child = assignment_child(a->syntax, node, i);
        const JuliaLspNode *clause = &a->syntax->nodes.items[child];
        if (clause->k == JULIA_LSP_NODE_Block) {
            body(a->context, child, scope_for_node(a, JL_SCOPE_SOFT, scope, child));
        } else if (clause->k == JULIA_LSP_NODE_Catch || clause->k == JULIA_LSP_NODE_Finally ||
                   clause->k == JULIA_LSP_NODE_Else) {
            int inner = scope_for_node(a, JL_SCOPE_SOFT, scope, child);
            uint32_t start = 0;
            if (clause->k == JULIA_LSP_NODE_Catch && clause->nkid) {
                int exception = assignment_child(a->syntax, clause, 0);
                if (identifier_node(a->syntax, exception)) {
                    int var = bind_target(a, exception, inner, JL_VAR_CATCH_VAR, child);
                    target_occurrence(a, exception, var, inner, true, true);
                    start = 1;
                } else if (a->syntax->nodes.items[exception].k == JULIA_LSP_NODE_False) {
                    start = 1;
                }
            }
            for (uint32_t j = start; j < clause->nkid; ++j)
                body(a->context, assignment_child(a->syntax, clause, j), inner);
        } else {
            a->read(a->context, child, scope);
        }
    }
}

void julia_lsp_scoped_statement(const JuliaLspAssignment *a, int id, int scope, int *loop_depth,
                                 JuliaLspPendingReads *reads, void (*body)(void *, int, int),
                                 void (*statement)(void *, int, int)) {
    const JuliaLspNode *node = &a->syntax->nodes.items[id];
    switch (node->k) {
    case JULIA_LSP_NODE_Comprehension: case JULIA_LSP_NODE_Generator:
        generator(a, id, scope);
        return;
    case JULIA_LSP_NODE_Try:
        try_scopes(a, node, scope, body);
        return;
    case JULIA_LSP_NODE_Module: {
        int name = -1, block = -1;
        for (uint32_t i = 0; i < node->nkid; ++i) {
            int child = assignment_child(a->syntax, node, i);
            if (name < 0 && identifier_node(a->syntax, child)) name = child;
            else if (a->syntax->nodes.items[child].k == JULIA_LSP_NODE_Block) block = child;
        }
        if (name >= 0) {
            const JuliaLspNode *target = &a->syntax->nodes.items[name];
            int module = a->scopes->items[scope].module;
            StrView label = julia_lsp_syntax_name(a->syntax, a->text, name);
            int var = julia_lsp_assign_variable(a->scopes, a->vars, module, label, JL_VAR_MODULE_NAME,
                                               target->b, target->e, id);
            a->vars->items[var].kind = JL_VAR_MODULE_NAME;
            target_occurrence(a, name, var, scope, true, true);
        }
        int inner = scope_for_node(a, JL_SCOPE_MODULE, scope, id);
        enum { BARE_MODULE_FLAG = 1u << 5 };
        a->scopes->items[inner].bare = (node->flags & BARE_MODULE_FLAG) != 0;
        if (name >= 0) bind_target(a, name, inner, JL_VAR_MODULE_NAME, id);
        if (block >= 0) {
            int saved = *loop_depth;
            *loop_depth = 0;
            statement(a->context, block, inner);
            *loop_depth = saved;
        }
        return;
    }
    default:
        break;
    }

    if (!node->nkid) return;
    int first = assignment_child(a->syntax, node, 0);
    if (node->k == JULIA_LSP_NODE_Let) {
        int inner = scope_for_node(a, JL_SCOPE_LET, scope, id);
        const JuliaLspNode *bindings = &a->syntax->nodes.items[first];
        if (bindings->k == JULIA_LSP_NODE_Block) {
            for (uint32_t i = 0; i < bindings->nkid; ++i)
                let_binding(a, assignment_child(a->syntax, bindings, i), inner, reads);
        } else {
            let_binding(a, first, inner, reads);
        }
        if (node->nkid >= 2) body(a->context, assignment_child(a->syntax, node, 1), inner);
        return;
    }

    int inner;
    if (node->k == JULIA_LSP_NODE_While) {
        a->read(a->context, first, scope);
        if (node->nkid < 2) return;
        inner = scope_for_node(a, JL_SCOPE_SOFT, scope, assignment_child(a->syntax, node, 1));
    } else {
        inner = scope_for_node(a, JL_SCOPE_SOFT, scope, id);
        const JuliaLspNode *specs = &a->syntax->nodes.items[first];
        if (specs->k == JULIA_LSP_NODE_CartIter || specs->k == JULIA_LSP_NODE_Block) {
            for (uint32_t i = 0; i < specs->nkid; ++i)
                iteration_spec(a, assignment_child(a->syntax, specs, i), scope, inner);
        } else {
            iteration_spec(a, first, scope, inner);
        }
    }
    if (node->nkid >= 2) {
        ++*loop_depth;
        body(a->context, assignment_child(a->syntax, node, 1), inner);
        --*loop_depth;
    }
}

static const char *const keywords[] = {
    "baremodule", "begin", "break", "catch", "const", "continue", "do", "else", "elseif", "end", "export", "false",
    "finally", "for", "function", "global", "if", "import", "let", "local", "macro", "module", "public", "quote",
    "return", "struct", "true", "try", "using", "while", "abstract type", "mutable struct", "primitive type",
    "where", "in", "isa", "outer",
};

const char *const *julia_lsp_keywords(size_t *count) {
    *count = sizeof(keywords) / sizeof(*keywords);
    return keywords;
}

bool julia_lsp_identifier_byte(unsigned char byte) {
    return isalnum(byte) || byte == '_' || byte == '!' || byte >= 0x80;
}

void julia_lsp_occurrence_add(JuliaLspOccurrences *occurrences, uint32_t begin, uint32_t end,
                              int var, int scope, bool def, bool write, StrView name) {
    JuliaLspOccurrence entry = {
        .b = begin, .e = end, .var = var, .scope = scope, .def = def, .write = write, .name = str_from(name),
    };
    array_push(occurrences, entry);
}

void julia_lsp_occurrences_free(JuliaLspOccurrences *occurrences) {
    for (size_t i = 0; i < occurrences->len; ++i) str_free(&occurrences->items[i].name);
    array_free(occurrences);
}

void julia_lsp_record_occurrence(JuliaLspOccurrences *occurrences, JuliaLspVariables *vars,
                                 uint32_t begin, uint32_t end, int var, int scope, bool def, bool write, StrView name) {
    julia_lsp_occurrence_add(occurrences, begin, end, var, scope, def, write, name);
    if (var < 0) return;
    if (def || write) ++vars->items[var].writes;
    else ++vars->items[var].reads;
}

static int compare_occurrences(const void *a, const void *b, void *context) {
    (void)context;
    uint32_t begin_a = ((const JuliaLspOccurrence *)a)->b;
    uint32_t begin_b = ((const JuliaLspOccurrence *)b)->b;
    return (begin_a > begin_b) - (begin_a < begin_b);
}

void julia_lsp_occurrences_sort(JuliaLspOccurrences *occurrences) {
    sort_like_std(occurrences->items, occurrences->len, sizeof(*occurrences->items), compare_occurrences, NULL);
}

void julia_lsp_pending_read_add(JuliaLspPendingReads *reads, uint32_t begin, uint32_t end, int scope, StrView name) {
    JuliaLspPendingRead read = {begin, end, scope, str_from(name)};
    array_push(reads, read);
}

void julia_lsp_pending_reads_free(JuliaLspPendingReads *reads) {
    for (size_t i = 0; i < reads->len; ++i) str_free(&reads->items[i].name);
    array_free(reads);
}

void julia_lsp_resolve_reads(JuliaLspPendingReads *reads, size_t start, const JuliaLspScopes *scopes,
                            JuliaLspVariables *vars, JuliaLspOccurrences *occurrences) {
    for (size_t i = start; i < reads->len; ++i) {
        JuliaLspPendingRead *read = &reads->items[i];
        StrView name = str_view(&read->name);
        int var = julia_lsp_scope_lookup(scopes, read->scope, name);
        if (occurrences)
            julia_lsp_record_occurrence(occurrences, vars, read->begin, read->end, var, read->scope, false, false, name);
        else if (var >= 0)
            ++vars->items[var].reads;
        str_free(&read->name);
    }
    reads->len = start;
}

const JuliaLspOccurrence *julia_lsp_occurrence_at(const JuliaLspOccurrences *occurrences, uint32_t byte) {
    const JuliaLspOccurrence *best = NULL;
    for (size_t i = 0; i < occurrences->len; ++i) {
        const JuliaLspOccurrence *entry = &occurrences->items[i];
        if (entry->b > byte) break;
        if (byte < entry->e || (byte == entry->e && !best)) best = entry;
    }
    return best;
}

static JuliaWireRange byte_range(const JuliaLspSource *source, uint32_t begin, uint32_t end) {
    JuliaWireRange range;
    julia_lsp_source_position(source, begin, &range.line, &range.column);
    julia_lsp_source_position(source, end, &range.end_line, &range.end_column);
    return range;
}

static StrView keep(Arena *arena, StrView text) {
    return text.len ? sv_make(arena_strndup(arena, text.ptr, text.len), text.len) : SV_LIT("");
}

static const JuliaLspOccurrence *occurrence_at(const JuliaLspNavigation *nav, int line, int column) {
    return julia_lsp_occurrence_at(nav->occurrences, julia_lsp_source_offset(nav->source, line, column));
}

static bool package_definition(const JuliaLspNavigation *nav, StrView name, JuliaWireLocation *location) {
    for (size_t i = 0; i < nav->packages->len; ++i) {
        const JuliaPackage *package = nav->packages->items[i];
        if (!sv_eq_cstr(name, julia_package_name(package))) continue;
        *location = (JuliaWireLocation){.path = sv_from_cstr(julia_package_file(package))};
        return true;
    }
    for (size_t i = 0; i < nav->packages->len; ++i) {
        const JuliaPackage *package = nav->packages->items[i];
        size_t count;
        const JuliaPackageRow *const *rows = julia_package_named_rows(package, name, &count);
        for (size_t j = 0; j < count; ++j) {
            const JuliaPackageRow *row = rows[j];
            if (!row->has_location) continue;
            *location = (JuliaWireLocation){
                {row->line, row->col, row->line, row->col}, sv_from_cstr(julia_package_file(package)),
            };
            return true;
        }
    }
    return false;
}

void julia_lsp_definition(const JuliaLspNavigation *nav, int line, int column, JuliaWireResult *result) {
    result->count = 0;
    result->data.locations = NULL;
    const JuliaLspOccurrence *target = occurrence_at(nav, line, column);
    if (!target) return;

    JuliaLspVariable variable = {0};
    if (target->var >= 0) variable = nav->vars->items[target->var];
    ARRAY(JuliaWireLocation) locations = ARRAY_INIT;
    if (target->var < 0 || variable.kind == JL_VAR_IMPORT) {
        StrView name = target->var < 0 ? str_view(&target->name) : str_view(&variable.name);
        JuliaWireLocation location;
        if (package_definition(nav, name, &location)) {
            location.path = keep(&result->arena, location.path);
            array_push(&locations, location);
        }
        if (target->var < 0 && !locations.len) return;
    }

    if (!locations.len) {
        uint32_t previous = 0;
        for (size_t i = 0; i < nav->occurrences->len; ++i) {
            const JuliaLspOccurrence *entry = &nav->occurrences->items[i];
            if (entry->var != target->var || !(entry->def || entry->write)) continue;
            // Occurrences are sorted by position, so duplicate starts are adjacent.
            if (locations.len && entry->b == previous) continue;
            JuliaWireLocation location = {.range = byte_range(nav->source, entry->b, entry->e)};
            array_push(&locations, location);
            previous = entry->b;
            if (variable.kind != JL_VAR_FUNCTION && variable.kind != JL_VAR_MACRO) break;
        }
        if (!locations.len) {
            JuliaWireLocation location = {.range = byte_range(nav->source, variable.b, variable.e)};
            array_push(&locations, location);
        }
    }

    size_t bytes = xmul(locations.len, sizeof(*locations.items));
    result->data.locations = arena_alloc(&result->arena, bytes);
    memcpy(result->data.locations, locations.items, bytes);
    result->count = locations.len;
    array_free(&locations);
}

static bool matches_reference(const JuliaLspNavigation *nav, const JuliaLspOccurrence *target,
                              const JuliaLspOccurrence *entry, int module) {
    if (target->var >= 0) return target->var == entry->var;
    return entry->var < 0 && sv_eq(str_view(&target->name), str_view(&entry->name)) &&
        nav->scopes->items[entry->scope].module == module;
}

void julia_lsp_references(const JuliaLspNavigation *nav, int line, int column, JuliaWireResult *result) {
    result->count = 0;
    result->data.references = NULL;
    const JuliaLspOccurrence *target = occurrence_at(nav, line, column);
    if (!target) return;

    int module = target->var < 0 ? nav->scopes->items[target->scope].module : 0;
    ARRAY(JuliaWireReference) found = ARRAY_INIT;
    for (size_t i = 0; i < nav->occurrences->len; ++i) {
        const JuliaLspOccurrence *entry = &nav->occurrences->items[i];
        if (!matches_reference(nav, target, entry, module)) continue;
        JuliaWireReference ref = {byte_range(nav->source, entry->b, entry->e), entry->def || entry->write};
        array_push(&found, ref);
    }
    if (found.len) {
        size_t bytes = xmul(found.len, sizeof(*found.items));
        result->data.references = arena_alloc(&result->arena, bytes);
        memcpy(result->data.references, found.items, bytes);
        result->count = found.len;
    }
    array_free(&found);
}

static const JuliaLspOccurrence *rename_target(const JuliaLspNavigation *nav, int line, int column,
                                               JuliaLspVariable *variable) {
    const JuliaLspOccurrence *entry = occurrence_at(nav, line, column);
    if (!entry || entry->var < 0) return NULL;
    *variable = nav->vars->items[entry->var];
    StrView text = str_view(&nav->source->text);
    if (variable->kind == JL_VAR_IMPORT || sv_starts_with(str_view(&variable->name), SV_LIT("@")) ||
        sv_starts_with(sv_tail(text, entry->b), SV_LIT("var\""))) return NULL;
    return entry;
}

void julia_lsp_prepare_rename(const JuliaLspNavigation *nav, int line, int column, JuliaWireResult *result) {
    result->data.target = (JuliaWireTextTarget){0};
    JuliaLspVariable variable;
    const JuliaLspOccurrence *entry = rename_target(nav, line, column, &variable);
    if (!entry) return;
    result->data.target = (JuliaWireTextTarget){
        true, byte_range(nav->source, entry->b, entry->e), keep(&result->arena, str_view(&entry->name)),
    };
}

static bool valid_rename(StrView name) {
    if (!name.len || isdigit((unsigned char)name.ptr[0]) || name.ptr[0] == '!') return false;
    for (size_t i = 0; i < name.len; ++i)
        if (!julia_lsp_identifier_byte((unsigned char)name.ptr[i])) return false;
    for (size_t i = 0; i < sizeof(keywords) / sizeof(*keywords); ++i)
        if (sv_eq_cstr(name, keywords[i])) return false;
    return !(sv_eq_cstr(name, "abstract") || sv_eq_cstr(name, "mutable") || sv_eq_cstr(name, "primitive") ||
             sv_eq_cstr(name, "type") || sv_eq_cstr(name, "as") || sv_eq_cstr(name, "var"));
}

static void rename_error(JuliaWireResult *result, StrView name, StrView suffix) {
    Str message = str_from(SV_LIT("`"));
    str_append(&message, name);
    str_append(&message, suffix);
    result->error = keep(&result->arena, str_view(&message));
    str_free(&message);
}

void julia_lsp_rename(const JuliaLspNavigation *nav, int line, int column, StrView name, JuliaWireResult *result) {
    result->count = 0;
    result->data.edits = NULL;
    result->error = SV_LIT("");
    JuliaLspVariable variable;
    const JuliaLspOccurrence *target = rename_target(nav, line, column, &variable);
    if (!target) {
        result->error = SV_LIT("nothing to rename here (only names this file defines; not imports or macros)");
        return;
    }
    if (!valid_rename(name)) {
        rename_error(result, name, SV_LIT("` is not a Julia identifier"));
        return;
    }
    if (variable.kind == JL_VAR_KW_ARGUMENT) {
        rename_error(result, str_view(&variable.name), SV_LIT("` is a keyword argument: callers name it, so renaming it here would break them"));
        return;
    }

    size_t count = 0;
    for (size_t i = 0; i < nav->occurrences->len; ++i) {
        const JuliaLspOccurrence *entry = &nav->occurrences->items[i];
        if (entry->var != target->var) continue;
        int other = julia_lsp_scope_lookup(nav->scopes, entry->scope, name);
        if (other >= 0 && other != target->var) {
            Str message = str_from(SV_LIT("`"));
            str_append(&message, name);
            str_append(&message, SV_LIT("` is already defined where `"));
            str_append(&message, str_view(&variable.name));
            str_append(&message, SV_LIT("` is used"));
            result->error = keep(&result->arena, str_view(&message));
            str_free(&message);
            return;
        }
        ++count;
    }

    if (!count) return;
    result->data.edits = arena_alloc(&result->arena, xmul(count, sizeof(*result->data.edits)));
    StrView new_name = keep(&result->arena, name);
    for (size_t i = 0; i < nav->occurrences->len; ++i) {
        const JuliaLspOccurrence *entry = &nav->occurrences->items[i];
        if (entry->var == target->var) {
            JuliaWireEdit edit = {byte_range(nav->source, entry->b, entry->e), new_name};
            result->data.edits[result->count++] = edit;
        }
    }
}

static uint32_t call_opening(StrView text, uint32_t at, size_t *commas, bool *keyword) {
    int depth = 0;
    for (uint32_t i = at; i > 0; --i) {
        char c = text.ptr[i - 1];
        if (c == ')' || c == ']' || c == '}') ++depth;
        else if (c == '[' || c == '{') {
            if (!depth) return 0;
            --depth;
        } else if (c == '(') {
            if (!depth) return i;
            --depth;
        } else if (c == ',' && !depth) ++*commas;
        else if (c == ';' && !depth) *keyword = true;
        else if (c == '\n' && at - i > 2000) return 0;
    }
    return 0;
}

typedef ARRAY(StrView) SignatureParameters;

static size_t signature_parameters(StrView label, SignatureParameters *parameters) {
    size_t open = sv_find_char(label, '(', 0);
    if (open == SV_NPOS) return 0;
    size_t count = 0, start = open + 1;
    int depth = 0;
    for (size_t i = start; i < label.len; ++i) {
        char c = label.ptr[i];
        if (c == '(' || c == '[' || c == '{') ++depth;
        else if ((c == ')' || c == ']' || c == '}') && depth > 0) --depth;
        else if ((c == ',' || c == ';' || c == ')') && !depth) {
            size_t begin = start, end = i;
            while (begin < end && label.ptr[begin] == ' ') ++begin;
            while (begin < end && label.ptr[end - 1] == ' ') --end;
            if (begin < end) {
                ++count;
                if (parameters) array_push(parameters, sv_sub(label, begin, end - begin));
            }
            start = i + 1;
            if (c == ')') break;
        }
    }
    return count;
}

typedef struct SignatureChoice {
    Str label;
    Str docs;
    size_t commas;
    bool fits;
} SignatureChoice;

static void consider_signature(SignatureChoice *choice, StrView label) {
    if (choice->fits || !label.len) return;
    choice->fits = signature_parameters(label, NULL) > choice->commas;
    if (choice->fits || !choice->label.len) str_set(&choice->label, label);
}

static void consider_api(SignatureChoice *choice, StrView name, const JuliaLspApi *api) {
    StrView all = sv_from_cstr(api->signature);
    for (size_t p = 0; p < all.len && !choice->fits;) {
        size_t end = sv_find_char(all, '\n', p);
        if (end == SV_NPOS) end = all.len;
        StrView label = sv_sub(all, p, end - p);
        if (label.len > name.len && label.ptr[name.len] == '(' && sv_starts_with(label, name))
            consider_signature(choice, label);
        p = end + 1;
    }
    if (!choice->docs.len) str_set(&choice->docs, sv_from_cstr(api->doc));
}

static size_t builtin_lower_bound(const JuliaLspApi *table, size_t count, StrView name) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (sv_cmp(sv_from_cstr(table[mid].name), name) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static const JuliaLspApi *builtin_rows(StrView name, size_t *matches) {
    size_t count;
    const JuliaLspApi *table = JuliaLspApiTable(&count);
    size_t lo = builtin_lower_bound(table, count, name);
    size_t end = lo;
    while (end < count && sv_eq_cstr(name, table[end].name)) ++end;
    *matches = end - lo;
    return table + lo;
}

static bool scope_uses_package(const JuliaLspScope *scope, const JuliaPackage *package) {
    StrView name = sv_from_cstr(julia_package_name(package));
    return julia_lsp_scope_uses(&scope->usings, name) || julia_lsp_scope_uses(&scope->unknown_usings, name);
}

const JuliaLspApi *julia_lsp_scoped_vocab(const JuliaLspNavigation *nav, int module, StrView name) {
    const JuliaLspScope *scope = &nav->scopes->items[module];
    for (size_t i = 0; i < nav->packages->len; ++i) {
        const JuliaPackage *package = nav->packages->items[i];
        if (!scope_uses_package(scope, package)) continue;
        size_t count;
        const JuliaPackageRow *const *rows = julia_package_named_rows(package, name, &count);
        for (size_t j = 0; j < count; ++j)
            if (rows[j]->exported || rows[j]->extends_base) return &rows[j]->api;
    }

    size_t count;
    const JuliaLspApi *rows = builtin_rows(name, &count);
    for (size_t i = 0; i < count; ++i) {
        StrView owner = sv_from_cstr(rows[i].module);
        if (sv_eq_cstr(owner, "Core") || (sv_eq_cstr(owner, "Base") && !scope->bare) ||
            julia_lsp_scope_uses(&scope->usings, owner))
            return &rows[i];
    }
    return NULL;
}

static void vocabulary_signatures(const JuliaLspNavigation *nav, StrView name, SignatureChoice *choice) {
    for (size_t i = 0; i < nav->packages->len; ++i) {
        const JuliaPackage *package = nav->packages->items[i];
        size_t count;
        const JuliaPackageRow *const *rows = julia_package_named_rows(package, name, &count);
        for (size_t j = 0; j < count; ++j) consider_api(choice, name, &rows[j]->api);
    }
    size_t count;
    const JuliaLspApi *rows = builtin_rows(name, &count);
    for (size_t i = 0; i < count; ++i) consider_api(choice, name, &rows[i]);
}

JuliaWireSignature julia_lsp_signature_at(const JuliaLspNavigation *nav, int line, int column, Arena *arena) {
    JuliaWireSignature result = {0};
    StrView text = str_view(&nav->source->text);
    SignatureChoice choice = {0};
    bool keyword = false;
    uint32_t open = call_opening(text, julia_lsp_source_offset(nav->source, line, column), &choice.commas, &keyword);
    if (!open) return result;

    uint32_t end = open - 1, begin = end;
    while (begin > 0 && julia_lsp_identifier_byte((unsigned char)text.ptr[begin - 1])) --begin;
    if (begin > 0 && text.ptr[begin - 1] == '@') --begin;
    if (begin == end) return result;

    StrView name = sv_sub(text, begin, end - begin);
    int scope = julia_lsp_scope_at(nav->scopes, begin);
    int id = julia_lsp_scope_lookup(nav->scopes, scope, name);
    JuliaLspVariable variable = {0};
    if (id >= 0) variable = nav->vars->items[id];
    const int *defs = variable.defs.items;
    for (size_t i = 0; i < variable.defs.len; ++i) {
        if (!choice.fits) {
            Str label = julia_lsp_signature_text(nav->syntax, text, defs[i]);
            consider_signature(&choice, str_view(&label));
            str_free(&label);
        }
        if (!choice.docs.len) {
            str_free(&choice.docs);
            choice.docs = julia_lsp_docstring(nav->syntax, text, defs[i]);
        }
    }
    if (!choice.label.len) vocabulary_signatures(nav, name, &choice);
    if (choice.label.len) {
        result.found = true;
        result.label = keep(arena, str_view(&choice.label));
        if (choice.docs.len > 1500) {
            str_truncate(&choice.docs, 1500);
            str_append(&choice.docs, SV_LIT("\n..."));
        }
        result.documentation = keep(arena, str_view(&choice.docs));
        SignatureParameters params = ARRAY_INIT;
        signature_parameters(result.label, &params);
        if (params.len) {
            size_t bytes = xmul(params.len, sizeof(*params.items));
            result.params = arena_alloc(arena, bytes);
            memcpy(result.params, params.items, bytes);
        }
        result.param_count = params.len;
        if (keyword) result.active = (int)params.len - 1;
        else if (choice.commas < params.len) result.active = (int)choice.commas;
        else if (params.len) result.active = (int)params.len - 1;
        array_free(&params);
    }
    str_free(&choice.label);
    str_free(&choice.docs);
    return result;
}

const char *julia_lsp_variable_kind_name(JuliaLspVariableKind kind) {
    switch (kind) {
    case JL_VAR_GLOBAL: return "global";
    case JL_VAR_LOCAL: return "local variable";
    case JL_VAR_ARGUMENT: return "argument";
    case JL_VAR_KW_ARGUMENT: return "keyword argument";
    case JL_VAR_TYPE_PARAM: return "type parameter";
    case JL_VAR_FUNCTION: return "function";
    case JL_VAR_MACRO: return "macro";
    case JL_VAR_STRUCT: return "struct";
    case JL_VAR_ABSTRACT_TYPE: return "abstract type";
    case JL_VAR_PRIMITIVE_TYPE: return "primitive type";
    case JL_VAR_MODULE_NAME: return "module";
    case JL_VAR_CONST: return "constant";
    case JL_VAR_IMPORT: return "imported";
    case JL_VAR_LOOP_VAR: return "loop variable";
    case JL_VAR_CATCH_VAR: return "exception";
    case JL_VAR_LET_VAR: return "let variable";
    }
    return "";
}

static void append_documentation(Str *markdown, StrView docs) {
    if (!docs.len) return;
    str_append(markdown, SV_LIT("\n\n"));
    str_append(markdown, docs);
}

static Str package_markdown(const JuliaPackage *package) {
    Str markdown = {0};
    str_appendf(&markdown, "```julia\nmodule %s\n```\n*package at `%s`*",
                julia_package_name(package), julia_package_file(package));
    append_documentation(&markdown, sv_from_cstr(julia_package_doc(package)));
    return markdown;
}

static Str vocab_markdown(const JuliaLspApi *api) {
    Str markdown = {0};
    str_appendf(&markdown, "```julia\n%s\n```\n*%s in `%s`*",
                *api->signature ? api->signature : api->name, api->kind, api->module);
    append_documentation(&markdown, sv_from_cstr(api->doc));
    return markdown;
}

static void append_signatures(Str *markdown, const JuliaLspNavigation *nav, JuliaLspVariable variable) {
    ARRAY(Str) sigs = ARRAY_INIT;
    StrView text = str_view(&nav->source->text);
    for (size_t i = 0; i < variable.defs.len; ++i) {
        Str sig = julia_lsp_signature_text(nav->syntax, text, variable.defs.items[i]);
        bool unique = sig.len > 0;
        for (size_t j = 0; unique && j < sigs.len; ++j)
            unique = !sv_eq(str_view(&sigs.items[j]), str_view(&sig));
        if (unique) array_push(&sigs, sig);
        else str_free(&sig);
    }
    for (size_t i = 0; i < sigs.len; ++i) {
        if (i < 8) {
            str_append(markdown, str_view(&sigs.items[i]));
            str_push(markdown, '\n');
        }
        str_free(&sigs.items[i]);
    }
    if (sigs.len > 8) str_appendf(markdown, "# ... %zu more methods\n", sigs.len - 8);
    array_free(&sigs);
}

static Str variable_markdown(const JuliaLspNavigation *nav, JuliaLspVariable variable) {
    if (variable.kind == JL_VAR_IMPORT) {
        const JuliaPackage *package = julia_lsp_package_named(nav->packages, str_view(&variable.name));
        if (package) return package_markdown(package);
    }
    Str markdown = str_from(SV_LIT("```julia\n"));
    size_t prefix = markdown.len;
    switch (variable.kind) {
    case JL_VAR_FUNCTION:
    case JL_VAR_MACRO:
    case JL_VAR_STRUCT:
    case JL_VAR_ABSTRACT_TYPE:
    case JL_VAR_PRIMITIVE_TYPE:
        append_signatures(&markdown, nav, variable);
        break;
    default:
        break;
    }
    if (markdown.len == prefix) {
        str_append(&markdown, str_view(&variable.name));
        if (variable.type.len) {
            str_append(&markdown, SV_LIT("::"));
            str_append(&markdown, str_view(&variable.type));
        }
        str_push(&markdown, '\n');
    }
    str_appendf(&markdown, "```\n*%s", julia_lsp_variable_kind_name(variable.kind));
    if (variable.kind == JL_VAR_FUNCTION && variable.defs.len > 1)
        str_appendf(&markdown, ", %zu methods", variable.defs.len);
    str_push(&markdown, '*');
    for (size_t i = 0; i < variable.defs.len; ++i) {
        Str doc = julia_lsp_docstring(nav->syntax, str_view(&nav->source->text), variable.defs.items[i]);
        bool found = doc.len > 0;
        append_documentation(&markdown, str_view(&doc));
        str_free(&doc);
        if (found) break;
    }
    return markdown;
}

static const JuliaLspApi *hover_vocab(const JuliaLspNavigation *nav, StrView name, StrView qualifier) {
    for (size_t i = 0; i < nav->packages->len; ++i) {
        const JuliaPackage *package = nav->packages->items[i];
        size_t count;
        const JuliaPackageRow *const *rows = julia_package_named_rows(package, name, &count);
        for (size_t j = 0; j < count; ++j)
            if (!qualifier.len || sv_eq_cstr(qualifier, rows[j]->api.module)) return &rows[j]->api;
    }
    size_t count;
    const JuliaLspApi *rows = builtin_rows(name, &count);
    for (size_t i = 0; i < count; ++i)
        if (!qualifier.len || sv_eq_cstr(qualifier, rows[i].module)) return &rows[i];
    return NULL;
}

static JuliaWireTextTarget hover_target(JuliaWireRange range, Str markdown, Arena *arena) {
    JuliaWireTextTarget target = {true, range, keep(arena, str_view(&markdown))};
    str_free(&markdown);
    return target;
}

JuliaWireTextTarget julia_lsp_hover(const JuliaLspNavigation *nav, int line, int column, Arena *arena) {
    uint32_t at = julia_lsp_source_offset(nav->source, line, column);
    const JuliaLspOccurrence *entry = julia_lsp_occurrence_at(nav->occurrences, at);
    if (entry) {
        JuliaWireRange range = byte_range(nav->source, entry->b, entry->e);
        if (entry->var >= 0)
            return hover_target(range, variable_markdown(nav, nav->vars->items[entry->var]), arena);

        StrView name = str_view(&entry->name);
        int module = nav->scopes->items[entry->scope].module;
        const JuliaLspApi *api = julia_lsp_scoped_vocab(nav, module, name);
        if (!api) api = hover_vocab(nav, name, SV_LIT(""));
        if (api) return hover_target(range, vocab_markdown(api), arena);
        return (JuliaWireTextTarget){.range = range};
    }

    StrView text = str_view(&nav->source->text);
    uint32_t begin = at, end = at;
    while (begin && julia_lsp_identifier_byte((unsigned char)text.ptr[begin - 1])) --begin;
    if (begin && text.ptr[begin - 1] == '@') --begin;
    while (end < text.len && julia_lsp_identifier_byte((unsigned char)text.ptr[end])) ++end;
    if (begin >= end) return (JuliaWireTextTarget){0};

    StrView qualifier = SV_LIT("");
    if (begin && text.ptr[begin - 1] == '.') {
        uint32_t q = begin - 1;
        while (q && julia_lsp_identifier_byte((unsigned char)text.ptr[q - 1])) --q;
        qualifier = sv_sub(text, q, begin - 1 - q);
    }
    const JuliaLspApi *api = hover_vocab(nav, sv_sub(text, begin, end - begin), qualifier);
    if (!api) return (JuliaWireTextTarget){0};
    return hover_target(byte_range(nav->source, begin, end), vocab_markdown(api), arena);
}

// LSP CompletionItemKind values.
enum {
    COMPLETION_FUNCTION = 3, COMPLETION_VARIABLE = 6, COMPLETION_MODULE = 9,
    COMPLETION_KEYWORD = 14, COMPLETION_CONSTANT = 21, COMPLETION_STRUCT = 22,
};

typedef struct CompletionList {
    JuliaWireResult *result;
    ARRAY(JuliaWireCompletion) items;
    StrMap seen;
    StrView prefix;
    int start, end;
    bool macro;
} CompletionList;

static void add_completion(CompletionList *list, StrView label, int kind, StrView detail, StrView docs) {
    if (!sv_starts_with(label, list->prefix)) return;
    bool added;
    strmap_put(&list->seen, label, &added);
    if (!added) return;
    Arena *arena = &list->result->arena;
    label = keep(arena, label);
    JuliaWireCompletion item = {
        label, label, keep(arena, detail), keep(arena, docs), kind, list->start, list->end,
    };
    array_push(&list->items, item);
}

static void add_binding(CompletionList *list, StrView name, JuliaLspVariableKind kind) {
    if ((name.len > 0 && name.ptr[0] == '@') != list->macro) return;
    int type = COMPLETION_VARIABLE;
    switch (kind) {
    case JL_VAR_FUNCTION:
    case JL_VAR_MACRO: type = COMPLETION_FUNCTION; break;
    case JL_VAR_STRUCT:
    case JL_VAR_ABSTRACT_TYPE:
    case JL_VAR_PRIMITIVE_TYPE:
    case JL_VAR_TYPE_PARAM: type = COMPLETION_STRUCT; break;
    case JL_VAR_MODULE_NAME: type = COMPLETION_MODULE; break;
    case JL_VAR_CONST: type = COMPLETION_CONSTANT; break;
    default: break;
    }
    add_completion(list, name, type, sv_from_cstr(julia_lsp_variable_kind_name(kind)), SV_LIT(""));
}

static void add_api_completion(CompletionList *list, const JuliaLspApi *api, bool qualified) {
    StrView kind = sv_from_cstr(api->kind);
    int type = COMPLETION_CONSTANT;
    if (sv_eq_cstr(kind, "function") || sv_eq_cstr(kind, "macro")) type = COMPLETION_FUNCTION;
    else if (sv_eq_cstr(kind, "type")) type = COMPLETION_STRUCT;
    else if (sv_eq_cstr(kind, "module")) type = COMPLETION_MODULE;
    const char *detail = qualified || *api->signature ? api->signature : api->module;
    add_completion(list, sv_from_cstr(api->name), type, sv_from_cstr(detail), sv_from_cstr(api->doc));
}

static void qualified_completions(const JuliaLspNavigation *nav, StrView module, CompletionList *list) {
    for (size_t i = 0; i < nav->packages->len; ++i) {
        const JuliaPackage *package = nav->packages->items[i];
        if (!sv_eq_cstr(module, julia_package_name(package))) continue;
        size_t count;
        const JuliaPackageRow *rows = julia_package_rows(package, &count);
        for (size_t j = 0; j < count; ++j) add_api_completion(list, &rows[j].api, true);
        break;
    }
    size_t count;
    const JuliaLspApi *table = JuliaLspApiTable(&count);
    for (size_t i = 0; i < count; ++i)
        if (sv_eq_cstr(module, table[i].module)) add_api_completion(list, &table[i], true);
}

static void scoped_completions(const JuliaLspNavigation *nav, uint32_t byte, CompletionList *list) {
    int scope = julia_lsp_scope_at(nav->scopes, byte);
    for (int id = scope; id >= 0; id = nav->scopes->items[id].parent) {
        const JuliaLspScope *current = &nav->scopes->items[id];
        size_t *order = strmap_sorted_order(&current->names);
        for (size_t i = 0; i < strmap_len(&current->names); ++i) {
            int var = *(const int *)strmap_value_at(&current->names, order[i]);
            add_binding(list, strmap_key_at(&current->names, order[i]), nav->vars->items[var].kind);
        }
        free(order);
        if (current->kind == JL_SCOPE_MODULE) break;
    }
    if (!list->macro) {
        size_t count;
        const char *const *words = julia_lsp_keywords(&count);
        for (size_t i = 0; i < count; ++i)
            add_completion(list, sv_from_cstr(words[i]), COMPLETION_KEYWORD, SV_LIT("keyword"), SV_LIT(""));
    }

    int module = nav->scopes->items[scope].module;
    for (size_t i = 0; i < nav->packages->len; ++i) {
        const JuliaPackage *package = nav->packages->items[i];
        if (!scope_uses_package(&nav->scopes->items[module], package)) continue;
        size_t count;
        const JuliaPackageRow *rows = julia_package_rows(package, &count);
        for (size_t j = 0; j < count; ++j) {
            const JuliaPackageRow *row = &rows[j];
            if (row->exported && (row->api.name[0] == '@') == list->macro)
                add_api_completion(list, &row->api, false);
        }
    }

    size_t count;
    const JuliaLspApi *table = JuliaLspApiTable(&count);
    for (size_t i = builtin_lower_bound(table, count, list->prefix); i < count; ++i) {
        StrView name = sv_from_cstr(table[i].name);
        if (!sv_starts_with(name, list->prefix)) break;
        if ((table[i].name[0] == '@') != list->macro || strmap_has(&list->seen, name)) continue;
        // Eligibility belongs to the name. Details still come from the first table row.
        if (julia_lsp_scoped_vocab(nav, module, name)) add_api_completion(list, &table[i], false);
    }
}

void julia_lsp_completions(const JuliaLspNavigation *nav, int line, int column, JuliaWireResult *result) {
    result->count = 0;
    result->data.completions = NULL;
    if (line < 0 || (size_t)line >= nav->source->lines.len) return;

    StrView current = julia_lsp_source_line(nav->source, (size_t)line);
    size_t end = column > 0 ? (size_t)column : 0;
    if (end > current.len) end = current.len;
    size_t start = end;
    while (start && julia_lsp_identifier_byte((unsigned char)current.ptr[start - 1])) --start;
    bool macro = start && current.ptr[start - 1] == '@';
    if (macro) --start;

    CompletionList list = {
        .result = result, .prefix = sv_sub(current, start, end - start),
        .start = (int)start, .end = (int)end, .macro = macro,
    };
    strmap_init(&list.seen, sizeof(bool));
    if (!macro && start && current.ptr[start - 1] == '.') {
        size_t q = start - 1;
        while (q && julia_lsp_identifier_byte((unsigned char)current.ptr[q - 1])) --q;
        qualified_completions(nav, sv_sub(current, q, start - 1 - q), &list);
    } else {
        scoped_completions(nav, julia_lsp_source_offset(nav->source, line, (int)end), &list);
    }
    if (list.items.len) {
        size_t bytes = xmul(list.items.len, sizeof(*list.items.items));
        result->data.completions = arena_alloc(&result->arena, bytes);
        memcpy(result->data.completions, list.items.items, bytes);
        result->count = list.items.len;
    }
    array_free(&list.items);
    strmap_free(&list.seen);
}
