#include "csharp_parser_directives.h"
#include "csharp_syntax_constructors.h"
#include "csharp_syntax_metadata.h"

#include <string.h>

#define K(name) CS_SYNTAX_KIND_##name

bool cs_parser_scan_extern_alias(void* parser, const CsUsingParserOps* ops) {
    if (ops->peek(parser, 0)->kind != K(ExternKeyword)) return false;
    const CsGreenNode* alias = ops->peek(parser, 1);
    return alias->kind == K(IdentifierToken) && alias->contextual_kind == K(AliasKeyword) &&
           ops->peek(parser, 2)->kind == K(IdentifierToken) && ops->peek(parser, 3)->kind == K(SemicolonToken);
}

CsGreenNode* cs_parser_extern_alias(void* parser, const CsUsingParserOps* ops) {
    CsGreenNode* external = ops->eat(parser, K(ExternKeyword));
    CsGreenNode* alias = ops->eat_contextual(parser, K(AliasKeyword));
    CsGreenNode* identifier = ops->identifier(parser);
    CsGreenNode* semicolon = ops->eat(parser, K(SemicolonToken));
    return cs_factory_make_ExternAliasDirective(external, alias, identifier, semicolon);
}

CsGreenNode* cs_parser_name_equals(void* parser, const CsUsingParserOps* ops) {
    CsGreenNode* name = cs_factory_make_IdentifierName(ops->identifier(parser));
    CsGreenNode* equals = ops->eat(parser, K(EqualsToken));
    return cs_factory_make_NameEquals(name, equals);
}

CsGreenNode* cs_parser_using(void* parser, const CsUsingParserOps* ops, CsSyntaxArena* arena) {
    CsGreenNode* global = NULL;
    if (ops->peek(parser, 0)->contextual_kind == K(GlobalKeyword))
        global = ops->convert_keyword(parser, ops->eat_any(parser));

    CsGreenNode* using_token = ops->eat(parser, K(UsingKeyword));
    CsGreenNode* static_token = ops->try_eat(parser, K(StaticKeyword));
    CsGreenNode* unsafe_token = ops->try_eat(parser, K(UnsafeKeyword));
    if (!static_token && unsafe_token && ops->peek(parser, 0)->kind == K(StaticKeyword)) {
        static_token = cs_green_missing_token(arena, K(StaticKeyword), NULL, NULL);
        if (!static_token) return NULL;
        CsGreenNode* skipped = ops->bad_static(parser, ops->eat_any(parser));
        unsafe_token = ops->skip_trailing(parser, unsafe_token, skipped);
    }

    CsGreenNode* alias = ops->is_assignment(parser) ? cs_parser_name_equals(parser, ops) : NULL;
    const bool function_pointer = alias && ops->peek(parser, 0)->kind == K(DelegateKeyword);
    CsGreenNode* type;
    CsGreenNode* semicolon;
    if (!function_pointer && ops->namespace_member(parser)) {
        /* Leave the next top-level construct untouched when the directive is incomplete. */
        type = cs_factory_make_IdentifierName(ops->missing(parser, K(IdentifierToken),
                                                           (CsSyntaxKind)ops->peek(parser, 0)->kind));
        semicolon = cs_green_missing_token(arena, K(SemicolonToken), NULL, NULL);
        if (!semicolon) return NULL;
    } else {
        type = alias ? ops->type(parser) : ops->qualified_name(parser);
        if (!(type->flags & CS_GREEN_NOT_MISSING) && ops->peek(parser, 1)->kind == K(SemicolonToken))
            type = ops->skip_trailing(parser, type, ops->eat_any(parser));
        semicolon = ops->eat(parser, K(SemicolonToken));
    }
    return cs_factory_make_UsingDirective(global, using_token, static_token, unsafe_token, alias, type, semicolon);
}

CsGreenNode* cs_parser_attribute_argument(void* parser, const CsUsingParserOps* ops) {
    CsGreenNode* name_equals = NULL;
    CsGreenNode* name_colon = NULL;
    if (ops->peek(parser, 0)->kind == K(IdentifierToken)) {
        switch (ops->peek(parser, 1)->kind) {
        case K(EqualsToken):
            name_equals = cs_parser_name_equals(parser, ops);
            break;
        case K(ColonToken): {
            CsGreenNode* name = ops->identifier_name(parser);
            CsGreenNode* colon = ops->eat(parser, K(ColonToken));
            name_colon = cs_factory_make_NameColon(name, colon);
            break;
        }
        default:
            break;
        }
    }
    CsGreenNode* expression = ops->expression(parser);
    return cs_factory_make_AttributeArgument(name_equals, name_colon, expression);
}

CsGreenNode* cs_parser_namespace(void* parser, const CsUsingParserOps* tokens, const CsNamespaceParserOps* ops,
                                  void* context, CsGreenNode* attributes) {
    CsGreenNode* keyword = tokens->eat(parser, K(NamespaceKeyword));
    CsGreenNode* name = tokens->qualified_name(parser);
    const uint16_t next = tokens->peek(parser, 0)->kind;
    if (next == K(SemicolonToken)) {
        CsGreenNode* semicolon = tokens->eat(parser, K(SemicolonToken));
        ops->body(context, &semicolon, K(FileScopedNamespaceDeclaration));
        const CsNamespaceLists body = ops->lists(context);
        return cs_factory_make_FileScopedNamespaceDeclaration(attributes, ops->modifiers(context), keyword, name,
                                                              semicolon, body.externs, body.usings, body.members);
    }

    CsGreenNode* open = next == K(OpenBraceToken) || tokens->namespace_member(parser)
        ? tokens->eat(parser, K(OpenBraceToken)) : ops->recover_brace(parser);
    ops->body(context, &open, K(NamespaceDeclaration));
    CsGreenNode* close = tokens->eat(parser, K(CloseBraceToken));
    CsGreenNode* semicolon = tokens->try_eat(parser, K(SemicolonToken));
    const CsNamespaceLists body = ops->lists(context);
    return cs_factory_make_NamespaceDeclaration(attributes, ops->modifiers(context), keyword, name, open,
                                                 body.externs, body.usings, body.members, close, semicolon);
}

