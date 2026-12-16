// C# syntax parser. Based on Roslyn (MIT, .NET Foundation and Contributors).
#include "csharp_parser_internal.h"

static CsGreenNode *lang_parse_statement_parse_possibly_attributed_statement(void *data) {
    return cs_lang_parse_possibly_attributed_statement(((CsParser *)data));
}

static CsGreenNode *lang_parse_statement_parse_expression_statement(void *data) {
    return cs_lang_parse_expression_statement(((CsParser *)data), NULL);
}

static CsGreenNode *lang_parse_statement_cs_statement_entry(CsParser *self) {
    return cs_statement_entry(self, lang_parse_statement_parse_possibly_attributed_statement,
                              lang_parse_statement_parse_expression_statement);
}

static CsGreenNode *lang_parse_statement_cs_statement_missing(CsParser *unused0) {
    (void)unused0;
    return cs_statement_missing(cs_syntax_current_arena());
}

CsGreenNode *cs_lang_parse_statement(CsParser *self) {
    return cs_lang_parse_with_stack_guard(self, lang_parse_statement_cs_statement_entry,
                                          lang_parse_statement_cs_statement_missing);
}

CsGreenNode *cs_lang_parse_possibly_attributed_statement(CsParser *self) {
    return cs_lang_parse_statement_core(self, cs_lang_parse_statement_attribute_declarations(self), false);
}

static void lang_parse_statement_attribute_declarations_collection(void *data) {
    cs_lang_parse_collection_expression(((CsParser *)data));
}

static void lang_parse_statement_attribute_declarations_bracket_arguments(void *data) {
    cs_lang_parse_bracketed_argument_list(((CsParser *)data));
}

static bool lang_parse_statement_attribute_declarations_operator_suffix(CsSyntaxKind kind) {
    const CsSyntaxKind syntaxKind = kind;
    return cs_lang_is_expected_binary_operator(syntaxKind) || cs_lang_is_expected_assignment_operator(syntaxKind);
}

static bool lang_parse_statement_attribute_declarations_typed_function(void *data) {
    CsParser *p = ((CsParser *)data);
    CsGreenNode *type = cs_lang_parse_return_type(p);
    return !cs_lang_contains_error_diagnostic(type) && cs_lang_is_true_identifier(p);
}

