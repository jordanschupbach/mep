// LanguageParser, unit C: a translation of Roslyn's
// src/Compilers/CSharp/Portable/Parser/LanguageParser.cs (MIT, (c) .NET
// Foundation and Contributors), lines 5248-8196 -- field and variable
// declarators, delegates, enums, identifiers, type parameter lists, type
// argument lists, names, and types (the speculative ScanType family, ParseType,
// array rank specifiers, tuple types, function pointer types, pointer type
// modifiers). See csharp_parser_internal.h for the translation conventions;
// the methods are in the C# order.
#include <utility>

#include "csharp_parser_internal.h"
#include "csharp_variable_grammar.h"

namespace csharp {

namespace {

/** @brief Runs a callable at scope exit (the C# `finally` blocks of this file). */
template <class F>
class ScopeExit {
public:
    explicit ScopeExit(F f) : f_(std::move(f)) {}
    ~ScopeExit() { f_(); }
    ScopeExit(const ScopeExit &) = delete;
    ScopeExit &operator=(const ScopeExit &) = delete;

private:
    F f_;
};

}  // namespace

bool LanguageParser::IsEndOfFieldDeclaration() { return this->CurrentToken()->kind == SyntaxKind::SemicolonToken; }

SeparatedSyntaxList LanguageParser::ParseFieldDeclarationVariableDeclarators(GreenNode *type, VariableFlags flags,
                                                                             SyntaxKind parentKind) {
    const bool variableDeclarationsExpected = cs_variable_field_expected(static_cast<CsSyntaxKind>(parentKind));

    auto variables = _pool.AllocateSeparated();

    auto saveTerm = _termState;
    _termState |= TerminatorState::IsEndOfFieldDeclaration;

    GreenNode *localFunction = nullptr;
    ParseVariableDeclarators(type, flags, variables, variableDeclarationsExpected,
                             /*allowLocalFunctions:*/ false,
                             // A field declaration doesn't have a `(...)` construct.  So no need to stop if we hit a close paren
                             // after a declarator.  Let normal error recovery kick in.
                             /*stopOnCloseParen:*/ false,
                             /*attributes:*/ nullptr,
                             /*mods:*/ nullptr, localFunction);
    CS_ASSERT(localFunction == nullptr);

    _termState = saveTerm;
    return _pool.ToListAndFree(variables);
}

void LanguageParser::ParseVariableDeclarators(GreenNode *type, VariableFlags flags, SeparatedSyntaxListBuilder variables,
                                              bool variableDeclarationsExpected, bool allowLocalFunctions,
                                              bool stopOnCloseParen, SyntaxList attributes, SyntaxList mods,
                                              GreenNode *&localFunction) {
    struct Context {
        LanguageParser* parser;
        GreenNode* type;
        VariableFlags flags;
        SeparatedSyntaxListBuilder variables;
        SyntaxList attributes;
        SyntaxList modifiers;
    } context{this, type, flags, variables, attributes, mods};
    static const CsVariableListOps ops{
        [](void* data, bool first, bool allowLocal, GreenNode** local) {
            auto& c = *static_cast<Context*>(data);
            auto* node = c.parser->ParseVariableDeclarator(c.type, c.flags, first, allowLocal, c.attributes,
                                                            c.modifiers, *local);
            CS_ASSERT(!*local || (first && !node && c.variables.Count() == 0));
            return node;
        },
        [](void* data, GreenNode* token) { return static_cast<Context*>(data)->parser->IsTrueIdentifier(token); },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            return c.parser->SkipBadVariableListTokens(c.variables, SyntaxKind::CommaToken) == PostSkipAction::Abort;
        },
    };
    if (!cs_variable_declarators(this, &UsingParserOps(), &ops, &context, variables.Storage(),
                                 variableDeclarationsExpected, allowLocalFunctions, stopOnCloseParen,
                                 Any(flags & VariableFlags::ForStatement), &localFunction)) throw std::bad_alloc();
}

LanguageParser::PostSkipAction LanguageParser::SkipBadVariableListTokens(SeparatedSyntaxListBuilder list, SyntaxKind expected) {
    GreenNode *tmp = nullptr;
    CS_ASSERT(list.Count() > 0);
    return this->SkipBadSeparatedListTokensWithExpectedKind(
        tmp, list, [](LanguageParser *p) { return p->CurrentToken()->kind != SyntaxKind::CommaToken; },
        [](LanguageParser *p, SyntaxKind) { return p->CurrentToken()->kind == SyntaxKind::SemicolonToken; }, expected);
}

// GetOriginalModifiers, WasFirstVariable, GetOriginalVariableFlags, CanReuseVariableDeclarator: incremental
// parsing only (they inspect old red nodes), not ported.

const CsVariableRecoveryOps& LanguageParser::VariableRecoveryOps() {
    static const CsVariableRecoveryOps ops{
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            auto* token = p.CreateMissingIdentifierToken();
            const auto [offset, width] = p.GetDiagnosticSpanForMissingNodeOrToken(token);
            return CsMissingVariableName{token, offset, width};
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsLocalFunctionAfterIdentifier(); },
        [](void* data, CsMissingVariableName missing) {
            return static_cast<LanguageParser*>(data)->AddError(missing.token, missing.offset, missing.width,
                                                                 ErrorCode::ERR_IdentifierExpected);
        },
        [](void*, GreenNode* node) { return ContainsErrorDiagnostic(node); },
        [](void* data) { return static_cast<LanguageParser*>(data)->CanStartExpression(); },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            DisposableResetPoint reset(&p, true);
            return p.ParseExpressionCore();
        },
    };
    return ops;
}

