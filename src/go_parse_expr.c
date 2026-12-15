// Go expression disambiguation. Copyright 2009 The Go Authors. All rights reserved.
// BSD-style license; the full notice is in go_parse.c.

#include "go_parse_expr.h"

GoParseTypeParam go_parse_extract_name(GoAstStorage *nodes, GoAstNode *expr, bool force) {
    switch (go_ast_node_kind(expr)) {
        case GO_AST_Ident:
            return (GoParseTypeParam){.name = expr};
        case GO_AST_BinaryExpr: {
            const GoAstBinaryExpr *binary = expr;
            if (binary->Op == GO_TOK_MUL && go_ast_node_kind(binary->X) == GO_AST_Ident &&
                (force || go_ast_is_type_element(binary->Y))) {
                GoAstStarExpr *type = go_ast_new_node(nodes, GO_AST_StarExpr);
                type->Star = binary->OpPos;
                type->X = binary->Y;
                return (GoParseTypeParam){.name = binary->X, .type = type};
            }
            if (binary->Op == GO_TOK_OR) {
                GoParseTypeParam left = go_parse_extract_name(nodes, binary->X, force || go_ast_is_type_element(binary->Y));
                if (left.name && left.type) {
                    GoAstBinaryExpr *type = go_ast_new_node(nodes, GO_AST_BinaryExpr);
                    *type = *binary;
                    type->X = left.type;
                    return (GoParseTypeParam){.name = left.name, .type = type};
                }
            }
            break;
        }
        case GO_AST_CallExpr: {
            const GoAstCallExpr *call = expr;
            GoAstNode *const *args = call->Args.list_.items;
            if (go_ast_node_kind(call->Fun) == GO_AST_Ident && call->Args.list_.len == 1 &&
                call->Ellipsis == 0 && (force || go_ast_is_type_element(args[0]))) {
                GoAstParenExpr *type = go_ast_new_node(nodes, GO_AST_ParenExpr);
                type->Lparen = call->Lparen;
                type->X = args[0];
                type->Rparen = call->Rparen;
                return (GoParseTypeParam){.name = call->Fun, .type = type};
            }
            break;
        }
        default:
            break;
    }
    return (GoParseTypeParam){.type = expr};
}

GoAstNode *go_parse_pack_index(GoAstStorage *nodes, GoAstNode *expr, GoAstPos open,
                             GoAstNodeArray *indices, GoAstPos close) {
    if (indices->list_.len == 1) {
        GoAstNode *const *items = indices->list_.items;
        GoAstIndexExpr *index = go_ast_new_node(nodes, GO_AST_IndexExpr);
        index->X = expr;
        index->Lbrack = open;
        index->Index = items[0];
        index->Rbrack = close;
        return index;
    }
    GoAstIndexListExpr *index = go_ast_new_node(nodes, GO_AST_IndexListExpr);
    index->X = expr;
    index->Lbrack = open;
    index->Indices.list_ = indices->list_;
    indices->list_ = (GoAstList){0};
    index->Rbrack = close;
    return index;
}

static bool is_type_switch_assert(const GoAstNode *expr) {
    return go_ast_node_kind(expr) == GO_AST_TypeAssertExpr && !((const GoAstTypeAssertExpr *)expr)->Type;
}

bool go_parse_type_switch_guard(const GoAstNode *stmt, GoAstPos *invalid_assign) {
    *invalid_assign = 0;
    switch (go_ast_node_kind(stmt)) {
        case GO_AST_ExprStmt:
            return is_type_switch_assert(((const GoAstExprStmt *)stmt)->X);
        case GO_AST_AssignStmt: {
            const GoAstAssignStmt *assign = stmt;
            GoAstNode *const *rhs = assign->Rhs.list_.items;
            if (assign->Lhs.list_.len != 1 || assign->Rhs.list_.len != 1 || !is_type_switch_assert(rhs[0])) {
                return false;
            }
            if (assign->Tok_ == GO_TOK_ASSIGN) {
                *invalid_assign = assign->TokPos;
                return true;
            }
            return assign->Tok_ == GO_TOK_DEFINE;
        }
        default:
            return false;
    }
}

static GoAstNode *bad_expr(GoParseCursor *cursor, GoAstPos from, GoAstPos to) {
    GoAstBadExpr *bad = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_BadExpr);
    bad->From = from;
    bad->To = to;
    return bad;
}

