// mep's C# syntax facts: a translation of Roslyn's SyntaxFacts -- Syntax/SyntaxKindFacts.cs (in its order),
// then Parser/CharacterInfo.cs, Core's UnicodeCharacterUtilities.cs, and the green-token helpers of
// Syntax/SyntaxFacts.cs -- plus .NET's char.GetUnicodeCategory from a generated table.
//
// Roslyn is MIT-licensed: Copyright (c) .NET Foundation and Contributors
// (https://github.com/dotnet/roslyn/blob/main/License.txt).

#include "csharp_syntax_kind_facts.h"

bool cs_fact_is_keyword_kind(CsSyntaxKind kind)
{
    return cs_fact_is_reserved_keyword(kind) || cs_fact_is_contextual_keyword(kind);
}

bool cs_fact_is_reserved_keyword(CsSyntaxKind kind)
{
    return kind >= CS_SYNTAX_KIND_BoolKeyword && kind <= CS_SYNTAX_KIND_ImplicitKeyword;
}

bool cs_fact_is_attribute_target_specifier(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_AssemblyKeyword:
        case CS_SYNTAX_KIND_ModuleKeyword:
        case CS_SYNTAX_KIND_EventKeyword:
        case CS_SYNTAX_KIND_FieldKeyword:
        case CS_SYNTAX_KIND_MethodKeyword:
        case CS_SYNTAX_KIND_ParamKeyword:
        case CS_SYNTAX_KIND_PropertyKeyword:
        case CS_SYNTAX_KIND_ReturnKeyword:
        case CS_SYNTAX_KIND_TypeKeyword:
        case CS_SYNTAX_KIND_TypeVarKeyword:
            return true;
        default:
            return false;
    }
}

bool cs_fact_is_accessibility_modifier(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_PrivateKeyword:
        case CS_SYNTAX_KIND_ProtectedKeyword:
        case CS_SYNTAX_KIND_InternalKeyword:
        case CS_SYNTAX_KIND_PublicKeyword:
            return true;
        default:
            return false;
    }
}

bool cs_fact_is_preprocessor_keyword(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_TrueKeyword:
        case CS_SYNTAX_KIND_FalseKeyword:
        case CS_SYNTAX_KIND_DefaultKeyword:
        case CS_SYNTAX_KIND_IfKeyword:
        case CS_SYNTAX_KIND_ElseKeyword:
        case CS_SYNTAX_KIND_ElifKeyword:
        case CS_SYNTAX_KIND_EndIfKeyword:
        case CS_SYNTAX_KIND_RegionKeyword:
        case CS_SYNTAX_KIND_EndRegionKeyword:
        case CS_SYNTAX_KIND_DefineKeyword:
        case CS_SYNTAX_KIND_UndefKeyword:
        case CS_SYNTAX_KIND_WarningKeyword:
        case CS_SYNTAX_KIND_ErrorKeyword:
        case CS_SYNTAX_KIND_LineKeyword:
        case CS_SYNTAX_KIND_PragmaKeyword:
        case CS_SYNTAX_KIND_HiddenKeyword:
        case CS_SYNTAX_KIND_ChecksumKeyword:
        case CS_SYNTAX_KIND_DisableKeyword:
        case CS_SYNTAX_KIND_RestoreKeyword:
        case CS_SYNTAX_KIND_ReferenceKeyword:
        case CS_SYNTAX_KIND_LoadKeyword:
        case CS_SYNTAX_KIND_NullableKeyword:
        case CS_SYNTAX_KIND_EnableKeyword:
        case CS_SYNTAX_KIND_WarningsKeyword:
        case CS_SYNTAX_KIND_AnnotationsKeyword:
            return true;
        default:
            return false;
    }
}

bool cs_fact_is_preprocessor_contextual_keyword(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_TrueKeyword:
        case CS_SYNTAX_KIND_FalseKeyword:
        case CS_SYNTAX_KIND_DefaultKeyword:
        case CS_SYNTAX_KIND_HiddenKeyword:
        case CS_SYNTAX_KIND_ChecksumKeyword:
        case CS_SYNTAX_KIND_DisableKeyword:
        case CS_SYNTAX_KIND_RestoreKeyword:
        case CS_SYNTAX_KIND_EnableKeyword:
        case CS_SYNTAX_KIND_WarningsKeyword:
        case CS_SYNTAX_KIND_AnnotationsKeyword:
            return false;
        default:
            return cs_fact_is_preprocessor_keyword(kind);
    }
}

bool cs_fact_is_punctuation(CsSyntaxKind kind)
{
    return kind >= CS_SYNTAX_KIND_TildeToken && kind <= CS_SYNTAX_KIND_GreaterThanGreaterThanGreaterThanEqualsToken;
}

bool cs_fact_is_language_punctuation(CsSyntaxKind kind)
{
    return cs_fact_is_punctuation(kind) && !cs_fact_is_preprocessor_keyword(kind) && !cs_fact_is_debugger_special_punctuation(kind);
}

bool cs_fact_is_preprocessor_punctuation(CsSyntaxKind kind)
{
    return kind == CS_SYNTAX_KIND_HashToken;
}

bool cs_fact_is_debugger_special_punctuation(CsSyntaxKind kind)
{
    // TODO: What about u"<>f_AnonymousMethod"? Or u"123#"? What's this used for?
    return kind == CS_SYNTAX_KIND_DollarToken;
}

bool cs_fact_is_punctuation_or_keyword(CsSyntaxKind kind)
{
    return kind >= CS_SYNTAX_KIND_TildeToken && kind <= CS_SYNTAX_KIND_EndOfFileToken;
}

bool cs_fact_is_literal(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_IdentifierToken:
        case CS_SYNTAX_KIND_StringLiteralToken:
        case CS_SYNTAX_KIND_Utf8StringLiteralToken:
        case CS_SYNTAX_KIND_SingleLineRawStringLiteralToken:
        case CS_SYNTAX_KIND_Utf8SingleLineRawStringLiteralToken:
        case CS_SYNTAX_KIND_MultiLineRawStringLiteralToken:
        case CS_SYNTAX_KIND_Utf8MultiLineRawStringLiteralToken:
        case CS_SYNTAX_KIND_CharacterLiteralToken:
        case CS_SYNTAX_KIND_NumericLiteralToken:
        case CS_SYNTAX_KIND_XmlTextLiteralToken:
        case CS_SYNTAX_KIND_XmlTextLiteralNewLineToken:
        case CS_SYNTAX_KIND_XmlEntityLiteralToken:
            return true;
        default:
            return false;
    }
}

bool cs_fact_is_any_token(CsSyntaxKind kind)
{
    if (kind >= CS_SYNTAX_KIND_TildeToken && kind < CS_SYNTAX_KIND_EndOfLineTrivia) return true;
    switch (kind)
    {
        case CS_SYNTAX_KIND_InterpolatedStringToken:
        case CS_SYNTAX_KIND_InterpolatedStringStartToken:
        case CS_SYNTAX_KIND_InterpolatedVerbatimStringStartToken:
        case CS_SYNTAX_KIND_InterpolatedMultiLineRawStringStartToken:
        case CS_SYNTAX_KIND_InterpolatedSingleLineRawStringStartToken:
        case CS_SYNTAX_KIND_InterpolatedStringTextToken:
        case CS_SYNTAX_KIND_InterpolatedStringEndToken:
        case CS_SYNTAX_KIND_InterpolatedRawStringEndToken:
        case CS_SYNTAX_KIND_LoadKeyword:
        case CS_SYNTAX_KIND_NullableKeyword:
        case CS_SYNTAX_KIND_EnableKeyword:
        case CS_SYNTAX_KIND_UnderscoreToken:
        case CS_SYNTAX_KIND_MultiLineRawStringLiteralToken:
        case CS_SYNTAX_KIND_SingleLineRawStringLiteralToken:
            return true;
        default:
            return false;
    }
}

bool cs_fact_is_trivia(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_EndOfLineTrivia:
        case CS_SYNTAX_KIND_WhitespaceTrivia:
        case CS_SYNTAX_KIND_SingleLineCommentTrivia:
        case CS_SYNTAX_KIND_MultiLineCommentTrivia:
        case CS_SYNTAX_KIND_SingleLineDocumentationCommentTrivia:
        case CS_SYNTAX_KIND_MultiLineDocumentationCommentTrivia:
        case CS_SYNTAX_KIND_DisabledTextTrivia:
        case CS_SYNTAX_KIND_DocumentationCommentExteriorTrivia:
        case CS_SYNTAX_KIND_ConflictMarkerTrivia:
            return true;
        default:
            return cs_fact_is_preprocessor_directive(kind);
    }
}

