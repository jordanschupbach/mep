// mep's C# syntax facts: a translation of Roslyn's SyntaxFacts -- Syntax/SyntaxKindFacts.cs (in its order),
// then Parser/CharacterInfo.cs, Core's UnicodeCharacterUtilities.cs, and the green-token helpers of
// Syntax/SyntaxFacts.cs -- plus .NET's char.GetUnicodeCategory from a generated table.
//
// Roslyn is MIT-licensed: Copyright (c) .NET Foundation and Contributors
// (https://github.com/dotnet/roslyn/blob/main/License.txt).

#include "csharp_syntax.h"

#include "csharp_syntax_kind_facts.h"

#include <vector>

namespace csharp {

namespace {

std::vector<SyntaxKind> CollectKinds(void (*enumerate)(CsFactKindSink, void*)) {
    std::vector<SyntaxKind> result;
    enumerate([](void* context, CsSyntaxKind kind) {
        static_cast<std::vector<SyntaxKind>*>(context)->push_back(static_cast<SyntaxKind>(kind));
    }, &result);
    return result;
}

}  // namespace

namespace SyntaxFacts {


// ---- Syntax/SyntaxKindFacts.cs ----------------------------------------------------------------------------

bool IsKeywordKind(SyntaxKind kind) { return cs_fact_is_keyword_kind(static_cast<CsSyntaxKind>(kind)); }

std::vector<SyntaxKind> GetReservedKeywordKinds() { return CollectKinds(cs_fact_get_reserved_keyword_kinds); }

std::vector<SyntaxKind> GetKeywordKinds() { return CollectKinds(cs_fact_get_keyword_kinds); }

bool IsReservedKeyword(SyntaxKind kind) { return cs_fact_is_reserved_keyword(static_cast<CsSyntaxKind>(kind)); }

bool IsAttributeTargetSpecifier(SyntaxKind kind) { return cs_fact_is_attribute_target_specifier(static_cast<CsSyntaxKind>(kind)); }

bool IsAccessibilityModifier(SyntaxKind kind) { return cs_fact_is_accessibility_modifier(static_cast<CsSyntaxKind>(kind)); }

bool IsPreprocessorKeyword(SyntaxKind kind) { return cs_fact_is_preprocessor_keyword(static_cast<CsSyntaxKind>(kind)); }

/// <summary>
/// Some preprocessor keywords are only keywords when they appear after a
/// hash sign (#).  For these keywords, the lexer will produce tokens with
/// Kind = SyntaxKind::IdentifierToken and ContextualKind set to the keyword
/// SyntaxKind::
/// </summary>
/// <remarks>
/// This wrinkle is specifically not publicly exposed.
/// </remarks>
bool IsPreprocessorContextualKeyword(SyntaxKind kind) { return cs_fact_is_preprocessor_contextual_keyword(static_cast<CsSyntaxKind>(kind)); }

std::vector<SyntaxKind> GetPreprocessorKeywordKinds() { return CollectKinds(cs_fact_get_preprocessor_keyword_kinds); }

bool IsPunctuation(SyntaxKind kind) { return cs_fact_is_punctuation(static_cast<CsSyntaxKind>(kind)); }

bool IsLanguagePunctuation(SyntaxKind kind) { return cs_fact_is_language_punctuation(static_cast<CsSyntaxKind>(kind)); }

bool IsPreprocessorPunctuation(SyntaxKind kind) { return cs_fact_is_preprocessor_punctuation(static_cast<CsSyntaxKind>(kind)); }


std::vector<SyntaxKind> GetPunctuationKinds() { return CollectKinds(cs_fact_get_punctuation_kinds); }

bool IsPunctuationOrKeyword(SyntaxKind kind) { return cs_fact_is_punctuation_or_keyword(static_cast<CsSyntaxKind>(kind)); }

bool IsLiteral(SyntaxKind kind) { return cs_fact_is_literal(static_cast<CsSyntaxKind>(kind)); }

bool IsAnyToken(SyntaxKind kind) { return cs_fact_is_any_token(static_cast<CsSyntaxKind>(kind)); }

bool IsTrivia(SyntaxKind kind) { return cs_fact_is_trivia(static_cast<CsSyntaxKind>(kind)); }

bool IsPreprocessorDirective(SyntaxKind kind) { return cs_fact_is_preprocessor_directive(static_cast<CsSyntaxKind>(kind)); }

bool IsName(SyntaxKind kind) { return cs_fact_is_name(static_cast<CsSyntaxKind>(kind)); }

bool IsPredefinedType(SyntaxKind kind) { return cs_fact_is_predefined_type(static_cast<CsSyntaxKind>(kind)); }

bool IsTypeSyntax(SyntaxKind kind) { return cs_fact_is_type_syntax(static_cast<CsSyntaxKind>(kind)); }

/// <summary>
/// Member declarations that can appear in global code (other than type declarations).
/// </summary>
bool IsGlobalMemberDeclaration(SyntaxKind kind) { return cs_fact_is_global_member_declaration(static_cast<CsSyntaxKind>(kind)); }

bool IsTypeDeclaration(SyntaxKind kind) { return cs_fact_is_type_declaration(static_cast<CsSyntaxKind>(kind)); }

bool IsNamespaceMemberDeclaration(SyntaxKind kind) { return cs_fact_is_namespace_member_declaration(static_cast<CsSyntaxKind>(kind)); }

bool IsAnyUnaryExpression(SyntaxKind token) { return cs_fact_is_any_unary_expression(static_cast<CsSyntaxKind>(token)); }

bool IsPrefixUnaryExpression(SyntaxKind token) { return cs_fact_is_prefix_unary_expression(static_cast<CsSyntaxKind>(token)); }

bool IsPrefixUnaryExpressionOperatorToken(SyntaxKind token) { return cs_fact_is_prefix_unary_expression_operator_token(static_cast<CsSyntaxKind>(token)); }

SyntaxKind GetPrefixUnaryExpression(SyntaxKind token) { return static_cast<SyntaxKind>(cs_fact_get_prefix_unary_expression(static_cast<CsSyntaxKind>(token))); }

bool IsPostfixUnaryExpression(SyntaxKind token) { return cs_fact_is_postfix_unary_expression(static_cast<CsSyntaxKind>(token)); }

bool IsPostfixUnaryExpressionToken(SyntaxKind token) { return cs_fact_is_postfix_unary_expression_token(static_cast<CsSyntaxKind>(token)); }

SyntaxKind GetPostfixUnaryExpression(SyntaxKind token) { return static_cast<SyntaxKind>(cs_fact_get_postfix_unary_expression(static_cast<CsSyntaxKind>(token))); }

bool IsIncrementOrDecrementOperator(SyntaxKind token) { return cs_fact_is_increment_or_decrement_operator(static_cast<CsSyntaxKind>(token)); }

bool IsUnaryOperatorDeclarationToken(SyntaxKind token) { return cs_fact_is_unary_operator_declaration_token(static_cast<CsSyntaxKind>(token)); }

bool IsAnyOverloadableOperator(SyntaxKind kind) { return cs_fact_is_any_overloadable_operator(static_cast<CsSyntaxKind>(kind)); }

bool IsOverloadableBinaryOperator(SyntaxKind kind) { return cs_fact_is_overloadable_binary_operator(static_cast<CsSyntaxKind>(kind)); }

bool IsOverloadableUnaryOperator(SyntaxKind kind) { return cs_fact_is_overloadable_unary_operator(static_cast<CsSyntaxKind>(kind)); }

bool IsOverloadableCompoundAssignmentOperator(SyntaxKind kind) { return cs_fact_is_overloadable_compound_assignment_operator(static_cast<CsSyntaxKind>(kind)); }

bool IsPrimaryFunction(SyntaxKind keyword) { return cs_fact_is_primary_function(static_cast<CsSyntaxKind>(keyword)); }

SyntaxKind GetPrimaryFunction(SyntaxKind keyword) { return static_cast<SyntaxKind>(cs_fact_get_primary_function(static_cast<CsSyntaxKind>(keyword))); }

bool IsLiteralExpression(SyntaxKind token) { return cs_fact_is_literal_expression(static_cast<CsSyntaxKind>(token)); }

SyntaxKind GetLiteralExpression(SyntaxKind token) { return static_cast<SyntaxKind>(cs_fact_get_literal_expression(static_cast<CsSyntaxKind>(token))); }

bool IsInstanceExpression(SyntaxKind token) { return cs_fact_is_instance_expression(static_cast<CsSyntaxKind>(token)); }

SyntaxKind GetInstanceExpression(SyntaxKind token) { return static_cast<SyntaxKind>(cs_fact_get_instance_expression(static_cast<CsSyntaxKind>(token))); }

bool IsBinaryExpression(SyntaxKind token) { return cs_fact_is_binary_expression(static_cast<CsSyntaxKind>(token)); }

bool IsBinaryExpressionOperatorToken(SyntaxKind token) { return cs_fact_is_binary_expression_operator_token(static_cast<CsSyntaxKind>(token)); }

SyntaxKind GetBinaryExpression(SyntaxKind token) { return static_cast<SyntaxKind>(cs_fact_get_binary_expression(static_cast<CsSyntaxKind>(token))); }

bool IsAssignmentExpression(SyntaxKind kind) { return cs_fact_is_assignment_expression(static_cast<CsSyntaxKind>(kind)); }

bool IsAssignmentExpressionOperatorToken(SyntaxKind token) { return cs_fact_is_assignment_expression_operator_token(static_cast<CsSyntaxKind>(token)); }

SyntaxKind GetAssignmentExpression(SyntaxKind token) { return static_cast<SyntaxKind>(cs_fact_get_assignment_expression(static_cast<CsSyntaxKind>(token))); }

SyntaxKind GetCheckStatement(SyntaxKind keyword) { return static_cast<SyntaxKind>(cs_fact_get_check_statement(static_cast<CsSyntaxKind>(keyword))); }

SyntaxKind GetAccessorDeclarationKind(SyntaxKind keyword) { return static_cast<SyntaxKind>(cs_fact_get_accessor_declaration_kind(static_cast<CsSyntaxKind>(keyword))); }

bool IsAccessorDeclaration(SyntaxKind kind) { return cs_fact_is_accessor_declaration(static_cast<CsSyntaxKind>(kind)); }

bool IsAccessorDeclarationKeyword(SyntaxKind keyword) { return cs_fact_is_accessor_declaration_keyword(static_cast<CsSyntaxKind>(keyword)); }

SyntaxKind GetSwitchLabelKind(SyntaxKind keyword) { return static_cast<SyntaxKind>(cs_fact_get_switch_label_kind(static_cast<CsSyntaxKind>(keyword))); }

SyntaxKind GetBaseTypeDeclarationKind(SyntaxKind kind) { return static_cast<SyntaxKind>(cs_fact_get_base_type_declaration_kind(static_cast<CsSyntaxKind>(kind))); }

SyntaxKind GetTypeDeclarationKind(SyntaxKind kind) { return static_cast<SyntaxKind>(cs_fact_get_type_declaration_kind(static_cast<CsSyntaxKind>(kind))); }

SyntaxKind GetKeywordKind(Text text) {
    return static_cast<SyntaxKind>(cs_fact_keyword(text.data(), text.size()));
}

// GetOperatorKind / IsCheckedOperator (metadata operator names): not ported, semantic-layer only.

SyntaxKind GetPreprocessorKeywordKind(Text text) {
    return static_cast<SyntaxKind>(cs_fact_preprocessor_keyword(text.data(), text.size()));
}

std::vector<SyntaxKind> GetContextualKeywordKinds() { return CollectKinds(cs_fact_get_contextual_keyword_kinds); }

bool IsContextualKeyword(SyntaxKind kind) { return cs_fact_is_contextual_keyword(static_cast<CsSyntaxKind>(kind)); }

bool IsQueryContextualKeyword(SyntaxKind kind) { return cs_fact_is_query_contextual_keyword(static_cast<CsSyntaxKind>(kind)); }

SyntaxKind GetContextualKeywordKind(Text text) {
    return static_cast<SyntaxKind>(cs_fact_contextual_keyword(text.data(), text.size()));
}

Text GetText(SyntaxKind kind) {
    const auto text = cs_fact_kind_text(static_cast<CsSyntaxKind>(kind));
    return text.data ? Text(text.data, text.length) : Text();
}

bool IsTypeParameterVarianceKeyword(SyntaxKind kind) { return cs_fact_is_type_parameter_variance_keyword(static_cast<CsSyntaxKind>(kind)); }

bool IsDocumentationCommentTrivia(SyntaxKind kind) { return cs_fact_is_documentation_comment_trivia(static_cast<CsSyntaxKind>(kind)); }

bool IsHexDigit(char16_t c) { return cs_fact_is_hex_digit(c); }

bool IsBinaryDigit(char16_t c) { return cs_fact_is_binary_digit(c); }

bool IsDecDigit(char16_t c) { return cs_fact_is_dec_digit(c); }

int HexValue(char16_t c) { return cs_fact_hex_value(c); }

int BinaryValue(char16_t c) { return cs_fact_binary_value(c); }

int DecValue(char16_t c) { return cs_fact_dec_value(c); }

bool IsWhitespace(char16_t ch) { return cs_fact_is_whitespace(ch); }

bool IsNewLine(char16_t ch) { return cs_fact_is_new_line(ch); }

bool IsNewLine(char16_t ch1, char16_t ch2) { return cs_fact_is_new_line_pair(ch1, ch2); }

bool IsIdentifierStartCharacter(char16_t ch) { return cs_fact_is_identifier_start_character(ch); }

bool IsIdentifierPartCharacter(char16_t ch) { return cs_fact_is_identifier_part_character(ch); }

bool IsValidIdentifier(Text name) { return cs_fact_is_valid_identifier(name.data(), name.size()); }

bool ContainsDroppedIdentifierCharacters(Text name) { return cs_fact_contains_dropped_identifier_characters(name.data(), name.size()); }

bool IsNonAsciiQuotationMark(char16_t ch) { return cs_fact_is_non_ascii_quotation_mark(ch); }

bool IsLetterChar(int cat) { return cs_fact_is_letter_char(cat); }

bool IsCombiningChar(int cat) { return cs_fact_is_combining_char(cat); }

bool IsDecimalDigitChar(int cat) { return cs_fact_is_decimal_digit_char(cat); }

bool IsConnectingChar(int cat) { return cs_fact_is_connecting_char(cat); }

bool IsFormattingChar(char16_t ch) { return cs_fact_is_formatting_char(ch); }

bool IsFormattingChar(int cat) { return cs_fact_is_formatting_char_category(cat); }

// ---- Syntax/SyntaxFacts.cs (the green-token extension methods the parser uses) ------------------------------

bool IsIdentifierVar(const GreenNode *node)
{
    return cs_fact_is_identifier_var(static_cast<CsSyntaxKind>(node->contextual_kind));
}

bool IsIdentifierVarOrPredefinedType(const GreenNode *node)
{
    return cs_fact_is_identifier_var_or_predefined_type(static_cast<CsSyntaxKind>(node->contextual_kind),
                                                       static_cast<CsSyntaxKind>(node->kind));
}

}  // namespace SyntaxFacts

// ---- .NET's char.GetUnicodeCategory ----------------------------------------------------------------------------

int GetUnicodeCategory(char16_t ch) { return cs_fact_unicode_category(ch); }

}  // namespace csharp