static GoAstNode *selector_or_assertion(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode *expr) {
    go_parse_cursor_next(cursor);
    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    if (cursor->token == GO_TOK_LPAREN) {
        GoAstPos open, close;
        if (!go_parse_expect(cursor, GO_TOK_LPAREN, false, &open)) return NULL;
        GoAstNode *type = NULL;
        if (cursor->token == GO_TOK_TYPE) {
            go_parse_cursor_next(cursor);
        } else {
            type = go_parse_type(cursor, rules);
            if (!type) return NULL;
        }
        GoAstTypeAssertExpr *assertion = go_ast_new_node(nodes, GO_AST_TypeAssertExpr);
        if (!go_parse_expect(cursor, GO_TOK_RPAREN, false, &close)) return NULL;
        assertion->X = expr;
        assertion->Type = type;
        assertion->Lparen = open;
        assertion->Rparen = close;
        return assertion;
    }
    GoAstSelectorExpr *selector;
    GoAstIdent *name;
    if (cursor->token == GO_TOK_IDENT) {
        selector = go_ast_new_node(nodes, GO_AST_SelectorExpr);
        name = go_parse_ident(cursor);
        if (!name) return NULL;
    } else {
        GoAstPos pos = cursor->pos;
        if (!go_parse_error_expected(cursor, pos, SV_LIT("selector or type assertion"))) return NULL;
        if (cursor->token != GO_TOK_RBRACE) go_parse_cursor_next(cursor);
        name = go_ast_new_node(nodes, GO_AST_Ident);
        name->NamePos = pos;
        str_set(&name->Name.value_, SV_LIT("_"));
        selector = go_ast_new_node(nodes, GO_AST_SelectorExpr);
    }
    selector->X = expr;
    selector->Sel = name;
    return selector;
}

static GoAstNode *index_expr(GoAstStorage *nodes, GoAstNode *expr, GoAstPos open, GoAstNode *index, GoAstPos close) {
    GoAstIndexExpr *result = go_ast_new_node(nodes, GO_AST_IndexExpr);
    result->X = expr;
    result->Lbrack = open;
    result->Index = index;
    result->Rbrack = close;
    return result;
}

static GoAstNode *slice_expr(GoParseCursor *cursor, GoAstNode *expr, GoAstPos open, GoAstPos close,
                             GoAstNode *indices[3], int count, const GoAstPos colons[2]) {
    if (count == 2) {
        if (!indices[1]) {
            if (!go_parse_syntax_error(cursor->state, colons[0], SV_LIT("middle index required in 3-index slice"))) {
                return NULL;
            }
            indices[1] = bad_expr(cursor, colons[0] + 1, colons[1]);
        }
        if (!indices[2]) {
            if (!go_parse_syntax_error(cursor->state, colons[1], SV_LIT("final index required in 3-index slice"))) {
                return NULL;
            }
            indices[2] = bad_expr(cursor, colons[1] + 1, close);
        }
    }
    GoAstSliceExpr *slice = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_SliceExpr);
    slice->X = expr;
    slice->Lbrack = open;
    slice->Rbrack = close;
    slice->Low = indices[0];
    slice->High = indices[1];
    slice->Max = indices[2];
    slice->Slice3 = count == 2;
    return slice;
}