CsGreenNode* cs_parser_compilation_unit(void* parser, const CsUsingParserOps* tokens,
                                         const CsNamespaceParserOps* ops, void* context) {
    CsGreenNode* opener = NULL;
    ops->body(context, &opener, K(CompilationUnit));
    CsGreenNode* eof = tokens->eat(parser, K(EndOfFileToken));
    const CsNamespaceLists body = ops->lists(context);
    CsGreenNode* unit = cs_factory_make_CompilationUnit(body.externs, body.usings, body.attributes, body.members, eof);
    return body.initial_bad ? ops->leading_skipped(parser, unit, body.initial_bad) : unit;
}

enum {
#define CS_ERROR(name, number, severity, message) CS_PARSE_##name = number,
#include "csharp_errors.inc"
#undef CS_ERROR
};

typedef enum {
    NS_NONE, NS_EXTERNS, NS_USINGS, NS_ATTRIBUTES, NS_MEMBERS, NS_TYPES, NS_STATEMENTS_AFTER_TYPES
} NamespacePart;

static CsGreenNode* ordered_member(void* parser, const CsNamespaceBodyOps* ops, NamespacePart* seen,
                                   CsGreenNode* node) {
    switch (node->kind) {
    case K(GlobalStatement):
        if (*seen == NS_TYPES) {
            *seen = NS_STATEMENTS_AFTER_TYPES;
            return ops->error(parser, node, CS_PARSE_ERR_TopLevelStatementAfterNamespaceOrType, false);
        }
        break;
    case K(NamespaceDeclaration):
    case K(FileScopedNamespaceDeclaration):
    case K(EnumDeclaration):
    case K(StructDeclaration):
    case K(UnionDeclaration):
    case K(ClassDeclaration):
    case K(InterfaceDeclaration):
    case K(DelegateDeclaration):
    case K(RecordDeclaration):
    case K(RecordStructDeclaration):
        if (*seen < NS_TYPES) *seen = NS_TYPES;
        return node;
    default:
        break;
    }
    if (*seen < NS_MEMBERS) *seen = NS_MEMBERS;
    return node;
}

static void add_using(void* parser, const CsNamespaceBodyOps* ops, void* context, NamespacePart* seen) {
    ops->flush_pending(context, true);
    CsGreenNode* node = ops->using_decl(parser);
    if (*seen > NS_USINGS) {
        ops->add(context, CS_NS_SKIPPED, ops->error(parser, node, CS_PARSE_ERR_UsingAfterElements, false));
    } else {
        ops->add(context, CS_NS_USING, node);
        *seen = NS_USINGS;
    }
}

static bool type_only_member(const CsGreenNode* node) {
    if (!node) return false;
    switch (node->kind) {
    case K(ConstructorDeclaration):
    case K(ConversionOperatorDeclaration):
    case K(DestructorDeclaration):
    case K(EventDeclaration):
    case K(EventFieldDeclaration):
    case K(FieldDeclaration):
    case K(IndexerDeclaration):
    case K(MethodDeclaration):
    case K(OperatorDeclaration):
    case K(PropertyDeclaration):
        return true;
    default:
        return false;
    }
}

bool cs_parser_namespace_body(void* parser, const CsUsingParserOps* tokens, const CsNamespaceBodyOps* ops,
                              void* context, CsSyntaxKind parent, bool global) {
    NamespacePart seen = NS_NONE;
    bool report_unexpected = true;
    bool saw_type_only_member = false;
    for (;;) {
        const CsGreenNode* current = tokens->peek(parser, 0);
        switch (current->kind) {
        case K(NamespaceKeyword): {
            ops->flush_pending(context, false);
            CsGreenNode* node = ops->namespace_decl(context);
            ops->add(context, CS_NS_MEMBER, ordered_member(parser, ops, &seen, node));
            report_unexpected = true;
            continue;
        }
        case K(CloseBraceToken): {
            if (!global) return saw_type_only_member;
            ops->flush_pending(context, true);
            CsGreenNode* node = tokens->eat_any(parser);
            ops->add(context, CS_NS_SKIPPED, ops->error(parser, node, CS_PARSE_ERR_EOFExpected, false));
            report_unexpected = true;
            continue;
        }
        case K(EndOfFileToken):
            return saw_type_only_member;
        case K(ExternKeyword): {
            if (global && !cs_parser_scan_extern_alias(parser, tokens)) break;
            ops->flush_pending(context, true);
            CsGreenNode* node = cs_parser_extern_alias(parser, tokens);
            if (seen > NS_EXTERNS) {
                ops->add(context, CS_NS_SKIPPED, ops->error(parser, node, CS_PARSE_ERR_ExternAfterElements, true));
            } else {
                ops->add(context, CS_NS_EXTERN, node);
                seen = NS_EXTERNS;
            }
            report_unexpected = true;
            continue;
        }
        case K(UsingKeyword):
            if (global && (tokens->peek(parser, 1)->kind == K(OpenParenToken) || ops->top_level_using(parser))) break;
            add_using(parser, ops, context, &seen);
            report_unexpected = true;
            continue;
        case K(IdentifierToken):
            if (current->contextual_kind != K(GlobalKeyword) || tokens->peek(parser, 1)->kind != K(UsingKeyword)) break;
            add_using(parser, ops, context, &seen);
            report_unexpected = true;
            continue;
        case K(OpenBracketToken): {
            CsGreenNode* node = ops->global_attribute(parser, parent == K(CompilationUnit));
            if (!node) break;
            ops->flush_pending(context, true);
            if (!global || seen > NS_ATTRIBUTES) {
                ops->add(context, CS_NS_SKIPPED, ops->misplaced_attribute(parser, node));
            } else {
                ops->add(context, CS_NS_ATTRIBUTE, node);
                seen = NS_ATTRIBUTES;
            }
            report_unexpected = true;
            continue;
        }
        default:
            break;
        }

        CsGreenNode* member = ops->member(parser, parent, global);
        saw_type_only_member |= type_only_member(member);
        if (!member) {
            ops->flush_pending(context, true);
            CsGreenNode* skipped = tokens->eat_any(parser);
            if (report_unexpected && !(skipped->flags & CS_GREEN_DIAGNOSTICS)) {
                skipped = ops->error(parser, skipped, CS_PARSE_ERR_EOFExpected, false);
                report_unexpected = false;
            }
            ops->add(context, CS_NS_SKIPPED, skipped);
        } else if (member->kind == K(IncompleteMember) && seen < NS_MEMBERS) {
            ops->add(context, CS_NS_PENDING, member);
            report_unexpected = true;
        } else {
            ops->flush_pending(context, false);
            ops->add(context, CS_NS_MEMBER, ordered_member(parser, ops, &seen, member));
            report_unexpected = true;
        }
    }
}

