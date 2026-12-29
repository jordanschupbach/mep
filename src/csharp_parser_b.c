// C# syntax parser. Based on Roslyn (MIT, .NET Foundation and Contributors).
#include "csharp_parser_internal.h"

typedef struct {
    CsParser *parser;
    CsSyntaxBuilder *modifiers;
} IncompleteMemberContext;
typedef struct {
    CsParser *parser;
    CsAccessorDeclaringKind kind;
} AccessorParseContext;
bool cs_lang_can_start_member(CsSyntaxKind kind) {
    return cs_member_can_start(kind);
}

bool cs_lang_is_type_declaration_start(CsParser *self) {
    return cs_member_type_start(self, cs_lang_using_parser_ops());
}

static CsGreenNode *lang_parse_member_declaration_parse_member_declaration(CsParser *self) {
    return cs_lang_parse_member_declaration_in_type(self, CS_SYNTAX_KIND_StructDeclaration);
}

static CsGreenNode *lang_parse_member_declaration_incomplete_member(CsParser *self) {
    return cs_factory_make_IncompleteMember(NULL, NULL, cs_lang_create_missing_identifier_name(self));
}

CsGreenNode *cs_lang_parse_member_declaration(CsParser *self) {
    // Use a parent kind that causes inclusion of only member declarations that could appear in a struct
    // e.g. including fixed member declarations, but not statements.

    return cs_lang_parse_with_stack_guard(self, lang_parse_member_declaration_parse_member_declaration,
                                          lang_parse_member_declaration_incomplete_member);
}

CsGreenNode *cs_lang_parse_member_declaration_or_statement(CsParser *self, CsSyntaxKind parentKind) {
    self->_recursionDepth++;
    if (!cs_check_depth(self)) return cs_missing_token(CS_SYNTAX_KIND_IdentifierToken);
    CsGreenNode *result = cs_lang_parse_member_declaration_or_statement_core(self, parentKind);
    self->_recursionDepth--;
    return result;
}

static CsGreenNode *try_local(CsParser *self, CsGreenNode *attributes, CsSyntaxKind declarationKind) {
    // We are implicitly in an async context
    CsParserSyntaxContextResetter _ = cs_context_save(self, true, -1, -1, -1);
    int lastTokenPosition = -1;
    cs_base_is_making_progress(self, &lastTokenPosition, true);
    CsGreenNode *topLevelStatement = cs_lang_parse_local_declaration_statement(self, attributes);
    if (topLevelStatement != NULL && topLevelStatement->kind == declarationKind &&
        cs_base_is_making_progress(self, &lastTokenPosition, false)) {
        {
            CsGreenNode *return_value = cs_factory_make_GlobalStatement(NULL, NULL, topLevelStatement);
            cs_context_restore(&_);
            return return_value;
        }
    }
    {
        CsGreenNode *return_value = NULL;
        cs_context_restore(&_);
        return return_value;
    }
}
static CsGreenNode *try_statement(CsParser *self, CsGreenNode *attributes, CsResetPoint *afterAttributesPoint) {
    CsDisposableResetPoint resetOnFailurePoint = cs_checkpoint(self, false);
    cs_lang_reset(self, afterAttributesPoint);
    if (cs_lang_is_possible_statement(self)) {
        CsTerminatorState saveTerm = self->_termState;
        self->_termState |= CS_TERMINATOR_STATE_IsPossibleStatementStartOrStop;
        // partial statements can abort if a new statement starts
        // We are implicitly in an async context
        CsParserSyntaxContextResetter _ = cs_context_save(self, true, -1, -1, -1);
        CsGreenNode *statement = cs_lang_parse_statement_core(self, attributes, true);
        self->_termState = saveTerm;
        if (statement != NULL) {
            {
                CsGreenNode *return_value = cs_factory_make_GlobalStatement(NULL, NULL, statement);
                cs_context_restore(&_);
                cs_checkpoint_free(&resetOnFailurePoint);
                return return_value;
            }
        }
        cs_context_restore(&_);
    }
    cs_checkpoint_reset(&resetOnFailurePoint);
    {
        CsGreenNode *return_value = NULL;
        cs_checkpoint_free(&resetOnFailurePoint);
        return return_value;
    }
}
static CsGreenNode *try_local_from(CsParser *self, CsGreenNode *attributes, CsSyntaxKind declarationKind,
                                   CsResetPoint *startPoint) {
    CsDisposableResetPoint resetOnFailurePoint = cs_checkpoint(self, false);
    cs_lang_reset(self, startPoint);
    {
        CsGreenNode *res = try_local(self, attributes, declarationKind);
        if (res) {
            {
                CsGreenNode *return_value = res;
                cs_checkpoint_free(&resetOnFailurePoint);
                return return_value;
            }
        }
    }
    cs_checkpoint_reset(&resetOnFailurePoint);
    {
        CsGreenNode *return_value = NULL;
        cs_checkpoint_free(&resetOnFailurePoint);
        return return_value;
    }
}
static bool followed_by_using(CsParser *self) {
    switch (cs_member_using_start(self, cs_lang_using_parser_ops())) {
        case CS_USING_PLAIN: return !cs_lang_is_possible_top_level_using_local_declaration_statement(self);
        case CS_USING_GLOBAL: {
            CsDisposableResetPoint reset = cs_checkpoint(self, true);
            cs_base_eat_token(self);
            {
                bool return_value = !cs_lang_is_possible_top_level_using_local_declaration_statement(self);
                cs_checkpoint_free(&reset);
                return return_value;
            }
        }
        case CS_USING_NONE: return false;
    }
    return false;
}

typedef struct {
    CsParser *parser;
    CsGreenNode *attributes;
} LangParseMemberDeclarationOrStatementCoreContext;

static bool lang_parse_member_declaration_or_statement_core_anonymous_delegate(void *data) {
    return cs_lang_is_anonymous_delegate_expression(((LangParseMemberDeclarationOrStatementCoreContext *)data)->parser);
}

static bool lang_parse_member_declaration_or_statement_core_new_expression(void *data) {
    return cs_lang_is_possible_new_expression(((LangParseMemberDeclarationOrStatementCoreContext *)data)->parser);
}

static CsGreenNode *lang_parse_member_declaration_or_statement_core_statement(void *data, CsTopStatement production) {
    LangParseMemberDeclarationOrStatementCoreContext *c = ((LangParseMemberDeclarationOrStatementCoreContext *)data);
    switch (production) {
        case CS_TOP_UNSAFE: return cs_lang_parse_unsafe_statement(c->parser, c->attributes);
        case CS_TOP_FIXED: return cs_lang_parse_fixed_statement(c->parser, c->attributes);
        case CS_TOP_EXPRESSION: return cs_lang_parse_expression_statement(c->parser, c->attributes);
    }
    return NULL;
}

typedef struct {
    CsParser *parser;
    CsGreenNode *attributes;
    CsSyntaxBuilder *modifiers;
    CsSyntaxKind parent;
    CsResetPoint *afterAttributes;
} LangParseMemberDeclarationOrStatementCoreDeclarationContext;

static CsGreenNode *lang_parse_member_declaration_or_statement_core_local(void *data, CsSyntaxKind kind) {
    LangParseMemberDeclarationOrStatementCoreDeclarationContext *c =
        ((LangParseMemberDeclarationOrStatementCoreDeclarationContext *)data);
    return try_local_from(c->parser, c->attributes, kind, c->afterAttributes);
}

static CsGreenNode *lang_parse_member_declaration_or_statement_core_conversion(void *data) {
    LangParseMemberDeclarationOrStatementCoreDeclarationContext *c =
        ((LangParseMemberDeclarationOrStatementCoreDeclarationContext *)data);
    return cs_lang_try_parse_conversion_operator_declaration(c->parser, c->attributes, c->modifiers);
}

static CsGreenNode *lang_parse_member_declaration_or_statement_core_declaration(void *data,
                                                                                CsTopDeclaration production) {
    LangParseMemberDeclarationOrStatementCoreDeclarationContext *c =
        ((LangParseMemberDeclarationOrStatementCoreDeclarationContext *)data);
    CsParser *p = c->parser;
    switch (production) {
        case CS_TOP_CONSTANT:
            return cs_lang_parse_constant_field_declaration(p, c->attributes, c->modifiers, c->parent);
        case CS_TOP_EVENT: return cs_lang_parse_event_declaration(p, c->attributes, c->modifiers, c->parent);
        case CS_TOP_BUFFER:
            return cs_lang_parse_fixed_size_buffer_declaration(p, c->attributes, c->modifiers, c->parent);
        case CS_TOP_NAMESPACE: return cs_lang_parse_namespace_declaration(p, c->attributes, c->modifiers);
        case CS_TOP_TYPE: return cs_lang_parse_type_declaration(p, c->attributes, c->modifiers);
    }
    return NULL;
}

typedef struct {
    LangParseMemberDeclarationOrStatementCoreDeclarationContext *declaration;
    CsResetPoint *afterType;
} LangParseMemberDeclarationOrStatementCoreTypedContext;

static CsGreenNode *lang_parse_member_declaration_or_statement_core_parse(void *data, CsNestedProduction production,
                                                                          CsGreenNode *memberType, CsNestedName name) {
    LangParseMemberDeclarationOrStatementCoreDeclarationContext *c =
        ((LangParseMemberDeclarationOrStatementCoreTypedContext *)data)->declaration;
    CsParser *p = c->parser;
    switch (production) {
        case CS_NESTED_OPERATOR:
            return cs_lang_parse_operator_declaration(p, c->attributes, c->modifiers, memberType, name.qualifier);
        case CS_NESTED_FIELD:
            return cs_lang_parse_normal_field_declaration(p, c->attributes, c->modifiers, memberType, c->parent);
        case CS_NESTED_METHOD:
            return cs_lang_parse_method_declaration(p, c->attributes, c->modifiers, memberType, name.qualifier,
                                                    name.identifier, name.type_parameters);
        default: return NULL;
    }
}

