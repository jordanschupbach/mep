#include "csharp_statement_grammar.h"
#include "csharp_green_walk.h"
#include "csharp_syntax_constructors.h"
#include "csharp_syntax_metadata.h"
#include "csharp_syntax_kind_facts.h"

#include <limits.h>

#define K(name) CS_SYNTAX_KIND_##name

CsGreenNode* cs_statement_dispatch(void* parser, const CsUsingParserOps* tokens, CsGreenNode* attributes,
                                    void* context, CsGreenNode* (*parse)(void*, CsStatementProduction)) {
    CsGreenNode* result;
    switch (tokens->peek(parser, 0)->kind) {
    case K(FixedKeyword):
        return parse(context, CS_STMT_FIXED);
    case K(BreakKeyword):
        return parse(context, CS_STMT_BREAK);
    case K(ContinueKeyword):
        return parse(context, CS_STMT_CONTINUE);
    case K(TryKeyword):
    case K(CatchKeyword):
    case K(FinallyKeyword):
        return parse(context, CS_STMT_TRY);
    case K(CheckedKeyword):
    case K(UncheckedKeyword):
        return parse(context, CS_STMT_CHECKED);
    case K(DoKeyword):
        return parse(context, CS_STMT_DO);
    case K(ForKeyword):
        return parse(context, CS_STMT_FOR);
    case K(ForEachKeyword):
        return parse(context, CS_STMT_FOREACH);
    case K(GotoKeyword):
        return parse(context, CS_STMT_GOTO);
    case K(IfKeyword):
        return parse(context, CS_STMT_IF);
    case K(ElseKeyword):
        return parse(context, CS_STMT_ELSE);
    case K(LockKeyword):
        return parse(context, CS_STMT_LOCK);
    case K(ReturnKeyword):
        return parse(context, CS_STMT_RETURN);
    case K(SwitchKeyword):
    case K(CaseKeyword):
        return parse(context, CS_STMT_SWITCH);
    case K(ThrowKeyword):
        return parse(context, CS_STMT_THROW);
    case K(UnsafeKeyword):
        result = parse(context, CS_STMT_UNSAFE);
        if (result) return result;
        break;
    case K(UsingKeyword):
        return parse(context, CS_STMT_USING);
    case K(WhileKeyword):
        return parse(context, CS_STMT_WHILE);
    case K(OpenBraceToken):
        return parse(context, CS_STMT_BLOCK);
    case K(IdentifierToken):
        result = parse(context, CS_STMT_IDENTIFIER);
        if (result) return result;
        break;
    case K(SemicolonToken):
        return cs_factory_make_EmptyStatement(attributes, tokens->eat_any(parser));
    default:
        break;
    }
    return parse(context, CS_STMT_REST);
}

bool cs_statement_definite(CsSyntaxKind kind) {
    switch (kind) {
    case K(FixedKeyword):
    case K(BreakKeyword):
    case K(ContinueKeyword):
    case K(TryKeyword):
    case K(ConstKeyword):
    case K(DoKeyword):
    case K(ForKeyword):
    case K(ForEachKeyword):
    case K(GotoKeyword):
    case K(IfKeyword):
    case K(ElseKeyword):
    case K(LockKeyword):
    case K(ReturnKeyword):
    case K(UnsafeKeyword):
    case K(UsingKeyword):
    case K(WhileKeyword):
    case K(VolatileKeyword):
    case K(ExternKeyword):
    case K(CaseKeyword):  /* A case without a switch. */
        return true;

    default:
        return false;
    }
}

bool cs_statement_possible(void* parser, const CsUsingParserOps* tokens, bool (*identifier)(void*),
                           bool (*expression)(void*)) {
    const CsSyntaxKind kind = (CsSyntaxKind)tokens->peek(parser, 0)->kind;
    if (cs_statement_definite(kind)) return true;
    switch (kind) {
    case K(CheckedKeyword):
    case K(UncheckedKeyword):
    case K(ThrowKeyword):
    case K(SwitchKeyword):
    case K(OpenBraceToken):
    case K(SemicolonToken):
    case K(StaticKeyword):
    case K(ReadOnlyKeyword):
    case K(RefKeyword):
    case K(OpenBracketToken):
        return true;
    case K(IdentifierToken):
        return identifier(parser);
    default:
        return cs_fact_is_predefined_type(kind) || expression(parser);
    }
}

bool cs_statement_await_using(void* parser, const CsUsingParserOps* tokens) {
    return tokens->peek(parser, 0)->contextual_kind == K(AwaitKeyword) && tokens->peek(parser, 1)->kind == K(UsingKeyword);
}

bool cs_statement_yield(void* parser, const CsUsingParserOps* tokens) {
    if (tokens->peek(parser, 0)->contextual_kind != K(YieldKeyword)) return false;
    const uint16_t next = tokens->peek(parser, 1)->kind;
    return next == K(ReturnKeyword) || next == K(BreakKeyword);
}

bool cs_statement_label(void* parser, const CsUsingParserOps* tokens, bool (*identifier)(void*), void* context) {
    return tokens->peek(parser, 1)->kind == K(ColonToken) && identifier(context);
}

bool cs_statement_unsafe(void* parser, const CsUsingParserOps* tokens) {
    return tokens->peek(parser, 1)->kind == K(OpenBraceToken);
}

bool cs_statement_using_block(void* parser, const CsUsingParserOps* tokens) {
    return tokens->peek(parser, 1)->kind == K(OpenParenToken);
}

CsGreenNode* cs_statement_contextual(void* parser, const CsUsingParserOps* tokens,
                                      const CsContextStatementOps* ops, void* context) {
    if (tokens->peek(parser, 0)->contextual_kind == K(AwaitKeyword)) {
        const uint16_t next = tokens->peek(parser, 1)->kind;
        if (next == K(ForEachKeyword) || (next == K(UsingKeyword) && tokens->peek(parser, 2)->kind == K(OpenParenToken))) {
            CsGreenNode* await_token = tokens->eat_contextual(parser, K(AwaitKeyword));
            return ops->parse(context, next == K(ForEachKeyword) ? CS_CONTEXT_FOREACH : CS_CONTEXT_USING, await_token);
        }
        /* A using declaration is handled by the local-declaration parser. */
        if (next == K(UsingKeyword)) return NULL;
    }
    if (cs_statement_label(parser, tokens, ops->identifier, context)) return ops->parse(context, CS_CONTEXT_LABEL, NULL);
    if (cs_statement_yield(parser, tokens)) return ops->parse(context, CS_CONTEXT_YIELD, NULL);
    if (ops->await_expression(context)) return ops->parse(context, CS_CONTEXT_EXPRESSION, NULL);
    if (ops->query(context)) return ops->parse(context, CS_CONTEXT_QUERY, NULL);
    return NULL;
}

bool cs_statement_list(void* parser, const CsUsingParserOps* tokens, const CsStatementListOps* ops,
                        CsGreenNode** previous, CsSyntaxBuilder* statements, bool stop_on_switch) {
    int position = -1;
    for (;;) {
        const uint16_t kind = tokens->peek(parser, 0)->kind;
        if (kind == K(CloseBraceToken) || kind == K(EndOfFileToken) ||
            (stop_on_switch && ops->switch_section(parser)) || !ops->progress(parser, &position)) return true;
        if (ops->possible(parser)) {
            CsGreenNode* statement = ops->statement(parser);
            if (statement) {
                if (!cs_green_builder_add(statements, statement)) return false;
                continue;
            }
        }
        CsGreenNode* trivia = NULL;
        const bool abort = ops->skip(parser, statements, &trivia);
        if (trivia) *previous = tokens->skip_trailing(parser, *previous, trivia);
        if (abort) return true;
    }
}

