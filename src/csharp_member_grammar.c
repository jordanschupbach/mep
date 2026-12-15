#include "csharp_member_grammar.h"
#include "csharp_syntax_constructors.h"
#include "csharp_syntax_metadata.h"

#define K(name) CS_SYNTAX_KIND_##name

bool cs_member_can_start(CsSyntaxKind kind) {
    switch (kind) {
        case K(AbstractKeyword):
        case K(BoolKeyword):
        case K(ByteKeyword):
        case K(CharKeyword):
        case K(ClassKeyword):
        case K(ConstKeyword):
        case K(DecimalKeyword):
        case K(DelegateKeyword):
        case K(DoubleKeyword):
        case K(EnumKeyword):
        case K(EventKeyword):
        case K(ExternKeyword):
        case K(FixedKeyword):
        case K(FloatKeyword):
        case K(IntKeyword):
        case K(InterfaceKeyword):
        case K(InternalKeyword):
        case K(LongKeyword):
        case K(NewKeyword):
        case K(ObjectKeyword):
        case K(OverrideKeyword):
        case K(PrivateKeyword):
        case K(ProtectedKeyword):
        case K(PublicKeyword):
        case K(ReadOnlyKeyword):
        case K(SByteKeyword):
        case K(SealedKeyword):
        case K(ShortKeyword):
        case K(StaticKeyword):
        case K(StringKeyword):
        case K(StructKeyword):
        case K(UIntKeyword):
        case K(ULongKeyword):
        case K(UnsafeKeyword):
        case K(UShortKeyword):
        case K(VirtualKeyword):
        case K(VoidKeyword):
        case K(VolatileKeyword):
        case K(IdentifierToken):
        case K(TildeToken):
        case K(OpenBracketToken):
        case K(ImplicitKeyword):
        case K(ExplicitKeyword):
        case K(OpenParenToken):  /* tuple */
        case K(RefKeyword):
            return true;

        default:
            return false;
    }
}

bool cs_member_extension_start(const CsGreenNode* token) {
    return token->contextual_kind == K(ExtensionKeyword);
}

bool cs_member_type_start(void* parser, const CsUsingParserOps* tokens) {
    const CsGreenNode* current = tokens->peek(parser, 0);
    switch (current->kind) {
    case K(ClassKeyword):
    case K(EnumKeyword):
    case K(InterfaceKeyword):
    case K(StructKeyword):
        return true;
    case K(DelegateKeyword):
        return tokens->peek(parser, 1)->kind != K(AsteriskToken);
    case K(IdentifierToken):
        return current->contextual_kind == K(RecordKeyword) || current->contextual_kind == K(UnionKeyword) ||
               cs_member_extension_start(current);
    default:
        return false;
    }
}

bool cs_member_property_body(void* parser, const CsUsingParserOps* tokens, int offset) {
    uint16_t kind = tokens->peek(parser, offset)->kind;
    if (kind == K(SemicolonToken)) kind = tokens->peek(parser, offset + 1)->kind;
    return kind == K(OpenBraceToken) || kind == K(EqualsGreaterThanToken);
}

bool cs_member_field_start(void* parser, const CsUsingParserOps* tokens, bool event, bool script) {
    const CsGreenNode* current = tokens->peek(parser, 0);
    if (current->kind != K(IdentifierToken)) return false;
    if (current->contextual_kind == K(GlobalKeyword) && tokens->peek(parser, 1)->kind == K(UsingKeyword))
        return false;
    if (!script && cs_member_property_body(parser, tokens, 1)) return false;
    switch (tokens->peek(parser, 1)->kind) {
    case K(DotToken):
    case K(ColonColonToken):
    case K(LessThanToken):
    case K(OpenBraceToken):
    case K(EqualsGreaterThanToken):
        return false;
    case K(OpenParenToken):
        return event;
    default:
        return true;
    }
}

bool cs_member_operator_keyword(CsSyntaxKind kind) {
    return kind == K(ImplicitKeyword) || kind == K(ExplicitKeyword) || kind == K(OperatorKeyword);
}

typedef enum { CHILD_OPTIONAL, CHILD_COMPLETE, CHILD_INCOMPLETE } ChildStatus;

static ChildStatus child_status(const CsGreenNode* child) {
    if (child->type != CS_GREEN_TOKEN) return cs_member_complete(child) ? CHILD_COMPLETE : CHILD_INCOMPLETE;
    if (!(child->flags & CS_GREEN_NOT_MISSING)) return CHILD_INCOMPLETE;
    return child->kind == K(None) ? CHILD_OPTIONAL : CHILD_COMPLETE;
}

bool cs_member_complete(const CsGreenNode* node) {
    if (!node) return false;
    for (int i = node->slot_count; i > 0;) {
        const CsGreenNode* child = node->slots[--i];
        if (!child) continue;
        if (child->type != CS_GREEN_LIST) {
            const ChildStatus status = child_status(child);
            if (status != CHILD_OPTIONAL) return status == CHILD_COMPLETE;
            continue;
        }
        for (int j = child->slot_count; j > 0;) {
            const CsGreenNode* item = child->slots[--j];
            if (!item) continue;
            const ChildStatus status = child_status(item);
            if (status != CHILD_OPTIONAL) return status == CHILD_COMPLETE;
        }
    }
    return true;
}

bool cs_member_type_parameter_end(void* parser, const CsUsingParserOps* tokens) {
    const uint16_t kind = tokens->peek(parser, 0)->kind;
    return kind == K(OpenParenToken) || kind == K(ColonToken) || kind == K(OpenBraceToken) ||
           cs_parser_where_clause(parser, tokens);
}

CsMemberBody cs_member_body(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* ops,
                            bool semicolon_after_block) {
    CsMemberBody body = {0};
    uint16_t kind = tokens->peek(parser, 0)->kind;
    if (kind == K(SemicolonToken)) {
        body.semicolon = tokens->eat(parser, K(SemicolonToken));
        return body;
    }
    if (kind == K(OpenBraceToken)) body.block = ops->block(parser);
    if (tokens->peek(parser, 0)->kind == K(EqualsGreaterThanToken)) body.expression = ops->arrow(parser);
    if (body.expression || !body.block) {
        body.semicolon = tokens->eat(parser, K(SemicolonToken));
    } else if (semicolon_after_block && tokens->peek(parser, 0)->kind == K(SemicolonToken)) {
        body.semicolon = ops->unexpected_semicolon(parser);
    }
    return body;
}

static bool this_or_base(uint16_t kind) {
    return kind == K(ThisKeyword) || kind == K(BaseKeyword);
}

