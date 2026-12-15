// Go statement grammar. Copyright 2009 The Go Authors. All rights reserved.
// BSD-style license; the full notice is in go_parse.c.

#include "go_parse_expr.h"

bool go_parse_expr_list(GoParseCursor *cursor, const GoParseExprRules *rules, bool in_rhs, GoAstNodeArray *out) {
    bool previous = *rules->in_rhs;
    *rules->in_rhs = in_rhs;
    bool ok = false;
    for (;;) {
        GoAstNode *expr = go_parse_binary(cursor, rules, NULL, GO_LOWEST_PREC + 1);
        if (!expr) break;
        go_ast_list_push(&out->list_, &expr, sizeof(expr));
        if (cursor->token != GO_TOK_COMMA) {
            ok = true;
            break;
        }
        go_parse_cursor_next(cursor);
    }
    *rules->in_rhs = previous;
    return ok;
}

static GoAstNode *bad_stmt(GoAstStorage *nodes, GoAstPos from, GoAstPos to) {
    GoAstBadStmt *bad = go_ast_new_node(nodes, GO_AST_BadStmt);
    bad->From = from;
    bad->To = to;
    return bad;
}

static GoAstNode *bad_expr(GoAstStorage *nodes, GoAstPos from, GoAstPos to) {
    GoAstBadExpr *bad = go_ast_new_node(nodes, GO_AST_BadExpr);
    bad->From = from;
    bad->To = to;
    return bad;
}

static GoAstNode *range_expr(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstPos pos = cursor->pos;
    go_parse_cursor_next(cursor);
    GoAstUnaryExpr *range = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_UnaryExpr);
    range->OpPos = pos;
    range->Op = GO_TOK_RANGE;
    range->X = go_parse_rhs(cursor, rules);
    return range->X ? range : NULL;
}

static GoAstNode *send_stmt(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode *channel) {
    GoAstPos arrow = cursor->pos;
    go_parse_cursor_next(cursor);
    GoAstSendStmt *send = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_SendStmt);
    send->Chan = channel;
    send->Arrow = arrow;
    send->Value = go_parse_rhs(cursor, rules);
    return send->Value ? send : NULL;
}

static GoAstNode *expr_stmt(GoAstStorage *nodes, GoAstNode *expr) {
    GoAstExprStmt *stmt = go_ast_new_node(nodes, GO_AST_ExprStmt);
    stmt->X = expr;
    return stmt;
}

static GoAstNode *assignment(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNodeArray *lhs,
                             GoParseStmtMode mode, bool *is_range) {
    GoAstPos pos = cursor->pos;
    GoToken token = cursor->token;
    go_parse_cursor_next(cursor);

    GoAstNodeArray rhs = {0};
    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    if (mode == GO_PARSE_RANGE && cursor->token == GO_TOK_RANGE && (token == GO_TOK_DEFINE || token == GO_TOK_ASSIGN)) {
        GoAstNode *expr = range_expr(cursor, rules);
        if (!expr) return NULL;
        go_ast_list_push(&rhs.list_, &expr, sizeof(expr));
        *is_range = true;
    } else if (!go_parse_expr_list(cursor, rules, true, &rhs)) {
        go_ast_list_free(&rhs.list_);
        return NULL;
    }

    GoAstAssignStmt *stmt = go_ast_new_node(nodes, GO_AST_AssignStmt);
    stmt->Lhs = *lhs;
    lhs->list_ = (GoAstList){0};
    stmt->TokPos = pos;
    stmt->Tok_ = token;
    stmt->Rhs = rhs;
    return stmt;
}