bool cs_fact_is_preprocessor_directive(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_IfDirectiveTrivia:
        case CS_SYNTAX_KIND_ElifDirectiveTrivia:
        case CS_SYNTAX_KIND_ElseDirectiveTrivia:
        case CS_SYNTAX_KIND_EndIfDirectiveTrivia:
        case CS_SYNTAX_KIND_RegionDirectiveTrivia:
        case CS_SYNTAX_KIND_EndRegionDirectiveTrivia:
        case CS_SYNTAX_KIND_DefineDirectiveTrivia:
        case CS_SYNTAX_KIND_UndefDirectiveTrivia:
        case CS_SYNTAX_KIND_ErrorDirectiveTrivia:
        case CS_SYNTAX_KIND_WarningDirectiveTrivia:
        case CS_SYNTAX_KIND_LineDirectiveTrivia:
        case CS_SYNTAX_KIND_LineSpanDirectiveTrivia:
        case CS_SYNTAX_KIND_PragmaWarningDirectiveTrivia:
        case CS_SYNTAX_KIND_PragmaChecksumDirectiveTrivia:
        case CS_SYNTAX_KIND_ReferenceDirectiveTrivia:
        case CS_SYNTAX_KIND_LoadDirectiveTrivia:
        case CS_SYNTAX_KIND_BadDirectiveTrivia:
        case CS_SYNTAX_KIND_ShebangDirectiveTrivia:
        case CS_SYNTAX_KIND_IgnoredDirectiveTrivia:
        case CS_SYNTAX_KIND_NullableDirectiveTrivia:
            return true;
        default:
            return false;
    }
}

bool cs_fact_is_name(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_IdentifierName:
        case CS_SYNTAX_KIND_GenericName:
        case CS_SYNTAX_KIND_QualifiedName:
        case CS_SYNTAX_KIND_AliasQualifiedName:
            return true;
        default:
            return false;
    }
}

bool cs_fact_is_predefined_type(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_BoolKeyword:
        case CS_SYNTAX_KIND_ByteKeyword:
        case CS_SYNTAX_KIND_SByteKeyword:
        case CS_SYNTAX_KIND_IntKeyword:
        case CS_SYNTAX_KIND_UIntKeyword:
        case CS_SYNTAX_KIND_ShortKeyword:
        case CS_SYNTAX_KIND_UShortKeyword:
        case CS_SYNTAX_KIND_LongKeyword:
        case CS_SYNTAX_KIND_ULongKeyword:
        case CS_SYNTAX_KIND_FloatKeyword:
        case CS_SYNTAX_KIND_DoubleKeyword:
        case CS_SYNTAX_KIND_DecimalKeyword:
        case CS_SYNTAX_KIND_StringKeyword:
        case CS_SYNTAX_KIND_CharKeyword:
        case CS_SYNTAX_KIND_ObjectKeyword:
        case CS_SYNTAX_KIND_VoidKeyword:
            return true;
        default:
            return false;
    }
}

bool cs_fact_is_type_syntax(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_ArrayType:
        case CS_SYNTAX_KIND_PointerType:
        case CS_SYNTAX_KIND_NullableType:
        case CS_SYNTAX_KIND_PredefinedType:
        case CS_SYNTAX_KIND_TupleType:
        case CS_SYNTAX_KIND_FunctionPointerType:
            return true;
        default:
            return cs_fact_is_name(kind);
    }
}

bool cs_fact_is_global_member_declaration(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_GlobalStatement:
        case CS_SYNTAX_KIND_FieldDeclaration:
        case CS_SYNTAX_KIND_MethodDeclaration:
        case CS_SYNTAX_KIND_PropertyDeclaration:
        case CS_SYNTAX_KIND_EventDeclaration:
        case CS_SYNTAX_KIND_EventFieldDeclaration:
            return true;
        default:
            break;
    }
    return false;
}

bool cs_fact_is_type_declaration(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_ClassDeclaration:
        case CS_SYNTAX_KIND_StructDeclaration:
        case CS_SYNTAX_KIND_UnionDeclaration:
        case CS_SYNTAX_KIND_InterfaceDeclaration:
        case CS_SYNTAX_KIND_DelegateDeclaration:
        case CS_SYNTAX_KIND_EnumDeclaration:
        case CS_SYNTAX_KIND_RecordDeclaration:
        case CS_SYNTAX_KIND_RecordStructDeclaration:
        case CS_SYNTAX_KIND_ExtensionBlockDeclaration:
            return true;

        default:
            return false;
    }
}

bool cs_fact_is_namespace_member_declaration(CsSyntaxKind kind)
{
    return cs_fact_is_type_declaration(kind) ||
           kind == CS_SYNTAX_KIND_NamespaceDeclaration ||
           kind == CS_SYNTAX_KIND_FileScopedNamespaceDeclaration;
}

bool cs_fact_is_any_unary_expression(CsSyntaxKind token)
{
    return cs_fact_is_prefix_unary_expression(token) || cs_fact_is_postfix_unary_expression(token);
}

bool cs_fact_is_prefix_unary_expression(CsSyntaxKind token)
{
    return cs_fact_get_prefix_unary_expression(token) != CS_SYNTAX_KIND_None;
}

bool cs_fact_is_prefix_unary_expression_operator_token(CsSyntaxKind token)
{
    return cs_fact_get_prefix_unary_expression(token) != CS_SYNTAX_KIND_None;
}

CsSyntaxKind cs_fact_get_prefix_unary_expression(CsSyntaxKind token)
{
    switch (token)
    {
        case CS_SYNTAX_KIND_PlusToken:
            return CS_SYNTAX_KIND_UnaryPlusExpression;
        case CS_SYNTAX_KIND_MinusToken:
            return CS_SYNTAX_KIND_UnaryMinusExpression;
        case CS_SYNTAX_KIND_TildeToken:
            return CS_SYNTAX_KIND_BitwiseNotExpression;
        case CS_SYNTAX_KIND_ExclamationToken:
            return CS_SYNTAX_KIND_LogicalNotExpression;
        case CS_SYNTAX_KIND_PlusPlusToken:
            return CS_SYNTAX_KIND_PreIncrementExpression;
        case CS_SYNTAX_KIND_MinusMinusToken:
            return CS_SYNTAX_KIND_PreDecrementExpression;
        case CS_SYNTAX_KIND_AmpersandToken:
            return CS_SYNTAX_KIND_AddressOfExpression;
        case CS_SYNTAX_KIND_AsteriskToken:
            return CS_SYNTAX_KIND_PointerIndirectionExpression;
        case CS_SYNTAX_KIND_CaretToken:
            return CS_SYNTAX_KIND_IndexExpression;
        default:
            return CS_SYNTAX_KIND_None;
    }
}

bool cs_fact_is_postfix_unary_expression(CsSyntaxKind token)
{
    return cs_fact_get_postfix_unary_expression(token) != CS_SYNTAX_KIND_None;
}

bool cs_fact_is_postfix_unary_expression_token(CsSyntaxKind token)
{
    return cs_fact_get_postfix_unary_expression(token) != CS_SYNTAX_KIND_None;
}

CsSyntaxKind cs_fact_get_postfix_unary_expression(CsSyntaxKind token)
{
    switch (token)
    {
        case CS_SYNTAX_KIND_PlusPlusToken:
            return CS_SYNTAX_KIND_PostIncrementExpression;
        case CS_SYNTAX_KIND_MinusMinusToken:
            return CS_SYNTAX_KIND_PostDecrementExpression;
        case CS_SYNTAX_KIND_ExclamationToken:
            return CS_SYNTAX_KIND_SuppressNullableWarningExpression;
        default:
            return CS_SYNTAX_KIND_None;
    }
}

bool cs_fact_is_increment_or_decrement_operator(CsSyntaxKind token)
{
    switch (token)
    {
        case CS_SYNTAX_KIND_PlusPlusToken:
        case CS_SYNTAX_KIND_MinusMinusToken:
            return true;
        default:
            return false;
    }
}

bool cs_fact_is_unary_operator_declaration_token(CsSyntaxKind token)
{
    return cs_fact_is_prefix_unary_expression_operator_token(token) ||
           token == CS_SYNTAX_KIND_TrueKeyword ||
           token == CS_SYNTAX_KIND_FalseKeyword;
}

bool cs_fact_is_any_overloadable_operator(CsSyntaxKind kind)
{
    return cs_fact_is_overloadable_binary_operator(kind) ||
           cs_fact_is_overloadable_unary_operator(kind) ||
           cs_fact_is_overloadable_compound_assignment_operator(kind);
}

bool cs_fact_is_overloadable_binary_operator(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_PlusToken:
        case CS_SYNTAX_KIND_MinusToken:
        case CS_SYNTAX_KIND_AsteriskToken:
        case CS_SYNTAX_KIND_SlashToken:
        case CS_SYNTAX_KIND_PercentToken:
        case CS_SYNTAX_KIND_CaretToken:
        case CS_SYNTAX_KIND_AmpersandToken:
        case CS_SYNTAX_KIND_BarToken:
        case CS_SYNTAX_KIND_EqualsEqualsToken:
        case CS_SYNTAX_KIND_LessThanToken:
        case CS_SYNTAX_KIND_LessThanEqualsToken:
        case CS_SYNTAX_KIND_LessThanLessThanToken:
        case CS_SYNTAX_KIND_GreaterThanToken:
        case CS_SYNTAX_KIND_GreaterThanEqualsToken:
        case CS_SYNTAX_KIND_GreaterThanGreaterThanToken:
        case CS_SYNTAX_KIND_GreaterThanGreaterThanGreaterThanToken:
        case CS_SYNTAX_KIND_ExclamationEqualsToken:
            return true;
        default:
            return false;
    }
}

bool cs_fact_is_overloadable_unary_operator(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_PlusToken:
        case CS_SYNTAX_KIND_MinusToken:
        case CS_SYNTAX_KIND_TildeToken:
        case CS_SYNTAX_KIND_ExclamationToken:
        case CS_SYNTAX_KIND_PlusPlusToken:
        case CS_SYNTAX_KIND_MinusMinusToken:
        case CS_SYNTAX_KIND_TrueKeyword:
        case CS_SYNTAX_KIND_FalseKeyword:
            return true;
        default:
            return false;
    }
}