CsGreenNode* cs_member_constructor_initializer(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* ops) {
    CsGreenNode* colon = ops->eat_as(parser, K(ColonToken));
    CsGreenNode* token = this_or_base(tokens->peek(parser, 0)->kind) ? tokens->eat_any(parser) : ops->expected_this(parser);
    CsGreenNode* arguments;
    if (tokens->peek(parser, 0)->kind == K(OpenParenToken)) {
        arguments = ops->arguments(parser);
    } else {
        const bool report = !(token->flags & CS_GREEN_DIAGNOSTICS);
        CsGreenNode* open = ops->eat_with_diagnostic(parser, K(OpenParenToken), report);
        CsGreenNode* close = ops->eat_with_diagnostic(parser, K(CloseParenToken), report);
        arguments = cs_factory_make_ArgumentList(open, NULL, close);
    }
    const CsSyntaxKind kind = token->kind == K(BaseKeyword) ? K(BaseConstructorInitializer) : K(ThisConstructorInitializer);
    return cs_factory_make_ConstructorInitializer(kind, colon, token, arguments);
}

CsGreenNode* cs_member_constructor(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* ops,
                                   CsSyntaxArena* arena, CsGreenNode* attributes, CsSyntaxBuilder* modifiers) {
    CsGreenNode* name = tokens->identifier(parser);
    ops->constructor_signature(parser);
    CsGreenNode* parameters = ops->parameters(parser);
    CsGreenNode* initializer = NULL;
    const uint16_t kind = tokens->peek(parser, 0)->kind;
    if (kind == K(ColonToken) || (kind == K(EqualsGreaterThanToken) && this_or_base(tokens->peek(parser, 1)->kind) &&
                                 tokens->peek(parser, 2)->kind == K(OpenParenToken)))
        initializer = cs_member_constructor_initializer(parser, tokens, ops);
    const CsMemberBody body = cs_member_body(parser, tokens, ops, true);
    CsGreenNode* modifier_list;
    if (!cs_green_builder_list(arena, modifiers, &modifier_list)) return NULL;
    return cs_factory_make_ConstructorDeclaration(attributes, modifier_list, name, parameters, initializer,
                                                  body.block, body.expression, body.semicolon);
}

CsGreenNode* cs_member_destructor(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* ops,
                                  CsSyntaxArena* arena, CsGreenNode* attributes, CsSyntaxBuilder* modifiers) {
    CsGreenNode* tilde = tokens->eat(parser, K(TildeToken));
    CsGreenNode* name = tokens->identifier(parser);
    CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
    CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
    CsGreenNode* parameters = cs_factory_make_ParameterList(open, NULL, close);
    const CsMemberBody body = cs_member_body(parser, tokens, ops, true);
    CsGreenNode* modifier_list;
    if (!cs_green_builder_list(arena, modifiers, &modifier_list)) return NULL;
    return cs_factory_make_DestructorDeclaration(attributes, modifier_list, tilde, name, parameters,
                                                 body.block, body.expression, body.semicolon);
}

CsGreenNode* cs_member_method(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* bodies,
                              const CsMethodParserOps* ops, CsSyntaxArena* arena, const CsMemberHeader* header) {
    const uint32_t saved = ops->signature_state(parser);
    CsGreenNode* parameters = bodies->parameters(parser);
    CsGreenNode* constraints = NULL;
    const CsGreenNode* current = tokens->peek(parser, 0);
    if (current->contextual_kind == K(WhereKeyword)) {
        constraints = ops->constraints(parser);
    } else if (current->kind == K(ColonToken)) {
        CsGreenNode* initializer = cs_member_constructor_initializer(parser, tokens, bodies);
        initializer = ops->unexpected_initializer(parser, initializer, current);
        parameters = tokens->skip_trailing(parser, parameters, initializer);
    }
    ops->restore_state(parser, saved);

    const bool async = cs_green_builder_any(header->modifiers, K(AsyncKeyword));
    const CsMemberBody body = ops->body(parser, async);
    CsGreenNode* modifiers;
    if (!cs_green_builder_list(arena, header->modifiers, &modifiers)) return NULL;
    return cs_factory_make_MethodDeclaration(header->attributes, modifiers, header->return_type,
                                             header->explicit_interface, header->name, header->type_parameters,
                                             parameters, constraints, body.block, body.expression, body.semicolon);
}

bool cs_member_return_type_end(CsSyntaxKind kind) {
    return kind == K(OpenParenToken) || kind == K(OpenBraceToken) || kind == K(SemicolonToken);
}

static CsGreenNode* indexer_body(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* bodies,
                                  const CsPropertyParserOps* ops, const CsMemberHeader* header, CsGreenNode* name,
                                  CsSyntaxArena* arena) {
    CsGreenNode* parameters = ops->indexer_parameters(parser);
    CsGreenNode* accessors = NULL;
    CsGreenNode* expression = NULL;
    CsGreenNode* semicolon = NULL;
    if (tokens->peek(parser, 0)->kind != K(EqualsGreaterThanToken)) {
        accessors = ops->accessors(parser, true);
        if (tokens->peek(parser, 0)->kind == K(SemicolonToken)) semicolon = bodies->unexpected_semicolon(parser);
    }
    if (!semicolon && tokens->peek(parser, 0)->kind == K(EqualsGreaterThanToken)) {
        expression = bodies->arrow(parser);
        semicolon = tokens->eat(parser, K(SemicolonToken));
    }
    CsGreenNode* modifiers;
    if (!cs_green_builder_list(arena, header->modifiers, &modifiers)) return NULL;
    return cs_factory_make_IndexerDeclaration(header->attributes, modifiers, header->return_type,
                                              header->explicit_interface, name, parameters, accessors,
                                              expression, semicolon);
}

CsGreenNode* cs_member_property(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* bodies,
                                const CsPropertyParserOps* ops, CsSyntaxArena* arena, const CsMemberHeader* header,
                                bool indexer) {
    CsGreenNode* name = header->name;
    if (header->type_parameters) {
        name = tokens->skip_trailing(parser, name, header->type_parameters);
        name = ops->unexpected_generic(parser, name);
    }
    if (indexer) return indexer_body(parser, tokens, bodies, ops, header, name, arena);

    if (tokens->peek(parser, 0)->kind == K(SemicolonToken))
        name = tokens->skip_trailing(parser, name, ops->misplaced_semicolon(parser));
    CsGreenNode* accessors = tokens->peek(parser, 0)->kind == K(OpenBraceToken) ? ops->accessors(parser, false) : NULL;
    CsGreenNode* expression = NULL;
    CsGreenNode* initializer = NULL;
    CsGreenNode* semicolon = NULL;
    const uint16_t kind = tokens->peek(parser, 0)->kind;
    if (kind == K(EqualsGreaterThanToken)) {
        expression = ops->property_expression(parser);
    } else if (kind == K(EqualsToken)) {
        CsGreenNode* equals = tokens->eat(parser, K(EqualsToken));
        initializer = cs_factory_make_EqualsValueClause(equals, ops->initializer(parser));
    }
    if (expression || initializer) {
        semicolon = tokens->eat(parser, K(SemicolonToken));
    } else if (tokens->peek(parser, 0)->kind == K(SemicolonToken)) {
        semicolon = bodies->unexpected_semicolon(parser);
    }
    CsGreenNode* modifiers;
    if (!cs_green_builder_list(arena, header->modifiers, &modifiers)) return NULL;
    return cs_factory_make_PropertyDeclaration(header->attributes, modifiers, header->return_type,
                                               header->explicit_interface, name, accessors, expression,
                                               initializer, semicolon);
}