static bool lang_parse_member_declaration_or_statement_core_misplaced_modifier(void *data, CsGreenNode *memberType,
                                                                               CsGreenNode **output) {
    LangParseMemberDeclarationOrStatementCoreDeclarationContext *c =
        ((LangParseMemberDeclarationOrStatementCoreTypedContext *)data)->declaration;
    return cs_lang_is_misplaced_modifier(c->parser, c->modifiers, c->attributes, memberType, output);
}

static bool lang_parse_member_declaration_or_statement_core_operator_start(void *data, CsGreenNode **qualifier) {
    return cs_lang_is_operator_start(
        ((LangParseMemberDeclarationOrStatementCoreTypedContext *)data)->declaration->parser, qualifier, true);
}

static void lang_parse_member_declaration_or_statement_core_member_name(void *data, CsNestedName *name) {
    cs_lang_parse_member_name(((LangParseMemberDeclarationOrStatementCoreTypedContext *)data)->declaration->parser,
                              &name->qualifier, &name->identifier, &name->type_parameters, false);
}

static bool lang_parse_member_declaration_or_statement_core_incomplete(void *data, CsGreenNode *memberType,
                                                                       CsNestedName name, CsGreenNode **output) {
    LangParseMemberDeclarationOrStatementCoreDeclarationContext *c =
        ((LangParseMemberDeclarationOrStatementCoreTypedContext *)data)->declaration;
    return cs_lang_is_none_or_incomplete_member(c->parser, c->parent, c->attributes, c->modifiers, memberType,
                                                name.qualifier, name.identifier, name.type_parameters, output);
}

static bool lang_parse_member_declaration_or_statement_core_reconsider_async(void *data, CsGreenNode **memberType,
                                                                             CsNestedName name) {
    LangParseMemberDeclarationOrStatementCoreTypedContext *c =
        ((LangParseMemberDeclarationOrStatementCoreTypedContext *)data);
    return cs_lang_reconsidered_type_as_async_modifier(c->declaration->parser, &c->declaration->modifiers, memberType,
                                                       c->afterType, &name.qualifier, &name.identifier,
                                                       &name.type_parameters);
}

static bool lang_parse_member_declaration_or_statement_core_property_or_indexer(void *data, CsGreenNode *memberType,
                                                                                CsNestedName name,
                                                                                CsGreenNode **output) {
    LangParseMemberDeclarationOrStatementCoreDeclarationContext *c =
        ((LangParseMemberDeclarationOrStatementCoreTypedContext *)data)->declaration;
    return cs_lang_try_parse_indexer_or_property_declaration(c->parser, c->attributes, c->modifiers, memberType,
                                                             name.qualifier, name.identifier, name.type_parameters,
                                                             output);
}

static bool lang_parse_member_declaration_or_statement_core_operator_probe(void *data) {
    CsGreenNode *ignored = NULL;
    return cs_lang_is_operator_start(
        ((LangParseMemberDeclarationOrStatementCoreTypedContext *)data)->declaration->parser, &ignored, false);
}

static CsGreenNode *lang_parse_member_declaration_or_statement_core_regular_statement(void *data) {
    LangParseMemberDeclarationOrStatementCoreTypedContext *c =
        ((LangParseMemberDeclarationOrStatementCoreTypedContext *)data);
    CsParser *p = c->declaration->parser;
    cs_lang_reset(p, c->declaration->afterAttributes);
    const CsSyntaxKind kind = cs_base_current_token(p)->kind;
    if (kind != CS_SYNTAX_KIND_CloseBraceToken && kind != CS_SYNTAX_KIND_EndOfFileToken &&
        cs_lang_is_possible_statement(p)) {
        const CsTerminatorState saved = p->_termState;
        p->_termState |= CS_TERMINATOR_STATE_IsPossibleStatementStartOrStop;
        CsParserSyntaxContextResetter reset = cs_context_save(p, true, -1, -1, -1);
        CsGreenNode *statement = cs_lang_parse_statement_core(p, c->declaration->attributes, true);
        p->_termState = saved;
        if (cs_member_accept_top_statement(statement, ((unsigned)CS_FIELD_Expression),
                                           ((unsigned)CS_FIELD_SemicolonToken), ((unsigned)CS_FIELD_UsingKeyword))) {
            CsGreenNode *return_value = cs_factory_make_GlobalStatement(NULL, NULL, statement);
            cs_context_restore(&reset);
            return return_value;
        }
        cs_context_restore(&reset);
    }
    cs_lang_reset(p, c->afterType);
    return NULL;
}

static CsGreenNode *lang_parse_member_declaration_or_statement_core_field_local(void *data, bool refType) {
    LangParseMemberDeclarationOrStatementCoreTypedContext *c =
        ((LangParseMemberDeclarationOrStatementCoreTypedContext *)data);
    CsParser *p = c->declaration->parser;
    const CsTerminatorState saved = p->_termState;
    p->_termState |= CS_TERMINATOR_STATE_IsPossibleStatementStartOrStop;
    cs_lang_reset(p, c->declaration->afterAttributes);
    {
        CsGreenNode *result = try_local(p, c->declaration->attributes, CS_SYNTAX_KIND_LocalDeclarationStatement);
        if (result) return result;
    }
    cs_lang_reset(p, c->afterType);
    if (refType) p->_termState = saved;
    return NULL;
}

static bool lang_parse_member_declaration_or_statement_core_using_directive(void *data) {
    LangParseMemberDeclarationOrStatementCoreDeclarationContext *c =
        ((LangParseMemberDeclarationOrStatementCoreTypedContext *)data)->declaration;
    return followed_by_using(c->parser);
}

static CsGreenNode *lang_parse_member_declaration_or_statement_core_local_2(void *data, CsSyntaxKind kind) {
    LangParseMemberDeclarationOrStatementCoreDeclarationContext *c =
        ((LangParseMemberDeclarationOrStatementCoreTypedContext *)data)->declaration;
    return try_local_from(c->parser, c->attributes, kind, c->afterAttributes);
}

static CsGreenNode *lang_parse_member_declaration_or_statement_core_statement_retry(void *data) {
    LangParseMemberDeclarationOrStatementCoreDeclarationContext *c =
        ((LangParseMemberDeclarationOrStatementCoreTypedContext *)data)->declaration;
    return try_statement(c->parser, c->attributes, c->afterAttributes);
}

CsGreenNode *cs_lang_parse_member_declaration_or_statement_core(CsParser *self, CsSyntaxKind parentKind) {
    // "top-level" expressions and statements should never occur inside an asynchronous context
    // (IsIncrementalAndFactoryContextMatches && CanReuseMemberDeclaration(...): no incremental parsing.)
    CsTerminatorState saveTermState = self->_termState;
    CsGreenNode *attributes = cs_lang_parse_statement_attribute_declarations(self);
    bool haveAttributes = cs_list_count(attributes) > 0;
    CsResetPoint afterAttributesPoint = cs_lang_get_reset_point(self);
    CsSyntaxBuilder *modifiers = cs_list_acquire(&self->_pool);
    // try { ... } finally { _pool.Free(modifiers); _termState = saveTermState; Release(ref afterAttributesPoint); }
    {
        CsParserSyntaxContextResetter reset = cs_context_save(self, true, -1, -1, -1);
        LangParseMemberDeclarationOrStatementCoreContext context = {self, attributes};
        static const CsTopStatementOps ops = {
            lang_parse_member_declaration_or_statement_core_anonymous_delegate,
            lang_parse_member_declaration_or_statement_core_new_expression,
            lang_parse_member_declaration_or_statement_core_statement,
        };
        {
            CsGreenNode *statement = cs_member_top_statement(self, cs_lang_using_parser_ops(), &ops, &context);
            if (statement) {
                CsGreenNode *return_value = statement;
                cs_context_restore(&reset);
                cs_syntax_pool_release(&self->_pool, modifiers);
                self->_termState = saveTermState;
                cs_lang_release(self, &afterAttributesPoint);
                return return_value;
            }
        }
        cs_context_restore(&reset);
    }
    // All modifiers that might start an expression are processed above.
    bool isPossibleTypeDeclaration = false;
    cs_lang_parse_modifiers(self, modifiers, false, true, &isPossibleTypeDeclaration);
    bool haveModifiers = (((int)modifiers->count) > 0);
    CsGreenNode *result = NULL;
    LangParseMemberDeclarationOrStatementCoreDeclarationContext declarationContext = {
        self, attributes, modifiers, parentKind, &afterAttributesPoint};
    static const CsTopDeclarationOps declarationOps = {
        lang_parse_member_declaration_or_statement_core_local,
        lang_parse_member_declaration_or_statement_core_conversion,
        lang_parse_member_declaration_or_statement_core_declaration,
    };
    if (cs_member_top_declaration(self, cs_lang_using_parser_ops(), &declarationOps, &declarationContext,
                                  haveAttributes || haveModifiers, isPossibleTypeDeclaration, &result)) {
        CsGreenNode *return_value = result;
        cs_syntax_pool_release(&self->_pool, modifiers);
        self->_termState = saveTermState;
        cs_lang_release(self, &afterAttributesPoint);
        return return_value;
    }
    CsGreenNode *type = cs_lang_parse_return_type(self);
    CsResetPoint afterTypeResetPoint = cs_lang_get_reset_point(self);
    // try { ... } finally { Release(ref afterTypeResetPoint); }
    LangParseMemberDeclarationOrStatementCoreTypedContext typed = {&declarationContext, &afterTypeResetPoint};
    static const CsNestedMemberOps memberOps = {
        NULL,
        lang_parse_member_declaration_or_statement_core_parse,
        NULL,
        NULL,
        lang_parse_member_declaration_or_statement_core_misplaced_modifier,
        lang_parse_member_declaration_or_statement_core_operator_start,
        lang_parse_member_declaration_or_statement_core_member_name,
        lang_parse_member_declaration_or_statement_core_incomplete,
        lang_parse_member_declaration_or_statement_core_reconsider_async,
        lang_parse_member_declaration_or_statement_core_property_or_indexer,
    };
    static const CsTopTypedOps typedOps = {
        lang_parse_member_declaration_or_statement_core_operator_probe,
        lang_parse_member_declaration_or_statement_core_regular_statement,
        lang_parse_member_declaration_or_statement_core_field_local,
        lang_parse_member_declaration_or_statement_core_using_directive,
        lang_parse_member_declaration_or_statement_core_local_2,
        lang_parse_member_declaration_or_statement_core_statement_retry,
    };
    {
        CsGreenNode *return_value = cs_member_top_typed(self, cs_lang_using_parser_ops(), &memberOps, &typedOps, &typed,
                                                        type, haveAttributes, haveModifiers);
        cs_lang_release(self, &afterTypeResetPoint);

        cs_syntax_pool_release(&self->_pool, modifiers);
        self->_termState = saveTermState;
        cs_lang_release(self, &afterAttributesPoint);
        return return_value;
    }
}