GreenNode *LanguageParser::ParseVariableDeclarator(GreenNode *parentType, VariableFlags flags, bool isFirst,
                                                   bool allowLocalFunctions, SyntaxList attributes, SyntaxList mods,
                                                   GreenNode *&localFunction, bool isExpressionContext) {
    if (!isExpressionContext) {
        DisposableResetPoint reset(this, /*resetOnDispose:*/ true);
        if (auto* recovered = cs_variable_newline_declarator(this, &UsingParserOps(), &VariableRecoveryOps(), parentType)) {
            localFunction = nullptr;
            return recovered;
        }
    }

    struct Context {
        LanguageParser* parser;
        SyntaxList attributes;
        SyntaxList modifiers;
    } context{this, attributes, mods};
    static const CsVariableDeclaratorOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->IsTrueIdentifier(); },
        [](void* data, GreenNode* type, GreenNode* name) {
            auto& c = *static_cast<Context*>(data);
            return c.parser->TryParseLocalFunctionStatementBody(c.attributes, c.modifiers, type, name);
        },
        [](void* data, GreenNode* node, uint16_t code) {
            return static_cast<LanguageParser*>(data)->AddError(node, static_cast<ErrorCode>(code));
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsPossibleLambdaExpression(Precedence::Expression); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseVariableInitializer(); },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto saved = p._termState;
            p._termState |= TerminatorState::IsPossibleEndOfVariableDeclaration;
            ScopeExit restore([&] { p._termState = saved; });
            return p.ParseBracketedArgumentList();
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto saved = p._termState;
            p._termState |= TerminatorState::IsPossibleEndOfVariableDeclaration;
            ScopeExit restore([&] { p._termState = saved; });
            bool sized;
            auto* rank = p.ParseArrayRankSpecifier(sized);
            return CsVariableRank{GetField(rank, Field::OpenBracketToken), GetField(rank, Field::Sizes),
                                  GetField(rank, Field::CloseBracketToken), sized};
        },
    };
    auto arguments = _pool.AllocateSeparated();
    ScopeExit cleanup([&] { _pool.Free(arguments); });
    const CsVariableDeclaratorMode mode{isFirst, allowLocalFunctions, Any(flags & VariableFlags::Fixed),
                                       Any(flags & VariableFlags::Const), Any(flags & VariableFlags::LocalOrField)};
    auto* node = cs_variable_declarator(this, &UsingParserOps(), &VariableRecoveryOps(), &ops, &context,
        CurrentArena()->Storage(), arguments.Storage(), parentType, mode, &localFunction);
    if (!node && !localFunction) throw std::bad_alloc();
    return node;
}

// Is there a local function after an eaten identifier?
bool LanguageParser::IsLocalFunctionAfterIdentifier() {
    CS_ASSERT(this->CurrentToken()->kind == SyntaxKind::OpenParenToken ||
              this->CurrentToken()->kind == SyntaxKind::LessThanToken);

    DisposableResetPoint reset(this, true);
    return cs_variable_local_function(this, &UsingParserOps(),
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseTypeParameterList(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseParenthesizedParameterList(false); });
}

bool LanguageParser::IsPossibleEndOfVariableDeclaration() {
    return cs_variable_end(static_cast<CsSyntaxKind>(CurrentToken()->kind));
}

GreenNode *LanguageParser::ParseVariableInitializer() {
    return cs_variable_initializer(this, &UsingParserOps(),
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseArrayInitializer(); });
}

bool LanguageParser::IsPossibleVariableInitializer() {
    return this->CurrentToken()->kind == SyntaxKind::OpenBraceToken || this->IsPossibleExpression();
}

const CsDeclarationParserOps& LanguageParser::DeclarationParserOps() {
    static const CsDeclarationParserOps ops{
        [](void* data, GreenNode* type, CsSyntaxKind parent) {
            return static_cast<LanguageParser*>(data)->ParseFieldDeclarationVariableDeclarators(
                type, VariableFlags::Const, static_cast<SyntaxKind>(parent)).GetWithSeparators().Node();
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseReturnType(); },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto saved = p._termState;
            p._termState |= TerminatorState::IsEndOfMethodSignature;
            return static_cast<uint32_t>(saved);
        },
        [](void* data, uint32_t state) {
            static_cast<LanguageParser*>(data)->_termState = static_cast<TerminatorState>(state);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseTypeParameterList(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseParenthesizedParameterList(false); },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            auto list = p._pool.Allocate();
            ScopeExit cleanup([&] { p._pool.Free(list); });
            p.ParseTypeParameterConstraintClauses(list);
            return list.ToList();
        },
        [](void* data, GreenNode* name) {
            return static_cast<LanguageParser*>(data)->AddError(name, ErrorCode::ERR_UnexpectedGenericName);
        },
        [](void* data, GreenNode** open) {
            auto& p = *static_cast<LanguageParser*>(data);
            const SkipBadTokensFn skip = [](LanguageParser* self, GreenNode*& opener, SyntaxListBuilder list,
                                            SyntaxKind expected, SyntaxKind close) {
                return self->SkipBadSeparatedListTokensWithExpectedKind(
                    opener, list,
                    [](LanguageParser* q) {
                        return q->CurrentToken()->kind != SyntaxKind::CommaToken &&
                               q->CurrentToken()->kind != SyntaxKind::SemicolonToken &&
                               !q->IsPossibleEnumMemberDeclaration();
                    },
                    [](LanguageParser* q, SyntaxKind closer) { return q->CurrentToken()->kind == closer; },
                    expected, close);
            };
            return p.ParseCommaSeparatedSyntaxList(
                *open, SyntaxKind::CloseBraceToken,
                [](LanguageParser* q) { return q->IsPossibleEnumMemberDeclaration(); },
                [](LanguageParser* q) { return q->ParseEnumMemberDeclaration(); },
                skip, /*allowTrailingSeparator:*/ true, /*requireOneElement:*/ false,
                /*allowSemicolonAsSeparator:*/ true).GetWithSeparators().Node();
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseAttributeDeclarations(false).Node(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseIdentifierName(ErrorCode::ERR_ConstantExpected); },
    };
    return ops;
}