enum {
#define CS_ERROR(name, number, severity, message) CS_MEMBER_##name = number,
#include "csharp_errors.inc"
#undef CS_ERROR
};

static uint16_t accessor_error(bool event) {
    return event ? CS_MEMBER_ERR_AddOrRemoveExpected : CS_MEMBER_ERR_GetOrSetExpected;
}

static CsSyntaxKind accessor_kind(const CsGreenNode* name) {
    switch (name->contextual_kind) {
    case K(GetKeyword): return K(GetAccessorDeclaration);
    case K(SetKeyword): return K(SetAccessorDeclaration);
    case K(InitKeyword): return K(InitAccessorDeclaration);
    case K(AddKeyword): return K(AddAccessorDeclaration);
    case K(RemoveKeyword): return K(RemoveAccessorDeclaration);
    default: return K(UnknownAccessorDeclaration);
    }
}

CsGreenNode* cs_member_accessor_list(void* parser, const CsUsingParserOps* tokens, const CsAccessorParserOps* ops,
                                     void* context, CsSyntaxArena* arena, CsSyntaxBuilder* list, bool event) {
    CsGreenNode* open = tokens->eat(parser, K(OpenBraceToken));
    CsGreenNode* accessors = NULL;
    if ((open->flags & CS_GREEN_NOT_MISSING) || !ops->terminator(parser)) {
        while (tokens->peek(parser, 0)->kind != K(CloseBraceToken)) {
            if (ops->possible(parser)) {
                if (!cs_green_builder_add(list, ops->accessor(context))) return NULL;
            } else if (ops->skip(parser, &open, list, accessor_error(event))) {
                break;
            }
        }
        if (!cs_green_builder_list(arena, list, &accessors)) return NULL;
    }
    CsGreenNode* close = tokens->eat(parser, K(CloseBraceToken));
    return cs_factory_make_AccessorList(open, accessors, close);
}

CsGreenNode* cs_member_accessor(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* bodies,
                                const CsAccessorParserOps* ops, CsSyntaxArena* arena,
                                CsSyntaxBuilder* modifiers, bool event) {
    CsGreenNode* attributes = ops->attributes(parser);
    ops->modifiers(parser, modifiers);
    const uint16_t error = accessor_error(event);
    CsGreenNode* name = ops->name(parser, error);
    const CsSyntaxKind kind = accessor_kind(name);
    if (kind != K(UnknownAccessorDeclaration)) {
        name = tokens->convert_keyword(parser, name);
    } else if (name->flags & CS_GREEN_NOT_MISSING) {
        name = ops->incorrect_name(parser, name, error);
    }

    CsMemberBody body = {0};
    const uint16_t next = tokens->peek(parser, 0)->kind;
    if (next == K(OpenBraceToken) || next == K(EqualsGreaterThanToken)) {
        body = cs_member_body(parser, tokens, bodies, true);
    } else if (next == K(SemicolonToken)) {
        body.semicolon = ops->semicolon(parser);
    } else if (kind != K(UnknownAccessorDeclaration)) {
        if (ops->terminator(parser)) body.semicolon = ops->semicolon(parser);
        else body.block = ops->recover_block(parser);
    }

    CsGreenNode* list;
    if (!cs_green_builder_list(arena, modifiers, &list)) return NULL;
    return cs_factory_make_AccessorDeclaration(kind, attributes, list, name, body.block, body.expression, body.semicolon);
}

bool cs_member_parameter_modifier(const CsGreenNode* token, bool include_scoped) {
    if (include_scoped && token->contextual_kind == K(ScopedKeyword)) return true;
    switch (token->kind) {
    case K(ThisKeyword):
    case K(RefKeyword):
    case K(OutKeyword):
    case K(InKeyword):
    case K(ParamsKeyword):
    case K(ReadOnlyKeyword):
        return true;
    default:
        return false;
    }
}

bool cs_member_parameter_start(void* parser, const CsUsingParserOps* tokens, const CsParameterParserOps* ops) {
    const CsGreenNode* current = tokens->peek(parser, 0);
    switch (current->kind) {
    case K(OpenBracketToken):
    case K(ArgListKeyword):
    case K(OpenParenToken):
        return true;
    case K(IdentifierToken):
        return ops->true_identifier(parser);
    default:
        if (current->kind == K(DelegateKeyword) && tokens->peek(parser, 1)->kind == K(AsteriskToken)) return true;
        return cs_member_parameter_modifier(current, false) || ops->scoped(parser, false, false) ||
               cs_fact_is_predefined_type((CsSyntaxKind)tokens->peek(parser, 0)->kind);
    }
}

bool cs_member_parameter_modifiers(void* parser, const CsUsingParserOps* tokens, const CsParameterParserOps* ops,
                                   CsSyntaxBuilder* modifiers, bool pointer, bool lambda) {
    bool seen_scoped = false;
    for (;;) {
        CsGreenNode* modifier;
        if (cs_member_parameter_modifier(tokens->peek(parser, 0), false)) {
            modifier = tokens->eat_any(parser);
        } else {
            if (!ops->scoped(parser, pointer, lambda)) return true;
            if (seen_scoped) {
                const uint16_t next = tokens->peek(parser, 1)->kind;
                if (next == K(CloseParenToken) || next == K(CommaToken) || next == K(EqualsToken)) return true;
            }
            seen_scoped = true;
            modifier = tokens->eat_contextual(parser, K(ScopedKeyword));
        }
        if (!cs_green_builder_add(modifiers, modifier)) return false;
    }
}