bool cs_fact_is_overloadable_compound_assignment_operator(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_PlusEqualsToken:
        case CS_SYNTAX_KIND_MinusEqualsToken:
        case CS_SYNTAX_KIND_AsteriskEqualsToken:
        case CS_SYNTAX_KIND_SlashEqualsToken:
        case CS_SYNTAX_KIND_PercentEqualsToken:
        case CS_SYNTAX_KIND_AmpersandEqualsToken:
        case CS_SYNTAX_KIND_BarEqualsToken:
        case CS_SYNTAX_KIND_CaretEqualsToken:
        case CS_SYNTAX_KIND_LessThanLessThanEqualsToken:
        case CS_SYNTAX_KIND_GreaterThanGreaterThanEqualsToken:
        case CS_SYNTAX_KIND_GreaterThanGreaterThanGreaterThanEqualsToken:
            return true;
        default:
            return false;
    }
}

bool cs_fact_is_primary_function(CsSyntaxKind keyword)
{
    return cs_fact_get_primary_function(keyword) != CS_SYNTAX_KIND_None;
}

CsSyntaxKind cs_fact_get_primary_function(CsSyntaxKind keyword)
{
    switch (keyword)
    {
        case CS_SYNTAX_KIND_MakeRefKeyword:
            return CS_SYNTAX_KIND_MakeRefExpression;
        case CS_SYNTAX_KIND_RefTypeKeyword:
            return CS_SYNTAX_KIND_RefTypeExpression;
        case CS_SYNTAX_KIND_RefValueKeyword:
            return CS_SYNTAX_KIND_RefValueExpression;
        case CS_SYNTAX_KIND_CheckedKeyword:
            return CS_SYNTAX_KIND_CheckedExpression;
        case CS_SYNTAX_KIND_UncheckedKeyword:
            return CS_SYNTAX_KIND_UncheckedExpression;
        case CS_SYNTAX_KIND_DefaultKeyword:
            return CS_SYNTAX_KIND_DefaultExpression;
        case CS_SYNTAX_KIND_TypeOfKeyword:
            return CS_SYNTAX_KIND_TypeOfExpression;
        case CS_SYNTAX_KIND_SizeOfKeyword:
            return CS_SYNTAX_KIND_SizeOfExpression;
        default:
            return CS_SYNTAX_KIND_None;
    }
}

bool cs_fact_is_literal_expression(CsSyntaxKind token)
{
    return cs_fact_get_literal_expression(token) != CS_SYNTAX_KIND_None;
}

CsSyntaxKind cs_fact_get_literal_expression(CsSyntaxKind token)
{
    switch (token)
    {
        case CS_SYNTAX_KIND_StringLiteralToken:
            return CS_SYNTAX_KIND_StringLiteralExpression;
        case CS_SYNTAX_KIND_Utf8StringLiteralToken:
            return CS_SYNTAX_KIND_Utf8StringLiteralExpression;
        case CS_SYNTAX_KIND_SingleLineRawStringLiteralToken:
            return CS_SYNTAX_KIND_StringLiteralExpression;
        case CS_SYNTAX_KIND_Utf8SingleLineRawStringLiteralToken:
            return CS_SYNTAX_KIND_Utf8StringLiteralExpression;
        case CS_SYNTAX_KIND_MultiLineRawStringLiteralToken:
            return CS_SYNTAX_KIND_StringLiteralExpression;
        case CS_SYNTAX_KIND_Utf8MultiLineRawStringLiteralToken:
            return CS_SYNTAX_KIND_Utf8StringLiteralExpression;
        case CS_SYNTAX_KIND_CharacterLiteralToken:
            return CS_SYNTAX_KIND_CharacterLiteralExpression;
        case CS_SYNTAX_KIND_NumericLiteralToken:
            return CS_SYNTAX_KIND_NumericLiteralExpression;
        case CS_SYNTAX_KIND_NullKeyword:
            return CS_SYNTAX_KIND_NullLiteralExpression;
        case CS_SYNTAX_KIND_TrueKeyword:
            return CS_SYNTAX_KIND_TrueLiteralExpression;
        case CS_SYNTAX_KIND_FalseKeyword:
            return CS_SYNTAX_KIND_FalseLiteralExpression;
        case CS_SYNTAX_KIND_ArgListKeyword:
            return CS_SYNTAX_KIND_ArgListExpression;
        default:
            return CS_SYNTAX_KIND_None;
    }
}

bool cs_fact_is_instance_expression(CsSyntaxKind token)
{
    return cs_fact_get_instance_expression(token) != CS_SYNTAX_KIND_None;
}

CsSyntaxKind cs_fact_get_instance_expression(CsSyntaxKind token)
{
    switch (token)
    {
        case CS_SYNTAX_KIND_ThisKeyword:
            return CS_SYNTAX_KIND_ThisExpression;
        case CS_SYNTAX_KIND_BaseKeyword:
            return CS_SYNTAX_KIND_BaseExpression;
        default:
            return CS_SYNTAX_KIND_None;
    }
}

bool cs_fact_is_binary_expression(CsSyntaxKind token)
{
    return cs_fact_get_binary_expression(token) != CS_SYNTAX_KIND_None;
}

bool cs_fact_is_binary_expression_operator_token(CsSyntaxKind token)
{
    return cs_fact_get_binary_expression(token) != CS_SYNTAX_KIND_None;
}

CsSyntaxKind cs_fact_get_binary_expression(CsSyntaxKind token)
{
    switch (token)
    {
        case CS_SYNTAX_KIND_QuestionQuestionToken:
            return CS_SYNTAX_KIND_CoalesceExpression;
        case CS_SYNTAX_KIND_IsKeyword:
            return CS_SYNTAX_KIND_IsExpression;
        case CS_SYNTAX_KIND_AsKeyword:
            return CS_SYNTAX_KIND_AsExpression;
        case CS_SYNTAX_KIND_BarToken:
            return CS_SYNTAX_KIND_BitwiseOrExpression;
        case CS_SYNTAX_KIND_CaretToken:
            return CS_SYNTAX_KIND_ExclusiveOrExpression;
        case CS_SYNTAX_KIND_AmpersandToken:
            return CS_SYNTAX_KIND_BitwiseAndExpression;
        case CS_SYNTAX_KIND_EqualsEqualsToken:
            return CS_SYNTAX_KIND_EqualsExpression;
        case CS_SYNTAX_KIND_ExclamationEqualsToken:
            return CS_SYNTAX_KIND_NotEqualsExpression;
        case CS_SYNTAX_KIND_LessThanToken:
            return CS_SYNTAX_KIND_LessThanExpression;
        case CS_SYNTAX_KIND_LessThanEqualsToken:
            return CS_SYNTAX_KIND_LessThanOrEqualExpression;
        case CS_SYNTAX_KIND_GreaterThanToken:
            return CS_SYNTAX_KIND_GreaterThanExpression;
        case CS_SYNTAX_KIND_GreaterThanEqualsToken:
            return CS_SYNTAX_KIND_GreaterThanOrEqualExpression;
        case CS_SYNTAX_KIND_LessThanLessThanToken:
            return CS_SYNTAX_KIND_LeftShiftExpression;
        case CS_SYNTAX_KIND_GreaterThanGreaterThanToken:
            return CS_SYNTAX_KIND_RightShiftExpression;
        case CS_SYNTAX_KIND_GreaterThanGreaterThanGreaterThanToken:
            return CS_SYNTAX_KIND_UnsignedRightShiftExpression;
        case CS_SYNTAX_KIND_PlusToken:
            return CS_SYNTAX_KIND_AddExpression;
        case CS_SYNTAX_KIND_MinusToken:
            return CS_SYNTAX_KIND_SubtractExpression;
        case CS_SYNTAX_KIND_AsteriskToken:
            return CS_SYNTAX_KIND_MultiplyExpression;
        case CS_SYNTAX_KIND_SlashToken:
            return CS_SYNTAX_KIND_DivideExpression;
        case CS_SYNTAX_KIND_PercentToken:
            return CS_SYNTAX_KIND_ModuloExpression;
        case CS_SYNTAX_KIND_AmpersandAmpersandToken:
            return CS_SYNTAX_KIND_LogicalAndExpression;
        case CS_SYNTAX_KIND_BarBarToken:
            return CS_SYNTAX_KIND_LogicalOrExpression;
        default:
            return CS_SYNTAX_KIND_None;
    }
}

bool cs_fact_is_assignment_expression(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_CoalesceAssignmentExpression:
        case CS_SYNTAX_KIND_OrAssignmentExpression:
        case CS_SYNTAX_KIND_AndAssignmentExpression:
        case CS_SYNTAX_KIND_ExclusiveOrAssignmentExpression:
        case CS_SYNTAX_KIND_LeftShiftAssignmentExpression:
        case CS_SYNTAX_KIND_RightShiftAssignmentExpression:
        case CS_SYNTAX_KIND_UnsignedRightShiftAssignmentExpression:
        case CS_SYNTAX_KIND_AddAssignmentExpression:
        case CS_SYNTAX_KIND_SubtractAssignmentExpression:
        case CS_SYNTAX_KIND_MultiplyAssignmentExpression:
        case CS_SYNTAX_KIND_DivideAssignmentExpression:
        case CS_SYNTAX_KIND_ModuloAssignmentExpression:
        case CS_SYNTAX_KIND_SimpleAssignmentExpression:
            return true;
        default:
            return false;
    }
}

