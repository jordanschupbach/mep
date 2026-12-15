// Go type grammar. Copyright 2009 The Go Authors. All rights reserved.
// BSD-style license; the full notice is in go_parse.c.

#include "go_parse_expr.h"

GoAstNode *go_parse_type_name(GoParseCursor *cursor, GoAstIdent *name) {
    if (!name) name = go_parse_ident(cursor);
    if (!name || cursor->token != GO_TOK_PERIOD) return name;
    go_parse_cursor_next(cursor);
    GoAstSelectorExpr *selector = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_SelectorExpr);
    selector->X = name;
    selector->Sel = go_parse_ident(cursor);
    return selector->Sel ? selector : NULL;
}

GoAstNode *go_parse_type_instance(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode *type) {
    GoAstPos open, close;
    if (!go_parse_expect(cursor, GO_TOK_LBRACK, false, &open)) return NULL;
    GoAstNode *result = NULL;
    GoAstNodeArray args = {0};
    int level = (*rules->level)++;
    while (cursor->token != GO_TOK_RBRACK && cursor->token != GO_TOK_EOF_) {
        GoAstNode *arg = go_parse_type(cursor, rules);
        if (!arg) goto done;
        go_ast_list_push(&args.list_, &arg, sizeof(arg));
        bool comma;
        if (!go_parse_at_comma(cursor, SV_LIT("type argument list"), GO_TOK_RBRACK, &comma)) goto done;
        if (!comma) break;
        go_parse_cursor_next(cursor);
    }
    *rules->level = level;
    if (!go_parse_expect_closing(cursor, GO_TOK_RBRACK, SV_LIT("type argument list"), &close)) goto done;
    if (args.list_.len) {
        result = go_parse_pack_index(go_parse_nodes(cursor->state), type, open, &args, close);
    } else if (go_parse_error_expected(cursor, close, SV_LIT("type argument list"))) {
        GoAstStorage *nodes = go_parse_nodes(cursor->state);
        GoAstIndexExpr *index = go_ast_new_node(nodes, GO_AST_IndexExpr);
        GoAstBadExpr *bad = go_ast_new_node(nodes, GO_AST_BadExpr);
        bad->From = open + 1;
        bad->To = close;
        index->X = type;
        index->Lbrack = open;
        index->Index = bad;
        index->Rbrack = close;
        result = index;
    }
done:
    *rules->level = level;
    go_ast_list_free(&args.list_);
    return result;
}

GoAstNode *go_parse_qualified_type(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstIdent *name) {
    GoAstNode *type = go_parse_type_name(cursor, name);
    if (!type || cursor->token != GO_TOK_LBRACK) return type;
    return go_parse_type_instance(cursor, rules, type);
}

GoAstNode *go_parse_array_type(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstPos open, GoAstNode *len) {
    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    if (!len) {
        ++*rules->level;
        if (cursor->token == GO_TOK_ELLIPSIS) {
            GoAstEllipsis *ellipsis = go_ast_new_node(nodes, GO_AST_Ellipsis);
            ellipsis->Ellipsis_ = cursor->pos;
            len = ellipsis;
            go_parse_cursor_next(cursor);
        } else if (cursor->token != GO_TOK_RBRACK) {
            len = go_parse_rhs(cursor, rules);
            if (!len) {
                --*rules->level;
                return NULL;
            }
        }
        --*rules->level;
    }
    if (cursor->token == GO_TOK_COMMA) {
        if (!go_parse_syntax_error(cursor->state, cursor->pos, SV_LIT("unexpected comma; expecting ]"))) return NULL;
        go_parse_cursor_next(cursor);
    }
    GoAstPos close;
    if (!go_parse_expect(cursor, GO_TOK_RBRACK, false, &close)) return NULL;
    GoAstArrayType *array = go_ast_new_node(nodes, GO_AST_ArrayType);
    array->Lbrack = open;
    array->Len = len;
    array->Elt = go_parse_type(cursor, rules);
    return array->Elt ? array : NULL;
}

GoParseTypeParam go_parse_array_field(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstIdent *name) {
    GoAstPos open, close, trailing_comma = 0;
    GoParseTypeParam result = {0};
    if (!go_parse_expect(cursor, GO_TOK_LBRACK, false, &open)) return result;
    GoAstNodeArray args = {0};
    int level = *rules->level;
    if (cursor->token != GO_TOK_RBRACK) {
        ++*rules->level;
        for (;;) {
            GoAstNode *arg = go_parse_rhs(cursor, rules);
            if (!arg) goto done;
            go_ast_list_push(&args.list_, &arg, sizeof(arg));
            if (cursor->token != GO_TOK_COMMA) break;
            GoAstPos comma = cursor->pos;
            go_parse_cursor_next(cursor);
            if (cursor->token == GO_TOK_RBRACK) {
                trailing_comma = comma;
                break;
            }
        }
    }
    *rules->level = level;
    if (!go_parse_expect(cursor, GO_TOK_RBRACK, false, &close)) goto done;
    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    if (!args.list_.len) {
        GoAstArrayType *array = go_ast_new_node(nodes, GO_AST_ArrayType);
        array->Lbrack = open;
        array->Elt = go_parse_type(cursor, rules);
        if (array->Elt) result = (GoParseTypeParam){.name = name, .type = array};
        goto done;
    }
    if (args.list_.len == 1) {
        GoAstNode *elt;
        if (!go_parse_try_type(cursor, rules, &elt)) goto done;
        if (elt) {
            if (trailing_comma &&
                !go_parse_syntax_error(cursor->state, trailing_comma, SV_LIT("unexpected comma; expecting ]"))) {
                goto done;
            }
            GoAstArrayType *array = go_ast_new_node(nodes, GO_AST_ArrayType);
            array->Lbrack = open;
            array->Len = ((GoAstNode **)args.list_.items)[0];
            array->Elt = elt;
            result = (GoParseTypeParam){.name = name, .type = array};
            goto done;
        }
    }
    result.type = go_parse_pack_index(nodes, name, open, &args, close);
done:
    *rules->level = level;
    go_ast_list_free(&args.list_);
    return result;
}