CsGreenNode* cs_member_parameter(void* parser, const CsUsingParserOps* tokens, const CsParameterParserOps* ops,
                                  CsSyntaxArena* arena, CsSyntaxBuilder* modifiers, bool optional_name) {
    CsGreenNode* attributes = ops->attributes(parser);
    if (!cs_member_parameter_modifiers(parser, tokens, ops, modifiers, false, false)) return NULL;
    CsGreenNode* modifier_list;
    if (tokens->peek(parser, 0)->kind == K(ArgListKeyword)) {
        if (!cs_green_builder_list(arena, modifiers, &modifier_list)) return NULL;
        CsGreenNode* arglist = tokens->eat(parser, K(ArgListKeyword));
        return cs_factory_make_Parameter(attributes, modifier_list, NULL, arglist, NULL);
    }

    CsGreenNode* type = ops->type(parser);
    CsGreenNode* name = NULL;
    const bool identifier = tokens->peek(parser, 0)->kind == K(IdentifierToken);
    if (identifier && cs_parser_where_clause(parser, tokens)) {
        if (!optional_name) name = ops->missing_identifier(parser);
    } else if (!optional_name || identifier) {
        name = tokens->identifier(parser);
    }

    if (name && tokens->peek(parser, 0)->kind == K(OpenBracketToken) &&
        tokens->peek(parser, 1)->kind == K(CloseBracketToken)) {
        CsGreenNode* open = ops->bad_array(parser, tokens->eat_any(parser));
        CsGreenNode* close = tokens->eat_any(parser);
        CsGreenNode* brackets[] = {open, close};
        CsGreenNode* skipped = cs_green_make_slots(arena, K(List), true, brackets, 2);
        if (!skipped) return NULL;
        name = tokens->skip_trailing(parser, name, skipped);
    }
    CsGreenNode* equals = tokens->try_eat(parser, K(EqualsToken));
    if (!cs_green_builder_list(arena, modifiers, &modifier_list)) return NULL;
    CsGreenNode* value = equals ? cs_factory_make_EqualsValueClause(equals, tokens->expression(parser)) : NULL;
    return cs_factory_make_Parameter(attributes, modifier_list, type, name, value);
}

CsGreenNode* cs_member_parameter_list(void* parser, const CsUsingParserOps* tokens, CsParameterItems items,
                                      bool bracketed, bool required) {
    const CsSyntaxKind close_kind = bracketed ? K(CloseBracketToken) : K(CloseParenToken);
    CsGreenNode* open = tokens->eat(parser, bracketed ? K(OpenBracketToken) : K(OpenParenToken));
    CsGreenNode* parameters = items(parser, &open, close_kind, required);
    CsGreenNode* close = tokens->eat(parser, close_kind);
    return bracketed ? cs_factory_make_BracketedParameterList(open, parameters, close)
                     : cs_factory_make_ParameterList(open, parameters, close);
}

static CsGreenNode* event_with_accessors(void* parser, const CsUsingParserOps* tokens, const CsFieldParserOps* ops,
                                         CsSyntaxArena* arena, CsGreenNode* attributes, CsSyntaxBuilder* modifiers,
                                         CsGreenNode* keyword, CsGreenNode* type) {
    const CsEventName parts = ops->event_name(parser);
    const uint16_t next = tokens->peek(parser, 0)->kind;
    CsGreenNode* modifier_list;
    if (parts.qualifier && next != K(OpenBraceToken) && next != K(SemicolonToken)) {
        if (!cs_green_builder_list(arena, modifiers, &modifier_list)) return NULL;
        CsGreenNode* name = parts.name ? parts.name : ops->missing_name(parser, NULL);
        CsGreenNode* open = cs_green_missing_token(arena, K(OpenBraceToken), NULL, NULL);
        CsGreenNode* close = cs_green_missing_token(arena, K(CloseBraceToken), NULL, NULL);
        if (!open || !close) return NULL;
        CsGreenNode* accessors = cs_factory_make_AccessorList(open, NULL, close);
        return cs_factory_make_EventDeclaration(attributes, modifier_list, keyword, type, parts.qualifier, name,
                                                accessors, NULL);
    }

    CsGreenNode* name = parts.name;
    if (!name || name->kind != K(IdentifierToken)) name = ops->missing_name(parser, name);
    if (!(name->flags & CS_GREEN_NOT_MISSING) && (type->flags & CS_GREEN_NOT_MISSING))
        name = ops->error(parser, name, CS_MEMBER_ERR_IdentifierExpected);
    if (parts.type_parameters) {
        name = tokens->skip_trailing(parser, name, parts.type_parameters);
        name = ops->error(parser, name, CS_MEMBER_ERR_UnexpectedGenericName);
    }

    CsGreenNode* semicolon = NULL;
    CsGreenNode* accessors = NULL;
    if (parts.qualifier && tokens->peek(parser, 0)->kind == K(SemicolonToken))
        semicolon = tokens->eat(parser, K(SemicolonToken));
    else
        accessors = ops->event_accessors(parser);
    if (!cs_green_builder_list(arena, modifiers, &modifier_list)) return NULL;
    CsGreenNode* result = cs_factory_make_EventDeclaration(attributes, modifier_list, keyword, type, parts.qualifier,
                                                           name, accessors, semicolon);
    if (tokens->peek(parser, 0)->kind == K(SemicolonToken)) {
        CsGreenNode* extra = ops->error(parser, tokens->eat_any(parser), CS_MEMBER_ERR_UnexpectedSemicolon);
        result = tokens->skip_trailing(parser, result, extra);
    }
    return result;
}

CsGreenNode* cs_member_field(void* parser, const CsUsingParserOps* tokens, const CsFieldParserOps* ops,
                              CsSyntaxArena* arena, CsGreenNode* attributes, CsSyntaxBuilder* modifiers,
                              CsGreenNode* type, CsSyntaxKind parent, CsFieldProduction production) {
    CsGreenNode* keyword = NULL;
    CsGreenNode* modifier_list = NULL;
    if (production == CS_FIELD_FIXED) {
        if (!cs_green_builder_add(modifiers, tokens->eat_any(parser))) return NULL;
        type = tokens->type(parser);
        if (!cs_green_builder_list(arena, modifiers, &modifier_list)) return NULL;
    } else if (production == CS_FIELD_EVENT) {
        keyword = tokens->eat_any(parser);
        type = tokens->type(parser);
        if (!cs_member_field_start(parser, tokens, true, parent == K(CompilationUnit)))
            return event_with_accessors(parser, tokens, ops, arena, attributes, modifiers, keyword, type);
    }

    CsGreenNode* variables = ops->variables(parser, type, parent, production);
    if (production == CS_FIELD_EVENT && tokens->peek(parser, 0)->kind == K(DotToken))
        keyword = ops->error(parser, keyword, CS_MEMBER_ERR_ExplicitEventFieldImpl);
    if (production == CS_FIELD_NORMAL && modifiers->count) {
        CsGreenNode* last = ((CsGreenNode**)modifiers->data)[modifiers->count - 1];
        if (last->type == CS_GREEN_TOKEN && last->kind == K(ScopedKeyword)) {
            type = cs_factory_make_ScopedType(last, type);
            --modifiers->count;
        }
    }
    if (production != CS_FIELD_FIXED && !cs_green_builder_list(arena, modifiers, &modifier_list)) return NULL;
    CsGreenNode* declaration = cs_factory_make_VariableDeclaration(type, variables);
    CsGreenNode* semicolon = tokens->eat(parser, K(SemicolonToken));
    return keyword ? cs_factory_make_EventFieldDeclaration(attributes, modifier_list, keyword, declaration, semicolon)
                   : cs_factory_make_FieldDeclaration(attributes, modifier_list, declaration, semicolon);
}

