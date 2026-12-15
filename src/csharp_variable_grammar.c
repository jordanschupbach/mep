#include "csharp_variable_grammar.h"
#include "csharp_syntax_constructors.h"
#include "csharp_syntax_metadata.h"
#include "csharp_member_grammar.h"

#define K(name) CS_SYNTAX_KIND_##name

bool cs_variable_field_expected(CsSyntaxKind parent) {
    return parent != K(NamespaceDeclaration) && parent != K(FileScopedNamespaceDeclaration) &&
           parent != K(CompilationUnit);
}

static bool for_declarator(void* parser, const CsUsingParserOps* tokens, const CsVariableListOps* ops,
                           void* context) {
    if (tokens->peek(parser, 1)->kind == K(SemicolonToken)) return true;
    const uint16_t following = tokens->peek(parser, 2)->kind;
    return ops->true_identifier(context, tokens->peek(parser, 1)) &&
           (following == K(CommaToken) || following == K(EqualsToken) || following == K(SemicolonToken));
}

bool cs_variable_declarators(void* parser, const CsUsingParserOps* tokens, const CsVariableListOps* ops,
                             void* context, CsSyntaxBuilder* variables, bool expected, bool allow_local,
                             bool stop_on_close, bool for_statement, CsGreenNode** local) {
    CsGreenNode* first = ops->declarator(context, true, allow_local, local);
    if (!cs_green_builder_add(variables, first)) return false;
    if (*local) return true;

    for (;;) {
        const uint16_t kind = tokens->peek(parser, 0)->kind;
        if (kind == K(SemicolonToken) || (stop_on_close && kind == K(CloseParenToken))) return true;
        if (kind == K(CommaToken)) {
            /* A comma before the for condition is often a mistyped semicolon. */
            if (for_statement && !for_declarator(parser, tokens, ops, context)) return true;
            if (!cs_green_builder_add(variables, tokens->eat(parser, K(CommaToken)))) return false;
            CsGreenNode* variable = ops->declarator(context, false, false, local);
            if (!cs_green_builder_add(variables, variable)) return false;
        } else if (!expected || ops->skip(context)) {
            return true;
        }
    }
}

CsGreenNode* cs_variable_constant_field(void* parser, const CsUsingParserOps* tokens, const CsDeclarationParserOps* ops,
                                        CsSyntaxArena* arena, CsGreenNode* attributes, CsSyntaxBuilder* modifiers,
                                        CsSyntaxKind parent) {
    if (!cs_green_builder_add(modifiers, tokens->eat(parser, K(ConstKeyword)))) return NULL;
    CsGreenNode* type = tokens->type(parser);
    CsGreenNode* list;
    if (!cs_green_builder_list(arena, modifiers, &list)) return NULL;
    CsGreenNode* declaration = cs_factory_make_VariableDeclaration(type, ops->constant_variables(parser, type, parent));
    CsGreenNode* semicolon = tokens->eat(parser, K(SemicolonToken));
    return cs_factory_make_FieldDeclaration(attributes, list, declaration, semicolon);
}

CsGreenNode* cs_variable_delegate(void* parser, const CsUsingParserOps* tokens, const CsDeclarationParserOps* ops,
                                  CsSyntaxArena* arena, CsGreenNode* attributes, CsSyntaxBuilder* modifiers) {
    CsGreenNode* keyword = tokens->eat(parser, K(DelegateKeyword));
    CsGreenNode* type = ops->return_type(parser);
    const uint32_t saved = ops->enter_signature(parser);
    CsGreenNode* name = tokens->identifier(parser);
    CsGreenNode* type_parameters = ops->type_parameters(parser);
    CsGreenNode* parameters = ops->parameters(parser);
    CsGreenNode* constraints = tokens->peek(parser, 0)->contextual_kind == K(WhereKeyword) ? ops->constraints(parser) : NULL;
    ops->restore_signature(parser, saved);
    CsGreenNode* semicolon = tokens->eat(parser, K(SemicolonToken));
    CsGreenNode* list;
    if (!cs_green_builder_list(arena, modifiers, &list)) return NULL;
    return cs_factory_make_DelegateDeclaration(attributes, list, keyword, type, name, type_parameters,
                                               parameters, constraints, semicolon);
}

CsGreenNode* cs_variable_enum(void* parser, const CsUsingParserOps* tokens, const CsDeclarationParserOps* ops,
                              CsSyntaxArena* arena, CsGreenNode* attributes, CsSyntaxBuilder* modifiers) {
    CsGreenNode* keyword = tokens->eat(parser, K(EnumKeyword));
    CsGreenNode* name = tokens->identifier(parser);
    CsGreenNode* type_parameters = ops->type_parameters(parser);
    if (type_parameters) name = ops->generic_enum_error(parser, tokens->skip_trailing(parser, name, type_parameters));
    CsGreenNode* bases = NULL;
    if (tokens->peek(parser, 0)->kind == K(ColonToken)) {
        CsGreenNode* colon = tokens->eat(parser, K(ColonToken));
        CsGreenNode* base = cs_factory_make_SimpleBaseType(tokens->type(parser));
        bases = cs_factory_make_BaseList(colon, base);
    }
    CsGreenNode* open = NULL;
    CsGreenNode* close = NULL;
    CsGreenNode* members = NULL;
    CsGreenNode* semicolon;
    if (tokens->peek(parser, 0)->kind == K(SemicolonToken)) {
        semicolon = tokens->eat(parser, K(SemicolonToken));
    } else {
        open = tokens->eat(parser, K(OpenBraceToken));
        if (open->flags & CS_GREEN_NOT_MISSING) members = ops->enum_members(parser, &open);
        close = tokens->eat(parser, K(CloseBraceToken));
        semicolon = tokens->try_eat(parser, K(SemicolonToken));
    }
    CsGreenNode* list;
    if (!cs_green_builder_list(arena, modifiers, &list)) return NULL;
    return cs_factory_make_EnumDeclaration(attributes, list, keyword, name, bases, open, members, close, semicolon);
}

CsGreenNode* cs_variable_enum_member(void* parser, const CsUsingParserOps* tokens, const CsDeclarationParserOps* ops) {
    CsGreenNode* attributes = ops->attributes(parser);
    CsGreenNode* name = tokens->identifier(parser);
    CsGreenNode* value = NULL;
    if (tokens->peek(parser, 0)->kind == K(EqualsToken)) {
        CsGreenNode* equals = tokens->eat(parser, K(EqualsToken));
        const uint16_t next = tokens->peek(parser, 0)->kind;
        CsGreenNode* expression = next == K(CommaToken) || next == K(CloseBraceToken)
            ? ops->missing_constant(parser) : tokens->expression(parser);
        value = cs_factory_make_EqualsValueClause(equals, expression);
    }
    return cs_factory_make_EnumMemberDeclaration(attributes, NULL, name, value);
}

enum {
#define CS_ERROR(name, number, severity, message) CS_NAME_##name = number,
#include "csharp_errors.inc"
#undef CS_ERROR
};

bool cs_name_partial_keyword(void* parser, const CsUsingParserOps* tokens, const CsNameParserOps* ops) {
    return tokens->peek(parser, 0)->contextual_kind == K(PartialKeyword) &&
           (cs_parser_partial_type(parser, tokens) || ops->partial_member(parser));
}