static GoAstNode *simple_statement(GoParseCursor *cursor, const GoParseExprRules *rules, GoParseStmtMode mode,
                                   GoAstNodeArray *lhs, bool *is_range) {
    switch (cursor->token) {
        case GO_TOK_DEFINE: case GO_TOK_ASSIGN: case GO_TOK_ADD_ASSIGN: case GO_TOK_SUB_ASSIGN:
        case GO_TOK_MUL_ASSIGN: case GO_TOK_QUO_ASSIGN: case GO_TOK_REM_ASSIGN: case GO_TOK_AND_ASSIGN:
        case GO_TOK_OR_ASSIGN: case GO_TOK_XOR_ASSIGN: case GO_TOK_SHL_ASSIGN: case GO_TOK_SHR_ASSIGN:
        case GO_TOK_AND_NOT_ASSIGN:
            return assignment(cursor, rules, lhs, mode, is_range);
        default:
            break;
    }
    GoAstNode *expr = ((GoAstNode **)lhs->list_.items)[0];
    if (lhs->list_.len > 1 && !go_parse_error_expected(cursor, go_ast_node_start(expr), SV_LIT("1 expression"))) {
        return NULL;
    }
    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    switch (cursor->token) {
        case GO_TOK_COLON: {
            GoAstPos colon = cursor->pos;
            go_parse_cursor_next(cursor);
            if (mode == GO_PARSE_LABEL && go_ast_node_kind(expr) == GO_AST_Ident) {
                GoAstLabeledStmt *label = go_ast_new_node(nodes, GO_AST_LabeledStmt);
                label->Label = expr;
                label->Colon = colon;
                label->Stmt = go_parse_stmt(cursor, rules);
                return label->Stmt ? label : NULL;
            }
            if (!go_parse_syntax_error(cursor->state, colon, SV_LIT("illegal label declaration"))) return NULL;
            return bad_stmt(nodes, go_ast_node_start(expr), colon + 1);
        }
        case GO_TOK_ARROW:
            return send_stmt(cursor, rules, expr);
        case GO_TOK_INC:
        case GO_TOK_DEC: {
            GoAstIncDecStmt *stmt = go_ast_new_node(nodes, GO_AST_IncDecStmt);
            stmt->X = expr;
            stmt->TokPos = cursor->pos;
            stmt->Tok_ = cursor->token;
            go_parse_cursor_next(cursor);
            return stmt;
        }
        default:
            return expr_stmt(nodes, expr);
    }
}

GoAstNode *go_parse_simple_stmt(GoParseCursor *cursor, const GoParseExprRules *rules, GoParseStmtMode mode,
                                bool *is_range) {
    *is_range = false;
    GoAstNodeArray lhs = {0};
    GoAstNode *stmt = go_parse_expr_list(cursor, rules, false, &lhs) ?
        simple_statement(cursor, rules, mode, &lhs, is_range) : NULL;
    go_ast_list_free(&lhs.list_);
    return stmt;
}

bool go_parse_stmt_list(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNodeArray *out) {
    while (cursor->token != GO_TOK_CASE && cursor->token != GO_TOK_DEFAULT &&
           cursor->token != GO_TOK_RBRACE && cursor->token != GO_TOK_EOF_) {
        GoAstNode *stmt = go_parse_stmt(cursor, rules);
        if (!stmt) return false;
        go_ast_list_push(&out->list_, &stmt, sizeof(stmt));
    }
    return true;
}

GoAstBlockStmt *go_parse_block(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstBlockStmt *block = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_BlockStmt);
    if (!go_parse_expect(cursor, GO_TOK_LBRACE, false, &block->Lbrace) ||
        !go_parse_stmt_list(cursor, rules, &block->List) ||
        !go_parse_expect(cursor, GO_TOK_RBRACE, true, &block->Rbrace)) return NULL;
    return block;
}

static bool expect_semi(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstCommentGroup *comment;
    return go_parse_expect_semi(cursor, rules->stmt_start, &comment);
}

static bool call_error(GoParseCursor *cursor, GoToken token, GoAstPos pos, StrView suffix) {
    Str message = str_from(SV_LIT("expression in "));
    str_append_cstr(&message, go_token_string(token));
    str_append(&message, suffix);
    bool ok = go_parse_syntax_error(cursor->state, pos, str_view(&message));
    str_free(&message);
    return ok;
}