CsGreenNode *cs_lang_parse_statement_attribute_declarations(CsParser *self) {
    if (cs_base_current_token(self)->kind != CS_SYNTAX_KIND_OpenBracketToken) return NULL;
    static const CsStatementAttributeOps ops = {
        lang_parse_statement_attribute_declarations_collection,
        lang_parse_statement_attribute_declarations_bracket_arguments,
        lang_parse_statement_attribute_declarations_operator_suffix,
        lang_parse_statement_attribute_declarations_typed_function,
    };
    CsDisposableResetPoint checkpoint = cs_checkpoint(self, false);
    const bool collection = cs_statement_collection_prefix(self, cs_lang_using_parser_ops(), &ops);
    cs_checkpoint_reset(&checkpoint);
    {
        CsGreenNode *return_value = collection ? NULL : cs_lang_parse_attribute_declarations(self, true);
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

typedef struct {
    CsParser *parser;
    CsGreenNode *attributes;
    bool global;
    CsResetPoint *checkpoint;
} LangParseStatementCoreContext;

static CsGreenNode *lang_parse_statement_core_parse_fixed_statement(void *data, CsStatementProduction production) {
    LangParseStatementCoreContext *c = ((LangParseStatementCoreContext *)data);
    CsParser *p = c->parser;
    CsGreenNode *attrs = c->attributes;
    switch (production) {
        case CS_STMT_FIXED: return cs_lang_parse_fixed_statement(p, attrs);
        case CS_STMT_BREAK: return cs_lang_parse_break_statement(p, attrs);
        case CS_STMT_CONTINUE: return cs_lang_parse_continue_statement(p, attrs);
        case CS_STMT_TRY: return cs_lang_parse_try_statement(p, attrs);
        case CS_STMT_CHECKED: return cs_lang_parse_checked_statement(p, attrs);
        case CS_STMT_DO: return cs_lang_parse_do_statement(p, attrs);
        case CS_STMT_FOR: return cs_lang_parse_for_or_for_each_statement(p, attrs);
        case CS_STMT_FOREACH: return cs_lang_parse_for_each_statement(p, attrs, NULL);
        case CS_STMT_GOTO: return cs_lang_parse_goto_statement(p, attrs);
        case CS_STMT_IF: return cs_lang_parse_if_statement(p, attrs);
        case CS_STMT_ELSE: return cs_lang_parse_misplaced_else(p, attrs);
        case CS_STMT_LOCK: return cs_lang_parse_lock_statement(p, attrs);
        case CS_STMT_RETURN: return cs_lang_parse_return_statement(p, attrs);
        case CS_STMT_SWITCH: return cs_lang_parse_switch_statement(p, attrs);
        case CS_STMT_THROW: return cs_lang_parse_throw_statement(p, attrs);
        case CS_STMT_UNSAFE: return cs_lang_try_parse_statement_starting_with_unsafe(p, attrs);
        case CS_STMT_USING: return cs_lang_parse_statement_starting_with_using(p, attrs);
        case CS_STMT_WHILE: return cs_lang_parse_while_statement(p, attrs);
        case CS_STMT_BLOCK: return cs_lang_parse_block(p, attrs);
        case CS_STMT_IDENTIFIER: return cs_lang_try_parse_statement_starting_with_identifier(p, attrs, c->global);
        case CS_STMT_REST: return cs_lang_parse_statement_core_rest(p, attrs, c->global, c->checkpoint);
    }
    return NULL;
}

CsGreenNode *cs_lang_parse_statement_core(CsParser *self, CsGreenNode *attributes, bool isGlobal) {
    {
        CsGreenNode *reused = cs_lang_try_reuse_statement(self, attributes, isGlobal);
        if (reused) {
            return reused;
        }
    }
    CsResetPoint resetPointBeforeStatement = cs_lang_get_reset_point(self);
    self->_recursionDepth++;
    if (!cs_check_depth(self)) return cs_missing_token(CS_SYNTAX_KIND_IdentifierToken);
    LangParseStatementCoreContext context = {self, attributes, isGlobal, &resetPointBeforeStatement};
    {
        CsGreenNode *return_value = cs_statement_dispatch(self, cs_lang_using_parser_ops(), attributes, &context,
                                                          lang_parse_statement_core_parse_fixed_statement);
        self->_recursionDepth--;
        cs_lang_release(self, &resetPointBeforeStatement);
        return return_value;
    }
}

CsGreenNode *cs_lang_try_reuse_statement(CsParser *self, CsGreenNode *attributes, bool isGlobal) {
    (void)self;
    (void)isGlobal;
    (void)attributes;
    // Incremental reuse only (IsIncrementalAndFactoryContextMatches is always false).
    return NULL;
}

typedef struct {
    CsParser *parser;
    CsGreenNode *attributes;
    CsResetPoint *checkpoint;
} LangParseStatementCoreRestContext;

static bool lang_parse_statement_core_rest_local_start(void *data, bool scriptLevel) {
    return cs_lang_is_possible_local_declaration_statement(((LangParseStatementCoreRestContext *)data)->parser,
                                                           scriptLevel);
}

static CsGreenNode *lang_parse_statement_core_rest_local(void *data) {
    LangParseStatementCoreRestContext c = (*((LangParseStatementCoreRestContext *)data));
    return cs_lang_parse_local_declaration_statement(c.parser, c.attributes);
}

static CsGreenNode *lang_parse_statement_core_rest_expression(void *data, bool forceAsync) {
    LangParseStatementCoreRestContext c = (*((LangParseStatementCoreRestContext *)data));
    if (!forceAsync) return cs_lang_parse_expression_statement(c.parser, c.attributes);
    CsParserSyntaxContextResetter restore = cs_context_save(c.parser, true, -1, -1, -1);
    {
        CsGreenNode *return_value = cs_lang_parse_expression_statement(c.parser, c.attributes);
        cs_context_restore(&restore);
        return return_value;
    }
}

static bool lang_parse_statement_core_rest_asynchronous(void *data) {
    return cs_lang_is_in_async(((LangParseStatementCoreRestContext *)data)->parser);
}

static void lang_parse_statement_core_rest_rewind(void *data) {
    LangParseStatementCoreRestContext c = (*((LangParseStatementCoreRestContext *)data));
    cs_lang_reset(c.parser, c.checkpoint);
}

CsGreenNode *cs_lang_parse_statement_core_rest(CsParser *self, CsGreenNode *attributes, bool isGlobal,
                                               CsResetPoint *resetPointBeforeStatement) {
    LangParseStatementCoreRestContext context = {self, attributes, resetPointBeforeStatement};
    static const CsStatementRestOps ops = {
        lang_parse_statement_core_rest_local_start, lang_parse_statement_core_rest_local,
        lang_parse_statement_core_rest_expression,  lang_parse_statement_core_rest_asynchronous,
        lang_parse_statement_core_rest_rewind,
    };
    return cs_statement_rest(self, cs_lang_using_parser_ops(), &ops, &context, isGlobal && cs_base_is_script(self));
}

typedef struct {
    CsParser *parser;
    CsGreenNode *attributes;
    bool global;
} LangTryParseStatementStartingWithIdentifierContext;

static bool lang_try_parse_statement_starting_with_identifier_identifier(void *data) {
    return cs_lang_is_true_identifier(((LangTryParseStatementStartingWithIdentifierContext *)data)->parser);
}

static bool lang_try_parse_statement_starting_with_identifier_await_expression(void *data) {
    return cs_lang_is_possible_await_expression_statement(
        ((LangTryParseStatementStartingWithIdentifierContext *)data)->parser);
}

static bool lang_try_parse_statement_starting_with_identifier_query(void *data) {
    LangTryParseStatementStartingWithIdentifierContext *c =
        ((LangTryParseStatementStartingWithIdentifierContext *)data);
    return cs_lang_is_query_expression(c->parser, true, c->global && cs_base_is_script(c->parser));
}

static CsGreenNode *lang_try_parse_statement_starting_with_identifier_parse(void *data, CsContextStatement production,
                                                                            CsGreenNode *awaitToken) {
    LangTryParseStatementStartingWithIdentifierContext *c =
        ((LangTryParseStatementStartingWithIdentifierContext *)data);
    CsParser *p = c->parser;
    switch (production) {
        case CS_CONTEXT_FOREACH: return cs_lang_parse_for_each_statement(p, c->attributes, awaitToken);
        case CS_CONTEXT_USING: return cs_lang_parse_using_statement(p, c->attributes, awaitToken);
        case CS_CONTEXT_LABEL: return cs_lang_parse_labeled_statement(p, c->attributes);
        case CS_CONTEXT_YIELD: return cs_lang_parse_yield_statement(p, c->attributes);
        case CS_CONTEXT_EXPRESSION: return cs_lang_parse_expression_statement(p, c->attributes);
        case CS_CONTEXT_QUERY:
            return cs_lang_parse_expression_statement_expression(p, c->attributes,
                                                                 cs_lang_parse_query_expression(p, ((CsPrecedence)0)));
    }
    return NULL;
}

CsGreenNode *cs_lang_try_parse_statement_starting_with_identifier(CsParser *self, CsGreenNode *attributes,
                                                                  bool isGlobal) {
    LangTryParseStatementStartingWithIdentifierContext context = {self, attributes, isGlobal};
    static const CsContextStatementOps ops = {
        lang_try_parse_statement_starting_with_identifier_identifier,
        lang_try_parse_statement_starting_with_identifier_await_expression,
        lang_try_parse_statement_starting_with_identifier_query,
        lang_try_parse_statement_starting_with_identifier_parse,
    };
    return cs_statement_contextual(self, cs_lang_using_parser_ops(), &ops, &context);
}

CsGreenNode *cs_lang_parse_statement_starting_with_using(CsParser *self, CsGreenNode *attributes) {
    return cs_statement_using_block(self, cs_lang_using_parser_ops())
               ? cs_lang_parse_using_statement(self, attributes, NULL)
               : cs_lang_parse_local_declaration_statement(self, attributes);
}

CsGreenNode *cs_lang_try_parse_statement_starting_with_unsafe(CsParser *self, CsGreenNode *attributes) {
    return cs_lang_is_possible_unsafe_statement(self) ? cs_lang_parse_unsafe_statement(self, attributes) : NULL;
}

bool cs_lang_is_possible_await_using(CsParser *self) {
    return cs_statement_await_using(self, cs_lang_using_parser_ops());
}

static bool lang_is_possible_labeled_statement_is_true_identifier(void *data) {
    return cs_lang_is_true_identifier(((CsParser *)data));
}

bool cs_lang_is_possible_labeled_statement(CsParser *self) {
    return cs_statement_label(self, cs_lang_using_parser_ops(), lang_is_possible_labeled_statement_is_true_identifier,
                              self);
}

bool cs_lang_is_possible_unsafe_statement(CsParser *self) {
    return cs_statement_unsafe(self, cs_lang_using_parser_ops());
}

bool cs_lang_is_possible_yield_statement(CsParser *self) {
    return cs_statement_yield(self, cs_lang_using_parser_ops());
}

static bool lang_declaration_lookahead_ops_scoped(void *data) {
    return cs_lang_is_definite_scoped_modifier(((CsParser *)data), false, false);
}

static bool lang_declaration_lookahead_ops_contextual_modifier(void *data) {
    return cs_lang_should_contextual_keyword_be_treated_as_modifier(((CsParser *)data), true);
}

static bool lang_declaration_lookahead_ops_typed_identifier(void *data, bool scriptLevel) {
    return cs_lang_is_possible_first_typed_identifier_in_local_declaration_statement(((CsParser *)data), scriptLevel);
}

const CsDeclarationLookaheadOps *cs_lang_declaration_lookahead_ops(void) {
    static const CsDeclarationLookaheadOps ops = {
        lang_declaration_lookahead_ops_scoped,
        lang_declaration_lookahead_ops_contextual_modifier,
        lang_declaration_lookahead_ops_typed_identifier,
    };
    return &ops;
}

bool cs_lang_is_possible_local_declaration_statement(CsParser *self, bool isGlobalScriptLevel) {
    return cs_statement_local_start(self, cs_lang_using_parser_ops(), cs_lang_declaration_lookahead_ops(),
                                    isGlobalScriptLevel);
}

static CsTypedIdentifier
lang_is_possible_first_typed_identifier_in_local_declaration_statement_typed_identifier(void *data) {
    CsParser *p = ((CsParser *)data);
    const int result =
        cs_lang_is_possible_typed_identifier_start(p, cs_base_current_token(p), cs_base_peek_token(p, 1), false);
    return result >= 0 ? (result ? CS_TYPED_YES : CS_TYPED_NO) : CS_TYPED_UNKNOWN;
}

static CsTypeScan lang_is_possible_first_typed_identifier_in_local_declaration_statement_scan(void *data) {
    return ((CsTypeScan)cs_lang_scan_type(((CsParser *)data), false));
}

static bool lang_is_possible_first_typed_identifier_in_local_declaration_statement_statement_or_type(void *data) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_is_definite_statement(p) || cs_lang_is_type_declaration_start(p);
}

static bool
lang_is_possible_first_typed_identifier_in_local_declaration_statement_nullable_declaration(void *data,
                                                                                            bool scriptLevel) {
    return cs_lang_is_possible_declaration_statement_following_nullable_type(((CsParser *)data), scriptLevel);
}

bool cs_lang_is_possible_first_typed_identifier_in_local_declaration_statement(CsParser *self,
                                                                               bool isGlobalScriptLevel) {
    static const CsTypedLookaheadOps ops = {
        lang_is_possible_first_typed_identifier_in_local_declaration_statement_typed_identifier,
        lang_is_possible_first_typed_identifier_in_local_declaration_statement_scan,
        lang_is_possible_first_typed_identifier_in_local_declaration_statement_statement_or_type,
        lang_is_possible_first_typed_identifier_in_local_declaration_statement_nullable_declaration,
    };
    CsDisposableResetPoint reset = cs_checkpoint(self, true);
    {
        bool return_value = cs_statement_typed_local(self, cs_lang_using_parser_ops(), &ops, isGlobalScriptLevel);
        cs_checkpoint_free(&reset);
        return return_value;
    }
}

bool cs_lang_is_possible_top_level_using_local_declaration_statement(CsParser *self) {
    CsDisposableResetPoint reset = cs_checkpoint(self, true);
    {
        bool return_value =
            cs_statement_using_local_start(self, cs_lang_using_parser_ops(), cs_lang_declaration_lookahead_ops());
        cs_checkpoint_free(&reset);
        return return_value;
    }
}

static bool lang_is_possible_declaration_statement_following_nullable_type_field(void *data, bool scriptLevel) {
    return cs_lang_is_field_declaration(((CsParser *)data), false, scriptLevel);
}

static void lang_is_possible_declaration_statement_following_nullable_type_initializer(void *data) {
    CsParser *p = ((CsParser *)data);
    const CsTerminatorState saved = p->_termState;
    p->_termState |= CS_TERMINATOR_STATE_IsEndOfFieldDeclaration;
    cs_base_eat_token(p);
    cs_lang_parse_variable_initializer(p);

    p->_termState = saved;
}

static bool lang_is_possible_declaration_statement_following_nullable_type_member_name(void *data,
                                                                                       CsGreenNode **identifier) {
    CsGreenNode *qualifier = NULL;
    CsGreenNode *typeParameters = NULL;
    cs_lang_parse_member_name(((CsParser *)data), &qualifier, identifier, &typeParameters, false);
    return qualifier || (*identifier) || typeParameters;
}

static CsGreenNode *lang_is_possible_declaration_statement_following_nullable_type_parameters(void *data) {
    CsParser *p = ((CsParser *)data);
    const CsTerminatorState saved = p->_termState;
    p->_termState |= CS_TERMINATOR_STATE_IsEndOfMethodSignature;
    {
        CsGreenNode *return_value = cs_lang_parse_parenthesized_parameter_list(p, false);
        p->_termState = saved;
        return return_value;
    }
}

bool cs_lang_is_possible_declaration_statement_following_nullable_type(CsParser *self, bool isGlobalScriptLevel) {
    static const CsNullableDeclarationOps ops = {
        lang_is_possible_declaration_statement_following_nullable_type_field,
        lang_is_possible_declaration_statement_following_nullable_type_initializer,
        lang_is_possible_declaration_statement_following_nullable_type_member_name,
        lang_is_possible_declaration_statement_following_nullable_type_parameters,
        ((unsigned)CS_FIELD_Parameters),
        ((unsigned)CS_FIELD_CloseParenToken),
        ((unsigned)CS_FIELD_Modifiers),
        ((unsigned)CS_FIELD_Type),
        ((unsigned)CS_FIELD_Identifier),
        ((unsigned)CS_FIELD_AttributeLists),
    };
    return cs_statement_nullable_declaration(self, cs_lang_using_parser_ops(), &ops, isGlobalScriptLevel);
}

static bool lang_is_anonymous_delegate_expression_scan_tuple_type(void *data) {
    CsGreenNode *last = NULL;
    return cs_lang_scan_tuple_type(((CsParser *)data), &last) == CS_SCAN_TYPE_FLAGS_TupleType;
}

bool cs_lang_is_anonymous_delegate_expression(CsParser *self) {
    CsDisposableResetPoint checkpoint = cs_checkpoint(self, true);
    {
        bool return_value = cs_statement_anonymous_delegate(self, cs_lang_using_parser_ops(),
                                                            lang_is_anonymous_delegate_expression_scan_tuple_type);
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

static CsNewModifier lang_is_possible_new_expression_modifier(void *data, CsGreenNode *token) {
    (void)data;
    const CsDeclarationModifiers modifier = cs_lang_get_modifier_excluding_scoped(token);
    if (modifier == CS_DECLARATION_MODIFIERS_Partial) return CS_NEW_PARTIAL;
    return modifier == CS_DECLARATION_MODIFIERS_None ? CS_NEW_NO_MODIFIER : CS_NEW_OTHER_MODIFIER;
}

static bool lang_is_possible_new_expression_type_modifier_or_keyword(CsSyntaxKind kind) {
    return cs_lang_is_type_modifier_or_type_keyword(kind);
}

static CsTypedIdentifier lang_is_possible_new_expression_typed_identifier(void *data, CsGreenNode *current,
                                                                          CsGreenNode *next) {
    const int typed = cs_lang_is_possible_typed_identifier_start(((CsParser *)data), current, next, true);
    return typed >= 0 ? (typed ? CS_TYPED_YES : CS_TYPED_NO) : CS_TYPED_UNKNOWN;
}

static bool lang_is_possible_new_expression_typed_member(void *data) {
    CsParser *p = ((CsParser *)data);
    CsDisposableResetPoint checkpoint = cs_checkpoint(p, true);
    cs_base_eat_token(p);
    const CsScanTypeFlags type = cs_lang_scan_type(p, false);
    {
        bool return_value = cs_lang_is_possible_member_name(p) && type != CS_SCAN_TYPE_FLAGS_NotType;
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

bool cs_lang_is_possible_new_expression(CsParser *self) {
    static const CsNewLookaheadOps ops = {
        lang_is_possible_new_expression_modifier,
        lang_is_possible_new_expression_type_modifier_or_keyword,
        lang_is_possible_new_expression_typed_identifier,
        lang_is_possible_new_expression_typed_member,
    };
    return cs_statement_new_expression(self, cs_lang_using_parser_ops(), &ops);
}

int cs_lang_is_possible_typed_identifier_start(CsParser *self, CsGreenNode *current, CsGreenNode *next,
                                               bool allowThisKeyword) {
    const bool currentIdentifier = cs_lang_is_true_identifier_token(self, current);
    const bool nextIdentifier = currentIdentifier && next->kind == CS_SYNTAX_KIND_IdentifierToken &&
                                cs_lang_is_true_identifier_token(self, next);
    const CsTypedIdentifier result = cs_statement_typed_identifier(
        next, currentIdentifier, cs_fact_is_identifier_var(current->contextual_kind), nextIdentifier, allowThisKeyword);
    if (result == CS_TYPED_UNKNOWN) return -1;
    return result == CS_TYPED_YES;
}

CsGreenNode *cs_lang_parse_possibly_attributed_block(CsParser *self) {
    return cs_lang_parse_block(self, cs_lang_parse_attribute_declarations(self, false));
}

CsGreenNode *cs_lang_parse_method_or_accessor_body_block(CsParser *self, CsGreenNode *attributes, bool isAccessorBody) {
    return cs_lang_parse_block_core(self, attributes, true, isAccessorBody);
}

CsGreenNode *cs_lang_parse_block(CsParser *self, CsGreenNode *attributes) {
    return cs_lang_parse_block_core(self, attributes, false, false);
}

static CsGreenNode *lang_parse_block_core_missing_accessor_brace(void *data) {
    return cs_base_add_error(((CsParser *)data), cs_missing_token(CS_SYNTAX_KIND_OpenBraceToken),
                             CS_ERROR_ERR_SemiOrLBraceOrArrowExpected);
}

static void lang_parse_block_core_statements(void *data, CsGreenNode **open, CsSyntaxBuilder *list) {
    cs_lang_parse_statements(((CsParser *)data), open, list, false);
}

CsGreenNode *cs_lang_parse_block_core(CsParser *self, CsGreenNode *attributes, bool methodBody, bool accessorBody) {
    static const CsBlockParserOps ops = {
        lang_parse_block_core_missing_accessor_brace,
        lang_parse_block_core_statements,
    };
    CsSyntaxBuilder *statements = cs_list_acquire(&self->_pool);
    CsGreenNode *block = cs_statement_block(self, cs_lang_using_parser_ops(), &ops, cs_syntax_current_arena(),
                                            statements, attributes, methodBody, accessorBody);
    if (!block) abort();
    {
        CsGreenNode *return_value = block;
        cs_syntax_pool_release(&self->_pool, statements);
        return return_value;
    }
}

static bool lang_parse_statements_switch_section(void *data) {
    return cs_lang_is_possible_switch_section(((CsParser *)data));
}

static bool lang_parse_statements_progress(void *data, int *previous) {
    return cs_base_is_making_progress(((CsParser *)data), previous, true);
}

static bool lang_parse_statements_possible(void *data) {
    return cs_lang_is_possible_statement(((CsParser *)data));
}

static CsGreenNode *lang_parse_statements_statement(void *data) {
    return cs_lang_parse_possibly_attributed_statement(((CsParser *)data));
}

static bool lang_parse_statements_skip(void *data, CsSyntaxBuilder *list, CsGreenNode **trivia) {
    return cs_lang_skip_bad_statement_list_tokens(((CsParser *)data), list, CS_SYNTAX_KIND_CloseBraceToken, trivia) ==
           CS_POST_SKIP_ACTION_Abort;
}

void cs_lang_parse_statements(CsParser *self, CsGreenNode **previousNode, CsSyntaxBuilder *statements,
                              bool stopOnSwitchSections) {
    const CsTerminatorState saved = self->_termState;
    self->_termState |= CS_TERMINATOR_STATE_IsPossibleStatementStartOrStop;
    if (stopOnSwitchSections) self->_termState |= CS_TERMINATOR_STATE_IsSwitchSectionStart;
    static const CsStatementListOps ops = {
        lang_parse_statements_switch_section, lang_parse_statements_progress, lang_parse_statements_possible,
        lang_parse_statements_statement,      lang_parse_statements_skip,
    };
    if (!cs_statement_list(self, cs_lang_using_parser_ops(), &ops, previousNode, statements, stopOnSwitchSections))
        abort();

    self->_termState = saved;
}

bool cs_lang_is_possible_statement_start_or_stop(CsParser *self) {
    return cs_base_current_token(self)->kind == CS_SYNTAX_KIND_SemicolonToken || cs_lang_is_possible_statement(self);
}

static bool lang_skip_bad_statement_list_tokens_is_possible_statement(CsParser *p) {
    return !cs_lang_is_possible_statement(p);
}

static bool lang_skip_bad_statement_list_tokens_current_token(CsParser *p, CsSyntaxKind unused1) {
    (void)unused1;
    return cs_base_current_token(p)->kind == CS_SYNTAX_KIND_CloseBraceToken;
}

CsPostSkipAction cs_lang_skip_bad_statement_list_tokens(CsParser *self, CsSyntaxBuilder *statements,
                                                        CsSyntaxKind expected, CsGreenNode **trailingTrivia) {
    return cs_lang_skip_bad_list_tokens_with_expected_kind_helper(
        self, statements, lang_skip_bad_statement_list_tokens_is_possible_statement,
        lang_skip_bad_statement_list_tokens_current_token, expected, CS_SYNTAX_KIND_None, trailingTrivia);
}

bool cs_lang_is_definite_statement(CsParser *self) {
    return cs_statement_definite(cs_base_current_token(self)->kind);
}

static bool lang_is_possible_statement_is_true_identifier(void *data) {
    return cs_lang_is_true_identifier(((CsParser *)data));
}

static bool lang_is_possible_statement_is_possible_expression(void *data) {
    return cs_lang_is_possible_expression(((CsParser *)data));
}

bool cs_lang_is_possible_statement(CsParser *self) {
    return cs_statement_possible(self, cs_lang_using_parser_ops(), lang_is_possible_statement_is_true_identifier,
                                 lang_is_possible_statement_is_possible_expression);
}

static CsGreenNode *lang_parse_fixed_statement_parse_parenthesized_variable_declaration(void *data) {
    CsParser *p = ((CsParser *)data);
    const CsTerminatorState saved = p->_termState;
    p->_termState |= CS_TERMINATOR_STATE_IsEndOfFixedStatement;
    {
        CsGreenNode *return_value = cs_lang_parse_parenthesized_variable_declaration(p, CS_VARIABLE_FLAGS_None, NULL);
        p->_termState = saved;
        return return_value;
    }
}

static CsGreenNode *lang_parse_fixed_statement_parse_embedded_statement(void *data) {
    return cs_lang_parse_embedded_statement(((CsParser *)data));
}

CsGreenNode *cs_lang_parse_fixed_statement(CsParser *self, CsGreenNode *attributes) {
    return cs_statement_fixed(self, cs_lang_using_parser_ops(), attributes,
                              lang_parse_fixed_statement_parse_parenthesized_variable_declaration,
                              lang_parse_fixed_statement_parse_embedded_statement);
}

bool cs_lang_is_end_of_fixed_statement(CsParser *self) {
    return cs_statement_fixed_end(cs_base_current_token(self)->kind);
}

static CsGreenNode *lang_parse_embedded_statement_parse_possibly_attributed_statement(void *data) {
    return cs_lang_parse_possibly_attributed_statement(((CsParser *)data));
}

CsGreenNode *cs_lang_parse_embedded_statement(CsParser *self) {
    return cs_statement_embedded(self, cs_lang_using_parser_ops(),
                                 lang_parse_embedded_statement_parse_possibly_attributed_statement);
}

static CsGreenNode *lang_parse_jump_statement_ref_expression(void *data) {
    return cs_lang_parse_possible_ref_expression(((CsParser *)data));
}

static CsGreenNode *lang_parse_jump_statement_empty_yield(void *data, CsGreenNode *token) {
    return cs_base_add_error(((CsParser *)data), token, CS_ERROR_ERR_EmptyYield);
}

static CsGreenNode *lang_parse_jump_statement_statement(void *data) {
    return cs_lang_parse_possibly_attributed_statement(((CsParser *)data));
}

CsGreenNode *cs_lang_parse_jump_statement(CsParser *self, CsGreenNode *attributes, CsSyntaxKind keyword) {
    static const CsJumpStatementOps ops = {
        lang_parse_jump_statement_ref_expression,
        lang_parse_jump_statement_empty_yield,
        lang_parse_jump_statement_statement,
    };
    return cs_statement_jump(self, cs_lang_using_parser_ops(), &ops, attributes, keyword);
}

CsGreenNode *cs_lang_parse_break_statement(CsParser *self, CsGreenNode *attributes) {
    return cs_lang_parse_jump_statement(self, attributes, CS_SYNTAX_KIND_BreakKeyword);
}

CsGreenNode *cs_lang_parse_continue_statement(CsParser *self, CsGreenNode *attributes) {
    return cs_lang_parse_jump_statement(self, attributes, CS_SYNTAX_KIND_ContinueKeyword);
}

static CsGreenNode *lang_parse_try_statement_block(void *data) {
    return cs_lang_parse_possibly_attributed_block(((CsParser *)data));
}

static bool lang_parse_try_statement_identifier(void *data) {
    return cs_lang_is_true_identifier(((CsParser *)data));
}

static CsGreenNode *lang_parse_try_statement_filter_expression(void *data) {
    return cs_lang_parse_expression_for_parenthesized_construct(((CsParser *)data));
}

static CsGreenNode *lang_parse_try_statement_missing_handler(void *data, CsGreenNode *block) {
    return cs_base_add_error_to_last_token(((CsParser *)data), block, CS_ERROR_ERR_ExpectedEndTry);
}

static uint32_t lang_parse_try_statement_enter(void *data, CsTryTerminator state) {
    CsParser *p = ((CsParser *)data);
    const CsTerminatorState saved = p->_termState;
    switch (state) {
        case CS_TRY_BLOCK: p->_termState |= CS_TERMINATOR_STATE_IsEndOfTryBlock; break;
        case CS_CATCH_DECLARATION: p->_termState |= CS_TERMINATOR_STATE_IsEndOfCatchClause; break;
        case CS_CATCH_FILTER: p->_termState |= CS_TERMINATOR_STATE_IsEndOfFilterClause; break;
        case CS_CATCH_BLOCK: p->_termState |= CS_TERMINATOR_STATE_IsEndOfCatchBlock; break;
    }
    return ((uint32_t)saved);
}

static void lang_parse_try_statement_restore(void *data, uint32_t state) {
    ((CsParser *)data)->_termState = ((CsTerminatorState)state);
}

CsGreenNode *cs_lang_parse_try_statement(CsParser *self, CsGreenNode *attributes) {
    static const CsTryParserOps ops = {
        lang_parse_try_statement_block,
        lang_parse_try_statement_identifier,
        lang_parse_try_statement_filter_expression,
        cs_lang_contains_error_diagnostic,
        lang_parse_try_statement_missing_handler,
        lang_parse_try_statement_enter,
        lang_parse_try_statement_restore,
    };
    CsSyntaxBuilder *catches = cs_list_acquire(&self->_pool);
    const CsTerminatorState saved = self->_termState;
    CsGreenNode *node =
        cs_statement_try(self, cs_lang_using_parser_ops(), &ops, cs_syntax_current_arena(), catches, attributes);
    if (!node) abort();
    {
        CsGreenNode *return_value = node;
        self->_termState = saved;
        cs_syntax_pool_release(&self->_pool, catches);
        return return_value;
    }
}

bool cs_lang_is_end_of_try_block(CsParser *self) {
    return cs_statement_try_end(cs_base_current_token(self)->kind, false);
}

bool cs_lang_is_end_of_catch_clause(CsParser *self) {
    return cs_statement_try_end(cs_base_current_token(self)->kind, true);
}

bool cs_lang_is_end_of_filter_clause(CsParser *self) {
    return cs_statement_try_end(cs_base_current_token(self)->kind, true);
}

bool cs_lang_is_end_of_catch_block(CsParser *self) {
    return cs_statement_try_end(cs_base_current_token(self)->kind, false);
}

static CsGreenNode *lang_parse_checked_statement_parse_possibly_attributed_block(void *data) {
    return cs_lang_parse_possibly_attributed_block(((CsParser *)data));
}

static CsGreenNode *lang_parse_checked_statement_parse_expression_statement(void *data, CsGreenNode *attrs) {
    return cs_lang_parse_expression_statement(((CsParser *)data), attrs);
}

CsGreenNode *cs_lang_parse_checked_statement(CsParser *self, CsGreenNode *attributes) {
    return cs_statement_checked(self, cs_lang_using_parser_ops(), attributes,
                                lang_parse_checked_statement_parse_possibly_attributed_block,
                                lang_parse_checked_statement_parse_expression_statement);
}

static CsGreenNode *lang_loop_parser_ops_embedded(void *data) {
    return cs_lang_parse_embedded_statement(((CsParser *)data));
}

static CsGreenNode *lang_loop_parser_ops_condition(void *data, bool doWhile) {
    CsParser *p = ((CsParser *)data);
    const CsTerminatorState saved = p->_termState;
    if (doWhile) p->_termState |= CS_TERMINATOR_STATE_IsEndOfDoWhileExpression;
    {
        CsGreenNode *return_value = cs_lang_parse_expression_for_parenthesized_construct(p);
        p->_termState = saved;
        return return_value;
    }
}

static CsGreenNode *lang_loop_parser_ops_foreach_keyword(void *data, CsGreenNode *incorrect) {
    CsParser *p = ((CsParser *)data);
    incorrect = cs_base_add_error_args(p, incorrect, CS_ERROR_ERR_SyntaxError,
                                       (CsErrorArgs){.items = {cs_kind_text(CS_SYNTAX_KIND_ForEachKeyword)}, .len = 1});
    return cs_lang_convert_to_missing_with_trailing_trivia(p, incorrect, CS_SYNTAX_KIND_ForEachKeyword);
}

static CsGreenNode *lang_loop_parser_ops_foreach_variable(void *data) {
    return cs_lang_parse_expression_or_declaration(((CsParser *)data), CS_PARSE_TYPE_MODE_Normal, true);
}

static CsGreenNode *lang_loop_parser_ops_in_keyword(void *data, CsGreenNode *variable) {
    CsParser *p = ((CsParser *)data);
    CsGreenNode *token = cs_base_eat_token_error(p, CS_SYNTAX_KIND_InKeyword, CS_ERROR_ERR_InExpected, true);
    return cs_lang_is_valid_foreach_variable(variable) ? token
                                                       : cs_base_add_error(p, token, CS_ERROR_ERR_BadForeachDecl);
}

const CsLoopParserOps *cs_lang_loop_parser_ops(void) {
    static const CsLoopParserOps ops = {
        lang_loop_parser_ops_embedded,         lang_loop_parser_ops_condition,  lang_loop_parser_ops_foreach_keyword,
        lang_loop_parser_ops_foreach_variable, lang_loop_parser_ops_in_keyword, ((unsigned)CS_FIELD_Type),
        ((unsigned)CS_FIELD_Designation),      ((unsigned)CS_FIELD_Identifier), ((unsigned)CS_FIELD_UnderscoreToken),
    };
    return &ops;
}

CsGreenNode *cs_lang_parse_do_statement(CsParser *self, CsGreenNode *attributes) {
    return cs_statement_while(self, cs_lang_using_parser_ops(), cs_lang_loop_parser_ops(), attributes, true);
}

bool cs_lang_is_end_of_do_while_expression(CsParser *self) {
    return cs_base_current_token(self)->kind == CS_SYNTAX_KIND_CloseParenToken ||
           cs_base_current_token(self)->kind == CS_SYNTAX_KIND_SemicolonToken;
}

static bool lang_parse_for_or_for_each_statement_scan_type(void *data) {
    return cs_lang_scan_type(((CsParser *)data), false) != CS_SCAN_TYPE_FLAGS_NotType;
}

CsGreenNode *cs_lang_parse_for_or_for_each_statement(CsParser *self, CsGreenNode *attributes) {
    CsDisposableResetPoint reset = cs_checkpoint(self, false);
    const bool foreach = cs_statement_for_looks_like_foreach(self, cs_lang_using_parser_ops(),
                                                             lang_parse_for_or_for_each_statement_scan_type);
    cs_checkpoint_reset(&reset);
    {
        CsGreenNode *return_value = foreach ? cs_lang_parse_for_each_statement(self, attributes, NULL)
                                            : cs_lang_parse_for_statement(self, attributes);
        cs_checkpoint_free(&reset);
        return return_value;
    }
}

static bool lang_parse_for_statement_scan_type(void *data) {
    return cs_lang_scan_type(((CsParser *)data), false) != CS_SCAN_TYPE_FLAGS_NotType;
}

static bool lang_parse_for_statement_identifier(void *data) {
    return cs_lang_is_true_identifier(((CsParser *)data));
}

static bool lang_parse_for_statement_query(void *data) {
    return cs_lang_is_query_expression(((CsParser *)data), true, false);
}

static void lang_parse_for_statement_rewind(void *data) {
    cs_checkpoint_reset(((CsDisposableResetPoint *)data));
}

static CsGreenNode *lang_parse_for_statement_declaration(void *data) {
    CsParser *p = ((CsParser *)data);
    CsGreenNode *scoped = cs_lang_parse_possible_scoped_keyword(p, false, false);
    return cs_lang_parse_parenthesized_variable_declaration(p, CS_VARIABLE_FLAGS_ForStatement, scoped);
}

static bool lang_parse_for_statement_current_token_2(CsParser *q) {
    return cs_base_current_token(q)->kind != CS_SYNTAX_KIND_CommaToken && !cs_lang_is_possible_expression(q);
}

static bool lang_parse_for_statement_current_token_3(CsParser *q, CsSyntaxKind closer) {
    return cs_base_current_token(q)->kind == closer || cs_base_current_token(q)->kind == CS_SYNTAX_KIND_SemicolonToken;
}

static CsPostSkipAction lang_parse_for_statement_current_token(CsParser *self, CsGreenNode **opener,
                                                               CsSyntaxBuilder *list, CsSyntaxKind expected,
                                                               CsSyntaxKind close) {
    const CsSyntaxKind kind = cs_base_current_token(self)->kind;
    if (kind == CS_SYNTAX_KIND_CloseParenToken || kind == CS_SYNTAX_KIND_SemicolonToken)
        return CS_POST_SKIP_ACTION_Abort;
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
        self, opener, list, lang_parse_for_statement_current_token_2, lang_parse_for_statement_current_token_3,
        expected, close);
}

static bool lang_parse_for_statement_is_possible_expression(CsParser *q) {
    return cs_lang_is_possible_expression(q);
}

static CsGreenNode *lang_parse_for_statement_parse_expression_core(CsParser *q) {
    return cs_lang_parse_expression_core(q);
}

static CsGreenNode *lang_parse_for_statement_expressions(void *data, CsGreenNode **start, bool allowSemicolon) {
    CsParser *p = ((CsParser *)data);
    const CsSkipBadTokensFn skip = lang_parse_for_statement_current_token;
    return cs_lang_parse_comma_separated_syntax_list(
        p, start, CS_SYNTAX_KIND_CloseParenToken, lang_parse_for_statement_is_possible_expression,
        lang_parse_for_statement_parse_expression_core, skip, false, false, allowSemicolon);
}

static CsGreenNode *lang_parse_for_statement_eat_as_semicolon(void *data) {
    return cs_base_eat_token_as_kind(((CsParser *)data), CS_SYNTAX_KIND_SemicolonToken);
}

static CsGreenNode *lang_parse_for_statement_skip_separator(void *data) {
    return cs_base_eat_token_even_with_incorrect_kind(((CsParser *)data), CS_SYNTAX_KIND_CloseParenToken);
}

static CsGreenNode *lang_parse_for_statement_leading_skipped(void *data, CsGreenNode *node, CsGreenNode *skipped) {
    return cs_base_add_leading_skipped_syntax(((CsParser *)data), node, skipped);
}

static CsGreenNode *lang_parse_for_statement_embedded(void *data) {
    return cs_lang_parse_embedded_statement(((CsParser *)data));
}

static const CsForParserOps for_ops = {
    lang_parse_for_statement_scan_type,
    lang_parse_for_statement_identifier,
    lang_parse_for_statement_query,
    lang_parse_for_statement_rewind,
    lang_parse_for_statement_declaration,
    lang_parse_for_statement_expressions,
    lang_parse_for_statement_eat_as_semicolon,
    lang_parse_for_statement_skip_separator,
    lang_parse_for_statement_leading_skipped,
    lang_parse_for_statement_embedded,
};
static bool lang_parse_for_statement_cs_statement_for_declaration(void *data) {
    CsParser *p = ((CsParser *)data);
    CsDisposableResetPoint checkpoint = cs_checkpoint(p, false);
    {
        bool return_value = cs_statement_for_declaration(p, cs_lang_using_parser_ops(), &for_ops, &checkpoint);
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_for_statement(CsParser *self, CsGreenNode *attributes) {

    CsSyntaxBuilder *skipped = cs_list_acquire(&self->_pool);
    const CsTerminatorState saved = self->_termState;
    self->_termState |= CS_TERMINATOR_STATE_IsEndOfForStatementArgument;
    CsGreenNode *statement = cs_statement_for(self, cs_lang_using_parser_ops(), &for_ops,
                                              lang_parse_for_statement_cs_statement_for_declaration,
                                              cs_syntax_current_arena(), skipped, attributes);
    if (!statement) abort();
    {
        CsGreenNode *return_value = statement;
        self->_termState = saved;
        cs_syntax_pool_release(&self->_pool, skipped);
        return return_value;
    }
}

bool cs_lang_is_end_of_for_statement_argument(CsParser *self) {
    CsSyntaxKind k = cs_base_current_token(self)->kind;
    return k == CS_SYNTAX_KIND_SemicolonToken || k == CS_SYNTAX_KIND_CloseParenToken ||
           k == CS_SYNTAX_KIND_OpenBraceToken;
}

CsGreenNode *cs_lang_parse_for_each_statement(CsParser *self, CsGreenNode *attributes, CsGreenNode *awaitTokenOpt) {
    CsGreenNode *statement = cs_statement_foreach(self, cs_lang_using_parser_ops(), cs_lang_loop_parser_ops(),
                                                  cs_syntax_current_arena(), attributes, awaitTokenOpt);
    if (!statement) abort();
    return statement;
}

CsGreenNode *cs_lang_parse_expression_or_declaration(CsParser *self, CsParseTypeMode mode,
                                                     bool permitTupleDesignation) {
    bool isScoped = false;
    return cs_lang_is_possible_declaration_expression(self, mode, permitTupleDesignation, &isScoped)
               ? cs_lang_parse_declaration_expression(self, mode, isScoped)
               : cs_lang_parse_sub_expression(self, CS_PRECEDENCE_Expression);
}

static CsTypeScan lang_is_possible_declaration_expression_scan(void *data, CsTypeParseMode mode, CsGreenNode **last) {
    return ((CsTypeScan)cs_lang_scan_type_mode(((CsParser *)data), ((CsParseTypeMode)mode), last));
}

static bool lang_is_possible_declaration_expression_designation(void *data, bool tuple) {
    return cs_lang_scan_designation(((CsParser *)data), tuple);
}

static void lang_is_possible_declaration_expression_rewind(void *checkpoint) {
    cs_checkpoint_reset(((CsDisposableResetPoint *)checkpoint));
}

bool cs_lang_is_possible_declaration_expression(CsParser *self, CsParseTypeMode mode, bool permitTupleDesignation,
                                                bool *isScoped) {
    static const CsDeclarationExpressionOps ops = {
        lang_is_possible_declaration_expression_scan,
        lang_is_possible_declaration_expression_designation,
        lang_is_possible_declaration_expression_rewind,
    };
    CsDisposableResetPoint checkpoint = cs_checkpoint(self, true);
    {
        bool return_value = cs_statement_declaration_expression(self, cs_lang_using_parser_ops(), &ops, &checkpoint,
                                                                ((CsTypeParseMode)mode), permitTupleDesignation,
                                                                cs_lang_is_in_async(self), isScoped);
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

bool cs_lang_is_valid_foreach_variable(CsGreenNode *variable) {
    return cs_statement_foreach_variable(variable, ((unsigned)CS_FIELD_Identifier));
}

CsGreenNode *cs_lang_parse_goto_statement(CsParser *self, CsGreenNode *attributes) {
    return cs_lang_parse_jump_statement(self, attributes, CS_SYNTAX_KIND_GotoKeyword);
}

CsGreenNode *cs_lang_parse_expression_for_parenthesized_construct(CsParser *self) {
    return cs_lang_parse_errant_expression_when_no_close_paren_token(self, cs_lang_parse_expression_core(self));
}

static bool lang_parse_errant_expression_when_no_close_paren_token_is_missing(CsGreenNode *next) {
    return !((((CsGreenNode *)cs_green_terminal(next, true, false))->flags & CS_GREEN_NOT_MISSING) == 0);
}

static CsGreenNode *lang_parse_errant_expression_when_no_close_paren_token_add_error_to_first_token(void *data,
                                                                                                    CsGreenNode *next) {
    return cs_base_add_error_to_first_token(
        ((CsParser *)data), next, CS_ERROR_ERR_UnexpectedToken,
        (CsErrorArgs){.items = {((CsGreenNode *)cs_green_terminal(next, false, false))->text}, .len = 1});
}

static void lang_parse_errant_expression_when_no_close_paren_token_reset(void *data) {
    cs_checkpoint_reset(((CsDisposableResetPoint *)data));
}

CsGreenNode *cs_lang_parse_errant_expression_when_no_close_paren_token(CsParser *self, CsGreenNode *expression) {
    if (cs_base_current_token(self)->kind == CS_SYNTAX_KIND_CloseParenToken) return expression;
    CsDisposableResetPoint checkpoint = cs_checkpoint(self, false);
    {
        CsGreenNode *return_value = cs_statement_recover_parenthesized(
            self, cs_lang_using_parser_ops(), expression, &checkpoint,
            lang_parse_errant_expression_when_no_close_paren_token_is_missing,
            lang_parse_errant_expression_when_no_close_paren_token_add_error_to_first_token,
            lang_parse_errant_expression_when_no_close_paren_token_reset);
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

static CsGreenNode *lang_condition_statement_ops_parenthesized_expression(void *data) {
    return cs_lang_parse_expression_for_parenthesized_construct(((CsParser *)data));
}

static CsGreenNode *lang_condition_statement_ops_embedded_statement(void *data) {
    return cs_lang_parse_embedded_statement(((CsParser *)data));
}

static CsGreenNode *lang_condition_statement_ops_missing_if(void *data) {
    return cs_base_eat_token_error(((CsParser *)data), CS_SYNTAX_KIND_IfKeyword, CS_ERROR_ERR_ElseCannotStartStatement,
                                   true);
}

static CsGreenNode *lang_condition_statement_ops_expression_statement(void *data) {
    return cs_lang_parse_expression_statement(((CsParser *)data), NULL);
}

const CsConditionStatementOps *cs_lang_condition_statement_ops(void) {
    static const CsConditionStatementOps ops = {
        lang_condition_statement_ops_parenthesized_expression,
        lang_condition_statement_ops_embedded_statement,
        lang_condition_statement_ops_missing_if,
        lang_condition_statement_ops_expression_statement,
    };
    return &ops;
}

CsGreenNode *cs_lang_parse_if_statement(CsParser *self, CsGreenNode *attributes) {
    CsSyntaxBuilder stack = {0};
    CsGreenNode *statement =
        cs_statement_if(self, cs_lang_using_parser_ops(), cs_lang_condition_statement_ops(), attributes, &stack);
    if (!statement) abort();
    {
        CsGreenNode *return_value = statement;
        free(stack.data);
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_misplaced_else(CsParser *self, CsGreenNode *attributes) {
    return cs_statement_misplaced_else(self, cs_lang_using_parser_ops(), cs_lang_condition_statement_ops(), attributes);
}

CsGreenNode *cs_lang_parse_lock_statement(CsParser *self, CsGreenNode *attributes) {
    return cs_statement_lock(self, cs_lang_using_parser_ops(), cs_lang_condition_statement_ops(), attributes);
}

CsGreenNode *cs_lang_parse_return_statement(CsParser *self, CsGreenNode *attributes) {
    return cs_lang_parse_jump_statement(self, attributes, CS_SYNTAX_KIND_ReturnKeyword);
}

CsGreenNode *cs_lang_parse_yield_statement(CsParser *self, CsGreenNode *attributes) {
    return cs_lang_parse_jump_statement(self, attributes, CS_SYNTAX_KIND_YieldKeyword);
}

static CsGreenNode *lang_switch_parser_ops_missing_identifier(void *data, bool constantExpected) {
    CsParser *p = ((CsParser *)data);
    return constantExpected ? cs_lang_parse_identifier_name(p, CS_ERROR_ERR_ConstantExpected)
                            : cs_lang_create_missing_identifier_name(p);
}

static CsGreenNode *lang_switch_parser_ops_missing_parens(void *data, CsGreenNode *expression) {
    return cs_base_add_error(((CsParser *)data), expression, CS_ERROR_ERR_SwitchGoverningExpressionRequiresParens);
}

static CsGreenNode *lang_switch_parser_ops_section(void *data) {
    return cs_lang_parse_switch_section(((CsParser *)data));
}

static CsGreenNode *lang_switch_parser_ops_case_value(void *data) {
    return cs_lang_parse_expression_or_pattern_for_switch_statement(((CsParser *)data));
}

static CsGreenNode *lang_switch_parser_ops_discard_error(void *data, CsGreenNode *pattern) {
    return cs_base_add_error(((CsParser *)data), pattern, CS_ERROR_ERR_DiscardPatternInSwitchStatement);
}

static CsGreenNode *lang_switch_parser_ops_when_clause(void *data) {
    return cs_lang_parse_when_clause(((CsParser *)data), CS_PRECEDENCE_Expression);
}

static void lang_switch_parser_ops_statements(void *data, CsGreenNode **previous, CsSyntaxBuilder *list) {
    cs_lang_parse_statements(((CsParser *)data), previous, list, true);
}

const CsSwitchParserOps *cs_lang_switch_parser_ops(void) {
    static const CsSwitchParserOps ops = {
        lang_switch_parser_ops_missing_identifier,
        lang_switch_parser_ops_missing_parens,
        lang_switch_parser_ops_section,
        lang_switch_parser_ops_case_value,
        lang_switch_parser_ops_discard_error,
        lang_switch_parser_ops_when_clause,
        lang_switch_parser_ops_statements,
        ((unsigned)CS_FIELD_OpenParenToken),
        ((unsigned)CS_FIELD_Expression),
        ((unsigned)CS_FIELD_CloseParenToken),
    };
    return &ops;
}

CsGreenNode *cs_lang_parse_switch_statement(CsParser *self, CsGreenNode *attributes) {
    CsSyntaxBuilder *sections = cs_list_acquire(&self->_pool);
    CsGreenNode *result = cs_statement_switch(self, cs_lang_using_parser_ops(), cs_lang_switch_parser_ops(),
                                              cs_syntax_current_arena(), sections, attributes);
    if (!result) abort();
    {
        CsGreenNode *return_value = result;
        cs_syntax_pool_release(&self->_pool, sections);
        return return_value;
    }
}

bool cs_lang_is_possible_switch_section(CsParser *self) {
    return cs_statement_switch_section_start(self, cs_lang_using_parser_ops());
}

CsGreenNode *cs_lang_parse_switch_section(CsParser *self) {
    CsSyntaxBuilder *labels = cs_list_acquire(&self->_pool);
    CsSyntaxBuilder *statements = cs_list_acquire(&self->_pool);
    CsGreenNode *result = cs_statement_switch_section(self, cs_lang_using_parser_ops(), cs_lang_switch_parser_ops(),
                                                      cs_syntax_current_arena(), labels, statements);
    if (!result) abort();
    {
        CsGreenNode *return_value = result;
        cs_syntax_pool_release(&self->_pool, statements);

        cs_syntax_pool_release(&self->_pool, labels);
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_throw_statement(CsParser *self, CsGreenNode *attributes) {
    return cs_lang_parse_jump_statement(self, attributes, CS_SYNTAX_KIND_ThrowKeyword);
}

static CsGreenNode *lang_parse_unsafe_statement_parse_possibly_attributed_block(void *data) {
    return cs_lang_parse_possibly_attributed_block(((CsParser *)data));
}

CsGreenNode *cs_lang_parse_unsafe_statement(CsParser *self, CsGreenNode *attributes) {
    return cs_statement_keyword_block(self, cs_lang_using_parser_ops(), attributes,
                                      lang_parse_unsafe_statement_parse_possibly_attributed_block, true);
}

static bool lang_parse_using_statement_await_expression(void *data) {
    return cs_lang_is_await_expression(((CsParser *)data));
}

static bool lang_parse_using_statement_query(void *data) {
    return cs_lang_is_query_expression(((CsParser *)data), true, false);
}

static CsGreenNode *lang_parse_using_statement_scoped(void *data) {
    return cs_lang_parse_possible_scoped_keyword(((CsParser *)data), false, false);
}

static CsUsingScan lang_parse_using_statement_scan(void *data) {
    switch (cs_lang_scan_type(((CsParser *)data), false)) {
        case CS_SCAN_TYPE_FLAGS_NotType: return CS_USING_NOT_TYPE;
        case CS_SCAN_TYPE_FLAGS_MustBeType: return CS_USING_MUST_BE_TYPE;
        case CS_SCAN_TYPE_FLAGS_NonGenericTypeOrExpression: return CS_USING_NON_GENERIC;
        case CS_SCAN_TYPE_FLAGS_NullableType: return CS_USING_NULLABLE;
        default: return CS_USING_OTHER_TYPE;
    }
}

static void lang_parse_using_statement_rewind(void *checkpoint) {
    cs_checkpoint_reset(((CsDisposableResetPoint *)checkpoint));
}

static CsGreenNode *lang_parse_using_statement_declaration(void *data, CsGreenNode *scoped) {
    return cs_lang_parse_parenthesized_variable_declaration(((CsParser *)data), CS_VARIABLE_FLAGS_None, scoped);
}

static const CsUsingResourceOps using_ops = {
    lang_parse_using_statement_await_expression,
    lang_parse_using_statement_query,
    lang_parse_using_statement_scoped,
    lang_parse_using_statement_scan,
    lang_parse_using_statement_rewind,
    lang_parse_using_statement_declaration,
    ((unsigned)CS_FIELD_Type),
    ((unsigned)CS_FIELD_ElementType),
    ((unsigned)CS_FIELD_Variables),
};
static void lang_parse_using_statement_cs_statement_using_resource(void *data, CsGreenNode **declaration,
                                                                   CsGreenNode **expression) {
    CsDisposableResetPoint checkpoint = cs_checkpoint(((CsParser *)data), false);
    cs_statement_using_resource(data, cs_lang_using_parser_ops(), &using_ops, &checkpoint, declaration, expression);
    cs_checkpoint_free(&checkpoint);
}

static CsGreenNode *lang_parse_using_statement_parse_embedded_statement(void *data) {
    return cs_lang_parse_embedded_statement(((CsParser *)data));
}

CsGreenNode *cs_lang_parse_using_statement(CsParser *self, CsGreenNode *attributes, CsGreenNode *awaitTokenOpt) {

    return cs_statement_using(self, cs_lang_using_parser_ops(), attributes, awaitTokenOpt,
                              lang_parse_using_statement_cs_statement_using_resource,
                              lang_parse_using_statement_parse_embedded_statement);
}

CsGreenNode *cs_lang_parse_while_statement(CsParser *self, CsGreenNode *attributes) {
    return cs_statement_while(self, cs_lang_using_parser_ops(), cs_lang_loop_parser_ops(), attributes, false);
}

CsGreenNode *cs_lang_parse_labeled_statement(CsParser *self, CsGreenNode *attributes) {
    return cs_lang_parse_jump_statement(self, attributes, CS_SYNTAX_KIND_IdentifierToken);
}

static bool lang_parse_local_declaration_statement_await_using(void *data) {
    return cs_lang_is_possible_await_using(((CsParser *)data));
}

static void lang_parse_local_declaration_statement_modifiers(void *data, CsSyntaxBuilder *list, bool usingDeclaration) {
    cs_lang_parse_local_declaration_statement_modifiers(((CsParser *)data), list, usingDeclaration);
}

static CsGreenNode *lang_parse_local_declaration_statement_scoped(void *data) {
    return cs_lang_parse_possible_scoped_keyword(((CsParser *)data), false, false);
}

static void lang_parse_local_declaration_statement_declaration(void *data, CsSyntaxBuilder *variables,
                                                               bool allowFunction, CsGreenNode *attrs,
                                                               CsGreenNode *modifiers, CsGreenNode **type,
                                                               CsGreenNode **function) {
    cs_lang_parse_local_declaration(((CsParser *)data), variables, allowFunction, false, attrs, modifiers, NULL,
                                    CS_VARIABLE_FLAGS_None, type, function);
}

static bool lang_parse_local_declaration_statement_accessibility(CsSyntaxKind kind) {
    return cs_lang_is_accessibility_modifier(kind);
}

static CsGreenNode *lang_parse_local_declaration_statement_validate_modifier(void *data, CsGreenNode *modifier) {
    if (!cs_lang_is_additional_local_function_modifier(modifier->contextual_kind)) return modifier;
    return cs_base_add_error_args(((CsParser *)data), modifier, CS_ERROR_ERR_BadMemberFlag,
                                  (CsErrorArgs){.items = {modifier->text}, .len = 1});
}

CsGreenNode *cs_lang_parse_local_declaration_statement(CsParser *self, CsGreenNode *attributes) {
    static const CsLocalDeclarationOps ops = {
        lang_parse_local_declaration_statement_await_using,   lang_parse_local_declaration_statement_modifiers,
        lang_parse_local_declaration_statement_scoped,        lang_parse_local_declaration_statement_declaration,
        lang_parse_local_declaration_statement_accessibility, lang_parse_local_declaration_statement_validate_modifier,
    };
    CsSyntaxBuilder *modifiers = cs_list_acquire(&self->_pool);
    CsSyntaxBuilder *variables = cs_list_acquire(&self->_pool);
    CsGreenNode *result = NULL;
    if (!cs_statement_local_declaration(self, cs_lang_using_parser_ops(), &ops, cs_syntax_current_arena(), modifiers,
                                        variables, attributes, &result))
        abort();
    {
        CsGreenNode *return_value = result;
        cs_syntax_pool_release(&self->_pool, variables);

        cs_syntax_pool_release(&self->_pool, modifiers);
        return return_value;
    }
}

static bool lang_is_definite_scoped_modifier_is_parameter_modifier_excluding_scoped(void *data) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_is_parameter_modifier_excluding_scoped(cs_base_current_token(p));
}

static bool lang_is_definite_scoped_modifier_scan_type(void *data) {
    return cs_lang_scan_type(((CsParser *)data), false) != CS_SCAN_TYPE_FLAGS_NotType;
}

bool cs_lang_is_definite_scoped_modifier(CsParser *self, bool isFunctionPointerParameter, bool isLambdaParameter) {
    if (cs_base_current_token(self)->contextual_kind != CS_SYNTAX_KIND_ScopedKeyword) return false;
    if (isLambdaParameter) return true;
    CsDisposableResetPoint checkpoint = cs_checkpoint(self, true);
    {
        bool return_value =
            cs_statement_scoped_modifier(self, cs_lang_using_parser_ops(), isFunctionPointerParameter,
                                         lang_is_definite_scoped_modifier_is_parameter_modifier_excluding_scoped,
                                         lang_is_definite_scoped_modifier_scan_type);
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_possible_scoped_keyword(CsParser *self, bool isFunctionPointerParameter,
                                                   bool isLambdaParameter) {
    return cs_lang_is_definite_scoped_modifier(self, isFunctionPointerParameter, isLambdaParameter)
               ? cs_base_eat_contextual_token(self, CS_SYNTAX_KIND_ScopedKeyword)
               : NULL;
}

static CsGreenNode *lang_parse_designation_parse_designation(void *data, bool forPattern) {
    return cs_lang_parse_designation(((CsParser *)data), forPattern);
}

CsGreenNode *cs_lang_parse_designation(CsParser *self, bool forPattern) {
    if (cs_base_current_token(self)->kind != CS_SYNTAX_KIND_OpenParenToken)
        return cs_lang_parse_simple_designation(self);
    CsSyntaxBuilder *list = cs_list_acquire(&self->_pool);
    CsGreenNode *result = cs_statement_tuple_designation(self, cs_lang_using_parser_ops(), cs_syntax_current_arena(),
                                                         list, forPattern, lang_parse_designation_parse_designation);
    if (!result) abort();
    {
        CsGreenNode *return_value = result;
        cs_syntax_pool_release(&self->_pool, list);
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_simple_designation(CsParser *self) {
    return cs_statement_designation(self, cs_lang_using_parser_ops());
}

static CsGreenNode *lang_parse_when_clause_parse_sub_expression(void *data, int precedence) {
    return cs_lang_parse_sub_expression(((CsParser *)data), ((CsPrecedence)precedence));
}

CsGreenNode *cs_lang_parse_when_clause(CsParser *self, CsPrecedence precedence) {
    return cs_statement_when(self, cs_lang_using_parser_ops(), ((int)precedence),
                             lang_parse_when_clause_parse_sub_expression);
}

CsGreenNode *cs_lang_parse_parenthesized_variable_declaration(CsParser *self, CsVariableFlags initialFlags,
                                                              CsGreenNode *scopedKeyword) {
    CsSyntaxBuilder *variables = cs_list_acquire(&self->_pool);
    CsGreenNode *type = NULL;
    CsGreenNode *localFunction = NULL;
    cs_lang_parse_local_declaration(self, variables, false, true, NULL, NULL, scopedKeyword, initialFlags, &type,
                                    &localFunction);
    CsGreenNode *result = cs_statement_variable_declaration(cs_syntax_current_arena(), type, variables);
    if (!result) abort();
    {
        CsGreenNode *return_value = result;
        cs_syntax_pool_release(&self->_pool, variables);
        return return_value;
    }
}

typedef struct {
    CsParser *parser;
    CsSyntaxBuilder *variables;
    CsGreenNode *attributes;
    CsGreenNode *modifiers;
    CsVariableFlags initialFlags;
    bool allowLocalFunctions;
    bool stopOnCloseParen;
} LangParseLocalDeclarationContext;

static CsGreenNode *lang_parse_local_declaration_type(void *data, bool allowFunction) {
    CsParser *p = ((CsParser *)data);
    return allowFunction ? cs_lang_parse_return_type(p) : cs_lang_parse_type(p, CS_PARSE_TYPE_MODE_Normal);
}

static void lang_parse_local_declaration_declarators(void *data, CsGreenNode *type, bool constant,
                                                     CsGreenNode **function) {
    LangParseLocalDeclarationContext c = (*((LangParseLocalDeclarationContext *)data));
    CsParser *p = c.parser;
    CsVariableFlags flags = c.initialFlags | CS_VARIABLE_FLAGS_LocalOrField;
    if (constant) flags = flags | CS_VARIABLE_FLAGS_Const;
    const CsTerminatorState saved = p->_termState;
    p->_termState |= CS_TERMINATOR_STATE_IsEndOfDeclarationClause;
    cs_lang_parse_variable_declarators(p, type, flags, c.variables, true, c.allowLocalFunctions, c.stopOnCloseParen,
                                       c.attributes, c.modifiers, function);

    p->_termState = saved;
}

static CsGreenNode *lang_parse_local_declaration_void_error(void *data, CsGreenNode *type) {
    return cs_base_add_error(((CsParser *)data), type, CS_ERROR_ERR_NoVoidHere);
}

void cs_lang_parse_local_declaration(CsParser *self, CsSyntaxBuilder *variables, bool allowLocalFunctions,
                                     bool stopOnCloseParen, CsGreenNode *attributes, CsGreenNode *mods,
                                     CsGreenNode *scopedKeyword, CsVariableFlags initialFlags, CsGreenNode **type,
                                     CsGreenNode **localFunction) {
    LangParseLocalDeclarationContext context = {self,         variables,           attributes,      mods,
                                                initialFlags, allowLocalFunctions, stopOnCloseParen};
    static const CsLocalDeclaratorsOps ops = {
        lang_parse_local_declaration_type,
        lang_parse_local_declaration_declarators,
        lang_parse_local_declaration_void_error,
        ((unsigned)CS_FIELD_Keyword),
    };
    (*type) =
        cs_statement_local_declarators(self, &ops, &context, allowLocalFunctions, scopedKeyword, mods, localFunction);
}

bool cs_lang_is_end_of_declaration_clause(CsParser *self) {
    return cs_statement_declaration_clause_end(cs_base_current_token(self)->kind);
}

static bool lang_parse_local_declaration_statement_modifiers_scan_type(void *data) {
    CsParser *p = ((CsParser *)data);
    CsDisposableResetPoint typeCheckpoint = cs_checkpoint(p, true);
    {
        bool return_value = cs_lang_scan_type(p, false) != CS_SCAN_TYPE_FLAGS_NotType &&
                            cs_base_current_token(p)->kind == CS_SYNTAX_KIND_IdentifierToken;
        cs_checkpoint_free(&typeCheckpoint);
        return return_value;
    }
}

static bool lang_parse_local_declaration_statement_modifiers_async_modifier(void *data) {
    CsParser *p = ((CsParser *)data);
    CsDisposableResetPoint checkpoint = cs_checkpoint(p, true);
    {
        bool return_value = cs_statement_probe_async_modifier(
            data, cs_lang_using_parser_ops(), lang_parse_local_declaration_statement_modifiers_scan_type);
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

static CsGreenNode *lang_parse_local_declaration_statement_modifiers_modifier_error(void *data, CsGreenNode *modifier,
                                                                                    bool usingDeclaration) {
    CsParser *p = ((CsParser *)data);
    return usingDeclaration ? cs_base_add_error(p, modifier, CS_ERROR_ERR_NoModifiersOnUsing)
                            : cs_base_add_error_args(p, modifier, CS_ERROR_ERR_BadMemberFlag,
                                                     (CsErrorArgs){.items = {modifier->text}, .len = 1});
}

void cs_lang_parse_local_declaration_statement_modifiers(CsParser *self, CsSyntaxBuilder *list,
                                                         bool isUsingDeclaration) {
    static const CsLocalModifierOps ops = {
        lang_parse_local_declaration_statement_modifiers_async_modifier,
        lang_parse_local_declaration_statement_modifiers_modifier_error,
    };
    if (!cs_statement_local_modifiers(self, cs_lang_using_parser_ops(), &ops, list, isUsingDeclaration)) abort();
}

bool cs_lang_is_declaration_modifier(CsSyntaxKind kind) {
    return cs_statement_declaration_modifier(kind);
}

bool cs_lang_is_additional_local_function_modifier(CsSyntaxKind kind) {
    return cs_statement_function_modifier(kind);
}

bool cs_lang_is_accessibility_modifier(CsSyntaxKind kind) {
    return cs_statement_access_modifier(kind);
}

typedef struct {
    CsParser *parser;
    CsDisposableResetPoint checkpoint;
    CsParserSyntaxContextResetter syntaxContext;
} LangTryParseLocalFunctionStatementBodyContext;

static CsGreenNode *lang_try_parse_local_function_statement_body_bad_modifier(void *data, CsGreenNode *modifier) {
    return cs_base_add_error_args(((CsParser *)data), modifier, CS_ERROR_ERR_BadMemberFlag,
                                  (CsErrorArgs){.items = {modifier->text}, .len = 1});
}

static void lang_try_parse_local_function_statement_body_enter_async_context(void *data, bool asynchronous) {
    LangTryParseLocalFunctionStatementBodyContext *c = ((LangTryParseLocalFunctionStatementBodyContext *)data);
    c->syntaxContext = cs_context_save(c->parser, asynchronous, -1, -1, -1);
}

static CsGreenNode *lang_try_parse_local_function_statement_body_type_parameters(void *data) {
    return cs_lang_parse_type_parameter_list(((CsParser *)data));
}

static CsGreenNode *lang_try_parse_local_function_statement_body_parameters(void *data) {
    return cs_lang_parse_parenthesized_parameter_list(((CsParser *)data), false);
}

static CsGreenNode *lang_try_parse_local_function_statement_body_constraints(void *data) {
    CsParser *p = ((CsParser *)data);
    CsSyntaxBuilder *constraints = cs_list_acquire(&p->_pool);
    cs_lang_parse_type_parameter_constraint_clauses(p, constraints);
    {
        CsGreenNode *return_value = cs_list_build(constraints);
        cs_syntax_pool_release(&p->_pool, constraints);
        return return_value;
    }
}

static void lang_try_parse_local_function_statement_body_body(void *data, CsGreenNode **block, CsGreenNode **expression,
                                                              CsGreenNode **semicolon) {
    cs_lang_parse_block_and_expression_bodies_with_semicolon(((CsParser *)data), block, expression, semicolon, false);
}

static void lang_try_parse_local_function_statement_body_rewind(void *data) {
    cs_checkpoint_reset(&((LangTryParseLocalFunctionStatementBodyContext *)data)->checkpoint);
}

CsGreenNode *cs_lang_try_parse_local_function_statement_body(CsParser *self, CsGreenNode *attributes,
                                                             CsGreenNode *modifiers, CsGreenNode *type,
                                                             CsGreenNode *identifier) {
    LangTryParseLocalFunctionStatementBodyContext context = {self, cs_checkpoint(self, false), {0}};
    static const CsLocalFunctionOps ops = {
        lang_try_parse_local_function_statement_body_bad_modifier,
        lang_try_parse_local_function_statement_body_enter_async_context,
        lang_try_parse_local_function_statement_body_type_parameters,
        lang_try_parse_local_function_statement_body_parameters,
        lang_try_parse_local_function_statement_body_constraints,
        lang_try_parse_local_function_statement_body_body,
        lang_try_parse_local_function_statement_body_rewind,
        ((unsigned)CS_FIELD_Identifier),
        ((unsigned)CS_FIELD_Parameters),
    };
    CsSyntaxBuilder *badModifiers = cs_list_acquire(&self->_pool);
    CsGreenNode *result = NULL;
    if (!cs_statement_local_function(self, cs_lang_using_parser_ops(), &ops, &context, cs_syntax_current_arena(),
                                     badModifiers, attributes, modifiers, type, identifier, &result))
        abort();
    {
        CsGreenNode *return_value = result;
        cs_syntax_pool_release(&self->_pool, badModifiers);
        cs_context_restore(&context.syntaxContext);
        cs_checkpoint_free(&context.checkpoint);
        return return_value;
    }
}
