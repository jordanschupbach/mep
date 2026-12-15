#include "c_ast_parse_declarator.h"

#include "base/array.h"
#include "c_ast_parse_specifiers.h"

static CAstLexToken look(const CAstExpressionParser *parser, size_t ahead) {
    CAstLexToken token;
    c_ast_cursor_peek(parser->cursor, ahead, &token);
    return token;
}

static bool punct(CAstLexToken token, const char *text) {
    return token.kind == C_AST_PUNCT && sv_eq_cstr(token.text, text);
}

static bool eat(CAstExpressionParser *parser, const char *text) {
    if (!punct(look(parser, 0), text)) return false;
    ++parser->cursor->position;
    return true;
}

static unsigned attributes(CAstExpressionParser *parser) {
    return c_ast_skip_attributes(&parser->cursor->position, c_ast_cursor_peek, parser->cursor);
}

static bool starts_nested(CAstExpressionParser *parser) {
    const CAstLexToken token = look(parser, 1);
    if (token.kind == C_AST_IDENT) return !c_ast_typedefs_has(parser->typedefs, token.text);
    if (token.kind == C_AST_PUNCT) return punct(token, "*") || punct(token, "(");
    if (token.kind != C_AST_KEYWORD) return false;
    return sv_eq_cstr(token.text, "__attribute__") || sv_eq_cstr(token.text, "__attribute") ||
           (c_ast_qualifier(token.text) && !c_ast_type_keyword(token.text));
}

static void skip_trailing_macros(CAstExpressionParser *parser) {
    CAstParserCursor *cursor = parser->cursor;
    const size_t before = cursor->position;
    while (look(parser, 0).kind == C_AST_IDENT) {
        cursor->position++;
        if (punct(look(parser, 0), "(")) {
            c_ast_skip_balanced(&cursor->position, c_ast_cursor_peek, cursor);
        }
    }
    const CAstLexToken after = look(parser, 0);
    if (!punct(after, ";") && !punct(after, ",") && !punct(after, "{") && !punct(after, "=")) {
        cursor->position = before;
    }
}

static void spell_type(CType *type) {
    Str result = {0};
    StrView base = str_view(&type->base);
    if (!base.len) base = SV_LIT("int");
    if (type->fields.is_const && !sv_starts_with(base, SV_LIT("const"))) str_append(&result, SV_LIT("const "));
    str_append(&result, base);
    if (type->fields.pointers > 0) {
        str_push(&result, ' ');
        for (int i = 0; i < type->fields.pointers; i++) str_push(&result, '*');
    }
    for (int i = 0; i < type->fields.array_dims; i++) str_append(&result, SV_LIT("[]"));
    str_free(&type->spelling);
    type->spelling = result;
}

void c_ast_declarator_clear(CAstDeclarator *declarator) {
    str_free(&declarator->name);
    c_ast_type_clear(&declarator->type);
    c_ast_node_list_free(&declarator->params);
}

void c_ast_declarator_apply(CAstDeclarator *declarator, CNode *node, bool transfer_parameters) {
    str_free(&node->name);
    node->name = declarator->name;
    declarator->name = (Str){0};
    node->name_pos = declarator->name_pos;
    node->name_end_col = declarator->name_end_col;
    c_ast_type_clear(&node->type);
    node->type = declarator->type;
    declarator->type = (CType){0};
    node->flags |= declarator->flags;
    if (transfer_parameters) c_ast_node_list_move(&node->params, &declarator->params);
    c_ast_declarator_clear(declarator);
}

static bool parameters(CAstExpressionParser *parser, CAstNodeList *out) {
    const CAstLexToken first = look(parser, 0);
    if (first.kind == C_AST_KEYWORD && sv_eq_cstr(first.text, "void") && punct(look(parser, 1), ")")) {
        parser->cursor->position += 2;
        return false;
    }
    if (eat(parser, ")")) return false;
    bool all_identifiers = true;
    for (;;) {
        const CAstLexToken token = look(parser, 0);
        if (token.kind == C_AST_END || punct(token, ")")) break;
        const size_t before = parser->cursor->position;
        CNode *param = c_ast_parser_make(C_AST_NODE_Param, &token.span.start);
        if (eat(parser, "...")) {
            str_set(&param->name, SV_LIT("..."));
        } else {
            CAstDeclSpec spec;
            c_ast_parse_specifiers(parser, &spec);
            if (spec.tag) array_push(&param->kids, spec.tag);
            const CAstLexToken name = look(parser, 0);
            if (!spec.empty) all_identifiers = false;
            if (spec.empty && name.kind == C_AST_IDENT) {
                str_set(&param->name, name.text);
                param->name_pos = name.span.start;
                param->name_end_col = name.span.end.col;
                ++parser->cursor->position;
            } else {
                CAstDeclarator info;
                c_ast_parse_declarator(parser, &spec.type, true, &info);
                param->flags = spec.flags;
                c_ast_declarator_apply(&info, param, false);
                if (param->name.len) all_identifiers = false;
            }
            c_ast_type_clear(&spec.type);
        }
        c_ast_cursor_previous_end(parser->cursor, &param->end);
        array_push(out, param);
        if (!eat(parser, ",") || parser->cursor->position == before) break;
    }
    c_ast_parser_expect(parser, ")", "to close this parameter list");
    return all_identifiers && out->len > 0;
}