GoAstNode *go_parse_call_stmt(GoParseCursor *cursor, const GoParseExprRules *rules, GoToken token) {
    GoAstPos pos;
    if (!go_parse_expect(cursor, token, false, &pos)) return NULL;
    GoAstNode *expr = go_parse_rhs(cursor, rules);
    if (!expr) return NULL;
    const GoAstNode *call = go_ast_unparen(expr);
    if (call != expr && !call_error(cursor, token, go_ast_node_start(expr), SV_LIT(" must not be parenthesized"))) {
        return NULL;
    }
    GoAstNodeKind kind = go_ast_node_kind(call);
    if (kind != GO_AST_CallExpr && kind != GO_AST_BadExpr &&
        !call_error(cursor, token, go_ast_node_end(call), SV_LIT(" must be function call"))) return NULL;
    if (!expect_semi(cursor, rules)) return NULL;

    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    if (kind != GO_AST_CallExpr) return bad_stmt(nodes, pos, pos + (token == GO_TOK_GO ? 2 : 5));
    if (token == GO_TOK_GO) {
        GoAstGoStmt *stmt = go_ast_new_node(nodes, GO_AST_GoStmt);
        stmt->Go = pos;
        stmt->Call = (GoAstCallExpr *)call;
        return stmt;
    }
    GoAstDeferStmt *stmt = go_ast_new_node(nodes, GO_AST_DeferStmt);
    stmt->Defer = pos;
    stmt->Call = (GoAstCallExpr *)call;
    return stmt;
}

GoAstNode *go_parse_return_stmt(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstPos pos;
    if (!go_parse_expect(cursor, GO_TOK_RETURN, false, &pos)) return NULL;
    GoAstNodeArray results = {0};
    if ((cursor->token != GO_TOK_SEMICOLON && cursor->token != GO_TOK_RBRACE &&
         !go_parse_expr_list(cursor, rules, true, &results)) || !expect_semi(cursor, rules)) {
        go_ast_list_free(&results.list_);
        return NULL;
    }
    GoAstReturnStmt *stmt = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_ReturnStmt);
    stmt->Return = pos;
    stmt->Results = results;
    return stmt;
}

bool go_parse_stmt_expr(GoParseCursor *cursor, GoAstNode *stmt, StrView expected, GoAstNode **out) {
    *out = NULL;
    if (!stmt) return true;
    GoAstNodeKind kind = go_ast_node_kind(stmt);
    if (kind == GO_AST_ExprStmt) {
        *out = ((GoAstExprStmt *)stmt)->X;
        return true;
    }
    Str message = str_from(SV_LIT("expected "));
    str_append(&message, expected);
    str_append(&message, kind == GO_AST_AssignStmt ? SV_LIT(", found assignment") : SV_LIT(", found simple statement"));
    str_append(&message, SV_LIT(" (missing parentheses around composite literal?)"));
    GoAstPos pos = go_ast_node_start(stmt);
    bool ok = go_parse_syntax_error(cursor->state, pos, str_view(&message));
    str_free(&message);
    if (ok) *out = bad_expr(go_parse_nodes(cursor->state), pos, go_ast_node_end(stmt));
    return ok;
}

static bool if_header(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode **init, GoAstNode **cond) {
    *init = NULL;
    *cond = NULL;
    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    if (cursor->token == GO_TOK_LBRACE) {
        if (!go_parse_syntax_error(cursor->state, cursor->pos, SV_LIT("missing condition in if statement"))) return false;
        *cond = bad_expr(nodes, cursor->pos, cursor->pos);
        return true;
    }
    int previous = *rules->level;
    *rules->level = -1;
    bool ok = false, ignored_range;
    if (cursor->token != GO_TOK_SEMICOLON) {
        if (cursor->token == GO_TOK_VAR) {
            go_parse_cursor_next(cursor);
            if (!go_parse_syntax_error(cursor->state, cursor->pos, SV_LIT("var declaration not allowed in if initializer"))) {
                goto done;
            }
        }
        *init = go_parse_simple_stmt(cursor, rules, GO_PARSE_BASIC, &ignored_range);
        if (!*init) goto done;
    }
    GoAstNode *test = NULL;
    GoAstPos semi = 0;
    bool newline = false;
    if (cursor->token != GO_TOK_LBRACE) {
        if (cursor->token == GO_TOK_SEMICOLON) {
            semi = cursor->pos;
            newline = sv_eq(str_view(&cursor->literal), SV_LIT("\n"));
            go_parse_cursor_next(cursor);
        } else {
            GoAstPos ignored;
            if (!go_parse_expect(cursor, GO_TOK_SEMICOLON, false, &ignored)) goto done;
        }
        if (cursor->token != GO_TOK_LBRACE) {
            test = go_parse_simple_stmt(cursor, rules, GO_PARSE_BASIC, &ignored_range);
            if (!test) goto done;
        }
    } else {
        test = *init;
        *init = NULL;
    }
    if (test) {
        if (!go_parse_stmt_expr(cursor, test, SV_LIT("boolean expression"), cond)) goto done;
    } else if (semi) {
        StrView message = newline ? SV_LIT("unexpected newline, expecting { after if clause") :
                                    SV_LIT("missing condition in if statement");
        if (!go_parse_syntax_error(cursor->state, semi, message)) goto done;
    }
    if (!*cond) *cond = bad_expr(nodes, cursor->pos, cursor->pos);
    ok = true;
done:
    *rules->level = previous;
    return ok;
}

