#include "c_ast_parse_expression.h"

#include "base/array.h"
#include "c_ast_parse_specifiers.h"
#include "c_ast_parse_declaration.h"

static CNode *statement(CAstExpressionParser *parser);
static CNode *block_item(CAstExpressionParser *parser);

static CAstLexToken look(const CAstExpressionParser *parser, size_t ahead) {
    CAstLexToken token;
    c_ast_cursor_peek(parser->cursor, ahead, &token);
    return token;
}

static bool punct(CAstLexToken token, const char *text) {
    return token.kind == C_AST_PUNCT && sv_eq_cstr(token.text, text);
}

static bool keyword(CAstLexToken token, const char *text) {
    return token.kind == C_AST_KEYWORD && sv_eq_cstr(token.text, text);
}

static bool is_punct(const CAstExpressionParser *parser, const char *text) {
    return punct(look(parser, 0), text);
}

static bool eat_punct(CAstExpressionParser *parser, const char *text) {
    if (!is_punct(parser, text)) return false;
    ++parser->cursor->position;
    return true;
}

static bool eat_keyword(CAstExpressionParser *parser, const char *text) {
    if (!keyword(look(parser, 0), text)) return false;
    ++parser->cursor->position;
    return true;
}

static CNode *make(CAstExpressionParser *parser, CNodeKind kind) {
    const CAstLexToken token = look(parser, 0);
    return c_ast_parser_make(kind, &token.span.start);
}

static CNode *finish(const CAstExpressionParser *parser, CNode *node) {
    c_ast_cursor_previous_end(parser->cursor, &node->end);
    return node;
}

static void error_at(CAstExpressionParser *parser, CPos position, const char *code, StrView message) {
    const CAstLexSpan span = {position, position};
    c_ast_parser_error(parser->diagnostics, span, code, message);
}

static void semicolon(CAstExpressionParser *parser, StrView description) {
    if (eat_punct(parser, ";")) return;
    Str message = str_from(SV_LIT("Expected `;` "));
    str_append(&message, description);
    error_at(parser, look(parser, 0).span.start, "expected-semicolon", str_view(&message));
    str_free(&message);
    c_ast_sync_statement(&parser->cursor->position, c_ast_cursor_peek, parser->cursor);
}

static CNode *optional_expression(CAstExpressionParser *parser, const char *end) {
    if (is_punct(parser, end)) return make(parser, C_AST_NODE_Placeholder);
    return c_ast_parse_expression(parser);
}

CNode *c_ast_parse_compound(CAstExpressionParser *parser) {
    CNode *block = make(parser, C_AST_NODE_CompoundStmt);
    if (!eat_punct(parser, "{")) return finish(parser, block);
    if (++*parser->depth > parser->max_depth) {
        --*parser->depth;
        error_at(parser, block->start, "nesting-too-deep", SV_LIT("Too deeply nested to analyze"));
        --parser->cursor->position;
        c_ast_skip_balanced(&parser->cursor->position, c_ast_cursor_peek, parser->cursor);
        return finish(parser, block);
    }
    for (;;) {
        const CAstLexToken next = look(parser, 0);
        if (next.kind == C_AST_END || punct(next, "}")) break;
        const size_t before = parser->cursor->position;
        CNode *item = block_item(parser);
        if (item) array_push(&block->body, item);
        if (parser->cursor->position == before) ++parser->cursor->position;
    }
    c_ast_parser_expect(parser, "}", "to close this block");
    --*parser->depth;
    return finish(parser, block);
}

static CNode *declaration(CAstExpressionParser *parser) {
    CNode *node = make(parser, C_AST_NODE_DeclStmt);
    array_push(&node->kids, c_ast_parse_declaration(parser, false));
    return finish(parser, node);
}