static int field_slot(const CsGreenNode* node, unsigned field) {
    return cs_factory_field_slot((CsSyntaxKind)node->kind, field);
}

static CsGreenNode* field_node(const CsGreenNode* node, unsigned field) {
    const int slot = field_slot(node, field);
    return slot >= 0 && slot < node->slot_count ? node->slots[slot] : NULL;
}

static CsGreenNode* reusable_close_brace(const CsGreenNode* node, const CsNamespaceRecoveryOps* ops) {
    if (!cs_factory_kind_derives_from((CsSyntaxKind)node->kind, "TypeDeclarationSyntax")) return NULL;
    if (field_node(node, ops->semicolon_field)) return NULL;
    CsGreenNode* brace = field_node(node, ops->close_brace_field);
    return brace && (brace->flags & CS_GREEN_NOT_MISSING) && !(brace->flags & CS_GREEN_DIAGNOSTICS)
        ? brace : NULL;
}

bool cs_parser_recover_namespace_members(void* parser, CsSyntaxArena* arena, const CsNamespaceRecoveryOps* ops,
                                         const CsSyntaxBuilder* members, CsSyntaxBuilder* output,
                                         CsSyntaxBuilder* type_members) {
    CsGreenNode* const* nodes = members->data;
    for (size_t i = 0; i < members->count;) {
        CsGreenNode* node = nodes[i++];
        CsGreenNode* brace = reusable_close_brace(node, ops);
        if (brace && i < members->count && type_only_member(nodes[i])) {
            type_members->count = 0;
            CsGreenNode* previous = field_node(node, ops->members_field);
            if (!cs_green_builder_add(type_members, previous) ||
                !cs_green_builder_add(type_members, ops->move_brace(parser, nodes[i++], brace))) return false;
            while (i < members->count && type_only_member(nodes[i])) {
                if (!cs_green_builder_add(type_members, nodes[i++])) return false;
            }
            CsGreenNode* close = ops->close_brace(parser, i == members->count);
            CsGreenNode* list;
            if (!cs_green_builder_list(arena, type_members, &list)) return false;
            const int members_slot = field_slot(node, ops->members_field);
            const int brace_slot = field_slot(node, ops->close_brace_field);
            node = cs_green_replace_slot(arena, node, members_slot, list,
                                         sizeof(CsGreenDiagnostic), _Alignof(CsGreenDiagnostic));
            if (!node) return false;
            node = cs_green_replace_slot(arena, node, brace_slot, close,
                                         sizeof(CsGreenDiagnostic), _Alignof(CsGreenDiagnostic));
            if (!node) return false;
        }
        if (!cs_green_builder_add(output, node)) return false;
    }
    return true;
}

bool cs_parser_is_terminator(void* parser, CsSyntaxKind current, uint32_t state,
                              const CsTerminatorPredicate* predicates, size_t count) {
    if (current == K(EndOfFileToken)) return true;
    for (size_t i = 0; i < count && state; ++i, state >>= 1) {
        if ((state & 1u) && predicates[i](parser)) return true;
    }
    return false;
}

bool cs_parser_type_modifier_or_keyword(CsSyntaxKind kind) {
    switch (kind) {
        case K(EnumKeyword):
        case K(DelegateKeyword):
        case K(ClassKeyword):
        case K(InterfaceKeyword):
        case K(StructKeyword):
        case K(AbstractKeyword):
        case K(InternalKeyword):
        case K(NewKeyword):
        case K(PrivateKeyword):
        case K(ProtectedKeyword):
        case K(PublicKeyword):
        case K(SealedKeyword):
        case K(StaticKeyword):
        case K(UnsafeKeyword):
            return true;
        default:
            return false;
    }
}

uint32_t cs_parser_declaration_modifier(CsSyntaxKind kind, CsSyntaxKind contextual_kind) {
    switch (kind) {
        case K(PublicKeyword):
            return 1u << 4;
        case K(InternalKeyword):
            return 1u << 6;
        case K(ProtectedKeyword):
            return 1u << 5;
        case K(PrivateKeyword):
            return 1u << 8;
        case K(SealedKeyword):
            return 1u << 1;
        case K(AbstractKeyword):
            return 1u << 0;
        case K(StaticKeyword):
            return 1u << 2;
        case K(VirtualKeyword):
            return 1u << 17;
        case K(ExternKeyword):
            return 1u << 13;
        case K(NewKeyword):
            return 1u << 3;
        case K(OverrideKeyword):
            return 1u << 18;
        case K(ReadOnlyKeyword):
            return 1u << 10;
        case K(VolatileKeyword):
            return 1u << 12;
        case K(UnsafeKeyword):
            return 1u << 15;
        case K(PartialKeyword):
            return 1u << 14;
        case K(AsyncKeyword):
            return 1u << 20;
        case K(RefKeyword):
            return 1u << 21;
        case K(IdentifierToken):
            switch (contextual_kind) {
                case K(PartialKeyword):
                    return 1u << 14;
                case K(AsyncKeyword):
                    return 1u << 20;
                case K(RequiredKeyword):
                    return 1u << 22;
                case K(FileKeyword):
                    return 1u << 24;
                default:
                    break;
            }

            return 0;
        default:
            return 0;
    }
}

