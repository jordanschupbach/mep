#include "csharp_format_rule_facts.h"

#include "csharp_format_index.h"

bool cs_format_embedded_statement_owner(CsSyntaxKind kind) {
    switch (kind) {
    case CS_SYNTAX_KIND_DoStatement:
    case CS_SYNTAX_KIND_ElseClause:
    case CS_SYNTAX_KIND_FixedStatement:
    case CS_SYNTAX_KIND_ForEachStatement:
    case CS_SYNTAX_KIND_ForEachVariableStatement:
    case CS_SYNTAX_KIND_ForStatement:
    case CS_SYNTAX_KIND_IfStatement:
    case CS_SYNTAX_KIND_LabeledStatement:
    case CS_SYNTAX_KIND_LockStatement:
    case CS_SYNTAX_KIND_UsingStatement:
    case CS_SYNTAX_KIND_WhileStatement: return true;
    default: return false;
    }
}

bool cs_format_embedded_owner_with_close_paren(CsSyntaxKind kind) {
    switch (kind) {
    case CS_SYNTAX_KIND_IfStatement:
    case CS_SYNTAX_KIND_WhileStatement:
    case CS_SYNTAX_KIND_ForStatement:
    case CS_SYNTAX_KIND_ForEachStatement:
    case CS_SYNTAX_KIND_ForEachVariableStatement:
    case CS_SYNTAX_KIND_UsingStatement:
    case CS_SYNTAX_KIND_FixedStatement:
    case CS_SYNTAX_KIND_LockStatement: return true;
    default: return false;
    }
}

bool cs_format_argument_list(CsSyntaxKind kind) {
    return kind == CS_SYNTAX_KIND_ArgumentList || kind == CS_SYNTAX_KIND_AttributeArgumentList || kind == CS_SYNTAX_KIND_BracketedArgumentList ||
           kind == CS_SYNTAX_KIND_TypeArgumentList;
}

CsFormatDelimiterSource cs_format_delimiter_source(CsSyntaxKind kind) {
    switch (kind) {
    case CS_SYNTAX_KIND_WithExpression:
    case CS_SYNTAX_KIND_ImplicitObjectCreationExpression:
        return CS_FORMAT_INITIALIZER_BRACES;
    case CS_SYNTAX_KIND_NamespaceDeclaration:
    case CS_SYNTAX_KIND_AccessorList:
    case CS_SYNTAX_KIND_Block:
    case CS_SYNTAX_KIND_SwitchStatement:
    case CS_SYNTAX_KIND_AnonymousObjectCreationExpression:
    case CS_SYNTAX_KIND_SwitchExpression:
    case CS_SYNTAX_KIND_PropertyPatternClause:
        return CS_FORMAT_BRACES;
    case CS_SYNTAX_KIND_ArrayRankSpecifier:
    case CS_SYNTAX_KIND_BracketedArgumentList:
    case CS_SYNTAX_KIND_ImplicitArrayCreationExpression:
    case CS_SYNTAX_KIND_AttributeList:
    case CS_SYNTAX_KIND_BracketedParameterList:
    case CS_SYNTAX_KIND_ListPattern:
    case CS_SYNTAX_KIND_CollectionExpression:
        return CS_FORMAT_BRACKETS;
    default:
        return cs_format_class_bits(kind) & (kBaseTypeDeclaration | kInitializerExpression)
            ? CS_FORMAT_BRACES : CS_FORMAT_NO_DELIMITERS;
    }
}

bool cs_format_delimiters_match(CsSyntaxKind open, CsSyntaxKind close) {
    return (open == CS_SYNTAX_KIND_OpenBraceToken && close == CS_SYNTAX_KIND_CloseBraceToken) ||
           (open == CS_SYNTAX_KIND_OpenBracketToken && close == CS_SYNTAX_KIND_CloseBracketToken);
}

bool cs_format_lambda_body(CsSyntaxKind kind, CsSyntaxKind parent) {
    return kind == CS_SYNTAX_KIND_Block &&
           (parent == CS_SYNTAX_KIND_SimpleLambdaExpression || parent == CS_SYNTAX_KIND_ParenthesizedLambdaExpression);
}

bool cs_format_anonymous_method_body(CsSyntaxKind kind, CsSyntaxKind parent) {
    return kind == CS_SYNTAX_KIND_Block && parent == CS_SYNTAX_KIND_AnonymousMethodExpression;
}