GreenNode *LanguageParser::ParseConstantFieldDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers,
                                                         SyntaxKind parentKind) {
    auto* declaration = cs_variable_constant_field(this, &UsingParserOps(), &DeclarationParserOps(),
        CurrentArena()->Storage(), attributes.Node(), modifiers.Storage(), static_cast<CsSyntaxKind>(parentKind));
    if (!declaration) throw std::bad_alloc();
    return declaration;
}

GreenNode *LanguageParser::ParseDelegateDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers) {
    const auto saved = _termState;
    ScopeExit restore([&] { _termState = saved; });
    auto* declaration = cs_variable_delegate(this, &UsingParserOps(), &DeclarationParserOps(),
                                              CurrentArena()->Storage(), attributes.Node(), modifiers.Storage());
    if (!declaration) throw std::bad_alloc();
    return declaration;
}

GreenNode *LanguageParser::ParseEnumDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers) {
    auto* declaration = cs_variable_enum(this, &UsingParserOps(), &DeclarationParserOps(),
                                          CurrentArena()->Storage(), attributes.Node(), modifiers.Storage());
    if (!declaration) throw std::bad_alloc();
    return declaration;
}

GreenNode *LanguageParser::ParseEnumMemberDeclaration() {
    return cs_variable_enum_member(this, &UsingParserOps(), &DeclarationParserOps());
}

bool LanguageParser::IsPossibleEnumMemberDeclaration() {
    return this->CurrentToken()->kind == SyntaxKind::OpenBracketToken || this->IsTrueIdentifier();
}

bool LanguageParser::IsDotOrColonColon() {
    return cs_name_separator(static_cast<CsSyntaxKind>(CurrentToken()->kind));
}

// This is public and parses open types. You probably don't want to use it.
GreenNode *LanguageParser::ParseName() { return this->ParseQualifiedName(); }

const CsNameParserOps& LanguageParser::NameParserOps() {
    static const CsNameParserOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->IsPartialMember(); },
        [](void* data, GreenNode* token) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.IsInQuery() && p.IsTokenQueryContextualKeyword(token);
        },
        [](void* data, GreenNode* node, uint16_t code, const GreenNode* unexpected) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto error = static_cast<ErrorCode>(code);
            return unexpected ? p.AddError(node, error, {unexpected->Text_()}) : p.AddError(node, error);
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto saved = p._termState;
            p._termState = TerminatorState::IsEndOfTypeArgumentList;
            ScopeExit restore([&] { p._termState = saved; });
            return p.ParseAttributeDeclarations(false).Node();
        },
        [](void* data, GreenNode** open) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto saved = p._termState;
            p._termState |= TerminatorState::IsEndOfTypeParameterList;
            ScopeExit restore([&] { p._termState = saved; });
            const SkipBadTokensFn skip = [](LanguageParser* self, GreenNode*& opener, SyntaxListBuilder items,
                                            SyntaxKind expected, SyntaxKind close) {
                return self->SkipBadSeparatedListTokensWithExpectedKind(
                    opener, items, [](LanguageParser* q) { return q->CurrentToken()->kind != SyntaxKind::CommaToken; },
                    [](LanguageParser* q, SyntaxKind kind) { return q->CurrentToken()->kind == kind; }, expected, close);
            };
            return p.ParseCommaSeparatedSyntaxList(
                *open, SyntaxKind::GreaterThanToken, [](LanguageParser* q) { return q->IsStartOfTypeParameter(); },
                [](LanguageParser* q) { return q->ParseTypeParameter(); }, skip, false, true, false)
                .GetWithSeparators().Node();
        },
    };
    return ops;
}

GreenNode *LanguageParser::CreateMissingIdentifierName() {
    auto* node = cs_name_missing_identifier(CurrentArena()->Storage(), true);
    if (!node) throw std::bad_alloc();
    return node;
}

GreenNode *LanguageParser::CreateMissingIdentifierToken() {
    auto* node = cs_name_missing_identifier(CurrentArena()->Storage(), false);
    if (!node) throw std::bad_alloc();
    return node;
}

bool LanguageParser::IsTrueIdentifier() {
    return cs_name_true_identifier(this, &UsingParserOps(), &NameParserOps());
}

bool LanguageParser::IsTrueIdentifier(GreenNode *token) {
    return cs_name_identifier_token(this, &NameParserOps(), token);
}

GreenNode *LanguageParser::ParseIdentifierName(ErrorCode code) {
    return SyntaxFactory::IdentifierName(ParseIdentifierToken(code));
}

GreenNode *LanguageParser::ParseIdentifierToken(ErrorCode code) {
    auto* token = cs_name_parse_identifier(this, &UsingParserOps(), &NameParserOps(), CurrentArena()->Storage(),
                                           IsInAsync(), static_cast<uint16_t>(code));
    if (!token) throw std::bad_alloc();
    return token;
}