static CNode *block_item(CAstExpressionParser *parser) {
    const CAstLexToken token = look(parser, 0);
    if (keyword(token, "_Static_assert") ||
        (token.kind == C_AST_IDENT && sv_eq_cstr(token.text, "static_assert") && punct(look(parser, 1), "("))) {
        return c_ast_parse_static_assert(parser);
    }
    if (token.kind == C_AST_IDENT && punct(look(parser, 1), ":")) return statement(parser);
    if (c_ast_looks_like_declaration(parser->cursor, parser->typedefs)) return declaration(parser);
    return statement(parser);
}

static CNode *labeled_body(CAstExpressionParser *parser) {
    const CAstLexToken next = look(parser, 0);
    if (next.kind == C_AST_END || punct(next, "}") || keyword(next, "case") || keyword(next, "default")) return NULL;
    return block_item(parser);
}

static CNode *condition_statement(CAstExpressionParser *parser, CNodeKind kind,
                                  const char *opening, const char *closing) {
    CNode *node = make(parser, kind);
    ++parser->cursor->position;
    if (c_ast_parser_expect(parser, "(", opening)) {
        array_push(&node->kids, c_ast_parse_expression(parser));
        c_ast_parser_expect(parser, ")", closing);
    } else {
        array_push(&node->kids, make(parser, C_AST_NODE_Placeholder));
    }
    array_push(&node->body, statement(parser));
    if (kind == C_AST_NODE_IfStmt && eat_keyword(parser, "else")) {
        array_push(&node->orelse, statement(parser));
    }
    return node;
}

static CNode *do_statement(CAstExpressionParser *parser) {
    CNode *node = make(parser, C_AST_NODE_DoStmt);
    ++parser->cursor->position;
    array_push(&node->body, statement(parser));
    if (!eat_keyword(parser, "while")) {
        error_at(parser, look(parser, 0).span.start, "expected-while", SV_LIT("Expected `while` to close this `do` loop"));
        return node;
    }
    if (c_ast_parser_expect(parser, "(", "after `while`")) {
        array_push(&node->kids, c_ast_parse_expression(parser));
        c_ast_parser_expect(parser, ")", "to close this condition");
    }
    semicolon(parser, SV_LIT("after a `do ... while` loop"));
    return node;
}

static CNode *for_statement(CAstExpressionParser *parser) {
    CNode *node = make(parser, C_AST_NODE_ForStmt);
    ++parser->cursor->position;
    if (!c_ast_parser_expect(parser, "(", "after `for`")) return node;
    if (is_punct(parser, ";")) {
        array_push(&node->kids, make(parser, C_AST_NODE_Placeholder));
        ++parser->cursor->position;
    } else if (c_ast_looks_like_declaration(parser->cursor, parser->typedefs)) {
        array_push(&node->kids, declaration(parser));
    } else {
        CNode *init = make(parser, C_AST_NODE_ExprStmt);
        array_push(&init->kids, c_ast_parse_expression(parser));
        array_push(&node->kids, finish(parser, init));
        semicolon(parser, SV_LIT("after this `for` initializer"));
    }
    array_push(&node->kids, optional_expression(parser, ";"));
    c_ast_parser_expect(parser, ";", "after this `for` condition");
    array_push(&node->kids, optional_expression(parser, ")"));
    c_ast_parser_expect(parser, ")", "to close this `for` header");
    array_push(&node->body, statement(parser));
    return node;
}

static CNode *case_statement(CAstExpressionParser *parser) {
    CNode *node = make(parser, C_AST_NODE_CaseStmt);
    ++parser->cursor->position;
    array_push(&node->kids, c_ast_parse_conditional(parser));
    if (eat_punct(parser, "...")) array_push(&node->kids, c_ast_parse_conditional(parser));
    c_ast_parser_expect(parser, ":", "after this `case` label");
    array_push(&node->body, labeled_body(parser));
    return node;
}

static void name_node(CNode *node, CAstLexToken token) {
    str_set(&node->name, token.text);
    node->name_pos = token.span.start;
    node->name_end_col = token.span.end.col;
}