static bool set_spaces(CsFormatSpaces* out, int count, int mode) {
    *out = (CsFormatSpaces){true, count, mode};
    return true;
}

bool cs_format_special_spaces(CsSyntaxKind pk, CsSyntaxKind ck, CsSyntaxKind ppk, CsSyntaxKind cpk,
                              bool interpolation_has_format, bool var_deconstruction,
                              bool range_right, bool range_left, CsFormatSpaces* out) {
    if (ppk == CS_SYNTAX_KIND_FunctionPointerType) {
        if (ck == CS_SYNTAX_KIND_AsteriskToken && pk == CS_SYNTAX_KIND_DelegateKeyword) return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES_IF_SINGLE);
        if (pk == CS_SYNTAX_KIND_AsteriskToken && cpk == CS_SYNTAX_KIND_FunctionPointerCallingConvention) {
            if (ck == CS_SYNTAX_KIND_IdentifierToken || ck == CS_SYNTAX_KIND_ManagedKeyword || ck == CS_SYNTAX_KIND_UnmanagedKeyword) return set_spaces(out, 1, CS_FORMAT_FORCE_SPACES_IF_SINGLE);
        }
    }
    if (cpk == CS_SYNTAX_KIND_FunctionPointerParameterList && ck == CS_SYNTAX_KIND_LessThanToken) {
        if (pk == CS_SYNTAX_KIND_AsteriskToken || pk == CS_SYNTAX_KIND_ManagedKeyword || pk == CS_SYNTAX_KIND_UnmanagedKeyword ||
            (pk == CS_SYNTAX_KIND_CloseBracketToken && ppk == CS_SYNTAX_KIND_FunctionPointerUnmanagedCallingConventionList)) {
            return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES_IF_SINGLE);
        }
    }
    if (ppk == CS_SYNTAX_KIND_FunctionPointerCallingConvention && cpk == CS_SYNTAX_KIND_FunctionPointerUnmanagedCallingConventionList &&
        ck == CS_SYNTAX_KIND_OpenBracketToken) {
        return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES_IF_SINGLE);
    }
    if (cpk == CS_SYNTAX_KIND_FunctionPointerUnmanagedCallingConventionList && ppk == CS_SYNTAX_KIND_FunctionPointerUnmanagedCallingConventionList) {
        if (ck == CS_SYNTAX_KIND_IdentifierToken) {
            if (pk == CS_SYNTAX_KIND_OpenBracketToken) return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES_IF_SINGLE);
            if (pk == CS_SYNTAX_KIND_CommaToken) return set_spaces(out, 1, CS_FORMAT_FORCE_SPACES_IF_SINGLE);
        }
        if (ck == CS_SYNTAX_KIND_CommaToken) return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES_IF_SINGLE);
        if (ck == CS_SYNTAX_KIND_CloseBracketToken) return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES_IF_SINGLE);
    }
    if (pk == CS_SYNTAX_KIND_LessThanToken && ppk == CS_SYNTAX_KIND_FunctionPointerParameterList) return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES_IF_SINGLE);
    if (ck == CS_SYNTAX_KIND_GreaterThanToken && cpk == CS_SYNTAX_KIND_FunctionPointerParameterList) return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES_IF_SINGLE);
    if (ppk == CS_SYNTAX_KIND_NotPattern) return set_spaces(out, 1, CS_FORMAT_FORCE_SPACES_IF_SINGLE);
    if (pk == CS_SYNTAX_KIND_DotDotToken && ppk == CS_SYNTAX_KIND_SlicePattern) return set_spaces(out, 1, CS_FORMAT_FORCE_SPACES_IF_SINGLE);
    if (pk == CS_SYNTAX_KIND_InterpolatedStringStartToken || pk == CS_SYNTAX_KIND_InterpolatedVerbatimStringStartToken ||
        pk == CS_SYNTAX_KIND_InterpolatedSingleLineRawStringStartToken || pk == CS_SYNTAX_KIND_InterpolatedMultiLineRawStringStartToken) {
        return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES);
    }
    if (ck == CS_SYNTAX_KIND_InterpolatedStringEndToken || ck == CS_SYNTAX_KIND_InterpolatedRawStringEndToken) return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES);
    if ((ck == CS_SYNTAX_KIND_OpenBraceToken && cpk == CS_SYNTAX_KIND_Interpolation) || (pk == CS_SYNTAX_KIND_CloseBraceToken && ppk == CS_SYNTAX_KIND_Interpolation)) {
        return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES);
    }
    if (pk == CS_SYNTAX_KIND_OpenBraceToken && ppk == CS_SYNTAX_KIND_Interpolation) return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES);
    if (ck == CS_SYNTAX_KIND_CloseBraceToken && cpk == CS_SYNTAX_KIND_Interpolation) {
        if (!interpolation_has_format) return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES);
        return set_spaces(out, 0, CS_FORMAT_PRESERVE_SPACES);
    }
    if ((pk == CS_SYNTAX_KIND_CommaToken && ppk == CS_SYNTAX_KIND_InterpolationAlignmentClause) ||
        (ck == CS_SYNTAX_KIND_CommaToken && cpk == CS_SYNTAX_KIND_InterpolationAlignmentClause)) {
        return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES);
    }
    if ((pk == CS_SYNTAX_KIND_ColonToken && ppk == CS_SYNTAX_KIND_InterpolationFormatClause) ||
        (ck == CS_SYNTAX_KIND_ColonToken && cpk == CS_SYNTAX_KIND_InterpolationFormatClause)) {
        return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES);
    }
    if (var_deconstruction) return set_spaces(out, 1, CS_FORMAT_FORCE_SPACES);
    if (pk == CS_SYNTAX_KIND_CaretToken && ppk == CS_SYNTAX_KIND_IndexExpression) return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES);
    if (pk == CS_SYNTAX_KIND_DotDotToken && ppk == CS_SYNTAX_KIND_RangeExpression) {
        if (range_right) return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES);
    }
    if (ck == CS_SYNTAX_KIND_DotDotToken && cpk == CS_SYNTAX_KIND_RangeExpression) {
        if (range_left) return set_spaces(out, 0, CS_FORMAT_FORCE_SPACES);
    }
    return false;
}