GoAstNode *go_parse_if_stmt(GoParseCursor *cursor, const GoParseExprRules *rules) {
    if (!go_parse_enter(cursor->state, cursor->pos)) return NULL;
    GoAstNode *result = NULL;
    GoAstPos pos;
    GoAstNode *init, *cond, *alternate = NULL;
    if (!go_parse_expect(cursor, GO_TOK_IF, false, &pos) || !if_header(cursor, rules, &init, &cond)) goto done;
    GoAstBlockStmt *body = go_parse_block(cursor, rules);
    if (!body) goto done;

    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    if (cursor->token == GO_TOK_ELSE) {
        go_parse_cursor_next(cursor);
        if (cursor->token == GO_TOK_IF) {
            alternate = go_parse_if_stmt(cursor, rules);
            if (!alternate) goto done;
        } else if (cursor->token == GO_TOK_LBRACE) {
            alternate = go_parse_block(cursor, rules);
            if (!alternate || !expect_semi(cursor, rules)) goto done;
        } else {
            if (!go_parse_error_expected(cursor, cursor->pos, SV_LIT("if statement or block"))) goto done;
            alternate = bad_stmt(nodes, cursor->pos, cursor->pos);
        }
    } else if (!expect_semi(cursor, rules)) {
        goto done;
    }

    GoAstIfStmt *stmt = go_ast_new_node(nodes, GO_AST_IfStmt);
    stmt->If = pos;
    stmt->Init = init;
    stmt->Cond = cond;
    stmt->Body = body;
    stmt->Else = alternate;
    result = stmt;
done:
    go_parse_leave(cursor->state, 1);
    return result;
}

static GoAstNode *case_clause(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstPos pos = cursor->pos, ignored;
    GoAstNodeArray cases = {0};
    if (cursor->token == GO_TOK_CASE) {
        go_parse_cursor_next(cursor);
        if (!go_parse_expr_list(cursor, rules, true, &cases)) {
            go_ast_list_free(&cases.list_);
            return NULL;
        }
    } else if (!go_parse_expect(cursor, GO_TOK_DEFAULT, false, &ignored)) {
        return NULL;
    }
    GoAstCaseClause *clause = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_CaseClause);
    clause->Case = pos;
    clause->List = cases;
    if (!go_parse_expect(cursor, GO_TOK_COLON, false, &clause->Colon) ||
        !go_parse_stmt_list(cursor, rules, &clause->Body)) return NULL;
    return clause;
}

