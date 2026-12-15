// Go parameter grouping. Copyright 2009 The Go Authors. All rights reserved.
// BSD-style license; the full notice is in go_parse.c.

#include "go_parse_expr.h"

typedef ARRAY(GoParseTypeParam) Parameters;

static bool named_parameter(GoParseCursor *cursor, const GoParseExprRules *rules,
                            GoAstIdent *name, bool type_sets, GoParseTypeParam *param) {
    param->name = name;
    switch (cursor->token) {
        case GO_TOK_IDENT: case GO_TOK_MUL: case GO_TOK_ARROW: case GO_TOK_FUNC:
        case GO_TOK_CHAN: case GO_TOK_MAP: case GO_TOK_STRUCT: case GO_TOK_INTERFACE: case GO_TOK_LPAREN:
            param->type = go_parse_type(cursor, rules);
            return param->type != NULL;
        case GO_TOK_LBRACK:
            *param = go_parse_array_field(cursor, rules, name);
            return param->type != NULL;
        case GO_TOK_ELLIPSIS:
            param->type = go_parse_dots_type(cursor, rules);
            return param->type != NULL;
        case GO_TOK_PERIOD:
            param->type = go_parse_qualified_type(cursor, rules, name);
            param->name = NULL;
            return param->type != NULL;
        case GO_TOK_TILDE:
            if (type_sets) {
                param->type = go_parse_embedded_elem(cursor, rules, NULL);
                return param->type != NULL;
            }
            break;
        case GO_TOK_OR:
            if (type_sets) {
                param->type = go_parse_embedded_elem(cursor, rules, name);
                param->name = NULL;
                return param->type != NULL;
            }
            break;
        default:
            break;
    }
    return true;
}

static bool parameter_decl(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstIdent *name,
                           bool type_sets, GoParseTypeParam *param) {
    if (name || cursor->token == GO_TOK_IDENT) {
        if (!name) name = go_parse_ident(cursor);
        if (!name || !named_parameter(cursor, rules, name, type_sets, param)) return false;
    } else {
        if (type_sets && cursor->token == GO_TOK_TILDE) {
            param->type = go_parse_embedded_elem(cursor, rules, NULL);
            return param->type != NULL;
        }
        switch (cursor->token) {
            default:
                if (!go_parse_error_expected(cursor, cursor->pos, SV_LIT("')'"))) return false;
                go_parse_advance(cursor, rules->expr_end);
                return true;
            case GO_TOK_MUL: case GO_TOK_ARROW: case GO_TOK_FUNC: case GO_TOK_LBRACK: case GO_TOK_CHAN:
            case GO_TOK_MAP: case GO_TOK_STRUCT: case GO_TOK_INTERFACE: case GO_TOK_LPAREN:
                param->type = go_parse_type(cursor, rules);
                if (!param->type) return false;
                break;
            case GO_TOK_ELLIPSIS:
                param->type = go_parse_dots_type(cursor, rules);
                return param->type != NULL;
        }
    }
    if (type_sets && cursor->token == GO_TOK_OR && param->type && go_ast_node_kind(param->type) != GO_AST_Ellipsis) {
        param->type = go_parse_embedded_elem(cursor, rules, param->type);
        return param->type != NULL;
    }
    return true;
}

static GoAstNode *bad_parameter(GoAstStorage *nodes, GoAstPos from, GoAstPos to) {
    GoAstBadExpr *bad = go_ast_new_node(nodes, GO_AST_BadExpr);
    bad->From = from;
    bad->To = to;
    return bad;
}

static StrView missing_parameter_name(bool type_params, size_t count) {
    if (!type_params) return SV_LIT("missing parameter name");
    if (count == 1) return SV_LIT("missing type parameter name or invalid array length");
    return SV_LIT("missing type parameter name");
}

static bool resolve_parameters(GoParseCursor *cursor, Parameters *params, GoAstPos start, bool type_params,
                               size_t named, size_t typed) {
    if (!named) {
        for (size_t i = 0; i < params->len; ++i) {
            GoParseTypeParam *param = &params->items[i];
            if (param->name) {
                param->type = param->name;
                param->name = NULL;
            }
        }
        if (!type_params) return true;
        if (!typed) return go_parse_syntax_error(cursor->state, cursor->pos, SV_LIT("missing type constraint"));
        return go_parse_syntax_error(cursor->state, start, missing_parameter_name(true, params->len));
    }
    if (named == params->len) return true;

    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    GoAstPos error_pos = 0;
    GoAstNode *type = NULL;
    for (size_t i = params->len; i > 0; --i) {
        GoParseTypeParam *param = &params->items[i - 1];
        if (param->type) {
            type = param->type;
            if (!param->name) {
                error_pos = go_ast_node_start(type);
                GoAstIdent *name = go_ast_new_node(nodes, GO_AST_Ident);
                str_set(&name->Name.value_, SV_LIT("_"));
                name->NamePos = error_pos;
                param->name = name;
            }
        } else if (type) {
            param->type = type;
        } else {
            error_pos = go_ast_node_start(param->name);
            param->type = bad_parameter(nodes, error_pos, cursor->pos);
        }
    }
    if (!error_pos) return true;
    if (named == typed) {
        StrView message = type_params ? SV_LIT("missing type constraint") : SV_LIT("missing parameter type");
        return go_parse_syntax_error(cursor->state, cursor->pos, message);
    }
    return go_parse_syntax_error(cursor->state, error_pos, missing_parameter_name(type_params, params->len));
}