bool LanguageParser::IsCurrentTokenQueryKeywordInQuery() {
    return IsInQuery() && IsCurrentTokenQueryContextualKeyword();
}

bool LanguageParser::IsCurrentTokenPartialKeywordOfPartialMemberOrType() {
    return cs_name_partial_keyword(this, &UsingParserOps(), &NameParserOps());
}

bool LanguageParser::IsCurrentTokenFieldInKeywordContext() {
    return CurrentToken()->contextual_kind == SyntaxKind::FieldKeyword && IsInFieldKeywordContext() &&
           IsFeatureEnabled(/*MessageID.IDS_FeatureFieldKeyword*/);
}

GreenNode *LanguageParser::ParseTypeParameterList() {
    return cs_name_type_parameter_list(this, &UsingParserOps(), &NameParserOps());
}

bool LanguageParser::IsStartOfTypeParameter() {
    return cs_name_type_parameter_start(this, &UsingParserOps(), &NameParserOps());
}

GreenNode *LanguageParser::ParseTypeParameter() {
    auto* node = cs_name_type_parameter(this, &UsingParserOps(), &NameParserOps(), CurrentArena()->Storage());
    if (!node) throw std::bad_alloc();
    return node;
}

const CsQualifiedNameOps& LanguageParser::QualifiedNameOps() {
    static const CsQualifiedNameOps ops{
        [](void* data, uint32_t rawOptions) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto options = static_cast<NameOptions>(rawOptions);
            DisposableResetPoint reset(&p, true);
            const auto kind = p.ScanTypeArgumentList(options);
            return kind == ScanTypeArgumentListKind::DefiniteTypeArgumentList ||
                   (kind == ScanTypeArgumentListKind::PossibleTypeArgumentList && Any(options & NameOptions::InTypeList));
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            auto types = p._pool.AllocateSeparated();
            ScopeExit cleanup([&] { p._pool.Free(types); });
            GreenNode* open;
            GreenNode* close;
            p.ParseTypeArgumentList(open, types, close);
            return SyntaxFactory::TypeArgumentList(open, types.ToList(), close);
        },
        [](void* data, GreenNode* separator) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.ConvertToMissingWithTrailingTrivia(p.AddError(separator, ErrorCode::ERR_UnexpectedAliasedName),
                                                          SyntaxKind::DotToken);
        },
    };
    return ops;
}

GreenNode *LanguageParser::ParseSimpleName(NameOptions options) {
    return cs_name_simple(this, &UsingParserOps(), &QualifiedNameOps(), static_cast<uint32_t>(options));
}

const CsTypeArgumentScanOps& LanguageParser::TypeArgumentScanOps() {
    static_assert(static_cast<int>(ScanTypeFlags::NotType) == CS_SCAN_NOT_TYPE);
    static_assert(static_cast<int>(ScanTypeFlags::MustBeType) == CS_SCAN_MUST_BE_TYPE);
    static_assert(static_cast<int>(ScanTypeFlags::GenericTypeOrMethod) == CS_SCAN_GENERIC_OR_METHOD);
    static_assert(static_cast<int>(ScanTypeFlags::GenericTypeOrExpression) == CS_SCAN_GENERIC_OR_EXPRESSION);
    static_assert(static_cast<int>(ScanTypeFlags::NullableType) == CS_SCAN_NULLABLE);
    static_assert(static_cast<int>(ScanTypeFlags::TupleType) == CS_SCAN_TUPLE);
    static const CsTypeArgumentScanOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->IsOpenName(); },
        [](void* data) {
            GreenNode* ignored;
            return static_cast<CsTypeScan>(static_cast<LanguageParser*>(data)->ScanType(ignored));
        },
    };
    return ops;
}

LanguageParser::ScanTypeArgumentListKind LanguageParser::ScanTypeArgumentList(NameOptions options) {
    static_assert(static_cast<int>(ScanTypeArgumentListKind::NotTypeArgumentList) == CS_ARGS_NO);
    static_assert(static_cast<int>(ScanTypeArgumentListKind::PossibleTypeArgumentList) == CS_ARGS_POSSIBLE);
    static_assert(static_cast<int>(ScanTypeArgumentListKind::DefiniteTypeArgumentList) == CS_ARGS_DEFINITE);
    return static_cast<ScanTypeArgumentListKind>(
        cs_name_scan_arguments(this, &UsingParserOps(), &TypeArgumentScanOps(), static_cast<uint32_t>(options)));
}

LanguageParser::ScanTypeFlags LanguageParser::ScanPossibleTypeArgumentList(GreenNode *&greaterThanToken,
                                                                          bool &isDefinitelyTypeArgumentList) {
    CS_ASSERT(CurrentToken()->kind == SyntaxKind::LessThanToken);
    return static_cast<ScanTypeFlags>(cs_name_scan_possible_arguments(this, &UsingParserOps(), &TypeArgumentScanOps(),
                                                                      &greaterThanToken, &isDefinitelyTypeArgumentList));
}