static bool lang_incomplete_member_ops_diagnose(void *data, CsGreenNode *node) {
    (void)data;
    return cs_lang_contains_error_diagnostic(node);
}

static CsGreenNode *lang_incomplete_member_ops_namespace_error(void *data) {
    return cs_list_build(((IncompleteMemberContext *)data)->modifiers);
}

static CsGreenNode *lang_incomplete_member_ops_add_error(void *data, CsGreenNode *node, const CsGreenNode *token,
                                                         uint16_t code, int offset, int width) {
    return cs_base_add_error_span(((IncompleteMemberContext *)data)->parser, node, offset, width, ((CsErrorCode)code),
                                  (CsErrorArgs){.items = {token->text}, .len = 1});
}

static CsGreenNode *lang_incomplete_member_ops_add_error_to_last_token(void *data, CsGreenNode *node) {
    return cs_base_add_error_to_last_token(((IncompleteMemberContext *)data)->parser, node,
                                           CS_ERROR_ERR_NamespaceUnexpected);
}

const CsIncompleteMemberOps *cs_lang_incomplete_member_ops(void) {
    static const CsIncompleteMemberOps ops = {
        ((unsigned)CS_FIELD_Type),
        ((unsigned)CS_FIELD_Identifier),
        lang_incomplete_member_ops_diagnose,
        lang_incomplete_member_ops_namespace_error,
        lang_incomplete_member_ops_add_error,
        lang_incomplete_member_ops_add_error_to_last_token,
    };
    return &ops;
}

bool cs_lang_is_misplaced_modifier(CsParser *self, CsSyntaxBuilder *modifiers, CsGreenNode *attributes,
                                   CsGreenNode *type, CsGreenNode **result) {
    IncompleteMemberContext context = {self, modifiers};
    const CsMemberHeader header = {attributes, modifiers, type, NULL, NULL, NULL};
    return cs_member_misplaced_modifier(self, cs_lang_using_parser_ops(), cs_lang_incomplete_member_ops(), &context,
                                        &header, result);
}

bool cs_lang_is_none_or_incomplete_member(CsParser *self, CsSyntaxKind parentKind, CsGreenNode *attributes,
                                          CsSyntaxBuilder *modifiers, CsGreenNode *type,
                                          CsGreenNode *explicitInterfaceOpt, CsGreenNode *identifierOrThisOpt,
                                          CsGreenNode *typeParameterListOpt, CsGreenNode **result) {
    IncompleteMemberContext context = {self, modifiers};
    const CsMemberHeader header = {attributes,           modifiers,           type,
                                   explicitInterfaceOpt, identifierOrThisOpt, typeParameterListOpt};
    return cs_member_incomplete(self, cs_lang_using_parser_ops(), cs_lang_incomplete_member_ops(), &context, &header,
                                parentKind, result);
}

bool cs_lang_reconsidered_type_as_async_modifier(CsParser *self, CsSyntaxBuilder **modifiers, CsGreenNode **type,
                                                 CsResetPoint *afterTypeResetPoint, CsGreenNode **explicitInterfaceOpt,
                                                 CsGreenNode **identifierOrThisOpt,
                                                 CsGreenNode **typeParameterListOpt) {
    CsGreenNode *token =
        cs_member_async_token((*type), (*identifierOrThisOpt), (*typeParameterListOpt),
                              cs_base_current_token(self)->kind, (*modifiers), ((unsigned)CS_FIELD_Identifier));
    if (!token) return false;
    cs_list_add((*modifiers), cs_base_convert_to_keyword(token));
    cs_lang_reset(self, afterTypeResetPoint);
    (*explicitInterfaceOpt) = NULL;
    (*identifierOrThisOpt) = NULL;
    (*typeParameterListOpt) = NULL;
    cs_lang_release(self, afterTypeResetPoint);
    (*type) = cs_lang_parse_return_type(self);
    (*afterTypeResetPoint) = cs_lang_get_reset_point(self);
    return true;
}

bool cs_lang_try_parse_indexer_or_property_declaration(CsParser *self, CsGreenNode *attributes,
                                                       CsSyntaxBuilder *modifiers, CsGreenNode *type,
                                                       CsGreenNode *explicitInterfaceOpt,
                                                       CsGreenNode *identifierOrThisOpt,
                                                       CsGreenNode *typeParameterListOpt, CsGreenNode **result) {
    switch (cs_member_property_production(self, cs_lang_using_parser_ops(), identifierOrThisOpt)) {
        case CS_PROPERTY_INDEXER:
            (*result) = cs_lang_parse_indexer_declaration(self, attributes, modifiers, type, explicitInterfaceOpt,
                                                          identifierOrThisOpt, typeParameterListOpt);
            return true;
        case CS_PROPERTY_DECLARATION:
            if (!identifierOrThisOpt)
                identifierOrThisOpt =
                    cs_base_add_error(self, cs_lang_create_missing_identifier_token(), CS_ERROR_ERR_IdentifierExpected);
            (*result) = cs_lang_parse_property_declaration(self, attributes, modifiers, type, explicitInterfaceOpt,
                                                           identifierOrThisOpt, typeParameterListOpt);
            return true;
        case CS_PROPERTY_NONE: (*result) = NULL; return false;
    }
    return false;
}

bool cs_lang_is_start_of_property_body(CsParser *self, int index) {
    return cs_member_property_body(self, cs_lang_using_parser_ops(), index);
}

CsGreenNode *cs_lang_parse_member_declaration_in_type(CsParser *self, CsSyntaxKind parentKind) {
    self->_recursionDepth++;
    if (!cs_check_depth(self)) return cs_missing_token(CS_SYNTAX_KIND_IdentifierToken);
    CsGreenNode *result = cs_lang_parse_member_declaration_core(self, parentKind);
    self->_recursionDepth--;
    return result;
}

typedef struct {
    CsParser *parser;
    CsSyntaxKind parent;
    CsSyntaxBuilder *modifiers;
    CsGreenNode *attributes;
    CsResetPoint afterType;
    bool saved;
} LangParseMemberDeclarationCoreContext;

static void lang_parse_member_declaration_core_attributes_and_modifiers(void *data, bool *possibleType) {
    LangParseMemberDeclarationCoreContext *c = ((LangParseMemberDeclarationCoreContext *)data);
    c->attributes = cs_lang_parse_attribute_declarations(c->parser, false);
    cs_lang_parse_modifiers(c->parser, c->modifiers, false, false, possibleType);
}

static CsGreenNode *lang_parse_member_declaration_core_parse(void *data, CsNestedProduction production,
                                                             CsGreenNode *type, CsNestedName name) {
    LangParseMemberDeclarationCoreContext *c = ((LangParseMemberDeclarationCoreContext *)data);
    CsParser *p = c->parser;
    switch (production) {
        case CS_NESTED_EXTENSION: return cs_lang_parse_main_type_declaration(p, c->attributes, c->modifiers);
        case CS_NESTED_CONSTRUCTOR: return cs_lang_parse_constructor_declaration(p, c->attributes, c->modifiers);
        case CS_NESTED_DESTRUCTOR: return cs_lang_parse_destructor_declaration(p, c->attributes, c->modifiers);
        case CS_NESTED_CONSTANT:
            return cs_lang_parse_constant_field_declaration(p, c->attributes, c->modifiers, c->parent);
        case CS_NESTED_EVENT: return cs_lang_parse_event_declaration(p, c->attributes, c->modifiers, c->parent);
        case CS_NESTED_FIXED:
            return cs_lang_parse_fixed_size_buffer_declaration(p, c->attributes, c->modifiers, c->parent);
        case CS_NESTED_TYPE: return cs_lang_parse_type_declaration(p, c->attributes, c->modifiers);
        case CS_NESTED_OPERATOR:
            return cs_lang_parse_operator_declaration(p, c->attributes, c->modifiers, type, name.qualifier);
        case CS_NESTED_FIELD:
            return cs_lang_parse_normal_field_declaration(p, c->attributes, c->modifiers, type, c->parent);
        case CS_NESTED_METHOD:
            return cs_lang_parse_method_declaration(p, c->attributes, c->modifiers, type, name.qualifier,
                                                    name.identifier, name.type_parameters);
    }
    return NULL;
}

static CsGreenNode *lang_parse_member_declaration_core_conversion(void *data) {
    LangParseMemberDeclarationCoreContext *c = ((LangParseMemberDeclarationCoreContext *)data);
    return cs_lang_try_parse_conversion_operator_declaration(c->parser, c->attributes, c->modifiers);
}

static CsGreenNode *lang_parse_member_declaration_core_return_type(void *data) {
    LangParseMemberDeclarationCoreContext *c = ((LangParseMemberDeclarationCoreContext *)data);
    CsGreenNode *type = cs_lang_parse_return_type(c->parser);
    c->saved = true;
    c->afterType = cs_lang_get_reset_point(c->parser);
    return type;
}

static bool lang_parse_member_declaration_core_misplaced_modifier(void *data, CsGreenNode *type, CsGreenNode **result) {
    LangParseMemberDeclarationCoreContext *c = ((LangParseMemberDeclarationCoreContext *)data);
    return cs_lang_is_misplaced_modifier(c->parser, c->modifiers, c->attributes, type, result);
}