bool cs_member_skip_list(void* parser, const CsUsingParserOps* tokens, const CsMemberSkipOps* ops,
                          void* context, CsSyntaxArena* arena, CsSyntaxBuilder* nodes,
                          CsGreenNode** trivia, bool* aborted) {
    *aborted = false;
    while (ops->unexpected(context)) {
        if (ops->abort(context)) {
            *aborted = true;
            break;
        }
        CsGreenNode* token;
        if (!nodes->count && !(tokens->peek(parser, 0)->flags & CS_GREEN_DIAGNOSTICS))
            token = ops->diagnose(context);
        else
            token = tokens->eat_any(parser);
        if (!cs_green_builder_add(nodes, token)) return false;
    }
    return cs_green_builder_list(arena, nodes, trivia);
}

static int token_width(const CsGreenNode* token) {
    return token->full_width - cs_green_trivia_width(token, false) - cs_green_trivia_width(token, true);
}

bool cs_member_adjacent(const CsGreenNode* left, const CsGreenNode* right) {
    return cs_green_trivia_width(left, true) == 0 && cs_green_trivia_width(right, false) == 0;
}

static CsGreenNode* merge_shift_operator(void* parser, const CsUsingParserOps* tokens, CsSyntaxArena* arena,
                                         CsGreenNode* first) {
    const CsGreenNode* next = tokens->peek(parser, 0);
    if (first->kind != K(GreaterThanToken) ||
        (next->kind != K(GreaterThanToken) && next->kind != K(GreaterThanEqualsToken)) ||
        !cs_member_adjacent(first, next)) return first;

    CsGreenNode* last = tokens->eat_any(parser);
    CsSyntaxKind kind = K(GreaterThanGreaterThanEqualsToken);
    if (last->kind == K(GreaterThanToken)) {
        kind = K(GreaterThanGreaterThanToken);
        next = tokens->peek(parser, 0);
        if ((next->kind == K(GreaterThanToken) || next->kind == K(GreaterThanEqualsToken)) && cs_member_adjacent(last, next)) {
            last = tokens->eat_any(parser);
            kind = last->kind == K(GreaterThanToken) ? K(GreaterThanGreaterThanGreaterThanToken)
                                                   : K(GreaterThanGreaterThanGreaterThanEqualsToken);
        }
    }
    return cs_green_default_token(arena, kind, first->leading, last->trailing);
}

static CsGreenNode* check_operator_arity(void* parser, const CsOperatorParserOps* ops, CsGreenNode* op,
                                         int arity, int offset, int width) {
    const CsSyntaxKind kind = (CsSyntaxKind)op->kind;
    const bool missing = !(op->flags & CS_GREEN_NOT_MISSING);
    const bool unary = cs_fact_is_overloadable_unary_operator(kind);
    const bool binary = cs_fact_is_overloadable_binary_operator(kind);
    const bool compound = cs_fact_is_overloadable_compound_assignment_operator(kind);
    if (arity == 1) {
        if (missing || !(unary || compound))
            return ops->error(parser, op, CS_MEMBER_ERR_OvlUnaryOperatorExpected, offset, width, K(None));
    } else if (arity == 2) {
        if (missing || !binary)
            return ops->error(parser, op, CS_MEMBER_ERR_OvlBinaryOperatorExpected, offset, width, K(None));
    } else if (missing) {
        return ops->error(parser, op, CS_MEMBER_ERR_OvlOperatorExpected, offset, width, K(None));
    } else if (binary) {
        return ops->error(parser, op, CS_MEMBER_ERR_BadBinOpArgs, -1, 0, kind);
    } else if (unary) {
        if ((kind != K(PlusPlusToken) && kind != K(MinusMinusToken)) || arity != 0)
            return ops->error(parser, op, CS_MEMBER_ERR_BadUnOpArgs, -1, 0, kind);
    } else if (compound) {
        return ops->error(parser, op, CS_MEMBER_ERR_BadCompoundAssignmentOpArgs, -1, 0, kind);
    } else {
        return ops->error(parser, op, CS_MEMBER_ERR_OvlOperatorExpected, -1, 0, K(None));
    }
    return op;
}

CsGreenNode* cs_member_operator(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* bodies,
                                const CsOperatorParserOps* ops, void* context, CsSyntaxArena* arena,
                                const CsMemberHeader* header) {
    CsGreenNode* type = header->return_type;
    const CsGreenNode* first = tokens->peek(parser, 0);
    if ((first->kind == K(ExplicitKeyword) || first->kind == K(ImplicitKeyword)) &&
        tokens->peek(parser, 1)->kind == K(OperatorKeyword)) {
        CsGreenNode* conversion = ops->conversion_with_type(context, first);
        if (conversion) return conversion;
    }

    CsGreenNode* keyword = tokens->eat(parser, K(OperatorKeyword));
    CsGreenNode* checked = ops->checked_token(parser, &keyword);
    const CsGreenNode* current = tokens->peek(parser, 0);
    const CsSyntaxKind current_kind = (CsSyntaxKind)current->kind;
    CsGreenNode* op;
    int offset;
    int width;
    if (!cs_fact_is_any_overloadable_operator(current_kind) &&
        (current_kind == K(ImplicitKeyword) || current_kind == K(ExplicitKeyword))) {
        offset = 0;
        width = token_width(current);
        op = ops->missing(parser, tokens->eat_any(parser));
        if (!(type->flags & CS_GREEN_NOT_MISSING))
            op = ops->error(parser, op, CS_MEMBER_ERR_BadOperatorSyntax, offset, width, K(PlusToken));
        else
            type = ops->error(parser, type, CS_MEMBER_ERR_BadOperatorSyntax, -1, 0, K(PlusToken));
    } else {
        op = cs_fact_is_any_overloadable_operator(current_kind) ? tokens->eat_any(parser) : ops->invalid_token(parser);
        offset = cs_green_trivia_width(op, false);
        width = token_width(op);
        CsGreenNode* merged = merge_shift_operator(parser, tokens, arena, op);
        if (!merged) return NULL;
        if (merged != op) width = token_width(merged);
        op = merged;
    }
    const CsSyntaxKind kind = (CsSyntaxKind)op->kind;
    CsGreenNode* parameters = bodies->parameters(parser);
    op = check_operator_arity(parser, ops, op, ops->parameter_count(parameters), offset, width);
    const CsMemberBody body = cs_member_body(parser, tokens, bodies, true);
    if (!(kind == K(IsKeyword) || cs_fact_is_overloadable_unary_operator(kind) ||
          cs_fact_is_overloadable_binary_operator(kind) || cs_fact_is_overloadable_compound_assignment_operator(kind)))
        op = ops->missing(parser, op);
    CsGreenNode* modifiers;
    if (!cs_green_builder_list(arena, header->modifiers, &modifiers)) return NULL;
    return cs_factory_make_OperatorDeclaration(header->attributes, modifiers, type, header->explicit_interface,
                                               keyword, checked, op, parameters, body.block, body.expression, body.semicolon);
}