static GoAstNode *communication(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNodeArray *lhs) {
    GoAstNode **items = lhs->list_.items;
    GoAstNode *first = items[0];
    GoToken token = cursor->token;
    if (token == GO_TOK_ASSIGN || token == GO_TOK_DEFINE) {
        if (lhs->list_.len > 2) {
            if (!go_parse_error_expected(cursor, go_ast_node_start(first), SV_LIT("1 or 2 expressions"))) return NULL;
            lhs->list_.len = 2;
        }
        GoAstPos pos = cursor->pos;
        go_parse_cursor_next(cursor);
        GoAstNode *rhs = go_parse_rhs(cursor, rules);
        if (!rhs) return NULL;
        GoAstAssignStmt *assign = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_AssignStmt);
        assign->Lhs = *lhs;
        lhs->list_ = (GoAstList){0};
        assign->TokPos = pos;
        assign->Tok_ = token;
        go_ast_list_push(&assign->Rhs.list_, &rhs, sizeof(rhs));
        return assign;
    }
    if (lhs->list_.len > 1 && !go_parse_error_expected(cursor, go_ast_node_start(first), SV_LIT("1 expression"))) {
        return NULL;
    }
    if (token == GO_TOK_ARROW) return send_stmt(cursor, rules, first);
    return expr_stmt(go_parse_nodes(cursor->state), first);
}

static GoAstNode *comm_clause(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstPos pos = cursor->pos, ignored;
    GoAstNode *comm = NULL;
    if (cursor->token == GO_TOK_CASE) {
        go_parse_cursor_next(cursor);
        GoAstNodeArray lhs = {0};
        if (go_parse_expr_list(cursor, rules, false, &lhs)) comm = communication(cursor, rules, &lhs);
        go_ast_list_free(&lhs.list_);
        if (!comm) return NULL;
    } else if (!go_parse_expect(cursor, GO_TOK_DEFAULT, false, &ignored)) {
        return NULL;
    }
    GoAstCommClause *clause = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_CommClause);
    clause->Case = pos;
    clause->Comm = comm;
    if (!go_parse_expect(cursor, GO_TOK_COLON, false, &clause->Colon) ||
        !go_parse_stmt_list(cursor, rules, &clause->Body)) return NULL;
    return clause;
}

static GoAstBlockStmt *clause_block(GoParseCursor *cursor, const GoParseExprRules *rules,
                                    GoAstNode *(*parse_clause)(GoParseCursor *, const GoParseExprRules *)) {
    GoAstBlockStmt *body = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_BlockStmt);
    if (!go_parse_expect(cursor, GO_TOK_LBRACE, false, &body->Lbrace)) return NULL;
    while (cursor->token == GO_TOK_CASE || cursor->token == GO_TOK_DEFAULT) {
        GoAstNode *clause = parse_clause(cursor, rules);
        if (!clause) return NULL;
        go_ast_list_push(&body->List.list_, &clause, sizeof(clause));
    }
    if (!go_parse_expect(cursor, GO_TOK_RBRACE, false, &body->Rbrace) || !expect_semi(cursor, rules)) return NULL;
    return body;
}

static bool switch_header(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode **init, GoAstNode **test) {
    *init = NULL;
    *test = NULL;
    if (cursor->token == GO_TOK_LBRACE) return true;
    int previous = *rules->level;
    *rules->level = -1;
    bool ok = false, ignored_range;
    if (cursor->token != GO_TOK_SEMICOLON) {
        *test = go_parse_simple_stmt(cursor, rules, GO_PARSE_BASIC, &ignored_range);
        if (!*test) goto done;
    }
    if (cursor->token == GO_TOK_SEMICOLON) {
        go_parse_cursor_next(cursor);
        *init = *test;
        *test = NULL;
        if (cursor->token != GO_TOK_LBRACE) {
            *test = go_parse_simple_stmt(cursor, rules, GO_PARSE_BASIC, &ignored_range);
            if (!*test) goto done;
        }
    }
    ok = true;
done:
    *rules->level = previous;
    return ok;
}