static bool attribute_target(void* parser, const CsUsingParserOps* tokens) {
    const CsSyntaxKind kind = (CsSyntaxKind)tokens->peek(parser, 0)->kind;
    return cs_parser_some_word(kind) && tokens->peek(parser, 1)->kind == K(ColonToken);
}

bool cs_parser_global_attribute(void* parser, const CsUsingParserOps* tokens) {
    if (tokens->peek(parser, 0)->kind != K(OpenBracketToken)) return false;
    /* Roslyn uses the raw spelling here, including any identifier escapes. */
    const CsGreenText text = tokens->peek(parser, 1)->text;
    const bool target = (text.size == 8 && memcmp(text.data, u"assembly", 8 * sizeof(char16_t)) == 0) ||
                        (text.size == 6 && memcmp(text.data, u"module", 6 * sizeof(char16_t)) == 0);
    return target && tokens->peek(parser, 2)->kind == K(ColonToken);
}

bool cs_parser_attribute_start(void* parser, const CsUsingParserOps* tokens, const CsAttributeParserOps* ops) {
    if (tokens->peek(parser, 0)->kind != K(OpenBracketToken)) return false;
    tokens->eat_any(parser);
    return ops->identifier(parser) || attribute_target(parser, tokens) ||
           !cs_fact_is_literal_expression((CsSyntaxKind)tokens->peek(parser, 0)->kind);
}

CsGreenNode* cs_parser_attribute_list(void* parser, const CsUsingParserOps* tokens,
                                      const CsAttributeParserOps* ops, void* checkpoint, bool expression_context) {
    CsGreenNode* open = tokens->eat(parser, K(OpenBracketToken));
    CsGreenNode* location = NULL;
    if (attribute_target(parser, tokens)) {
        CsGreenNode* identifier = tokens->convert_keyword(parser, tokens->eat_any(parser));
        CsGreenNode* colon = tokens->eat(parser, K(ColonToken));
        location = cs_factory_make_AttributeTargetSpecifier(identifier, colon);
    }
    CsGreenNode* attributes = ops->items(parser, &open);
    CsGreenNode* close = tokens->eat(parser, K(CloseBracketToken));
    if (expression_context) {
        const uint16_t next = tokens->peek(parser, 0)->kind;
        if (next == K(DotToken) || next == K(MinusGreaterThanToken) ||
            (next == K(QuestionToken) && tokens->peek(parser, 1)->kind == K(DotToken))) {
            ops->rewind(checkpoint);
            return NULL;
        }
    }
    return cs_factory_make_AttributeList(open, location, attributes, close);
}

CsGreenNode* cs_parser_attribute(void* parser, const CsUsingParserOps* tokens, const CsAttributeParserOps* ops) {
    CsGreenNode* name = tokens->qualified_name(parser);
    CsGreenNode* list = NULL;
    if (tokens->peek(parser, 0)->kind == K(OpenParenToken)) {
        CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
        CsGreenNode* arguments = ops->arguments(parser, &open);
        CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
        list = cs_factory_make_AttributeArgumentList(open, arguments, close);
    }
    return cs_factory_make_Attribute(name, list);
}

bool cs_parser_attribute_lists(void* parser, const CsAttributeParserOps* ops, bool expression_context,
                                CsSyntaxBuilder* output) {
    while (ops->possible_list(parser)) {
        CsGreenNode* list = ops->try_list(parser, expression_context);
        if (!list) break;
        if (!cs_green_builder_add(output, list)) return false;
    }
    return true;
}

bool cs_parser_attribute_argument_aborts(const CsGreenNode* argument, unsigned expression_field,
                                          unsigned token_field, unsigned start_field, unsigned end_field) {
    const CsGreenNode* expression = field_node(argument, expression_field);
    if (!expression) return false;
    if (expression->kind == K(StringLiteralExpression)) {
        const CsGreenNode* token = field_node(expression, token_field);
        for (int i = 0; i < token->diag_count; ++i) {
            if (token->diags[i].code == CS_PARSE_ERR_NewlineInConst) return true;
        }
    }
    if (expression->kind != K(InterpolatedStringExpression)) return false;
    return field_node(expression, start_field)->kind == K(InterpolatedStringStartToken) &&
           !(field_node(expression, end_field)->flags & CS_GREEN_NOT_MISSING);
}

enum {
    MOD_PARTIAL = 1u << 14,
    MOD_ASYNC = 1u << 20,
    MOD_REF = 1u << 21,
    MOD_REQUIRED = 1u << 22,
    MOD_FILE = 1u << 24,
};

static uint32_t token_modifier(const CsGreenNode* token) {
    return cs_parser_declaration_modifier((CsSyntaxKind)token->kind, (CsSyntaxKind)token->contextual_kind);
}

static bool struct_record_or_union(const CsGreenNode* token) {
    return token->kind == K(StructKeyword) || token->contextual_kind == K(RecordKeyword) ||
           token->contextual_kind == K(UnionKeyword);
}