static bool force_statement_list(const CsSyntaxBuilder* statements) {
    if (statements->count != 1) return statements->count > 1;
    const CsGreenNode* statement = ((CsGreenNode* const*)statements->data)[0];
    const int width = statement->full_width - cs_green_trivia_width(statement, false) -
                      cs_green_trivia_width(statement, true);
    return width > 60;
}

CsGreenNode* cs_statement_block(void* parser, const CsUsingParserOps* tokens, const CsBlockParserOps* ops,
                                 CsSyntaxArena* arena, CsSyntaxBuilder* statements, CsGreenNode* attributes,
                                 bool method_body, bool accessor_body) {
    CsGreenNode* open = accessor_body && tokens->peek(parser, 0)->kind != K(OpenBraceToken)
        ? ops->missing_accessor_brace(parser) : tokens->eat(parser, K(OpenBraceToken));
    ops->statements(parser, &open, statements);
    CsGreenNode* list;
    if (method_body && force_statement_list(statements)) {
        if (statements->count > INT_MAX) return NULL;
        list = cs_green_make_slots(arena, K(List), true, statements->data, (int)statements->count);
        if (!list) return NULL;
    } else if (!cs_green_builder_list(arena, statements, &list)) {
        return NULL;
    }
    CsGreenNode* close = tokens->eat(parser, K(CloseBraceToken));
    return cs_factory_make_Block(attributes, open, list, close);
}

bool cs_statement_try_end(CsSyntaxKind kind, bool declaration) {
    return kind == K(CloseBraceToken) || kind == K(CatchKeyword) || kind == K(FinallyKeyword) ||
           (declaration && (kind == K(CloseParenToken) || kind == K(OpenBraceToken)));
}

static CsGreenNode* try_block(void* parser, const CsTryParserOps* ops, CsTryTerminator terminator) {
    const uint32_t saved = ops->enter(parser, terminator);
    CsGreenNode* block = ops->block(parser);
    ops->restore(parser, saved);
    return block;
}

static CsGreenNode* missing_block(CsSyntaxArena* arena) {
    CsGreenNode* open = cs_green_missing_token(arena, K(OpenBraceToken), NULL, NULL);
    CsGreenNode* close = cs_green_missing_token(arena, K(CloseBraceToken), NULL, NULL);
    return open && close ? cs_factory_make_Block(NULL, open, NULL, close) : NULL;
}

static CsGreenNode* catch_clause(void* parser, const CsUsingParserOps* tokens, const CsTryParserOps* ops) {
    CsGreenNode* keyword = tokens->eat_any(parser);
    CsGreenNode* declaration = NULL;
    if (tokens->peek(parser, 0)->kind == K(OpenParenToken)) {
        CsGreenNode* open = tokens->eat_any(parser);
        const uint32_t saved = ops->enter(parser, CS_CATCH_DECLARATION);
        CsGreenNode* type = tokens->type(parser);
        CsGreenNode* name = ops->identifier(parser) ? tokens->identifier(parser) : NULL;
        ops->restore(parser, saved);
        CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
        declaration = cs_factory_make_CatchDeclaration(open, type, name, close);
    }

    CsGreenNode* filter = NULL;
    const uint16_t next = tokens->peek(parser, 0)->contextual_kind;
    if (next == K(WhenKeyword) || next == K(IfKeyword)) {
        CsGreenNode* when = tokens->eat_contextual(parser, K(WhenKeyword));
        if (next == K(IfKeyword)) when = tokens->skip_trailing(parser, when, tokens->eat_any(parser));
        const uint32_t saved = ops->enter(parser, CS_CATCH_FILTER);
        CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
        CsGreenNode* expression = ops->filter_expression(parser);
        ops->restore(parser, saved);
        CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
        filter = cs_factory_make_CatchFilterClause(when, open, expression, close);
    }

    CsGreenNode* block = try_block(parser, ops, CS_CATCH_BLOCK);
    return cs_factory_make_CatchClause(keyword, declaration, filter, block);
}

CsGreenNode* cs_statement_try(void* parser, const CsUsingParserOps* tokens, const CsTryParserOps* ops,
                               CsSyntaxArena* arena, CsSyntaxBuilder* catches, CsGreenNode* attributes) {
    CsGreenNode* keyword = tokens->eat(parser, K(TryKeyword));
    CsGreenNode* block = keyword->flags & CS_GREEN_NOT_MISSING ? try_block(parser, ops, CS_TRY_BLOCK) : missing_block(arena);
    if (!block) return NULL;
    while (tokens->peek(parser, 0)->kind == K(CatchKeyword)) {
        if (!cs_green_builder_add(catches, catch_clause(parser, tokens, ops))) return NULL;
    }

    CsGreenNode* finally_clause = NULL;
    if (tokens->peek(parser, 0)->kind == K(FinallyKeyword)) {
        CsGreenNode* finally_keyword = tokens->eat_any(parser);
        finally_clause = cs_factory_make_FinallyClause(finally_keyword, ops->block(parser));
    } else if (!catches->count) {
        if (!ops->contains_error(block)) block = ops->missing_handler(parser, block);
        CsGreenNode* finally_keyword = cs_green_missing_token(arena, K(FinallyKeyword), NULL, NULL);
        CsGreenNode* finally_block = missing_block(arena);
        if (!finally_keyword || !finally_block) return NULL;
        finally_clause = cs_factory_make_FinallyClause(finally_keyword, finally_block);
    }

    CsGreenNode* list;
    if (!cs_green_builder_list(arena, catches, &list)) return NULL;
    return cs_factory_make_TryStatement(attributes, keyword, block, list, finally_clause);
}

CsGreenNode* cs_statement_jump(void* parser, const CsUsingParserOps* tokens, const CsJumpStatementOps* ops,
                                CsGreenNode* attributes, CsSyntaxKind kind) {
    CsGreenNode* keyword;
    CsGreenNode* expression = NULL;
    CsGreenNode* extra = NULL;
    if (kind == K(IdentifierToken)) {
        CsGreenNode* name = tokens->identifier(parser);
        CsGreenNode* colon = tokens->eat(parser, K(ColonToken));
        CsGreenNode* statement = ops->statement(parser);
        if (!statement) statement = cs_factory_make_EmptyStatement(NULL, tokens->eat(parser, K(SemicolonToken)));
        return cs_factory_make_LabeledStatement(attributes, name, colon, statement);
    }
    if (kind == K(YieldKeyword)) {
        keyword = tokens->convert_keyword(parser, tokens->eat_any(parser));
        if (tokens->peek(parser, 0)->kind == K(BreakKeyword)) {
            kind = K(YieldBreakStatement);
            extra = tokens->eat_any(parser);
        } else {
            kind = K(YieldReturnStatement);
            extra = tokens->eat(parser, K(ReturnKeyword));
            if (tokens->peek(parser, 0)->kind == K(SemicolonToken)) extra = ops->empty_yield(parser, extra);
            else expression = tokens->expression(parser);
        }
    } else {
        keyword = tokens->eat(parser, kind);
        if (kind == K(GotoKeyword)) {
            const uint16_t next = tokens->peek(parser, 0)->kind;
            if (next == K(CaseKeyword) || next == K(DefaultKeyword)) {
                extra = tokens->eat_any(parser);
                kind = next == K(CaseKeyword) ? K(GotoCaseStatement) : K(GotoDefaultStatement);
                if (next == K(CaseKeyword)) expression = tokens->expression(parser);
            } else {
                kind = K(GotoStatement);
                expression = tokens->identifier_name(parser);
            }
        } else if (kind == K(ThrowKeyword) || kind == K(ReturnKeyword)) {
            if (tokens->peek(parser, 0)->kind != K(SemicolonToken))
                expression = kind == K(ReturnKeyword) ? ops->ref_expression(parser) : tokens->expression(parser);
        }
    }
    CsGreenNode* semicolon = tokens->eat(parser, K(SemicolonToken));
    switch (kind) {
    case K(BreakKeyword):
        return cs_factory_make_BreakStatement(attributes, keyword, semicolon);
    case K(ContinueKeyword):
        return cs_factory_make_ContinueStatement(attributes, keyword, semicolon);
    case K(ReturnKeyword):
        return cs_factory_make_ReturnStatement(attributes, keyword, expression, semicolon);
    case K(ThrowKeyword):
        return cs_factory_make_ThrowStatement(attributes, keyword, expression, semicolon);
    case K(GotoStatement):
    case K(GotoCaseStatement):
    case K(GotoDefaultStatement):
        return cs_factory_make_GotoStatement(kind, attributes, keyword, extra, expression, semicolon);
    default:
        return cs_factory_make_YieldStatement(kind, attributes, keyword, extra, expression, semicolon);
    }
}