static CNode *goto_statement(CAstExpressionParser *parser) {
    CNode *node = make(parser, C_AST_NODE_GotoStmt);
    ++parser->cursor->position;
    const CAstLexToken next = look(parser, 0);
    if (next.kind == C_AST_IDENT) {
        name_node(node, next);
        ++parser->cursor->position;
    } else if (eat_punct(parser, "*")) {
        array_push(&node->kids, c_ast_parse_expression(parser));
    }
    semicolon(parser, SV_LIT("after `goto`"));
    return node;
}

static CNode *statement_inner(CAstExpressionParser *parser) {
    const CAstLexToken token = look(parser, 0);
    CNode *node;
    if (punct(token, "{")) return c_ast_parse_compound(parser);
    if (punct(token, ";")) {
        node = make(parser, C_AST_NODE_EmptyStmt);
        ++parser->cursor->position;
    } else if (keyword(token, "if")) {
        node = condition_statement(parser, C_AST_NODE_IfStmt, "after `if`", "to close this condition");
    } else if (keyword(token, "while")) {
        node = condition_statement(parser, C_AST_NODE_WhileStmt, "after `while`", "to close this condition");
    } else if (keyword(token, "switch")) {
        node = condition_statement(parser, C_AST_NODE_SwitchStmt, "after `switch`", "to close this subject");
    } else if (keyword(token, "do")) {
        node = do_statement(parser);
    } else if (keyword(token, "for")) {
        node = for_statement(parser);
    } else if (keyword(token, "case")) {
        node = case_statement(parser);
    } else if (keyword(token, "default")) {
        node = make(parser, C_AST_NODE_DefaultStmt);
        ++parser->cursor->position;
        c_ast_parser_expect(parser, ":", "after `default`");
        array_push(&node->body, labeled_body(parser));
    } else if (keyword(token, "return")) {
        node = make(parser, C_AST_NODE_ReturnStmt);
        ++parser->cursor->position;
        if (!is_punct(parser, ";")) array_push(&node->kids, c_ast_parse_expression(parser));
        semicolon(parser, SV_LIT("after `return`"));
    } else if (keyword(token, "break") || keyword(token, "continue")) {
        node = make(parser, keyword(token, "break") ? C_AST_NODE_BreakStmt : C_AST_NODE_ContinueStmt);
        ++parser->cursor->position;
        semicolon(parser, SV_LIT("after this statement"));
    } else if (keyword(token, "goto")) {
        node = goto_statement(parser);
    } else if (keyword(token, "asm") || keyword(token, "__asm") || keyword(token, "__asm__")) {
        return c_ast_parse_asm(parser);
    } else if (keyword(token, "__label__")) {
        while (look(parser, 0).kind != C_AST_END && !eat_punct(parser, ";")) ++parser->cursor->position;
        return NULL;
    } else if (token.kind == C_AST_IDENT && punct(look(parser, 1), ":")) {
        node = make(parser, C_AST_NODE_LabelStmt);
        name_node(node, token);
        parser->cursor->position += 2;
        c_ast_skip_attributes(&parser->cursor->position, c_ast_cursor_peek, parser->cursor);
        array_push(&node->body, labeled_body(parser));
    } else {
        node = make(parser, C_AST_NODE_ExprStmt);
        CNode *expression = c_ast_parse_expression(parser);
        array_push(&node->kids, expression);
        if (expression->kind == C_AST_NODE_Call && is_punct(parser, "{")) {
            array_push(&node->body, c_ast_parse_compound(parser));
        } else {
            semicolon(parser, SV_LIT("after this expression"));
        }
    }
    return finish(parser, node);
}

static CNode *statement(CAstExpressionParser *parser) {
    if (++*parser->depth > parser->max_depth) {
        --*parser->depth;
        c_ast_sync_statement(&parser->cursor->position, c_ast_cursor_peek, parser->cursor);
        return NULL;
    }
    CNode *result = statement_inner(parser);
    --*parser->depth;
    return result;
}