// ParseInstantiation: Parses the generic argument/parameter parts of the name.
void LanguageParser::ParseTypeArgumentList(GreenNode *&open, SeparatedSyntaxListBuilder types, GreenNode *&close) {
    CS_ASSERT(CurrentToken()->kind == SyntaxKind::LessThanToken);
    static const CsTypeArgumentParserOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->IsOpenName(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsPossibleType(); },
        [](void* data, CsSyntaxBuilder* list) {
            return static_cast<LanguageParser*>(data)->SkipBadTypeArgumentListTokens(
                SyntaxListBuilder(list), SyntaxKind::CommaToken) == PostSkipAction::Abort;
        },
        [](void* data) { return NameParserOps().type_parameter_attributes(data); },
        [](void* data, GreenNode* node, uint16_t code) {
            return static_cast<LanguageParser*>(data)->AddError(node, static_cast<ErrorCode>(code));
        },
        [](void* data, GreenNode* node, GreenNode* skipped) {
            return static_cast<LanguageParser*>(data)->AddLeadingSkippedSyntax(node, skipped);
        },
    };
    if (!cs_name_type_arguments(this, &UsingParserOps(), &ops, CurrentArena()->Storage(), types.Storage(),
                                 &open, &close)) throw std::bad_alloc();
}

LanguageParser::PostSkipAction LanguageParser::SkipBadTypeArgumentListTokens(SeparatedSyntaxListBuilder list, SyntaxKind expected) {
    GreenNode *tmp = nullptr;
    CS_ASSERT(list.Count() > 0);
    return this->SkipBadSeparatedListTokensWithExpectedKind(
        tmp, list,
        [](LanguageParser *p) { return p->CurrentToken()->kind != SyntaxKind::CommaToken && !p->IsPossibleType(); },
        [](LanguageParser *p, SyntaxKind) { return p->CurrentToken()->kind == SyntaxKind::GreaterThanToken; }, expected);
}

bool LanguageParser::IsEndOfTypeArgumentList() { return this->CurrentToken()->kind == SyntaxKind::GreaterThanToken; }

bool LanguageParser::IsOpenName() {
    CS_ASSERT(CurrentToken()->kind == SyntaxKind::LessThanToken);
    return cs_name_open(this, &UsingParserOps());
}

const CsInterfaceNameOps& LanguageParser::InterfaceNameOps() {
    static const CsInterfaceNameOps ops{
        [](void* data, bool operatorContext) {
            auto& p = *static_cast<LanguageParser*>(data);
            DisposableResetPoint reset(&p, true);
            if (operatorContext && p.IsOperatorKeyword()) return false;
            p.ScanNamedTypePart();
            return p.IsDotOrColonColon() || (operatorContext && p.IsOperatorKeyword());
        },
        [](void* data, GreenNode** name, GreenNode** separator) {
            static_cast<LanguageParser*>(data)->AccumulateExplicitInterfaceName(*name, *separator);
        },
        [](void* data) {
            auto& c = *static_cast<InterfaceCheckpoint*>(data);
            c.point = c.parser->GetResetPoint();
        },
        [](void* data) {
            auto& c = *static_cast<InterfaceCheckpoint*>(data);
            c.parser->Reset(*c.point);
        },
        [](void* data, GreenNode* separator) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.ConvertToMissingWithTrailingTrivia(p.AddError(separator, ErrorCode::ERR_AliasQualAsExpression),
                                                          SyntaxKind::DotToken);
        },
        [](void* data, GreenNode* separator) {
            auto& p = *static_cast<LanguageParser*>(data);
            separator = p.WithAdditionalDiagnostics(separator, p.GetExpectedTokenError(
                SyntaxKind::DotToken, separator->kind, separator->GetLeadingTriviaWidth(), separator->Width()));
            return p.ConvertToMissingWithTrailingTrivia(separator, SyntaxKind::DotToken);
        },
        [](void* data, GreenNode* separator) {
            return static_cast<LanguageParser*>(data)->AddError(separator, ErrorCode::ERR_ExplicitEventFieldImpl);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseTypeParameterList(); },
    };
    return ops;
}

void LanguageParser::ParseMemberName(GreenNode *&explicitInterfaceOpt, GreenNode *&identifierOrThisOpt,
                                     GreenNode *&typeParameterListOpt, bool isEvent) {
    InterfaceCheckpoint checkpoint{this, {}};
    ScopeExit release([&] { if (checkpoint.point) Release(*checkpoint.point); });
    cs_name_member(this, &UsingParserOps(), &InterfaceNameOps(), &checkpoint, &explicitInterfaceOpt,
                   &identifierOrThisOpt, &typeParameterListOpt, isEvent);
}

void LanguageParser::AccumulateExplicitInterfaceName(GreenNode *&explicitInterfaceName, GreenNode *&separator) {
    const auto saved = _termState;
    _termState |= TerminatorState::IsEndOfNameInExplicitInterface;
    ScopeExit restore([&] { _termState = saved; });
    if (!cs_name_accumulate(this, &UsingParserOps(), &QualifiedNameOps(), CurrentArena()->Storage(),
                            static_cast<uint32_t>(NameOptions::InTypeList), &explicitInterfaceName, &separator))
        throw std::bad_alloc();
}

/// This is an adjusted version of ParseMemberName.
/// When it returns true, it stops at operator keyword (IsOperatorKeyword).
/// When it returns false, it does not advance in the token stream.
bool LanguageParser::IsOperatorStart(GreenNode *&explicitInterfaceOpt, bool advanceParser) {
    InterfaceCheckpoint checkpoint{this, {}};
    ScopeExit release([&] { if (checkpoint.point) Release(*checkpoint.point); });
    return cs_name_operator_start(this, &UsingParserOps(), &InterfaceNameOps(), &checkpoint,
                                  &explicitInterfaceOpt, advanceParser);
}

GreenNode *LanguageParser::ParseAliasQualifiedName(NameOptions options) {
    auto* name = cs_name_qualified(this, &UsingParserOps(), &QualifiedNameOps(), CurrentArena()->Storage(),
                                   static_cast<uint32_t>(options), true);
    if (!name) throw std::bad_alloc();
    return name;
}