typedef struct {
    CsGreenNode* keyword;
    CsGreenNode* open;
    CsGreenNode* condition;
    CsGreenNode* close;
    CsGreenNode* consequence;
    CsGreenNode* otherwise;
} IfParts;

CsGreenNode* cs_statement_if(void* parser, const CsUsingParserOps* tokens, const CsConditionStatementOps* ops,
                              CsGreenNode* attributes, CsSyntaxBuilder* stack) {
    CsGreenNode* alternative = NULL;
    for (;;) {
        CsGreenNode* keyword = tokens->eat(parser, K(IfKeyword));
        CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
        CsGreenNode* condition = ops->parenthesized_expression(parser);
        CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
        CsGreenNode* consequence = ops->embedded_statement(parser);
        CsGreenNode* otherwise = tokens->try_eat(parser, K(ElseKeyword));
        IfParts* parts = cs_syntax_builder_append(stack, sizeof(*parts));
        if (!parts) return NULL;
        *parts = (IfParts){keyword, open, condition, close, consequence, otherwise};
        if (!otherwise) break;
        if (tokens->peek(parser, 0)->kind != K(IfKeyword)) {
            alternative = ops->embedded_statement(parser);
            break;
        }
    }

    while (stack->count) {
        const IfParts parts = ((IfParts*)stack->data)[--stack->count];
        CsGreenNode* else_clause = alternative ? cs_factory_make_ElseClause(parts.otherwise, alternative) : NULL;
        alternative = cs_factory_make_IfStatement(stack->count ? NULL : attributes, parts.keyword, parts.open,
                                                  parts.condition, parts.close, parts.consequence, else_clause);
    }
    return alternative;
}

CsGreenNode* cs_statement_misplaced_else(void* parser, const CsUsingParserOps* tokens,
                                          const CsConditionStatementOps* ops, CsGreenNode* attributes) {
    CsGreenNode* keyword = ops->missing_if(parser);
    CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
    CsGreenNode* condition = tokens->expression(parser);
    CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
    CsGreenNode* statement = ops->expression_statement(parser);
    CsGreenNode* otherwise = tokens->try_eat(parser, K(ElseKeyword));
    CsGreenNode* alternative = otherwise ? cs_factory_make_ElseClause(otherwise, ops->embedded_statement(parser)) : NULL;
    return cs_factory_make_IfStatement(attributes, keyword, open, condition, close, statement, alternative);
}

CsGreenNode* cs_statement_lock(void* parser, const CsUsingParserOps* tokens,
                                const CsConditionStatementOps* ops, CsGreenNode* attributes) {
    CsGreenNode* keyword = tokens->eat(parser, K(LockKeyword));
    CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
    CsGreenNode* expression = ops->parenthesized_expression(parser);
    CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
    CsGreenNode* statement = ops->embedded_statement(parser);
    return cs_factory_make_LockStatement(attributes, keyword, open, expression, close, statement);
}

CsGreenNode* cs_statement_while(void* parser, const CsUsingParserOps* tokens, const CsLoopParserOps* ops,
                                 CsGreenNode* attributes, bool do_while) {
    CsGreenNode* do_token = do_while ? tokens->eat(parser, K(DoKeyword)) : NULL;
    CsGreenNode* embedded = do_while ? ops->embedded(parser) : NULL;
    CsGreenNode* keyword = tokens->eat(parser, K(WhileKeyword));
    CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
    CsGreenNode* condition = ops->condition(parser, do_while);
    CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
    if (do_while) {
        CsGreenNode* semicolon = tokens->eat(parser, K(SemicolonToken));
        return cs_factory_make_DoStatement(attributes, do_token, embedded, keyword, open, condition, close, semicolon);
    }
    return cs_factory_make_WhileStatement(attributes, keyword, open, condition, close, ops->embedded(parser));
}

bool cs_statement_for_looks_like_foreach(void* parser, const CsUsingParserOps* tokens, bool (*scan_type)(void*)) {
    tokens->eat_any(parser);
    return tokens->eat_any(parser)->kind == K(OpenParenToken) && scan_type(parser) &&
           tokens->eat_any(parser)->kind == K(IdentifierToken) && tokens->eat_any(parser)->kind == K(InKeyword);
}

static CsGreenNode* statement_field(const CsGreenNode* node, unsigned field) {
    const int slot = cs_factory_field_slot((CsSyntaxKind)node->kind, field);
    return slot >= 0 && slot < node->slot_count ? node->slots[slot] : NULL;
}

CsGreenNode* cs_statement_foreach(void* parser, const CsUsingParserOps* tokens, const CsLoopParserOps* ops,
                                  CsSyntaxArena* arena, CsGreenNode* attributes, CsGreenNode* await_token) {
    CsGreenNode* keyword = tokens->peek(parser, 0)->kind == K(ForKeyword)
        ? ops->foreach_keyword(parser, tokens->eat_any(parser)) : tokens->eat(parser, K(ForEachKeyword));
    CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
    CsGreenNode* variable = ops->foreach_variable(parser);
    CsGreenNode* in = ops->in_keyword(parser, variable);
    CsGreenNode* expression = tokens->expression(parser);
    CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
    CsGreenNode* statement = ops->embedded(parser);
    if (variable->kind == K(DeclarationExpression)) {
        CsGreenNode* designation = statement_field(variable, ops->designation_field);
        if (designation->kind != K(ParenthesizedVariableDesignation)) {
            CsGreenNode* identifier = NULL;
            if (designation->kind == K(SingleVariableDesignation)) {
                identifier = statement_field(designation, ops->identifier_field);
            } else if (designation->kind == K(DiscardDesignation)) {
                const CsGreenNode* discard = statement_field(designation, ops->underscore_field);
                identifier = cs_green_value_token(arena, K(IdentifierToken), discard->text, discard->value_text,
                                                  NULL, discard->leading, discard->trailing);
                if (!identifier) return NULL;
            }
            return cs_factory_make_ForEachStatement(attributes, await_token, keyword, open,
                statement_field(variable, ops->type_field), identifier, in, expression, close, statement);
        }
    }
    return cs_factory_make_ForEachVariableStatement(attributes, await_token, keyword, open, variable, in,
                                                     expression, close, statement);
}

bool cs_statement_for_declaration(void* parser, const CsUsingParserOps* tokens, const CsForParserOps* ops,
                                   void* checkpoint) {
    const CsGreenNode* current = tokens->peek(parser, 0);
    if (current->contextual_kind == K(ScopedKeyword)) {
        if (tokens->peek(parser, 1)->kind == K(RefKeyword)) return true;
        tokens->eat_any(parser);
        const bool scoped = ops->scan_type(parser) && tokens->peek(parser, 0)->kind == K(IdentifierToken);
        ops->rewind(checkpoint);
        if (scoped) return true;
    } else if (current->kind == K(RefKeyword)) {
        return true;
    }
    const bool declaration = !ops->query(parser) && ops->scan_type(parser) && ops->identifier(parser);
    ops->rewind(checkpoint);
    return declaration;
}

