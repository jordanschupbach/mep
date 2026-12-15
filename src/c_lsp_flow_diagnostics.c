#include "c_lsp_flow_diagnostics.h"

#include "c_lsp_vocab.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>

static bool evaluate_case(const CNode *node, long long *out) {
    if (!node) return false;
    StrView name = str_view(&node->name);
    switch (node->kind) {
        case C_AST_NODE_Number: {
            if (sv_find_char(name, '.', 0) != SV_NPOS) return false;
            const char *text = str_cstr(&node->name);
            char *end;
            *out = strtoll(text, &end, 0);
            return end != text;
        }
        case C_AST_NODE_CharLit: {
            size_t open = sv_find_char(name, '\'', 0);
            if (open == SV_NPOS || open + 1 >= name.len) return false;
            unsigned char value = (unsigned char)name.ptr[open + 1];
            if (value == '\\') {
                if (open + 2 >= name.len) return false;
                value = (unsigned char)name.ptr[open + 2];
                switch (value) {
                    case 'n': value = '\n'; break;
                    case 't': value = '\t'; break;
                    case 'r': value = '\r'; break;
                    case '0': value = 0; break;
                    default: break;
                }
            }
            *out = value;
            return true;
        }
        case C_AST_NODE_Paren:
            return node->kids.len && evaluate_case(node->kids.items[0], out);
        case C_AST_NODE_Unary: {
            if (!node->kids.len || sv_eq_cstr(str_view(&node->str_value), "post")) return false;
            long long inner;
            if (!evaluate_case(node->kids.items[0], &inner)) return false;
            if (sv_eq_cstr(name, "-")) *out = inner == LLONG_MIN ? LLONG_MIN : -inner;
            else if (sv_eq_cstr(name, "+")) *out = inner;
            else if (sv_eq_cstr(name, "~")) *out = ~inner;
            else return false;
            return true;
        }
        default:
            return false;
    }
}

typedef struct SwitchCases {
    IntMap cases;
    int default_line;
    bool saw_default;
} SwitchCases;

static void collect_cases(CLspDiags *diags, const CNode *node, SwitchCases *state) {
    if (!node || node->kind == C_AST_NODE_SwitchStmt) return;
    if (node->kind == C_AST_NODE_CaseStmt && node->kids.len == 1) {
        long long value;
        if (evaluate_case(node->kids.items[0], &value)) {
            bool added;
            int *line = intmap_put(&state->cases, (uint64_t)value, &added);
            if (added) *line = node->start.line;
            else c_lsp_diag_take(diags, node->start, node->start.col + 4, C_LSP_DIAG_ERROR, "duplicate-case",
                                 str_printf("This switch already has a `case %lld:`, on line %d", value, *line + 1));
        }
    } else if (node->kind == C_AST_NODE_DefaultStmt) {
        if (state->saw_default)
            c_lsp_diag_take(diags, node->start, node->start.col + 7, C_LSP_DIAG_ERROR, "duplicate-default",
                            str_printf("This switch already has a `default:`, on line %d", state->default_line + 1));
        else {
            state->saw_default = true;
            state->default_line = node->start.line;
        }
    }
    for (size_t i = 0; i < node->body.len; ++i) collect_cases(diags, node->body.items[i], state);
}

void c_lsp_check_switch(CLspDiags *diags, const CNode *statement) {
    if (!statement->body.len) return;
    SwitchCases state = {0};
    intmap_init(&state.cases, sizeof(int));
    collect_cases(diags, statement->body.items[0], &state);
    intmap_free(&state.cases);
}

static void collect_labels(CLspLabelFlow *flow, const CAstNodeList *nodes, bool skip_declarations) {
    for (size_t i = 0; i < nodes->len; ++i) {
        const CNode *node = nodes->items[i];
        if (!node || (skip_declarations && node->kind == C_AST_NODE_DeclStmt)) continue;
        if (node->kind == C_AST_NODE_LabelStmt && node->name.len) array_push(&flow->labels, node);
        collect_labels(flow, &node->body, false);
        collect_labels(flow, &node->orelse, false);
        collect_labels(flow, &node->kids, true);
    }
}

