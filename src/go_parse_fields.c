// Go aggregate types and field lists. Copyright 2009 The Go Authors.
// BSD-style license; the full notice is in go_parse.c.

#include "go_parse_expr.h"

static GoAstNode *embedded_field(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstPos outer_star = 0;
    if (cursor->token == GO_TOK_MUL) {
        outer_star = cursor->pos;
        go_parse_cursor_next(cursor);
    }
    bool parenthesized = cursor->token == GO_TOK_LPAREN;
    if (parenthesized) {
        if (!go_parse_syntax_error(cursor->state, cursor->pos, SV_LIT("cannot parenthesize embedded type"))) return NULL;
        go_parse_cursor_next(cursor);
    }
    GoAstStarExpr *inner_star = NULL;
    if (!outer_star && cursor->token == GO_TOK_MUL) {
        GoAstPos pos = cursor->pos;
        go_parse_cursor_next(cursor);
        inner_star = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_StarExpr);
        inner_star->Star = pos;
    }
    GoAstNode *type = go_parse_qualified_type(cursor, rules, NULL);
    if (!type) return NULL;
    if (parenthesized && cursor->token == GO_TOK_RPAREN) go_parse_cursor_next(cursor);
    if (inner_star) {
        inner_star->X = type;
        return inner_star;
    }
    if (outer_star) {
        GoAstStarExpr *star = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_StarExpr);
        star->Star = outer_star;
        star->X = type;
        return star;
    }
    return type;
}

static GoAstNode *field_type(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstIdentArray *names) {
    if (cursor->token != GO_TOK_IDENT) return embedded_field(cursor, rules);
    GoAstIdent *name = go_parse_ident(cursor);
    if (!name) return NULL;
    switch (cursor->token) {
        case GO_TOK_PERIOD:
            return go_parse_qualified_type(cursor, rules, name);
        case GO_TOK_STRING:
        case GO_TOK_SEMICOLON:
        case GO_TOK_RBRACE:
            return name;
        default:
            break;
    }
    go_ast_list_push(&names->list_, &name, sizeof(name));
    while (cursor->token == GO_TOK_COMMA) {
        go_parse_cursor_next(cursor);
        GoAstIdent *next = go_parse_ident(cursor);
        if (!next) return NULL;
        go_ast_list_push(&names->list_, &next, sizeof(next));
    }
    if (names->list_.len == 1 && cursor->token == GO_TOK_LBRACK) {
        GoParseTypeParam field = go_parse_array_field(cursor, rules, name);
        if (!field.name) names->list_.len = 0;
        return field.type;
    }
    return go_parse_type(cursor, rules);
}

static GoAstField *struct_field(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstCommentGroup *doc = cursor->lead_comment, *comment;
    GoAstIdentArray names = {0};
    GoAstField *field = NULL;
    GoAstNode *type = field_type(cursor, rules, &names);
    if (type) {
        GoAstBasicLit *tag = cursor->token == GO_TOK_STRING ? go_parse_basic_lit(cursor) : NULL;
        if (go_parse_expect_semi(cursor, rules->stmt_start, &comment)) {
            field = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_Field);
            field->Doc = doc;
            field->Names = names;
            field->Type = type;
            field->Tag = tag;
            field->Comment = comment;
            return field;
        }
    }
    go_ast_list_free(&names.list_);
    return NULL;
}

GoAstStructType *go_parse_struct_type(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstPos keyword, open;
    if (!go_parse_expect(cursor, GO_TOK_STRUCT, false, &keyword) ||
        !go_parse_expect(cursor, GO_TOK_LBRACE, false, &open)) return NULL;
    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    GoAstFieldList *fields = go_ast_new_node(nodes, GO_AST_FieldList);
    fields->Opening = open;
    while (cursor->token == GO_TOK_IDENT || cursor->token == GO_TOK_MUL || cursor->token == GO_TOK_LPAREN) {
        GoAstField *field = struct_field(cursor, rules);
        if (!field) return NULL;
        go_ast_list_push(&fields->List.list_, &field, sizeof(field));
    }
    if (!go_parse_expect(cursor, GO_TOK_RBRACE, false, &fields->Closing)) return NULL;
    GoAstStructType *type = go_ast_new_node(nodes, GO_AST_StructType);
    type->Struct = keyword;
    type->Fields = fields;
    return type;
}