static CsGreenNode* for_semicolon(void* parser, const CsUsingParserOps* tokens, const CsForParserOps* ops) {
    return tokens->peek(parser, 0)->kind == K(CommaToken)
        ? ops->eat_as_semicolon(parser) : tokens->eat(parser, K(SemicolonToken));
}

CsGreenNode* cs_statement_for(void* parser, const CsUsingParserOps* tokens, const CsForParserOps* ops,
                               bool (*is_declaration)(void*), CsSyntaxArena* arena, CsSyntaxBuilder* skipped,
                               CsGreenNode* attributes) {
    CsGreenNode* keyword = tokens->eat(parser, K(ForKeyword));
    CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
    CsGreenNode* declaration = NULL;
    CsGreenNode* initializers = NULL;
    if (is_declaration(parser)) {
        declaration = ops->declaration(parser);
    } else if (tokens->peek(parser, 0)->kind != K(SemicolonToken)) {
        initializers = ops->expressions(parser, &open, false);
    }
    CsGreenNode* first = for_semicolon(parser, tokens, ops);
    uint16_t kind = tokens->peek(parser, 0)->kind;
    CsGreenNode* condition = kind != K(SemicolonToken) && kind != K(CommaToken) ? tokens->expression(parser) : NULL;
    CsGreenNode* second = for_semicolon(parser, tokens, ops);
    CsGreenNode* incrementors = tokens->peek(parser, 0)->kind != K(CloseParenToken)
        ? ops->expressions(parser, &second, true) : NULL;

    kind = tokens->peek(parser, 0)->kind;
    while (kind == K(SemicolonToken) || kind == K(CommaToken)) {
        if (!cs_green_builder_add(skipped, ops->skip_separator(parser))) return NULL;
        kind = tokens->peek(parser, 0)->kind;
    }
    CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
    CsGreenNode* trivia;
    if (!cs_green_builder_list(arena, skipped, &trivia)) return NULL;
    close = ops->leading_skipped(parser, close, trivia);
    CsGreenNode* statement = ops->embedded(parser);
    return cs_factory_make_ForStatement(attributes, keyword, open, declaration, initializers, first, condition,
                                        second, incrementors, close, statement);
}


CsGreenNode* cs_statement_keyword_block(void* parser, const CsUsingParserOps* tokens, CsGreenNode* attributes,
                                         CsGreenNode* (*parse_block)(void*), bool unsafe_statement) {
    CsGreenNode* keyword = unsafe_statement ? tokens->eat(parser, K(UnsafeKeyword)) : tokens->eat_any(parser);
    CsGreenNode* block = parse_block(parser);
    if (unsafe_statement) return cs_factory_make_UnsafeStatement(attributes, keyword, block);
    return cs_factory_make_CheckedStatement(cs_fact_get_check_statement(keyword->kind), attributes, keyword, block);
}

bool cs_statement_switch_section_start(void* parser, const CsUsingParserOps* tokens) {
    const CsSyntaxKind kind = tokens->peek(parser, 0)->kind;
    return kind == K(CaseKeyword) ||
           (kind == K(DefaultKeyword) && tokens->peek(parser, 1)->kind != K(OpenParenToken));
}

CsGreenNode* cs_statement_switch(void* parser, const CsUsingParserOps* tokens, const CsSwitchParserOps* ops,
                                  CsSyntaxArena* arena, CsSyntaxBuilder* sections, CsGreenNode* attributes) {
    const bool missing_switch = tokens->peek(parser, 0)->kind == K(CaseKeyword);
    CsGreenNode* keyword = tokens->eat(parser, K(SwitchKeyword));
    CsGreenNode* open = NULL;
    CsGreenNode* close = NULL;
    CsGreenNode* brace;
    CsGreenNode* expression;
    if (missing_switch) {
        open = cs_green_missing_token(arena, K(OpenParenToken), NULL, NULL);
        expression = ops->missing_identifier(parser, false);
        close = cs_green_missing_token(arena, K(CloseParenToken), NULL, NULL);
        brace = cs_green_missing_token(arena, K(OpenBraceToken), NULL, NULL);
    } else {
        expression = tokens->expression(parser);
        if (expression->kind == K(ParenthesizedExpression)) {
            open = statement_field(expression, ops->open_paren_field);
            close = statement_field(expression, ops->close_paren_field);
            expression = statement_field(expression, ops->expression_field);
        } else if (expression->kind != K(TupleExpression)) {
            open = cs_green_missing_token(arena, K(OpenParenToken), NULL, NULL);
            expression = ops->missing_parens(parser, expression);
            close = cs_green_missing_token(arena, K(CloseParenToken), NULL, NULL);
        }
        brace = tokens->eat(parser, K(OpenBraceToken));
    }

    while (cs_statement_switch_section_start(parser, tokens)) {
        if (!cs_green_builder_add(sections, ops->section(parser))) return NULL;
    }
    CsGreenNode* list;
    if (!cs_green_builder_list(arena, sections, &list)) return NULL;
    CsGreenNode* end = tokens->eat(parser, K(CloseBraceToken));
    return cs_factory_make_SwitchStatement(attributes, keyword, open, expression, close, brace, list, end);
}

static CsGreenNode* switch_label(void* parser, const CsUsingParserOps* tokens, const CsSwitchParserOps* ops) {
    if (tokens->peek(parser, 0)->kind == K(DefaultKeyword)) {
        CsGreenNode* keyword = tokens->eat(parser, K(DefaultKeyword));
        return cs_factory_make_DefaultSwitchLabel(keyword, tokens->eat(parser, K(ColonToken)));
    }

    CsGreenNode* keyword = tokens->eat(parser, K(CaseKeyword));
    if (tokens->peek(parser, 0)->kind == K(ColonToken)) {
        CsGreenNode* value = ops->missing_identifier(parser, true);
        return cs_factory_make_CaseSwitchLabel(keyword, value, tokens->eat(parser, K(ColonToken)));
    }

    CsGreenNode* value = ops->case_value(parser);
    if (tokens->peek(parser, 0)->contextual_kind == K(WhenKeyword) &&
        cs_factory_kind_derives_from(value->kind, "ExpressionSyntax"))
        value = cs_factory_make_ConstantPattern(value);
    if (value->kind == K(DiscardPattern)) value = ops->discard_error(parser, value);
    if (cs_factory_kind_derives_from(value->kind, "PatternSyntax")) {
        CsGreenNode* when = ops->when_clause(parser);
        return cs_factory_make_CasePatternSwitchLabel(keyword, value, when, tokens->eat(parser, K(ColonToken)));
    }
    return cs_factory_make_CaseSwitchLabel(keyword, value, tokens->eat(parser, K(ColonToken)));
}

CsGreenNode* cs_statement_switch_section(void* parser, const CsUsingParserOps* tokens, const CsSwitchParserOps* ops,
                                          CsSyntaxArena* arena, CsSyntaxBuilder* labels, CsSyntaxBuilder* statements) {
    do {
        if (!cs_green_builder_add(labels, switch_label(parser, tokens, ops))) return NULL;
    } while (cs_statement_switch_section_start(parser, tokens));

    CsGreenNode** last = &((CsGreenNode**)labels->data)[labels->count - 1];
    ops->statements(parser, last, statements);

    CsGreenNode* label_list;
    CsGreenNode* statement_list;
    if (!cs_green_builder_list(arena, labels, &label_list) ||
        !cs_green_builder_list(arena, statements, &statement_list)) return NULL;
    return cs_factory_make_SwitchSection(label_list, statement_list);
}