bool cs_parser_modifiers(void* parser, const CsUsingParserOps* tokens, const CsModifierParserOps* ops,
                          CsSyntaxBuilder* output, bool accessors, bool top_level, bool* possible_type) {
    *possible_type = true;
    for (;;) {
        const uint32_t modifier = token_modifier(tokens->peek(parser, 0));
        bool convert = false;
        switch (modifier) {
        case 0: {
            if (accessors) return true;
            CsGreenNode* scoped = ops->scoped(parser);
            if (!scoped) return true;
            *possible_type = false;
            return cs_green_builder_add(output, scoped);
        }
        case MOD_PARTIAL: {
            const CsGreenNode* next = tokens->peek(parser, 1);
            if (!ops->partial_type(parser) && !ops->partial_member(parser) && next->kind != K(NamespaceKeyword) &&
                next->kind != K(EnumKeyword) && next->kind != K(DelegateKeyword) &&
                !((cs_parser_type_modifier_or_keyword((CsSyntaxKind)next->kind) || next->kind == K(OpenBracketToken)) &&
                  token_modifier(next))) return true;
            convert = true;
            break;
        }
        case MOD_REF: {
            const CsGreenNode* next = tokens->peek(parser, 1);
            if (!struct_record_or_union(next) &&
                !(next->contextual_kind == K(PartialKeyword) && struct_record_or_union(tokens->peek(parser, 2))) &&
                !(accessors && ops->accessor_modifier(parser))) return true;
            break;
        }
        case MOD_FILE:
        case MOD_REQUIRED:
            if (top_level && !ops->contextual_modifier(parser)) return true;
            convert = true;
            break;
        case MOD_ASYNC:
            if (!ops->contextual_modifier(parser)) return true;
            convert = true;
            break;
        default:
            break;
        }
        CsGreenNode* token = tokens->eat_any(parser);
        if (convert) token = tokens->convert_keyword(parser, token);
        if (!cs_green_builder_add(output, token)) return false;
    }
}

bool cs_parser_noncontextual_modifier(const CsGreenNode* token) {
    return !cs_fact_is_contextual_keyword((CsSyntaxKind)token->contextual_kind) && token_modifier(token) != 0;
}

bool cs_parser_contextual_modifier(void* parser, const CsUsingParserOps* tokens,
                                    const CsModifierParserOps* ops, bool statement) {
    tokens->eat_any(parser);
    if (!statement && tokens->peek(parser, 0)->contextual_kind == K(PartialKeyword)) tokens->eat_any(parser);
    if (!statement) {
        const CsSyntaxKind kind = (CsSyntaxKind)tokens->peek(parser, 0)->kind;
        if (cs_parser_type_modifier_or_keyword(kind) || kind == K(EventKeyword) ||
            ((kind == K(ExplicitKeyword) || kind == K(ImplicitKeyword)) &&
             tokens->peek(parser, 1)->kind == K(OperatorKeyword))) return true;
    }
    if (!ops->scan_type(parser)) return false;
    if (ops->member_name(parser)) return true;
    const CsGreenNode* current = tokens->peek(parser, 0);
    const CsSyntaxKind kind = (CsSyntaxKind)current->kind;
    return kind == K(EndOfFileToken) || kind == K(CloseBraceToken) || cs_fact_is_predefined_type(kind) ||
           cs_parser_noncontextual_modifier(current) || ops->type_declaration(parser) ||
           kind == K(NamespaceKeyword) || (!statement && kind == K(OperatorKeyword));
}

bool cs_parser_where_clause(void* parser, const CsUsingParserOps* tokens) {
    return tokens->peek(parser, 0)->contextual_kind == K(WhereKeyword) &&
           tokens->peek(parser, 1)->kind == K(IdentifierToken) && tokens->peek(parser, 2)->kind == K(ColonToken);
}

CsGreenNode* cs_parser_base_list(void* parser, const CsUsingParserOps* tokens, const CsConstraintParserOps* ops,
                                  CsSyntaxArena* arena, CsSyntaxBuilder* list) {
    CsGreenNode* colon = tokens->try_eat(parser, K(ColonToken));
    if (!colon) return NULL;
    CsGreenNode* type = tokens->type(parser);
    CsGreenNode* first = tokens->peek(parser, 0)->kind == K(OpenParenToken)
        ? cs_factory_make_PrimaryConstructorBaseType(type, ops->arguments(parser))
        : cs_factory_make_SimpleBaseType(type);
    if (!cs_green_builder_add(list, first)) return NULL;

    for (;;) {
        const CsGreenNode* current = tokens->peek(parser, 0);
        if (current->kind == K(OpenBraceToken) || current->kind == K(SemicolonToken) ||
            cs_parser_where_clause(parser, tokens)) break;
        if (current->kind != K(CommaToken)) {
            if (token_modifier(current)) break;
            if (!ops->possible_type(parser)) {
                if (ops->skip_base(parser, &colon, list)) break;
                continue;
            }
        }
        if (!cs_green_builder_add(list, tokens->eat(parser, K(CommaToken))) ||
            !cs_green_builder_add(list, cs_factory_make_SimpleBaseType(tokens->type(parser)))) return NULL;
    }
    CsGreenNode* result;
    if (!cs_green_builder_list(arena, list, &result)) return NULL;
    return cs_factory_make_BaseList(colon, result);
}

CsGreenNode* cs_parser_allows_constraint(void* parser, const CsUsingParserOps* tokens,
                                          CsSyntaxArena* arena, CsSyntaxBuilder* bounds) {
    CsGreenNode* allows = tokens->eat_contextual(parser, K(AllowsKeyword));
    for (;;) {
        CsGreenNode* ref = tokens->eat(parser, K(RefKeyword));
        CsGreenNode* structure = tokens->eat(parser, K(StructKeyword));
        if (!cs_green_builder_add(bounds, cs_factory_make_RefStructConstraint(ref, structure))) return NULL;
        if (tokens->peek(parser, 0)->kind != K(CommaToken) || tokens->peek(parser, 1)->kind != K(RefKeyword)) break;
        if (!cs_green_builder_add(bounds, tokens->eat(parser, K(CommaToken)))) return NULL;
    }
    CsGreenNode* list;
    if (!cs_green_builder_list(arena, bounds, &list)) return NULL;
    return cs_factory_make_AllowsConstraintClause(allows, list);
}