bool go_parse_type_parameters(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstFieldList **out) {
    GoAstPos open, close;
    GoAstFieldArray fields = {0};
    bool ok = false;
    *out = NULL;
    if (!go_parse_expect(cursor, GO_TOK_LBRACK, false, &open)) return false;
    if (cursor->token != GO_TOK_RBRACK &&
        !go_parse_parameter_list(cursor, rules, (GoParseTypeParam){0}, GO_TOK_RBRACK, false, &fields)) goto done;
    if (!go_parse_expect(cursor, GO_TOK_RBRACK, false, &close)) goto done;
    if (fields.list_.len) {
        GoAstFieldList *list = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_FieldList);
        list->Opening = open;
        list->List = fields;
        list->Closing = close;
        *out = list;
        return true;
    }
    ok = go_parse_syntax_error(cursor->state, close, SV_LIT("empty type parameter list"));
done:
    go_ast_list_free(&fields.list_);
    return ok;
}

bool go_parse_parameters(GoParseCursor *cursor, const GoParseExprRules *rules, bool result, GoAstFieldList **out) {
    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    *out = NULL;
    if (result && cursor->token != GO_TOK_LPAREN) {
        GoAstNode *type;
        if (!go_parse_try_type(cursor, rules, &type)) return false;
        if (type) {
            GoAstField *field = go_ast_new_node(nodes, GO_AST_Field);
            field->Type = type;
            GoAstFieldList *list = go_ast_new_node(nodes, GO_AST_FieldList);
            go_ast_list_push(&list->List.list_, &field, sizeof(field));
            *out = list;
        }
        return true;
    }

    GoAstPos open, close;
    GoAstFieldArray fields = {0};
    if (!go_parse_expect(cursor, GO_TOK_LPAREN, false, &open)) return false;
    if ((cursor->token != GO_TOK_RPAREN &&
         !go_parse_parameter_list(cursor, rules, (GoParseTypeParam){0}, GO_TOK_RPAREN, !result, &fields)) ||
        !go_parse_expect(cursor, GO_TOK_RPAREN, false, &close)) {
        go_ast_list_free(&fields.list_);
        return false;
    }
    GoAstFieldList *list = go_ast_new_node(nodes, GO_AST_FieldList);
    list->Opening = open;
    list->List = fields;
    list->Closing = close;
    *out = list;
    return true;
}

static GoAstFuncType *signature(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstPos keyword) {
    GoAstFuncType *type = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_FuncType);
    type->Func = keyword;
    if (!go_parse_parameters(cursor, rules, false, &type->Params) ||
        !go_parse_parameters(cursor, rules, true, &type->Results)) return NULL;
    return type;
}

GoAstFuncType *go_parse_func_type(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstPos keyword;
    if (!go_parse_expect(cursor, GO_TOK_FUNC, false, &keyword)) return NULL;
    if (cursor->token == GO_TOK_LBRACK) {
        GoAstFieldList *parameters;
        if (!go_parse_type_parameters(cursor, rules, &parameters)) return NULL;
        if (parameters && !go_parse_syntax_error(cursor->state, parameters->Opening,
                                                SV_LIT("function type must have no type parameters"))) return NULL;
    }
    return signature(cursor, rules, keyword);
}

static GoAstNode *embedded_term(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    if (cursor->token == GO_TOK_TILDE) {
        GoAstUnaryExpr *term = go_ast_new_node(nodes, GO_AST_UnaryExpr);
        term->OpPos = cursor->pos;
        term->Op = GO_TOK_TILDE;
        go_parse_cursor_next(cursor);
        term->X = go_parse_type(cursor, rules);
        return term->X ? term : NULL;
    }
    GoAstNode *type;
    if (!go_parse_try_type(cursor, rules, &type)) return NULL;
    if (type) return type;
    GoAstPos pos = cursor->pos;
    if (!go_parse_error_expected(cursor, pos, SV_LIT("~ term or type"))) return NULL;
    go_parse_advance(cursor, rules->expr_end);
    GoAstBadExpr *bad = go_ast_new_node(nodes, GO_AST_BadExpr);
    bad->From = pos;
    bad->To = cursor->pos;
    return bad;
}

GoAstNode *go_parse_embedded_elem(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode *type) {
    if (!type) type = embedded_term(cursor, rules);
    while (type && cursor->token == GO_TOK_OR) {
        GoAstBinaryExpr *term = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_BinaryExpr);
        term->OpPos = cursor->pos;
        term->Op = GO_TOK_OR;
        go_parse_cursor_next(cursor);
        term->X = type;
        term->Y = embedded_term(cursor, rules);
        type = term->Y ? term : NULL;
    }
    return type;
}