void cs_statement_using_resource(void* parser, const CsUsingParserOps* tokens, const CsUsingResourceOps* ops,
                                  void* checkpoint, CsGreenNode** declaration, CsGreenNode** expression) {
    if (ops->await_expression(parser)) {
        *expression = tokens->expression(parser);
        return;
    }

    CsUsingScan scan = CS_USING_NOT_TYPE;
    if (!ops->query(parser)) {
        CsGreenNode* scoped = ops->scoped(parser);
        if (scoped) {
            *declaration = ops->declaration(parser, scoped);
            return;
        }
        scan = ops->scan(parser);
    }

    const CsSyntaxKind current = tokens->peek(parser, 0)->kind;
    bool is_declaration;
    bool maybe_conditional = false;
    if (scan == CS_USING_NULLABLE) {
        const CsSyntaxKind after_identifier = current == K(IdentifierToken) ? tokens->peek(parser, 1)->kind : K(None);
        maybe_conditional = after_identifier == K(EqualsToken);
        is_declaration = maybe_conditional || after_identifier == K(CommaToken) || after_identifier == K(CloseParenToken);
    } else {
        const bool type_without_member_access = scan == CS_USING_MUST_BE_TYPE && current != K(DotToken);
        const bool identifier_after_type = scan != CS_USING_NOT_TYPE && current == K(IdentifierToken);
        const bool initializer_or_type = scan == CS_USING_NON_GENERIC || tokens->peek(parser, 1)->kind == K(EqualsToken);
        is_declaration = type_without_member_access || (identifier_after_type && initializer_or_type);
    }

    ops->rewind(checkpoint);
    if (is_declaration) {
        *declaration = ops->declaration(parser, NULL);
        if (!maybe_conditional || tokens->peek(parser, 0)->kind != K(ColonToken)) return;

        // Reparse an apparent nullable declaration as a conditional expression.
        const CsGreenNode* type = statement_field(*declaration, ops->type_field);
        if (type->kind != K(NullableType) ||
            !cs_fact_is_name(statement_field(type, ops->element_type_field)->kind)) return;
        const CsGreenNode* variables = statement_field(*declaration, ops->variables_field);
        if (!variables || (variables->type == CS_GREEN_LIST &&
                           (variables->slot_count < 1 || variables->slot_count > 2))) return;

        ops->rewind(checkpoint);
        *declaration = NULL;
    }
    *expression = tokens->expression(parser);
}

CsGreenNode* cs_statement_using(void* parser, const CsUsingParserOps* tokens, CsGreenNode* attributes,
                                 CsGreenNode* await_token,
                                 void (*resource)(void*, CsGreenNode**, CsGreenNode**),
                                 CsGreenNode* (*embedded)(void*)) {
    CsGreenNode* keyword = tokens->eat(parser, K(UsingKeyword));
    CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
    CsGreenNode* declaration = NULL;
    CsGreenNode* expression = NULL;
    resource(parser, &declaration, &expression);
    CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
    CsGreenNode* body = embedded(parser);
    return cs_factory_make_UsingStatement(attributes, await_token, keyword, open, declaration, expression, close, body);
}

bool cs_statement_local_declaration(void* parser, const CsUsingParserOps* tokens, const CsLocalDeclarationOps* ops,
                                     CsSyntaxArena* arena, CsSyntaxBuilder* modifiers, CsSyntaxBuilder* variables,
                                     CsGreenNode* attributes, CsGreenNode** result) {
    CsGreenNode* await_token = NULL;
    CsGreenNode* using_token = NULL;
    if (ops->await_using(parser)) {
        await_token = tokens->eat_contextual(parser, K(AwaitKeyword));
        using_token = tokens->eat_any(parser);
    } else if (tokens->peek(parser, 0)->kind == K(UsingKeyword)) {
        using_token = tokens->eat_any(parser);
    }
    const bool allow_function = !using_token;
    ops->modifiers(parser, modifiers, !allow_function);

    // A local function treats scoped as a modifier. A variable declaration wraps its type.
    CsGreenNode* scoped = ops->scoped(parser);
    if (scoped && !cs_green_builder_add(modifiers, scoped)) return false;
    CsGreenNode* modifier_list;
    if (!cs_green_builder_list(arena, modifiers, &modifier_list)) return false;

    CsGreenNode* type = NULL;
    CsGreenNode* function = NULL;
    ops->declaration(parser, variables, allow_function, attributes, modifier_list, &type, &function);
    if (function) {
        *result = function;
        return true;
    }

    CsGreenNode** items = modifiers->data;
    // A leading accessibility modifier may belong to a member after a missing closing brace.
    if (allow_function && !attributes && modifiers->count && ops->accessibility(items[0]->contextual_kind)) {
        *result = NULL;
        return true;
    }

    if (scoped) {
        --modifiers->count;
        type = cs_factory_make_ScopedType(scoped, type);
    }
    if (!using_token) {
        for (size_t i = 0; i < modifiers->count; ++i)
            items[i] = ops->validate_modifier(parser, items[i]);
    }

    CsGreenNode* variable_list;
    if (!cs_green_builder_list(arena, modifiers, &modifier_list) ||
        !cs_green_builder_list(arena, variables, &variable_list)) return false;
    CsGreenNode* declaration = cs_factory_make_VariableDeclaration(type, variable_list);
    CsGreenNode* semicolon = tokens->eat(parser, K(SemicolonToken));
    *result = cs_factory_make_LocalDeclarationStatement(attributes, await_token, using_token, modifier_list,
                                                         declaration, semicolon);
    return *result != NULL;
}

CsGreenNode* cs_statement_local_declarators(void* parser, const CsLocalDeclaratorsOps* ops, void* context,
                                            bool allow_function, CsGreenNode* scoped, CsGreenNode* modifiers,
                                            CsGreenNode** function) {
    CsGreenNode* type = ops->type(parser, allow_function);
    if (scoped) type = cs_factory_make_ScopedType(scoped, type);
    ops->declarators(context, type, cs_green_list_any(modifiers, K(ConstKeyword)), function);
    if (allow_function && !*function && type->kind == K(PredefinedType) &&
        statement_field(type, ops->keyword_field)->kind == K(VoidKeyword))
        type = ops->void_error(parser, type);
    return type;
}

bool cs_statement_declaration_clause_end(CsSyntaxKind kind) {
    return kind == K(SemicolonToken) || kind == K(ColonToken);
}

static int statement_list_count(const CsGreenNode* list) {
    return !list ? 0 : list->type == CS_GREEN_LIST ? list->slot_count : 1;
}

static CsGreenNode* statement_list_item(CsGreenNode* list, int index) {
    return list->type == CS_GREEN_LIST ? list->slots[index] : list;
}