static bool control_block(CsSyntaxKind kind, CsSyntaxKind parent) {
    if (kind == CS_SYNTAX_KIND_SwitchStatement) return true;
    switch (parent) {
    case CS_SYNTAX_KIND_IfStatement:
    case CS_SYNTAX_KIND_ElseClause:
    case CS_SYNTAX_KIND_WhileStatement:
    case CS_SYNTAX_KIND_DoStatement:
    case CS_SYNTAX_KIND_ForEachStatement:
    case CS_SYNTAX_KIND_ForEachVariableStatement:
    case CS_SYNTAX_KIND_UsingStatement:
    case CS_SYNTAX_KIND_ForStatement:
    case CS_SYNTAX_KIND_TryStatement:
    case CS_SYNTAX_KIND_CatchClause:
    case CS_SYNTAX_KIND_FinallyClause:
    case CS_SYNTAX_KIND_LockStatement:
    case CS_SYNTAX_KIND_CheckedStatement:
    case CS_SYNTAX_KIND_UncheckedStatement:
    case CS_SYNTAX_KIND_SwitchSection:
    case CS_SYNTAX_KIND_FixedStatement:
    case CS_SYNTAX_KIND_UnsafeStatement: return true;
    default: return false;
    }
}


void cs_format_newline_override(CsSyntaxKind previous, CsSyntaxKind current, CsSyntaxKind previous_parent,
                                CsSyntaxKind parent, CsSyntaxKind grandparent, CsFormatLines* op) {
    const CsFormatLines preserve = {true, 1, CS_FORMAT_PRESERVE_LINES};
    if ((previous == CS_SYNTAX_KIND_CommaToken &&
         (previous_parent == CS_SYNTAX_KIND_ObjectInitializerExpression ||
          previous_parent == CS_SYNTAX_KIND_AnonymousObjectCreationExpression)) ||
        (previous == CS_SYNTAX_KIND_CloseBraceToken && current == CS_SYNTAX_KIND_ElseKeyword) ||
        current == CS_SYNTAX_KIND_CatchKeyword || current == CS_SYNTAX_KIND_FinallyKeyword) {
        *op = preserve;
        return;
    }
    if (current != CS_SYNTAX_KIND_OpenBraceToken) return;

    switch (parent) {
    case CS_SYNTAX_KIND_NamespaceDeclaration:
    case CS_SYNTAX_KIND_AnonymousObjectCreationExpression:
    case CS_SYNTAX_KIND_ObjectInitializerExpression:
    case CS_SYNTAX_KIND_CollectionInitializerExpression:
    case CS_SYNTAX_KIND_WithInitializerExpression:
    case CS_SYNTAX_KIND_PropertyPatternClause:
        *op = preserve;
        return;
    case CS_SYNTAX_KIND_ArrayInitializerExpression:
    case CS_SYNTAX_KIND_ImplicitArrayCreationExpression:
        *op = (CsFormatLines){0};
        return;
    default:
        break;
    }

    if ((cs_format_class_bits(parent) & kBaseTypeDeclaration) ||
        (cs_format_class_bits(grandparent) & (kMemberDeclaration | kAccessorDeclaration))) {
        *op = preserve;
        return;
    }
    switch (grandparent) {
    case CS_SYNTAX_KIND_AnonymousMethodExpression:
    case CS_SYNTAX_KIND_SimpleLambdaExpression:
    case CS_SYNTAX_KIND_ParenthesizedLambdaExpression:
        *op = (CsFormatLines){true, 1, CS_FORMAT_FORCE_LINES_IF_SINGLE};
        return;
    case CS_SYNTAX_KIND_LocalFunctionStatement:
        *op = preserve;
        return;
    default:
        break;
    }
    if (parent == CS_SYNTAX_KIND_SwitchExpression || control_block(parent, grandparent)) *op = preserve;
}

