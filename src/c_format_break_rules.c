#include "c_format_break_rules.h"

#include "c_format_token_kind.h"
#include "c_format_token_traits.h"

static CFmtBreakToken describe(const CFmtBreakRules *rules, const void *token)
{
    return token ? rules->describe(token) : (CFmtBreakToken){0};
}

static CFmtBreakToken skip_comments(const CFmtBreakRules *rules, const void *start)
{
    CFmtBreakToken token = describe(rules, start);
    while (token.kind == CFMT_TOK_comment && token.next) token = describe(rules, token.next);
    return token;
}

static bool trailing_comment(const CFmtBreakRules *rules, CFmtBreakToken token)
{
    return token.kind == CFMT_TOK_comment &&
           (token.type == CFMT_TT_LineComment || !token.next || describe(rules, token.next).newlines > 0);
}

static bool is_allman_brace(CFmtBreakToken token)
{
    return token.kind == CFMT_TOK_l_brace && token.brace == CFMT_BRACE_BLOCK &&
           token.type != CFMT_TT_ObjCBlockLBrace && token.type != CFMT_TT_LambdaLBrace &&
           token.type != CFMT_TT_DictLiteral;
}

static bool initializer_open(CFmtBreakToken token)
{
    return token.kind == CFMT_TOK_l_brace || token.type == CFMT_TT_ArrayInitializerLSquare;
}

bool cfmt_must_break_before(const CFmtBreakRules *rules, const void *at)
{
    CFmtBreakToken right = describe(rules, at);
    if (right.newlines > 1 && rules->preserve_empty_lines) return true;
    CFmtBreakToken left = describe(rules, right.previous);
    if (rules->break_adjacent_strings && cfmt_token_is_string(left.kind) && cfmt_token_is_string(right.kind))
        return true;

    CFmtBreakToken before_closing = {0};
    if (initializer_open(left) && left.brace != CFMT_BRACE_BLOCK && left.matching)
        before_closing = describe(rules, describe(rules, left.matching).previous);
    else if (initializer_open(describe(rules, right.matching)))
        before_closing = left;
    if (before_closing.kind == CFMT_TOK_comma || trailing_comment(rules, before_closing)) return true;
    if (right.kind == CFMT_TOK_comment)
        return left.brace != CFMT_BRACE_INITIALIZER && left.type != CFMT_TT_CtorInitializerColon &&
               right.newlines > 0 && right.unescaped_newline;
    if (trailing_comment(rules, left) || left.unterminated_literal) return true;
    if (left.kind == CFMT_TOK_string_literal && right.kind == CFMT_TOK_lessless &&
        describe(rules, left.previous).kind == CFMT_TOK_lessless &&
        describe(rules, right.next).kind == CFMT_TOK_string_literal)
        return right.newlines > 0;
    if (right.type == CFMT_TT_InlineASMBrace) return right.unescaped_newline;
    if (is_allman_brace(left) || is_allman_brace(right)) {
        CFmtBreakToken first = skip_comments(rules, rules->first);
        if (rules->wrap_enum && (first.kind == CFMT_TOK_kw_enum ||
            (first.kind == CFMT_TOK_kw_typedef && skip_comments(rules, first.next).kind == CFMT_TOK_kw_enum)))
            return true;
        if (right.type != CFMT_TT_FunctionLBrace) return first.kind == CFMT_TOK_kw_struct && rules->wrap_struct;
    }
    return left.type == CFMT_TT_ObjCBlockLBrace && rules->no_short_blocks;
}

static bool member_access(CFmtBreakToken token)
{
    return (token.kind == CFMT_TOK_arrow || token.kind == CFMT_TOK_period) &&
           token.type != CFMT_TT_DesignatedInitializerPeriod &&
           token.type != CFMT_TT_TrailingReturnArrow && token.type != CFMT_TT_LambdaArrow;
}