bool cs_statement_local_function(void* parser, const CsUsingParserOps* tokens, const CsLocalFunctionOps* ops,
                                  void* context, CsSyntaxArena* arena, CsSyntaxBuilder* bad_modifiers,
                                  CsGreenNode* attributes, CsGreenNode* modifiers, CsGreenNode* type,
                                  CsGreenNode* identifier, CsGreenNode** result) {
    // An apparent return type of await can also start an await expression.
    bool force_function = type->kind != K(IdentifierName) ||
        statement_field(type, ops->identifier_field)->contextual_kind != K(AwaitKeyword);
    const int modifier_count = statement_list_count(modifiers);
    for (int i = 0; i < modifier_count; ++i) {
        CsGreenNode* modifier = statement_list_item(modifiers, i);
        switch (modifier->contextual_kind) {
        case K(AsyncKeyword):
        case K(UnsafeKeyword):
            force_function = true;
            continue;
        case K(ReadOnlyKeyword):
        case K(VolatileKeyword):
        case K(StaticKeyword):
        case K(ExternKeyword):
            continue;
        default:
            modifier = ops->bad_modifier(parser, modifier);
            break;
        }
        if (!bad_modifiers->count && !cs_green_builder_add_range(bad_modifiers, modifiers, 0, modifier_count))
            return false;
        ((CsGreenNode**)bad_modifiers->data)[i] = modifier;
    }
    if (bad_modifiers->count && !cs_green_builder_list(arena, bad_modifiers, &modifiers)) return false;

    ops->enter_async_context(context, cs_green_list_any(modifiers, K(AsyncKeyword)));
    CsGreenNode* type_parameters = ops->type_parameters(parser);
    CsGreenNode* parameters = ops->parameters(parser);
    if (!force_function) {
        CsGreenNode* list = statement_field(parameters, ops->parameters_field);
        const int count = statement_list_count(list);
        for (int i = 0; i < count && !force_function; i += 2)
            force_function = !(statement_list_item(list, i)->flags & CS_GREEN_DIAGNOSTICS);
    }

    CsGreenNode* constraints = NULL;
    if (tokens->peek(parser, 0)->contextual_kind == K(WhereKeyword)) {
        constraints = ops->constraints(parser);
        force_function = true;
    }
    CsGreenNode* block = NULL;
    CsGreenNode* expression = NULL;
    CsGreenNode* semicolon = NULL;
    ops->body(parser, &block, &expression, &semicolon);
    if (!force_function && !block && !expression) {
        ops->rewind(context);
        *result = NULL;
        return true;
    }

    *result = cs_factory_make_LocalFunctionStatement(attributes, modifiers, type, identifier, type_parameters,
                                                      parameters, constraints, block, expression, semicolon);
    return *result != NULL;
}

bool cs_statement_declaration_modifier(CsSyntaxKind kind) {
    return kind == K(ConstKeyword) || kind == K(StaticKeyword) ||
           kind == K(ReadOnlyKeyword) || kind == K(VolatileKeyword);
}

bool cs_statement_access_modifier(CsSyntaxKind kind) {
    return kind == K(PublicKeyword) || kind == K(InternalKeyword) ||
           kind == K(ProtectedKeyword) || kind == K(PrivateKeyword);
}

bool cs_statement_function_modifier(CsSyntaxKind kind) {
    return kind == K(StaticKeyword) || kind == K(AsyncKeyword) ||
           kind == K(UnsafeKeyword) || kind == K(ExternKeyword) || cs_statement_access_modifier(kind);
}

bool cs_statement_local_start(void* parser, const CsUsingParserOps* tokens, const CsDeclarationLookaheadOps* ops,
                               bool script_level) {
    const CsGreenNode* current = tokens->peek(parser, 0);
    if (current->kind == K(RefKeyword) || cs_statement_declaration_modifier(current->kind)) return true;
    if (cs_fact_is_predefined_type(current->kind)) {
        const CsSyntaxKind next = tokens->peek(parser, 1)->kind;
        if (next != K(DotToken) && next != K(OpenParenToken)) return true;
    }
    if (current->kind == K(UsingKeyword) || cs_statement_await_using(parser, tokens) || ops->scoped(parser))
        return true;

    const CsSyntaxKind contextual = current->contextual_kind;
    if (cs_statement_function_modifier(contextual) &&
        (contextual != K(AsyncKeyword) || ops->contextual_modifier(parser))) return true;
    return ops->typed_identifier(parser, script_level);
}

bool cs_statement_using_local_start(void* parser, const CsUsingParserOps* tokens, const CsDeclarationLookaheadOps* ops) {
    if (tokens->peek(parser, 0)->kind != K(UsingKeyword)) return false;
    const CsSyntaxKind next = tokens->peek(parser, 1)->kind;
    if (next == K(RefKeyword) ||
        (cs_statement_declaration_modifier(next) && next != K(StaticKeyword)) ||
        cs_fact_is_predefined_type(next)) return true;

    tokens->eat_any(parser);
    if (ops->scoped(parser)) return true;
    // Static still needs a typed identifier because it can also start a using directive.
    if (next == K(StaticKeyword)) tokens->eat_any(parser);
    return ops->typed_identifier(parser, false);
}

CsTypedIdentifier cs_statement_typed_identifier(const CsGreenNode* next, bool current_identifier,
                                                bool current_var, bool next_identifier, bool allow_this) {
    if (!current_identifier) return CS_TYPED_UNKNOWN;
    switch (next->kind) {
    case K(DotToken):
    case K(AsteriskToken):
    case K(QuestionToken):
    case K(OpenBracketToken):
    case K(LessThanToken):
    case K(ColonColonToken):
        return CS_TYPED_UNKNOWN;
    case K(OpenParenToken):
        return current_var ? CS_TYPED_UNKNOWN : CS_TYPED_NO;
    case K(IdentifierToken):
        return next_identifier ? CS_TYPED_YES : CS_TYPED_NO;
    case K(ThisKeyword):
        return allow_this ? CS_TYPED_YES : CS_TYPED_NO;
    default:
        return CS_TYPED_NO;
    }
}

static bool declaration_after_split_member(void* parser, const CsUsingParserOps* tokens) {
    if (tokens->peek(parser, 0)->contextual_kind != K(IdentifierToken)) return true;
    const CsGreenNode* dot = tokens->peek(parser, 1);
    if (dot->kind != K(DotToken) || !cs_green_list_any(dot->trailing, K(EndOfLineTrivia)) ||
        tokens->peek(parser, 2)->kind != K(IdentifierToken) || tokens->peek(parser, 3)->kind != K(IdentifierToken))
        return true;

    // Require a declarator suffix before treating a newline after a dot as a declaration.
    const CsSyntaxKind suffix = tokens->peek(parser, 4)->kind;
    return suffix == K(SemicolonToken) || suffix == K(EqualsToken) || suffix == K(CommaToken) ||
           suffix == K(OpenParenToken) || suffix == K(LessThanToken);
}

bool cs_statement_typed_local(void* parser, const CsUsingParserOps* tokens, const CsTypedLookaheadOps* ops,
                               bool script_level) {
    const CsTypedIdentifier typed = ops->typed_identifier(parser);
    if (typed != CS_TYPED_UNKNOWN) return typed == CS_TYPED_YES;
    if (!declaration_after_split_member(parser, tokens)) return false;

    const CsTypeScan scan = ops->scan(parser);
    const CsSyntaxKind next = tokens->peek(parser, 0)->kind;
    if (scan == CS_SCAN_MUST_BE_TYPE && next != K(DotToken) && next != K(OpenParenToken)) return true;
    if (scan == CS_SCAN_NOT_TYPE) return false;
    if (next != K(IdentifierToken))
        return scan == CS_SCAN_GENERIC_OR_EXPRESSION &&
               (ops->statement_or_type(parser) || cs_statement_access_modifier(next));

    if (script_level) {
        if (scan == CS_SCAN_POINTER_OR_MULTIPLICATION) return false;
        if (scan == CS_SCAN_NULLABLE) return ops->nullable_declaration(parser, script_level);
    }
    return true;
}

CsGreenNode* cs_statement_fixed(void* parser, const CsUsingParserOps* tokens, CsGreenNode* attributes,
                                 CsGreenNode* (*declaration)(void*), CsGreenNode* (*embedded)(void*)) {
    CsGreenNode* keyword = tokens->eat(parser, K(FixedKeyword));
    CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
    CsGreenNode* variable = declaration(parser);
    CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
    CsGreenNode* body = embedded(parser);
    return cs_factory_make_FixedStatement(attributes, keyword, open, variable, close, body);
}