static bool lang_parse_member_declaration_core_operator_start(void *data, CsGreenNode **qualifier) {
    return cs_lang_is_operator_start(((LangParseMemberDeclarationCoreContext *)data)->parser, qualifier, true);
}

static void lang_parse_member_declaration_core_member_name(void *data, CsNestedName *name) {
    cs_lang_parse_member_name(((LangParseMemberDeclarationCoreContext *)data)->parser, &name->qualifier,
                              &name->identifier, &name->type_parameters, false);
}

static bool lang_parse_member_declaration_core_incomplete(void *data, CsGreenNode *type, CsNestedName name,
                                                          CsGreenNode **result) {
    LangParseMemberDeclarationCoreContext *c = ((LangParseMemberDeclarationCoreContext *)data);
    return cs_lang_is_none_or_incomplete_member(c->parser, c->parent, c->attributes, c->modifiers, type, name.qualifier,
                                                name.identifier, name.type_parameters, result);
}

static bool lang_parse_member_declaration_core_reconsider_async(void *data, CsGreenNode **type, CsNestedName name) {
    LangParseMemberDeclarationCoreContext *c = ((LangParseMemberDeclarationCoreContext *)data);
    return cs_lang_reconsidered_type_as_async_modifier(c->parser, &c->modifiers, type, &c->afterType, &name.qualifier,
                                                       &name.identifier, &name.type_parameters);
}

static bool lang_parse_member_declaration_core_property_or_indexer(void *data, CsGreenNode *type, CsNestedName name,
                                                                   CsGreenNode **result) {
    LangParseMemberDeclarationCoreContext *c = ((LangParseMemberDeclarationCoreContext *)data);
    return cs_lang_try_parse_indexer_or_property_declaration(
        c->parser, c->attributes, c->modifiers, type, name.qualifier, name.identifier, name.type_parameters, result);
}

CsGreenNode *cs_lang_parse_member_declaration_core(CsParser *self, CsSyntaxKind parentKind) {
    LangParseMemberDeclarationCoreContext context = {
        .parser = self, .parent = parentKind, .modifiers = cs_list_acquire(&self->_pool)};
    const CsTerminatorState saved = self->_termState;
    static const CsNestedMemberOps ops = {
        lang_parse_member_declaration_core_attributes_and_modifiers,
        lang_parse_member_declaration_core_parse,
        lang_parse_member_declaration_core_conversion,
        lang_parse_member_declaration_core_return_type,
        lang_parse_member_declaration_core_misplaced_modifier,
        lang_parse_member_declaration_core_operator_start,
        lang_parse_member_declaration_core_member_name,
        lang_parse_member_declaration_core_incomplete,
        lang_parse_member_declaration_core_reconsider_async,
        lang_parse_member_declaration_core_property_or_indexer,
    };
    {
        CsGreenNode *return_value = cs_member_nested(self, cs_lang_using_parser_ops(), &ops, &context);
        if (context.saved) cs_lang_release(self, &context.afterType);
        cs_syntax_pool_release(&self->_pool, context.modifiers);
        self->_termState = saved;
        return return_value;
    }
}

bool cs_lang_is_extension_container_start(CsParser *self) {
    return cs_member_extension_start(cs_base_current_token(self));
}

bool cs_lang_is_field_declaration(CsParser *self, bool isEvent, bool isGlobalScriptLevel) {
    return cs_member_field_start(self, cs_lang_using_parser_ops(), isEvent, isGlobalScriptLevel);
}

bool cs_lang_is_operator_keyword(CsParser *self) {
    return cs_member_operator_keyword(cs_base_current_token(self)->kind);
}

bool cs_lang_is_complete(CsGreenNode *node) {
    return cs_member_complete(node);
}

static void lang_member_body_ops_constructor_signature(void *data) {
    ((CsParser *)data)->_termState |= CS_TERMINATOR_STATE_IsEndOfMethodSignature;
}

static CsGreenNode *lang_member_body_ops_parameters(void *data) {
    return cs_lang_parse_parenthesized_parameter_list(((CsParser *)data), false);
}

static CsGreenNode *lang_member_body_ops_eat_as(void *data, CsSyntaxKind kind) {
    return cs_base_eat_token_as_kind(((CsParser *)data), kind);
}

static CsGreenNode *lang_member_body_ops_expected_this(void *data) {
    return cs_base_eat_token_error(((CsParser *)data), CS_SYNTAX_KIND_ThisKeyword, CS_ERROR_ERR_ThisOrBaseExpected,
                                   true);
}

static CsGreenNode *lang_member_body_ops_eat_with_diagnostic(void *data, CsSyntaxKind kind, bool report) {
    return cs_base_eat_token_report(((CsParser *)data), kind, report);
}

static CsGreenNode *lang_member_body_ops_arguments(void *data) {
    return cs_lang_parse_parenthesized_argument_list(((CsParser *)data));
}

static CsGreenNode *lang_member_body_ops_block(void *data) {
    return cs_lang_parse_method_or_accessor_body_block(((CsParser *)data), NULL, false);
}

static CsGreenNode *lang_member_body_ops_arrow(void *data) {
    return cs_lang_parse_arrow_expression_clause(((CsParser *)data));
}

static CsGreenNode *lang_member_body_ops_unexpected_semicolon(void *data) {
    return cs_base_eat_token_with_prejudice(((CsParser *)data), CS_ERROR_ERR_UnexpectedSemicolon, (CsErrorArgs){0});
}

const CsMemberBodyOps *cs_lang_member_body_ops(void) {
    static const CsMemberBodyOps ops = {
        lang_member_body_ops_constructor_signature,
        lang_member_body_ops_parameters,
        lang_member_body_ops_eat_as,
        lang_member_body_ops_expected_this,
        lang_member_body_ops_eat_with_diagnostic,
        lang_member_body_ops_arguments,
        lang_member_body_ops_block,
        lang_member_body_ops_arrow,
        lang_member_body_ops_unexpected_semicolon,
    };
    return &ops;
}