void c_lsp_labels_begin(CLspLabelFlow *flow, const CNode *function) {
    flow->labels.len = 0;
    flow->jumps.len = 0;
    collect_labels(flow, &function->body, false);
}

void c_lsp_labels_goto(CLspLabelFlow *flow, const CNode *statement) {
    if (statement->name.len) array_push(&flow->jumps, statement);
}

void c_lsp_labels_report(CLspDiags *diags, const CLspLabelFlow *flow, const StrMap *mentioned) {
    StrMap targets;
    strmap_init(&targets, sizeof(bool));
    for (size_t i = 0; i < flow->labels.len; ++i)
        strmap_put(&targets, str_view(&flow->labels.items[i]->name), NULL);
    for (size_t i = 0; i < flow->jumps.len; ++i) {
        const CNode *jump = flow->jumps.items[i];
        bool *used = strmap_get(&targets, str_view(&jump->name));
        if (used) *used = true;
        else c_lsp_diag_take(diags, jump->name_pos, jump->name_pos.col + (int)jump->name.len,
                             C_LSP_DIAG_ERROR, "undefined-label",
                             str_printf("No label named `%s` in this function", str_cstr(&jump->name)));
    }
    for (size_t i = 0; i < flow->labels.len; ++i) {
        const CNode *label = flow->labels.items[i];
        StrView name = str_view(&label->name);
        if (*(const bool *)strmap_get(&targets, name) || strmap_has(mentioned, name)) continue;
        c_lsp_diag_take(diags, label->name_pos, label->name_end_col, C_LSP_DIAG_WARNING, "unused-label",
                        str_printf("Nothing jumps to `%s`", str_cstr(&label->name)));
    }
    strmap_free(&targets);
}

void c_lsp_labels_free(CLspLabelFlow *flow) {
    array_free(&flow->labels);
    array_free(&flow->jumps);
}

void c_lsp_undeclared_init(CLspUndeclared *pending) {
    *pending = (CLspUndeclared){0};
    strmap_init(&pending->counts, sizeof(size_t));
}

void c_lsp_undeclared_add(CLspUndeclared *pending, const StrMap *mentioned, const CNode *node) {
    StrView name = str_view(&node->name);
    if (sv_starts_with(name, SV_LIT("__")) ||
        (name.len > 1 && name.ptr[0] == '_' && isupper((unsigned char)name.ptr[1])) ||
        c_lsp_is_standard_name(name) || strmap_has(mentioned, name)) return;
    ++*(size_t *)strmap_put(&pending->counts, name, NULL);
    array_push(&pending->occurrences, node);
}

void c_lsp_undeclared_flush(CLspDiags *diags, const CLspUndeclared *pending) {
    // Many distinct unknown names, or many uses of one, usually point to
    // declarations supplied by macros or includes outside the model.
    if (strmap_len(&pending->counts) >= 6) return;
    for (size_t i = 0; i < pending->occurrences.len; ++i) {
        const CNode *node = pending->occurrences.items[i];
        size_t count = *(const size_t *)strmap_get(&pending->counts, str_view(&node->name));
        if (count >= 4) continue;
        c_lsp_diag_take(diags, node->name_pos, node->name_end_col, C_LSP_DIAG_ERROR, "undeclared-name",
                        str_printf("Nothing declares `%s` here", str_cstr(&node->name)));
    }
}

void c_lsp_undeclared_free(CLspUndeclared *pending) {
    array_free(&pending->occurrences);
    strmap_free(&pending->counts);
}