CsGreenNode* cs_parser_constraint(void* parser, const CsUsingParserOps* tokens, const CsConstraintParserOps* ops) {
    const CsGreenNode* current = tokens->peek(parser, 0);
    switch (current->kind) {
    case K(NewKeyword): {
        CsGreenNode* keyword = tokens->eat_any(parser);
        CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
        CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
        return cs_factory_make_ConstructorConstraint(keyword, open, close);
    }
    case K(ClassKeyword):
    case K(StructKeyword): {
        const bool structure = current->kind == K(StructKeyword);
        CsGreenNode* keyword = tokens->eat_any(parser);
        CsGreenNode* question = tokens->try_eat(parser, K(QuestionToken));
        if (structure && question) question = ops->unexpected(parser, question, K(QuestionToken));
        return cs_factory_make_ClassOrStructConstraint(structure ? K(StructConstraint) : K(ClassConstraint),
                                                       keyword, question);
    }
    case K(DefaultKeyword):
        return cs_factory_make_DefaultConstraint(tokens->eat_any(parser));
    case K(EnumKeyword):
    case K(DelegateKeyword): {
        if (current->kind == K(DelegateKeyword) && tokens->peek(parser, 1)->kind == K(AsteriskToken)) break;
        const uint16_t code = current->kind == K(EnumKeyword) ? CS_PARSE_ERR_NoEnumConstraint
                                                             : CS_PARSE_ERR_NoDelegateConstraint;
        CsGreenNode* missing = ops->missing_name(parser, code);
        return cs_factory_make_TypeConstraint(tokens->skip_trailing(parser, missing, tokens->eat_any(parser)));
    }
    default:
        if (current->contextual_kind == K(AllowsKeyword) && tokens->peek(parser, 1)->kind == K(RefKeyword))
            return ops->allows(parser);
        break;
    }
    return cs_factory_make_TypeConstraint(tokens->type(parser));
}

bool cs_parser_possible_constraint(void* parser, const CsUsingParserOps* tokens, const CsConstraintParserOps* ops) {
    const CsGreenNode* current = tokens->peek(parser, 0);
    switch (current->kind) {
    case K(NewKeyword):
    case K(ClassKeyword):
    case K(StructKeyword):
    case K(DefaultKeyword):
        return true;
    case K(IdentifierToken):
        return (current->contextual_kind == K(AllowsKeyword) && tokens->peek(parser, 1)->kind == K(RefKeyword)) ||
               ops->true_identifier(parser);
    default:
        return cs_fact_is_predefined_type((CsSyntaxKind)current->kind);
    }
}

static CsGreenNode* missing_type_constraint(void* parser, const CsConstraintParserOps* ops) {
    return cs_factory_make_TypeConstraint(ops->missing_name(parser, CS_PARSE_ERR_TypeExpected));
}

static CsGreenNode* constraint_clause(void* parser, const CsUsingParserOps* tokens, const CsConstraintParserOps* ops,
                                      CsSyntaxArena* arena, CsSyntaxBuilder* bounds, bool end_of_type_signature) {
    CsGreenNode* where = tokens->eat_contextual(parser, K(WhereKeyword));
    CsGreenNode* name = ops->true_identifier(parser)
        ? tokens->identifier_name(parser) : ops->missing_name(parser, CS_PARSE_ERR_IdentifierExpected);
    CsGreenNode* colon = tokens->eat(parser, K(ColonToken));
    bounds->count = 0;
    if (tokens->peek(parser, 0)->kind == K(OpenBraceToken) || cs_parser_where_clause(parser, tokens)) {
        if (!cs_green_builder_add(bounds, missing_type_constraint(parser, ops))) return NULL;
    } else {
        CsGreenNode* constraint = cs_parser_constraint(parser, tokens, ops);
        if (!cs_green_builder_add(bounds, constraint)) return NULL;
        for (;;) {
            const CsGreenNode* current = tokens->peek(parser, 0);
            if (current->kind == K(OpenBraceToken) ||
                (end_of_type_signature && current->kind == K(SemicolonToken)) ||
                current->kind == K(EqualsGreaterThanToken) || current->contextual_kind == K(WhereKeyword)) break;
            if (current->kind != K(CommaToken) && !cs_parser_possible_constraint(parser, tokens, ops)) {
                if (ops->skip_constraint(parser, bounds)) break;
                continue;
            }
            CsGreenNode* separator = tokens->eat(parser, K(CommaToken));
            if (constraint->kind == K(AllowsConstraintClause) && !cs_parser_possible_constraint(parser, tokens, ops)) {
                ops->skip_after_constraint(parser, bounds, ops->unexpected(parser, separator, K(CommaToken)));
                break;
            }
            if (!cs_green_builder_add(bounds, separator)) return NULL;
            if (cs_parser_where_clause(parser, tokens)) {
                if (!cs_green_builder_add(bounds, missing_type_constraint(parser, ops))) return NULL;
                break;
            }
            constraint = cs_parser_constraint(parser, tokens, ops);
            if (!cs_green_builder_add(bounds, constraint)) return NULL;
        }
    }
    CsGreenNode* list;
    if (!cs_green_builder_list(arena, bounds, &list)) return NULL;
    return cs_factory_make_TypeParameterConstraintClause(where, name, colon, list);
}

bool cs_parser_constraint_clauses(void* parser, const CsUsingParserOps* tokens, const CsConstraintParserOps* ops,
                                  CsSyntaxArena* arena, CsSyntaxBuilder* output, CsSyntaxBuilder* bounds,
                                  bool end_of_type_signature) {
    while (tokens->peek(parser, 0)->contextual_kind == K(WhereKeyword)) {
        CsGreenNode* clause = constraint_clause(parser, tokens, ops, arena, bounds, end_of_type_signature);
        if (!clause || !cs_green_builder_add(output, clause)) return false;
    }
    return true;
}