CsGreenNode *cs_lang_parse_constructor_declaration(CsParser *self, CsGreenNode *attributes,
                                                   CsSyntaxBuilder *modifiers) {
    const CsTerminatorState saved = self->_termState;
    CsGreenNode *node = cs_member_constructor(self, cs_lang_using_parser_ops(), cs_lang_member_body_ops(),
                                              cs_syntax_current_arena(), attributes, modifiers);
    if (!node) abort();
    {
        CsGreenNode *return_value = node;
        self->_termState = saved;
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_constructor_initializer(CsParser *self) {
    return cs_member_constructor_initializer(self, cs_lang_using_parser_ops(), cs_lang_member_body_ops());
}

CsGreenNode *cs_lang_parse_destructor_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers) {
    CsGreenNode *node = cs_member_destructor(self, cs_lang_using_parser_ops(), cs_lang_member_body_ops(),
                                             cs_syntax_current_arena(), attributes, modifiers);
    if (!node) abort();
    return node;
}

void cs_lang_parse_block_and_expression_bodies_with_semicolon(CsParser *self, CsGreenNode **blockBody,
                                                              CsGreenNode **expressionBody, CsGreenNode **semicolon,
                                                              bool parseSemicolonAfterBlock) {
    const CsMemberBody body =
        cs_member_body(self, cs_lang_using_parser_ops(), cs_lang_member_body_ops(), parseSemicolonAfterBlock);
    (*blockBody) = body.block;
    (*expressionBody) = body.expression;
    (*semicolon) = body.semicolon;
}

bool cs_lang_is_end_of_type_parameter_list(CsParser *self) {
    return cs_member_type_parameter_end(self, cs_lang_using_parser_ops());
}

bool cs_lang_is_end_of_method_signature(CsParser *self) {
    return cs_base_current_token(self)->kind == CS_SYNTAX_KIND_SemicolonToken ||
           cs_base_current_token(self)->kind == CS_SYNTAX_KIND_OpenBraceToken;
}

bool cs_lang_is_end_of_type_signature(CsParser *self) {
    return cs_base_current_token(self)->kind == CS_SYNTAX_KIND_SemicolonToken ||
           cs_base_current_token(self)->kind == CS_SYNTAX_KIND_OpenBraceToken;
}

bool cs_lang_is_end_of_name_in_explicit_interface(CsParser *self) {
    return cs_base_current_token(self)->kind == CS_SYNTAX_KIND_DotToken ||
           cs_base_current_token(self)->kind == CS_SYNTAX_KIND_ColonColonToken;
}

bool cs_lang_is_end_of_function_pointer_parameter_list(CsParser *self, bool errored) {
    return cs_base_current_token(self)->kind ==
           (errored ? CS_SYNTAX_KIND_CloseParenToken : CS_SYNTAX_KIND_GreaterThanToken);
}

bool cs_lang_is_end_of_function_pointer_calling_convention(CsParser *self) {
    return cs_base_current_token(self)->kind == CS_SYNTAX_KIND_CloseBracketToken;
}

static uint32_t lang_parse_method_declaration_signature_state(void *data) {
    CsParser *p = ((CsParser *)data);
    const CsTerminatorState previous = p->_termState;
    p->_termState |= CS_TERMINATOR_STATE_IsEndOfMethodSignature;
    return ((uint32_t)previous);
}

static void lang_parse_method_declaration_restore_state(void *data, uint32_t state) {
    ((CsParser *)data)->_termState = ((CsTerminatorState)state);
}

static CsGreenNode *lang_parse_method_declaration_constraints(void *data) {
    CsParser *p = ((CsParser *)data);
    CsSyntaxBuilder *constraints = cs_list_acquire(&p->_pool);
    cs_lang_parse_type_parameter_constraint_clauses(p, constraints);
    {
        CsGreenNode *return_value = cs_list_build(constraints);
        cs_syntax_pool_release(&p->_pool, constraints);
        return return_value;
    }
}

static CsGreenNode *lang_parse_method_declaration_unexpected_initializer(void *data, CsGreenNode *node,
                                                                         const CsGreenNode *colon) {
    return cs_base_add_error_to_first_token(((CsParser *)data), node, CS_ERROR_ERR_UnexpectedToken,
                                            (CsErrorArgs){.items = {colon->text}, .len = 1});
}

static CsMemberBody lang_parse_method_declaration_body(void *data, bool async) {
    CsParser *p = ((CsParser *)data);
    CsParserSyntaxContextResetter reset = cs_context_save(p, async, -1, -1, -1);
    {
        CsMemberBody return_value = cs_member_body(p, cs_lang_using_parser_ops(), cs_lang_member_body_ops(), true);
        cs_context_restore(&reset);
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_method_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers,
                                              CsGreenNode *type, CsGreenNode *explicitInterfaceOpt,
                                              CsGreenNode *identifier, CsGreenNode *typeParameterList) {
    const CsTerminatorState saved = self->_termState;
    static const CsMethodParserOps ops = {
        lang_parse_method_declaration_signature_state,
        lang_parse_method_declaration_restore_state,
        lang_parse_method_declaration_constraints,
        lang_parse_method_declaration_unexpected_initializer,
        lang_parse_method_declaration_body,
    };
    const CsMemberHeader header = {attributes, modifiers, type, explicitInterfaceOpt, identifier, typeParameterList};
    CsGreenNode *method = cs_member_method(self, cs_lang_using_parser_ops(), cs_lang_member_body_ops(), &ops,
                                           cs_syntax_current_arena(), &header);
    if (!method) abort();
    {
        CsGreenNode *return_value = method;
        self->_termState = saved;
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_return_type(CsParser *self) {
    const CsTerminatorState saved = self->_termState;
    self->_termState |= CS_TERMINATOR_STATE_IsEndOfReturnType;
    {
        CsGreenNode *return_value = cs_lang_parse_type_or_void(self);
        self->_termState = saved;
        return return_value;
    }
}

bool cs_lang_is_end_of_return_type(CsParser *self) {
    return cs_member_return_type_end(cs_base_current_token(self)->kind);
}

typedef struct {
    CsParser *parser;
    CsResetPoint *point;
} LangTryParseConversionOperatorDeclarationCheckpoint;

static void lang_try_parse_conversion_operator_declaration_rewind(void *data) {
    LangTryParseConversionOperatorDeclarationCheckpoint *c =
        ((LangTryParseConversionOperatorDeclarationCheckpoint *)data);
    cs_lang_reset(c->parser, c->point);
}

static void lang_try_parse_conversion_operator_declaration_replace_checkpoint(void *data) {
    LangTryParseConversionOperatorDeclarationCheckpoint *c =
        ((LangTryParseConversionOperatorDeclarationCheckpoint *)data);
    cs_lang_release(c->parser, c->point);
    (*c->point) = cs_lang_get_reset_point(c->parser);
}

static bool lang_try_parse_conversion_operator_declaration_scan_name_part(void *data, bool commit) {
    CsParser *p = ((CsParser *)data);
    CsDisposableResetPoint reset = cs_checkpoint(p, !commit);
    int position = -1;
    cs_base_is_making_progress(p, &position, true);
    cs_lang_scan_named_type_part(p);
    const bool part =
        cs_lang_is_dot_or_colon_colon(p) || (cs_base_is_making_progress(p, &position, false) &&
                                             cs_base_current_token(p)->kind != CS_SYNTAX_KIND_OpenParenToken);
    if (commit && !part) cs_checkpoint_reset(&reset);
    {
        bool return_value = part;
        cs_checkpoint_free(&reset);
        return return_value;
    }
}

static void lang_try_parse_conversion_operator_declaration_accumulate_name(void *data, CsGreenNode **name,
                                                                           CsGreenNode **separator) {
    cs_lang_accumulate_explicit_interface_name(((CsParser *)data), name, separator);
}

static CsGreenNode *lang_try_parse_conversion_operator_declaration_alias_separator(void *data, CsGreenNode *separator) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_convert_to_missing_with_trailing_trivia(
        p, cs_base_add_error(p, separator, CS_ERROR_ERR_AliasQualAsExpression), CS_SYNTAX_KIND_DotToken);
}

static CsGreenNode *lang_try_parse_conversion_operator_declaration_missing_dot(void *data, CsGreenNode *separator) {
    CsParser *p = ((CsParser *)data);
    separator = cs_base_with_additional_diagnostics(
        p, separator,
        cs_base_get_expected_token_error(p, CS_SYNTAX_KIND_DotToken, separator->kind,
                                         cs_green_trivia_width(separator, false), cs_node_width(separator)));
    return cs_lang_convert_to_missing_with_trailing_trivia(p, separator, CS_SYNTAX_KIND_DotToken);
}

static CsGreenNode *lang_try_parse_conversion_operator_declaration_missing_type(void *data) {
    CsParser *p = ((CsParser *)data);
    return cs_base_add_error(p, cs_lang_create_missing_identifier_name(p), CS_ERROR_ERR_IdentifierExpected);
}

static bool lang_try_parse_conversion_operator_declaration_missing_conversion_type(const CsGreenNode *type) {
    (void)type;
    CsGreenNode *elements = NULL;
    return cs_green_separated_count(cs_list_count(elements), false) == 2 &&
           cs_green_separated_count(cs_list_count(elements), true) == 1 &&
           ((cs_list_at(elements, cs_green_separated_index(0, true))->flags & CS_GREEN_NOT_MISSING) == 0) &&
           ((cs_list_at(elements, cs_green_separated_index(1, false))->flags & CS_GREEN_NOT_MISSING) == 0);
}

static CsGreenNode *lang_try_parse_conversion_operator_declaration_checked_token(void *data, CsGreenNode **keyword) {
    return cs_lang_try_eat_checked_or_handle_unchecked(((CsParser *)data), keyword);
}

CsGreenNode *cs_lang_try_parse_conversion_operator_declaration(CsParser *self, CsGreenNode *attributes,
                                                               CsSyntaxBuilder *modifiers) {
    CsResetPoint point = cs_lang_get_reset_point(self);
    LangTryParseConversionOperatorDeclarationCheckpoint checkpoint = {self, &point};
    static const CsConversionParserOps ops = {
        lang_try_parse_conversion_operator_declaration_rewind,
        lang_try_parse_conversion_operator_declaration_replace_checkpoint,
        lang_try_parse_conversion_operator_declaration_scan_name_part,
        lang_try_parse_conversion_operator_declaration_accumulate_name,
        lang_try_parse_conversion_operator_declaration_alias_separator,
        lang_try_parse_conversion_operator_declaration_missing_dot,
        lang_try_parse_conversion_operator_declaration_missing_type,
        lang_try_parse_conversion_operator_declaration_missing_conversion_type,
        lang_try_parse_conversion_operator_declaration_checked_token,
    };
    bool recognized;
    CsGreenNode *node =
        cs_member_conversion(self, cs_lang_using_parser_ops(), cs_lang_member_body_ops(), &ops, &checkpoint,
                             cs_syntax_current_arena(), attributes, modifiers, &recognized);
    if (recognized && !node) abort();
    {
        CsGreenNode *return_value = node;
        cs_lang_release(self, &point);
        return return_value;
    }
}

static CsGreenNode *lang_try_eat_checked_or_handle_unchecked_add_error(void *data, CsGreenNode *token) {
    return cs_base_add_error(((CsParser *)data), token, CS_ERROR_ERR_MisplacedUnchecked);
}

CsGreenNode *cs_lang_try_eat_checked_or_handle_unchecked(CsParser *self, CsGreenNode **operatorKeyword) {
    return cs_member_checked(self, cs_lang_using_parser_ops(), operatorKeyword,
                             lang_try_eat_checked_or_handle_unchecked_add_error);
}

typedef struct {
    CsParser *parser;
    CsGreenNode *attributes;
    CsSyntaxBuilder *modifiers;
    CsGreenNode *type;
} LangParseOperatorDeclarationContext;

static CsGreenNode *lang_parse_operator_declaration_conversion_with_type(void *data, const CsGreenNode *firstToken) {
    LangParseOperatorDeclarationContext *c = ((LangParseOperatorDeclarationContext *)data);
    CsParser *p = c->parser;
    CsGreenNode *conversionOperator = cs_lang_try_parse_conversion_operator_declaration(p, c->attributes, c->modifiers);
    if (conversionOperator != NULL) {
        // We need to ensure the type syntax the user provided gets an appropriate error and is placed as
        // leading skipped trivia for the explicit/implicit keyword.
        CsGreenNode *newImplicitOrExplicitKeyword = cs_base_add_leading_skipped_syntax(
            p, cs_node_field(conversionOperator, CS_FIELD_ImplicitOrExplicitKeyword),
            cs_base_add_error_args(p, c->type, CS_ERROR_ERR_BadOperatorSyntax,
                                   (CsErrorArgs){.items = {firstToken->text}, .len = 1}));
        // conversionOperator.Update(...): a new node with the new keyword; the old node's own diagnostics kept.
        CsGreenNode *updated = cs_factory_make_ConversionOperatorDeclaration(
            cs_node_field(conversionOperator, CS_FIELD_AttributeLists),
            cs_node_field(conversionOperator, CS_FIELD_Modifiers), newImplicitOrExplicitKeyword,
            cs_node_field(conversionOperator, CS_FIELD_ExplicitInterfaceSpecifier),
            cs_node_field(conversionOperator, CS_FIELD_OperatorKeyword),
            cs_node_field(conversionOperator, CS_FIELD_CheckedKeyword),
            cs_node_field(conversionOperator, CS_FIELD_Type), cs_node_field(conversionOperator, CS_FIELD_ParameterList),
            cs_node_field(conversionOperator, CS_FIELD_Body),
            cs_node_field(conversionOperator, CS_FIELD_ExpressionBody),
            cs_node_field(conversionOperator, CS_FIELD_SemicolonToken));
        if (conversionOperator->diag_count > 0) {
            updated = cs_node_diagnostics(updated, conversionOperator->diags, conversionOperator->diag_count);
        }
        return updated;
    }
    return NULL;
}

static CsGreenNode *lang_parse_operator_declaration_checked_token(void *data, CsGreenNode **keyword) {
    return cs_lang_try_eat_checked_or_handle_unchecked(((CsParser *)data), keyword);
}

static CsGreenNode *lang_parse_operator_declaration_invalid_token(void *data) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_is_at_dot_dot_token(p) ? cs_lang_eat_dot_dot_token(p) : cs_base_eat_token(p);
}

static CsGreenNode *lang_parse_operator_declaration_missing(void *data, CsGreenNode *token) {
    return cs_lang_convert_to_missing_with_trailing_trivia(((CsParser *)data), token, CS_SYNTAX_KIND_PlusToken);
}

static CsGreenNode *lang_parse_operator_declaration_error(void *data, CsGreenNode *node, uint16_t code, int offset,
                                                          int width, CsSyntaxKind argument) {
    CsParser *p = ((CsParser *)data);
    const CsErrorCode error = ((CsErrorCode)code);
    const CsGreenText text = cs_kind_text(argument);
    if (argument == CS_SYNTAX_KIND_None) {
        return offset < 0 ? cs_base_add_error(p, node, error)
                          : cs_base_with_additional_diagnostics(
                                p, node, cs_base_make_error_span(offset, width, error, (CsErrorArgs){0}));
    }
    return offset < 0
               ? cs_base_add_error_args(p, node, error, (CsErrorArgs){.items = {text}, .len = 1})
               : cs_base_with_additional_diagnostics(
                     p, node, cs_base_make_error_span(offset, width, error, (CsErrorArgs){.items = {text}, .len = 1}));
}

static int lang_parse_operator_declaration_parameter_count(const CsGreenNode *parameters) {
    return cs_green_separated_count(cs_list_count(cs_node_field(parameters, CS_FIELD_Parameters)), false);
}

CsGreenNode *cs_lang_parse_operator_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers,
                                                CsGreenNode *type, CsGreenNode *explicitInterfaceOpt) {
    LangParseOperatorDeclarationContext context = {self, attributes, modifiers, type};
    static const CsOperatorParserOps ops = {
        lang_parse_operator_declaration_conversion_with_type,
        lang_parse_operator_declaration_checked_token,
        lang_parse_operator_declaration_invalid_token,
        lang_parse_operator_declaration_missing,
        lang_parse_operator_declaration_error,
        lang_parse_operator_declaration_parameter_count,
    };
    const CsMemberHeader header = {attributes, modifiers, type, explicitInterfaceOpt, NULL, NULL};
    CsGreenNode *node = cs_member_operator(self, cs_lang_using_parser_ops(), cs_lang_member_body_ops(), &ops, &context,
                                           cs_syntax_current_arena(), &header);
    if (!node) abort();
    return node;
}

static CsGreenNode *lang_property_parser_ops_unexpected_generic(void *data, CsGreenNode *name) {
    return cs_base_add_error(((CsParser *)data), name, CS_ERROR_ERR_UnexpectedGenericName);
}

static CsGreenNode *lang_property_parser_ops_misplaced_semicolon(void *data) {
    return cs_base_eat_token_even_with_incorrect_kind(((CsParser *)data), CS_SYNTAX_KIND_OpenBraceToken);
}

static CsGreenNode *lang_property_parser_ops_indexer_parameters(void *data) {
    return cs_lang_parse_bracketed_parameter_list(((CsParser *)data));
}

static CsGreenNode *lang_property_parser_ops_accessors(void *data, bool indexer) {
    return cs_lang_parse_accessor_list(((CsParser *)data), indexer ? CS_ACCESSOR_DECLARING_KIND_Indexer
                                                                   : CS_ACCESSOR_DECLARING_KIND_Property);
}

static CsGreenNode *lang_property_parser_ops_property_expression(void *data) {
    CsParser *p = ((CsParser *)data);
    CsParserSyntaxContextResetter reset = cs_context_save(p, -1, -1, true, -1);
    {
        CsGreenNode *return_value = cs_lang_parse_arrow_expression_clause(p);
        cs_context_restore(&reset);
        return return_value;
    }
}

static CsGreenNode *lang_property_parser_ops_initializer(void *data) {
    return cs_lang_parse_variable_initializer(((CsParser *)data));
}

const CsPropertyParserOps *cs_lang_property_parser_ops(void) {
    static const CsPropertyParserOps ops = {
        lang_property_parser_ops_unexpected_generic,  lang_property_parser_ops_misplaced_semicolon,
        lang_property_parser_ops_indexer_parameters,  lang_property_parser_ops_accessors,
        lang_property_parser_ops_property_expression, lang_property_parser_ops_initializer,
    };
    return &ops;
}

CsGreenNode *cs_lang_parse_indexer_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers,
                                               CsGreenNode *type, CsGreenNode *explicitInterfaceOpt,
                                               CsGreenNode *thisKeyword, CsGreenNode *typeParameterList) {
    const CsMemberHeader header = {attributes, modifiers, type, explicitInterfaceOpt, thisKeyword, typeParameterList};
    CsGreenNode *result = cs_member_property(self, cs_lang_using_parser_ops(), cs_lang_member_body_ops(),
                                             cs_lang_property_parser_ops(), cs_syntax_current_arena(), &header, true);
    if (!result) abort();
    return result;
}