static CsFormatSpaces token_based_spaces(CsSyntaxKind pk, CsSyntaxKind ck, CsSyntaxKind ppk, CsSyntaxKind cpk,
                                       CsSyntaxKind pp_parent, bool argument_paren, bool last_accessor) {
    uint32_t pp_class = cs_format_class_bits(ppk);
    uint32_t cp_class = cs_format_class_bits(cpk);
    bool prev_prefix_sign = (pk == CS_SYNTAX_KIND_PlusToken || pk == CS_SYNTAX_KIND_MinusToken) &&
                            (pp_class & kPrefixUnaryExpression);
    bool cur_prefix_sign = (ck == CS_SYNTAX_KIND_PlusToken || ck == CS_SYNTAX_KIND_MinusToken) &&
                           (cp_class & kPrefixUnaryExpression);
    const CsFormatSpaces zero = {true, 0, CS_FORMAT_FORCE_SPACES_IF_SINGLE};
    const CsFormatSpaces one = {true, 1, CS_FORMAT_FORCE_SPACES_IF_SINGLE};
    if (ck == CS_SYNTAX_KIND_SemicolonToken) {
        if (pk == CS_SYNTAX_KIND_SemicolonToken) return one;
        if (pk == CS_SYNTAX_KIND_CloseParenToken && cs_format_embedded_owner_with_close_paren(ppk)) {
            return one;
        }
        return zero;
    }
    if (pk == CS_SYNTAX_KIND_OmittedArraySizeExpressionToken || pk == CS_SYNTAX_KIND_OmittedTypeArgumentToken ||
        ck == CS_SYNTAX_KIND_OmittedArraySizeExpressionToken || ck == CS_SYNTAX_KIND_OmittedTypeArgumentToken) {
        return zero;
    }
    if (pk == CS_SYNTAX_KIND_CloseBracketToken && ppk == CS_SYNTAX_KIND_AttributeList && pp_parent == CS_SYNTAX_KIND_Parameter) {
        return (CsFormatSpaces){true, ck == CS_SYNTAX_KIND_OpenBracketToken ? 0 : 1, CS_FORMAT_FORCE_SPACES_IF_SINGLE};
    }
    if (ck == CS_SYNTAX_KIND_OpenParenToken && pk == CS_SYNTAX_KIND_ThisKeyword) return one;
    if (pk == CS_SYNTAX_KIND_NewKeyword) {
        int s = (ppk == CS_SYNTAX_KIND_ConstructorConstraint || ppk == CS_SYNTAX_KIND_ImplicitObjectCreationExpression ||
                 ppk == CS_SYNTAX_KIND_ImplicitArrayCreationExpression)
                    ? 0
                    : 1;
        return (CsFormatSpaces){true, s, CS_FORMAT_FORCE_SPACES_IF_SINGLE};
    }
    if (ck == CS_SYNTAX_KIND_OpenParenToken) {
        if (pk == CS_SYNTAX_KIND_IdentifierToken || pk == CS_SYNTAX_KIND_DefaultKeyword || pk == CS_SYNTAX_KIND_BaseKeyword || pk == CS_SYNTAX_KIND_ThisKeyword ||
            pk == CS_SYNTAX_KIND_ExtensionKeyword || (pk == CS_SYNTAX_KIND_GreaterThanToken && (ppk == CS_SYNTAX_KIND_TypeParameterList || ppk == CS_SYNTAX_KIND_TypeArgumentList)) || argument_paren) {
            return zero;
        }
    }
    if ((pk == CS_SYNTAX_KIND_OpenParenToken && ck == CS_SYNTAX_KIND_CloseParenToken) ||
        (pk == CS_SYNTAX_KIND_OpenBracketToken && ck == CS_SYNTAX_KIND_CloseBracketToken)) return zero;
    if (pk == CS_SYNTAX_KIND_CommaToken && ck == CS_SYNTAX_KIND_OpenBracketToken && (cp_class & kAttributeList)) {
        return one;
    }
    if (pk == CS_SYNTAX_KIND_CloseBracketToken && (pp_class & kAttributeList)) return (CsFormatSpaces){true, 0, CS_FORMAT_PRESERVE_SPACES};
    switch (ck) {
    case CS_SYNTAX_KIND_CloseParenToken:
    case CS_SYNTAX_KIND_CloseBracketToken:
    case CS_SYNTAX_KIND_CommaToken:
    case CS_SYNTAX_KIND_DotToken:
    case CS_SYNTAX_KIND_MinusGreaterThanToken: return zero;
    default: break;
    }
    if (ck == CS_SYNTAX_KIND_OpenBracketToken && cpk != CS_SYNTAX_KIND_CollectionExpression && cpk != CS_SYNTAX_KIND_AttributeList &&
        !((pk == CS_SYNTAX_KIND_OpenBraceToken || pk == CS_SYNTAX_KIND_CommaToken) &&
          ppk == CS_SYNTAX_KIND_ObjectInitializerExpression)) {
        if ((pk == CS_SYNTAX_KIND_OpenBraceToken && ppk == CS_SYNTAX_KIND_AccessorList) || last_accessor) {
            return one;
        }
        return zero;
    }
    if (ck == CS_SYNTAX_KIND_ColonToken) {
        if (cpk == CS_SYNTAX_KIND_AttributeTargetSpecifier || cpk == CS_SYNTAX_KIND_CaseSwitchLabel || cpk == CS_SYNTAX_KIND_CasePatternSwitchLabel ||
            cpk == CS_SYNTAX_KIND_DefaultSwitchLabel || cpk == CS_SYNTAX_KIND_ExpressionColon || cpk == CS_SYNTAX_KIND_LabeledStatement ||
            cpk == CS_SYNTAX_KIND_NameColon || cpk == CS_SYNTAX_KIND_SwitchExpressionArm) {
            return zero;
        }
    }
    if (ppk == CS_SYNTAX_KIND_CastExpression && pk == CS_SYNTAX_KIND_CloseParenToken) return zero;
    {
        if (ppk == CS_SYNTAX_KIND_TypeArgumentList || ppk == CS_SYNTAX_KIND_TypeParameterList || ppk == CS_SYNTAX_KIND_FunctionPointerType) {
            if (pk == CS_SYNTAX_KIND_LessThanToken) return zero;
            if (pk == CS_SYNTAX_KIND_GreaterThanToken && ck == CS_SYNTAX_KIND_GreaterThanToken) return zero;
        }
    }
    if ((ck == CS_SYNTAX_KIND_LessThanToken || ck == CS_SYNTAX_KIND_GreaterThanToken) &&
        (cpk == CS_SYNTAX_KIND_TypeArgumentList || cpk == CS_SYNTAX_KIND_TypeParameterList)) {
        return zero;
    }
    if ((pk == CS_SYNTAX_KIND_PlusPlusToken || pk == CS_SYNTAX_KIND_MinusMinusToken) && (pp_class & kPrefixUnaryExpression)) {
        return zero;
    }
    if ((ck == CS_SYNTAX_KIND_PlusPlusToken || ck == CS_SYNTAX_KIND_MinusMinusToken) && (cp_class & kPostfixUnaryExpression)) {
        return zero;
    }
    if (ck == CS_SYNTAX_KIND_QuestionToken && cpk == CS_SYNTAX_KIND_ConditionalAccessExpression) return zero;
    if (ck == CS_SYNTAX_KIND_QuestionToken && (cpk == CS_SYNTAX_KIND_NullableType || cpk == CS_SYNTAX_KIND_ClassConstraint)) {
        return zero;
    }
    if (ck == CS_SYNTAX_KIND_QuestionToken && pp_parent == CS_SYNTAX_KIND_ArrayType) return (CsFormatSpaces){true, 0, CS_FORMAT_FORCE_SPACES};
    if (ck == CS_SYNTAX_KIND_ExclamationToken && cpk == CS_SYNTAX_KIND_SuppressNullableWarningExpression) {
        return zero;
    }
    if (ck == CS_SYNTAX_KIND_AsteriskToken && (cp_class & kPointerType)) return zero;
    if (pk == CS_SYNTAX_KIND_AsteriskToken && (pp_class & kPrefixUnaryExpression)) return zero;
    switch (pk) {
    case CS_SYNTAX_KIND_OpenParenToken:
    case CS_SYNTAX_KIND_OpenBracketToken:
    case CS_SYNTAX_KIND_DotToken:
    case CS_SYNTAX_KIND_MinusGreaterThanToken: return zero;
    case CS_SYNTAX_KIND_CloseParenToken:
    case CS_SYNTAX_KIND_CloseBracketToken: return (CsFormatSpaces){true, pk == ck ? 0 : 1, CS_FORMAT_FORCE_SPACES_IF_SINGLE};
    default: break;
    }
    if (prev_prefix_sign && !cur_prefix_sign) return zero;
    if (prev_prefix_sign && cur_prefix_sign && pk != ck) {
        return zero;
    }
    if (pk == CS_SYNTAX_KIND_ExclamationToken && ppk != CS_SYNTAX_KIND_SuppressNullableWarningExpression) {
        return zero;
    }
    if (pk == CS_SYNTAX_KIND_TildeToken && ((pp_class & kPrefixUnaryExpression) || (pp_class & kDestructorDeclaration))) {
        return zero;
    }
    if (pk == CS_SYNTAX_KIND_AmpersandToken && (pp_class & kPrefixUnaryExpression)) return zero;
    if (pk == CS_SYNTAX_KIND_ColonColonToken || ck == CS_SYNTAX_KIND_ColonColonToken) return zero;
    // DefaultOperationProvider.
    return (CsFormatSpaces){true, ck == CS_SYNTAX_KIND_EndOfFileToken ? 0 : 1, CS_FORMAT_DEFAULT_SPACES_IF_SINGLE};
}