bool cs_name_true_identifier(void* parser, const CsUsingParserOps* tokens, const CsNameParserOps* ops) {
    CsGreenNode* token = tokens->peek(parser, 0);
    return token->kind == K(IdentifierToken) && !cs_name_partial_keyword(parser, tokens, ops) &&
           !ops->query_keyword(parser, token) && !cs_parser_where_clause(parser, tokens);
}

bool cs_name_identifier_token(void* parser, const CsNameParserOps* ops, CsGreenNode* token) {
    return token->kind == K(IdentifierToken) && !ops->query_keyword(parser, token);
}

CsGreenNode* cs_name_missing_identifier(CsSyntaxArena* arena, bool name) {
    CsGreenNode* token = cs_green_missing_token(arena, K(IdentifierToken), NULL, NULL);
    return token && name ? cs_factory_make_IdentifierName(token) : token;
}

CsGreenNode* cs_name_parse_identifier(void* parser, const CsUsingParserOps* tokens, const CsNameParserOps* ops,
                                      CsSyntaxArena* arena, bool async, uint16_t error) {
    CsGreenNode* current = tokens->peek(parser, 0);
    const bool identifier = current->kind == K(IdentifierToken);
    if (identifier && !cs_name_partial_keyword(parser, tokens, ops) && !ops->query_keyword(parser, current)) {
        CsGreenNode* token = tokens->eat_any(parser);
        return async && token->contextual_kind == K(AwaitKeyword)
            ? ops->identifier_error(parser, token, CS_NAME_ERR_BadAwaitAsIdentifier, NULL) : token;
    }
    CsGreenNode* missing = cs_name_missing_identifier(arena, false);
    if (!missing) return NULL;
    return ops->identifier_error(parser, missing, identifier ? CS_NAME_ERR_InvalidExprTerm : error,
                                  identifier ? current : NULL);
}

bool cs_name_type_parameter_start(void* parser, const CsUsingParserOps* tokens, const CsNameParserOps* ops) {
    if (cs_parser_where_clause(parser, tokens)) return false;
    const uint16_t kind = tokens->peek(parser, 0)->kind;
    return kind == K(OpenBracketToken) || kind == K(InKeyword) || kind == K(OutKeyword) ||
           cs_name_true_identifier(parser, tokens, ops);
}

CsGreenNode* cs_name_type_parameter(void* parser, const CsUsingParserOps* tokens, const CsNameParserOps* ops,
                                    CsSyntaxArena* arena) {
    CsGreenNode* attributes = NULL;
    if (tokens->peek(parser, 0)->kind == K(OpenBracketToken)) attributes = ops->type_parameter_attributes(parser);
    if (cs_parser_where_clause(parser, tokens) || cs_name_partial_keyword(parser, tokens, ops)) {
        CsGreenNode* missing = cs_name_missing_identifier(arena, false);
        if (!missing) return NULL;
        CsGreenNode* name = ops->identifier_error(parser, missing, CS_NAME_ERR_IdentifierExpected, NULL);
        return cs_factory_make_TypeParameter(attributes, NULL, name);
    }
    const uint16_t kind = tokens->peek(parser, 0)->kind;
    CsGreenNode* variance = kind == K(InKeyword) || kind == K(OutKeyword) ? tokens->eat_any(parser) : NULL;
    CsGreenNode* name = tokens->identifier(parser);
    return cs_factory_make_TypeParameter(attributes, variance, name);
}

CsGreenNode* cs_name_type_parameter_list(void* parser, const CsUsingParserOps* tokens, const CsNameParserOps* ops) {
    if (tokens->peek(parser, 0)->kind != K(LessThanToken)) return NULL;
    CsGreenNode* open = tokens->eat(parser, K(LessThanToken));
    CsGreenNode* parameters = ops->type_parameters(parser, &open);
    CsGreenNode* close = tokens->eat(parser, K(GreaterThanToken));
    return cs_factory_make_TypeParameterList(open, parameters, close);
}

CsGreenNode* cs_name_simple(void* parser, const CsUsingParserOps* tokens, const CsQualifiedNameOps* ops,
                           uint32_t options) {
    CsGreenNode* identifier = tokens->identifier(parser);
    if ((identifier->flags & CS_GREEN_NOT_MISSING) && tokens->peek(parser, 0)->kind == K(LessThanToken) &&
        ops->generic(parser, options))
        return cs_factory_make_GenericName(identifier, ops->type_arguments(parser));
    return cs_factory_make_IdentifierName(identifier);
}

CsGreenNode* cs_name_qualified_right(void* parser, const CsUsingParserOps* tokens, const CsQualifiedNameOps* ops,
                                    CsSyntaxArena* arena, uint32_t options, CsGreenNode* left, CsGreenNode* separator) {
    CsGreenNode* right = cs_name_simple(parser, tokens, ops, options);
    if (separator->kind == K(DotToken)) return cs_factory_make_QualifiedName(left, separator, right);
    if (left->kind != K(IdentifierName))
        return cs_factory_make_QualifiedName(left, ops->invalid_alias(parser, separator), right);

    CsGreenNode* identifier = left->slots[0];
    CsGreenNode* alias = left;
    if (identifier->contextual_kind == K(GlobalKeyword))
        alias = cs_factory_make_IdentifierName(tokens->convert_keyword(parser, identifier));
    CsGreenNode* result = cs_factory_make_AliasQualifiedName(alias, separator, right);
    if (!left->diag_count) return result;
    return cs_green_with_diagnostics(arena, result, left->diags, left->diag_count, NULL,
                                     sizeof(CsGreenDiagnostic), _Alignof(CsGreenDiagnostic));
}

CsGreenNode* cs_name_qualified(void* parser, const CsUsingParserOps* tokens, const CsQualifiedNameOps* ops,
                              CsSyntaxArena* arena, uint32_t options, bool alias_only) {
    CsGreenNode* name = cs_name_simple(parser, tokens, ops, options);
    if (tokens->peek(parser, 0)->kind == K(ColonColonToken)) {
        CsGreenNode* separator = tokens->eat_any(parser);
        name = cs_name_qualified_right(parser, tokens, ops, arena, options, name, separator);
    }
    if (alias_only) return name;
    while (name) {
        const uint16_t kind = tokens->peek(parser, 0)->kind;
        if ((kind != K(DotToken) && kind != K(ColonColonToken)) || tokens->peek(parser, 1)->kind == K(ThisKeyword)) break;
        CsGreenNode* separator = tokens->eat_any(parser);
        name = cs_name_qualified_right(parser, tokens, ops, arena, options, name, separator);
    }
    return name;
}

