#include "c_ast_parse_declaration.h"

#include "base/array.h"
#include "c_ast_parse_declarator.h"
#include "c_ast_parse_specifiers.h"

static CAstLexToken look(const CAstParserCursor *cursor, size_t ahead) {
    CAstLexToken token;
    c_ast_cursor_peek((void *)cursor, ahead, &token);
    return token;
}

static bool punct(CAstLexToken token, const char *text) {
    return token.kind == C_AST_PUNCT && sv_eq_cstr(token.text, text);
}

static bool eat(CAstParserCursor *cursor, const char *text) {
    if (!punct(look(cursor, 0), text)) return false;
    cursor->position++;
    return true;
}

bool c_ast_starts_declaration(const CAstParserCursor *cursor) {
    const CAstLexToken token = look(cursor, 0);
    return token.kind == C_AST_KEYWORD && (c_ast_type_keyword(token.text) || c_ast_qualifier(token.text));
}

static CNode *finish(CAstExpressionParser *parser, CNode *node) {
    c_ast_cursor_previous_end(parser->cursor, &node->end);
    return node;
}

static void error_here(CAstExpressionParser *parser, const char *code, StrView message) {
    const CPos pos = look(parser->cursor, 0).span.start;
    c_ast_parser_error(parser->diagnostics, (CAstLexSpan){pos, pos}, code, message);
}

static bool group_has_literal(CAstParserCursor *cursor) {
    int depth = 0;
    for (size_t ahead = 1;; ahead++) {
        const CAstLexToken token = look(cursor, ahead);
        if (token.kind == C_AST_END) return false;
        if (punct(token, "(")) depth++;
        if (punct(token, ")") && --depth == 0) return false;
        if (depth == 1 && (token.kind == C_AST_STRING || token.kind == C_AST_NUMBER)) return true;
    }
}

static bool macro_name(CAstExpressionParser *parser, size_t ahead) {
    const CAstLexToken token = look(parser->cursor, ahead);
    return token.kind == C_AST_IDENT && !c_ast_typedefs_has(parser->typedefs, token.text) &&
           punct(look(parser->cursor, ahead + 1), "(");
}

static CNode *macro_declarator(CAstExpressionParser *parser, bool saw_type) {
    CAstParserCursor *cursor = parser->cursor;
    const size_t save = cursor->position;
    size_t stars = 0;
    while (punct(look(cursor, stars), "*")) stars++;
    if (!macro_name(parser, stars)) return NULL;
    cursor->position += stars;

    const CAstLexToken name = look(cursor, 0);
    const bool literal_args = group_has_literal(cursor);
    cursor->position++;
    c_ast_skip_balanced(&cursor->position, c_ast_cursor_peek, cursor);
    const bool second_group = punct(look(cursor, 0), "(");
    if (second_group) c_ast_skip_balanced(&cursor->position, c_ast_cursor_peek, cursor);
    const bool body = second_group && punct(look(cursor, 0), "{");
    const bool terminator = (second_group || (!saw_type && literal_args)) && punct(look(cursor, 0), ";");
    if (!body && !terminator) {
        cursor->position = save;
        return NULL;
    }
    CNode *node = c_ast_parser_make(C_AST_NODE_MacroDecl, &name.span.start);
    str_set(&node->name, name.text);
    node->name_pos = name.span.start;
    node->name_end_col = name.span.end.col;
    if (body) {
        CNode *block = c_ast_parse_compound(parser);
        c_ast_node_list_move(&node->body, &block->body);
        c_ast_node_free(block);
    } else {
        cursor->position++;
    }
    return finish(parser, node);
}

static void apply_kandr_types(CNode *function, const CNode *declaration) {
    for (size_t i = 0; i < declaration->kids.len; i++) {
        const CNode *declared = declaration->kids.items[i];
        for (size_t j = 0; j < function->params.len; j++) {
            CNode *parameter = function->params.items[j];
            if (sv_eq(str_view(&parameter->name), str_view(&declared->name))) {
                c_ast_type_clear(&parameter->type);
                parameter->type.fields = declared->type.fields;
                parameter->type.spelling = str_from(str_view(&declared->type.spelling));
                parameter->type.base = str_from(str_view(&declared->type.base));
                parameter->start = declared->start;
            }
        }
    }
}