bool cs_fact_is_assignment_expression_operator_token(CsSyntaxKind token)
{
    switch (token)
    {
        case CS_SYNTAX_KIND_QuestionQuestionEqualsToken:
        case CS_SYNTAX_KIND_BarEqualsToken:
        case CS_SYNTAX_KIND_AmpersandEqualsToken:
        case CS_SYNTAX_KIND_CaretEqualsToken:
        case CS_SYNTAX_KIND_LessThanLessThanEqualsToken:
        case CS_SYNTAX_KIND_GreaterThanGreaterThanEqualsToken:
        case CS_SYNTAX_KIND_GreaterThanGreaterThanGreaterThanEqualsToken:
        case CS_SYNTAX_KIND_PlusEqualsToken:
        case CS_SYNTAX_KIND_MinusEqualsToken:
        case CS_SYNTAX_KIND_AsteriskEqualsToken:
        case CS_SYNTAX_KIND_SlashEqualsToken:
        case CS_SYNTAX_KIND_PercentEqualsToken:
        case CS_SYNTAX_KIND_EqualsToken:
            return true;
        default:
            return false;
    }
}

CsSyntaxKind cs_fact_get_assignment_expression(CsSyntaxKind token)
{
    switch (token)
    {
        case CS_SYNTAX_KIND_BarEqualsToken:
            return CS_SYNTAX_KIND_OrAssignmentExpression;
        case CS_SYNTAX_KIND_AmpersandEqualsToken:
            return CS_SYNTAX_KIND_AndAssignmentExpression;
        case CS_SYNTAX_KIND_CaretEqualsToken:
            return CS_SYNTAX_KIND_ExclusiveOrAssignmentExpression;
        case CS_SYNTAX_KIND_LessThanLessThanEqualsToken:
            return CS_SYNTAX_KIND_LeftShiftAssignmentExpression;
        case CS_SYNTAX_KIND_GreaterThanGreaterThanEqualsToken:
            return CS_SYNTAX_KIND_RightShiftAssignmentExpression;
        case CS_SYNTAX_KIND_GreaterThanGreaterThanGreaterThanEqualsToken:
            return CS_SYNTAX_KIND_UnsignedRightShiftAssignmentExpression;
        case CS_SYNTAX_KIND_PlusEqualsToken:
            return CS_SYNTAX_KIND_AddAssignmentExpression;
        case CS_SYNTAX_KIND_MinusEqualsToken:
            return CS_SYNTAX_KIND_SubtractAssignmentExpression;
        case CS_SYNTAX_KIND_AsteriskEqualsToken:
            return CS_SYNTAX_KIND_MultiplyAssignmentExpression;
        case CS_SYNTAX_KIND_SlashEqualsToken:
            return CS_SYNTAX_KIND_DivideAssignmentExpression;
        case CS_SYNTAX_KIND_PercentEqualsToken:
            return CS_SYNTAX_KIND_ModuloAssignmentExpression;
        case CS_SYNTAX_KIND_EqualsToken:
            return CS_SYNTAX_KIND_SimpleAssignmentExpression;
        case CS_SYNTAX_KIND_QuestionQuestionEqualsToken:
            return CS_SYNTAX_KIND_CoalesceAssignmentExpression;
        default:
            return CS_SYNTAX_KIND_None;
    }
}

CsSyntaxKind cs_fact_get_check_statement(CsSyntaxKind keyword)
{
    switch (keyword)
    {
        case CS_SYNTAX_KIND_CheckedKeyword:
            return CS_SYNTAX_KIND_CheckedStatement;
        case CS_SYNTAX_KIND_UncheckedKeyword:
            return CS_SYNTAX_KIND_UncheckedStatement;
        default:
            return CS_SYNTAX_KIND_None;
    }
}

CsSyntaxKind cs_fact_get_accessor_declaration_kind(CsSyntaxKind keyword)
{
    switch (keyword)
    {
        case CS_SYNTAX_KIND_GetKeyword:
            return CS_SYNTAX_KIND_GetAccessorDeclaration;
        case CS_SYNTAX_KIND_SetKeyword:
            return CS_SYNTAX_KIND_SetAccessorDeclaration;
        case CS_SYNTAX_KIND_InitKeyword:
            return CS_SYNTAX_KIND_InitAccessorDeclaration;
        case CS_SYNTAX_KIND_AddKeyword:
            return CS_SYNTAX_KIND_AddAccessorDeclaration;
        case CS_SYNTAX_KIND_RemoveKeyword:
            return CS_SYNTAX_KIND_RemoveAccessorDeclaration;
        default:
            return CS_SYNTAX_KIND_None;
    }
}

bool cs_fact_is_accessor_declaration(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_GetAccessorDeclaration:
        case CS_SYNTAX_KIND_SetAccessorDeclaration:
        case CS_SYNTAX_KIND_InitAccessorDeclaration:
        case CS_SYNTAX_KIND_AddAccessorDeclaration:
        case CS_SYNTAX_KIND_RemoveAccessorDeclaration:
            return true;
        default:
            return false;
    }
}

bool cs_fact_is_accessor_declaration_keyword(CsSyntaxKind keyword)
{
    switch (keyword)
    {
        case CS_SYNTAX_KIND_GetKeyword:
        case CS_SYNTAX_KIND_SetKeyword:
        case CS_SYNTAX_KIND_InitKeyword:
        case CS_SYNTAX_KIND_AddKeyword:
        case CS_SYNTAX_KIND_RemoveKeyword:
            return true;
        default:
            return false;
    }
}

CsSyntaxKind cs_fact_get_switch_label_kind(CsSyntaxKind keyword)
{
    switch (keyword)
    {
        case CS_SYNTAX_KIND_CaseKeyword:
            return CS_SYNTAX_KIND_CaseSwitchLabel;
        case CS_SYNTAX_KIND_DefaultKeyword:
            return CS_SYNTAX_KIND_DefaultSwitchLabel;
        default:
            return CS_SYNTAX_KIND_None;
    }
}

CsSyntaxKind cs_fact_get_base_type_declaration_kind(CsSyntaxKind kind)
{
    return kind == CS_SYNTAX_KIND_EnumKeyword ? CS_SYNTAX_KIND_EnumDeclaration : cs_fact_get_type_declaration_kind(kind);
}

CsSyntaxKind cs_fact_get_type_declaration_kind(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_ClassKeyword:
            return CS_SYNTAX_KIND_ClassDeclaration;
        case CS_SYNTAX_KIND_StructKeyword:
            return CS_SYNTAX_KIND_StructDeclaration;
        case CS_SYNTAX_KIND_UnionKeyword:
            return CS_SYNTAX_KIND_UnionDeclaration;
        case CS_SYNTAX_KIND_InterfaceKeyword:
            return CS_SYNTAX_KIND_InterfaceDeclaration;
        case CS_SYNTAX_KIND_RecordKeyword:
            return CS_SYNTAX_KIND_RecordDeclaration;
        case CS_SYNTAX_KIND_ExtensionKeyword:
            return CS_SYNTAX_KIND_ExtensionBlockDeclaration;
        default:
            return CS_SYNTAX_KIND_None;
    }
}

bool cs_fact_is_contextual_keyword(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_YieldKeyword:
        case CS_SYNTAX_KIND_PartialKeyword:
        case CS_SYNTAX_KIND_FromKeyword:
        case CS_SYNTAX_KIND_GroupKeyword:
        case CS_SYNTAX_KIND_JoinKeyword:
        case CS_SYNTAX_KIND_IntoKeyword:
        case CS_SYNTAX_KIND_LetKeyword:
        case CS_SYNTAX_KIND_ByKeyword:
        case CS_SYNTAX_KIND_WhereKeyword:
        case CS_SYNTAX_KIND_SelectKeyword:
        case CS_SYNTAX_KIND_GetKeyword:
        case CS_SYNTAX_KIND_SetKeyword:
        case CS_SYNTAX_KIND_AddKeyword:
        case CS_SYNTAX_KIND_RemoveKeyword:
        case CS_SYNTAX_KIND_OrderByKeyword:
        case CS_SYNTAX_KIND_AliasKeyword:
        case CS_SYNTAX_KIND_OnKeyword:
        case CS_SYNTAX_KIND_EqualsKeyword:
        case CS_SYNTAX_KIND_AscendingKeyword:
        case CS_SYNTAX_KIND_DescendingKeyword:
        case CS_SYNTAX_KIND_AssemblyKeyword:
        case CS_SYNTAX_KIND_ModuleKeyword:
        case CS_SYNTAX_KIND_TypeKeyword:
        case CS_SYNTAX_KIND_GlobalKeyword:
        case CS_SYNTAX_KIND_FieldKeyword:
        case CS_SYNTAX_KIND_MethodKeyword:
        case CS_SYNTAX_KIND_ParamKeyword:
        case CS_SYNTAX_KIND_PropertyKeyword:
        case CS_SYNTAX_KIND_TypeVarKeyword:
        case CS_SYNTAX_KIND_NameOfKeyword:
        case CS_SYNTAX_KIND_AsyncKeyword:
        case CS_SYNTAX_KIND_AwaitKeyword:
        case CS_SYNTAX_KIND_WhenKeyword:
        case CS_SYNTAX_KIND_UnderscoreToken:
        case CS_SYNTAX_KIND_VarKeyword:
        case CS_SYNTAX_KIND_OrKeyword:
        case CS_SYNTAX_KIND_AndKeyword:
        case CS_SYNTAX_KIND_NotKeyword:
        case CS_SYNTAX_KIND_WithKeyword:
        case CS_SYNTAX_KIND_InitKeyword:
        case CS_SYNTAX_KIND_RecordKeyword:
        case CS_SYNTAX_KIND_ManagedKeyword:
        case CS_SYNTAX_KIND_UnmanagedKeyword:
        case CS_SYNTAX_KIND_RequiredKeyword:
        case CS_SYNTAX_KIND_ScopedKeyword:
        case CS_SYNTAX_KIND_FileKeyword:
        case CS_SYNTAX_KIND_AllowsKeyword:
        case CS_SYNTAX_KIND_ExtensionKeyword:
        case CS_SYNTAX_KIND_UnionKeyword:
            return true;
        default:
            return false;
    }
}