static GoAstNode *index_or_slice(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode *expr) {
    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    GoAstPos open, close;
    if (!go_parse_expect(cursor, GO_TOK_LBRACK, false, &open)) return NULL;
    if (cursor->token == GO_TOK_RBRACK) {
        close = cursor->pos;
        if (!go_parse_error_expected(cursor, close, SV_LIT("operand"))) return NULL;
        go_parse_cursor_next(cursor);
        GoAstIndexExpr *empty = index_expr(nodes, expr, open, NULL, close);
        empty->Index = bad_expr(cursor, close, close);
        return empty;
    }

    GoAstNode *result = NULL;
    GoAstNodeArray args = {0};
    GoAstNode *indices[3] = {0};
    GoAstPos colons[2];
    int count = 0;
    int level = (*rules->level)++;
    if (cursor->token != GO_TOK_COLON) {
        indices[0] = go_parse_rhs(cursor, rules);
        if (!indices[0]) goto done;
    }
    if (cursor->token == GO_TOK_COLON) {
        while (cursor->token == GO_TOK_COLON && count < 2) {
            colons[count++] = cursor->pos;
            go_parse_cursor_next(cursor);
            if (cursor->token != GO_TOK_COLON && cursor->token != GO_TOK_RBRACK && cursor->token != GO_TOK_EOF_) {
                indices[count] = go_parse_rhs(cursor, rules);
                if (!indices[count]) goto done;
            }
        }
    } else if (cursor->token == GO_TOK_COMMA) {
        go_ast_list_push(&args.list_, &indices[0], sizeof(indices[0]));
        while (cursor->token == GO_TOK_COMMA) {
            go_parse_cursor_next(cursor);
            if (cursor->token != GO_TOK_RBRACK && cursor->token != GO_TOK_EOF_) {
                GoAstNode *arg = go_parse_type(cursor, rules);
                if (!arg) goto done;
                go_ast_list_push(&args.list_, &arg, sizeof(arg));
            }
        }
    }
    *rules->level = level;
    if (!go_parse_expect(cursor, GO_TOK_RBRACK, false, &close)) goto done;
    if (count) {
        result = slice_expr(cursor, expr, open, close, indices, count, colons);
    } else if (args.list_.len) {
        result = go_parse_pack_index(nodes, expr, open, &args, close);
    } else {
        result = index_expr(nodes, expr, open, indices[0], close);
    }
done:
    *rules->level = level;
    go_ast_list_free(&args.list_);
    return result;
}

static GoAstCallExpr *call_expr(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode *fun) {
    GoAstPos open, close, ellipsis = 0;
    if (!go_parse_expect(cursor, GO_TOK_LPAREN, false, &open)) return NULL;

    GoAstCallExpr *call = NULL;
    GoAstNodeArray args = {0};
    int level = (*rules->level)++;
    while (cursor->token != GO_TOK_RPAREN && cursor->token != GO_TOK_EOF_ && !ellipsis) {
        GoAstNode *arg = go_parse_rhs(cursor, rules);
        if (!arg) goto done;
        go_ast_list_push(&args.list_, &arg, sizeof(arg));
        if (cursor->token == GO_TOK_ELLIPSIS) {
            ellipsis = cursor->pos;
            go_parse_cursor_next(cursor);
        }
        bool comma;
        if (!go_parse_at_comma(cursor, SV_LIT("argument list"), GO_TOK_RPAREN, &comma)) goto done;
        if (!comma) break;
        go_parse_cursor_next(cursor);
    }
    *rules->level = level;
    if (!go_parse_expect_closing(cursor, GO_TOK_RPAREN, SV_LIT("argument list"), &close)) goto done;
    call = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_CallExpr);
    call->Fun = fun;
    call->Lparen = open;
    call->Args = args;
    call->Ellipsis = ellipsis;
    call->Rparen = close;
    args = (GoAstNodeArray){0};
done:
    *rules->level = level;
    go_ast_list_free(&args.list_);
    return call;
}

static GoAstNode *literal_value(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode *type);

static GoAstNode *element_value(GoParseCursor *cursor, const GoParseExprRules *rules) {
    if (cursor->token == GO_TOK_LBRACE) return literal_value(cursor, rules, NULL);
    return go_parse_binary(cursor, rules, NULL, GO_LOWEST_PREC + 1);
}

static GoAstNode *element(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstNode *key = element_value(cursor, rules);
    if (!key || cursor->token != GO_TOK_COLON) return key;
    GoAstPos colon = cursor->pos;
    go_parse_cursor_next(cursor);
    GoAstKeyValueExpr *pair = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_KeyValueExpr);
    pair->Key = key;
    pair->Colon = colon;
    pair->Value = element_value(cursor, rules);
    return pair->Value ? pair : NULL;
}