static CNode *function_body(CAstExpressionParser *parser, CNode *declaration, CNode *declarator) {
    CAstParserCursor *cursor = parser->cursor;
    CNode *node = c_ast_parser_make(C_AST_NODE_FunctionDef, &declaration->start);
    node->name = declarator->name;
    declarator->name = (Str){0};
    node->name_pos = declarator->name_pos;
    node->name_end_col = declarator->name_end_col;
    node->type = declarator->type;
    declarator->type = (CType){0};
    node->type.fields.is_function = false;
    node->str_value = declaration->str_value;
    declaration->str_value = (Str){0};
    node->flags = declarator->flags;
    c_ast_node_list_move(&node->params, &declarator->params);
    if (declaration->kids.len) {
        array_push(&node->kids, declaration->kids.items[0]);
        declaration->kids.items[0] = NULL;
    }
    c_ast_node_free(declarator);
    c_ast_node_free(declaration);

    while (look(cursor, 0).kind != C_AST_END && !punct(look(cursor, 0), "{") &&
           (c_ast_starts_declaration(cursor) || c_ast_looks_like_declaration(cursor, parser->typedefs))) {
        const size_t before = cursor->position;
        CNode *parameter_decl = c_ast_parse_declaration(parser, false);
        apply_kandr_types(node, parameter_decl);
        c_ast_node_free(parameter_decl);
        if (cursor->position == before) break;
    }
    if (punct(look(cursor, 0), "{")) {
        CNode *body = c_ast_parse_compound(parser);
        c_ast_node_list_move(&node->body, &body->body);
        node->end = body->end;
        c_ast_node_free(body);
        return node;
    }
    error_here(parser, "expected-function-body", SV_LIT("Expected `{` to open this function's body"));
    return finish(parser, node);
}

CNode *c_ast_parse_declaration(CAstExpressionParser *parser, bool file_scope) {
    CAstParserCursor *cursor = parser->cursor;
    const CPos start = look(cursor, 0).span.start;
    CAstDeclSpec spec;
    c_ast_parse_specifiers(parser, &spec);
    CNode *node = c_ast_parser_make(C_AST_NODE_Declaration, &start);
    node->flags = spec.flags;
    str_set(&node->str_value, str_view(&spec.type.spelling));
    node->type = spec.type;
    if (spec.empty && !spec.saw_type) {
        c_ast_node_free(spec.tag);
        error_here(parser, "expected-declaration", SV_LIT("Expected a declaration"));
        c_ast_sync_statement(&cursor->position, c_ast_cursor_peek, cursor);
        return finish(parser, node);
    }
    if (spec.tag) array_push(&node->kids, spec.tag);
    if (eat(cursor, ";")) {
        if (spec.tag) node->flags |= C_AST_FLAG_TagOnly;
        return finish(parser, node);
    }

    CNode *macro = macro_declarator(parser, spec.saw_type);
    if (macro) {
        c_ast_node_free(node);
        return macro;
    }
    for (bool first = true;; first = false) {
        CAstDeclarator info;
        c_ast_parse_declarator(parser, &node->type, false, &info);
        CNode *declared = c_ast_parser_make(C_AST_NODE_Declarator, &info.start);
        declared->flags = spec.flags;
        const bool kandr = info.kandr;
        const bool top_function = info.top_function;
        declared->end = info.end;
        c_ast_declarator_apply(&info, declared, true);
        if (kandr) declared->flags |= C_AST_FLAG_KandR;
        if (spec.flags & C_AST_FLAG_Typedef) c_ast_typedefs_add(parser->typedefs, str_view(&declared->name));

        const CAstLexToken next = look(cursor, 0);
        const bool kandr_declarations = kandr && (c_ast_starts_declaration(cursor) ||
            (next.kind == C_AST_IDENT && c_ast_typedefs_has(parser->typedefs, next.text)));
        if (file_scope && first && top_function && (punct(next, "{") || kandr_declarations)) {
            return function_body(parser, node, declared);
        }
        if (eat(cursor, "=")) array_push(&declared->kids, c_ast_parse_initializer(parser));
        array_push(&node->kids, finish(parser, declared));
        if (!eat(cursor, ",")) break;
    }
    if (!eat(cursor, ";")) {
        error_here(parser, "expected-semicolon", SV_LIT("Expected `;` after this declaration"));
        c_ast_sync_statement(&cursor->position, c_ast_cursor_peek, cursor);
    }
    return finish(parser, node);
}
