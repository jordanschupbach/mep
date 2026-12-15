#include "go_lsp_flow.h"

static bool is_terminating(GoAstNode *node, StrView label);

size_t go_lsp_flow_statement_count(const GoAstNodeArray *list) {
    GoAstNode *const *items = list->list_.items;
    size_t len = list->list_.len;
    while (len && go_ast_node_kind(items[len - 1]) == GO_AST_EmptyStmt) len--;
    return len;
}

static bool list_terminates(const GoAstNodeArray *list) {
    size_t len = go_lsp_flow_statement_count(list);
    GoAstNode *const *items = list->list_.items;
    return len && is_terminating(items[len - 1], (StrView){0});
}

static bool has_break(GoAstNode *node, StrView label, bool implicit);

static bool child_has_break(GoAstNode *node, StrView label, bool implicit) {
    GoAstChildCursor cursor = go_ast_child_cursor(node, go_ast_node_kind(node), go_ast_read_child_field);
    GoAstNode *child;
    while ((child = go_ast_child_next(&cursor))) {
        if (has_break(child, label, implicit)) return true;
    }
    return false;
}

static bool is_loop(GoAstNodeKind kind) {
    return kind == GO_AST_ForStmt || kind == GO_AST_RangeStmt;
}

static bool has_break(GoAstNode *node, StrView label, bool implicit) {
    GoAstNodeKind kind = go_ast_node_kind(node);
    if (!node || kind <= GO_AST_ChanType) return false;
    if (kind == GO_AST_BranchStmt) {
        const GoAstBranchStmt *branch = node;
        if (branch->Tok_ != GO_TOK_BREAK) return false;
        return branch->Label ? sv_eq(str_view(&branch->Label->Name.value_), label) : implicit;
    }
    bool nested = is_loop(kind) || kind == GO_AST_SwitchStmt || kind == GO_AST_TypeSwitchStmt ||
                  kind == GO_AST_SelectStmt;
    return child_has_break(node, label, implicit && !nested);
}

static bool clauses_terminate(const GoAstBlockStmt *body, bool has_default, StrView label) {
    GoAstNode *const *clauses = body->List.list_.items;
    for (size_t i = 0; i < body->List.list_.len; i++) {
        const GoAstNodeArray *list;
        switch (go_ast_node_kind(clauses[i])) {
        case GO_AST_CaseClause: {
            const GoAstCaseClause *clause = clauses[i];
            if (!clause->List.list_.len) has_default = true;
            list = &clause->Body;
            break;
        }
        case GO_AST_CommClause:
            list = &((const GoAstCommClause *)clauses[i])->Body;
            break;
        default:
            return false;
        }
        if (!list_terminates(list)) return false;
        GoAstNode *const *items = list->list_.items;
        for (size_t j = 0; j < list->list_.len; j++) {
            if (has_break(items[j], label, true)) return false;
        }
    }
    return has_default;
}

static bool is_terminating(GoAstNode *node, StrView label) {
    switch (go_ast_node_kind(node)) {
    case GO_AST_ReturnStmt:
        return true;
    case GO_AST_BranchStmt: {
        const GoAstBranchStmt *branch = node;
        return branch->Tok_ == GO_TOK_GOTO || branch->Tok_ == GO_TOK_FALLTHROUGH;
    }
    case GO_AST_ExprStmt: {
        const GoAstCallExpr *call = go_ast_unparen(((const GoAstExprStmt *)node)->X);
        if (go_ast_node_kind(call) != GO_AST_CallExpr) return false;
        const GoAstIdent *name = go_ast_unparen(call->Fun);
        return go_ast_node_kind(name) == GO_AST_Ident && sv_eq_cstr(str_view(&name->Name.value_), "panic");
    }
    case GO_AST_BlockStmt:
        return list_terminates(&((const GoAstBlockStmt *)node)->List);
    case GO_AST_IfStmt: {
        const GoAstIfStmt *stmt = node;
        return stmt->Else && is_terminating(stmt->Body, (StrView){0}) && is_terminating(stmt->Else, (StrView){0});
    }
    case GO_AST_LabeledStmt: {
        const GoAstLabeledStmt *stmt = node;
        return is_terminating(stmt->Stmt, str_view(&stmt->Label->Name.value_));
    }
    case GO_AST_ForStmt: {
        const GoAstForStmt *stmt = node;
        return !stmt->Cond && !child_has_break(stmt->Body, label, true);
    }
    case GO_AST_SwitchStmt:
        return clauses_terminate(((const GoAstSwitchStmt *)node)->Body, false, label);
    case GO_AST_TypeSwitchStmt:
        return clauses_terminate(((const GoAstTypeSwitchStmt *)node)->Body, false, label);
    case GO_AST_SelectStmt:
        return clauses_terminate(((const GoAstSelectStmt *)node)->Body, true, label);
    default:
        return false;
    }
}

bool go_lsp_flow_unreachable(GoAstNode *statement, const GoAstNode *next) {
    GoAstNodeKind kind = go_ast_node_kind(next);
    if (kind == GO_AST_EmptyStmt || kind == GO_AST_LabeledStmt) return false;
    if (go_ast_node_kind(statement) == GO_AST_BranchStmt) {
        const GoAstBranchStmt *branch = statement;
        if (branch->Tok_ == GO_TOK_FALLTHROUGH) return false;
        if (branch->Tok_ == GO_TOK_BREAK || branch->Tok_ == GO_TOK_CONTINUE) return true;
    }
    return is_terminating(statement, (StrView){0});
}