CsTypeScan cs_name_scan_possible_arguments(void* parser, const CsUsingParserOps* tokens,
                                            const CsTypeArgumentScanOps* ops, CsGreenNode** greater, bool* definite) {
    *greater = NULL;
    *definite = false;
    if (ops->open_name(parser)) {
        *definite = true;
        tokens->eat_any(parser);
        while (tokens->peek(parser, 0)->kind == K(CommaToken)) tokens->eat_any(parser);
        *greater = tokens->eat_any(parser);
        return CS_SCAN_GENERIC_OR_METHOD;
    }

    CsTypeScan result = CS_SCAN_GENERIC_OR_EXPRESSION;
    CsTypeScan last = CS_SCAN_NOT_TYPE;
    uint16_t next;
    do {
        tokens->eat_any(parser);
        next = tokens->peek(parser, 0)->kind;
        if (next == K(OpenBracketToken)) return CS_SCAN_NOT_TYPE;
        if (next == K(GreaterThanToken)) {
            *greater = tokens->eat_any(parser);
            return result;
        }
        if (next == K(CommaToken)) {
            last = CS_SCAN_NOT_TYPE;
            continue;
        }
        last = ops->type(parser);
        if (last == CS_SCAN_NOT_TYPE) return CS_SCAN_NOT_TYPE;
        next = tokens->peek(parser, 0)->kind;
        switch (last) {
        case CS_SCAN_MUST_BE_TYPE:
        case CS_SCAN_NULLABLE:
            *definite = *definite || next == K(CommaToken) || next == K(GreaterThanToken);
            if (last == CS_SCAN_MUST_BE_TYPE || *definite) result = CS_SCAN_GENERIC_OR_METHOD;
            break;
        case CS_SCAN_GENERIC_OR_EXPRESSION:
            if (!*definite) {
                *definite = next == K(CommaToken);
                result = CS_SCAN_GENERIC_OR_METHOD;
            }
            break;
        case CS_SCAN_GENERIC_OR_METHOD:
            result = CS_SCAN_GENERIC_OR_METHOD;
            break;
        default:
            break;
        }
    } while (next == K(CommaToken));

    if (next != K(GreaterThanToken)) {
        if (next == K(IdentifierToken) || (last == CS_SCAN_TUPLE && next == K(OpenParenToken))) {
            *greater = tokens->eat(parser, K(GreaterThanToken));
            return result;
        }
        return CS_SCAN_NOT_TYPE;
    }
    *greater = tokens->eat_any(parser);
    *definite = *definite || tokens->peek(parser, 0)->kind == K(CloseParenToken);
    return *definite ? CS_SCAN_GENERIC_OR_METHOD : result;
}

enum {
    NAME_IN_EXPRESSION = 1u << 0,
    NAME_AFTER_IS = 1u << 3,
    NAME_DEFINITE_PATTERN = 1u << 4,
    NAME_AFTER_OUT = 1u << 5,
    NAME_AFTER_TUPLE_COMMA = 1u << 6,
    NAME_FIRST_TUPLE_ELEMENT = 1u << 7,
};

CsTypeArgumentScan cs_name_scan_arguments(void* parser, const CsUsingParserOps* tokens,
                                          const CsTypeArgumentScanOps* ops, uint32_t options) {
    if (tokens->peek(parser, 0)->kind != K(LessThanToken)) return CS_ARGS_NO;
    if (!(options & NAME_IN_EXPRESSION)) return CS_ARGS_DEFINITE;
    CsGreenNode* greater;
    bool definite;
    if (cs_name_scan_possible_arguments(parser, tokens, ops, &greater, &definite) == CS_SCAN_NOT_TYPE)
        return CS_ARGS_NO;
    if (definite) return CS_ARGS_DEFINITE;

    switch (tokens->peek(parser, 0)->kind) {
    case K(OpenParenToken):
    case K(CloseParenToken):
    case K(CloseBracketToken):
    case K(CloseBraceToken):
    case K(ColonToken):
    case K(SemicolonToken):
    case K(CommaToken):
    case K(DotToken):
    case K(QuestionToken):
    case K(EqualsEqualsToken):
    case K(ExclamationEqualsToken):
    case K(BarToken):
    case K(CaretToken):
    case K(AmpersandAmpersandToken):
    case K(BarBarToken):
    case K(AmpersandToken):
    case K(OpenBracketToken):
    case K(LessThanToken):
    case K(LessThanEqualsToken):
    case K(GreaterThanEqualsToken):
    case K(IsKeyword):
    case K(AsKeyword):
    case K(OpenBraceToken):
    case K(EndOfFileToken):
    case K(EqualsGreaterThanToken):
        return CS_ARGS_DEFINITE;
    case K(GreaterThanToken):
        if ((options & NAME_AFTER_IS) && tokens->peek(parser, 1)->kind != K(GreaterThanToken))
            return CS_ARGS_DEFINITE;
        break;
    case K(IdentifierToken): {
        const uint16_t next = tokens->peek(parser, 1)->kind;
        if ((options & (NAME_AFTER_IS | NAME_DEFINITE_PATTERN | NAME_AFTER_OUT)) ||
            ((options & NAME_AFTER_TUPLE_COMMA) && (next == K(CommaToken) || next == K(CloseParenToken))) ||
            ((options & NAME_FIRST_TUPLE_ELEMENT) && next == K(CommaToken))) return CS_ARGS_DEFINITE;
        break;
    }
    default:
        break;
    }
    return CS_ARGS_POSSIBLE;
}

static bool breaks_type_arguments(const CsGreenNode* token) {
    const CsSyntaxKind contextual = cs_fact_contextual_keyword(token->value_text.data, token->value_text.size);
    if (contextual == K(OrKeyword) || contextual == K(AndKeyword)) return true;
    switch (token->kind) {
    case K(OpenParenToken):
    case K(LessThanToken):
    case K(CloseParenToken):
    case K(SemicolonToken):
    case K(OpenBraceToken):
    case K(CloseBraceToken):
    case K(EqualsToken):
    case K(EqualsGreaterThanToken):
    case K(ThisKeyword):
    case K(OperatorKeyword):
        return true;
    default:
        return false;
    }
}

static CsGreenNode* type_argument(void* parser, const CsUsingParserOps* tokens, const CsTypeArgumentParserOps* ops) {
    CsGreenNode* attributes = NULL;
    if (tokens->peek(parser, 0)->kind == K(OpenBracketToken) && tokens->peek(parser, 1)->kind != K(CloseBracketToken))
        attributes = ops->attributes(parser);
    const uint16_t kind = tokens->peek(parser, 0)->kind;
    CsGreenNode* variance = kind == K(InKeyword) || kind == K(OutKeyword)
        ? ops->error(parser, tokens->eat_any(parser), CS_NAME_ERR_IllegalVarianceSyntax) : NULL;
    CsGreenNode* type = tokens->type(parser);
    if (!(type->flags & CS_GREEN_NOT_MISSING)) {
        const uint16_t current = tokens->peek(parser, 0)->kind;
        if (current != K(CommaToken) && current != K(GreaterThanToken)) {
            const uint16_t next = tokens->peek(parser, 1)->kind;
            if (next == K(CommaToken) || next == K(GreaterThanToken))
                type = tokens->skip_trailing(parser, type, tokens->eat_any(parser));
        }
    }
    if (variance) type = ops->leading_skipped(parser, type, variance);
    if (attributes) {
        type = ops->leading_skipped(parser, type, attributes);
        type = ops->error(parser, type, CS_NAME_ERR_TypeExpected);
    }
    return type;
}

bool cs_name_type_arguments(void* parser, const CsUsingParserOps* tokens, const CsTypeArgumentParserOps* ops,
                            CsSyntaxArena* arena, CsSyntaxBuilder* types, CsGreenNode** open, CsGreenNode** close) {
    const bool open_name = ops->open_name(parser);
    *open = tokens->eat(parser, K(LessThanToken));
    if (open_name) {
        CsGreenNode* token = cs_green_default_token(arena, K(OmittedTypeArgumentToken), NULL, NULL);
        if (!token) return false;
        CsGreenNode* omitted = cs_factory_make_OmittedTypeArgument(token);
        if (!cs_green_builder_add(types, omitted)) return false;
        while (tokens->peek(parser, 0)->kind == K(CommaToken)) {
            if (!cs_green_builder_add(types, tokens->eat(parser, K(CommaToken))) ||
                !cs_green_builder_add(types, omitted)) return false;
        }
    } else {
        if (!cs_green_builder_add(types, type_argument(parser, tokens, ops))) return false;
        for (;;) {
            const CsGreenNode* current = tokens->peek(parser, 0);
            if (current->kind == K(GreaterThanToken) || breaks_type_arguments(current)) break;
            if (current->kind == K(IdentifierToken)) {
                const CsGreenNode* next = tokens->peek(parser, 1);
                if (breaks_type_arguments(next) || next->kind == K(CloseBracketToken)) break;
            }
            if (current->kind == K(CommaToken) || ops->possible_type(parser)) {
                if (!cs_green_builder_add(types, tokens->eat(parser, K(CommaToken))) ||
                    !cs_green_builder_add(types, type_argument(parser, tokens, ops))) return false;
            } else if (ops->skip(parser, types)) {
                break;
            }
        }
    }
    *close = tokens->eat(parser, K(GreaterThanToken));
    return true;
}