CsGreenNode *cs_lang_parse_property_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers,
                                                CsGreenNode *type, CsGreenNode *explicitInterfaceOpt,
                                                CsGreenNode *identifier, CsGreenNode *typeParameterList) {
    const CsMemberHeader header = {attributes, modifiers, type, explicitInterfaceOpt, identifier, typeParameterList};
    CsGreenNode *result = cs_member_property(self, cs_lang_using_parser_ops(), cs_lang_member_body_ops(),
                                             cs_lang_property_parser_ops(), cs_syntax_current_arena(), &header, false);
    if (!result) abort();
    return result;
}

static bool lang_accessor_parser_ops_terminator(void *data) {
    return cs_lang_is_terminator(((CsParser *)data));
}

static bool lang_accessor_parser_ops_possible(void *data) {
    return cs_lang_is_possible_accessor(((CsParser *)data));
}

static CsGreenNode *lang_accessor_parser_ops_accessor(void *data) {
    AccessorParseContext *context = ((AccessorParseContext *)data);
    return cs_lang_parse_accessor_declaration(context->parser, context->kind);
}

static bool lang_accessor_parser_ops_skip(void *data, CsGreenNode **open, CsSyntaxBuilder *list, uint16_t code) {
    return cs_lang_skip_bad_accessor_list_tokens(((CsParser *)data), open, list, ((CsErrorCode)code)) ==
           CS_POST_SKIP_ACTION_Abort;
}

static CsGreenNode *lang_accessor_parser_ops_attributes(void *data) {
    return cs_lang_parse_attribute_declarations(((CsParser *)data), false);
}

static void lang_accessor_parser_ops_modifiers(void *data, CsSyntaxBuilder *list) {
    bool possibleType = false;
    cs_lang_parse_modifiers(((CsParser *)data), list, true, false, &possibleType);
}

static CsGreenNode *lang_accessor_parser_ops_name(void *data, uint16_t code) {
    return cs_base_eat_token_error(((CsParser *)data), CS_SYNTAX_KIND_IdentifierToken, ((CsErrorCode)code), true);
}

static CsGreenNode *lang_accessor_parser_ops_incorrect_name(void *data, CsGreenNode *name, uint16_t code) {
    return cs_base_add_error(((CsParser *)data), name, ((CsErrorCode)code));
}

static CsGreenNode *lang_accessor_parser_ops_semicolon(void *data) {
    return cs_lang_eat_accessor_semicolon(((CsParser *)data));
}

static CsGreenNode *lang_accessor_parser_ops_recover_block(void *data) {
    return cs_lang_parse_method_or_accessor_body_block(((CsParser *)data), NULL, true);
}

const CsAccessorParserOps *cs_lang_accessor_parser_ops(void) {
    static const CsAccessorParserOps ops = {
        lang_accessor_parser_ops_terminator, lang_accessor_parser_ops_possible,
        lang_accessor_parser_ops_accessor,   lang_accessor_parser_ops_skip,
        lang_accessor_parser_ops_attributes, lang_accessor_parser_ops_modifiers,
        lang_accessor_parser_ops_name,       lang_accessor_parser_ops_incorrect_name,
        lang_accessor_parser_ops_semicolon,  lang_accessor_parser_ops_recover_block,
    };
    return &ops;
}

CsGreenNode *cs_lang_parse_accessor_list(CsParser *self, CsAccessorDeclaringKind declaringKind) {
    AccessorParseContext context = {self, declaringKind};
    CsSyntaxBuilder *list = cs_list_acquire(&self->_pool);
    CsGreenNode *node =
        cs_member_accessor_list(self, cs_lang_using_parser_ops(), cs_lang_accessor_parser_ops(), &context,
                                cs_syntax_current_arena(), list, declaringKind == CS_ACCESSOR_DECLARING_KIND_Event);
    if (!node) abort();
    {
        CsGreenNode *return_value = node;
        cs_syntax_pool_release(&self->_pool, list);
        return return_value;
    }
}

static bool lang_parse_arrow_expression_clause_is_possible_lambda_expression(void *data) {
    return cs_lang_is_possible_lambda_expression(((CsParser *)data), CS_PRECEDENCE_Expression);
}

CsGreenNode *cs_lang_parse_arrow_expression_clause(CsParser *self) {
    return cs_member_ref_expression(self, cs_lang_using_parser_ops(),
                                    lang_parse_arrow_expression_clause_is_possible_lambda_expression, true);
}

static bool lang_parse_possible_ref_expression_is_possible_lambda_expression(void *data) {
    return cs_lang_is_possible_lambda_expression(((CsParser *)data), CS_PRECEDENCE_Expression);
}

