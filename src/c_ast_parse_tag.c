#include "c_ast_parse_tag.h"

#include "base/array.h"
#include "c_ast_parse_specifiers.h"
#include "c_ast_parse_declarator.h"

static CAstLexToken look(CAstExpressionParser *parser, size_t ahead) {
    CAstLexToken token;
    c_ast_cursor_peek(parser->cursor, ahead, &token);
    return token;
}

static bool punct(CAstExpressionParser *parser, size_t ahead, const char *text) {
    const CAstLexToken token = look(parser, ahead);
    return token.kind == C_AST_PUNCT && sv_eq_cstr(token.text, text);
}

static bool eat(CAstExpressionParser *parser, const char *text) {
    if (!punct(parser, 0, text)) return false;
    ++parser->cursor->position;
    return true;
}

static CNode *make(CAstExpressionParser *parser, CNodeKind kind) {
    const CAstLexToken token = look(parser, 0);
    return c_ast_parser_make(kind, &token.span.start);
}

static CNode *finish(CAstExpressionParser *parser, CNode *node) {
    c_ast_cursor_previous_end(parser->cursor, &node->end);
    return node;
}

static unsigned attributes(CAstExpressionParser *parser) {
    return c_ast_skip_attributes(&parser->cursor->position, c_ast_cursor_peek, parser->cursor);
}

static void read_name(CAstExpressionParser *parser, CNode *node) {
    const CAstLexToken token = look(parser, 0);
    if (token.kind != C_AST_IDENT) return;
    str_set(&node->name, token.text);
    node->name_pos = token.span.start;
    node->name_end_col = token.span.end.col;
    ++parser->cursor->position;
}

static void error_here(CAstExpressionParser *parser, const char *code, StrView message) {
    const CPos pos = look(parser, 0).span.start;
    c_ast_parser_error(parser->diagnostics, (CAstLexSpan){pos, pos}, code, message);
}

static bool uppercase_letter(StrView word) {
    for (size_t i = 0; i < word.len; i++) {
        if (word.ptr[i] >= 'A' && word.ptr[i] <= 'Z') return true;
    }
    return false;
}

static bool skip_member_macro(CAstExpressionParser *parser, CAstLexToken token) {
    if (token.kind != C_AST_IDENT || c_ast_typedefs_has(parser->typedefs, token.text)) return false;
    if (!punct(parser, 1, "(") && !(punct(parser, 1, ";") && uppercase_letter(token.text))) return false;
    const size_t before = parser->cursor->position++;
    while (punct(parser, 0, "(")) {
        c_ast_skip_balanced(&parser->cursor->position, c_ast_cursor_peek, parser->cursor);
    }
    if (eat(parser, ";")) return true;
    parser->cursor->position = before;
    return false;
}

static void members(CAstExpressionParser *parser, CNode *node) {
    for (;;) {
        const CAstLexToken token = look(parser, 0);
        if (token.kind == C_AST_END || punct(parser, 0, "}")) break;
        const size_t before = parser->cursor->position;
        if (eat(parser, ";")) continue;
        if (token.kind == C_AST_KEYWORD && sv_eq_cstr(token.text, "_Static_assert")) {
            array_push(&node->body, c_ast_parse_static_assert(parser));
            continue;
        }
        if (skip_member_macro(parser, token)) continue;

        CAstDeclSpec spec;
        c_ast_parse_specifiers(parser, &spec);
        if (spec.tag) array_push(&node->body, spec.tag);
        if (eat(parser, ";")) {
            c_ast_type_clear(&spec.type);
            continue;
        }
        if (spec.empty) {
            error_here(parser, "expected-member", SV_LIT("Expected a struct member declaration"));
            c_ast_sync_statement(&parser->cursor->position, c_ast_cursor_peek, parser->cursor);
        } else {
            do {
                CNode *field = make(parser, C_AST_NODE_Field);
                field->flags = spec.flags;
                if (!punct(parser, 0, ":")) {
                    CAstDeclarator info;
                    c_ast_parse_declarator(parser, &spec.type, true, &info);
                    c_ast_declarator_apply(&info, field, true);
                }
                if (eat(parser, ":")) array_push(&field->kids, c_ast_parse_conditional(parser));
                field->flags |= attributes(parser);
                array_push(&node->body, finish(parser, field));
            } while (eat(parser, ","));
            if (!eat(parser, ";")) {
                error_here(parser, "expected-semicolon", SV_LIT("Expected `;` after this struct member"));
                c_ast_sync_statement(&parser->cursor->position, c_ast_cursor_peek, parser->cursor);
            }
        }
        c_ast_type_clear(&spec.type);
        if (parser->cursor->position == before) ++parser->cursor->position;
    }
    c_ast_parser_expect(parser, "}", "to close this struct or union");
}

CNode *c_ast_parse_record(CAstExpressionParser *parser) {
    CNode *node = make(parser, C_AST_NODE_RecordDecl);
    str_set(&node->str_value, look(parser, 0).text);
    ++parser->cursor->position;
    node->flags |= attributes(parser);
    size_t run = 0;
    while (look(parser, run).kind == C_AST_IDENT) run++;
    // In a definition, a macro may precede the real tag name.
    if (run > 1 && punct(parser, run, "{")) parser->cursor->position += run - 1;
    read_name(parser, node);
    node->flags |= attributes(parser);
    if (eat(parser, "{")) {
        members(parser, node);
    } else if (!node->name.len) {
        CPos end;
        c_ast_cursor_previous_end(parser->cursor, &end);
        Str message = str_from(SV_LIT("`"));
        str_append(&message, str_view(&node->str_value));
        str_append(&message, SV_LIT("` needs a tag name or a `{ ... }` member list"));
        c_ast_parser_error(parser->diagnostics, (CAstLexSpan){node->start, end}, "expected-tag", str_view(&message));
        str_free(&message);
    }
    node->flags |= attributes(parser);
    return finish(parser, node);
}

CNode *c_ast_parse_enum(CAstExpressionParser *parser) {
    CNode *node = make(parser, C_AST_NODE_EnumDecl);
    ++parser->cursor->position;
    node->flags |= attributes(parser);
    read_name(parser, node);
    // Skip a C23 underlying type up to the body or declaration terminator.
    if (eat(parser, ":")) {
        while (look(parser, 0).kind != C_AST_END && !punct(parser, 0, "{") && !punct(parser, 0, ";")) {
            ++parser->cursor->position;
        }
    }
    node->flags |= attributes(parser);
    if (eat(parser, "{")) {
        while (look(parser, 0).kind != C_AST_END && !punct(parser, 0, "}")) {
            if (look(parser, 0).kind != C_AST_IDENT) {
                error_here(parser, "expected-enumerator", SV_LIT("Expected an enumeration constant"));
                break;
            }
            CNode *entry = make(parser, C_AST_NODE_Enumerator);
            read_name(parser, entry);
            entry->flags |= attributes(parser);
            if (eat(parser, "=")) array_push(&entry->kids, c_ast_parse_conditional(parser));
            array_push(&node->body, finish(parser, entry));
            if (!eat(parser, ",")) break;
        }
        c_ast_parser_expect(parser, "}", "to close this enum");
    }
    node->flags |= attributes(parser);
    return finish(parser, node);
}