GreenNode *LanguageParser::ParseQualifiedName(NameOptions options) {
    auto* name = cs_name_qualified(this, &UsingParserOps(), &QualifiedNameOps(), CurrentArena()->Storage(),
                                   static_cast<uint32_t>(options), false);
    if (!name) throw std::bad_alloc();
    return name;
}

GreenNode *LanguageParser::ParseQualifiedNameRight(NameOptions options, GreenNode *left, GreenNode *separator) {
    CS_ASSERT(separator->kind == SyntaxKind::DotToken || separator->kind == SyntaxKind::ColonColonToken);
    auto* name = cs_name_qualified_right(this, &UsingParserOps(), &QualifiedNameOps(), CurrentArena()->Storage(),
                                         static_cast<uint32_t>(options), left, separator);
    if (!name) throw std::bad_alloc();
    return name;
}

GreenNode *LanguageParser::ConvertToMissingWithTrailingTrivia(GreenNode *token, SyntaxKind expectedKind) {
    auto newToken = SyntaxFactory::MissingToken(expectedKind);
    newToken = AddTrailingSkippedSyntax(newToken, token);
    return newToken;
}

bool LanguageParser::IsPossibleType() {
    auto tk = this->CurrentToken()->kind;
    return IsPredefinedType(tk) || this->IsTrueIdentifier();
}

LanguageParser::ScanTypeFlags LanguageParser::ScanType(bool forPattern) {
    GreenNode *ignored;
    return ScanType(ignored, forPattern);
}

LanguageParser::ScanTypeFlags LanguageParser::ScanType(GreenNode *&lastTokenOfType, bool forPattern) {
    return ScanType(forPattern ? ParseTypeMode::DefinitePattern : ParseTypeMode::Normal, lastTokenOfType);
}

void LanguageParser::ScanNamedTypePart() {
    GreenNode *ignored;
    ScanNamedTypePart(ignored);
}

const CsSpeculativeTypeOps& LanguageParser::SpeculativeTypeOps() {
    static const CsSpeculativeTypeOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->IsTrueIdentifier(); },
        [](void* data, int* previous) { return static_cast<LanguageParser*>(data)->IsMakingProgress(*previous); },
        [](void* data, GreenNode** last) {
            return static_cast<CsTypeScan>(static_cast<LanguageParser*>(data)->ScanFunctionPointerType(*last));
        },
    };
    return ops;
}

LanguageParser::ScanTypeFlags LanguageParser::ScanNamedTypePart(GreenNode *&lastTokenOfType) {
    return static_cast<ScanTypeFlags>(cs_name_scan_named_part(this, &UsingParserOps(), &TypeArgumentScanOps(),
                                                              &SpeculativeTypeOps(), &lastTokenOfType));
}

LanguageParser::ScanTypeFlags LanguageParser::ScanType(ParseTypeMode mode, GreenNode *&lastTokenOfType) {
    CS_ASSERT(mode != ParseTypeMode::NewExpression);
    return static_cast<ScanTypeFlags>(cs_name_scan_type(this, &UsingParserOps(), &TypeArgumentScanOps(),
        &SpeculativeTypeOps(), static_cast<CsTypeParseMode>(mode), &lastTokenOfType));
}

LanguageParser::ScanTypeFlags LanguageParser::ScanTupleType(GreenNode *&lastTokenOfType) {
    return static_cast<ScanTypeFlags>(cs_name_scan_tuple(this, &UsingParserOps(), &TypeArgumentScanOps(),
                                                         &SpeculativeTypeOps(), &lastTokenOfType));
}

LanguageParser::ScanTypeFlags LanguageParser::ScanFunctionPointerType(GreenNode *&lastTokenOfType) {
    CS_ASSERT(IsFunctionPointerStart());
    const auto saved = _termState;
    struct Context {
        LanguageParser* parser;
        SyntaxListBuilder ignoredModifiers;
    } context{this, {}};
    ScopeExit cleanup([&] {
        _termState = saved;
        if (!context.ignoredModifiers.IsNull()) _pool.Free(context.ignoredModifiers);
    });
    static const CsPointerScanOps ops{
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            GreenNode* trivia = nullptr;
            return p.SkipBadTokensWithExpectedKind(
                       [](LanguageParser* q) { return q->CurrentToken()->kind != SyntaxKind::CommaToken; },
                       [](LanguageParser* q, SyntaxKind) { return q->IsTerminator(); },
                       SyntaxKind::CommaToken, SyntaxKind::None, trivia) == PostSkipAction::Abort;
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            if (c.ignoredModifiers.IsNull()) c.ignoredModifiers = c.parser->_pool.Allocate();
            c.parser->ParseParameterModifiers(c.ignoredModifiers, true, false);
            c.ignoredModifiers.Clear();
            GreenNode* ignored;
            c.parser->ScanType(ignored);
        },
        [](void* data, CsPointerTerminator terminator) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto previous = p._termState;
            switch (terminator) {
            case CS_POINTER_CONVENTION: p._termState |= TerminatorState::IsEndOfFunctionPointerCallingConvention; break;
            case CS_POINTER_PARAMETERS: p._termState |= TerminatorState::IsEndOfFunctionPointerParameterList; break;
            case CS_POINTER_ERRORED_PARAMETERS:
                p._termState |= TerminatorState::IsEndOfFunctionPointerParameterListErrored;
                break;
            }
            return static_cast<uint32_t>(previous);
        },
        [](void* data, uint32_t state) {
            static_cast<LanguageParser*>(data)->_termState = static_cast<TerminatorState>(state);
        },
        [](void* data, CsSyntaxKind kind) {
            return static_cast<LanguageParser*>(data)->EatTokenAsKind(static_cast<SyntaxKind>(kind));
        },
    };
    return static_cast<ScanTypeFlags>(cs_name_scan_pointer(this, &UsingParserOps(), &ops, &context, &lastTokenOfType));
}