CsGreenNode *cs_lang_parse_possible_ref_expression(CsParser *self) {
    return cs_member_ref_expression(self, cs_lang_using_parser_ops(),
                                    lang_parse_possible_ref_expression_is_possible_lambda_expression, false);
}

static bool lang_skip_bad_accessor_list_tokens_current_token(CsParser *p) {
    return cs_base_current_token(p)->kind != CS_SYNTAX_KIND_CloseBraceToken && !cs_lang_is_possible_accessor(p);
}

static bool lang_skip_bad_accessor_list_tokens_is_terminator(CsParser *p) {
    return cs_lang_is_terminator(p);
}

CsPostSkipAction cs_lang_skip_bad_accessor_list_tokens(CsParser *self, CsGreenNode **openBrace, CsSyntaxBuilder *list,
                                                       CsErrorCode error) {
    return cs_lang_skip_bad_list_tokens_with_error_code(self, openBrace, list,
                                                        lang_skip_bad_accessor_list_tokens_current_token,
                                                        lang_skip_bad_accessor_list_tokens_is_terminator, error);
}

static bool lang_is_possible_accessor_is_possible_attribute_declaration(void *data) {
    return cs_lang_is_possible_attribute_declaration(((CsParser *)data));
}

bool cs_lang_is_possible_accessor(CsParser *self) {
    return cs_member_possible_accessor(self, cs_lang_using_parser_ops(),
                                       lang_is_possible_accessor_is_possible_attribute_declaration);
}

bool cs_lang_is_possible_accessor_modifier(CsParser *self) {
    return cs_member_accessor_modifier(self, cs_lang_using_parser_ops());
}

CsPostSkipAction cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
    CsParser *self, CsGreenNode **startToken, CsSyntaxBuilder *list, CsIsPossibleElementFn isNotExpectedFunction,
    CsKindPredicate abortFunction, CsSyntaxKind expected, CsSyntaxKind closeKind) {
    // We're going to cheat here and pass the underlying SyntaxListBuilder of "list" to the helper method so that
    // it can append skipped trivia to the last element, regardless of whether that element is a node or a token.
    CsGreenNode *trailingTrivia = NULL;
    CsPostSkipAction action = cs_lang_skip_bad_list_tokens_with_expected_kind_helper(
        self, list, isNotExpectedFunction, abortFunction, expected, closeKind, &trailingTrivia);
    if (trailingTrivia != NULL) {
        (*startToken) = cs_base_add_trailing_skipped_syntax(self, (*startToken), trailingTrivia);
    }
    return action;
}

CsPostSkipAction cs_lang_skip_bad_list_tokens_with_error_code(CsParser *self, CsGreenNode **startToken,
                                                              CsSyntaxBuilder *list,
                                                              CsIsPossibleElementFn isNotExpectedFunction,
                                                              CsIsPossibleElementFn abortFunction, CsErrorCode error) {
    CsGreenNode *trailingTrivia = NULL;
    CsPostSkipAction action = cs_lang_skip_bad_list_tokens_with_error_code_helper(
        self, list, isNotExpectedFunction, abortFunction, error, &trailingTrivia);
    if (trailingTrivia != NULL) {
        (*startToken) = cs_base_add_trailing_skipped_syntax(self, (*startToken), trailingTrivia);
    }
    return action;
}

CsPostSkipAction cs_lang_skip_bad_list_tokens_with_expected_kind_helper(CsParser *self, CsSyntaxBuilder *list,
                                                                        CsIsPossibleElementFn isNotExpectedFunction,
                                                                        CsKindPredicate abortFunction,
                                                                        CsSyntaxKind expected, CsSyntaxKind closeKind,
                                                                        CsGreenNode **trailingTrivia) {
    CsGreenNode *skipped = NULL;
    const CsPostSkipAction action = cs_lang_skip_bad_tokens_with_expected_kind(
        self, isNotExpectedFunction, abortFunction, expected, closeKind, &skipped);
    cs_member_attach_list_trivia(self, cs_lang_using_parser_ops(), list, skipped, trailingTrivia);
    return action;
}

CsPostSkipAction cs_lang_skip_bad_list_tokens_with_error_code_helper(CsParser *self, CsSyntaxBuilder *list,
                                                                     CsIsPossibleElementFn isNotExpectedFunction,
                                                                     CsIsPossibleElementFn abortFunction,
                                                                     CsErrorCode error, CsGreenNode **trailingTrivia) {
    CsGreenNode *skipped = NULL;
    const CsPostSkipAction action =
        cs_lang_skip_bad_tokens_with_error_code(self, isNotExpectedFunction, abortFunction, error, &skipped);
    cs_member_attach_list_trivia(self, cs_lang_using_parser_ops(), list, skipped, trailingTrivia);
    return action;
}

typedef struct {
    CsParser *parser;
    CsParserPredicate unexpected;
    CsKindPredicate abort;
    CsSyntaxKind expected;
    CsSyntaxKind close;
} LangSkipBadTokensWithExpectedKindContext;

static bool lang_skip_bad_tokens_with_expected_kind_unexpected(void *data) {
    LangSkipBadTokensWithExpectedKindContext *c = ((LangSkipBadTokensWithExpectedKindContext *)data);
    return c->unexpected(c->parser);
}

static bool lang_skip_bad_tokens_with_expected_kind_abort(void *data) {
    LangSkipBadTokensWithExpectedKindContext *c = ((LangSkipBadTokensWithExpectedKindContext *)data);
    return c->abort(c->parser, c->close) || cs_lang_is_terminator(c->parser);
}

static CsGreenNode *lang_skip_bad_tokens_with_expected_kind_diagnose(void *data) {
    LangSkipBadTokensWithExpectedKindContext *c = ((LangSkipBadTokensWithExpectedKindContext *)data);
    return cs_base_eat_token_even_with_incorrect_kind(c->parser, c->expected);
}

CsPostSkipAction cs_lang_skip_bad_tokens_with_expected_kind(CsParser *self, CsIsPossibleElementFn isNotExpectedFunction,
                                                            CsKindPredicate abortFunction, CsSyntaxKind expected,
                                                            CsSyntaxKind closeKind, CsGreenNode **trailingTrivia) {
    LangSkipBadTokensWithExpectedKindContext context = {self, isNotExpectedFunction, abortFunction, expected,
                                                        closeKind};
    static const CsMemberSkipOps ops = {
        lang_skip_bad_tokens_with_expected_kind_unexpected,
        lang_skip_bad_tokens_with_expected_kind_abort,
        lang_skip_bad_tokens_with_expected_kind_diagnose,
    };
    CsSyntaxBuilder *nodes = cs_list_acquire(&self->_pool);
    bool aborted;
    if (!cs_member_skip_list(self, cs_lang_using_parser_ops(), &ops, &context, cs_syntax_current_arena(), nodes,
                             trailingTrivia, &aborted))
        abort();
    {
        CsPostSkipAction return_value = aborted ? CS_POST_SKIP_ACTION_Abort : CS_POST_SKIP_ACTION_Continue;
        cs_syntax_pool_release(&self->_pool, nodes);
        return return_value;
    }
}

typedef struct {
    CsParser *parser;
    CsParserPredicate unexpected;
    CsParserPredicate abort;
    CsErrorCode error;
} LangSkipBadTokensWithErrorCodeContext;

static bool lang_skip_bad_tokens_with_error_code_unexpected(void *data) {
    LangSkipBadTokensWithErrorCodeContext *c = ((LangSkipBadTokensWithErrorCodeContext *)data);
    return c->unexpected(c->parser);
}

static bool lang_skip_bad_tokens_with_error_code_abort(void *data) {
    LangSkipBadTokensWithErrorCodeContext *c = ((LangSkipBadTokensWithErrorCodeContext *)data);
    return c->abort(c->parser);
}

static CsGreenNode *lang_skip_bad_tokens_with_error_code_diagnose(void *data) {
    LangSkipBadTokensWithErrorCodeContext *c = ((LangSkipBadTokensWithErrorCodeContext *)data);
    return cs_base_eat_token_with_prejudice(c->parser, c->error, (CsErrorArgs){0});
}