static uint32_t name_options(CsTypeParseMode mode) {
    const uint32_t possible_pattern = 1u << 2;
    switch (mode) {
    case CS_TYPE_AFTER_IS: return NAME_IN_EXPRESSION | NAME_AFTER_IS | possible_pattern;
    case CS_TYPE_PATTERN: return NAME_IN_EXPRESSION | NAME_DEFINITE_PATTERN | possible_pattern;
    case CS_TYPE_AFTER_OUT: return NAME_IN_EXPRESSION | NAME_AFTER_OUT;
    case CS_TYPE_AFTER_TUPLE_COMMA: return NAME_IN_EXPRESSION | NAME_AFTER_TUPLE_COMMA;
    case CS_TYPE_FIRST_TUPLE_ELEMENT: return NAME_IN_EXPRESSION | NAME_FIRST_TUPLE_ELEMENT;
    default: return 0;
    }
}

static CsGreenNode* underlying_type(void* parser, const CsUsingParserOps* tokens, const CsTypeParserOps* ops,
                                    CsTypeParseMode mode) {
    const CsSyntaxKind kind = (CsSyntaxKind)tokens->peek(parser, 0)->kind;
    if (cs_fact_is_predefined_type(kind)) {
        CsGreenNode* token = tokens->eat_any(parser);
        if (kind == K(VoidKeyword) && tokens->peek(parser, 0)->kind != K(AsteriskToken)) {
            const uint16_t code = mode == CS_TYPE_PARAMETER ? CS_NAME_ERR_NoVoidParameter : CS_NAME_ERR_NoVoidHere;
            token = ops->error(parser, token, code);
        }
        return cs_factory_make_PredefinedType(token);
    }
    if (ops->true_identifier(parser) || kind == K(ColonColonToken)) return ops->qualified(parser, name_options(mode));
    if (kind == K(OpenParenToken)) return ops->tuple(parser);
    if (cs_name_function_pointer_start(parser, tokens))
        return ops->function_pointer(parser);
    return ops->missing(parser, mode == CS_TYPE_NEW_EXPRESSION ? CS_NAME_ERR_BadNewExpr : CS_NAME_ERR_TypeExpected);
}

static bool pointer_requires_array(CsTypeParseMode mode) {
    return mode == CS_TYPE_AFTER_IS || mode == CS_TYPE_PATTERN || mode == CS_TYPE_AFTER_TUPLE_COMMA ||
           mode == CS_TYPE_FIRST_TUPLE_ELEMENT;
}

static CsGreenNode* type_core(void* parser, const CsUsingParserOps* tokens, const CsTypeParserOps* ops,
                             CsTypeParseMode mode) {
    CsGreenNode* type = underlying_type(parser, tokens, ops, mode);
    int previous = -1;
    while (ops->progress(parser, &previous)) {
        switch (tokens->peek(parser, 0)->kind) {
        case K(QuestionToken): {
            CsGreenNode* question = ops->nullable(parser, type, mode);
            if (!question) return type;
            type = cs_factory_make_NullableType(type, question);
            break;
        }
        case K(AsteriskToken):
            if (pointer_requires_array(mode) && !ops->pointer_array(parser)) return type;
            do {
                type = cs_factory_make_PointerType(type, tokens->eat_any(parser));
            } while (tokens->peek(parser, 0)->kind == K(AsteriskToken));
            break;
        case K(OpenBracketToken):
            type = ops->array(parser, type);
            break;
        default:
            return type;
        }
    }
    return type;
}

CsGreenNode* cs_name_type(void* parser, const CsUsingParserOps* tokens, const CsTypeParserOps* ops,
                          CsTypeParseMode mode) {
    if (tokens->peek(parser, 0)->kind != K(RefKeyword)) return type_core(parser, tokens, ops, mode);
    CsGreenNode* ref = tokens->eat_any(parser);
    CsGreenNode* readonly = tokens->try_eat(parser, K(ReadOnlyKeyword));
    CsGreenNode* type = type_core(parser, tokens, ops, CS_TYPE_AFTER_REF);
    return cs_factory_make_RefType(ref, readonly, type);
}

CsGreenNode* cs_name_array(void* parser, const CsUsingParserOps* tokens, CsSyntaxArena* arena,
                           CsSyntaxBuilder* ranks, CsGreenNode* type, CsGreenNode* (*rank)(void* parser)) {
    do {
        if (!cs_green_builder_add(ranks, rank(parser))) return NULL;
    } while (tokens->peek(parser, 0)->kind == K(OpenBracketToken));
    CsGreenNode* list;
    if (!cs_green_builder_list(arena, ranks, &list)) return NULL;
    return cs_factory_make_ArrayType(type, list);
}

CsGreenNode* cs_name_array_rank(void* parser, const CsUsingParserOps* tokens, const CsCompositeTypeOps* ops,
                                CsSyntaxArena* arena, CsSyntaxBuilder* sizes, bool* saw_size) {
    *saw_size = false;
    bool saw_omitted = false;
    CsGreenNode* open = tokens->eat(parser, K(OpenBracketToken));
    CsGreenNode* token = cs_green_default_token(arena, K(OmittedArraySizeExpressionToken), NULL, NULL);
    if (!token) return NULL;
    CsGreenNode* omitted = cs_factory_make_OmittedArraySizeExpression(token);
    int previous = -1;
    while (ops->progress(parser, &previous) && tokens->peek(parser, 0)->kind != K(CloseBracketToken)) {
        if (tokens->peek(parser, 0)->kind == K(CommaToken)) {
            saw_omitted = true;
            if (!cs_green_builder_add(sizes, omitted) || !cs_green_builder_add(sizes, tokens->eat_any(parser)))
                return NULL;
        } else if (ops->possible_expression(parser)) {
            *saw_size = true;
            if (!cs_green_builder_add(sizes, tokens->expression(parser))) return NULL;
            if (tokens->peek(parser, 0)->kind != K(CloseBracketToken) &&
                !cs_green_builder_add(sizes, tokens->eat(parser, K(CommaToken)))) return NULL;
        } else if (ops->skip_rank(parser, &open, sizes)) {
            break;
        }
    }
    if (!(sizes->count & 1u)) {
        saw_omitted = true;
        if (!cs_green_builder_add(sizes, omitted)) return NULL;
    }
    if (saw_omitted && *saw_size) {
        CsGreenNode** items = sizes->data;
        for (size_t i = 0; i < sizes->count; ++i) {
            if (items[i]->kind == K(OmittedArraySizeExpression)) items[i] = ops->missing_size(parser, items[i]);
        }
    }
    CsGreenNode* list;
    if (!cs_green_builder_list(arena, sizes, &list)) return NULL;
    CsGreenNode* close = tokens->eat(parser, K(CloseBracketToken));
    return cs_factory_make_ArrayRankSpecifier(open, list, close);
}

