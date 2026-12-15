#include "c_ast_parse_expression.h"

#include "base/array.h"
#include "c_ast_expression.h"
#include "c_ast_parse_specifiers.h"

static CNode *cast(CAstExpressionParser *parser);
static CNode *unary(CAstExpressionParser *parser);
static CNode *primary(CAstExpressionParser *parser);
static CNode *argument(CAstExpressionParser *parser);
static CNode *postfix(CAstExpressionParser *parser, CNode *expr);

static CAstLexToken look(const CAstExpressionParser *parser, size_t ahead) {
    CAstLexToken token;
    c_ast_cursor_peek(parser->cursor, ahead, &token);
    return token;
}

static CAstLexToken current(const CAstExpressionParser *parser) { return look(parser, 0); }

static bool punct(CAstLexToken token, const char *text) {
    return token.kind == C_AST_PUNCT && sv_eq_cstr(token.text, text);
}

static bool keyword(CAstLexToken token, const char *text) {
    return token.kind == C_AST_KEYWORD && sv_eq_cstr(token.text, text);
}

static bool eat(CAstExpressionParser *parser, const char *text) {
    if (!punct(current(parser), text)) return false;
    ++parser->cursor->position;
    return true;
}

bool c_ast_parser_expect(CAstExpressionParser *parser, const char *punctuator, const char *description) {
    if (eat(parser, punctuator)) return true;
    const CPos pos = current(parser).span.start;
    Str message = str_from(SV_LIT("Expected `"));
    str_append(&message, sv_from_cstr(punctuator));
    str_append(&message, SV_LIT("` "));
    str_append(&message, sv_from_cstr(description));
    c_ast_parser_error(parser->diagnostics, (CAstLexSpan){pos, pos}, "expected-token", str_view(&message));
    str_free(&message);
    return false;
}


static void finish(const CAstExpressionParser *parser, CNode *node) {
    c_ast_cursor_previous_end(parser->cursor, &node->end);
}

static CNode *binary(CAstExpressionParser *parser, int minimum) {
    CNode *left = cast(parser);
    for (;;) {
        const CAstLexToken op = current(parser);
        const int precedence = op.kind == C_AST_PUNCT ? c_ast_binary_precedence(op.text) : 0;
        if (!precedence || precedence < minimum) return left;
        CNode *node = c_ast_parser_make(C_AST_NODE_Binary, &left->start);
        str_set(&node->name, op.text);
        node->name_pos = op.span.start;
        node->name_end_col = op.span.end.col;
        ++parser->cursor->position;
        array_push(&node->kids, left);
        array_push(&node->kids, binary(parser, precedence + 1));
        finish(parser, node);
        left = node;
    }
}

CNode *c_ast_parse_conditional(CAstExpressionParser *parser) {
    CNode *condition = binary(parser, 0);
    if (!punct(current(parser), "?")) return condition;

    CNode *node = c_ast_parser_make(C_AST_NODE_Conditional, &condition->start);
    ++parser->cursor->position;
    array_push(&node->kids, condition);
    const CAstLexToken next = current(parser);
    CNode *yes = punct(next, ":")
        ? c_ast_parser_make(C_AST_NODE_Placeholder, &next.span.start)
        : c_ast_parse_expression(parser);
    array_push(&node->kids, yes);
    c_ast_parser_expect(parser, ":", "in this conditional expression");
    array_push(&node->kids, c_ast_parse_conditional(parser));
    finish(parser, node);
    return node;
}

CNode *c_ast_parse_assignment(CAstExpressionParser *parser) {
    if (++*parser->depth > parser->max_depth) {
        --*parser->depth;
        const CAstLexToken start = current(parser);
        c_ast_sync_statement(&parser->cursor->position, c_ast_cursor_peek, parser->cursor);
        CNode *placeholder = c_ast_parser_make(C_AST_NODE_Placeholder, &start.span.start);
        placeholder->end = current(parser).span.start;
        return placeholder;
    }

    CNode *left = c_ast_parse_conditional(parser);
    const CAstLexToken op = current(parser);
    if (op.kind != C_AST_PUNCT || !c_ast_assignment_operator(op.text)) {
        --*parser->depth;
        return left;
    }
    CNode *node = c_ast_parser_make(C_AST_NODE_Assign, &left->start);
    str_set(&node->name, op.text);
    node->name_pos = op.span.start;
    ++parser->cursor->position;
    array_push(&node->kids, left);
    array_push(&node->kids, c_ast_parse_assignment(parser));
    --*parser->depth;
    finish(parser, node);
    return node;
}

