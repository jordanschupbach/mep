// C# syntax parser. Based on Roslyn (MIT, .NET Foundation and Contributors).
#include "csharp_parser_internal.h"

bool cs_lang_is_some_word(CsSyntaxKind kind) {
    return cs_parser_some_word(kind);
}

static bool lang_is_terminator_is_namespace_member_start_or_stop(void *parser) {
    return cs_lang_is_namespace_member_start_or_stop(((CsParser *)parser));
}

static bool lang_is_terminator_is_attribute_declaration_terminator(void *parser) {
    return cs_lang_is_attribute_declaration_terminator(((CsParser *)parser));
}

static bool lang_is_terminator_is_possible_aggregate_clause_start_or_stop(void *parser) {
    return cs_lang_is_possible_aggregate_clause_start_or_stop(((CsParser *)parser));
}

static bool lang_is_terminator_is_possible_member_start_or_stop(void *parser) {
    return cs_lang_is_possible_member_start_or_stop(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_return_type(void *parser) {
    return cs_lang_is_end_of_return_type(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_parameter_list(void *parser) {
    return cs_lang_is_end_of_parameter_list(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_field_declaration(void *parser) {
    return cs_lang_is_end_of_field_declaration(((CsParser *)parser));
}

static bool lang_is_terminator_is_possible_end_of_variable_declaration(void *parser) {
    return cs_lang_is_possible_end_of_variable_declaration(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_type_argument_list(void *parser) {
    return cs_lang_is_end_of_type_argument_list(((CsParser *)parser));
}

static bool lang_is_terminator_is_possible_statement_start_or_stop(void *parser) {
    return cs_lang_is_possible_statement_start_or_stop(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_fixed_statement(void *parser) {
    return cs_lang_is_end_of_fixed_statement(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_try_block(void *parser) {
    return cs_lang_is_end_of_try_block(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_catch_clause(void *parser) {
    return cs_lang_is_end_of_catch_clause(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_filter_clause(void *parser) {
    return cs_lang_is_end_of_filter_clause(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_catch_block(void *parser) {
    return cs_lang_is_end_of_catch_block(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_do_while_expression(void *parser) {
    return cs_lang_is_end_of_do_while_expression(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_for_statement_argument(void *parser) {
    return cs_lang_is_end_of_for_statement_argument(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_declaration_clause(void *parser) {
    return cs_lang_is_end_of_declaration_clause(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_argument_list(void *parser) {
    return cs_lang_is_end_of_argument_list(((CsParser *)parser));
}

static bool lang_is_terminator_is_possible_switch_section(void *parser) {
    return cs_lang_is_possible_switch_section(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_type_parameter_list(void *parser) {
    return cs_lang_is_end_of_type_parameter_list(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_method_signature(void *parser) {
    return cs_lang_is_end_of_method_signature(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_name_in_explicit_interface(void *parser) {
    return cs_lang_is_end_of_name_in_explicit_interface(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_function_pointer_parameter_list(void *parser) {
    return cs_lang_is_end_of_function_pointer_parameter_list(((CsParser *)parser), false);
}

static bool lang_is_terminator_is_end_of_function_pointer_parameter_list_2(void *parser) {
    return cs_lang_is_end_of_function_pointer_parameter_list(((CsParser *)parser), true);
}

static bool lang_is_terminator_is_end_of_function_pointer_calling_convention(void *parser) {
    return cs_lang_is_end_of_function_pointer_calling_convention(((CsParser *)parser));
}

static bool lang_is_terminator_is_end_of_type_signature(void *parser) {
    return cs_lang_is_end_of_type_signature(((CsParser *)parser));
}

bool cs_lang_is_terminator(CsParser *self) {
    static const CsTerminatorPredicate predicates[] = {
        lang_is_terminator_is_namespace_member_start_or_stop,
        lang_is_terminator_is_attribute_declaration_terminator,
        lang_is_terminator_is_possible_aggregate_clause_start_or_stop,
        lang_is_terminator_is_possible_member_start_or_stop,
        lang_is_terminator_is_end_of_return_type,
        lang_is_terminator_is_end_of_parameter_list,
        lang_is_terminator_is_end_of_field_declaration,
        lang_is_terminator_is_possible_end_of_variable_declaration,
        lang_is_terminator_is_end_of_type_argument_list,
        lang_is_terminator_is_possible_statement_start_or_stop,
        lang_is_terminator_is_end_of_fixed_statement,
        lang_is_terminator_is_end_of_try_block,
        lang_is_terminator_is_end_of_catch_clause,
        lang_is_terminator_is_end_of_filter_clause,
        lang_is_terminator_is_end_of_catch_block,
        lang_is_terminator_is_end_of_do_while_expression,
        lang_is_terminator_is_end_of_for_statement_argument,
        lang_is_terminator_is_end_of_declaration_clause,
        lang_is_terminator_is_end_of_argument_list,
        lang_is_terminator_is_possible_switch_section,
        lang_is_terminator_is_end_of_type_parameter_list,
        lang_is_terminator_is_end_of_method_signature,
        lang_is_terminator_is_end_of_name_in_explicit_interface,
        lang_is_terminator_is_end_of_function_pointer_parameter_list,
        lang_is_terminator_is_end_of_function_pointer_parameter_list_2,
        lang_is_terminator_is_end_of_function_pointer_calling_convention,
        lang_is_terminator_is_end_of_type_signature,
    };
    return cs_parser_is_terminator(self, cs_base_current_token(self)->kind, ((uint32_t)self->_termState), predicates,
                                   (sizeof(predicates) / sizeof(*predicates)));
}

static CsGreenNode *lang_parse_compilation_unit_parse_compilation_unit_core(CsParser *p) {
    return cs_lang_parse_compilation_unit_core(p);
}

static CsGreenNode *lang_parse_compilation_unit_cs_parser_empty_compilation_unit(CsParser *unused0) {
    (void)unused0;
    CsGreenNode *empty = cs_parser_empty_compilation_unit(cs_syntax_current_arena());
    if (!empty) abort();
    return empty;
}

CsGreenNode *cs_lang_parse_compilation_unit(CsParser *self) {
    return cs_lang_parse_with_stack_guard(self, lang_parse_compilation_unit_parse_compilation_unit_core,
                                          lang_parse_compilation_unit_cs_parser_empty_compilation_unit);
}

CsGreenNode *cs_lang_parse_compilation_unit_core(CsParser *self) {
    return cs_lang_parse_namespace_container(self, NULL, NULL, true);
}

CsGreenNode *cs_lang_create_for_global_failure(CsParser *self, int position, CsGreenNode *node) {
    // Turn the complete input into a single skipped token. This avoids running the lexer, and therefore
    // the preprocessor directive parser, which may itself run into the same problem that caused the
    // original failure.
    // (A one-element list is the element itself.)
    const CsGreenText text = cs_window_text(&self->lexer->TextWindow);
    CsGreenNode *fileAsTrivia =
        cs_parser_stack_skipped_text(cs_syntax_current_arena(), (CsGreenText){text.data, text.size});
    if (!fileAsTrivia) abort();
    node = cs_base_add_leading_skipped_syntax(self, node, fileAsTrivia);
    cs_base_force_end_of_file(self);
    // force the scanner to report that it is at the end of the input.
    return cs_base_add_error_span(self, node, position, 0, CS_ERROR_ERR_InsufficientStack, (CsErrorArgs){0});
}

CsGreenNode *cs_lang_parse_namespace_declaration(CsParser *self, CsGreenNode *attributeLists,
                                                 CsSyntaxBuilder *modifiers) {
    self->_recursionDepth++;
    if (!cs_check_depth(self)) return cs_missing_token(CS_SYNTAX_KIND_IdentifierToken);
    CsGreenNode *result = cs_lang_parse_namespace_declaration_core(self, attributeLists, modifiers);
    self->_recursionDepth--;
    return result;
}

CsGreenNode *cs_lang_parse_namespace_declaration_core(CsParser *self, CsGreenNode *attributeLists,
                                                      CsSyntaxBuilder *modifiers) {
    return cs_lang_parse_namespace_container(self, attributeLists, modifiers, false);
}

typedef struct {
    CsParser *parser;
    CsNamespaceBodyBuilder body;
    CsSyntaxBuilder *modifiers;
    CsSyntaxBuilder *initialBad;
} LangParseNamespaceContainerContext;

static void lang_parse_namespace_container_body(void *data, CsGreenNode **opener, CsSyntaxKind kind) {
    LangParseNamespaceContainerContext *c = ((LangParseNamespaceContainerContext *)data);
    cs_lang_parse_namespace_body(c->parser, opener, &c->body, &c->initialBad, kind);
}

static CsNamespaceLists lang_parse_namespace_container_lists(void *data) {
    LangParseNamespaceContainerContext *c = ((LangParseNamespaceContainerContext *)data);
    return (CsNamespaceLists){cs_list_build(c->body.Externs), cs_list_build(c->body.Usings),
                              cs_list_build(c->body.Attributes), cs_list_build(c->body.Members),
                              cs_list_build(c->initialBad)};
}

static CsGreenNode *lang_parse_namespace_container_modifiers(void *data) {
    return cs_list_build(((LangParseNamespaceContainerContext *)data)->modifiers);
}

static CsGreenNode *lang_parse_namespace_container_recover_brace(void *parser) {
    CsParser *p = ((CsParser *)parser);
    const CsSyntaxKind brace = CS_SYNTAX_KIND_OpenBraceToken;
    return cs_lang_convert_to_missing_with_trailing_trivia(p, cs_base_eat_token_even_with_incorrect_kind(p, brace),
                                                           brace);
}

static CsGreenNode *lang_parse_namespace_container_leading_skipped(void *parser, CsGreenNode *node,
                                                                   CsGreenNode *skipped) {
    return cs_base_add_leading_skipped_syntax(((CsParser *)parser), node, skipped);
}

CsGreenNode *cs_lang_parse_namespace_container(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers,
                                               bool compilationUnit) {
    LangParseNamespaceContainerContext context = {self, cs_namespace_new(&self->_pool), modifiers, NULL};
    static const CsNamespaceParserOps ops = {
        lang_parse_namespace_container_body,
        lang_parse_namespace_container_lists,
        lang_parse_namespace_container_modifiers,
        lang_parse_namespace_container_recover_brace,
        lang_parse_namespace_container_leading_skipped,
    };
    {
        CsGreenNode *return_value =
            compilationUnit ? cs_parser_compilation_unit(self, cs_lang_using_parser_ops(), &ops, &context)
                            : cs_parser_namespace(self, cs_lang_using_parser_ops(), &ops, &context, attributes);
        cs_namespace_free(context.body, &self->_pool);
        if ((context.initialBad != NULL)) cs_syntax_pool_release(&self->_pool, context.initialBad);
        return return_value;
    }
}

bool cs_lang_is_type_modifier_or_type_keyword(CsSyntaxKind kind) {
    return cs_parser_type_modifier_or_keyword(kind);
}

void cs_lang_add_skipped_namespace_text(CsParser *self, CsGreenNode **openBraceOrSemicolon,
                                        CsNamespaceBodyBuilder *body, CsSyntaxBuilder **initialBadNodes,
                                        CsGreenNode *skippedSyntax) {
    CsGreenNode **target = cs_parser_namespace_skipped_target(openBraceOrSemicolon, body->Members, body->Attributes,
                                                              body->Usings, body->Externs);
    if (target) {
        (*target) = cs_base_add_trailing_skipped_syntax(self, (*target), skippedSyntax);
    } else {
        if ((*initialBadNodes) == NULL) (*initialBadNodes) = cs_list_acquire(&self->_pool);
        cs_green_builder_add_range((*initialBadNodes), skippedSyntax, 0, cs_list_count(skippedSyntax));
    }
}

static CsGreenNode *lang_parse_namespace_body_add_leading_skipped_syntax(void *parser, CsGreenNode *member,
                                                                         CsGreenNode *brace) {
    CsParser *p = ((CsParser *)parser);
    return cs_base_add_leading_skipped_syntax(
        p, member,
        cs_base_add_error_args(p, brace, CS_ERROR_ERR_InvalidMemberDecl,
                               (CsErrorArgs){.items = {CS_TEXT(u"}")}, .len = 1}));
}

static CsGreenNode *lang_parse_namespace_body_eat_token(void *parser, bool last) {
    CsParser *p = ((CsParser *)parser);
    const CsSyntaxKind kind = CS_SYNTAX_KIND_CloseBraceToken;
    return last ? cs_base_eat_token_kind(p, kind)
                : cs_base_add_error(p, cs_missing_token(kind), CS_ERROR_ERR_RbraceExpected);
}

void cs_lang_parse_namespace_body(CsParser *self, CsGreenNode **openBraceOrSemicolon, CsNamespaceBodyBuilder *body,
                                  CsSyntaxBuilder **initialBadNodes, CsSyntaxKind parentKind) {
    bool sawMemberDeclarationOnlyValidWithinTypeDeclaration = false;
    cs_lang_parse_namespace_body_worker(self, openBraceOrSemicolon, body, initialBadNodes, parentKind,
                                        &sawMemberDeclarationOnlyValidWithinTypeDeclaration);
    if (!sawMemberDeclarationOnlyValidWithinTypeDeclaration) return;
    static const CsNamespaceRecoveryOps ops = {
        ((unsigned)CS_FIELD_Members),        ((unsigned)CS_FIELD_CloseBraceToken),
        ((unsigned)CS_FIELD_SemicolonToken), lang_parse_namespace_body_add_leading_skipped_syntax,
        lang_parse_namespace_body_eat_token,
    };
    CsSyntaxBuilder *output = cs_list_acquire(&self->_pool);
    CsSyntaxBuilder *typeMembers = cs_list_acquire(&self->_pool);
    if (!cs_parser_recover_namespace_members(self, cs_syntax_current_arena(), &ops, body->Members, output, typeMembers))
        abort();
    {
        CsSyntaxBuilder *swap_tmp = body->Members;
        body->Members = output;
        output = swap_tmp;
    };

    cs_syntax_pool_release(&self->_pool, typeMembers);
    cs_syntax_pool_release(&self->_pool, output);
}

typedef struct {
    CsParser *parser;
    CsGreenNode **opener;
    CsNamespaceBodyBuilder *body;
    CsSyntaxBuilder **initialBad;
    CsSyntaxBuilder *pending;
} LangParseNamespaceBodyWorkerContext;

static void lang_parse_namespace_body_worker_flush_pending(void *data, bool skip) {
    LangParseNamespaceBodyWorkerContext *c = ((LangParseNamespaceBodyWorkerContext *)data);
    if (skip)
        cs_lang_reduce_incomplete_members(c->parser, &c->pending, c->opener, c->body, c->initialBad);
    else
        cs_lang_add_incomplete_members(&c->pending, c->body);
}

static void lang_parse_namespace_body_worker_add(void *data, CsNamespaceDestination destination, CsGreenNode *node) {
    LangParseNamespaceBodyWorkerContext *c = ((LangParseNamespaceBodyWorkerContext *)data);
    switch (destination) {
        case CS_NS_EXTERN: cs_list_add(c->body->Externs, node); break;
        case CS_NS_USING: cs_list_add(c->body->Usings, node); break;
        case CS_NS_ATTRIBUTE: cs_list_add(c->body->Attributes, node); break;
        case CS_NS_MEMBER: cs_list_add(c->body->Members, node); break;
        case CS_NS_PENDING: cs_list_add(c->pending, node); break;
        case CS_NS_SKIPPED:
            cs_lang_add_skipped_namespace_text(c->parser, c->opener, c->body, c->initialBad, node);
            break;
    }
}

static CsGreenNode *lang_parse_namespace_body_worker_namespace_decl(void *data) {
    CsParser *p = ((LangParseNamespaceBodyWorkerContext *)data)->parser;
    CsSyntaxBuilder *attributes = cs_list_acquire(&p->_pool);
    CsSyntaxBuilder *modifiers = cs_list_acquire(&p->_pool);
    {
        CsGreenNode *return_value = cs_lang_parse_namespace_declaration(p, cs_list_build(attributes), modifiers);
        cs_syntax_pool_release(&p->_pool, attributes);
        cs_syntax_pool_release(&p->_pool, modifiers);
        return return_value;
    }
}

static CsGreenNode *lang_parse_namespace_body_worker_using_decl(void *p) {
    return cs_lang_parse_using_directive(((CsParser *)p));
}

static bool lang_parse_namespace_body_worker_top_level_using(void *p) {
    return cs_lang_is_possible_top_level_using_local_declaration_statement(((CsParser *)p));
}

static CsGreenNode *lang_parse_namespace_body_worker_global_attribute(void *data, bool expressionContext) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_is_possible_global_attribute_declaration(p)
               ? cs_lang_try_parse_attribute_declaration(p, expressionContext)
               : NULL;
}

static CsGreenNode *lang_parse_namespace_body_worker_misplaced_attribute(void *data, CsGreenNode *attribute) {
    CsParser *p = ((CsParser *)data);
    CsGreenNode *target = cs_node_field(attribute, CS_FIELD_Target);
    CsGreenNode *identifier =
        cs_base_add_error(p, cs_node_field(target, CS_FIELD_Identifier), CS_ERROR_ERR_GlobalAttributesNotFirst);
    CsGreenNode *updated =
        cs_node_replace(target, cs_factory_field_slot(target->kind, CS_FIELD_Identifier), identifier);
    return cs_node_replace(attribute, cs_factory_field_slot(attribute->kind, CS_FIELD_Target), updated);
}

static CsGreenNode *lang_parse_namespace_body_worker_member(void *data, CsSyntaxKind parent, bool global) {
    CsParser *p = ((CsParser *)data);
    const CsSyntaxKind kind = parent;
    return global ? cs_lang_parse_member_declaration_or_statement(p, kind)
                  : cs_lang_parse_member_declaration_in_type(p, kind);
}

static CsGreenNode *lang_parse_namespace_body_worker_error(void *data, CsGreenNode *node, uint16_t code,
                                                           bool firstToken) {
    CsParser *p = ((CsParser *)data);
    const CsErrorCode error = ((CsErrorCode)code);
    return firstToken ? cs_base_add_error_to_first_token(p, node, error, (CsErrorArgs){0})
                      : cs_base_add_error(p, node, error);
}

void cs_lang_parse_namespace_body_worker(CsParser *self, CsGreenNode **openBraceOrSemicolon,
                                         CsNamespaceBodyBuilder *body, CsSyntaxBuilder **initialBadNodes,
                                         CsSyntaxKind parentKind,
                                         bool *sawMemberDeclarationOnlyValidWithinTypeDeclaration) {
    const bool isGlobal = (*openBraceOrSemicolon) == NULL;
    const CsTerminatorState saveTerm = self->_termState;
    self->_termState |= CS_TERMINATOR_STATE_IsNamespaceMemberStartOrStop;
    LangParseNamespaceBodyWorkerContext context = {self, openBraceOrSemicolon, body, initialBadNodes,
                                                   cs_list_acquire(&self->_pool)};
    static const CsNamespaceBodyOps ops = {
        lang_parse_namespace_body_worker_flush_pending,
        lang_parse_namespace_body_worker_add,
        lang_parse_namespace_body_worker_namespace_decl,
        lang_parse_namespace_body_worker_using_decl,
        lang_parse_namespace_body_worker_top_level_using,
        lang_parse_namespace_body_worker_global_attribute,
        lang_parse_namespace_body_worker_misplaced_attribute,
        lang_parse_namespace_body_worker_member,
        lang_parse_namespace_body_worker_error,
    };
    (*sawMemberDeclarationOnlyValidWithinTypeDeclaration) =
        cs_parser_namespace_body(self, cs_lang_using_parser_ops(), &ops, &context, parentKind, isGlobal);

    self->_termState = saveTerm;
    cs_lang_add_incomplete_members(&context.pending, body);
    cs_syntax_pool_release(&self->_pool, context.pending);
}

void cs_lang_add_incomplete_members(CsSyntaxBuilder **incompleteMembers, CsNamespaceBodyBuilder *body) {
    if (!cs_parser_flush_namespace_pending((*incompleteMembers), body->Members, NULL, NULL)) abort();
}

typedef struct {
    CsParser *parser;
    CsGreenNode **opener;
    CsNamespaceBodyBuilder *body;
    CsSyntaxBuilder **initialBad;
} LangReduceIncompleteMembersContext;

static void lang_reduce_incomplete_members_add_skipped_namespace_text(void *data, CsGreenNode *node) {
    LangReduceIncompleteMembersContext *c = ((LangReduceIncompleteMembersContext *)data);
    cs_lang_add_skipped_namespace_text(c->parser, c->opener, c->body, c->initialBad, node);
}

void cs_lang_reduce_incomplete_members(CsParser *self, CsSyntaxBuilder **incompleteMembers,
                                       CsGreenNode **openBraceOrSemicolon, CsNamespaceBodyBuilder *body,
                                       CsSyntaxBuilder **initialBadNodes) {
    LangReduceIncompleteMembersContext context = {self, openBraceOrSemicolon, body, initialBadNodes};
    cs_parser_flush_namespace_pending((*incompleteMembers), body->Members, &context,
                                      lang_reduce_incomplete_members_add_skipped_namespace_text);
}

bool cs_lang_is_possible_namespace_member_declaration(CsParser *self) {
    return cs_parser_namespace_member(self, cs_lang_using_parser_ops());
}

bool cs_lang_is_namespace_member_start_or_stop(CsParser *self) {
    return cs_parser_namespace_terminator(self, cs_lang_using_parser_ops());
}

static CsGreenNode *lang_using_parser_ops_peek(void *p, int offset) {
    return cs_base_peek_token(((CsParser *)p), offset);
}

static CsGreenNode *lang_using_parser_ops_eat(void *p, CsSyntaxKind kind) {
    return cs_base_eat_token_kind(((CsParser *)p), kind);
}

static CsGreenNode *lang_using_parser_ops_eat_contextual(void *p, CsSyntaxKind kind) {
    return cs_base_eat_contextual_token(((CsParser *)p), kind);
}

static CsGreenNode *lang_using_parser_ops_try_eat(void *p, CsSyntaxKind kind) {
    return cs_base_try_eat_token(((CsParser *)p), kind);
}

static CsGreenNode *lang_using_parser_ops_eat_any(void *p) {
    return cs_base_eat_token(((CsParser *)p));
}

static CsGreenNode *lang_using_parser_ops_convert_keyword(void *p, CsGreenNode *token) {
    (void)p;
    return cs_base_convert_to_keyword(token);
}

static CsGreenNode *lang_using_parser_ops_identifier(void *p) {
    return cs_lang_parse_identifier_token(((CsParser *)p), CS_ERROR_ERR_IdentifierExpected);
}

static bool lang_using_parser_ops_is_assignment(void *p) {
    return cs_lang_is_named_assignment(((CsParser *)p));
}

static bool lang_using_parser_ops_namespace_member(void *p) {
    return cs_lang_is_possible_namespace_member_declaration(((CsParser *)p));
}

static CsGreenNode *lang_using_parser_ops_qualified_name(void *p) {
    return cs_lang_parse_qualified_name(((CsParser *)p), CS_NAME_OPTIONS_None);
}

static CsGreenNode *lang_using_parser_ops_type(void *p) {
    return cs_lang_parse_type(((CsParser *)p), CS_PARSE_TYPE_MODE_Normal);
}

static CsGreenNode *lang_using_parser_ops_missing(void *p, CsSyntaxKind kind, CsSyntaxKind actual) {
    return cs_base_create_missing_token(((CsParser *)p), kind, actual);
}

static CsGreenNode *lang_using_parser_ops_skip_trailing(void *p, CsGreenNode *node, CsGreenNode *skipped) {
    return cs_base_add_trailing_skipped_syntax(((CsParser *)p), node, skipped);
}

static CsGreenNode *lang_using_parser_ops_bad_static(void *p, CsGreenNode *token) {
    return cs_base_add_error(((CsParser *)p), token, CS_ERROR_ERR_BadStaticAfterUnsafe);
}

static CsGreenNode *lang_using_parser_ops_identifier_name(void *p) {
    return cs_lang_parse_identifier_name(((CsParser *)p), CS_ERROR_ERR_IdentifierExpected);
}

static CsGreenNode *lang_using_parser_ops_expression(void *p) {
    return cs_lang_parse_expression_core(((CsParser *)p));
}

const CsUsingParserOps *cs_lang_using_parser_ops(void) {
    static const CsUsingParserOps ops = {
        lang_using_parser_ops_peek,
        lang_using_parser_ops_eat,
        lang_using_parser_ops_eat_contextual,
        lang_using_parser_ops_try_eat,
        lang_using_parser_ops_eat_any,
        lang_using_parser_ops_convert_keyword,
        lang_using_parser_ops_identifier,
        lang_using_parser_ops_is_assignment,
        lang_using_parser_ops_namespace_member,
        lang_using_parser_ops_qualified_name,
        lang_using_parser_ops_type,
        lang_using_parser_ops_missing,
        lang_using_parser_ops_skip_trailing,
        lang_using_parser_ops_bad_static,
        lang_using_parser_ops_identifier_name,
        lang_using_parser_ops_expression,
    };
    return &ops;
}

CsGreenNode *cs_lang_parse_name_equals(CsParser *self) {
    return cs_parser_name_equals(self, cs_lang_using_parser_ops());
}

CsGreenNode *cs_lang_parse_using_directive(CsParser *self) {
    CsGreenNode *directive = cs_parser_using(self, cs_lang_using_parser_ops(), cs_syntax_current_arena());
    if (!directive) abort();
    return directive;
}

bool cs_lang_is_possible_global_attribute_declaration(CsParser *self) {
    return cs_parser_global_attribute(self, cs_lang_using_parser_ops());
}

bool cs_lang_is_possible_attribute_declaration(CsParser *self) {
    if (cs_base_current_token(self)->kind != CS_SYNTAX_KIND_OpenBracketToken) return false;
    CsDisposableResetPoint reset = cs_checkpoint(self, true);
    {
        bool return_value = cs_parser_attribute_start(self, cs_lang_using_parser_ops(), cs_lang_attribute_parser_ops());
        cs_checkpoint_free(&reset);
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_attribute_declarations(CsParser *self, bool inExpressionContext) {
    CsTerminatorState saveTerm = self->_termState;
    self->_termState |= CS_TERMINATOR_STATE_IsAttributeDeclarationTerminator;
    // An attribute can never appear *inside* an attribute argument (since a lambda expression cannot be used as
    // a constant argument value).  However, during parsing we can end up in a state where we're trying to
    // exactly that, through a path of Attribute->Argument->Expression->Attribute (since attributes can not be
    // on lambda expressions).
    //
    // Worse, when we are in a deeply ambiguous (or gibberish) scenario, where we see lots of code with `... [
    // ... [ ... ] ... ] ...`, we can get into exponential speculative parsing where we try `[ ... ]` both as an
    // attribute *and* a collection expression.
    //
    // Since we cannot ever legally have an attribute within an attribute, we bail out here immediately
    // syntactically.  This does mean we won't parse something like: `[X([Y]() => {})]` without errors, but that
    // is not semantically legal anyway.
    if (saveTerm == self->_termState) return NULL;
    CsSyntaxBuilder *attributes = cs_list_acquire(&self->_pool);
    if (!cs_parser_attribute_lists(self, cs_lang_attribute_parser_ops(), inExpressionContext, attributes)) abort();
    {
        CsGreenNode *return_value = cs_list_build(attributes);
        self->_termState = saveTerm;
        cs_syntax_pool_release(&self->_pool, attributes);
        return return_value;
    }
}

bool cs_lang_is_attribute_declaration_terminator(CsParser *self) {
    return cs_base_current_token(self)->kind == CS_SYNTAX_KIND_CloseBracketToken ||
           cs_lang_is_possible_attribute_declaration(self);
    // start of a new one...
}

static bool lang_attribute_parser_ops_identifier(void *parser) {
    return cs_lang_is_true_identifier(((CsParser *)parser));
}

static void lang_attribute_parser_ops_rewind(void *checkpoint) {
    cs_checkpoint_reset(((CsDisposableResetPoint *)checkpoint));
}

static bool lang_attribute_parser_ops_current_token(CsParser *q) {
    return cs_base_current_token(q)->kind != CS_SYNTAX_KIND_CommaToken && !cs_lang_is_possible_attribute(q);
}

static bool lang_attribute_parser_ops_current_token_2(CsParser *q, CsSyntaxKind closer) {
    return cs_base_current_token(q)->kind == closer;
}

static CsPostSkipAction lang_attribute_parser_ops_skip_bad_separated_list_tokens_with_expected_kind(
    CsParser *p, CsGreenNode **opener, CsSyntaxBuilder *items, CsSyntaxKind expected, CsSyntaxKind close) {
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
        p, opener, items, lang_attribute_parser_ops_current_token, lang_attribute_parser_ops_current_token_2, expected,
        close);
}

static bool lang_attribute_parser_ops_is_possible_attribute(CsParser *p) {
    return cs_lang_is_possible_attribute(p);
}

static CsGreenNode *lang_attribute_parser_ops_parse_attribute(CsParser *p) {
    return cs_lang_parse_attribute(p);
}

static CsGreenNode *lang_attribute_parser_ops_items(void *data, CsGreenNode **open) {
    CsParser *parser = ((CsParser *)data);
    const CsSkipBadTokensFn skip = lang_attribute_parser_ops_skip_bad_separated_list_tokens_with_expected_kind;
    CsGreenNode *attributes = cs_lang_parse_comma_separated_syntax_list(
        parser, open, CS_SYNTAX_KIND_CloseBracketToken, lang_attribute_parser_ops_is_possible_attribute,
        lang_attribute_parser_ops_parse_attribute, skip, true, true, false);
    return attributes;
}

static bool lang_attribute_parser_ops_current_token_3(CsParser *q) {
    return cs_base_current_token(q)->kind != CS_SYNTAX_KIND_CommaToken && !cs_lang_is_possible_attribute_argument(q);
}

static bool lang_attribute_parser_ops_current_token_4(CsParser *q, CsSyntaxKind closer) {
    return cs_base_current_token(q)->kind == closer;
}

static CsPostSkipAction lang_attribute_parser_ops_skip_bad_separated_list_tokens_with_expected_kind_2(
    CsParser *p, CsGreenNode **opener, CsSyntaxBuilder *items, CsSyntaxKind expected, CsSyntaxKind close) {
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
        p, opener, items, lang_attribute_parser_ops_current_token_3, lang_attribute_parser_ops_current_token_4,
        expected, close);
}

static bool lang_attribute_parser_ops_cs_parser_attribute_argument_aborts(CsGreenNode *argument) {
    return cs_parser_attribute_argument_aborts(argument, ((unsigned)CS_FIELD_Expression), ((unsigned)CS_FIELD_Token),
                                               ((unsigned)CS_FIELD_StringStartToken),
                                               ((unsigned)CS_FIELD_StringEndToken));
}

static bool lang_attribute_parser_ops_is_possible_attribute_argument(CsParser *p) {
    return cs_lang_is_possible_attribute_argument(p);
}

static CsGreenNode *lang_attribute_parser_ops_parse_attribute_argument(CsParser *p) {
    return cs_lang_parse_attribute_argument(p);
}

static CsGreenNode *lang_attribute_parser_ops_arguments(void *data, CsGreenNode **open) {
    CsParser *parser = ((CsParser *)data);
    const CsSkipBadTokensFn skip = lang_attribute_parser_ops_skip_bad_separated_list_tokens_with_expected_kind_2;
    const CsImmediatelyAbortFn abort = lang_attribute_parser_ops_cs_parser_attribute_argument_aborts;
    CsGreenNode *arguments = cs_lang_parse_comma_separated_syntax_list_until(
        parser, open, CS_SYNTAX_KIND_CloseParenToken, lang_attribute_parser_ops_is_possible_attribute_argument,
        lang_attribute_parser_ops_parse_attribute_argument, abort, skip, false, false, false);
    return arguments;
}

static bool lang_attribute_parser_ops_possible_list(void *parser) {
    return cs_lang_is_possible_attribute_declaration(((CsParser *)parser));
}

static CsGreenNode *lang_attribute_parser_ops_try_list(void *parser, bool expressionContext) {
    return cs_lang_try_parse_attribute_declaration(((CsParser *)parser), expressionContext);
}

const CsAttributeParserOps *cs_lang_attribute_parser_ops(void) {
    static const CsAttributeParserOps ops = {
        lang_attribute_parser_ops_identifier,    lang_attribute_parser_ops_rewind,
        lang_attribute_parser_ops_items,         lang_attribute_parser_ops_arguments,
        lang_attribute_parser_ops_possible_list, lang_attribute_parser_ops_try_list,
    };
    return &ops;
}

CsGreenNode *cs_lang_try_parse_attribute_declaration(CsParser *self, bool inExpressionContext) {
    CsDisposableResetPoint reset = cs_checkpoint(self, false);
    {
        CsGreenNode *return_value = cs_parser_attribute_list(
            self, cs_lang_using_parser_ops(), cs_lang_attribute_parser_ops(), &reset, inExpressionContext);
        cs_checkpoint_free(&reset);
        return return_value;
    }
}

bool cs_lang_is_possible_attribute(CsParser *self) {
    return cs_lang_is_true_identifier(self);
}

CsGreenNode *cs_lang_parse_attribute(CsParser *self) {
    return cs_parser_attribute(self, cs_lang_using_parser_ops(), cs_lang_attribute_parser_ops());
}

bool cs_lang_is_possible_attribute_argument(CsParser *self) {
    return cs_lang_is_possible_expression(self);
}

CsGreenNode *cs_lang_parse_attribute_argument(CsParser *self) {
    return cs_parser_attribute_argument(self, cs_lang_using_parser_ops());
}

CsDeclarationModifiers cs_lang_get_modifier_excluding_scoped(CsGreenNode *token) {
    return cs_lang_get_modifier_excluding_scoped_kind(token->kind, token->contextual_kind);
}

CsDeclarationModifiers cs_lang_get_modifier_excluding_scoped_kind(CsSyntaxKind kind, CsSyntaxKind contextualKind) {
    return ((CsDeclarationModifiers)cs_parser_declaration_modifier(kind, contextualKind));
}

static CsGreenNode *lang_modifier_parser_ops_scoped(void *parser) {
    return cs_lang_parse_possible_scoped_keyword(((CsParser *)parser), false, false);
}

static bool lang_modifier_parser_ops_partial_type(void *parser) {
    return cs_lang_is_partial_type(((CsParser *)parser));
}

static bool lang_modifier_parser_ops_partial_member(void *parser) {
    return cs_lang_is_partial_member(((CsParser *)parser));
}

static bool lang_modifier_parser_ops_accessor_modifier(void *parser) {
    return cs_lang_is_possible_accessor_modifier(((CsParser *)parser));
}

static bool lang_modifier_parser_ops_contextual_modifier(void *parser) {
    return cs_lang_should_contextual_keyword_be_treated_as_modifier(((CsParser *)parser), false);
}

static bool lang_modifier_parser_ops_scan_type(void *parser) {
    return cs_lang_scan_type(((CsParser *)parser), false) != CS_SCAN_TYPE_FLAGS_NotType;
}

static bool lang_modifier_parser_ops_member_name(void *parser) {
    return cs_lang_is_possible_member_name(((CsParser *)parser));
}

static bool lang_modifier_parser_ops_type_declaration(void *parser) {
    return cs_lang_is_type_declaration_start(((CsParser *)parser));
}

const CsModifierParserOps *cs_lang_modifier_parser_ops(void) {
    static const CsModifierParserOps ops = {
        lang_modifier_parser_ops_scoped,
        lang_modifier_parser_ops_partial_type,
        lang_modifier_parser_ops_partial_member,
        lang_modifier_parser_ops_accessor_modifier,
        lang_modifier_parser_ops_contextual_modifier,
        lang_modifier_parser_ops_scan_type,
        lang_modifier_parser_ops_member_name,
        lang_modifier_parser_ops_type_declaration,
    };
    return &ops;
}

void cs_lang_parse_modifiers(CsParser *self, CsSyntaxBuilder *tokens, bool forAccessors, bool forTopLevelStatements,
                             bool *isPossibleTypeDeclaration) {
    if (!cs_parser_modifiers(self, cs_lang_using_parser_ops(), cs_lang_modifier_parser_ops(), tokens, forAccessors,
                             forTopLevelStatements, isPossibleTypeDeclaration))
        abort();
}

bool cs_lang_should_contextual_keyword_be_treated_as_modifier(CsParser *self, bool parsingStatementNotDeclaration) {
    if (cs_parser_noncontextual_modifier(cs_base_peek_token(self, 1))) return true;
    CsDisposableResetPoint reset = cs_checkpoint(self, true);
    {
        bool return_value = cs_parser_contextual_modifier(
            self, cs_lang_using_parser_ops(), cs_lang_modifier_parser_ops(), parsingStatementNotDeclaration);
        cs_checkpoint_free(&reset);
        return return_value;
    }
}

bool cs_lang_is_partial_type(CsParser *self) {
    return cs_parser_partial_type(self, cs_lang_using_parser_ops());
}

bool cs_lang_is_partial_member(CsParser *self) {
    if (cs_parser_partial_member_start(self, cs_lang_using_parser_ops())) return true;
    CsDisposableResetPoint reset = cs_checkpoint(self, true);
    {
        bool return_value =
            cs_parser_partial_member_type(self, cs_lang_using_parser_ops(), cs_lang_modifier_parser_ops());
        cs_checkpoint_free(&reset);
        return return_value;
    }
}

bool cs_lang_is_possible_member_name(CsParser *self) {
    return cs_parser_member_name(self, cs_lang_using_parser_ops());
}

CsGreenNode *cs_lang_parse_type_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers) {
    switch (cs_parser_type_production(cs_base_current_token(self))) {
        case CS_TYPE_MAIN: return cs_lang_parse_main_type_declaration(self, attributes, modifiers);
        case CS_TYPE_DELEGATE: return cs_lang_parse_delegate_declaration(self, attributes, modifiers);
        case CS_TYPE_ENUM: return cs_lang_parse_enum_declaration(self, attributes, modifiers);
        case CS_TYPE_INVALID:; return NULL;
    }
    return NULL;
}

static CsGreenNode *lang_parse_main_type_declaration_misplaced_record(void *data, CsGreenNode *keyword,
                                                                      CsGreenNode *misplaced) {
    CsParser *p = ((CsParser *)data);
    return cs_base_add_leading_skipped_syntax(p, cs_base_add_error(p, keyword, CS_ERROR_ERR_MisplacedRecord),
                                              misplaced);
}

static CsGreenNode *lang_parse_main_type_declaration_extension_name(void *data, CsGreenNode *keyword,
                                                                    CsGreenNode *name) {
    CsParser *p = ((CsParser *)data);
    return cs_base_add_trailing_skipped_syntax(p, keyword,
                                               cs_base_add_error(p, name, CS_ERROR_ERR_ExtensionDisallowsName));
}

static CsGreenNode *lang_parse_main_type_declaration_type_parameters(void *parser) {
    return cs_lang_parse_type_parameter_list(((CsParser *)parser));
}

static CsGreenNode *lang_parse_main_type_declaration_parameters(void *parser, bool extensionOrUnion) {
    return cs_lang_parse_parenthesized_parameter_list(((CsParser *)parser), extensionOrUnion);
}

static CsGreenNode *lang_parse_main_type_declaration_bases(void *parser) {
    return cs_lang_parse_base_list(((CsParser *)parser));
}

CsGreenNode *cs_lang_parse_main_type_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers) {
    // "top-level" expressions and statements should never occur inside an asynchronous context
    static const CsTypeHeaderOps ops = {
        lang_parse_main_type_declaration_misplaced_record,
        lang_parse_main_type_declaration_extension_name,
        lang_parse_main_type_declaration_type_parameters,
        lang_parse_main_type_declaration_parameters,
        lang_parse_main_type_declaration_bases,
    };
    CsTypeHeader header = {0};
    if (!cs_parser_type_keyword(self, cs_lang_using_parser_ops(), &ops, cs_syntax_current_arena(), &header)) abort();
    CsTerminatorState outerSaveTerm = self->_termState;
    self->_termState |= CS_TERMINATOR_STATE_IsEndOfTypeSignature;
    CsTerminatorState saveTerm = self->_termState;
    self->_termState |= CS_TERMINATOR_STATE_IsPossibleAggregateClauseStartOrStop;
    cs_parser_type_header(self, cs_lang_using_parser_ops(), &ops, &header);
    self->_termState = saveTerm;
    CsSyntaxBuilder *members = cs_list_acquire(&self->_pool);
    CsSyntaxBuilder *constraints = NULL;
    if (cs_base_current_token(self)->contextual_kind == CS_SYNTAX_KIND_WhereKeyword) {
        constraints = cs_list_acquire(&self->_pool);
        cs_lang_parse_type_parameter_constraint_clauses(self, constraints);
    }
    self->_termState = outerSaveTerm;
    CsTypeBody body = {0};
    if (!cs_parser_type_body(self, cs_lang_using_parser_ops(), cs_lang_type_body_ops(), header.keyword->kind, members,
                             &body))
        abort();
    {
        CsGreenNode *return_value =
            cs_parser_construct_type(&header, attributes, cs_list_build(modifiers), cs_list_build(constraints),
                                     body.open, cs_list_build(members), body.close, body.semicolon);
        self->_termState = outerSaveTerm;
        cs_syntax_pool_release(&self->_pool, members);
        if ((constraints != NULL)) cs_syntax_pool_release(&self->_pool, constraints);
        return return_value;
    }
}

static bool lang_type_body_ops_can_start(void *parser, CsSyntaxKind kind) {
    (void)parser;
    return cs_lang_can_start_member(kind);
}

static bool lang_type_body_ops_terminator(void *parser) {
    return cs_lang_is_terminator(((CsParser *)parser));
}

static uint32_t lang_type_body_ops_enter_member(void *parser) {
    CsParser *p = ((CsParser *)parser);
    const CsTerminatorState saved = p->_termState;
    p->_termState |= CS_TERMINATOR_STATE_IsPossibleMemberStartOrStop;
    return ((uint32_t)saved);
}

static void lang_type_body_ops_restore_terminator(void *parser, uint32_t state) {
    ((CsParser *)parser)->_termState = ((CsTerminatorState)state);
}

static CsGreenNode *lang_type_body_ops_member(void *parser, CsSyntaxKind kind) {
    return cs_lang_parse_member_declaration_in_type(((CsParser *)parser), kind);
}

static void lang_type_body_ops_skip_members(void *parser, CsGreenNode **previous) {
    cs_lang_skip_bad_member_list_tokens(((CsParser *)parser), previous);
}

static CsGreenNode *lang_type_body_ops_invalid_member(void *parser, CsGreenNode *token) {
    return cs_base_add_error_args(((CsParser *)parser), token, CS_ERROR_ERR_InvalidMemberDecl,
                                  (CsErrorArgs){.items = {token->text}, .len = 1});
}

const CsTypeBodyOps *cs_lang_type_body_ops(void) {
    static const CsTypeBodyOps ops = {
        lang_type_body_ops_can_start,          lang_type_body_ops_terminator, lang_type_body_ops_enter_member,
        lang_type_body_ops_restore_terminator, lang_type_body_ops_member,     lang_type_body_ops_skip_members,
        lang_type_body_ops_invalid_member,
    };
    return &ops;
}

void cs_lang_skip_bad_member_list_tokens(CsParser *self, CsGreenNode **previousNode) {
    CsSyntaxBuilder *tokens = cs_list_acquire(&self->_pool);
    CsGreenNode *result = cs_parser_skip_member_tokens(self, cs_lang_using_parser_ops(), cs_lang_type_body_ops(),
                                                       cs_syntax_current_arena(), tokens, (*previousNode));
    if (!result) abort();
    (*previousNode) = result;

    cs_syntax_pool_release(&self->_pool, tokens);
}

bool cs_lang_is_possible_member_start_or_stop(CsParser *self) {
    return cs_lang_is_possible_member_start(self) ||
           cs_base_current_token(self)->kind == CS_SYNTAX_KIND_CloseBraceToken;
}

bool cs_lang_is_possible_aggregate_clause_start_or_stop(CsParser *self) {
    return cs_parser_aggregate_terminator(self, cs_lang_using_parser_ops());
}

static bool lang_constraint_parser_ops_possible_type(void *parser) {
    return cs_lang_is_possible_type(((CsParser *)parser));
}

static bool lang_constraint_parser_ops_current_token(CsParser *q) {
    return cs_base_current_token(q)->kind != CS_SYNTAX_KIND_CommaToken && !cs_lang_is_possible_attribute(q);
}

static bool lang_constraint_parser_ops_current_token_2(CsParser *q, CsSyntaxKind unused1) {
    (void)unused1;
    return cs_base_current_token(q)->kind == CS_SYNTAX_KIND_OpenBraceToken ||
           cs_lang_is_current_token_where_of_constraint_clause(q);
}

static bool lang_constraint_parser_ops_skip_base(void *data, CsGreenNode **colon, CsSyntaxBuilder *storage) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
               p, colon, storage, lang_constraint_parser_ops_current_token, lang_constraint_parser_ops_current_token_2,
               CS_SYNTAX_KIND_CommaToken, CS_SYNTAX_KIND_None) == CS_POST_SKIP_ACTION_Abort;
}

static CsGreenNode *lang_constraint_parser_ops_arguments(void *parser) {
    return cs_lang_parse_parenthesized_argument_list(((CsParser *)parser));
}

static CsGreenNode *lang_constraint_parser_ops_missing_name(void *data, uint16_t code) {
    CsParser *p = ((CsParser *)data);
    return cs_base_add_error(p, cs_lang_create_missing_identifier_name(p), ((CsErrorCode)code));
}

static CsGreenNode *lang_constraint_parser_ops_unexpected(void *data, CsGreenNode *node, CsSyntaxKind kind) {
    return cs_base_add_error_args(((CsParser *)data), node, CS_ERROR_ERR_UnexpectedToken,
                                  (CsErrorArgs){.items = {cs_kind_text(kind)}, .len = 1});
}

static CsGreenNode *lang_constraint_parser_ops_allows(void *data) {
    CsParser *p = ((CsParser *)data);
    CsSyntaxBuilder *bounds = cs_list_acquire(&p->_pool);
    CsGreenNode *result = cs_parser_allows_constraint(p, cs_lang_using_parser_ops(), cs_syntax_current_arena(), bounds);
    if (!result) abort();
    {
        CsGreenNode *return_value = result;
        cs_syntax_pool_release(&p->_pool, bounds);
        return return_value;
    }
}

static bool lang_constraint_parser_ops_true_identifier(void *parser) {
    return cs_lang_is_true_identifier(((CsParser *)parser));
}

static bool lang_constraint_parser_ops_current_token_3(CsParser *q) {
    return cs_base_current_token(q)->kind != CS_SYNTAX_KIND_CommaToken &&
           !cs_lang_is_possible_type_parameter_constraint(q);
}

static bool lang_constraint_parser_ops_current_token_4(CsParser *q, CsSyntaxKind unused1) {
    (void)unused1;
    return cs_base_current_token(q)->kind == CS_SYNTAX_KIND_OpenBraceToken ||
           cs_lang_is_current_token_where_of_constraint_clause(q);
}

static bool lang_constraint_parser_ops_skip_constraint(void *data, CsSyntaxBuilder *bounds) {
    CsParser *p = ((CsParser *)data);
    CsGreenNode *opener = NULL;
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
               p, &opener, bounds, lang_constraint_parser_ops_current_token_3,
               lang_constraint_parser_ops_current_token_4, CS_SYNTAX_KIND_CommaToken,
               CS_SYNTAX_KIND_None) == CS_POST_SKIP_ACTION_Abort;
}

static void lang_constraint_parser_ops_skip_after_constraint(void *data, CsSyntaxBuilder *bounds,
                                                             CsGreenNode *skipped) {
    cs_base_add_trailing_skipped_syntax_list(((CsParser *)data), bounds, skipped);
}

const CsConstraintParserOps *cs_lang_constraint_parser_ops(void) {
    static const CsConstraintParserOps ops = {
        lang_constraint_parser_ops_possible_type,
        lang_constraint_parser_ops_skip_base,
        lang_constraint_parser_ops_arguments,
        lang_constraint_parser_ops_missing_name,
        lang_constraint_parser_ops_unexpected,
        lang_constraint_parser_ops_allows,
        lang_constraint_parser_ops_true_identifier,
        lang_constraint_parser_ops_skip_constraint,
        lang_constraint_parser_ops_skip_after_constraint,
    };
    return &ops;
}

CsGreenNode *cs_lang_parse_base_list(CsParser *self) {
    if (cs_base_current_token(self)->kind != CS_SYNTAX_KIND_ColonToken) return NULL;
    CsSyntaxBuilder *list = cs_list_acquire(&self->_pool);
    CsGreenNode *result = cs_parser_base_list(self, cs_lang_using_parser_ops(), cs_lang_constraint_parser_ops(),
                                              cs_syntax_current_arena(), list);
    if (!result) abort();
    {
        CsGreenNode *return_value = result;
        cs_syntax_pool_release(&self->_pool, list);
        return return_value;
    }
}

bool cs_lang_is_current_token_where_of_constraint_clause(CsParser *self) {
    return cs_parser_where_clause(self, cs_lang_using_parser_ops());
}

void cs_lang_parse_type_parameter_constraint_clauses(CsParser *self, CsSyntaxBuilder *list) {
    if (cs_base_current_token(self)->contextual_kind != CS_SYNTAX_KIND_WhereKeyword) return;
    CsSyntaxBuilder *bounds = cs_list_acquire(&self->_pool);
    if (!cs_parser_constraint_clauses(self, cs_lang_using_parser_ops(), cs_lang_constraint_parser_ops(),
                                      cs_syntax_current_arena(), list, bounds,
                                      ((self->_termState & CS_TERMINATOR_STATE_IsEndOfTypeSignature) != 0)))
        abort();

    cs_syntax_pool_release(&self->_pool, bounds);
}

bool cs_lang_is_possible_type_parameter_constraint(CsParser *self) {
    return cs_parser_possible_constraint(self, cs_lang_using_parser_ops(), cs_lang_constraint_parser_ops());
}

bool cs_lang_is_possible_member_start(CsParser *self) {
    return cs_lang_can_start_member(cs_base_current_token(self)->kind);
}