bool cs_parser_type_keyword(void* parser, const CsUsingParserOps* tokens, const CsTypeHeaderOps* ops,
                            CsSyntaxArena* arena, CsTypeHeader* header) {
    const CsGreenNode* current = tokens->peek(parser, 0);
    if (current->contextual_kind == K(RecordKeyword)) {
        header->keyword = tokens->convert_keyword(parser, tokens->eat_any(parser));
        const uint16_t next = tokens->peek(parser, 0)->kind;
        if (next == K(ClassKeyword) || next == K(StructKeyword)) header->record_modifier = tokens->eat_any(parser);
    } else if ((current->kind == K(StructKeyword) || current->kind == K(ClassKeyword)) &&
               tokens->peek(parser, 1)->contextual_kind == K(RecordKeyword) &&
               tokens->peek(parser, 2)->kind == K(IdentifierToken)) {
        CsGreenNode* misplaced = tokens->eat_any(parser);
        CsGreenNode* record = tokens->convert_keyword(parser, tokens->eat_any(parser));
        header->keyword = ops->misplaced_record(parser, record, misplaced);
        header->record_modifier = cs_green_missing_token(arena, misplaced->kind, NULL, NULL);
        if (!header->record_modifier) return false;
    } else {
        header->keyword = tokens->convert_keyword(parser, tokens->eat_any(parser));
    }
    return true;
}

void cs_parser_type_header(void* parser, const CsUsingParserOps* tokens, const CsTypeHeaderOps* ops,
                           CsTypeHeader* header) {
    const bool extension = header->keyword->kind == K(ExtensionKeyword);
    const bool union_type = header->keyword->kind == K(UnionKeyword);
    if (extension) {
        if (tokens->peek(parser, 0)->kind == K(IdentifierToken))
            header->keyword = ops->extension_name(parser, header->keyword, tokens->eat_any(parser));
    } else {
        header->name = tokens->identifier(parser);
    }
    header->type_parameters = ops->type_parameters(parser);
    if (tokens->peek(parser, 0)->kind == K(OpenParenToken) || extension)
        header->parameters = ops->parameters(parser, extension || union_type);
    if (!extension) header->bases = ops->bases(parser);
}

CsGreenNode* cs_parser_construct_type(const CsTypeHeader* header, CsGreenNode* attributes,
                                      CsGreenNode* modifiers, CsGreenNode* constraints, CsGreenNode* open,
                                      CsGreenNode* members, CsGreenNode* close, CsGreenNode* semicolon) {
    CsGreenNode* keyword = header->keyword;
    switch (keyword->kind) {
    case K(ClassKeyword):
        return cs_factory_make_ClassDeclaration(attributes, modifiers, keyword, header->name, header->type_parameters,
                                                header->parameters, header->bases, constraints, open, members,
                                                close, semicolon);
    case K(StructKeyword):
    case K(UnionKeyword):
        return cs_factory_make_StructDeclaration(keyword->kind == K(UnionKeyword) ? K(UnionDeclaration) : K(StructDeclaration),
                                                 attributes, modifiers, keyword, header->name, header->type_parameters,
                                                 header->parameters, header->bases, constraints, open, members,
                                                 close, semicolon);
    case K(InterfaceKeyword):
        return cs_factory_make_InterfaceDeclaration(attributes, modifiers, keyword, header->name, header->type_parameters,
                                                    header->parameters, header->bases, constraints, open, members,
                                                    close, semicolon);
    case K(RecordKeyword): {
        const CsSyntaxKind kind = header->record_modifier && header->record_modifier->kind == K(StructKeyword)
            ? K(RecordStructDeclaration) : K(RecordDeclaration);
        return cs_factory_make_RecordDeclaration(kind, attributes, modifiers, keyword, header->record_modifier,
                                                 header->name, header->type_parameters, header->parameters, header->bases,
                                                 constraints, open, members, close, semicolon);
    }
    case K(ExtensionKeyword):
        return cs_factory_make_ExtensionBlockDeclaration(attributes, modifiers, keyword, header->type_parameters,
                                                         header->parameters, constraints, open, members, close, semicolon);
    default:
        return NULL;
    }
}

static void skip_type_member(void* parser, const CsTypeBodyOps* ops, CsSyntaxBuilder* members, CsGreenNode** open) {
    CsGreenNode** items = members->data;
    ops->skip_members(parser, members->count ? &items[members->count - 1] : open);
}

bool cs_parser_type_body(void* parser, const CsUsingParserOps* tokens, const CsTypeBodyOps* ops,
                          CsSyntaxKind type_keyword, CsSyntaxBuilder* members, CsTypeBody* body) {
    if (tokens->peek(parser, 0)->kind == K(SemicolonToken)) {
        body->semicolon = tokens->eat(parser, K(SemicolonToken));
        return true;
    }
    body->open = tokens->eat(parser, K(OpenBraceToken));
    if (body->open->flags & CS_GREEN_NOT_MISSING) {
        for (;;) {
            const CsSyntaxKind kind = (CsSyntaxKind)tokens->peek(parser, 0)->kind;
            if (ops->can_start(parser, kind)) {
                const uint32_t saved = ops->enter_member(parser);
                CsGreenNode* member = ops->member(parser, type_keyword);
                bool ok = true;
                if (member) ok = cs_green_builder_add(members, member);
                else skip_type_member(parser, ops, members, &body->open);
                ops->restore_terminator(parser, saved);
                if (!ok) return false;
            } else if (kind == K(CloseBraceToken) || kind == K(EndOfFileToken) || ops->terminator(parser)) {
                break;
            } else {
                skip_type_member(parser, ops, members, &body->open);
            }
        }
    }
    body->close = (body->open->flags & CS_GREEN_NOT_MISSING)
        ? tokens->eat(parser, K(CloseBraceToken))
        : tokens->missing(parser, K(CloseBraceToken), (CsSyntaxKind)tokens->peek(parser, 0)->kind);
    body->semicolon = tokens->try_eat(parser, K(SemicolonToken));
    return true;
}