static GoAstNode *literal_value(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode *type) {
    GoAstNodeArray elements = {0};
    GoAstCompositeLit *literal = NULL;
    GoAstPos open, close;
    int level = *rules->level;
    if (!go_parse_enter(cursor->state, cursor->pos)) return NULL;
    if (!go_parse_expect(cursor, GO_TOK_LBRACE, false, &open)) goto done;
    ++*rules->level;
    while (cursor->token != GO_TOK_RBRACE && cursor->token != GO_TOK_EOF_) {
        GoAstNode *value = element(cursor, rules);
        if (!value) goto done;
        go_ast_list_push(&elements.list_, &value, sizeof(value));
        bool comma;
        if (!go_parse_at_comma(cursor, SV_LIT("composite literal"), GO_TOK_RBRACE, &comma)) goto done;
        if (!comma) break;
        go_parse_cursor_next(cursor);
    }
    *rules->level = level;
    if (!go_parse_expect_closing(cursor, GO_TOK_RBRACE, SV_LIT("composite literal"), &close)) goto done;
    literal = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_CompositeLit);
    literal->Type = type;
    literal->Lbrace = open;
    literal->Rbrace = close;
    literal->Elts = elements;
    elements = (GoAstNodeArray){0};
done:
    *rules->level = level;
    go_ast_list_free(&elements.list_);
    go_parse_leave(cursor->state, 1);
    return literal;
}

static bool can_begin_composite(const GoAstNode *type, int level) {
    switch (go_ast_node_kind(type)) {
        case GO_AST_BadExpr:
        case GO_AST_Ident:
        case GO_AST_SelectorExpr:
        case GO_AST_IndexExpr:
        case GO_AST_IndexListExpr:
            return level >= 0;
        case GO_AST_ArrayType:
        case GO_AST_StructType:
        case GO_AST_MapType:
            return true;
        default:
            return false;
    }
}

static GoAstNode *parse_operand(GoParseCursor *cursor, const GoParseExprRules *rules) {
    switch (cursor->token) {
        case GO_TOK_IDENT:
            return go_parse_ident(cursor);
        case GO_TOK_INT:
        case GO_TOK_FLOAT:
        case GO_TOK_IMAG:
        case GO_TOK_CHAR:
        case GO_TOK_STRING:
            return go_parse_basic_lit(cursor);
        case GO_TOK_LPAREN: {
            GoAstPos open = cursor->pos, close;
            go_parse_cursor_next(cursor);
            ++*rules->level;
            GoAstNode *inner = go_parse_rhs(cursor, rules);
            --*rules->level;
            if (!inner) return NULL;
            GoAstParenExpr *paren = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_ParenExpr);
            if (!go_parse_expect(cursor, GO_TOK_RPAREN, false, &close)) return NULL;
            paren->Lparen = open;
            paren->X = inner;
            paren->Rparen = close;
            return paren;
        }
        case GO_TOK_FUNC: {
            GoAstFuncType *type = go_parse_func_type(cursor, rules);
            if (!type || cursor->token != GO_TOK_LBRACE) return type;
            ++*rules->level;
            GoAstBlockStmt *body = go_parse_block(cursor, rules);
            --*rules->level;
            if (!body) return NULL;
            GoAstFuncLit *literal = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_FuncLit);
            literal->Type = type;
            literal->Body = body;
            return literal;
        }
        default: {
            GoAstNode *type;
            if (!go_parse_try_type(cursor, rules, &type)) return NULL;
            if (type) return type;
            GoAstPos pos = cursor->pos;
            if (!go_parse_error_expected(cursor, pos, SV_LIT("operand"))) return NULL;
            go_parse_advance(cursor, rules->stmt_start);
            return bad_expr(cursor, pos, cursor->pos);
        }
    }
}

GoAstNode *go_parse_primary(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode *expr) {
    if (!expr) expr = parse_operand(cursor, rules);
    int depth = 0;
    while (expr) {
        ++depth;
        if (!go_parse_enter(cursor->state, cursor->pos)) {
            expr = NULL;
            break;
        }
        switch (cursor->token) {
            case GO_TOK_PERIOD:
                expr = selector_or_assertion(cursor, rules, expr);
                break;
            case GO_TOK_LBRACK:
                expr = index_or_slice(cursor, rules, expr);
                break;
            case GO_TOK_LPAREN:
                expr = call_expr(cursor, rules, expr);
                break;
            case GO_TOK_LBRACE: {
                const GoAstNode *type = go_ast_unparen(expr);
                if (!can_begin_composite(type, *rules->level)) goto done;
                if (type != expr && !go_parse_syntax_error(cursor->state, go_ast_node_start(type),
                                                         SV_LIT("cannot parenthesize type in composite literal"))) {
                    expr = NULL;
                    goto done;
                }
                expr = literal_value(cursor, rules, expr);
                break;
            }
            default:
                goto done;
        }
    }
done:
    go_parse_leave(cursor->state, depth);
    return expr;
}