bool cs_fact_is_query_contextual_keyword(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_FromKeyword:
        case CS_SYNTAX_KIND_WhereKeyword:
        case CS_SYNTAX_KIND_SelectKeyword:
        case CS_SYNTAX_KIND_GroupKeyword:
        case CS_SYNTAX_KIND_IntoKeyword:
        case CS_SYNTAX_KIND_OrderByKeyword:
        case CS_SYNTAX_KIND_JoinKeyword:
        case CS_SYNTAX_KIND_LetKeyword:
        case CS_SYNTAX_KIND_OnKeyword:
        case CS_SYNTAX_KIND_EqualsKeyword:
        case CS_SYNTAX_KIND_ByKeyword:
        case CS_SYNTAX_KIND_AscendingKeyword:
        case CS_SYNTAX_KIND_DescendingKeyword:
            return true;
        default:
            return false;
    }
}

bool cs_fact_is_type_parameter_variance_keyword(CsSyntaxKind kind)
{
    return kind == CS_SYNTAX_KIND_OutKeyword || kind == CS_SYNTAX_KIND_InKeyword;
}

bool cs_fact_is_documentation_comment_trivia(CsSyntaxKind kind)
{
    return kind == CS_SYNTAX_KIND_SingleLineDocumentationCommentTrivia ||
        kind == CS_SYNTAX_KIND_MultiLineDocumentationCommentTrivia;
}

typedef struct {
    const char16_t* text;
    size_t length;
    CsSyntaxKind kind;
} CsFactKeyword;

#define KEYWORD(text, kind) {text, sizeof(text) / sizeof(char16_t) - 1, CS_SYNTAX_KIND_##kind}

static CsSyntaxKind find_keyword(const CsFactKeyword* table, size_t count, const char16_t* text, size_t length) {
    size_t left = 0;
    while (left < count) {
        const size_t middle = left + (count - left) / 2;
        const CsFactKeyword* entry = &table[middle];
        const size_t shared = length < entry->length ? length : entry->length;
        size_t i = 0;
        while (i < shared && text[i] == entry->text[i]) ++i;
        if (i == shared && length == entry->length) return entry->kind;
        const bool less = i == shared ? length < entry->length : text[i] < entry->text[i];
        if (less) count = middle;
        else left = middle + 1;
    }
    return CS_SYNTAX_KIND_None;
}

CsSyntaxKind cs_fact_keyword(const char16_t* text, size_t length) {
    static const CsFactKeyword table[] = {
        KEYWORD(u"__arglist", ArgListKeyword),
        KEYWORD(u"__makeref", MakeRefKeyword),
        KEYWORD(u"__reftype", RefTypeKeyword),
        KEYWORD(u"__refvalue", RefValueKeyword),
        KEYWORD(u"abstract", AbstractKeyword),
        KEYWORD(u"as", AsKeyword),
        KEYWORD(u"base", BaseKeyword),
        KEYWORD(u"bool", BoolKeyword),
        KEYWORD(u"break", BreakKeyword),
        KEYWORD(u"byte", ByteKeyword),
        KEYWORD(u"case", CaseKeyword),
        KEYWORD(u"catch", CatchKeyword),
        KEYWORD(u"char", CharKeyword),
        KEYWORD(u"checked", CheckedKeyword),
        KEYWORD(u"class", ClassKeyword),
        KEYWORD(u"const", ConstKeyword),
        KEYWORD(u"continue", ContinueKeyword),
        KEYWORD(u"decimal", DecimalKeyword),
        KEYWORD(u"default", DefaultKeyword),
        KEYWORD(u"delegate", DelegateKeyword),
        KEYWORD(u"do", DoKeyword),
        KEYWORD(u"double", DoubleKeyword),
        KEYWORD(u"else", ElseKeyword),
        KEYWORD(u"enum", EnumKeyword),
        KEYWORD(u"event", EventKeyword),
        KEYWORD(u"explicit", ExplicitKeyword),
        KEYWORD(u"extern", ExternKeyword),
        KEYWORD(u"false", FalseKeyword),
        KEYWORD(u"finally", FinallyKeyword),
        KEYWORD(u"fixed", FixedKeyword),
        KEYWORD(u"float", FloatKeyword),
        KEYWORD(u"for", ForKeyword),
        KEYWORD(u"foreach", ForEachKeyword),
        KEYWORD(u"goto", GotoKeyword),
        KEYWORD(u"if", IfKeyword),
        KEYWORD(u"implicit", ImplicitKeyword),
        KEYWORD(u"in", InKeyword),
        KEYWORD(u"int", IntKeyword),
        KEYWORD(u"interface", InterfaceKeyword),
        KEYWORD(u"internal", InternalKeyword),
        KEYWORD(u"is", IsKeyword),
        KEYWORD(u"lock", LockKeyword),
        KEYWORD(u"long", LongKeyword),
        KEYWORD(u"namespace", NamespaceKeyword),
        KEYWORD(u"new", NewKeyword),
        KEYWORD(u"null", NullKeyword),
        KEYWORD(u"object", ObjectKeyword),
        KEYWORD(u"operator", OperatorKeyword),
        KEYWORD(u"out", OutKeyword),
        KEYWORD(u"override", OverrideKeyword),
        KEYWORD(u"params", ParamsKeyword),
        KEYWORD(u"private", PrivateKeyword),
        KEYWORD(u"protected", ProtectedKeyword),
        KEYWORD(u"public", PublicKeyword),
        KEYWORD(u"readonly", ReadOnlyKeyword),
        KEYWORD(u"ref", RefKeyword),
        KEYWORD(u"return", ReturnKeyword),
        KEYWORD(u"sbyte", SByteKeyword),
        KEYWORD(u"sealed", SealedKeyword),
        KEYWORD(u"short", ShortKeyword),
        KEYWORD(u"sizeof", SizeOfKeyword),
        KEYWORD(u"stackalloc", StackAllocKeyword),
        KEYWORD(u"static", StaticKeyword),
        KEYWORD(u"string", StringKeyword),
        KEYWORD(u"struct", StructKeyword),
        KEYWORD(u"switch", SwitchKeyword),
        KEYWORD(u"this", ThisKeyword),
        KEYWORD(u"throw", ThrowKeyword),
        KEYWORD(u"true", TrueKeyword),
        KEYWORD(u"try", TryKeyword),
        KEYWORD(u"typeof", TypeOfKeyword),
        KEYWORD(u"uint", UIntKeyword),
        KEYWORD(u"ulong", ULongKeyword),
        KEYWORD(u"unchecked", UncheckedKeyword),
        KEYWORD(u"unsafe", UnsafeKeyword),
        KEYWORD(u"ushort", UShortKeyword),
        KEYWORD(u"using", UsingKeyword),
        KEYWORD(u"virtual", VirtualKeyword),
        KEYWORD(u"void", VoidKeyword),
        KEYWORD(u"volatile", VolatileKeyword),
        KEYWORD(u"while", WhileKeyword),
    };
    return find_keyword(table, sizeof(table) / sizeof(table[0]), text, length);
}

CsSyntaxKind cs_fact_preprocessor_keyword(const char16_t* text, size_t length) {
    static const CsFactKeyword table[] = {
        KEYWORD(u"annotations", AnnotationsKeyword),
        KEYWORD(u"checksum", ChecksumKeyword),
        KEYWORD(u"default", DefaultKeyword),
        KEYWORD(u"define", DefineKeyword),
        KEYWORD(u"disable", DisableKeyword),
        KEYWORD(u"elif", ElifKeyword),
        KEYWORD(u"else", ElseKeyword),
        KEYWORD(u"enable", EnableKeyword),
        KEYWORD(u"endif", EndIfKeyword),
        KEYWORD(u"endregion", EndRegionKeyword),
        KEYWORD(u"error", ErrorKeyword),
        KEYWORD(u"false", FalseKeyword),
        KEYWORD(u"hidden", HiddenKeyword),
        KEYWORD(u"if", IfKeyword),
        KEYWORD(u"line", LineKeyword),
        KEYWORD(u"load", LoadKeyword),
        KEYWORD(u"nullable", NullableKeyword),
        KEYWORD(u"pragma", PragmaKeyword),
        KEYWORD(u"r", ReferenceKeyword),
        KEYWORD(u"region", RegionKeyword),
        KEYWORD(u"restore", RestoreKeyword),
        KEYWORD(u"true", TrueKeyword),
        KEYWORD(u"undef", UndefKeyword),
        KEYWORD(u"warning", WarningKeyword),
        KEYWORD(u"warnings", WarningsKeyword),
    };
    return find_keyword(table, sizeof(table) / sizeof(table[0]), text, length);
}