CsGreenNode* cs_parser_skip_member_tokens(void* parser, const CsUsingParserOps* tokens, const CsTypeBodyOps* ops,
                                          CsSyntaxArena* arena, CsSyntaxBuilder* skipped, CsGreenNode* previous) {
    int braces = 0;
    if (!cs_green_builder_add(skipped, ops->invalid_member(parser, tokens->eat_any(parser)))) return NULL;
    for (;;) {
        const CsSyntaxKind kind = (CsSyntaxKind)tokens->peek(parser, 0)->kind;
        if (ops->can_start(parser, kind) &&
            !(kind == K(DelegateKeyword) &&
              (tokens->peek(parser, 1)->kind == K(OpenBraceToken) || tokens->peek(parser, 1)->kind == K(OpenParenToken))))
            break;
        if (kind == K(EndOfFileToken) || (kind == K(CloseBraceToken) && braces == 0)) break;
        if (kind == K(OpenBraceToken)) ++braces;
        if (kind == K(CloseBraceToken)) --braces;
        if (!cs_green_builder_add(skipped, tokens->eat_any(parser))) return NULL;
    }
    CsGreenNode* list;
    if (!cs_green_builder_list(arena, skipped, &list)) return NULL;
    return tokens->skip_trailing(parser, previous, list);
}

bool cs_parser_partial_type(void* parser, const CsUsingParserOps* tokens) {
    const CsGreenNode* next = tokens->peek(parser, 1);
    return next->kind == K(StructKeyword) || next->kind == K(ClassKeyword) || next->kind == K(InterfaceKeyword) ||
           next->contextual_kind == K(RecordKeyword) || next->contextual_kind == K(UnionKeyword);
}

bool cs_parser_partial_member_start(void* parser, const CsUsingParserOps* tokens) {
    const uint16_t next = tokens->peek(parser, 1)->kind;
    return next == K(EventKeyword) || (next == K(IdentifierToken) && tokens->peek(parser, 2)->kind == K(OpenParenToken));
}

bool cs_parser_partial_member_type(void* parser, const CsUsingParserOps* tokens, const CsModifierParserOps* ops) {
    tokens->eat_any(parser);
    return ops->scan_type(parser) && cs_parser_member_name(parser, tokens);
}

bool cs_parser_member_name(void* parser, const CsUsingParserOps* tokens) {
    const CsGreenNode* current = tokens->peek(parser, 0);
    if (current->kind == K(ThisKeyword)) return true;
    return current->kind == K(IdentifierToken) &&
           (current->contextual_kind != K(GlobalKeyword) || tokens->peek(parser, 1)->kind != K(UsingKeyword));
}

bool cs_parser_namespace_member(void* parser, const CsUsingParserOps* tokens) {
    const CsGreenNode* current = tokens->peek(parser, 0);
    switch (current->kind) {
    case K(ExternKeyword):
    case K(UsingKeyword):
    case K(NamespaceKeyword):
    case K(OpenBracketToken):
        return true;
    case K(IdentifierToken):
        return current->contextual_kind == K(PartialKeyword) &&
               (cs_parser_partial_type(parser, tokens) || tokens->peek(parser, 1)->kind == K(NamespaceKeyword));
    default:
        return cs_parser_type_modifier_or_keyword((CsSyntaxKind)current->kind);
    }
}

bool cs_parser_namespace_terminator(void* parser, const CsUsingParserOps* tokens) {
    return tokens->peek(parser, 0)->kind == K(CloseBraceToken) || cs_parser_namespace_member(parser, tokens);
}

bool cs_parser_aggregate_terminator(void* parser, const CsUsingParserOps* tokens) {
    const uint16_t kind = tokens->peek(parser, 0)->kind;
    return kind == K(ColonToken) || kind == K(OpenBraceToken) || cs_parser_where_clause(parser, tokens);
}

CsTypeProduction cs_parser_type_production(const CsGreenNode* current) {
    switch (current->kind) {
    case K(ClassKeyword):
    case K(StructKeyword):
    case K(InterfaceKeyword):
        return CS_TYPE_MAIN;
    case K(DelegateKeyword):
        return CS_TYPE_DELEGATE;
    case K(EnumKeyword):
        return CS_TYPE_ENUM;
    case K(IdentifierToken):
        if (current->contextual_kind == K(RecordKeyword) || current->contextual_kind == K(ExtensionKeyword) ||
            current->contextual_kind == K(UnionKeyword)) return CS_TYPE_MAIN;
        return CS_TYPE_INVALID;
    default:
        return CS_TYPE_INVALID;
    }
}

bool cs_parser_some_word(CsSyntaxKind kind) {
    return kind == K(IdentifierToken) || cs_fact_is_keyword_kind(kind);
}

CsGreenNode** cs_parser_namespace_skipped_target(CsGreenNode** opener, CsSyntaxBuilder* members,
                                                 CsSyntaxBuilder* attributes, CsSyntaxBuilder* usings,
                                                 CsSyntaxBuilder* externs) {
    CsSyntaxBuilder* lists[] = {members, attributes, usings, externs};
    for (size_t i = 0; i < sizeof(lists) / sizeof(*lists); ++i) {
        CsSyntaxBuilder* list = lists[i];
        if (list->count) return &((CsGreenNode**)list->data)[list->count - 1];
    }
    return *opener ? opener : NULL;
}

bool cs_parser_flush_namespace_pending(CsSyntaxBuilder* pending, CsSyntaxBuilder* members, void* context,
                                        void (*skip)(void* context, CsGreenNode* node)) {
    if (skip) {
        CsGreenNode* const* nodes = pending->data;
        for (size_t i = 0; i < pending->count; ++i) skip(context, nodes[i]);
    } else if (!cs_green_builder_append(members, pending)) {
        return false;
    }
    pending->count = 0;
    return true;
}

CsGreenNode* cs_parser_empty_compilation_unit(CsSyntaxArena* arena) {
    CsGreenNode* eof = cs_green_default_token(arena, K(EndOfFileToken), NULL, NULL);
    return eof ? cs_factory_make_CompilationUnit(NULL, NULL, NULL, NULL, eof) : NULL;
}

CsGreenNode* cs_parser_stack_skipped_text(CsSyntaxArena* arena, CsGreenText text) {
    CsGreenNode* token = cs_green_value_token(arena, K(BadToken), text, text, NULL, NULL, NULL);
    return token ? cs_factory_make_SkippedTokensTrivia(token) : NULL;
}

#undef K