void c_lsp_report_unused_locals(CLspDiags *diags, CLspBindings *bindings, const StrMap *scope,
                                const StrMap *mentioned, const size_t *order) {
    for (size_t i = 0; i < strmap_len(scope); ++i) {
        size_t index = *(const size_t *)strmap_value_at(scope, order ? order[i] : i);
        CLspBinding *binding = &bindings->items[index];
        if (binding->used || binding->reported || binding->kind != C_LSP_BIND_VARIABLE ||
            (binding->flags & (C_AST_FLAG_Extern | C_AST_FLAG_AttrUnused)) ||
            strmap_has(mentioned, binding->name)) continue;
        binding->reported = true;
        Str msg = str_from_cstr("`");
        str_append(&msg, binding->name);
        str_append_cstr(&msg, "` is set up here and never read");
        c_lsp_diag_take(diags, binding->pos, binding->name_end_col, C_LSP_DIAG_WARNING, "unused-variable", msg);
    }
}

void c_lsp_report_unused_file_scope(CLspDiags *diags, CLspBindings *bindings, const StrMap *mentioned) {
    for (size_t i = 0; i < bindings->len; ++i) {
        CLspBinding *binding = &bindings->items[i];
        if (binding->scope != 0 || binding->path.len || binding->used || binding->reported ||
            !(binding->flags & C_AST_FLAG_Static) || (binding->flags & C_AST_FLAG_AttrUnused) ||
            (binding->kind != C_LSP_BIND_FUNCTION && binding->kind != C_LSP_BIND_VARIABLE) ||
            strmap_has(mentioned, binding->name)) continue;
        binding->reported = true;
        bool function = binding->kind == C_LSP_BIND_FUNCTION;
        Str msg = str_from_cstr("`");
        str_append(&msg, binding->name);
        str_appendf(&msg, "` is a `static` %s that nothing in this file uses, so nothing can",
                    function ? "function" : "variable");
        c_lsp_diag_take(diags, binding->pos, binding->name_end_col, C_LSP_DIAG_WARNING,
                        function ? "unused-static-function" : "unused-static-variable", msg);
    }
}

static bool readable_type(const CType *type, const CLspTypes *types, const CLspScopes *scopes,
                          const CLspBindings *bindings) {
    StrView base = str_view(&type->base);
    if (!base.len || type->fields.is_struct) return true;
    size_t space = sv_find_char(base, ' ', 0);
    if (c_ast_type_keyword(space == SV_NPOS ? base : sv_sub(base, 0, space)) ||
        c_lsp_has_typedef(types, base)) return true;
    size_t index = c_lsp_scope_index(&scopes->globals, base);
    return (index != SIZE_MAX && bindings->items[index].kind == C_LSP_BIND_TYPEDEF) || c_lsp_is_standard_name(base);
}

static void return_checks(CLspDiags *diags, const CAstNodeList *nodes, const CNode *function,
                          bool returns_void, bool *saw_value) {
    for (size_t i = 0; i < nodes->len; ++i) {
        const CNode *node = nodes->items[i];
        if (!node) continue;
        if (node->kind == C_AST_NODE_ReturnStmt) {
            bool has_value = node->kids.len && node->kids.items[0]->kind != C_AST_NODE_Placeholder;
            *saw_value |= has_value;
            if (returns_void && has_value)
                c_lsp_diag_take(diags, node->start, node->start.col + 6, C_LSP_DIAG_ERROR, "return-value-in-void",
                    str_printf("`%s` returns `void`, so this cannot return a value", str_cstr(&function->name)));
            if (!returns_void && !has_value)
                c_lsp_diag_take(diags, node->start, node->start.col + 6, C_LSP_DIAG_WARNING, "return-no-value",
                    str_printf("`%s` is declared to return `%s`, but this returns nothing",
                               str_cstr(&function->name), str_cstr(&function->type.spelling)));
        }
        return_checks(diags, &node->body, function, returns_void, saw_value);
        return_checks(diags, &node->orelse, function, returns_void, saw_value);
        return_checks(diags, &node->kids, function, returns_void, saw_value);
    }
}