void go_lsp_flow_check_return(GoLspDiagArray *diags, const GoLspSource *source,
                              const GoAstFuncType *type, const GoAstBlockStmt *body) {
    if (!body || !type->Results || !type->Results->List.list_.len || list_terminates(&body->List)) return;
    go_lsp_diag_push(diags, go_lsp_source_range(source, body->Rbrace, body->Rbrace + 1), GO_LSP_DIAG_ERROR,
                     SV_LIT("missing-return"), SV_LIT("missing return"), false, false);
}

void go_lsp_flow_check_literals(GoLspDiagArray *diags, const GoLspSource *source, GoAstNode *node) {
    if (!node) return;
    GoAstNodeKind kind = go_ast_node_kind(node);
    if (kind == GO_AST_FuncLit) {
        const GoAstFuncLit *literal = node;
        go_lsp_flow_check_return(diags, source, literal->Type, literal->Body);
    }
    GoAstChildCursor cursor = go_ast_child_cursor(node, kind, go_ast_read_child_field);
    GoAstNode *child;
    while ((child = go_ast_child_next(&cursor))) go_lsp_flow_check_literals(diags, source, child);
}

static bool pure(const GoAstNode *node) {
    while (go_ast_node_kind(node) == GO_AST_SelectorExpr) node = ((const GoAstSelectorExpr *)node)->X;
    return go_ast_node_kind(node) == GO_AST_Ident;
}

void go_lsp_flow_check_self_assign(GoLspDiagArray *diags, const GoLspSource *source, const GoAstAssignStmt *assign) {
    if (assign->Tok_ != GO_TOK_ASSIGN || assign->Lhs.list_.len != assign->Rhs.list_.len) return;
    GoAstNode *const *lhs = assign->Lhs.list_.items;
    GoAstNode *const *rhs = assign->Rhs.list_.items;
    for (size_t i = 0; i < assign->Lhs.list_.len; i++) {
        if (!pure(lhs[i]) || !pure(rhs[i])) continue;
        GoAstPos start = go_ast_node_start(lhs[i]);
        GoAstPos end = go_ast_node_end(rhs[i]);
        StrView left = go_lsp_source_slice(source, start, go_ast_node_end(lhs[i]));
        StrView right = go_lsp_source_slice(source, go_ast_node_start(rhs[i]), end);
        if (!sv_eq(left, right) || sv_eq_cstr(left, "_")) continue;
        Str message = str_from_cstr("self-assignment of ");
        str_append(&message, right);
        str_append_cstr(&message, " to ");
        str_append(&message, left);
        go_lsp_diag_push(diags, go_lsp_source_range(source, start, end), GO_LSP_DIAG_WARNING,
                         SV_LIT("self-assignment"), str_view(&message), false, false);
        str_free(&message);
    }
}

static void misplaced(GoLspDiagArray *diags, const GoLspSource *source, GoAstPos start, GoAstPos end, StrView message) {
    go_lsp_diag_push(diags, go_lsp_source_range(source, start, end), GO_LSP_DIAG_ERROR,
                     SV_LIT("misplaced-branch"), message, false, false);
}

void go_lsp_flow_check_branch(GoLspDiagArray *diags, const GoLspSource *source, const GoAstBranchStmt *branch,
                              GoLspFall fall, const GoLspBranchContext *contexts, size_t count) {
    if (branch->Tok_ == GO_TOK_FALLTHROUGH) {
        if (fall == GO_LSP_FALL_OK) return;
        const char *message = fall == GO_LSP_FALL_FINAL ? "cannot fallthrough final case in switch"
                              : fall == GO_LSP_FALL_TYPE_SWITCH ? "cannot fallthrough in type switch"
                              : "fallthrough statement out of place";
        misplaced(diags, source, branch->TokPos, go_ast_node_end(branch), sv_from_cstr(message));
        return;
    }
    if (branch->Label) {
        if (branch->Tok_ == GO_TOK_GOTO) return;
        StrView label = str_view(&branch->Label->Name.value_);
        for (size_t i = 0; i < count; i++) {
            const GoLspBranchContext *context = &contexts[i];
            if (context->label && sv_eq(str_view(&context->label->Name.value_), label)) {
                if (branch->Tok_ == GO_TOK_BREAK || is_loop(context->kind)) return;
                break;
            }
        }
        Str message = str_from_cstr(branch->Tok_ == GO_TOK_BREAK ? "invalid break label " : "invalid continue label ");
        str_append(&message, label);
        misplaced(diags, source, branch->Label->NamePos, go_ast_node_end(branch->Label), str_view(&message));
        str_free(&message);
        return;
    }
    if (branch->Tok_ == GO_TOK_BREAK && !count) {
        misplaced(diags, source, branch->TokPos, go_ast_node_end(branch), SV_LIT("break is not in a loop, switch, or select"));
    } else if (branch->Tok_ == GO_TOK_CONTINUE) {
        for (size_t i = 0; i < count; i++) {
            if (is_loop(contexts[i].kind)) return;
        }
        misplaced(diags, source, branch->TokPos, go_ast_node_end(branch), SV_LIT("continue is not in a loop"));
    }
}