static bool check_variadic(GoParseCursor *cursor, Parameters *params, bool allowed) {
    bool first = true;
    for (size_t i = 0; i < params->len; ++i) {
        GoParseTypeParam *param = &params->items[i];
        if (go_ast_node_kind(param->type) != GO_AST_Ellipsis || (allowed && i + 1 == params->len)) continue;
        GoAstEllipsis *ellipsis = param->type;
        if (first) {
            first = false;
            StrView message = allowed ? SV_LIT("can only use ... with final parameter") : SV_LIT("invalid use of ...");
            if (!go_parse_syntax_error(cursor->state, ellipsis->Ellipsis_, message)) return false;
        }
        param->type = bad_parameter(go_parse_nodes(cursor->state), go_ast_node_start(ellipsis), go_ast_node_end(ellipsis));
    }
    return true;
}

static void emit_parameters(GoAstStorage *nodes, GoAstFieldArray *fields, const Parameters *params, bool named) {
    for (size_t i = 0; i < params->len;) {
        GoAstField *field = go_ast_new_node(nodes, GO_AST_Field);
        field->Type = params->items[i].type;
        if (named) {
            do {
                GoAstIdent *name = params->items[i++].name;
                go_ast_list_push(&field->Names.list_, &name, sizeof(name));
            } while (i < params->len && params->items[i].type == field->Type);
        } else {
            ++i;
        }
        go_ast_list_push(&fields->list_, &field, sizeof(field));
    }
}

bool go_parse_parameter_list(GoParseCursor *cursor, const GoParseExprRules *rules, GoParseTypeParam first,
                             GoToken closing, bool variadic, GoAstFieldArray *fields) {
    const bool type_params = closing == GO_TOK_RBRACK;
    GoAstPos start = first.name ? go_ast_node_start(first.name) : first.type ? go_ast_node_start(first.type) : cursor->pos;
    Parameters params = {0};
    size_t named = 0, typed = 0;
    bool ok = false;
    while (first.name || (cursor->token != closing && cursor->token != GO_TOK_EOF_)) {
        GoParseTypeParam param = first;
        if (param.type) {
            if (type_params) {
                param.type = go_parse_embedded_elem(cursor, rules, param.type);
                if (!param.type) goto done;
            }
        } else if (!parameter_decl(cursor, rules, param.name, type_params, &param)) {
            goto done;
        }
        first = (GoParseTypeParam){0};
        if (param.name || param.type) {
            array_push(&params, param);
            if (param.name && param.type) ++named;
            if (param.type) ++typed;
        }
        bool comma;
        if (!go_parse_at_comma(cursor, SV_LIT("parameter list"), closing, &comma)) goto done;
        if (!comma) break;
        go_parse_cursor_next(cursor);
    }
    if (params.len) {
        if (!resolve_parameters(cursor, &params, start, type_params, named, typed) ||
            !check_variadic(cursor, &params, variadic)) goto done;
        emit_parameters(go_parse_nodes(cursor->state), fields, &params, named != 0);
    }
    ok = true;
done:
    array_free(&params);
    return ok;
}

bool go_parse_generic_type(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstTypeSpec *spec,
                           GoAstPos open, GoParseTypeParam first) {
    GoAstPos close;
    GoAstFieldArray fields = {0};
    if (!go_parse_parameter_list(cursor, rules, first, GO_TOK_RBRACK, false, &fields) ||
        !go_parse_expect(cursor, GO_TOK_RBRACK, false, &close)) {
        go_ast_list_free(&fields.list_);
        return false;
    }
    GoAstFieldList *list = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_FieldList);
    list->Opening = open;
    list->List = fields;
    list->Closing = close;
    spec->TypeParams = list;
    if (cursor->token == GO_TOK_ASSIGN) {
        spec->Assign = cursor->pos;
        go_parse_cursor_next(cursor);
    }
    spec->Type = go_parse_type(cursor, rules);
    return spec->Type != NULL;
}