CsSyntaxKind cs_fact_contextual_keyword(const char16_t* text, size_t length) {
    static const CsFactKeyword table[] = {
        KEYWORD(u"_", UnderscoreToken),
        KEYWORD(u"add", AddKeyword),
        KEYWORD(u"alias", AliasKeyword),
        KEYWORD(u"allows", AllowsKeyword),
        KEYWORD(u"and", AndKeyword),
        KEYWORD(u"ascending", AscendingKeyword),
        KEYWORD(u"assembly", AssemblyKeyword),
        KEYWORD(u"async", AsyncKeyword),
        KEYWORD(u"await", AwaitKeyword),
        KEYWORD(u"by", ByKeyword),
        KEYWORD(u"descending", DescendingKeyword),
        KEYWORD(u"equals", EqualsKeyword),
        KEYWORD(u"extension", ExtensionKeyword),
        KEYWORD(u"field", FieldKeyword),
        KEYWORD(u"file", FileKeyword),
        KEYWORD(u"from", FromKeyword),
        KEYWORD(u"get", GetKeyword),
        KEYWORD(u"global", GlobalKeyword),
        KEYWORD(u"group", GroupKeyword),
        KEYWORD(u"init", InitKeyword),
        KEYWORD(u"into", IntoKeyword),
        KEYWORD(u"join", JoinKeyword),
        KEYWORD(u"let", LetKeyword),
        KEYWORD(u"managed", ManagedKeyword),
        KEYWORD(u"method", MethodKeyword),
        KEYWORD(u"module", ModuleKeyword),
        KEYWORD(u"nameof", NameOfKeyword),
        KEYWORD(u"not", NotKeyword),
        KEYWORD(u"on", OnKeyword),
        KEYWORD(u"or", OrKeyword),
        KEYWORD(u"orderby", OrderByKeyword),
        KEYWORD(u"param", ParamKeyword),
        KEYWORD(u"partial", PartialKeyword),
        KEYWORD(u"property", PropertyKeyword),
        KEYWORD(u"record", RecordKeyword),
        KEYWORD(u"remove", RemoveKeyword),
        KEYWORD(u"required", RequiredKeyword),
        KEYWORD(u"scoped", ScopedKeyword),
        KEYWORD(u"select", SelectKeyword),
        KEYWORD(u"set", SetKeyword),
        KEYWORD(u"type", TypeKeyword),
        KEYWORD(u"typevar", TypeVarKeyword),
        KEYWORD(u"union", UnionKeyword),
        KEYWORD(u"unmanaged", UnmanagedKeyword),
        KEYWORD(u"var", VarKeyword),
        KEYWORD(u"when", WhenKeyword),
        KEYWORD(u"where", WhereKeyword),
        KEYWORD(u"with", WithKeyword),
        KEYWORD(u"yield", YieldKeyword),
    };
    return find_keyword(table, sizeof(table) / sizeof(table[0]), text, length);
}

#undef KEYWORD

#define SPELLING(text) (CsFactText){text, sizeof(text) / sizeof(char16_t) - 1}