static GoAstNode *receive(GoParseCursor *cursor, GoAstPos arrow, GoAstNode *operand) {
    if (go_ast_node_kind(operand) != GO_AST_ChanType) {
        GoAstUnaryExpr *unary = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_UnaryExpr);
        unary->OpPos = arrow;
        unary->Op = GO_TOK_ARROW;
        unary->X = operand;
        return unary;
    }

    GoAstNode *channel = operand;
    int direction = GO_AST_SEND;
    while (direction == GO_AST_SEND && go_ast_node_kind(channel) == GO_AST_ChanType) {
        GoAstChanType *type = channel;
        if (type->Dir == GO_AST_RECV && !go_parse_error_expected(cursor, type->Arrow, SV_LIT("'chan'"))) {
            return NULL;
        }
        GoAstPos previous_arrow = type->Arrow;
        type->Begin = arrow;
        type->Arrow = arrow;
        arrow = previous_arrow;
        direction = type->Dir;
        type->Dir = GO_AST_RECV;
        channel = type->Value;
    }
    if (direction == GO_AST_SEND && !go_parse_error_expected(cursor, arrow, SV_LIT("channel type"))) return NULL;
    return operand;
}

static GoAstNode *parse_unary(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstPos pos = cursor->pos;
    if (!go_parse_enter(cursor->state, pos)) return NULL;
    GoToken token = cursor->token;
    GoAstNode *result;
    switch (token) {
        case GO_TOK_ADD:
        case GO_TOK_SUB:
        case GO_TOK_NOT:
        case GO_TOK_XOR:
        case GO_TOK_AND:
        case GO_TOK_TILDE: {
            go_parse_cursor_next(cursor);
            GoAstUnaryExpr *unary = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_UnaryExpr);
            unary->OpPos = pos;
            unary->Op = token;
            unary->X = parse_unary(cursor, rules);
            result = unary->X ? unary : NULL;
            break;
        }
        case GO_TOK_MUL: {
            go_parse_cursor_next(cursor);
            GoAstStarExpr *star = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_StarExpr);
            star->Star = pos;
            star->X = parse_unary(cursor, rules);
            result = star->X ? star : NULL;
            break;
        }
        case GO_TOK_ARROW: {
            go_parse_cursor_next(cursor);
            GoAstNode *operand = parse_unary(cursor, rules);
            result = operand ? receive(cursor, pos, operand) : NULL;
            break;
        }
        default:
            result = go_parse_primary(cursor, rules, NULL);
            break;
    }
    go_parse_leave(cursor->state, 1);
    return result;
}

GoAstNode *go_parse_binary(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode *expr, int precedence) {
    if (!expr) expr = parse_unary(cursor, rules);
    int depth = 0;
    while (expr) {
        ++depth;
        if (!go_parse_enter(cursor->state, cursor->pos)) {
            expr = NULL;
            break;
        }
        GoToken token = cursor->token;
        if (*rules->in_rhs && token == GO_TOK_ASSIGN) token = GO_TOK_EQL;
        int op_precedence = go_token_precedence(token);
        if (op_precedence < precedence) break;

        GoAstPos pos;
        if (!go_parse_expect(cursor, token, false, &pos)) {
            expr = NULL;
            break;
        }
        GoAstNode *right = go_parse_binary(cursor, rules, NULL, op_precedence + 1);
        if (!right) {
            expr = NULL;
            break;
        }

        GoAstBinaryExpr *binary = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_BinaryExpr);
        binary->X = expr;
        binary->OpPos = pos;
        binary->Op = token;
        binary->Y = right;
        expr = binary;
    }
    go_parse_leave(cursor->state, depth);
    return expr;
}

GoAstNode *go_parse_rhs(GoParseCursor *cursor, const GoParseExprRules *rules) {
    bool previous = *rules->in_rhs;
    *rules->in_rhs = true;
    GoAstNode *expr = go_parse_binary(cursor, rules, NULL, GO_LOWEST_PREC + 1);
    *rules->in_rhs = previous;
    return expr;
}