static GoAstNode *switch_stmt(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstPos pos, invalid_assign;
    GoAstNode *init, *test;
    if (!go_parse_expect(cursor, GO_TOK_SWITCH, false, &pos) || !switch_header(cursor, rules, &init, &test)) return NULL;
    bool type_switch = go_parse_type_switch_guard(test, &invalid_assign);
    if (invalid_assign && !go_parse_syntax_error(cursor->state, invalid_assign, SV_LIT("expected ':=', found '='"))) {
        return NULL;
    }
    GoAstBlockStmt *body = clause_block(cursor, rules, case_clause);
    if (!body) return NULL;
    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    if (type_switch) {
        GoAstTypeSwitchStmt *stmt = go_ast_new_node(nodes, GO_AST_TypeSwitchStmt);
        stmt->Switch = pos;
        stmt->Init = init;
        stmt->Assign = test;
        stmt->Body = body;
        return stmt;
    }
    GoAstSwitchStmt *stmt = go_ast_new_node(nodes, GO_AST_SwitchStmt);
    stmt->Switch = pos;
    stmt->Init = init;
    stmt->Body = body;
    return go_parse_stmt_expr(cursor, test, SV_LIT("switch expression"), &stmt->Tag) ? stmt : NULL;
}

static GoAstNode *select_stmt(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstPos pos;
    if (!go_parse_expect(cursor, GO_TOK_SELECT, false, &pos)) return NULL;
    GoAstBlockStmt *body = clause_block(cursor, rules, comm_clause);
    if (!body) return NULL;
    GoAstSelectStmt *stmt = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_SelectStmt);
    stmt->Select = pos;
    stmt->Body = body;
    return stmt;
}

static bool for_header(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode **init,
                       GoAstNode **test, GoAstNode **post, bool *is_range) {
    *init = NULL;
    *test = NULL;
    *post = NULL;
    *is_range = false;
    if (cursor->token == GO_TOK_LBRACE) return true;

    int previous = *rules->level;
    *rules->level = -1;
    bool ok = false, ignored_range;
    if (cursor->token == GO_TOK_RANGE) {
        GoAstNode *range = range_expr(cursor, rules);
        if (!range) goto done;
        GoAstAssignStmt *assign = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_AssignStmt);
        assign->Tok_ = GO_TOK_ILLEGAL;
        go_ast_list_push(&assign->Rhs.list_, &range, sizeof(range));
        *test = assign;
        *is_range = true;
    } else if (cursor->token != GO_TOK_SEMICOLON) {
        *test = go_parse_simple_stmt(cursor, rules, GO_PARSE_RANGE, is_range);
        if (!*test) goto done;
    }
    if (!*is_range && cursor->token == GO_TOK_SEMICOLON) {
        go_parse_cursor_next(cursor);
        *init = *test;
        *test = NULL;
        if (cursor->token != GO_TOK_SEMICOLON) {
            *test = go_parse_simple_stmt(cursor, rules, GO_PARSE_BASIC, &ignored_range);
            if (!*test) goto done;
        }
        if (!expect_semi(cursor, rules)) goto done;
        if (cursor->token != GO_TOK_LBRACE) {
            *post = go_parse_simple_stmt(cursor, rules, GO_PARSE_BASIC, &ignored_range);
            if (!*post) goto done;
        }
    }
    ok = true;
done:
    *rules->level = previous;
    return ok;
}

static GoAstNode *range_stmt(GoParseCursor *cursor, GoAstPos pos, GoAstAssignStmt *assign, GoAstBlockStmt *body) {
    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    size_t count = assign->Lhs.list_.len;
    GoAstNode **lhs = assign->Lhs.list_.items;
    if (count > 2) {
        if (!go_parse_error_expected(cursor, go_ast_node_start(lhs[count - 1]), SV_LIT("at most 2 expressions"))) {
            return NULL;
        }
        return bad_stmt(nodes, pos, go_ast_node_end(body));
    }
    GoAstUnaryExpr *range = ((GoAstNode **)assign->Rhs.list_.items)[0];
    GoAstRangeStmt *stmt = go_ast_new_node(nodes, GO_AST_RangeStmt);
    stmt->For = pos;
    stmt->Key = count ? lhs[0] : NULL;
    stmt->Value = count == 2 ? lhs[1] : NULL;
    stmt->TokPos = assign->TokPos;
    stmt->Tok_ = assign->Tok_;
    stmt->Range = go_ast_node_start(range);
    stmt->X = range->X;
    stmt->Body = body;
    return stmt;
}