void cs_format_token_based_spaces(CsSyntaxKind pk, CsSyntaxKind ck, CsSyntaxKind ppk, CsSyntaxKind cpk,
                                  CsSyntaxKind pp_parent, bool argument_paren, bool last_accessor, CsFormatSpaces* out) {
    *out = token_based_spaces(pk, ck, ppk, cpk, pp_parent, argument_paren, last_accessor);
}

static CsFormatLines token_based_newlines(CsSyntaxKind pk, CsSyntaxKind ck, CsSyntaxKind ppk, CsSyntaxKind cpk,
                                         CsSyntaxKind pp_parent, CsFormatNewlineHints hints) {
    if (ck == CS_SYNTAX_KIND_OpenBraceToken) {
        if (cpk == CS_SYNTAX_KIND_Interpolation) return (CsFormatLines){0};
        if (!hints.open_paren_of_expression) return (CsFormatLines){true, 1, CS_FORMAT_PRESERVE_LINES};
    } else if (ck == CS_SYNTAX_KIND_CloseBraceToken) {
        if (cpk == CS_SYNTAX_KIND_Interpolation) return (CsFormatLines){0};
        return (CsFormatLines){true, 1, CS_FORMAT_PRESERVE_LINES};
    }
    if (pk == CS_SYNTAX_KIND_CloseBraceToken && ck == CS_SYNTAX_KIND_WhileKeyword) return (CsFormatLines){true, 0, CS_FORMAT_PRESERVE_LINES};
    if (pk == CS_SYNTAX_KIND_CloseBraceToken) {
        if (ppk == CS_SYNTAX_KIND_Interpolation) return (CsFormatLines){0};
        if (!hints.close_brace_expression) {
            if (ck != CS_SYNTAX_KIND_SemicolonToken && !hints.after_brace_continuation) {
                return (CsFormatLines){true, 1, CS_FORMAT_PRESERVE_LINES};
            }
        }
    } else if (pk == CS_SYNTAX_KIND_OpenBraceToken) {
        if (ppk == CS_SYNTAX_KIND_Interpolation) return (CsFormatLines){0};
        return (CsFormatLines){true, 1, CS_FORMAT_PRESERVE_LINES};
    }
    if (pk == CS_SYNTAX_KIND_CommaToken &&
        ((cs_format_class_bits(ppk) & kInitializerExpression) || ppk == CS_SYNTAX_KIND_AnonymousObjectCreationExpression)) return (CsFormatLines){true, 1, CS_FORMAT_PRESERVE_LINES};
    if ((pk == CS_SYNTAX_KIND_CommaToken && ppk == CS_SYNTAX_KIND_CollectionExpression)) return (CsFormatLines){true, 1, CS_FORMAT_PRESERVE_LINES};
    if ((pk == CS_SYNTAX_KIND_CommaToken && ppk == CS_SYNTAX_KIND_SwitchExpression)) return (CsFormatLines){true, 1, CS_FORMAT_PRESERVE_LINES};
    if ((pk == CS_SYNTAX_KIND_CommaToken && ppk == CS_SYNTAX_KIND_PropertyPatternClause)) return (CsFormatLines){true, 0, CS_FORMAT_PRESERVE_LINES};
    if (pk == CS_SYNTAX_KIND_ElseKeyword) {
        bool else_if_same_line = ck == CS_SYNTAX_KIND_IfKeyword && hints.else_if_same_line;
        if (!else_if_same_line) return (CsFormatLines){true, 1, CS_FORMAT_PRESERVE_LINES};
    }
    if ((pk == CS_SYNTAX_KIND_CommaToken && ppk == CS_SYNTAX_KIND_EnumDeclaration)) return (CsFormatLines){true, 0, CS_FORMAT_PRESERVE_LINES};
    if (hints.label_colon) return (CsFormatLines){true, 1, CS_FORMAT_PRESERVE_LINES};
    if (pk == CS_SYNTAX_KIND_CloseParenToken && cs_format_embedded_owner_with_close_paren(ppk)) {
        return (CsFormatLines){true, 1, CS_FORMAT_PRESERVE_LINES};
    }
    if (pk == CS_SYNTAX_KIND_DoKeyword && ppk == CS_SYNTAX_KIND_DoStatement) return (CsFormatLines){true, 1, CS_FORMAT_PRESERVE_LINES};
    if (hints.for_semicolon) return (CsFormatLines){0};
    if (pk == CS_SYNTAX_KIND_SemicolonToken && (ck == CS_SYNTAX_KIND_CaseKeyword || ck == CS_SYNTAX_KIND_DefaultKeyword || ck == CS_SYNTAX_KIND_ElseKeyword)) {
        return (CsFormatLines){true, 1, CS_FORMAT_PRESERVE_LINES};
    }
    if (pk == CS_SYNTAX_KIND_SemicolonToken) {
        if (ppk == CS_SYNTAX_KIND_UsingDirective) return (CsFormatLines){true, 1, CS_FORMAT_PRESERVE_LINES};
        if (ppk == CS_SYNTAX_KIND_FileScopedNamespaceDeclaration) return (CsFormatLines){true, 2, CS_FORMAT_PRESERVE_LINES};
        return (CsFormatLines){true, 0, CS_FORMAT_PRESERVE_LINES};
    }
    if (ck == CS_SYNTAX_KIND_SemicolonToken && cpk == CS_SYNTAX_KIND_EmptyStatement &&
        hints.empty_statement_at_boundary) {
        return (CsFormatLines){true, 1, CS_FORMAT_FORCE_LINES_IF_SINGLE};
    }
    if (pk == CS_SYNTAX_KIND_CloseBracketToken && (cs_format_class_bits(ppk) & kAttributeList)) {
        if (pp_parent == CS_SYNTAX_KIND_CompilationUnit ||
            (cs_format_class_bits(pp_parent) & (kMemberDeclaration | kAccessorDeclaration))) {
            return (CsFormatLines){true, 1, CS_FORMAT_PRESERVE_LINES};
        }
        return (CsFormatLines){true, 0, CS_FORMAT_PRESERVE_LINES};
    }
    return (CsFormatLines){0};
}

void cs_format_token_based_newlines(CsSyntaxKind pk, CsSyntaxKind ck, CsSyntaxKind ppk, CsSyntaxKind cpk,
                                    CsSyntaxKind pp_parent, CsFormatNewlineHints hints, CsFormatLines* out) {
    *out = token_based_newlines(pk, ck, ppk, cpk, pp_parent, hints);
}