CsPostSkipAction cs_lang_skip_bad_tokens_with_error_code(CsParser *self, CsIsPossibleElementFn isNotExpectedFunction,
                                                         CsIsPossibleElementFn abortFunction, CsErrorCode errorCode,
                                                         CsGreenNode **trailingTrivia) {
    LangSkipBadTokensWithErrorCodeContext context = {self, isNotExpectedFunction, abortFunction, errorCode};
    static const CsMemberSkipOps ops = {
        lang_skip_bad_tokens_with_error_code_unexpected,
        lang_skip_bad_tokens_with_error_code_abort,
        lang_skip_bad_tokens_with_error_code_diagnose,
    };
    CsSyntaxBuilder *nodes = cs_list_acquire(&self->_pool);
    bool aborted;
    if (!cs_member_skip_list(self, cs_lang_using_parser_ops(), &ops, &context, cs_syntax_current_arena(), nodes,
                             trailingTrivia, &aborted))
        abort();
    {
        CsPostSkipAction return_value = aborted ? CS_POST_SKIP_ACTION_Abort : CS_POST_SKIP_ACTION_Continue;
        cs_syntax_pool_release(&self->_pool, nodes);
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_accessor_declaration(CsParser *self, CsAccessorDeclaringKind declaringKind) {
    CsParserSyntaxContextResetter reset =
        cs_context_save(self, -1, -1, declaringKind == CS_ACCESSOR_DECLARING_KIND_Property, -1);
    CsSyntaxBuilder *modifiers = cs_list_acquire(&self->_pool);
    CsGreenNode *node =
        cs_member_accessor(self, cs_lang_using_parser_ops(), cs_lang_member_body_ops(), cs_lang_accessor_parser_ops(),
                           cs_syntax_current_arena(), modifiers, declaringKind == CS_ACCESSOR_DECLARING_KIND_Event);
    if (!node) abort();
    {
        CsGreenNode *return_value = node;
        cs_syntax_pool_release(&self->_pool, modifiers);
        cs_context_restore(&reset);
        return return_value;
    }
}

CsGreenNode *cs_lang_eat_accessor_semicolon(CsParser *self) {
    return cs_base_eat_token_error(self, CS_SYNTAX_KIND_SemicolonToken,
                                   cs_base_is_feature_enabled(0) /* IDS_FeatureExpressionBodiedAccessor */
                                       ? CS_ERROR_ERR_SemiOrLBraceOrArrowExpected
                                       : CS_ERROR_ERR_SemiOrLBraceExpected,
                                   true);
}

CsGreenNode *cs_lang_parse_parenthesized_parameter_list(CsParser *self, bool forExtensionOrUnion) {
    return cs_lang_parse_parameter_list_node(self, false, forExtensionOrUnion);
}

CsGreenNode *cs_lang_parse_bracketed_parameter_list(CsParser *self) {
    return cs_lang_parse_parameter_list_node(self, true, false);
}

static CsGreenNode *lang_parse_parameter_list_node_parse_parameter(CsParser *self) {
    return cs_lang_parse_parameter(self, true);
}

static CsGreenNode *lang_parse_parameter_list_node_parse_parameter_2(CsParser *self) {
    return cs_lang_parse_parameter(self, false);
}

static bool lang_parse_parameter_list_node_current_token(CsParser *q) {
    return cs_base_current_token(q)->kind != CS_SYNTAX_KIND_CommaToken && !cs_lang_is_possible_parameter(q);
}

static bool lang_parse_parameter_list_node_current_token_2(CsParser *q, CsSyntaxKind kind) {
    return cs_base_current_token(q)->kind == kind;
}

static CsPostSkipAction lang_parse_parameter_list_node_skip_bad_separated_list_tokens_with_expected_kind(
    CsParser *self, CsGreenNode **opener, CsSyntaxBuilder *list, CsSyntaxKind expected, CsSyntaxKind closer) {
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
        self, opener, list, lang_parse_parameter_list_node_current_token,
        lang_parse_parameter_list_node_current_token_2, expected, closer);
}

static bool lang_parse_parameter_list_node_is_possible_parameter(CsParser *self) {
    return cs_lang_is_possible_parameter(self);
}

static CsGreenNode *lang_parse_parameter_list_node_parse_element_fn(void *data, CsGreenNode **open, CsSyntaxKind close,
                                                                    bool requireOne) {
    CsParser *p = ((CsParser *)data);
    const CsTerminatorState saved = p->_termState;
    p->_termState |= CS_TERMINATOR_STATE_IsEndOfParameterList;
    const CsParseElementFn parameter =
        requireOne ? lang_parse_parameter_list_node_parse_parameter : lang_parse_parameter_list_node_parse_parameter_2;
    const CsSkipBadTokensFn skip = lang_parse_parameter_list_node_skip_bad_separated_list_tokens_with_expected_kind;
    {
        CsGreenNode *return_value = cs_lang_parse_comma_separated_syntax_list(
            p, open, close, lang_parse_parameter_list_node_is_possible_parameter, parameter, skip, false, requireOne,
            false);
        p->_termState = saved;
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_parameter_list_node(CsParser *self, bool bracketed, bool required) {

    return cs_member_parameter_list(self, cs_lang_using_parser_ops(), lang_parse_parameter_list_node_parse_element_fn,
                                    bracketed, required);
}

bool cs_lang_is_end_of_parameter_list(CsParser *self) {
    CsSyntaxKind kind = cs_base_current_token(self)->kind;
    return kind == CS_SYNTAX_KIND_CloseParenToken || kind == CS_SYNTAX_KIND_CloseBracketToken ||
           kind == CS_SYNTAX_KIND_SemicolonToken;
}

static bool lang_parameter_parser_ops_true_identifier(void *data) {
    return cs_lang_is_true_identifier(((CsParser *)data));
}

static bool lang_parameter_parser_ops_scoped(void *data, bool pointer, bool lambda) {
    return cs_lang_is_definite_scoped_modifier(((CsParser *)data), pointer, lambda);
}

static CsGreenNode *lang_parameter_parser_ops_attributes(void *data) {
    return cs_lang_parse_attribute_declarations(((CsParser *)data), false);
}

static CsGreenNode *lang_parameter_parser_ops_type(void *data) {
    return cs_lang_parse_type(((CsParser *)data), CS_PARSE_TYPE_MODE_Parameter);
}

static CsGreenNode *lang_parameter_parser_ops_missing_identifier(void *data) {
    CsParser *p = ((CsParser *)data);
    return cs_base_add_error(p, cs_lang_create_missing_identifier_token(), CS_ERROR_ERR_IdentifierExpected);
}

static CsGreenNode *lang_parameter_parser_ops_bad_array(void *data, CsGreenNode *token) {
    return cs_base_add_error(((CsParser *)data), token, CS_ERROR_ERR_BadArraySyntax);
}

const CsParameterParserOps *cs_lang_parameter_parser_ops(void) {
    static const CsParameterParserOps ops = {
        lang_parameter_parser_ops_true_identifier,    lang_parameter_parser_ops_scoped,
        lang_parameter_parser_ops_attributes,         lang_parameter_parser_ops_type,
        lang_parameter_parser_ops_missing_identifier, lang_parameter_parser_ops_bad_array,
    };
    return &ops;
}

bool cs_lang_is_possible_parameter(CsParser *self) {
    return cs_member_parameter_start(self, cs_lang_using_parser_ops(), cs_lang_parameter_parser_ops());
}

CsGreenNode *cs_lang_parse_parameter(CsParser *self, bool identifierIsOptional) {
    CsSyntaxBuilder *modifiers = cs_list_acquire(&self->_pool);
    CsGreenNode *node = cs_member_parameter(self, cs_lang_using_parser_ops(), cs_lang_parameter_parser_ops(),
                                            cs_syntax_current_arena(), modifiers, identifierIsOptional);
    if (!node) abort();
    {
        CsGreenNode *return_value = node;
        cs_syntax_pool_release(&self->_pool, modifiers);
        return return_value;
    }
}

bool cs_lang_no_trivia_between(CsGreenNode *token1, CsGreenNode *token2) {
    return cs_member_adjacent(token1, token2);
}

bool cs_lang_is_parameter_modifier_including_scoped(CsGreenNode *token) {
    return cs_member_parameter_modifier(token, true);
}

bool cs_lang_is_parameter_modifier_excluding_scoped(CsGreenNode *token) {
    return cs_member_parameter_modifier(token, false);
}

void cs_lang_parse_parameter_modifiers(CsParser *self, CsSyntaxBuilder *modifiers, bool isFunctionPointerParameter,
                                       bool isLambdaParameter) {
    if (!cs_member_parameter_modifiers(self, cs_lang_using_parser_ops(), cs_lang_parameter_parser_ops(), modifiers,
                                       isFunctionPointerParameter, isLambdaParameter))
        abort();
}

static CsGreenNode *lang_field_parser_ops_variables(void *data, CsGreenNode *type, CsSyntaxKind parent,
                                                    CsFieldProduction production) {
    const CsVariableFlags flags = production == CS_FIELD_FIXED   ? CS_VARIABLE_FLAGS_Fixed
                                  : production == CS_FIELD_EVENT ? CS_VARIABLE_FLAGS_None
                                                                 : CS_VARIABLE_FLAGS_LocalOrField;
    return cs_lang_parse_field_declaration_variable_declarators(((CsParser *)data), type, flags, parent);
}

static CsGreenNode *lang_field_parser_ops_error(void *data, CsGreenNode *node, uint16_t code) {
    return cs_base_add_error(((CsParser *)data), node, ((CsErrorCode)code));
}

static CsEventName lang_field_parser_ops_event_name(void *data) {
    CsEventName result = {0};
    cs_lang_parse_member_name(((CsParser *)data), &result.qualifier, &result.name, &result.type_parameters, true);
    return result;
}

static CsGreenNode *lang_field_parser_ops_missing_name(void *data, CsGreenNode *original) {
    CsParser *p = ((CsParser *)data);
    return original ? cs_lang_convert_to_missing_with_trailing_trivia(p, original, CS_SYNTAX_KIND_IdentifierToken)
                    : cs_lang_create_missing_identifier_token();
}

static CsGreenNode *lang_field_parser_ops_event_accessors(void *data) {
    return cs_lang_parse_accessor_list(((CsParser *)data), CS_ACCESSOR_DECLARING_KIND_Event);
}

const CsFieldParserOps *cs_lang_field_parser_ops(void) {
    static const CsFieldParserOps ops = {
        lang_field_parser_ops_variables,    lang_field_parser_ops_error,           lang_field_parser_ops_event_name,
        lang_field_parser_ops_missing_name, lang_field_parser_ops_event_accessors,
    };
    return &ops;
}

CsGreenNode *cs_lang_parse_fixed_size_buffer_declaration(CsParser *self, CsGreenNode *attributes,
                                                         CsSyntaxBuilder *modifiers, CsSyntaxKind parentKind) {
    CsGreenNode *field =
        cs_member_field(self, cs_lang_using_parser_ops(), cs_lang_field_parser_ops(), cs_syntax_current_arena(),
                        attributes, modifiers, NULL, parentKind, CS_FIELD_FIXED);
    if (!field) abort();
    return field;
}

CsGreenNode *cs_lang_parse_event_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers,
                                             CsSyntaxKind parentKind) {
    CsGreenNode *field =
        cs_member_field(self, cs_lang_using_parser_ops(), cs_lang_field_parser_ops(), cs_syntax_current_arena(),
                        attributes, modifiers, NULL, parentKind, CS_FIELD_EVENT);
    if (!field) abort();
    return field;
}

CsGreenNode *cs_lang_parse_normal_field_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers,
                                                    CsGreenNode *type, CsSyntaxKind parentKind) {
    CsGreenNode *field =
        cs_member_field(self, cs_lang_using_parser_ops(), cs_lang_field_parser_ops(), cs_syntax_current_arena(),
                        attributes, modifiers, type, parentKind, CS_FIELD_NORMAL);
    if (!field) abort();
    return field;
}