static GoAstNode *method_or_instance(GoParseCursor *cursor, const GoParseExprRules *rules,
                                     GoAstIdent *ident, GoAstIdent **name) {
    const StrView context = SV_LIT("type argument list");
    GoAstPos open = cursor->pos, close;
    go_parse_cursor_next(cursor);
    ++*rules->level;
    GoAstNode *first = go_parse_binary(cursor, rules, NULL, GO_LOWEST_PREC + 1);
    --*rules->level;
    if (!first) return NULL;
    if (go_ast_node_kind(first) == GO_AST_Ident && cursor->token != GO_TOK_COMMA && cursor->token != GO_TOK_RBRACK) {
        GoAstFieldArray parameters = {0};
        bool ok = go_parse_parameter_list(cursor, rules, (GoParseTypeParam){.name = first}, GO_TOK_RBRACK, false, &parameters);
        go_ast_list_free(&parameters.list_);
        if (!ok || !go_parse_expect(cursor, GO_TOK_RBRACK, false, &close) ||
            !go_parse_syntax_error(cursor->state, open, SV_LIT("interface method must have no type parameters"))) {
            return NULL;
        }
        *name = ident;
        return signature(cursor, rules, 0);
    }

    GoAstNode *type = NULL;
    GoAstNodeArray args = {0};
    go_ast_list_push(&args.list_, &first, sizeof(first));
    int level = *rules->level;
    bool comma;
    if (!go_parse_at_comma(cursor, context, GO_TOK_RBRACK, &comma)) goto done;
    if (comma) {
        ++*rules->level;
        go_parse_cursor_next(cursor);
        while (cursor->token != GO_TOK_RBRACK && cursor->token != GO_TOK_EOF_) {
            GoAstNode *arg = go_parse_type(cursor, rules);
            if (!arg) goto done;
            go_ast_list_push(&args.list_, &arg, sizeof(arg));
            if (!go_parse_at_comma(cursor, context, GO_TOK_RBRACK, &comma)) goto done;
            if (!comma) break;
            go_parse_cursor_next(cursor);
        }
    }
    *rules->level = level;
    if (!go_parse_expect_closing(cursor, GO_TOK_RBRACK, context, &close)) goto done;
    type = go_parse_pack_index(go_parse_nodes(cursor->state), ident, open, &args, close);
done:
    *rules->level = level;
    go_ast_list_free(&args.list_);
    return type;
}

static GoAstField *method_spec(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstCommentGroup *doc = cursor->lead_comment;
    GoAstIdent *name = NULL;
    GoAstNode *type = go_parse_type_name(cursor, NULL);
    if (!type) return NULL;
    if (go_ast_node_kind(type) == GO_AST_Ident) {
        if (cursor->token == GO_TOK_LBRACK) {
            type = method_or_instance(cursor, rules, type, &name);
        } else if (cursor->token == GO_TOK_LPAREN) {
            name = type;
            type = signature(cursor, rules, 0);
        }
    } else if (cursor->token == GO_TOK_LBRACK) {
        type = go_parse_type_instance(cursor, rules, type);
    }
    if (!type) return NULL;
    GoAstField *field = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_Field);
    field->Doc = doc;
    field->Type = type;
    if (name) go_ast_list_push(&field->Names.list_, &name, sizeof(name));
    return field;
}

GoAstInterfaceType *go_parse_interface_type(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstPos keyword, open;
    if (!go_parse_expect(cursor, GO_TOK_INTERFACE, false, &keyword) ||
        !go_parse_expect(cursor, GO_TOK_LBRACE, false, &open)) return NULL;
    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    GoAstFieldList *fields = go_ast_new_node(nodes, GO_AST_FieldList);
    fields->Opening = open;
    for (;;) {
        GoAstField *field;
        if (cursor->token == GO_TOK_IDENT) {
            field = method_spec(cursor, rules);
            if (!field) return NULL;
            if (!field->Names.list_.len) field->Type = go_parse_embedded_elem(cursor, rules, field->Type);
            if (!field->Type || !go_parse_expect_semi(cursor, rules->stmt_start, &field->Comment)) return NULL;
        } else {
            GoAstNode *type = NULL;
            if (cursor->token != GO_TOK_TILDE) {
                if (!go_parse_try_type(cursor, rules, &type)) return NULL;
                if (!type) break;
            }
            type = go_parse_embedded_elem(cursor, rules, type);
            GoAstCommentGroup *comment;
            if (!type || !go_parse_expect_semi(cursor, rules->stmt_start, &comment)) return NULL;
            field = go_ast_new_node(nodes, GO_AST_Field);
            field->Type = type;
            field->Comment = comment;
        }
        go_ast_list_push(&fields->List.list_, &field, sizeof(field));
    }
    if (!go_parse_expect(cursor, GO_TOK_RBRACE, false, &fields->Closing)) return NULL;
    GoAstInterfaceType *type = go_ast_new_node(nodes, GO_AST_InterfaceType);
    type->Interface = keyword;
    type->Methods = fields;
    return type;
}