static GoAstNode *for_stmt(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstPos pos;
    GoAstNode *init, *test, *post;
    bool is_range;
    if (!go_parse_expect(cursor, GO_TOK_FOR, false, &pos) ||
        !for_header(cursor, rules, &init, &test, &post, &is_range)) return NULL;

    GoAstBlockStmt *body = go_parse_block(cursor, rules);
    if (!body || !expect_semi(cursor, rules)) return NULL;
    if (is_range) return range_stmt(cursor, pos, test, body);
    GoAstForStmt *stmt = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_ForStmt);
    stmt->For = pos;
    stmt->Init = init;
    stmt->Post = post;
    stmt->Body = body;
    return go_parse_stmt_expr(cursor, test, SV_LIT("boolean or range expression"), &stmt->Cond) ? stmt : NULL;
}

static GoAstNode *statement(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    switch (cursor->token) {
        case GO_TOK_CONST: case GO_TOK_TYPE: case GO_TOK_VAR: {
            GoAstDeclStmt *stmt = go_ast_new_node(nodes, GO_AST_DeclStmt);
            stmt->Decl = go_parse_decl(cursor, rules, rules->stmt_start);
            return stmt->Decl ? stmt : NULL;
        }
        case GO_TOK_IDENT: case GO_TOK_INT: case GO_TOK_FLOAT: case GO_TOK_IMAG: case GO_TOK_CHAR:
        case GO_TOK_STRING: case GO_TOK_FUNC: case GO_TOK_LPAREN: case GO_TOK_LBRACK: case GO_TOK_STRUCT:
        case GO_TOK_MAP: case GO_TOK_CHAN: case GO_TOK_INTERFACE: case GO_TOK_ADD: case GO_TOK_SUB:
        case GO_TOK_MUL: case GO_TOK_AND: case GO_TOK_XOR: case GO_TOK_ARROW: case GO_TOK_NOT: {
            bool ignored_range;
            GoAstNode *stmt = go_parse_simple_stmt(cursor, rules, GO_PARSE_LABEL, &ignored_range);
            if (!stmt || (go_ast_node_kind(stmt) != GO_AST_LabeledStmt && !expect_semi(cursor, rules))) return NULL;
            return stmt;
        }
        case GO_TOK_GO: case GO_TOK_DEFER:
            return go_parse_call_stmt(cursor, rules, cursor->token);
        case GO_TOK_RETURN:
            return go_parse_return_stmt(cursor, rules);
        case GO_TOK_BREAK: case GO_TOK_CONTINUE: case GO_TOK_GOTO: case GO_TOK_FALLTHROUGH:
            return go_parse_branch(cursor, cursor->token, rules->stmt_start);
        case GO_TOK_LBRACE: {
            GoAstBlockStmt *block = go_parse_block(cursor, rules);
            return block && expect_semi(cursor, rules) ? block : NULL;
        }
        case GO_TOK_IF:
            return go_parse_if_stmt(cursor, rules);
        case GO_TOK_SWITCH:
            return switch_stmt(cursor, rules);
        case GO_TOK_SELECT:
            return select_stmt(cursor, rules);
        case GO_TOK_FOR:
            return for_stmt(cursor, rules);
        case GO_TOK_SEMICOLON: case GO_TOK_RBRACE: {
            GoAstEmptyStmt *empty = go_ast_new_node(nodes, GO_AST_EmptyStmt);
            empty->Semicolon = cursor->pos;
            empty->Implicit = cursor->token == GO_TOK_RBRACE || sv_eq(str_view(&cursor->literal), SV_LIT("\n"));
            if (cursor->token == GO_TOK_SEMICOLON) go_parse_cursor_next(cursor);
            return empty;
        }
        default: {
            GoAstPos pos = cursor->pos;
            if (!go_parse_error_expected(cursor, pos, SV_LIT("statement"))) return NULL;
            go_parse_advance(cursor, rules->stmt_start);
            return bad_stmt(nodes, pos, cursor->pos);
        }
    }
}

GoAstNode *go_parse_stmt(GoParseCursor *cursor, const GoParseExprRules *rules) {
    if (!go_parse_enter(cursor->state, cursor->pos)) return NULL;
    GoAstNode *stmt = statement(cursor, rules);
    go_parse_leave(cursor->state, 1);
    return stmt;
}