bool LanguageParser::IsPredefinedType(SyntaxKind keyword) { return SyntaxFacts::IsPredefinedType(keyword); }

GreenNode *LanguageParser::ParseTypeName() { return ParseType(); }

GreenNode *LanguageParser::ParseTypeOrVoid() {
    if (this->CurrentToken()->kind == SyntaxKind::VoidKeyword && this->PeekToken(1)->kind != SyntaxKind::AsteriskToken) {
        // Must be 'void' type, so create such a type node and return it.
        return SyntaxFactory::PredefinedType(this->EatToken());
    }

    return this->ParseType();
}

GreenNode *LanguageParser::ParseType(ParseTypeMode mode) {
    static_assert(static_cast<int>(ParseTypeMode::Normal) == CS_TYPE_NORMAL);
    static_assert(static_cast<int>(ParseTypeMode::Parameter) == CS_TYPE_PARAMETER);
    static_assert(static_cast<int>(ParseTypeMode::AfterIs) == CS_TYPE_AFTER_IS);
    static_assert(static_cast<int>(ParseTypeMode::DefinitePattern) == CS_TYPE_PATTERN);
    static_assert(static_cast<int>(ParseTypeMode::AfterOut) == CS_TYPE_AFTER_OUT);
    static_assert(static_cast<int>(ParseTypeMode::AfterRef) == CS_TYPE_AFTER_REF);
    static_assert(static_cast<int>(ParseTypeMode::AfterTupleComma) == CS_TYPE_AFTER_TUPLE_COMMA);
    static_assert(static_cast<int>(ParseTypeMode::AsExpression) == CS_TYPE_AS_EXPRESSION);
    static_assert(static_cast<int>(ParseTypeMode::NewExpression) == CS_TYPE_NEW_EXPRESSION);
    static_assert(static_cast<int>(ParseTypeMode::FirstElementOfPossibleTupleLiteral) == CS_TYPE_FIRST_TUPLE_ELEMENT);
    static const CsTypeParserOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->IsTrueIdentifier(); },
        [](void* data, uint32_t options) {
            return static_cast<LanguageParser*>(data)->ParseQualifiedName(static_cast<NameOptions>(options));
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseTupleType(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseFunctionPointerTypeSyntax(); },
        [](void* data, uint16_t code) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.AddError(p.CreateMissingIdentifierName(), static_cast<ErrorCode>(code));
        },
        [](void* data, GreenNode* node, uint16_t code) {
            return static_cast<LanguageParser*>(data)->AddError(node, static_cast<ErrorCode>(code));
        },
        [](void* data, int* previous) { return static_cast<LanguageParser*>(data)->IsMakingProgress(*previous); },
        [](void* data, GreenNode* type, CsTypeParseMode context) {
            return static_cast<LanguageParser*>(data)->TryEatNullableQualifierIfApplicable(
                type, static_cast<ParseTypeMode>(context));
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->PointerTypeModsFollowedByRankAndDimensionSpecifier(); },
        [](void* data, GreenNode* type) {
            auto& p = *static_cast<LanguageParser*>(data);
            auto ranks = p._pool.Allocate();
            ScopeExit cleanup([&] { p._pool.Free(ranks); });
            auto* array = cs_name_array(data, &UsingParserOps(), CurrentArena()->Storage(), ranks.Storage(), type,
                [](void* parser) {
                    bool ignored;
                    return static_cast<LanguageParser*>(parser)->ParseArrayRankSpecifier(ignored);
                });
            if (!array) throw std::bad_alloc();
            return array;
        },
    };
    return cs_name_type(this, &UsingParserOps(), &ops, static_cast<CsTypeParseMode>(mode));
}

GreenNode *LanguageParser::TryEatNullableQualifierIfApplicable(GreenNode *typeParsedSoFar, ParseTypeMode mode) {
    CS_ASSERT(CurrentToken()->kind == SyntaxKind::QuestionToken);
    if (typeParsedSoFar->kind == SyntaxKind::NullableType || typeParsedSoFar->kind == SyntaxKind::PointerType)
        return nullptr;
    DisposableResetPoint checkpoint(this, false);
    static const CsNullableTypeOps ops{
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            DisposableResetPoint reset(&p, true);
            p.ParsePossibleRefExpression();
            return p.CurrentToken()->kind != SyntaxKind::ColonToken;
        },
        [](void* data, GreenNode* token) { return static_cast<LanguageParser*>(data)->IsTrueIdentifier(token); },
        [](void* data) { return static_cast<LanguageParser*>(data)->CanStartExpression(); },
        [](void* data) { static_cast<DisposableResetPoint*>(data)->Reset(); },
    };
    return cs_name_nullable_suffix(this, &UsingParserOps(), &ops, &checkpoint, typeParsedSoFar,
                                   static_cast<CsTypeParseMode>(mode));
}

bool LanguageParser::PointerTypeModsFollowedByRankAndDimensionSpecifier() {
    return cs_name_pointer_array(this, &UsingParserOps());
}