static bool conversion_style(uint16_t kind) {
    return kind == K(ImplicitKeyword) || kind == K(ExplicitKeyword);
}

static bool explicit_separator(uint16_t kind) {
    return kind == K(DotToken) || kind == K(ColonColonToken);
}

static bool conversion_lookahead(void* parser, const CsUsingParserOps* tokens, const CsConversionParserOps* ops) {
    uint16_t separator = K(None);
    bool have_name = false;
    if (tokens->peek(parser, 0)->kind == K(IdentifierToken)) {
        while (tokens->peek(parser, 0)->kind != K(OperatorKeyword) && ops->scan_name_part(parser, true)) {
            have_name = true;
            const uint16_t kind = tokens->peek(parser, 0)->kind;
            separator = explicit_separator(kind) ? kind : K(None);
            if (separator != K(None)) tokens->eat_any(parser);
        }
    }
    if (tokens->peek(parser, 0)->kind != K(OperatorKeyword) || (have_name && separator != K(DotToken))) return false;
    const uint16_t kind = tokens->peek(parser, 1)->kind;
    const int offset = kind == K(CheckedKeyword) || kind == K(UncheckedKeyword) ? 2 : 1;
    return !cs_fact_is_any_overloadable_operator((CsSyntaxKind)tokens->peek(parser, offset)->kind);
}

static CsGreenNode* conversion_interface(void* parser, const CsUsingParserOps* tokens,
                                          const CsConversionParserOps* ops) {
    if (tokens->peek(parser, 0)->kind != K(IdentifierToken)) return NULL;
    CsGreenNode* name = NULL;
    CsGreenNode* separator = NULL;
    while (tokens->peek(parser, 0)->kind != K(OperatorKeyword) && ops->scan_name_part(parser, false))
        ops->accumulate_name(parser, &name, &separator);

    if (separator && separator->kind == K(ColonColonToken)) separator = ops->alias_separator(parser, separator);
    if (!name) return NULL;
    if (separator->kind != K(DotToken)) separator = ops->missing_dot(parser, separator);
    return cs_factory_make_ExplicitInterfaceSpecifier(name, separator);
}

CsGreenNode* cs_member_conversion(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* bodies,
                                   const CsConversionParserOps* ops, void* checkpoint, CsSyntaxArena* arena,
                                   CsGreenNode* attributes, CsSyntaxBuilder* modifiers, bool* recognized) {
    *recognized = true;
    if (!conversion_style(tokens->peek(parser, 0)->kind)) {
        *recognized = conversion_lookahead(parser, tokens, ops);
        ops->rewind(checkpoint);
        if (!*recognized) return NULL;
    }
    CsGreenNode* style = conversion_style(tokens->peek(parser, 0)->kind)
        ? tokens->eat_any(parser) : tokens->eat(parser, K(ExplicitKeyword));
    CsGreenNode* qualifier = conversion_interface(parser, tokens, ops);
    if ((style->flags & CS_GREEN_NOT_MISSING) && qualifier && tokens->peek(parser, 0)->kind != K(OperatorKeyword) &&
        cs_green_list_any(style->trailing, K(EndOfLineTrivia))) {
        ops->rewind(checkpoint);
        style = tokens->eat_any(parser);
        CsGreenNode* keyword = tokens->eat(parser, K(OperatorKeyword));
        CsGreenNode* type = ops->missing_type(parser);
        CsGreenNode* list;
        if (!cs_green_builder_list(arena, modifiers, &list)) return NULL;
        CsGreenNode* open = cs_green_missing_token(arena, K(OpenParenToken), NULL, NULL);
        CsGreenNode* close = cs_green_missing_token(arena, K(CloseParenToken), NULL, NULL);
        CsGreenNode* semicolon = cs_green_missing_token(arena, K(SemicolonToken), NULL, NULL);
        if (!open || !close || !semicolon) return NULL;
        CsGreenNode* parameters = cs_factory_make_ParameterList(open, NULL, close);
        return cs_factory_make_ConversionOperatorDeclaration(attributes, list, style, NULL, keyword, NULL, type,
                                                             parameters, NULL, NULL, semicolon);
    }

    CsGreenNode* keyword = tokens->eat(parser, K(OperatorKeyword));
    CsGreenNode* checked = ops->checked_token(parser, &keyword);
    ops->replace_checkpoint(checkpoint);
    const bool could_be_parameters = tokens->peek(parser, 0)->kind == K(OpenParenToken);
    CsGreenNode* type = tokens->type(parser);
    if (could_be_parameters && type->kind == K(TupleType) && ops->missing_conversion_type(type) &&
        tokens->peek(parser, 0)->kind != K(OpenParenToken)) {
        ops->rewind(checkpoint);
        type = tokens->identifier_name(parser);
    }

    CsGreenNode* parameters = bodies->parameters(parser);
    const CsMemberBody body = cs_member_body(parser, tokens, bodies, true);
    CsGreenNode* list;
    if (!cs_green_builder_list(arena, modifiers, &list)) return NULL;
    return cs_factory_make_ConversionOperatorDeclaration(attributes, list, style, qualifier, keyword, checked, type,
                                                         parameters, body.block, body.expression, body.semicolon);
}

CsGreenNode* cs_member_nested(void* parser, const CsUsingParserOps* tokens, const CsNestedMemberOps* ops, void* context) {
    bool possible_type = false;
    ops->attributes_and_modifiers(context, &possible_type);
    const CsNestedName no_name = {0};
    const CsGreenNode* current = tokens->peek(parser, 0);
    if (cs_member_extension_start(current)) return ops->parse(context, CS_NESTED_EXTENSION, NULL, no_name);
    switch (current->kind) {
    case K(IdentifierToken):
        if (tokens->peek(parser, 1)->kind == K(OpenParenToken))
            return ops->parse(context, CS_NESTED_CONSTRUCTOR, NULL, no_name);
        break;
    case K(TildeToken):
        return ops->parse(context, CS_NESTED_DESTRUCTOR, NULL, no_name);
    case K(ConstKeyword):
        return ops->parse(context, CS_NESTED_CONSTANT, NULL, no_name);
    case K(EventKeyword):
        return ops->parse(context, CS_NESTED_EVENT, NULL, no_name);
    case K(FixedKeyword):
        return ops->parse(context, CS_NESTED_FIXED, NULL, no_name);
    default:
        break;
    }

    CsGreenNode* result = ops->conversion(context);
    if (result) return result;
    if (possible_type && cs_member_type_start(parser, tokens))
        return ops->parse(context, CS_NESTED_TYPE, NULL, no_name);

    CsGreenNode* type = ops->return_type(context);
    if (ops->misplaced_modifier(context, type, &result)) return result;
    for (;;) {
        CsNestedName name = {0};
        if (type->kind != K(RefType) && ops->operator_start(context, &name.qualifier))
            return ops->parse(context, CS_NESTED_OPERATOR, type, name);
        if (cs_member_field_start(parser, tokens, false, false))
            return ops->parse(context, CS_NESTED_FIELD, type, name);
        ops->member_name(context, &name);
        if (ops->incomplete(context, type, name, &result)) return result;
        if (ops->reconsider_async(context, &type, name)) continue;
        if (ops->property_or_indexer(context, type, name, &result)) return result;
        return ops->parse(context, CS_NESTED_METHOD, type, name);
    }
}