static bool ends_with_noreturn(const CAstNodeList *body) {
    for (size_t i = body->len; i > 0; --i) {
        const CNode *node = body->items[i - 1];
        if (!node) continue;
        if (node->kind == C_AST_NODE_CompoundStmt) return ends_with_noreturn(&node->body);
        if (node->kind == C_AST_NODE_ExprStmt && node->kids.len) {
            const CNode *call = node->kids.items[0];
            if (call->kind != C_AST_NODE_Call) return false;
            static const char *const names[] = {
                "exit", "_exit", "_Exit", "abort", "longjmp", "siglongjmp", "err", "errx",
                "panic", "unreachable", "__builtin_unreachable", "pthread_exit", "assert",
            };
            for (size_t j = 0; j < sizeof names / sizeof names[0]; ++j)
                if (sv_eq_cstr(str_view(&call->name), names[j])) return true;
            return false;
        }
        return node->kind == C_AST_NODE_WhileStmt || node->kind == C_AST_NODE_ForStmt ||
               node->kind == C_AST_NODE_DoStmt || node->kind == C_AST_NODE_SwitchStmt;
    }
    return false;
}

void c_lsp_check_returns(CLspDiags *diags, const CNode *function, const CLspTypes *types,
                         const CLspScopes *scopes, const CLspBindings *bindings) {
    if (!readable_type(&function->type, types, scopes, bindings)) return;
    bool returns_void = c_ast_type_is_void(&function->type.fields, str_view(&function->type.base));
    bool saw_value = false;
    return_checks(diags, &function->body, function, returns_void, &saw_value);
    if (returns_void || saw_value || !function->body.len || (function->flags & C_AST_FLAG_Noreturn) ||
        ends_with_noreturn(&function->body) || sv_eq_cstr(str_view(&function->name), "main")) return;
    c_lsp_diag_take(diags, function->name_pos, function->name_end_col, C_LSP_DIAG_WARNING, "missing-return",
        str_printf("`%s` is declared to return `%s` but never returns a value",
                   str_cstr(&function->name), str_cstr(&function->type.spelling)));
}

static bool has_effect(const CNode *node) {
    if (!node) return true;
    switch (node->kind) {
        case C_AST_NODE_Unary:
            return sv_eq_cstr(str_view(&node->name), "++") || sv_eq_cstr(str_view(&node->name), "--") ||
                   sv_eq_cstr(str_view(&node->name), "&&");
        case C_AST_NODE_Comma:
        case C_AST_NODE_Conditional:
            for (size_t i = node->kind == C_AST_NODE_Conditional ? 1u : 0u; i < node->kids.len; ++i)
                if (has_effect(node->kids.items[i])) return true;
            return false;
        case C_AST_NODE_Paren:
            return !node->kids.len || has_effect(node->kids.items[0]);
        case C_AST_NODE_Cast: {
            if (node->kids.len < 2) return false;
            const CType *target = &node->kids.items[0]->type;
            return c_ast_type_is_void(&target->fields, str_view(&target->base)) || has_effect(node->kids.items[1]);
        }
        case C_AST_NODE_Ident:
        case C_AST_NODE_Number:
        case C_AST_NODE_StrLit:
        case C_AST_NODE_CharLit:
        case C_AST_NODE_Member:
        case C_AST_NODE_Arrow:
        case C_AST_NODE_Index:
        case C_AST_NODE_Binary:
        case C_AST_NODE_SizeOfExpr:
        case C_AST_NODE_SizeOfType:
        case C_AST_NODE_AlignOf:
            return false;
        default:
            return true;
    }
}

void c_lsp_check_discarded_expression(CLspDiags *diags, const CNode *expression, const CLspScopes *scopes) {
    if (has_effect(expression)) return;
    // An unresolved bare name may expand to a statement macro.
    if (expression->kind == C_AST_NODE_Ident && c_lsp_scope_lookup(scopes, str_view(&expression->name)) == SIZE_MAX)
        return;
    c_lsp_diag_add(diags, expression->start, expression->end.col, C_LSP_DIAG_WARNING, "statement-no-effect",
                   SV_LIT("This statement computes a value and then discards it"));
}