const CsCompositeTypeOps& LanguageParser::CompositeTypeOps() {
    static const CsCompositeTypeOps ops{
        [](void* data, int* previous) { return static_cast<LanguageParser*>(data)->IsMakingProgress(*previous); },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsPossibleExpression(); },
        [](void* data, GreenNode** open, CsSyntaxBuilder* sizes) {
            return static_cast<LanguageParser*>(data)->SkipBadArrayRankSpecifierTokens(
                *open, SyntaxListBuilder(sizes), SyntaxKind::CommaToken) == PostSkipAction::Abort;
        },
        [](void* data, GreenNode* omitted) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.AddError(p.CreateMissingIdentifierName(), 0, omitted->Width(), ErrorCode::ERR_ValueExpected);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsTrueIdentifier(); },
        [](void* data, GreenNode* missing) {
            return static_cast<LanguageParser*>(data)->AddError(missing, ErrorCode::ERR_TupleTooFewElements);
        },
    };
    return ops;
}

GreenNode *LanguageParser::ParseArrayRankSpecifier(bool &sawNonOmittedSize) {
    auto sizes = _pool.AllocateSeparated();
    ScopeExit cleanup([&] { _pool.Free(sizes); });
    auto* node = cs_name_array_rank(this, &UsingParserOps(), &CompositeTypeOps(), CurrentArena()->Storage(),
                                    sizes.Storage(), &sawNonOmittedSize);
    if (!node) throw std::bad_alloc();
    return node;
}

GreenNode *LanguageParser::ParseTupleType() {
    auto elements = _pool.AllocateSeparated();
    ScopeExit cleanup([&] { _pool.Free(elements); });
    auto* node = cs_name_tuple(this, &UsingParserOps(), &CompositeTypeOps(), CurrentArena()->Storage(),
                               elements.Storage());
    if (!node) throw std::bad_alloc();
    return node;
}

LanguageParser::PostSkipAction LanguageParser::SkipBadArrayRankSpecifierTokens(GreenNode *&openBracket, SeparatedSyntaxListBuilder list,
                                                               SyntaxKind expected) {
    return this->SkipBadSeparatedListTokensWithExpectedKind(
        openBracket, list,
        [](LanguageParser *p) { return p->CurrentToken()->kind != SyntaxKind::CommaToken && !p->IsPossibleExpression(); },
        [](LanguageParser *p, SyntaxKind) { return p->CurrentToken()->kind == SyntaxKind::CloseBracketToken; }, expected);
}

GreenNode *LanguageParser::ParseFunctionPointerTypeSyntax() {
    CS_ASSERT(IsFunctionPointerStart());
    const auto saved = _termState;
    auto items = _pool.AllocateSeparated();
    ScopeExit cleanup([&] {
        _termState = saved;
        _pool.Free(items);
    });
    static const CsFunctionPointerOps ops{
        [](void* data, CsSyntaxKind kind) {
            return static_cast<LanguageParser*>(data)->EatTokenAsKind(static_cast<SyntaxKind>(kind));
        },
        [](void* data) {
            return static_cast<LanguageParser*>(data)->CreateMissingToken(SyntaxKind::LessThanToken, SyntaxKind::None);
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            auto modifiers = p._pool.Allocate();
            ScopeExit release([&] { p._pool.Free(modifiers); });
            p.ParseParameterModifiers(modifiers, true, false);
            return modifiers.ToList();
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseTypeOrVoid(); },
        [](void* data, CsSyntaxBuilder* list) {
            auto& p = *static_cast<LanguageParser*>(data);
            GreenNode* opener = nullptr;
            return p.SkipBadSeparatedListTokensWithExpectedKind(
                       opener, SyntaxListBuilder(list),
                       [](LanguageParser* q) { return q->CurrentToken()->kind != SyntaxKind::CommaToken; },
                       [](LanguageParser*, SyntaxKind) { return false; }, SyntaxKind::CommaToken) == PostSkipAction::Abort;
        },
        [](void* data, CsPointerTerminator terminator) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto previous = p._termState;
            switch (terminator) {
            case CS_POINTER_CONVENTION: p._termState |= TerminatorState::IsEndOfFunctionPointerCallingConvention; break;
            case CS_POINTER_PARAMETERS: p._termState |= TerminatorState::IsEndOfFunctionPointerParameterList; break;
            case CS_POINTER_ERRORED_PARAMETERS:
                p._termState |= TerminatorState::IsEndOfFunctionPointerParameterListErrored;
                break;
            }
            return static_cast<uint32_t>(previous);
        },
        [](void* data, uint32_t state) {
            static_cast<LanguageParser*>(data)->_termState = static_cast<TerminatorState>(state);
        },
        [](void* data, GreenNode* list) {
            return static_cast<LanguageParser*>(data)->AddError(list, ErrorCode::ERR_CannotSpecifyManagedWithUnmanagedSpecifiers);
        },
    };
    auto* node = cs_name_function_pointer(this, &UsingParserOps(), &ops, CurrentArena()->Storage(), items.Storage());
    if (!node) throw std::bad_alloc();
    return node;
}

bool LanguageParser::IsFunctionPointerStart() {
    return cs_name_function_pointer_start(this, &UsingParserOps());
}

// We consider both ( and < to be possible starts, in order to make error recovery more graceful
// in the scenario where a user accidentally surrounds their function pointer type list with parens.
bool LanguageParser::IsPossibleFunctionPointerParameterListStart(GreenNode *token) {
    return token->kind == SyntaxKind::LessThanToken || token->kind == SyntaxKind::OpenParenToken;
}

}  // namespace csharp