void c_ast_parse_declarator(CAstExpressionParser *parser, const CType *base, bool abstract_ok,
                            CAstDeclarator *out) {
    *out = (CAstDeclarator){.start = look(parser, 0).span.start};
    if (base) {
        out->type.fields = base->fields;
        out->type.spelling = str_from(str_view(&base->spelling));
        out->type.base = str_from(str_view(&base->base));
    }
    if (++*parser->depth > parser->max_depth) {
        --*parser->depth;
        return;
    }

    while (eat(parser, "*")) {
        out->type.fields.pointers++;
        for (;;) {
            const CAstLexToken token = look(parser, 0);
            if (token.kind == C_AST_KEYWORD && c_ast_qualifier(token.text)) {
                if (sv_eq_cstr(token.text, "const")) out->type.fields.is_const = true;
                ++parser->cursor->position;
                continue;
            }
            const unsigned flags = attributes(parser);
            if (!flags) break;
            out->flags |= flags;
        }
    }
    out->flags |= attributes(parser);

    bool nested = false;
    const CAstLexToken token = look(parser, 0);
    if (punct(token, "(") && starts_nested(parser)) {
        ++parser->cursor->position;
        nested = true;
        // Calling-convention macros may precede the pointer star.
        while (look(parser, 0).kind == C_AST_IDENT && punct(look(parser, 1), "*")) ++parser->cursor->position;
        CAstDeclarator inner;
        c_ast_parse_declarator(parser, NULL, true, &inner);
        out->name = inner.name;
        inner.name = (Str){0};
        out->name_pos = inner.name_pos;
        out->name_end_col = inner.name_end_col;
        out->type.fields.pointers += inner.type.fields.pointers;
        out->flags |= inner.flags;
        if (inner.top_function) {
            out->top_function = true;
            out->type.fields.is_function = true;
            c_ast_node_list_move(&out->params, &inner.params);
            out->kandr = inner.kandr;
        }
        // A bare (name) can suppress macro expansion while still naming a function.
        if (!inner.type.fields.pointers && !inner.top_function && out->name.len) nested = false;
        c_ast_declarator_clear(&inner);
        c_ast_parser_expect(parser, ")", "to close this declarator");
    } else if (token.kind == C_AST_IDENT) {
        str_set(&out->name, token.text);
        out->name_pos = token.span.start;
        out->name_end_col = token.span.end.col;
        ++parser->cursor->position;
    } else if (!abstract_ok) {
        const CAstLexSpan span = {token.span.start, token.span.start};
        c_ast_parser_error(parser->diagnostics, span, "expected-declarator", SV_LIT("Expected a name here"));
    }

    for (bool first = true;; first = false) {
        if (eat(parser, "[")) {
            out->type.fields.array_dims++;
            for (;;) {
                const CAstLexToken next = look(parser, 0);
                if (next.kind == C_AST_END || punct(next, "]")) break;
                if (punct(next, "[") || punct(next, "(")) {
                    c_ast_skip_balanced(&parser->cursor->position, c_ast_cursor_peek, parser->cursor);
                } else {
                    ++parser->cursor->position;
                }
            }
            c_ast_parser_expect(parser, "]", "to close this array declarator");
        } else if (eat(parser, "(")) {
            CAstNodeList params = {0};
            const bool kandr = parameters(parser, &params);
            if (first && !nested) {
                out->top_function = true;
                out->kandr = kandr;
                out->type.fields.is_function = true;
                c_ast_node_list_move(&out->params, &params);
            }
            c_ast_node_list_free(&params);
        } else {
            break;
        }
    }
    out->flags |= attributes(parser);
    skip_trailing_macros(parser);
    spell_type(&out->type);
    c_ast_cursor_previous_end(parser->cursor, &out->end);
    --*parser->depth;
}