static CsGreenNode* tuple_element(void* parser, const CsUsingParserOps* tokens, const CsCompositeTypeOps* ops) {
    CsGreenNode* type = tokens->type(parser);
    CsGreenNode* name = ops->true_identifier(parser) ? tokens->identifier(parser) : NULL;
    return cs_factory_make_TupleElement(type, name);
}

CsGreenNode* cs_name_tuple(void* parser, const CsUsingParserOps* tokens, const CsCompositeTypeOps* ops,
                           CsSyntaxArena* arena, CsSyntaxBuilder* elements) {
    CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
    if (tokens->peek(parser, 0)->kind != K(CloseParenToken)) {
        if (!cs_green_builder_add(elements, tuple_element(parser, tokens, ops))) return NULL;
        while (tokens->peek(parser, 0)->kind == K(CommaToken)) {
            if (!cs_green_builder_add(elements, tokens->eat(parser, K(CommaToken))) ||
                !cs_green_builder_add(elements, tuple_element(parser, tokens, ops))) return NULL;
        }
    }
    if (elements->count < 2) {
        if (!elements->count) {
            CsGreenNode* missing = cs_name_missing_identifier(arena, true);
            if (!missing || !cs_green_builder_add(elements, cs_factory_make_TupleElement(missing, NULL))) return NULL;
        }
        CsGreenNode* comma = cs_green_missing_token(arena, K(CommaToken), NULL, NULL);
        if (!comma || !cs_green_builder_add(elements, comma)) return NULL;
        CsGreenNode* missing = cs_name_missing_identifier(arena, true);
        if (!missing) return NULL;
        missing = ops->tuple_error(parser, missing);
        if (!cs_green_builder_add(elements, cs_factory_make_TupleElement(missing, NULL))) return NULL;
    }

    CsGreenNode* list;
    if (!cs_green_builder_list(arena, elements, &list)) return NULL;
    CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
    return cs_factory_make_TupleType(open, list, close);
}

bool cs_name_function_pointer_start(void* parser, const CsUsingParserOps* tokens) {
    return tokens->peek(parser, 0)->kind == K(DelegateKeyword) && tokens->peek(parser, 1)->kind == K(AsteriskToken);
}

static bool function_parameters_start(const CsGreenNode* token) {
    return token->kind == K(LessThanToken) || token->kind == K(OpenParenToken);
}

static bool calling_convention(void* parser, const CsUsingParserOps* tokens, const CsFunctionPointerOps* ops,
                                CsSyntaxArena* arena, CsSyntaxBuilder* items, CsGreenNode** result) {
    *result = NULL;
    const CsGreenNode* current = tokens->peek(parser, 0);
    if (current->kind != K(IdentifierToken)) return true;
    const CsGreenNode* next = tokens->peek(parser, 1);
    CsGreenNode* specifier;
    if (current->contextual_kind == K(ManagedKeyword) || current->contextual_kind == K(UnmanagedKeyword))
        specifier = tokens->eat_contextual(parser, (CsSyntaxKind)current->contextual_kind);
    else if (function_parameters_start(next))
        specifier = ops->eat_as(parser, K(ManagedKeyword));
    else if (next->kind == K(OpenBracketToken))
        specifier = ops->eat_as(parser, K(UnmanagedKeyword));
    else
        return true;

    CsGreenNode* conventions = NULL;
    if (tokens->peek(parser, 0)->kind == K(OpenBracketToken)) {
        CsGreenNode* open = tokens->eat(parser, K(OpenBracketToken));
        const uint32_t saved = ops->enter(parser, CS_POINTER_CONVENTION);
        for (;;) {
            CsGreenNode* name = tokens->eat(parser, K(IdentifierToken));
            if (!cs_green_builder_add(items, cs_factory_make_FunctionPointerUnmanagedCallingConvention(name)))
                return false;
            if (ops->skip(parser, items)) break;
            if (!cs_green_builder_add(items, tokens->eat(parser, K(CommaToken)))) return false;
        }
        CsGreenNode* close = tokens->eat(parser, K(CloseBracketToken));
        CsGreenNode* list;
        if (!cs_green_builder_list(arena, items, &list)) return false;
        items->count = 0;
        conventions = cs_factory_make_FunctionPointerUnmanagedCallingConventionList(open, list, close);
        ops->restore(parser, saved);
    }
    if (specifier->kind == K(ManagedKeyword) && conventions) conventions = ops->managed_error(parser, conventions);
    *result = cs_factory_make_FunctionPointerCallingConvention(specifier, conventions);
    return true;
}

CsGreenNode* cs_name_function_pointer(void* parser, const CsUsingParserOps* tokens, const CsFunctionPointerOps* ops,
                                      CsSyntaxArena* arena, CsSyntaxBuilder* items) {
    CsGreenNode* keyword = tokens->eat(parser, K(DelegateKeyword));
    CsGreenNode* asterisk = tokens->eat(parser, K(AsteriskToken));
    CsGreenNode* convention;
    if (!calling_convention(parser, tokens, ops, arena, items, &convention)) return NULL;

    CsGreenNode* less;
    CsGreenNode* greater;
    CsGreenNode* parameters;
    if (!function_parameters_start(tokens->peek(parser, 0))) {
        less = ops->missing_open(parser);
        CsGreenNode* missing = cs_name_missing_identifier(arena, true);
        if (!missing) return NULL;
        parameters = cs_factory_make_FunctionPointerParameter(NULL, NULL, missing);
        greater = tokens->try_eat(parser, K(GreaterThanToken));
        if (!greater) greater = cs_green_missing_token(arena, K(GreaterThanToken), NULL, NULL);
        if (!greater) return NULL;
    } else {
        less = ops->eat_as(parser, K(LessThanToken));
        const bool missing = !(less->flags & CS_GREEN_NOT_MISSING);
        const uint32_t saved = ops->enter(parser, missing ? CS_POINTER_ERRORED_PARAMETERS : CS_POINTER_PARAMETERS);
        for (;;) {
            CsGreenNode* modifiers = ops->modifier_list(parser);
            CsGreenNode* type = ops->type_or_void(parser);
            if (!cs_green_builder_add(items, cs_factory_make_FunctionPointerParameter(NULL, modifiers, type))) return NULL;
            if (ops->skip(parser, items)) break;
            if (!cs_green_builder_add(items, tokens->eat(parser, K(CommaToken)))) return NULL;
        }
        if (!cs_green_builder_list(arena, items, &parameters)) return NULL;
        greater = missing && tokens->peek(parser, 0)->kind == K(CloseParenToken)
            ? ops->eat_as(parser, K(GreaterThanToken)) : tokens->eat(parser, K(GreaterThanToken));
        ops->restore(parser, saved);
    }
    CsGreenNode* list = cs_factory_make_FunctionPointerParameterList(less, parameters, greater);
    return cs_factory_make_FunctionPointerType(keyword, asterisk, convention, list);
}