CNode *c_ast_parse_expression(CAstExpressionParser *parser) {
    CNode *left = c_ast_parse_assignment(parser);
    while (punct(current(parser), ",")) {
        CNode *node = c_ast_parser_make(C_AST_NODE_Comma, &left->start);
        ++parser->cursor->position;
        array_push(&node->kids, left);
        array_push(&node->kids, c_ast_parse_assignment(parser));
        finish(parser, node);
        left = node;
    }
    return left;
}

static CNode *cast(CAstExpressionParser *parser) {
    const CAstLexToken open = current(parser);
    if (punct(open, "(") && c_ast_looks_like_type(parser)) {
        const size_t save = parser->cursor->position;
        ++parser->cursor->position;
        CNode *type = c_ast_parse_type_name(parser);
        if (eat(parser, ")")) {
            const CAstLexToken next = current(parser);
            if (punct(next, "{")) {
                CNode *node = c_ast_parser_make(C_AST_NODE_CompoundLiteral, &open.span.start);
                array_push(&node->kids, type);
                array_push(&node->kids, c_ast_parse_initializer(parser));
                finish(parser, node);
                return postfix(parser, node);
            }
            if (c_ast_starts_unary_operand(next.kind, next.text)) {
                CNode *node = c_ast_parser_make(C_AST_NODE_Cast, &open.span.start);
                array_push(&node->kids, type);
                array_push(&node->kids, cast(parser));
                finish(parser, node);
                return node;
            }
        }
        c_ast_node_free(type);
        parser->cursor->position = save;
    }
    return unary(parser);
}

static CNode *identifier(CAstExpressionParser *parser) {
    const CAstLexToken name = current(parser);
    CNode *node = c_ast_parser_make(C_AST_NODE_Ident, &name.span.start);
    str_set(&node->name, name.text);
    node->name_pos = name.span.start;
    node->name_end_col = name.span.end.col;
    ++parser->cursor->position;
    finish(parser, node);
    return node;
}

static CNode *unary(CAstExpressionParser *parser) {
    const CAstLexToken op = current(parser);
    if (punct(op, "&&") && look(parser, 1).kind == C_AST_IDENT) {
        CNode *node = c_ast_parser_make(C_AST_NODE_Unary, &op.span.start);
        str_set(&node->name, op.text);
        str_set(&node->str_value, SV_LIT("label"));
        ++parser->cursor->position;
        array_push(&node->kids, identifier(parser));
        finish(parser, node);
        return node;
    }
    if (op.kind == C_AST_PUNCT && c_ast_prefix_operator(op.text)) {
        CNode *node = c_ast_parser_make(C_AST_NODE_Unary, &op.span.start);
        str_set(&node->name, op.text);
        ++parser->cursor->position;
        array_push(&node->kids, cast(parser));
        finish(parser, node);
        return node;
    }
    const bool is_sizeof = keyword(op, "sizeof");
    if (is_sizeof || keyword(op, "_Alignof") || keyword(op, "__alignof__") || keyword(op, "__alignof")) {
        ++parser->cursor->position;
        if (punct(current(parser), "(") && c_ast_looks_like_type(parser)) {
            const size_t save = parser->cursor->position;
            ++parser->cursor->position;
            CNode *type = c_ast_parse_type_name(parser);
            if (eat(parser, ")")) {
                CNode *node = c_ast_parser_make(is_sizeof ? C_AST_NODE_SizeOfType : C_AST_NODE_AlignOf, &op.span.start);
                array_push(&node->kids, type);
                finish(parser, node);
                return node;
            }
            c_ast_node_free(type);
            parser->cursor->position = save;
        }
        CNode *node = c_ast_parser_make(C_AST_NODE_SizeOfExpr, &op.span.start);
        array_push(&node->kids, unary(parser));
        finish(parser, node);
        return node;
    }
    if (keyword(op, "__extension__") || keyword(op, "__real__") || keyword(op, "__imag__")) {
        ++parser->cursor->position;
        return unary(parser);
    }
    return postfix(parser, primary(parser));
}

static CNode *call(CAstExpressionParser *parser, CNode *expr) {
    CNode *node = c_ast_parser_make(C_AST_NODE_Call, &expr->start);
    if (expr->kind == C_AST_NODE_Ident) str_set(&node->name, str_view(&expr->name));
    node->name_pos = expr->name_pos;
    node->name_end_col = expr->name_end_col;
    ++parser->cursor->position;
    array_push(&node->kids, expr);
    if (!punct(current(parser), ")")) {
        for (;;) {
            const size_t before = parser->cursor->position;
            array_push(&node->kids, argument(parser));
            // Macro calls can carry a trailing comma.
            if (!eat(parser, ",") || punct(current(parser), ")") || parser->cursor->position == before) break;
        }
    }
    c_ast_parser_expect(parser, ")", "to close this argument list");
    return node;
}

