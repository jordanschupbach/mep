#include "c_ast_parse_unit.h"

#include "base/array.h"
#include "base/mem.h"
#include "c_ast_parse_declaration.h"

enum { MAX_PARSE_DEPTH = 150 };

CNode *c_ast_parser_make(CNodeKind kind, const CPos *start) {
    CNode *node = xcalloc(1, sizeof *node);
    node->kind = kind;
    node->start = *start;
    node->end = *start;
    return node;
}

static CAstLexToken look(CAstParserCursor *cursor, size_t ahead) {
    CAstLexToken token;
    c_ast_cursor_peek(cursor, ahead, &token);
    return token;
}

static bool punct(CAstLexToken token, const char *text) {
    return token.kind == C_AST_PUNCT && sv_eq_cstr(token.text, text);
}

static bool keyword(CAstLexToken token, const char *text) {
    return token.kind == C_AST_KEYWORD && sv_eq_cstr(token.text, text);
}

static CNode *named_node(CNodeKind kind, CAstLexToken name) {
    CNode *node = c_ast_parser_make(kind, &name.span.start);
    str_set(&node->name, name.text);
    node->name_pos = name.span.start;
    node->name_end_col = name.span.end.col;
    return node;
}

static void macro_argument_names(CAstExpressionParser *parser, CNode *node, size_t open) {
    const CAstParserCursor *cursor = parser->cursor;
    int depth = 0;
    for (size_t i = open; i < cursor->indices.len; i++) {
        const CAstLexToken token = cursor->tokens[cursor->indices.items[i]].token;
        if (punct(token, "(")) depth++;
        if (punct(token, ")") && --depth <= 0) return;
        if (token.kind != C_AST_IDENT) continue;
        // Arguments are opaque, but names inside them still count as uses.
        CNode *name = named_node(C_AST_NODE_Ident, token);
        name->end = token.span.end;
        array_push(&node->kids, name);
    }
}

static CNode *macro_declaration(CAstExpressionParser *parser, CAstLexToken name) {
    CAstParserCursor *cursor = parser->cursor;
    if (name.kind != C_AST_IDENT || c_ast_typedefs_has(parser->typedefs, name.text)) return NULL;

    CNode *node;
    const CAstLexToken next = look(cursor, 1);
    if (punct(next, "(")) {
        const size_t save = cursor->position++;
        while (punct(look(cursor, 0), "(")) c_ast_skip_balanced(&cursor->position, c_ast_cursor_peek, cursor);
        const CAstLexToken after = look(cursor, 0);
        const bool body = punct(after, "{");
        if (!body && after.kind != C_AST_END && !punct(after, ";") &&
            !punct(after, "}") && !c_ast_starts_declaration(cursor)) {
            cursor->position = save;
            return NULL;
        }
        node = named_node(C_AST_NODE_MacroDecl, name);
        macro_argument_names(parser, node, save + 1);
        if (body) {
            CNode *block = c_ast_parse_compound(parser);
            c_ast_node_list_move(&node->body, &block->body);
            c_ast_node_free(block);
        } else if (punct(after, ";")) {
            cursor->position++;
        }
    } else {
        const bool starts_declaration = next.kind == C_AST_KEYWORD &&
                                        (c_ast_type_keyword(next.text) || c_ast_qualifier(next.text));
        if (!starts_declaration && next.kind != C_AST_END) return NULL;
        node = named_node(C_AST_NODE_MacroDecl, name);
        cursor->position++;
    }
    c_ast_cursor_previous_end(cursor, &node->end);
    return node;
}

static CNode *external_declaration(CAstExpressionParser *parser) {
    CAstParserCursor *cursor = parser->cursor;
    const CAstLexToken token = look(cursor, 0);
    if (punct(token, ";") || c_ast_parser_error_budget_spent(parser->diagnostics)) {
        cursor->position++;
        return NULL;
    }
    if (keyword(token, "_Static_assert") || (token.kind == C_AST_IDENT && sv_eq_cstr(token.text, "static_assert"))) {
        return c_ast_parse_static_assert(parser);
    }
    if (keyword(token, "asm") || keyword(token, "__asm") || keyword(token, "__asm__")) {
        const CAstLexToken next = look(cursor, 1);
        if (punct(next, "(") || next.kind == C_AST_KEYWORD) return c_ast_parse_asm(parser);
    }
    if (punct(token, "}")) {
        c_ast_parser_error(parser->diagnostics, token.span, "unexpected-brace", SV_LIT("Unmatched `}`"));
        cursor->position++;
        return NULL;
    }
    CNode *macro = macro_declaration(parser, token);
    return macro ? macro : c_ast_parse_declaration(parser, true);
}

CNode *c_ast_parse_unit(CAstFrontend *frontend, StrList *typedef_names) {
    CAstParserCursor cursor;
    CAstParserDiagnostics diagnostics;
    CAstTypedefs typedefs;
    int depth = 0;
    c_ast_cursor_init(&cursor, frontend->tokens.items, frontend->tokens.len);
    c_ast_parser_diagnostics_init(&diagnostics, frontend);
    c_ast_typedefs_init(&typedefs);
    CAstExpressionParser parser = {
        .cursor = &cursor, .depth = &depth, .max_depth = MAX_PARSE_DEPTH,
        .diagnostics = &diagnostics, .typedefs = &typedefs,
    };
    const CPos start = look(&cursor, 0).span.start;
    CNode *unit = c_ast_parser_make(C_AST_NODE_TranslationUnit, &start);
    while (cursor.position < cursor.indices.len) {
        const size_t before = cursor.position;
        CNode *declaration = external_declaration(&parser);
        if (declaration) array_push(&unit->body, declaration);
        if (cursor.position == before) cursor.position++;
    }
    unit->end = cursor.end;
    if (typedef_names) {
        *typedef_names = (StrList){0};
        for (size_t i = 0; i < c_ast_typedefs_count(&typedefs); i++) {
            strlist_push(typedef_names, c_ast_typedefs_name_at(&typedefs, i));
        }
    }
    c_ast_typedefs_free(&typedefs);
    c_ast_cursor_free(&cursor);
    c_ast_frontend_sort_errors(frontend);
    return unit;
}