static bool can_follow_nullable(void* parser, const CsUsingParserOps* tokens, const CsNullableTypeOps* ops,
                                CsTypeParseMode mode) {
    CsGreenNode* current = tokens->peek(parser, 0);
    if (mode == CS_TYPE_AFTER_IS && current->kind == K(OpenBracketToken)) {
        const uint16_t next = tokens->peek(parser, 1)->kind;
        return next == K(CommaToken) || (next == K(CloseBracketToken) && ops->array_without_colon(parser));
    }
    if (mode == CS_TYPE_NEW_EXPRESSION)
        return current->kind == K(OpenParenToken) || current->kind == K(OpenBracketToken) ||
               current->kind == K(OpenBraceToken);
    if (mode != CS_TYPE_AFTER_IS && mode != CS_TYPE_PATTERN && mode != CS_TYPE_AS_EXPRESSION) return true;
    if (!ops->true_identifier(parser, current))
        return current->kind == K(OpenBracketToken) || !ops->expression_start(parser);

    const uint16_t keyword = current->contextual_kind;
    if (keyword == K(AsyncKeyword) || keyword == K(AwaitKeyword) || keyword == K(FromKeyword)) return false;
    const CsGreenNode* next = tokens->peek(parser, 1);
    if (next->contextual_kind == K(WithKeyword)) return false;
    const CsSyntaxKind kind = (CsSyntaxKind)next->kind;
    return cs_fact_is_literal(kind) || cs_fact_is_predefined_type(kind) ||
           kind == K(CloseParenToken) || kind == K(CloseBracketToken) || kind == K(CloseBraceToken) ||
           kind == K(OpenBraceToken) || kind == K(CommaToken) || kind == K(SemicolonToken) || kind == K(EndOfFileToken);
}

CsGreenNode* cs_name_nullable_suffix(void* parser, const CsUsingParserOps* tokens, const CsNullableTypeOps* ops,
                                      void* checkpoint, const CsGreenNode* type, CsTypeParseMode mode) {
    if (type->kind == K(NullableType) || type->kind == K(PointerType)) return NULL;
    CsGreenNode* question = tokens->eat_any(parser);
    if (can_follow_nullable(parser, tokens, ops, mode)) return question;
    ops->rewind(checkpoint);
    return NULL;
}

bool cs_name_pointer_array(void* parser, const CsUsingParserOps* tokens) {
    int offset = 0;
    while (tokens->peek(parser, offset)->kind == K(AsteriskToken)) ++offset;
    return tokens->peek(parser, offset)->kind == K(OpenBracketToken);
}

CsTypeScan cs_name_scan_named_part(void* parser, const CsUsingParserOps* tokens, const CsTypeArgumentScanOps* arguments,
                                   const CsSpeculativeTypeOps* ops, CsGreenNode** last) {
    if (tokens->peek(parser, 0)->kind != K(IdentifierToken) || !ops->true_identifier(parser)) {
        *last = NULL;
        return CS_SCAN_NOT_TYPE;
    }
    *last = tokens->eat_any(parser);
    if (tokens->peek(parser, 0)->kind != K(LessThanToken)) return CS_SCAN_NONGENERIC_OR_EXPRESSION;
    bool definite;
    return cs_name_scan_possible_arguments(parser, tokens, arguments, last, &definite);
}

static CsTypeScan scan_named(void* parser, const CsUsingParserOps* tokens, const CsTypeArgumentScanOps* arguments,
                             const CsSpeculativeTypeOps* ops, uint16_t initial, CsGreenNode** last) {
    bool alias;
    CsTypeScan result;
    if (initial == K(ColonColonToken)) {
        alias = true;
        result = CS_SCAN_NONGENERIC_OR_EXPRESSION;
        *last = NULL;
    } else {
        alias = tokens->peek(parser, 1)->kind == K(ColonColonToken);
        result = cs_name_scan_named_part(parser, tokens, arguments, ops, last);
        if (result == CS_SCAN_NOT_TYPE) return result;
    }

    bool first = true;
    for (;;) {
        const uint16_t kind = tokens->peek(parser, 0)->kind;
        if (kind != K(DotToken) && kind != K(ColonColonToken)) break;
        if (!first) alias = false;
        first = false;
        tokens->eat_any(parser);
        result = cs_name_scan_named_part(parser, tokens, arguments, ops, last);
        if (result == CS_SCAN_NOT_TYPE) return result;
    }
    return alias ? CS_SCAN_ALIAS_QUALIFIED : result;
}

CsTypeScan cs_name_scan_type(void* parser, const CsUsingParserOps* tokens, const CsTypeArgumentScanOps* arguments,
                             const CsSpeculativeTypeOps* ops, CsTypeParseMode mode, CsGreenNode** last) {
    if (tokens->peek(parser, 0)->kind == K(RefKeyword)) {
        tokens->eat_any(parser);
        if (tokens->peek(parser, 0)->kind == K(ReadOnlyKeyword)) tokens->eat_any(parser);
    }

    CsTypeScan result;
    const CsSyntaxKind initial = (CsSyntaxKind)tokens->peek(parser, 0)->kind;
    if (initial == K(IdentifierToken) || initial == K(ColonColonToken)) {
        result = scan_named(parser, tokens, arguments, ops, initial, last);
        if (result == CS_SCAN_NOT_TYPE) return result;
    } else if (cs_fact_is_predefined_type(initial)) {
        *last = tokens->eat_any(parser);
        result = CS_SCAN_MUST_BE_TYPE;
    } else if (initial == K(OpenParenToken)) {
        *last = tokens->eat_any(parser);
        result = cs_name_scan_tuple(parser, tokens, arguments, ops, last);
        if (result == CS_SCAN_NOT_TYPE ||
            (mode == CS_TYPE_PATTERN && tokens->peek(parser, 0)->kind != K(OpenBracketToken)))
            return CS_SCAN_NOT_TYPE;
    } else if (cs_name_function_pointer_start(parser, tokens)) {
        result = ops->function_pointer(parser, last);
    } else {
        *last = NULL;
        return CS_SCAN_NOT_TYPE;
    }

    int previous = -1;
    while (ops->progress(parser, &previous)) {
        const uint16_t kind = tokens->peek(parser, 0)->kind;
        if (kind == K(QuestionToken) && (*last)->kind != K(QuestionToken) && (*last)->kind != K(AsteriskToken)) {
            *last = tokens->eat_any(parser);
            result = CS_SCAN_NULLABLE;
        } else if (kind == K(AsteriskToken)) {
            if (mode == CS_TYPE_PATTERN ||
                ((mode == CS_TYPE_FIRST_TUPLE_ELEMENT || mode == CS_TYPE_AFTER_TUPLE_COMMA) &&
                 !cs_name_pointer_array(parser, tokens))) break;
            *last = tokens->eat_any(parser);
            if (result == CS_SCAN_GENERIC_OR_EXPRESSION || result == CS_SCAN_NONGENERIC_OR_EXPRESSION)
                result = CS_SCAN_POINTER_OR_MULTIPLICATION;
            else if (result == CS_SCAN_GENERIC_OR_METHOD)
                result = CS_SCAN_MUST_BE_TYPE;
        } else if (kind == K(OpenBracketToken)) {
            tokens->eat_any(parser);
            while (tokens->peek(parser, 0)->kind == K(CommaToken)) tokens->eat_any(parser);
            if (tokens->peek(parser, 0)->kind != K(CloseBracketToken)) {
                *last = NULL;
                return CS_SCAN_NOT_TYPE;
            }
            *last = tokens->eat_any(parser);
            result = CS_SCAN_MUST_BE_TYPE;
        } else {
            break;
        }
    }
    return result;
}