static CNode *member(CAstExpressionParser *parser, CNode *expr, bool arrow) {
    CNode *node = c_ast_parser_make(arrow ? C_AST_NODE_Arrow : C_AST_NODE_Member, &expr->start);
    ++parser->cursor->position;
    const CAstLexToken name = current(parser);
    if (name.kind == C_AST_IDENT || name.kind == C_AST_KEYWORD) {
        str_set(&node->name, name.text);
        node->name_pos = name.span.start;
        node->name_end_col = name.span.end.col;
        ++parser->cursor->position;
    } else {
        c_ast_cursor_previous_end(parser->cursor, &node->name_pos);
        node->name_end_col = node->name_pos.col;
        // A member access at the end of a line may still be in progress.
        if (name.kind != C_AST_END && name.span.start.line == node->name_pos.line) {
            c_ast_parser_error(parser->diagnostics, name.span, "expected-member-name",
                          arrow ? SV_LIT("Expected a member name after `->`") : SV_LIT("Expected a member name after `.`"));
        }
    }
    array_push(&node->kids, expr);
    return node;
}

static CNode *postfix(CAstExpressionParser *parser, CNode *expr) {
    for (;;) {
        const CAstLexToken op = current(parser);
        CNode *node;
        if (punct(op, "(")) {
            node = call(parser, expr);
        } else if (punct(op, "[")) {
            node = c_ast_parser_make(C_AST_NODE_Index, &expr->start);
            ++parser->cursor->position;
            array_push(&node->kids, expr);
            array_push(&node->kids, c_ast_parse_expression(parser));
            c_ast_parser_expect(parser, "]", "to close this subscript");
        } else if (punct(op, ".") || punct(op, "->")) {
            node = member(parser, expr, punct(op, "->"));
        } else if (punct(op, "++") || punct(op, "--")) {
            node = c_ast_parser_make(C_AST_NODE_Unary, &expr->start);
            str_set(&node->name, op.text);
            str_set(&node->str_value, SV_LIT("post"));
            ++parser->cursor->position;
            array_push(&node->kids, expr);
        } else {
            return expr;
        }
        finish(parser, node);
        expr = node;
    }
}

static bool qualifier(CAstLexToken token) {
    return token.kind == C_AST_KEYWORD && c_ast_qualifier(token.text);
}

static bool starts_type_argument(const CAstExpressionParser *parser) {
    const CAstLexToken token = current(parser);
    if (token.kind == C_AST_KEYWORD) {
        return c_ast_type_keyword(token.text) || (qualifier(token) && !sv_eq_cstr(token.text, "typedef"));
    }
    if (token.kind != C_AST_IDENT) return false;
    size_t ahead = 1;
    while (qualifier(look(parser, ahead))) ahead++;
    const size_t first_star = ahead;
    while (punct(look(parser, ahead), "*")) {
        ahead++;
        while (qualifier(look(parser, ahead))) ahead++;
    }
    const CAstLexToken next = look(parser, ahead);
    return ahead > first_star && (punct(next, ",") || punct(next, ")"));
}

static CNode *argument(CAstExpressionParser *parser) {
    if (punct(current(parser), "{")) return c_ast_parse_initializer(parser);
    if (starts_type_argument(parser)) {
        const size_t save = parser->cursor->position;
        const size_t errors = c_ast_parser_error_count(parser->diagnostics);
        CNode *type = c_ast_parse_type_name(parser);
        const CAstLexToken next = current(parser);
        if (punct(next, ",") || punct(next, ")")) return type;
        c_ast_node_free(type);
        parser->cursor->position = save;
        c_ast_parser_truncate_errors(parser->diagnostics, errors);
    }
    return c_ast_parse_assignment(parser);
}

static CNode *string_literal(CAstExpressionParser *parser, const CPos *start) {
    CNode *node = c_ast_parser_make(C_AST_NODE_StrLit, start);
    for (;;) {
        const CAstLexToken part = current(parser);
        if (part.kind == C_AST_STRING) {
            str_append(&node->name, part.text);
            c_ast_decode_string(&node->str_value, part.text);
            ++parser->cursor->position;
        } else if (part.kind == C_AST_IDENT && (node->name.len || look(parser, 1).kind == C_AST_STRING)) {
            // Macros can contribute unknown pieces to a concatenated string.
            str_append(&node->name, part.text);
            node->flags |= C_AST_FLAG_AttrUnused;
            ++parser->cursor->position;
            if (punct(current(parser), "(")) c_ast_skip_balanced(&parser->cursor->position, c_ast_cursor_peek, parser->cursor);
        } else {
            break;
        }
    }
    return node;
}