static GoAstNode *pointer_type(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstStarExpr *star = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_StarExpr);
    if (!go_parse_expect(cursor, GO_TOK_MUL, false, &star->Star)) return NULL;
    star->X = go_parse_type(cursor, rules);
    return star->X ? star : NULL;
}

GoAstNode *go_parse_dots_type(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstEllipsis *ellipsis = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_Ellipsis);
    if (!go_parse_expect(cursor, GO_TOK_ELLIPSIS, false, &ellipsis->Ellipsis_)) return NULL;
    ellipsis->Elt = go_parse_type(cursor, rules);
    return ellipsis->Elt ? ellipsis : NULL;
}

static GoAstNode *map_type(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstMapType *map = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_MapType);
    GoAstPos bracket;
    if (!go_parse_expect(cursor, GO_TOK_MAP, false, &map->Map) ||
        !go_parse_expect(cursor, GO_TOK_LBRACK, false, &bracket)) return NULL;
    map->Key = go_parse_type(cursor, rules);
    if (!map->Key || !go_parse_expect(cursor, GO_TOK_RBRACK, false, &bracket)) return NULL;
    map->Value = go_parse_type(cursor, rules);
    return map->Value ? map : NULL;
}

static GoAstNode *channel_type(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstPos begin = cursor->pos, arrow = 0;
    int dir = GO_AST_SEND | GO_AST_RECV;
    if (cursor->token == GO_TOK_CHAN) {
        go_parse_cursor_next(cursor);
        if (cursor->token == GO_TOK_ARROW) {
            arrow = cursor->pos;
            go_parse_cursor_next(cursor);
            dir = GO_AST_SEND;
        }
    } else {
        GoAstPos keyword;
        if (!go_parse_expect(cursor, GO_TOK_ARROW, false, &arrow) ||
            !go_parse_expect(cursor, GO_TOK_CHAN, false, &keyword)) return NULL;
        dir = GO_AST_RECV;
    }
    GoAstChanType *channel = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_ChanType);
    channel->Begin = begin;
    channel->Arrow = arrow;
    channel->Dir = dir;
    channel->Value = go_parse_type(cursor, rules);
    return channel->Value ? channel : NULL;
}

static GoAstNode *parenthesized_type(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstPos open = cursor->pos;
    go_parse_cursor_next(cursor);
    GoAstParenExpr *paren = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_ParenExpr);
    paren->Lparen = open;
    paren->X = go_parse_type(cursor, rules);
    if (!paren->X || !go_parse_expect(cursor, GO_TOK_RPAREN, false, &paren->Rparen)) return NULL;
    return paren;
}

bool go_parse_try_type(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode **type) {
    *type = NULL;
    if (!go_parse_enter(cursor->state, cursor->pos)) return false;
    switch (cursor->token) {
        case GO_TOK_IDENT:
            *type = go_parse_qualified_type(cursor, rules, NULL);
            break;
        case GO_TOK_LBRACK: {
            GoAstPos open;
            if (go_parse_expect(cursor, GO_TOK_LBRACK, false, &open)) {
                *type = go_parse_array_type(cursor, rules, open, NULL);
            }
            break;
        }
        case GO_TOK_STRUCT:
            *type = go_parse_struct_type(cursor, rules);
            break;
        case GO_TOK_MUL:
            *type = pointer_type(cursor, rules);
            break;
        case GO_TOK_FUNC:
            *type = go_parse_func_type(cursor, rules);
            break;
        case GO_TOK_INTERFACE:
            *type = go_parse_interface_type(cursor, rules);
            break;
        case GO_TOK_MAP:
            *type = map_type(cursor, rules);
            break;
        case GO_TOK_CHAN:
        case GO_TOK_ARROW:
            *type = channel_type(cursor, rules);
            break;
        case GO_TOK_LPAREN:
            *type = parenthesized_type(cursor, rules);
            break;
        default:
            go_parse_leave(cursor->state, 1);
            return true;
    }
    go_parse_leave(cursor->state, 1);
    return *type != NULL;
}

GoAstNode *go_parse_type(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstNode *type;
    if (!go_parse_try_type(cursor, rules, &type)) return NULL;
    if (type) return type;
    GoAstPos pos = cursor->pos;
    if (!go_parse_error_expected(cursor, pos, SV_LIT("type"))) return NULL;
    go_parse_advance(cursor, rules->expr_end);
    GoAstBadExpr *bad = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_BadExpr);
    bad->From = pos;
    bad->To = cursor->pos;
    return bad;
}