static CNode *designator(CAstExpressionParser *parser) {
    CNode *node = make(parser, C_AST_NODE_Designator);
    const CAstLexToken first = look(parser, 0);
    // GNU's older field designator uses a label in place of .field =.
    if (first.kind == C_AST_IDENT && punct(look(parser, 1), ":")) {
        name_node(node, first);
        parser->cursor->position += 2;
        array_push(&node->kids, c_ast_parse_initializer(parser));
        return finish(parser, node);
    }
    for (;;) {
        if (eat_punct(parser, ".")) {
            const CAstLexToken field = look(parser, 0);
            if (field.kind == C_AST_IDENT || field.kind == C_AST_KEYWORD) {
                if (!node->name.len) name_node(node, field);
                ++parser->cursor->position;
            }
        } else if (eat_punct(parser, "[")) {
            array_push(&node->kids, c_ast_parse_conditional(parser));
            if (eat_punct(parser, "...")) array_push(&node->kids, c_ast_parse_conditional(parser));
            c_ast_parser_expect(parser, "]", "to close this array designator");
        } else {
            break;
        }
    }
    if (eat_punct(parser, "=")) array_push(&node->kids, c_ast_parse_initializer(parser));
    return finish(parser, node);
}

CNode *c_ast_parse_initializer(CAstExpressionParser *parser) {
    if (!is_punct(parser, "{")) return c_ast_parse_assignment(parser);
    CNode *list = make(parser, C_AST_NODE_InitList);
    ++parser->cursor->position;
    if (++*parser->depth > parser->max_depth) {
        --*parser->depth;
        c_ast_skip_balanced(&parser->cursor->position, c_ast_cursor_peek, parser->cursor);
        return finish(parser, list);
    }
    for (;;) {
        const CAstLexToken token = look(parser, 0);
        if (token.kind == C_AST_END || punct(token, "}")) break;
        const size_t before = parser->cursor->position;
        const bool designated = punct(token, ".") || punct(token, "[") ||
            (token.kind == C_AST_IDENT && punct(look(parser, 1), ":") && !punct(look(parser, 2), ":"));
        CNode *entry = designated ? designator(parser) : c_ast_parse_initializer(parser);
        array_push(&list->kids, entry);
        if (!eat_punct(parser, ",")) {
            // Adjacent macro calls can expand to comma-separated entries.
            if (look(parser, 0).kind != C_AST_IDENT || !punct(look(parser, 1), "(")) break;
        }
        if (parser->cursor->position == before) ++parser->cursor->position;
    }
    c_ast_parser_expect(parser, "}", "to close this initializer");
    --*parser->depth;
    return finish(parser, list);
}

CNode *c_ast_parse_static_assert(CAstExpressionParser *parser) {
    CNode *node = make(parser, C_AST_NODE_StaticAssert);
    ++parser->cursor->position;
    if (eat_punct(parser, "(")) {
        array_push(&node->kids, c_ast_parse_conditional(parser));
        if (eat_punct(parser, ",")) array_push(&node->kids, c_ast_parse_assignment(parser));
        c_ast_parser_expect(parser, ")", "to close this assertion");
    }
    eat_punct(parser, ";");
    return finish(parser, node);
}

CNode *c_ast_parse_asm(CAstExpressionParser *parser) {
    CNode *node = make(parser, C_AST_NODE_AsmStmt);
    ++parser->cursor->position;
    for (;;) {
        const CAstLexToken token = look(parser, 0);
        if (token.kind != C_AST_KEYWORD || !c_ast_qualifier(token.text)) break;
        ++parser->cursor->position;
    }
    eat_keyword(parser, "goto");
    if (is_punct(parser, "(")) c_ast_skip_balanced(&parser->cursor->position, c_ast_cursor_peek, parser->cursor);
    eat_punct(parser, ";");
    return finish(parser, node);
}