bool cs_statement_fixed_end(CsSyntaxKind kind) {
    return kind == K(CloseParenToken) || kind == K(OpenBraceToken) || kind == K(SemicolonToken);
}

CsGreenNode* cs_statement_embedded(void* parser, const CsUsingParserOps* tokens, CsGreenNode* (*statement)(void*)) {
    CsGreenNode* body = statement(parser);
    if (body) return body;
    return cs_factory_make_EmptyStatement(NULL, tokens->eat(parser, K(SemicolonToken)));
}

static bool nullable_field(void* parser, const CsUsingParserOps* tokens, const CsNullableDeclarationOps* ops) {
    if (tokens->peek(parser, 0)->kind != K(IdentifierToken)) return false;
    tokens->eat_any(parser);
    if (tokens->peek(parser, 0)->kind == K(EqualsToken)) ops->initializer(parser);
    const CsSyntaxKind end = tokens->peek(parser, 0)->kind;
    return end == K(CommaToken) || end == K(SemicolonToken);
}

static bool nullable_method(void* parser, const CsUsingParserOps* tokens, const CsNullableDeclarationOps* ops) {
    CsGreenNode* signature = ops->parameters(parser);
    const CsGreenNode* close = statement_field(signature, ops->close_paren_field);
    const bool complete = (close->flags & CS_GREEN_NOT_MISSING) != 0;
    if (complete) {
        const CsGreenNode* next = tokens->peek(parser, 0);
        if (next->kind == K(OpenBraceToken) || next->contextual_kind == K(WhereKeyword)) return true;
        if (next->kind == K(ColonToken)) return false;
    }

    CsGreenNode* parameters = statement_field(signature, ops->parameters_field);
    const int slots = statement_list_count(parameters);
    if (!slots) return false;
    const CsGreenNode* first = statement_list_item(parameters, 0);
    const CsGreenNode* modifiers = statement_field(first, ops->modifiers_field);
    if (statement_list_count(statement_field(first, ops->attributes_field)) ||
        cs_green_list_any(modifiers, K(ParamsKeyword))) return true;

    const CsGreenNode* type = statement_field(first, ops->type_field);
    const CsGreenNode* identifier = statement_field(first, ops->identifier_field);
    if (!type) return identifier->kind == K(ArgListKeyword);

    const bool named = (identifier->flags & CS_GREEN_NOT_MISSING) != 0;
    if (type->kind == K(NullableType)) {
        return statement_list_count(modifiers) ||
               (named && (slots == 1 ? complete :
                          (statement_list_item(parameters, 1)->flags & CS_GREEN_NOT_MISSING) != 0));
    }
    // A bare from is more likely the start of a query than a type name.
    if (type->kind == K(IdentifierName) &&
        statement_field(type, ops->identifier_field)->contextual_kind == K(FromKeyword)) return false;
    return named;
}

bool cs_statement_nullable_declaration(void* parser, const CsUsingParserOps* tokens,
                                        const CsNullableDeclarationOps* ops, bool script_level) {
    if (ops->field(parser, script_level)) return nullable_field(parser, tokens, ops);

    CsGreenNode* identifier = NULL;
    if (!ops->member_name(parser, &identifier)) return false;
    // An arrow can also start a lambda in the conditional expression's true branch.
    if (tokens->peek(parser, 0)->kind == K(OpenBraceToken)) return true;
    if (identifier && identifier->kind == K(ThisKeyword)) return false;
    return nullable_method(parser, tokens, ops);
}

static bool declaration_expression_end(CsTypeParseMode mode, CsSyntaxKind kind) {
    if (mode == CS_TYPE_FIRST_TUPLE_ELEMENT) return kind == K(CommaToken);
    if (mode == CS_TYPE_AFTER_TUPLE_COMMA) return kind == K(CommaToken) || kind == K(CloseParenToken);
    return true;
}

static bool declaration_expression_var(void* parser, const CsUsingParserOps* tokens) {
    if (!cs_fact_is_identifier_var(tokens->peek(parser, 0)->contextual_kind)) return false;
    switch (tokens->peek(parser, 1)->kind) {
    case K(DotToken):
    case K(ColonColonToken):
    case K(OpenBracketToken):
    case K(AsteriskToken):
    case K(QuestionToken):
    case K(LessThanToken):
        return false;
    default:
        return true;
    }
}

bool cs_statement_declaration_expression(void* parser, const CsUsingParserOps* tokens,
                                          const CsDeclarationExpressionOps* ops, void* checkpoint,
                                          CsTypeParseMode mode, bool permit_tuple, bool asynchronous, bool* scoped) {
    *scoped = false;
    const CsSyntaxKind contextual = tokens->peek(parser, 0)->contextual_kind;
    if (asynchronous && contextual == K(AwaitKeyword)) return false;

    CsGreenNode* last = NULL;
    if (contextual == K(ScopedKeyword)) {
        tokens->eat_any(parser);
        if (ops->scan(parser, CS_TYPE_NORMAL, &last) != CS_SCAN_NOT_TYPE &&
            tokens->peek(parser, 0)->kind == K(IdentifierToken) &&
            (mode == CS_TYPE_NORMAL || declaration_expression_end(mode, tokens->peek(parser, 1)->kind))) {
            *scoped = true;
            return true;
        }
        ops->rewind(checkpoint);
        last = NULL;
    }

    const bool var_type = declaration_expression_var(parser, tokens);
    if (ops->scan(parser, mode, &last) == CS_SCAN_NOT_TYPE) return false;
    if (!ops->designation(parser, permit_tuple && (var_type || cs_fact_is_predefined_type(last->kind)))) return false;
    return mode == CS_TYPE_NORMAL || declaration_expression_end(mode, tokens->peek(parser, 0)->kind);
}

bool cs_statement_foreach_variable(const CsGreenNode* variable, unsigned identifier_field) {
    switch (variable->kind) {
    case K(DeclarationExpression):
    case K(TupleExpression):
        return true;
    case K(IdentifierName):
        return statement_field(variable, identifier_field)->contextual_kind == K(UnderscoreToken);
    default:
        return false;
    }
}

bool cs_statement_anonymous_delegate(void* parser, const CsUsingParserOps* tokens, bool (*tuple_type)(void*)) {
    const CsSyntaxKind next = tokens->peek(parser, 1)->kind;
    if (next == K(OpenBraceToken)) return true;
    if (next != K(OpenParenToken)) return false;

    tokens->eat_any(parser);
    tokens->eat_any(parser);
    // A tuple return type followed by a name starts a delegate declaration.
    return !tuple_type(parser) || tokens->peek(parser, 0)->kind != K(IdentifierToken);
}

bool cs_statement_new_expression(void* parser, const CsUsingParserOps* tokens, const CsNewLookaheadOps* ops) {
    CsGreenNode* next = tokens->peek(parser, 1);
    if (next->kind == K(OpenBraceToken) || next->kind == K(OpenBracketToken)) return true;
    if (cs_fact_get_base_type_declaration_kind(next->kind) != K(None)) return false;

    const CsNewModifier modifier = ops->modifier(parser, next);
    if (modifier == CS_NEW_OTHER_MODIFIER) return false;

    CsGreenNode* after = tokens->peek(parser, 2);
    if (modifier == CS_NEW_PARTIAL &&
        (cs_fact_is_predefined_type(after->kind) || ops->type_modifier_or_keyword(after->kind))) return false;

    const CsTypedIdentifier typed = ops->typed_identifier(parser, next, after);
    if (typed != CS_TYPED_UNKNOWN) return typed == CS_TYPED_NO;
    return !ops->typed_member(parser);
}