CsFactText cs_fact_kind_text(CsSyntaxKind kind)
{
    switch (kind)
    {
        case CS_SYNTAX_KIND_TildeToken:
            return SPELLING(u"~");
        case CS_SYNTAX_KIND_ExclamationToken:
            return SPELLING(u"!");
        case CS_SYNTAX_KIND_DollarToken:
            return SPELLING(u"$");
        case CS_SYNTAX_KIND_PercentToken:
            return SPELLING(u"%");
        case CS_SYNTAX_KIND_CaretToken:
            return SPELLING(u"^");
        case CS_SYNTAX_KIND_AmpersandToken:
            return SPELLING(u"&");
        case CS_SYNTAX_KIND_AsteriskToken:
            return SPELLING(u"*");
        case CS_SYNTAX_KIND_OpenParenToken:
            return SPELLING(u"(");
        case CS_SYNTAX_KIND_CloseParenToken:
            return SPELLING(u")");
        case CS_SYNTAX_KIND_MinusToken:
            return SPELLING(u"-");
        case CS_SYNTAX_KIND_PlusToken:
            return SPELLING(u"+");
        case CS_SYNTAX_KIND_EqualsToken:
            return SPELLING(u"=");
        case CS_SYNTAX_KIND_OpenBraceToken:
            return SPELLING(u"{");
        case CS_SYNTAX_KIND_CloseBraceToken:
            return SPELLING(u"}");
        case CS_SYNTAX_KIND_OpenBracketToken:
            return SPELLING(u"[");
        case CS_SYNTAX_KIND_CloseBracketToken:
            return SPELLING(u"]");
        case CS_SYNTAX_KIND_BarToken:
            return SPELLING(u"|");
        case CS_SYNTAX_KIND_BackslashToken:
            return SPELLING(u"\\");
        case CS_SYNTAX_KIND_ColonToken:
            return SPELLING(u":");
        case CS_SYNTAX_KIND_SemicolonToken:
            return SPELLING(u";");
        case CS_SYNTAX_KIND_DoubleQuoteToken:
            return SPELLING(u"\"");
        case CS_SYNTAX_KIND_SingleQuoteToken:
            return SPELLING(u"'");
        case CS_SYNTAX_KIND_LessThanToken:
            return SPELLING(u"<");
        case CS_SYNTAX_KIND_CommaToken:
            return SPELLING(u",");
        case CS_SYNTAX_KIND_GreaterThanToken:
            return SPELLING(u">");
        case CS_SYNTAX_KIND_DotToken:
            return SPELLING(u".");
        case CS_SYNTAX_KIND_QuestionToken:
            return SPELLING(u"?");
        case CS_SYNTAX_KIND_HashToken:
            return SPELLING(u"#");
        case CS_SYNTAX_KIND_SlashToken:
            return SPELLING(u"/");
        case CS_SYNTAX_KIND_SlashGreaterThanToken:
            return SPELLING(u"/>");
        case CS_SYNTAX_KIND_LessThanSlashToken:
            return SPELLING(u"</");
        case CS_SYNTAX_KIND_XmlCommentStartToken:
            return SPELLING(u"<!--");
        case CS_SYNTAX_KIND_XmlCommentEndToken:
            return SPELLING(u"-->");
        case CS_SYNTAX_KIND_XmlCDataStartToken:
            return SPELLING(u"<![CDATA[");
        case CS_SYNTAX_KIND_XmlCDataEndToken:
            return SPELLING(u"]]>");
        case CS_SYNTAX_KIND_XmlProcessingInstructionStartToken:
            return SPELLING(u"<?");
        case CS_SYNTAX_KIND_XmlProcessingInstructionEndToken:
            return SPELLING(u"?>");

        // compound
        case CS_SYNTAX_KIND_BarBarToken:
            return SPELLING(u"||");
        case CS_SYNTAX_KIND_AmpersandAmpersandToken:
            return SPELLING(u"&&");
        case CS_SYNTAX_KIND_MinusMinusToken:
            return SPELLING(u"--");
        case CS_SYNTAX_KIND_PlusPlusToken:
            return SPELLING(u"++");
        case CS_SYNTAX_KIND_ColonColonToken:
            return SPELLING(u"::");
        case CS_SYNTAX_KIND_QuestionQuestionToken:
            return SPELLING(u"??");
        case CS_SYNTAX_KIND_MinusGreaterThanToken:
            return SPELLING(u"->");
        case CS_SYNTAX_KIND_ExclamationEqualsToken:
            return SPELLING(u"!=");
        case CS_SYNTAX_KIND_EqualsEqualsToken:
            return SPELLING(u"==");
        case CS_SYNTAX_KIND_EqualsGreaterThanToken:
            return SPELLING(u"=>");
        case CS_SYNTAX_KIND_LessThanEqualsToken:
            return SPELLING(u"<=");
        case CS_SYNTAX_KIND_LessThanLessThanToken:
            return SPELLING(u"<<");
        case CS_SYNTAX_KIND_LessThanLessThanEqualsToken:
            return SPELLING(u"<<=");
        case CS_SYNTAX_KIND_GreaterThanEqualsToken:
            return SPELLING(u">=");
        case CS_SYNTAX_KIND_GreaterThanGreaterThanToken:
            return SPELLING(u">>");
        case CS_SYNTAX_KIND_GreaterThanGreaterThanEqualsToken:
            return SPELLING(u">>=");
        case CS_SYNTAX_KIND_GreaterThanGreaterThanGreaterThanToken:
            return SPELLING(u">>>");
        case CS_SYNTAX_KIND_GreaterThanGreaterThanGreaterThanEqualsToken:
            return SPELLING(u">>>=");
        case CS_SYNTAX_KIND_SlashEqualsToken:
            return SPELLING(u"/=");
        case CS_SYNTAX_KIND_AsteriskEqualsToken:
            return SPELLING(u"*=");
        case CS_SYNTAX_KIND_BarEqualsToken:
            return SPELLING(u"|=");
        case CS_SYNTAX_KIND_AmpersandEqualsToken:
            return SPELLING(u"&=");
        case CS_SYNTAX_KIND_PlusEqualsToken:
            return SPELLING(u"+=");
        case CS_SYNTAX_KIND_MinusEqualsToken:
            return SPELLING(u"-=");
        case CS_SYNTAX_KIND_CaretEqualsToken:
            return SPELLING(u"^=");
        case CS_SYNTAX_KIND_PercentEqualsToken:
            return SPELLING(u"%=");
        case CS_SYNTAX_KIND_QuestionQuestionEqualsToken:
            return SPELLING(u"?\?=");  // (\? keeps it from being a trigraph)
        case CS_SYNTAX_KIND_DotDotToken:
            return SPELLING(u"..");

        // Keywords
        case CS_SYNTAX_KIND_BoolKeyword:
            return SPELLING(u"bool");
        case CS_SYNTAX_KIND_ByteKeyword:
            return SPELLING(u"byte");
        case CS_SYNTAX_KIND_SByteKeyword:
            return SPELLING(u"sbyte");
        case CS_SYNTAX_KIND_ShortKeyword:
            return SPELLING(u"short");
        case CS_SYNTAX_KIND_UShortKeyword:
            return SPELLING(u"ushort");
        case CS_SYNTAX_KIND_IntKeyword:
            return SPELLING(u"int");
        case CS_SYNTAX_KIND_UIntKeyword:
            return SPELLING(u"uint");
        case CS_SYNTAX_KIND_LongKeyword:
            return SPELLING(u"long");
        case CS_SYNTAX_KIND_ULongKeyword:
            return SPELLING(u"ulong");
        case CS_SYNTAX_KIND_DoubleKeyword:
            return SPELLING(u"double");
        case CS_SYNTAX_KIND_FloatKeyword:
            return SPELLING(u"float");
        case CS_SYNTAX_KIND_DecimalKeyword:
            return SPELLING(u"decimal");
        case CS_SYNTAX_KIND_StringKeyword:
            return SPELLING(u"string");
        case CS_SYNTAX_KIND_CharKeyword:
            return SPELLING(u"char");
        case CS_SYNTAX_KIND_VoidKeyword:
            return SPELLING(u"void");
        case CS_SYNTAX_KIND_ObjectKeyword:
            return SPELLING(u"object");
        case CS_SYNTAX_KIND_TypeOfKeyword:
            return SPELLING(u"typeof");
        case CS_SYNTAX_KIND_SizeOfKeyword:
            return SPELLING(u"sizeof");
        case CS_SYNTAX_KIND_NullKeyword:
            return SPELLING(u"null");
        case CS_SYNTAX_KIND_TrueKeyword:
            return SPELLING(u"true");
        case CS_SYNTAX_KIND_FalseKeyword:
            return SPELLING(u"false");
        case CS_SYNTAX_KIND_IfKeyword:
            return SPELLING(u"if");
        case CS_SYNTAX_KIND_ElseKeyword:
            return SPELLING(u"else");
        case CS_SYNTAX_KIND_WhileKeyword:
            return SPELLING(u"while");
        case CS_SYNTAX_KIND_ForKeyword:
            return SPELLING(u"for");
        case CS_SYNTAX_KIND_ForEachKeyword:
            return SPELLING(u"foreach");
        case CS_SYNTAX_KIND_DoKeyword:
            return SPELLING(u"do");
        case CS_SYNTAX_KIND_SwitchKeyword:
            return SPELLING(u"switch");
        case CS_SYNTAX_KIND_CaseKeyword:
            return SPELLING(u"case");
        case CS_SYNTAX_KIND_DefaultKeyword:
            return SPELLING(u"default");
        case CS_SYNTAX_KIND_TryKeyword:
            return SPELLING(u"try");
        case CS_SYNTAX_KIND_CatchKeyword:
            return SPELLING(u"catch");
        case CS_SYNTAX_KIND_FinallyKeyword:
            return SPELLING(u"finally");
        case CS_SYNTAX_KIND_LockKeyword:
            return SPELLING(u"lock");
        case CS_SYNTAX_KIND_GotoKeyword:
            return SPELLING(u"goto");
        case CS_SYNTAX_KIND_BreakKeyword:
            return SPELLING(u"break");
        case CS_SYNTAX_KIND_ContinueKeyword:
            return SPELLING(u"continue");
        case CS_SYNTAX_KIND_ReturnKeyword:
            return SPELLING(u"return");
        case CS_SYNTAX_KIND_ThrowKeyword:
            return SPELLING(u"throw");
        case CS_SYNTAX_KIND_PublicKeyword:
            return SPELLING(u"public");
        case CS_SYNTAX_KIND_PrivateKeyword:
            return SPELLING(u"private");
        case CS_SYNTAX_KIND_InternalKeyword:
            return SPELLING(u"internal");
        case CS_SYNTAX_KIND_ProtectedKeyword:
            return SPELLING(u"protected");
        case CS_SYNTAX_KIND_StaticKeyword:
            return SPELLING(u"static");
        case CS_SYNTAX_KIND_ReadOnlyKeyword:
            return SPELLING(u"readonly");
        case CS_SYNTAX_KIND_SealedKeyword:
            return SPELLING(u"sealed");
        case CS_SYNTAX_KIND_ConstKeyword:
            return SPELLING(u"const");
        case CS_SYNTAX_KIND_FixedKeyword:
            return SPELLING(u"fixed");
        case CS_SYNTAX_KIND_StackAllocKeyword:
            return SPELLING(u"stackalloc");
        case CS_SYNTAX_KIND_VolatileKeyword:
            return SPELLING(u"volatile");
        case CS_SYNTAX_KIND_NewKeyword:
            return SPELLING(u"new");
        case CS_SYNTAX_KIND_OverrideKeyword:
            return SPELLING(u"override");
        case CS_SYNTAX_KIND_AbstractKeyword:
            return SPELLING(u"abstract");
        case CS_SYNTAX_KIND_VirtualKeyword:
            return SPELLING(u"virtual");
        case CS_SYNTAX_KIND_EventKeyword:
            return SPELLING(u"event");
        case CS_SYNTAX_KIND_ExternKeyword:
            return SPELLING(u"extern");
        case CS_SYNTAX_KIND_RefKeyword:
            return SPELLING(u"ref");
        case CS_SYNTAX_KIND_OutKeyword:
            return SPELLING(u"out");
        case CS_SYNTAX_KIND_InKeyword:
            return SPELLING(u"in");
        case CS_SYNTAX_KIND_IsKeyword:
            return SPELLING(u"is");
        case CS_SYNTAX_KIND_AsKeyword:
            return SPELLING(u"as");
        case CS_SYNTAX_KIND_ParamsKeyword:
            return SPELLING(u"params");
        case CS_SYNTAX_KIND_ArgListKeyword:
            return SPELLING(u"__arglist");
        case CS_SYNTAX_KIND_MakeRefKeyword:
            return SPELLING(u"__makeref");
        case CS_SYNTAX_KIND_RefTypeKeyword:
            return SPELLING(u"__reftype");
        case CS_SYNTAX_KIND_RefValueKeyword:
            return SPELLING(u"__refvalue");
        case CS_SYNTAX_KIND_ThisKeyword:
            return SPELLING(u"this");
        case CS_SYNTAX_KIND_BaseKeyword:
            return SPELLING(u"base");
        case CS_SYNTAX_KIND_NamespaceKeyword:
            return SPELLING(u"namespace");
        case CS_SYNTAX_KIND_UsingKeyword:
            return SPELLING(u"using");
        case CS_SYNTAX_KIND_ClassKeyword:
            return SPELLING(u"class");
        case CS_SYNTAX_KIND_StructKeyword:
            return SPELLING(u"struct");
        case CS_SYNTAX_KIND_InterfaceKeyword:
            return SPELLING(u"interface");
        case CS_SYNTAX_KIND_EnumKeyword:
            return SPELLING(u"enum");
        case CS_SYNTAX_KIND_DelegateKeyword:
            return SPELLING(u"delegate");
        case CS_SYNTAX_KIND_CheckedKeyword:
            return SPELLING(u"checked");
        case CS_SYNTAX_KIND_UncheckedKeyword:
            return SPELLING(u"unchecked");
        case CS_SYNTAX_KIND_UnsafeKeyword:
            return SPELLING(u"unsafe");
        case CS_SYNTAX_KIND_OperatorKeyword:
            return SPELLING(u"operator");
        case CS_SYNTAX_KIND_ImplicitKeyword:
            return SPELLING(u"implicit");
        case CS_SYNTAX_KIND_ExplicitKeyword:
            return SPELLING(u"explicit");
        case CS_SYNTAX_KIND_ElifKeyword:
            return SPELLING(u"elif");
        case CS_SYNTAX_KIND_EndIfKeyword:
            return SPELLING(u"endif");
        case CS_SYNTAX_KIND_RegionKeyword:
            return SPELLING(u"region");
        case CS_SYNTAX_KIND_EndRegionKeyword:
            return SPELLING(u"endregion");
        case CS_SYNTAX_KIND_DefineKeyword:
            return SPELLING(u"define");
        case CS_SYNTAX_KIND_UndefKeyword:
            return SPELLING(u"undef");
        case CS_SYNTAX_KIND_WarningKeyword:
            return SPELLING(u"warning");
        case CS_SYNTAX_KIND_ErrorKeyword:
            return SPELLING(u"error");
        case CS_SYNTAX_KIND_LineKeyword:
            return SPELLING(u"line");
        case CS_SYNTAX_KIND_PragmaKeyword:
            return SPELLING(u"pragma");
        case CS_SYNTAX_KIND_HiddenKeyword:
            return SPELLING(u"hidden");
        case CS_SYNTAX_KIND_ChecksumKeyword:
            return SPELLING(u"checksum");
        case CS_SYNTAX_KIND_DisableKeyword:
            return SPELLING(u"disable");
        case CS_SYNTAX_KIND_RestoreKeyword:
            return SPELLING(u"restore");
        case CS_SYNTAX_KIND_ReferenceKeyword:
            return SPELLING(u"r");
        case CS_SYNTAX_KIND_LoadKeyword:
            return SPELLING(u"load");
        case CS_SYNTAX_KIND_NullableKeyword:
            return SPELLING(u"nullable");
        case CS_SYNTAX_KIND_EnableKeyword:
            return SPELLING(u"enable");
        case CS_SYNTAX_KIND_WarningsKeyword:
            return SPELLING(u"warnings");
        case CS_SYNTAX_KIND_AnnotationsKeyword:
            return SPELLING(u"annotations");

        // contextual keywords
        case CS_SYNTAX_KIND_YieldKeyword:
            return SPELLING(u"yield");
        case CS_SYNTAX_KIND_PartialKeyword:
            return SPELLING(u"partial");
        case CS_SYNTAX_KIND_FromKeyword:
            return SPELLING(u"from");
        case CS_SYNTAX_KIND_GroupKeyword:
            return SPELLING(u"group");
        case CS_SYNTAX_KIND_JoinKeyword:
            return SPELLING(u"join");
        case CS_SYNTAX_KIND_IntoKeyword:
            return SPELLING(u"into");
        case CS_SYNTAX_KIND_LetKeyword:
            return SPELLING(u"let");
        case CS_SYNTAX_KIND_ByKeyword:
            return SPELLING(u"by");
        case CS_SYNTAX_KIND_WhereKeyword:
            return SPELLING(u"where");
        case CS_SYNTAX_KIND_SelectKeyword:
            return SPELLING(u"select");
        case CS_SYNTAX_KIND_GetKeyword:
            return SPELLING(u"get");
        case CS_SYNTAX_KIND_SetKeyword:
            return SPELLING(u"set");
        case CS_SYNTAX_KIND_AddKeyword:
            return SPELLING(u"add");
        case CS_SYNTAX_KIND_RemoveKeyword:
            return SPELLING(u"remove");
        case CS_SYNTAX_KIND_OrderByKeyword:
            return SPELLING(u"orderby");
        case CS_SYNTAX_KIND_AliasKeyword:
            return SPELLING(u"alias");
        case CS_SYNTAX_KIND_OnKeyword:
            return SPELLING(u"on");
        case CS_SYNTAX_KIND_EqualsKeyword:
            return SPELLING(u"equals");
        case CS_SYNTAX_KIND_AscendingKeyword:
            return SPELLING(u"ascending");
        case CS_SYNTAX_KIND_DescendingKeyword:
            return SPELLING(u"descending");
        case CS_SYNTAX_KIND_AssemblyKeyword:
            return SPELLING(u"assembly");
        case CS_SYNTAX_KIND_ModuleKeyword:
            return SPELLING(u"module");
        case CS_SYNTAX_KIND_TypeKeyword:
            return SPELLING(u"type");
        case CS_SYNTAX_KIND_FieldKeyword:
            return SPELLING(u"field");
        case CS_SYNTAX_KIND_MethodKeyword:
            return SPELLING(u"method");
        case CS_SYNTAX_KIND_ParamKeyword:
            return SPELLING(u"param");
        case CS_SYNTAX_KIND_PropertyKeyword:
            return SPELLING(u"property");
        case CS_SYNTAX_KIND_TypeVarKeyword:
            return SPELLING(u"typevar");
        case CS_SYNTAX_KIND_GlobalKeyword:
            return SPELLING(u"global");
        case CS_SYNTAX_KIND_NameOfKeyword:
            return SPELLING(u"nameof");
        case CS_SYNTAX_KIND_AsyncKeyword:
            return SPELLING(u"async");
        case CS_SYNTAX_KIND_AwaitKeyword:
            return SPELLING(u"await");
        case CS_SYNTAX_KIND_WhenKeyword:
            return SPELLING(u"when");
        case CS_SYNTAX_KIND_InterpolatedStringStartToken:
            return SPELLING(u"$\"");
        case CS_SYNTAX_KIND_InterpolatedStringEndToken:
            return SPELLING(u"\"");
        case CS_SYNTAX_KIND_InterpolatedVerbatimStringStartToken:
            return SPELLING(u"$@\"");
        case CS_SYNTAX_KIND_UnderscoreToken:
            return SPELLING(u"_");
        case CS_SYNTAX_KIND_VarKeyword:
            return SPELLING(u"var");
        case CS_SYNTAX_KIND_AndKeyword:
            return SPELLING(u"and");
        case CS_SYNTAX_KIND_OrKeyword:
            return SPELLING(u"or");
        case CS_SYNTAX_KIND_NotKeyword:
            return SPELLING(u"not");
        case CS_SYNTAX_KIND_WithKeyword:
            return SPELLING(u"with");
        case CS_SYNTAX_KIND_InitKeyword:
            return SPELLING(u"init");
        case CS_SYNTAX_KIND_RecordKeyword:
            return SPELLING(u"record");
        case CS_SYNTAX_KIND_ManagedKeyword:
            return SPELLING(u"managed");
        case CS_SYNTAX_KIND_UnmanagedKeyword:
            return SPELLING(u"unmanaged");
        case CS_SYNTAX_KIND_RequiredKeyword:
            return SPELLING(u"required");
        case CS_SYNTAX_KIND_ScopedKeyword:
            return SPELLING(u"scoped");
        case CS_SYNTAX_KIND_FileKeyword:
            return SPELLING(u"file");
        case CS_SYNTAX_KIND_AllowsKeyword:
            return SPELLING(u"allows");
        case CS_SYNTAX_KIND_ExtensionKeyword:
            return SPELLING(u"extension");
        case CS_SYNTAX_KIND_UnionKeyword:
            return SPELLING(u"union");
        default:
            return (CsFactText){0};
    }
}