CsGreenNode* cs_member_top_statement(void* parser, const CsUsingParserOps* tokens,
                                     const CsTopStatementOps* ops, void* context) {
    CsTopStatement production;
    switch (tokens->peek(parser, 0)->kind) {
    case K(UnsafeKeyword):
        if (tokens->peek(parser, 1)->kind != K(OpenBraceToken)) return NULL;
        production = CS_TOP_UNSAFE;
        break;
    case K(FixedKeyword):
        if (tokens->peek(parser, 1)->kind != K(OpenParenToken)) return NULL;
        production = CS_TOP_FIXED;
        break;
    case K(DelegateKeyword):
        if (!ops->anonymous_delegate(context)) return NULL;
        production = CS_TOP_EXPRESSION;
        break;
    case K(NewKeyword):
        if (!ops->new_expression(context)) return NULL;
        production = CS_TOP_EXPRESSION;
        break;
    default:
        return NULL;
    }
    return cs_factory_make_GlobalStatement(NULL, NULL, ops->statement(context, production));
}

static const CsGreenNode* statement_field(const CsGreenNode* statement, unsigned field) {
    const int slot = cs_factory_field_slot((CsSyntaxKind)statement->kind, field);
    return slot >= 0 && slot < statement->slot_count ? statement->slots[slot] : NULL;
}

bool cs_member_accept_top_statement(const CsGreenNode* statement, unsigned expression_field,
                                    unsigned semicolon_field, unsigned using_field) {
    if (!statement) return false;
    switch (statement->kind) {
    case K(LocalFunctionStatement):
        return false;
    case K(ExpressionStatement): {
        const CsGreenNode* expression = statement_field(statement, expression_field);
        const CsGreenNode* semicolon = statement_field(statement, semicolon_field);
        return !(expression && expression->kind == K(IdentifierName) &&
                 semicolon && !(semicolon->flags & CS_GREEN_NOT_MISSING));
    }
    case K(LocalDeclarationStatement):
        return statement_field(statement, using_field) != NULL;
    default:
        return true;
    }
}

bool cs_member_top_declaration(void* parser, const CsUsingParserOps* tokens, const CsTopDeclarationOps* ops,
                                void* context, bool prefixed, bool possible_type, CsGreenNode** result) {
    const uint16_t kind = tokens->peek(parser, 0)->kind;
    if (prefixed && kind == K(IdentifierToken) && tokens->peek(parser, 1)->kind == K(OpenParenToken)) {
        *result = ops->local(context, K(LocalFunctionStatement));
        if (*result) return true;
    }

    switch (kind) {
    case K(ConstKeyword):
        *result = ops->local(context, K(LocalDeclarationStatement));
        if (!*result) *result = ops->declaration(context, CS_TOP_CONSTANT);
        return true;
    case K(EventKeyword):
        *result = ops->declaration(context, CS_TOP_EVENT);
        return true;
    case K(FixedKeyword):
        *result = ops->declaration(context, CS_TOP_BUFFER);
        return true;
    default:
        break;
    }

    *result = ops->conversion(context);
    if (*result) return true;
    if (tokens->peek(parser, 0)->kind == K(NamespaceKeyword)) {
        *result = ops->declaration(context, CS_TOP_NAMESPACE);
        return true;
    }
    if (possible_type && cs_member_type_start(parser, tokens)) {
        *result = ops->declaration(context, CS_TOP_TYPE);
        return true;
    }
    return false;
}

CsGreenNode* cs_member_top_typed(void* parser, const CsUsingParserOps* tokens, const CsNestedMemberOps* members,
                                 const CsTopTypedOps* ops, void* context, CsGreenNode* type, bool attributes,
                                 bool modifiers) {
    CsGreenNode* result = NULL;
    if (!modifiers && (type->kind == K(RefType) || !ops->operator_probe(context))) {
        result = ops->regular_statement(context);
        if (result) return result;
    }
    if (members->misplaced_modifier(context, type, &result)) return result;

    for (;;) {
        const bool ref_type = type->kind == K(RefType);
        CsNestedName name = {0};
        if (!ref_type && members->operator_start(context, &name.qualifier))
            return members->parse(context, CS_NESTED_OPERATOR, type, name);

        if (cs_member_field_start(parser, tokens, false, true)) {
            result = ops->field_local(context, ref_type);
            if (result) return result;
            if (!ref_type) return members->parse(context, CS_NESTED_FIELD, type, name);
        }

        members->member_name(context, &name);
        if (!modifiers && !attributes && !name.qualifier && !name.identifier && !name.type_parameters &&
            (type->flags & CS_GREEN_NOT_MISSING) && !ref_type && !ops->using_directive(context)) {
            result = ops->local(context, K(LocalDeclarationStatement));
            if (result) return result;
        }
        if (members->incomplete(context, type, name, &result)) return result;
        if (members->reconsider_async(context, &type, name)) continue;
        if (members->property_or_indexer(context, type, name, &result)) return result;

        if (!name.qualifier) {
            result = ops->local(context, K(LocalFunctionStatement));
            if (result) return result;
        }
        if (!modifiers) {
            result = ops->statement_retry(context);
            if (result) return result;
        }
        return members->parse(context, CS_NESTED_METHOD, type, name);
    }
}

static int diagnostic_after(const CsGreenNode* node, const CsGreenNode* next) {
    return node->full_width - cs_green_trivia_width(node, false) + cs_green_trivia_width(next, false);
}

bool cs_member_misplaced_modifier(void* parser, const CsUsingParserOps* tokens, const CsIncompleteMemberOps* ops,
                                   void* context, const CsMemberHeader* header, CsGreenNode** result) {
    *result = NULL;
    const CsGreenNode* current = tokens->peek(parser, 0);
    const CsSyntaxKind contextual = (CsSyntaxKind)current->contextual_kind;
    if (contextual == K(PartialKeyword) || contextual == K(AsyncKeyword) || contextual == K(RequiredKeyword) ||
        contextual == K(FileKeyword) ||
        !cs_parser_declaration_modifier((CsSyntaxKind)current->kind, contextual) ||
        !cs_member_complete(header->return_type)) return false;

    CsGreenNode* type = header->return_type;
    type = ops->diagnose(context, type, current, CS_MEMBER_ERR_BadModifierLocation,
                         diagnostic_after(type, current), token_width(current));
    *result = cs_factory_make_IncompleteMember(header->attributes, ops->modifiers(context), type);
    return true;
}