CsTypeScan cs_name_scan_tuple(void* parser, const CsUsingParserOps* tokens, const CsTypeArgumentScanOps* arguments,
                              const CsSpeculativeTypeOps* ops, CsGreenNode** last) {
    if (cs_name_scan_type(parser, tokens, arguments, ops, CS_TYPE_NORMAL, last) != CS_SCAN_NOT_TYPE) {
        if (ops->true_identifier(parser)) *last = tokens->eat_any(parser);
        if (tokens->peek(parser, 0)->kind == K(CommaToken)) {
            do {
                *last = tokens->eat_any(parser);
                if (cs_name_scan_type(parser, tokens, arguments, ops, CS_TYPE_NORMAL, last) == CS_SCAN_NOT_TYPE) {
                    *last = tokens->eat_any(parser);
                    return CS_SCAN_NOT_TYPE;
                }
                if (ops->true_identifier(parser)) *last = tokens->eat_any(parser);
            } while (tokens->peek(parser, 0)->kind == K(CommaToken));
            if (tokens->peek(parser, 0)->kind == K(CloseParenToken)) {
                *last = tokens->eat_any(parser);
                return CS_SCAN_TUPLE;
            }
        }
    }
    *last = NULL;
    return CS_SCAN_NOT_TYPE;
}

CsTypeScan cs_name_scan_pointer(void* parser, const CsUsingParserOps* tokens, const CsPointerScanOps* ops,
                                void* context, CsGreenNode** last) {
    tokens->eat(parser, K(DelegateKeyword));
    *last = tokens->eat(parser, K(AsteriskToken));
    const CsGreenNode* current = tokens->peek(parser, 0);
    if (current->kind == K(IdentifierToken)) {
        const CsGreenNode* next = tokens->peek(parser, 1);
        if (current->contextual_kind != K(ManagedKeyword) && current->contextual_kind != K(UnmanagedKeyword) &&
            !function_parameters_start(next) && next->kind != K(OpenBracketToken)) return CS_SCAN_MUST_BE_TYPE;
        *last = tokens->eat_any(parser);
        if (tokens->peek(parser, 0)->kind == K(OpenBracketToken)) {
            *last = tokens->eat(parser, K(OpenBracketToken));
            const uint32_t saved = ops->enter(parser, CS_POINTER_CONVENTION);
            for (;;) {
                CsGreenNode* identifier = tokens->try_eat(parser, K(IdentifierToken));
                if (identifier) *last = identifier;
                if (ops->skip(parser)) break;
                *last = tokens->eat_any(parser);
            }
            CsGreenNode* close = tokens->try_eat(parser, K(CloseBracketToken));
            if (close) *last = close;
            ops->restore(parser, saved);
        }
    }

    if (!function_parameters_start(tokens->peek(parser, 0))) return CS_SCAN_MUST_BE_TYPE;
    const bool valid_open = tokens->eat_any(parser)->kind == K(LessThanToken);
    const uint32_t saved = ops->enter(parser, valid_open ? CS_POINTER_PARAMETERS : CS_POINTER_ERRORED_PARAMETERS);
    for (;;) {
        ops->parameter(context);
        if (ops->skip(parser)) break;
        tokens->eat(parser, K(CommaToken));
    }
    ops->restore(parser, saved);
    *last = !valid_open && tokens->peek(parser, 0)->kind == K(CloseParenToken)
        ? ops->eat_as(parser, K(GreaterThanToken)) : tokens->eat(parser, K(GreaterThanToken));
    return CS_SCAN_MUST_BE_TYPE;
}

CsGreenNode* cs_variable_newline_declarator(void* parser, const CsUsingParserOps* tokens,
                                            const CsVariableRecoveryOps* ops, const CsGreenNode* parent_type) {
    if (tokens->peek(parser, 0)->kind != K(IdentifierToken) || !(parent_type->flags & CS_GREEN_NOT_MISSING))
        return NULL;
    const CsGreenNode* last = parent_type->type == CS_GREEN_TOKEN
        ? parent_type : cs_green_terminal(parent_type, true, false);
    if (!last || last->type != CS_GREEN_TOKEN || !cs_green_list_any(last->trailing, K(EndOfLineTrivia))) return NULL;
    const CsMissingVariableName missing = ops->missing_name(parser);
    tokens->eat_any(parser);
    const CsSyntaxKind next = (CsSyntaxKind)tokens->peek(parser, 0)->kind;
    if (next != K(DotToken) && next != K(OpenParenToken) && next != K(MinusGreaterThanToken) &&
        (next == K(EqualsToken) || !cs_fact_is_binary_expression_operator_token(next))) return NULL;
    if ((next == K(OpenParenToken) || next == K(LessThanToken)) && ops->local_function(parser)) return NULL;
    return cs_factory_make_VariableDeclarator(ops->name_error(parser, missing), NULL, NULL);
}

bool cs_variable_looks_like_initializer(void* parser, const CsUsingParserOps* tokens,
                                         const CsVariableRecoveryOps* ops, CsGreenNode* name) {
    const uint16_t current = tokens->peek(parser, 0)->kind;
    if (current == K(EqualsToken)) return false;
    const uint16_t next = tokens->peek(parser, 1)->kind;
    if (current == K(IdentifierToken) &&
        (next == K(IdentifierToken) || next == K(CommaToken) || next == K(EqualsToken) ||
         next == K(SemicolonToken) || next == K(CloseParenToken) || next == K(EndOfFileToken))) return false;
    if (ops->contains_error(parser, name) || !ops->expression_start(parser)) return false;
    CsGreenNode* expression = ops->probe_expression(parser);
    return !cs_factory_kind_derives_from((CsSyntaxKind)expression->kind, "TypeSyntax") &&
           !ops->contains_error(parser, expression);
}

static CsGreenNode* variable_initializer(void* parser, const CsUsingParserOps* tokens,
                                          const CsVariableDeclaratorOps* ops, bool allow_ref) {
    CsGreenNode* equals = tokens->eat(parser, K(EqualsToken));
    CsGreenNode* ref = NULL;
    if (allow_ref && tokens->peek(parser, 0)->kind == K(RefKeyword) && !ops->lambda(parser))
        ref = tokens->eat_any(parser);
    CsGreenNode* value = ops->initializer(parser);
    if (ref) value = cs_factory_make_RefExpression(ref, value);
    return cs_factory_make_EqualsValueClause(equals, value);
}

static CsGreenNode* variable_array(void* parser, const CsVariableDeclaratorOps* ops, CsSyntaxArena* arena,
                                    CsSyntaxBuilder* arguments, bool fixed) {
    CsVariableRank rank = ops->rank(parser);
    if (fixed && !rank.sized) rank.close = ops->error(parser, rank.close, CS_NAME_ERR_ValueExpected);
    const bool list = rank.sizes && rank.sizes->type == CS_GREEN_LIST;
    const int count = list ? rank.sizes->slot_count : rank.sizes ? 1 : 0;
    for (int i = 0; i < count; ++i) {
        CsGreenNode* item = list ? rank.sizes->slots[i] : rank.sizes;
        if (item->type != CS_GREEN_TOKEN) {
            if (!fixed && item->kind != K(OmittedArraySizeExpression))
                item = ops->error(parser, item, CS_NAME_ERR_ArraySizeInDeclaration);
            item = cs_factory_make_Argument(NULL, NULL, item);
        }
        if (!cs_green_builder_add(arguments, item)) return NULL;
    }
    CsGreenNode* sizes;
    if (!cs_green_builder_list(arena, arguments, &sizes)) return NULL;
    CsGreenNode* list_node = cs_factory_make_BracketedArgumentList(rank.open, sizes, rank.close);
    return fixed ? list_node : ops->error(parser, list_node, CS_NAME_ERR_CStyleArray);
}