static CNode *generic(CAstExpressionParser *parser, const CPos *start) {
    CNode *node = c_ast_parser_make(C_AST_NODE_Generic, start);
    ++parser->cursor->position;
    if (!c_ast_parser_expect(parser, "(", "after `_Generic`")) return node;
    array_push(&node->kids, c_ast_parse_assignment(parser));
    while (eat(parser, ",")) {
        const size_t before = parser->cursor->position;
        const CAstLexToken next = current(parser);
        CNode *association = c_ast_parser_make(C_AST_NODE_GenericAssoc, &next.span.start);
        if (keyword(next, "default")) {
            ++parser->cursor->position;
        } else {
            array_push(&association->kids, c_ast_parse_type_name(parser));
        }
        c_ast_parser_expect(parser, ":", "in this `_Generic` association");
        array_push(&association->kids, c_ast_parse_assignment(parser));
        finish(parser, association);
        array_push(&node->kids, association);
        if (parser->cursor->position == before) break;
    }
    c_ast_parser_expect(parser, ")", "to close this `_Generic`");
    return node;
}

static CNode *parenthesized(CAstExpressionParser *parser, const CPos *start) {
    ++parser->cursor->position;
    if (punct(current(parser), "{")) {
        CNode *node = c_ast_parser_make(C_AST_NODE_StmtExpr, start);
        CNode *block = c_ast_parse_compound(parser);
        c_ast_node_list_move(&node->body, &block->body);
        c_ast_node_free(block);
        c_ast_parser_expect(parser, ")", "to close this statement expression");
        return node;
    }
    CNode *node = c_ast_parser_make(C_AST_NODE_Paren, start);
    array_push(&node->kids, c_ast_parse_expression(parser));
    c_ast_parser_expect(parser, ")", "to close this expression");
    return node;
}

static CNode *builtin(CAstExpressionParser *parser, CAstLexToken name) {
    CNode *node = c_ast_parser_make(C_AST_NODE_Call, &name.span.start);
    str_set(&node->name, name.text);
    node->name_pos = name.span.start;
    node->name_end_col = name.span.end.col;
    ++parser->cursor->position;
    if (eat(parser, "(")) {
        for (;;) {
            const CAstLexToken next = current(parser);
            if (next.kind == C_AST_END || punct(next, ")")) break;
            const size_t before = parser->cursor->position;
            array_push(&node->kids, argument(parser));
            if (!eat(parser, ",") || parser->cursor->position == before) break;
        }
        c_ast_parser_expect(parser, ")", "to close this argument list");
    }
    return node;
}

static CNode *unexpected(CAstExpressionParser *parser, CAstLexToken token) {
    if (token.kind == C_AST_END) {
        c_ast_parser_error(parser->diagnostics, token.span, "unexpected-token", SV_LIT("Unexpected end of file"));
    } else {
        Str message = str_from(SV_LIT("Unexpected `"));
        str_append(&message, token.text);
        str_append(&message, SV_LIT("` in an expression"));
        c_ast_parser_error(parser->diagnostics, token.span, "unexpected-token", str_view(&message));
        str_free(&message);
        if (!punct(token, ";") && !punct(token, ")") && !punct(token, "}") && !punct(token, ",")) {
            ++parser->cursor->position;
        }
    }
    CNode *node = c_ast_parser_make(C_AST_NODE_Placeholder, &token.span.start);
    node->end = current(parser).span.start;
    return node;
}

static CNode *primary(CAstExpressionParser *parser) {
    const CAstLexToken token = current(parser);
    CNode *node;
    switch (token.kind) {
        case C_AST_IDENT:
            if (look(parser, 1).kind != C_AST_STRING) return identifier(parser);
            node = string_literal(parser, &token.span.start);
            break;
        case C_AST_STRING:
            node = string_literal(parser, &token.span.start);
            break;
        case C_AST_NUMBER:
        case C_AST_CHAR:
            node = c_ast_parser_make(token.kind == C_AST_NUMBER ? C_AST_NODE_Number : C_AST_NODE_CharLit, &token.span.start);
            str_set(&node->name, token.text);
            ++parser->cursor->position;
            break;
        default:
            if (punct(token, "(")) {
                node = parenthesized(parser, &token.span.start);
            } else if (keyword(token, "_Generic")) {
                node = generic(parser, &token.span.start);
            } else if (keyword(token, "__builtin_va_arg") || keyword(token, "__builtin_offsetof") ||
                       keyword(token, "__builtin_types_compatible_p") || keyword(token, "__builtin_choose_expr")) {
                node = builtin(parser, token);
            } else {
                return unexpected(parser, token);
            }
            break;
    }
    finish(parser, node);
    return node;
}