bool cfmt_can_break_before(const CFmtBreakRules *rules, const void *at)
{
    CFmtBreakToken right = describe(rules, at);
    CFmtBreakToken left = describe(rules, right.previous);
    if (right.kind == CFMT_TOK_r_brace) return describe(rules, right.matching).brace == CFMT_BRACE_BLOCK;
    if (right.kind == CFMT_TOK_r_paren || right.type == CFMT_TT_TemplateCloser || left.kind == CFMT_TOK_at)
        return false;
    if (right.type == CFMT_TT_PointerOrReference) {
        CFmtBreakToken after = describe(rules, right.next);
        return rules->multi_variable_decl ||
               (rules->align_pointers_right && after.type != CFMT_TT_FunctionDeclarationName &&
                after.kind != CFMT_TOK_kw_const);
    }
    if (right.type == CFMT_TT_StartOfName || right.type == CFMT_TT_FunctionDeclarationName ||
        right.type == CFMT_TT_ClassHeadName) return true;
    if (left.type == CFMT_TT_PointerOrReference) return false;
    if (trailing_comment(rules, right)) return left.brace == CFMT_BRACE_INITIALIZER;
    if (left.kind == CFMT_TOK_question && right.kind == CFMT_TOK_colon) return false;
    if (right.type == CFMT_TT_ConditionalExpr || right.kind == CFMT_TOK_question) return rules->break_before_ternary;
    if (left.type == CFMT_TT_ConditionalExpr || left.kind == CFMT_TOK_question) return !rules->break_before_ternary;
    if (left.type == CFMT_TT_InheritanceColon) return false;
    if (right.type == CFMT_TT_InheritanceColon) return true;
    if (right.type == CFMT_TT_ObjCMethodExpr && right.kind != CFMT_TOK_r_square && left.type != CFMT_TT_SelectorName)
        return true;
    if (right.kind == CFMT_TOK_colon && right.type != CFMT_TT_CtorInitializerColon &&
        right.type != CFMT_TT_InlineASMColon && right.type != CFMT_TT_BitFieldColon) return false;
    if (left.kind == CFMT_TOK_colon && (left.type == CFMT_TT_DictLiteral || left.type == CFMT_TT_ObjCMethodExpr))
        return true;
    if (right.type == CFMT_TT_SelectorName ||
        (right.kind == CFMT_TOK_identifier && describe(rules, right.next).type == CFMT_TT_ObjCMethodExpr))
        return left.kind != CFMT_TOK_period;
    if (left.closes_template || left.type == CFMT_TT_FunctionAnnotationRParen) return true;
    if (right.type == CFMT_TT_RangeBasedForLoopColon) return false;
    if (left.type == CFMT_TT_RangeBasedForLoopColon) return true;
    if (left.type == CFMT_TT_TemplateCloser && right.type == CFMT_TT_TemplateOpener) return true;
    if ((left.kind == CFMT_TOK_greater && right.kind == CFMT_TOK_greater) ||
        (left.kind == CFMT_TOK_less && right.kind == CFMT_TOK_less)) return false;
    if (left.type == CFMT_TT_TemplateCloser || left.type == CFMT_TT_UnaryOperator ||
        left.type == CFMT_TT_AttributeLParen) return false;
    if (left.kind == CFMT_TOK_l_paren) {
        uint8_t before = describe(rules, left.previous).type;
        if (left.type == CFMT_TT_TypeDeclarationParen || before == CFMT_TT_BinaryOperator ||
            before == CFMT_TT_CastRParen) return false;
    }
    if (right.type == CFMT_TT_ImplicitStringLiteral) return false;
    if (right.kind == CFMT_TOK_r_square && describe(rules, right.matching).type == CFMT_TT_LambdaLSquare)
        return false;
    if (left.type == CFMT_TT_TrailingAnnotation) {
        return right.kind != CFMT_TOK_l_brace && right.kind != CFMT_TOK_semi && right.kind != CFMT_TOK_equal &&
               right.kind != CFMT_TOK_l_paren && right.kind != CFMT_TOK_less && right.kind != CFMT_TOK_coloncolon;
    }
    if (right.attribute) return true;
    if (right.kind == CFMT_TOK_l_square && right.type == CFMT_TT_AttributeSquare)
        return left.type != CFMT_TT_AttributeSquare;
    if (right.kind == CFMT_TOK_identifier &&
        describe(rules, right.next).type == CFMT_TT_DictLiteral) return true;
    if (left.kind == CFMT_TOK_identifier && right.kind == CFMT_TOK_string_literal) return true;
    if (left.type == CFMT_TT_CtorInitializerColon) return false;
    if (right.type == CFMT_TT_CtorInitializerColon || left.type == CFMT_TT_ArrayInitializerLSquare) return true;
    if ((cfmt_token_precedence(left.kind) > CFMT_PREC_COMMA || left.type == CFMT_TT_BinaryOperator) &&
        left.kind != CFMT_TOK_lessless) return true;
    if ((left.type == CFMT_TT_AttributeSquare && right.kind == CFMT_TOK_l_square) ||
        (left.kind == CFMT_TOK_r_square && right.type == CFMT_TT_AttributeSquare)) return false;
    return left.kind == CFMT_TOK_comma || left.kind == CFMT_TOK_coloncolon || left.kind == CFMT_TOK_semi ||
           left.kind == CFMT_TOK_l_brace || left.kind == CFMT_TOK_kw_struct || left.kind == CFMT_TOK_comment ||
           member_access(right) || right.type == CFMT_TT_TrailingReturnArrow || right.type == CFMT_TT_LambdaArrow ||
           right.kind == CFMT_TOK_lessless || right.kind == CFMT_TOK_colon || right.kind == CFMT_TOK_l_square ||
           right.kind == CFMT_TOK_at || (left.kind == CFMT_TOK_r_paren &&
           (right.kind == CFMT_TOK_identifier || right.kind == CFMT_TOK_kw_const)) ||
           (left.kind == CFMT_TOK_l_paren && right.kind != CFMT_TOK_r_paren) ||
           (left.type == CFMT_TT_TemplateOpener && right.type != CFMT_TT_TemplateCloser);
}