CsGreenNode* cs_variable_declarator(void* parser, const CsUsingParserOps* tokens, const CsVariableRecoveryOps* recovery,
                                    const CsVariableDeclaratorOps* ops, void* context, CsSyntaxArena* arena,
                                    CsSyntaxBuilder* arguments, CsGreenNode* type, CsVariableDeclaratorMode mode,
                                    CsGreenNode** local_function) {
    *local_function = NULL;
    CsGreenNode* name = tokens->identifier(parser);
    if (!mode.first && ops->true_identifier(parser)) name = ops->error(parser, name, CS_NAME_ERR_MultiTypeInDeclaration);
    const uint16_t kind = tokens->peek(parser, 0)->kind;
    if (mode.first && mode.allow_local && (kind == K(LessThanToken) || kind == K(OpenParenToken))) {
        *local_function = ops->local_function(context, type, name);
        if (*local_function) return NULL;
    }

    CsGreenNode* list = NULL;
    CsGreenNode* initializer = NULL;
    if (kind == K(EqualsToken) && !mode.fixed) {
        initializer = variable_initializer(parser, tokens, ops, mode.local_or_field && !mode.constant);
    } else if (kind == K(OpenParenToken)) {
        list = ops->error(parser, ops->bracketed_arguments(parser), CS_NAME_ERR_BadVarDecl);
    } else {
        bool parse_rank = kind == K(OpenBracketToken);
        if (!parse_rank) {
            if (cs_variable_looks_like_initializer(parser, tokens, recovery, name))
                initializer = variable_initializer(parser, tokens, ops, false);
            else if (mode.constant)
                name = ops->error(parser, name, CS_NAME_ERR_ConstValueRequired);
            else if (mode.fixed && type->kind == K(ArrayType))
                name = ops->error(parser, name, CS_NAME_ERR_FixedDimsRequired);
            else if (mode.fixed)
                parse_rank = true;
        }
        if (parse_rank) {
            list = variable_array(parser, ops, arena, arguments, mode.fixed);
            if (!list) return NULL;
            if (!mode.fixed && tokens->peek(parser, 0)->kind == K(EqualsToken))
                initializer = variable_initializer(parser, tokens, ops, mode.local_or_field && !mode.constant);
        }
    }
    return cs_factory_make_VariableDeclarator(name, list, initializer);
}

void cs_name_member(void* parser, const CsUsingParserOps* tokens, const CsInterfaceNameOps* ops,
                     void* checkpoint, CsGreenNode** qualifier, CsGreenNode** name,
                     CsGreenNode** type_parameters, bool event) {
    *qualifier = NULL;
    *name = NULL;
    *type_parameters = NULL;
    if (!cs_parser_member_name(parser, tokens)) return;

    CsGreenNode* interface_name = NULL;
    CsGreenNode* separator = NULL;
    for (;;) {
        if (tokens->peek(parser, 0)->kind == K(ThisKeyword)) {
            ops->mark(checkpoint);
            *name = tokens->eat_any(parser);
            break;
        }
        if (!ops->scan_part(parser, false)) {
            ops->mark(checkpoint);
            if (separator && separator->kind == K(ColonColonToken)) separator = ops->alias_separator(parser, separator);
            *name = tokens->identifier(parser);
            break;
        }
        ops->accumulate(parser, &interface_name, &separator);
    }
    *type_parameters = ops->type_parameters(parser);
    if (!interface_name) return;

    if (separator->kind != K(DotToken)) separator = ops->missing_separator(parser, separator);
    const uint16_t next = tokens->peek(parser, 0)->kind;
    if (event && next != K(OpenBraceToken) && next != K(SemicolonToken)) {
        *qualifier = cs_factory_make_ExplicitInterfaceSpecifier(interface_name, ops->event_separator(parser, separator));
        if (cs_green_list_any(separator->trailing, K(EndOfLineTrivia))) {
            ops->rewind(checkpoint);
            *name = NULL;
            *type_parameters = NULL;
        }
    } else {
        *qualifier = cs_factory_make_ExplicitInterfaceSpecifier(interface_name, separator);
    }
}

bool cs_name_operator_start(void* parser, const CsUsingParserOps* tokens, const CsInterfaceNameOps* ops,
                             void* checkpoint, CsGreenNode** qualifier, bool advance) {
    *qualifier = NULL;
    const CsSyntaxKind initial = (CsSyntaxKind)tokens->peek(parser, 0)->kind;
    if (cs_member_operator_keyword(initial)) return true;
    if (initial != K(IdentifierToken)) return false;
    ops->mark(checkpoint);

    CsGreenNode* name = NULL;
    CsGreenNode* separator = NULL;
    while (ops->scan_part(parser, true)) ops->accumulate(parser, &name, &separator);
    if (separator && separator->kind == K(ColonColonToken)) separator = ops->alias_separator(parser, separator);
    const bool found = cs_member_operator_keyword((CsSyntaxKind)tokens->peek(parser, 0)->kind) && name;
    if (!found || !advance) {
        ops->rewind(checkpoint);
        return found;
    }
    if (separator->kind != K(DotToken)) separator = ops->missing_separator(parser, separator);
    *qualifier = cs_factory_make_ExplicitInterfaceSpecifier(name, separator);
    return true;
}

bool cs_variable_local_function(void* parser, const CsUsingParserOps* tokens,
                                CsGreenNode* (*type_parameters)(void*), CsGreenNode* (*parameters)(void*)) {
    type_parameters(parser);
    const CsGreenNode* list = parameters(parser);
    if (!(list->flags & CS_GREEN_NOT_MISSING)) return false;
    const CsGreenNode* next = tokens->peek(parser, 0);
    return next->kind == K(OpenBraceToken) || next->kind == K(EqualsGreaterThanToken) ||
           next->contextual_kind == K(WhereKeyword);
}

bool cs_variable_end(CsSyntaxKind kind) {
    return kind == K(CommaToken) || kind == K(SemicolonToken);
}

CsGreenNode* cs_variable_initializer(void* parser, const CsUsingParserOps* tokens,
                                     CsGreenNode* (*array_initializer)(void*)) {
    return tokens->peek(parser, 0)->kind == K(OpenBraceToken) ? array_initializer(parser) : tokens->expression(parser);
}

bool cs_name_open(void* parser, const CsUsingParserOps* tokens) {
    int offset = 1;
    while (tokens->peek(parser, offset)->kind == K(CommaToken)) ++offset;
    return tokens->peek(parser, offset)->kind == K(GreaterThanToken);
}

bool cs_name_separator(CsSyntaxKind kind) {
    return kind == K(DotToken) || kind == K(ColonColonToken);
}

bool cs_name_accumulate(void* parser, const CsUsingParserOps* tokens, const CsQualifiedNameOps* ops,
                        CsSyntaxArena* arena, uint32_t options, CsGreenNode** name, CsGreenNode** separator) {
    const bool first = !*name;
    *name = first ? cs_name_simple(parser, tokens, ops, options)
                  : cs_name_qualified_right(parser, tokens, ops, arena, options, *name, *separator);
    if (!*name) return false;
    if (tokens->peek(parser, 0)->kind == K(ColonColonToken)) {
        CsGreenNode* colon = tokens->eat_any(parser);
        *separator = first ? colon : ops->invalid_alias(parser, colon);
    } else {
        *separator = tokens->eat(parser, K(DotToken));
    }
    return true;
}

#undef K