#undef SPELLING

void cs_fact_get_reserved_keyword_kinds(CsFactKindSink emit, void* context)
{
    for (int i = CS_SYNTAX_KIND_BoolKeyword; i <= CS_SYNTAX_KIND_ImplicitKeyword; i++)
    {
        emit(context, (CsSyntaxKind)i);
    }
}

void cs_fact_get_keyword_kinds(CsFactKindSink emit, void* context) {
    cs_fact_get_reserved_keyword_kinds(emit, context);
    cs_fact_get_contextual_keyword_kinds(emit, context);
}

void cs_fact_get_preprocessor_keyword_kinds(CsFactKindSink emit, void* context)
{
    emit(context, CS_SYNTAX_KIND_TrueKeyword);
    emit(context, CS_SYNTAX_KIND_FalseKeyword);
    emit(context, CS_SYNTAX_KIND_DefaultKeyword);

    for (int i = CS_SYNTAX_KIND_ElifKeyword; i <= CS_SYNTAX_KIND_RestoreKeyword; i++)
    {
        emit(context, (CsSyntaxKind)i);
    }
}

void cs_fact_get_punctuation_kinds(CsFactKindSink emit, void* context)
{
    for (int i = CS_SYNTAX_KIND_TildeToken; i <= CS_SYNTAX_KIND_DotDotToken; i++)
    {
        emit(context, (CsSyntaxKind)i);
    }

    for (int i = CS_SYNTAX_KIND_SlashGreaterThanToken; i <= CS_SYNTAX_KIND_XmlProcessingInstructionEndToken; i++)
    {
        emit(context, (CsSyntaxKind)i);
    }

    for (int i = CS_SYNTAX_KIND_BarBarToken; i <= CS_SYNTAX_KIND_QuestionQuestionEqualsToken; i++)
    {
        emit(context, (CsSyntaxKind)i);
    }

    emit(context, CS_SYNTAX_KIND_GreaterThanGreaterThanGreaterThanToken);
    emit(context, CS_SYNTAX_KIND_GreaterThanGreaterThanGreaterThanEqualsToken);
}

void cs_fact_get_contextual_keyword_kinds(CsFactKindSink emit, void* context)
{
    for (int i = CS_SYNTAX_KIND_YieldKeyword; i <= CS_SYNTAX_KIND_UnionKeyword; i++)
    {
        // 8441 corresponds to a deleted kind (DataKeyword) that was previously shipped.
        if (i != 8441)
        {
            emit(context, (CsSyntaxKind)i);
        }
    }
}

bool cs_fact_is_identifier_var(CsSyntaxKind contextual_kind) {
    return contextual_kind == CS_SYNTAX_KIND_VarKeyword;
}

bool cs_fact_is_identifier_var_or_predefined_type(CsSyntaxKind contextual_kind, CsSyntaxKind kind) {
    return cs_fact_is_identifier_var(contextual_kind) || cs_fact_is_predefined_type(kind);
}