static bool looks_like_property(const CsIncompleteMemberOps* ops, void* context, CsGreenNode* type) {
    if (!(type->flags & CS_GREEN_NOT_MISSING) || ops->contains_error(context, type)) return false;
    const CsGreenNode* property_type = type->kind == K(RefType) ? statement_field(type, ops->type_field) : type;
    if (!property_type || property_type->kind != K(IdentifierName)) return true;
    const CsGreenNode* name = statement_field(property_type, ops->identifier_field);
    return !name || !cs_fact_is_keyword_kind((CsSyntaxKind)name->contextual_kind);
}

bool cs_member_incomplete(void* parser, const CsUsingParserOps* tokens, const CsIncompleteMemberOps* ops,
                           void* context, const CsMemberHeader* header, CsSyntaxKind parent, CsGreenNode** result) {
    *result = NULL;
    if (header->explicit_interface || header->name || header->type_parameters) return false;
    CsGreenNode* type = header->return_type;
    const bool modifiers = header->modifiers && header->modifiers->count;
    if ((modifiers || looks_like_property(ops, context, type)) && cs_member_property_body(parser, tokens, 0))
        return false;
    const bool missing = !(type->flags & CS_GREEN_NOT_MISSING);
    if (!header->attributes && !modifiers && missing && type->kind != K(RefType)) return true;

    CsGreenNode* node = cs_factory_make_IncompleteMember(header->attributes, ops->modifiers(context), missing ? NULL : type);
    if (!ops->contains_error(context, node)) {
        if (parent == K(NamespaceDeclaration) || parent == K(FileScopedNamespaceDeclaration) || parent == K(CompilationUnit)) {
            node = ops->namespace_error(context, node);
        } else {
            const CsGreenNode* current = tokens->peek(parser, 0);
            node = ops->diagnose(context, node, current, CS_MEMBER_ERR_InvalidMemberDecl,
                                 diagnostic_after(node, current), token_width(current));
        }
    }
    *result = node;
    return true;
}

CsGreenNode* cs_member_async_token(const CsGreenNode* type, const CsGreenNode* identifier,
                                   const CsGreenNode* type_parameters, CsSyntaxKind next,
                                   const CsSyntaxBuilder* modifiers, unsigned identifier_field) {
    if (type->kind != K(IdentifierName) || !identifier || identifier->kind != K(IdentifierToken)) return NULL;
    if (!(type_parameters && (type_parameters->flags & CS_GREEN_DIAGNOSTICS)) &&
        (next == K(OpenParenToken) || next == K(OpenBraceToken) || next == K(EqualsGreaterThanToken))) return NULL;
    const int slot = cs_factory_field_slot(K(IdentifierName), identifier_field);
    CsGreenNode* token = slot >= 0 && slot < type->slot_count ? type->slots[slot] : NULL;
    if (!token || token->contextual_kind != K(AsyncKeyword) || cs_green_builder_any(modifiers, K(AsyncKeyword)))
        return NULL;
    return token;
}

CsPropertyProduction cs_member_property_production(void* parser, const CsUsingParserOps* tokens,
                                                    const CsGreenNode* identifier) {
    if (identifier && identifier->kind == K(ThisKeyword)) return CS_PROPERTY_INDEXER;
    return cs_member_property_body(parser, tokens, 0) ? CS_PROPERTY_DECLARATION : CS_PROPERTY_NONE;
}

static bool declaration_modifier(const CsGreenNode* token) {
    return cs_parser_declaration_modifier((CsSyntaxKind)token->kind, (CsSyntaxKind)token->contextual_kind) != 0;
}

bool cs_member_accessor_modifier(void* parser, const CsUsingParserOps* tokens) {
    if (!declaration_modifier(tokens->peek(parser, 0))) return false;
    int offset = 1;
    const CsGreenNode* next = tokens->peek(parser, offset);
    while (declaration_modifier(next)) next = tokens->peek(parser, ++offset);
    return next->kind == K(CloseBraceToken) || next->kind == K(EndOfFileToken) ||
           accessor_kind(next) != K(UnknownAccessorDeclaration);
}

bool cs_member_possible_accessor(void* parser, const CsUsingParserOps* tokens, bool (*possible_attribute)(void*)) {
    const CsGreenNode* current = tokens->peek(parser, 0);
    return current->kind == K(IdentifierToken) || possible_attribute(parser) ||
           accessor_kind(current) != K(UnknownAccessorDeclaration) || current->kind == K(OpenBraceToken) ||
           current->kind == K(SemicolonToken) || cs_member_accessor_modifier(parser, tokens);
}

CsGreenNode* cs_member_ref_expression(void* parser, const CsUsingParserOps* tokens, bool (*possible_lambda)(void*),
                                       bool arrow) {
    CsGreenNode* arrow_token = arrow ? tokens->eat(parser, K(EqualsGreaterThanToken)) : NULL;
    CsGreenNode* ref = NULL;
    if (tokens->peek(parser, 0)->kind == K(RefKeyword) && !possible_lambda(parser)) ref = tokens->eat_any(parser);
    CsGreenNode* expression = tokens->expression(parser);
    if (ref) expression = cs_factory_make_RefExpression(ref, expression);
    return arrow ? cs_factory_make_ArrowExpressionClause(arrow_token, expression) : expression;
}

CsUsingStart cs_member_using_start(void* parser, const CsUsingParserOps* tokens) {
    const CsGreenNode* current = tokens->peek(parser, 0);
    if (current->kind == K(UsingKeyword)) return CS_USING_PLAIN;
    if (current->contextual_kind == K(GlobalKeyword) && tokens->peek(parser, 1)->kind == K(UsingKeyword))
        return CS_USING_GLOBAL;
    return CS_USING_NONE;
}

void cs_member_attach_list_trivia(void* parser, const CsUsingParserOps* tokens, CsSyntaxBuilder* list,
                                  CsGreenNode* skipped, CsGreenNode** remainder) {
    *remainder = skipped;
    if (skipped && list->count) {
        CsGreenNode** items = list->data;
        CsGreenNode** last = &items[list->count - 1];
        *last = tokens->skip_trailing(parser, *last, skipped);
        *remainder = NULL;
    }
}

CsGreenNode* cs_member_checked(void* parser, const CsUsingParserOps* tokens, CsGreenNode** keyword,
                               CsGreenNode* (*report)(void* parser, CsGreenNode* token)) {
    if (tokens->peek(parser, 0)->kind != K(UncheckedKeyword)) return tokens->try_eat(parser, K(CheckedKeyword));
    CsGreenNode* misplaced = report(parser, tokens->eat_any(parser));
    *keyword = tokens->skip_trailing(parser, *keyword, misplaced);
    return NULL;
}

#undef K