bool cs_statement_probe_async_modifier(void* parser, const CsUsingParserOps* tokens, bool (*typed_name)(void*)) {
    do {
        tokens->eat_any(parser);
        const CsSyntaxKind kind = tokens->peek(parser, 0)->kind;
        if (cs_statement_declaration_modifier(kind) || cs_statement_function_modifier(kind) || typed_name(parser))
            return true;
    } while (cs_statement_function_modifier(tokens->peek(parser, 0)->contextual_kind));
    return false;
}

bool cs_statement_local_modifiers(void* parser, const CsUsingParserOps* tokens, const CsLocalModifierOps* ops,
                                   CsSyntaxBuilder* list, bool using_declaration) {
    for (;;) {
        const CsSyntaxKind kind = tokens->peek(parser, 0)->contextual_kind;
        if (!cs_statement_declaration_modifier(kind) && !cs_statement_function_modifier(kind)) return true;

        CsGreenNode* modifier;
        if (kind == K(AsyncKeyword)) {
            // In async async(), one async may be the type and the other the name.
            if (!ops->async_modifier(parser)) return true;
            modifier = tokens->eat_contextual(parser, kind);
        } else {
            modifier = tokens->eat_any(parser);
        }
        if (using_declaration || kind == K(ReadOnlyKeyword) || kind == K(VolatileKeyword))
            modifier = ops->modifier_error(parser, modifier, using_declaration);
        if (!cs_green_builder_add(list, modifier)) return false;
    }
}

bool cs_statement_collection_prefix(void* parser, const CsUsingParserOps* tokens, const CsStatementAttributeOps* ops) {
    ops->collection(parser);
    bool bracket_arguments = false;
    while (tokens->peek(parser, 0)->kind == K(OpenBracketToken)) {
        ops->bracket_arguments(parser);
        bracket_arguments = true;
    }

    const CsGreenNode* next = tokens->peek(parser, 0);
    switch (next->kind) {
    case K(DotToken):
    case K(QuestionToken):
    case K(ExclamationToken):
    case K(PlusPlusToken):
    case K(MinusMinusToken):
    case K(MinusGreaterThanToken):
        return true;
    default:
        break;
    }
    if (ops->operator_suffix(next->kind)) return true;
    if ((next->contextual_kind == K(SwitchKeyword) || next->contextual_kind == K(WithKeyword)) &&
        tokens->peek(parser, 1)->kind == K(OpenBraceToken)) return true;

    // A tuple return type followed by a name can still start an attributed local function.
    return bracket_arguments && next->kind == K(OpenParenToken) && !ops->typed_function(parser);
}

bool cs_statement_scoped_modifier(void* parser, const CsUsingParserOps* tokens, bool pointer_parameter,
                                  bool (*parameter_modifier)(void*), bool (*scan_type)(void*)) {
    tokens->eat_contextual(parser, K(ScopedKeyword));
    if (parameter_modifier(parser)) return true;
    if (!scan_type(parser)) return false;

    const CsSyntaxKind after_type = tokens->peek(parser, 0)->kind;
    if (pointer_parameter) return after_type == K(CommaToken) || after_type == K(GreaterThanToken);
    return after_type == K(IdentifierToken);
}

CsGreenNode* cs_statement_designation(void* parser, const CsUsingParserOps* tokens) {
    if (tokens->peek(parser, 0)->contextual_kind == K(UnderscoreToken))
        return cs_factory_make_DiscardDesignation(tokens->eat_contextual(parser, K(UnderscoreToken)));
    return cs_factory_make_SingleVariableDesignation(tokens->eat(parser, K(IdentifierToken)));
}

CsGreenNode* cs_statement_tuple_designation(void* parser, const CsUsingParserOps* tokens, CsSyntaxArena* arena,
                                             CsSyntaxBuilder* list, bool pattern,
                                             CsGreenNode* (*designation)(void*, bool)) {
    CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
    if (!pattern) {
        if (!cs_green_builder_add(list, designation(parser, false)) ||
            !cs_green_builder_add(list, tokens->eat(parser, K(CommaToken)))) return NULL;
    }
    if (!pattern || tokens->peek(parser, 0)->kind != K(CloseParenToken)) {
        for (;;) {
            if (!cs_green_builder_add(list, designation(parser, pattern))) return NULL;
            CsGreenNode* comma = tokens->try_eat(parser, K(CommaToken));
            if (!comma) break;
            if (!cs_green_builder_add(list, comma)) return NULL;
        }
    }
    CsGreenNode* entries;
    if (!cs_green_builder_list(arena, list, &entries)) return NULL;
    CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
    return cs_factory_make_ParenthesizedVariableDesignation(open, entries, close);
}

CsGreenNode* cs_statement_when(void* parser, const CsUsingParserOps* tokens, int precedence,
                                CsGreenNode* (*expression)(void*, int)) {
    if (tokens->peek(parser, 0)->contextual_kind != K(WhenKeyword)) return NULL;
    CsGreenNode* keyword = tokens->eat_contextual(parser, K(WhenKeyword));
    return cs_factory_make_WhenClause(keyword, expression(parser, precedence));
}

CsGreenNode* cs_statement_rest(void* parser, const CsUsingParserOps* tokens, const CsStatementRestOps* ops,
                                void* context, bool script_level) {
    if (!ops->local_start(context, script_level)) return ops->expression(context, false);
    if (script_level) return NULL;

    const bool begins_with_await = tokens->peek(parser, 0)->contextual_kind == K(AwaitKeyword);
    CsGreenNode* result = ops->local(context);
    if (!result) {
        ops->rewind(context);
        return NULL;
    }
    // Retry malformed declarations that start with await as expressions in an async context.
    if ((result->flags & CS_GREEN_DIAGNOSTICS) && begins_with_await && !ops->asynchronous(context)) {
        ops->rewind(context);
        return ops->expression(context, true);
    }
    return result;
}

CsGreenNode* cs_statement_recover_parenthesized(void* parser, const CsUsingParserOps* tokens,
                                                CsGreenNode* expression, void* checkpoint,
                                                bool (*complete)(CsGreenNode*),
                                                CsGreenNode* (*unexpected)(void*, CsGreenNode*),
                                                void (*rewind)(void*)) {
    CsGreenNode* next = tokens->expression(parser);
    // Keep a second expression in (a b) as skipped syntax unless an arrow suggests a lambda.
    if (tokens->peek(parser, 0)->kind == K(CloseParenToken) &&
        tokens->peek(parser, 1)->kind != K(EqualsGreaterThanToken) && complete(next))
        return tokens->skip_trailing(parser, expression, unexpected(parser, next));

    rewind(checkpoint);
    return expression;
}

CsGreenNode* cs_statement_entry(void* parser, CsGreenNode* (*statement)(void*), CsGreenNode* (*expression)(void*)) {
    CsGreenNode* result = statement(parser);
    return result ? result : expression(parser);
}

CsGreenNode* cs_statement_missing(CsSyntaxArena* arena) {
    return cs_factory_make_EmptyStatement(NULL, cs_green_missing_token(arena, K(SemicolonToken), NULL, NULL));
}

CsGreenNode* cs_statement_checked(void* parser, const CsUsingParserOps* tokens, CsGreenNode* attributes,
                                   CsGreenNode* (*block)(void*), CsGreenNode* (*expression)(void*, CsGreenNode*)) {
    if (tokens->peek(parser, 1)->kind == K(OpenParenToken)) return expression(parser, attributes);
    return cs_statement_keyword_block(parser, tokens, attributes, block, false);
}

CsGreenNode* cs_statement_variable_declaration(CsSyntaxArena* arena, CsGreenNode* type, CsSyntaxBuilder* variables) {
    CsGreenNode* list;
    if (!cs_green_builder_list(arena, variables, &list)) return NULL;
    return cs_factory_make_VariableDeclaration(type, list);
}

#undef K
