#include "c_format_costs.h"

#include "c_format_token_kind.h"
#include "c_format_token_traits.h"

static CFmtCostToken describe(CFmtCostDescribe get, const void *token)
{
    return token ? get(token) : (CFmtCostToken){0};
}

static CFmtCostToken non_comment(CFmtCostDescribe get, const void *token, bool forward)
{
    CFmtCostToken info = describe(get, token);
    while (info.kind == CFMT_TOK_comment)
        info = describe(get, forward ? info.next : info.previous);
    return info;
}

static bool is_if(CFmtCostDescribe get, CFmtCostToken token)
{
    if (token.kind == CFMT_TOK_kw_if) return true;
    while (token.kind == CFMT_TOK_comment && token.previous)
        token = get(token.previous);
    return (token.kind == CFMT_TOK_kw_constexpr || token.kind == CFMT_TOK_identifier) &&
           non_comment(get, token.previous, false).kind == CFMT_TOK_kw_if;
}

static bool closes_scope(CFmtCostToken token)
{
    return token.kind == CFMT_TOK_r_paren || token.kind == CFMT_TOK_r_brace ||
           token.kind == CFMT_TOK_r_square || token.type == CFMT_TT_TemplateCloser;
}

static bool opens_scope(CFmtCostToken token)
{
    return token.kind == CFMT_TOK_l_paren || token.kind == CFMT_TOK_l_brace ||
           token.kind == CFMT_TOK_l_square || token.type == CFMT_TT_TemplateOpener;
}

static bool member_access(CFmtCostToken token)
{
    return (token.kind == CFMT_TOK_arrow || token.kind == CFMT_TOK_period) &&
           token.type != CFMT_TT_DesignatedInitializerPeriod &&
           token.type != CFMT_TT_TrailingReturnArrow && token.type != CFMT_TT_LambdaArrow;
}

unsigned cfmt_split_penalty(const CFmtSplitCosts *costs, const void *at, bool in_function)
{
    CFmtCostDescribe get = costs->describe;
    CFmtCostToken right = get(at);
    CFmtCostToken left = get(right.previous);
    if (left.kind == CFMT_TOK_semi) return 0;
    if (right.kind == CFMT_TOK_identifier && describe(get, right.next).type == CFMT_TT_DictLiteral) return 1;
    if (right.kind == CFMT_TOK_l_square) {
        if (left.kind == CFMT_TOK_r_square) return 200;
        if (right.type == CFMT_TT_LambdaLSquare && left.kind == CFMT_TOK_equal) return 35;
        if (right.type != CFMT_TT_ObjCMethodExpr && right.type != CFMT_TT_LambdaLSquare &&
            right.type != CFMT_TT_ArrayInitializerLSquare && right.type != CFMT_TT_DesignatedInitializerLSquare &&
            right.type != CFMT_TT_AttributeSquare) return 500;
    }
    if (left.kind == CFMT_TOK_coloncolon) return costs->scope_resolution;
    if (right.type == CFMT_TT_StartOfName || right.type == CFMT_TT_FunctionDeclarationName) {
        if (right.multi_variable && non_comment(get, costs->first, true).kind == CFMT_TOK_kw_for) return 3;
        if (left.type == CFMT_TT_StartOfName) return 110;
        if (in_function && right.nesting == 0) return costs->return_type;
        return 200;
    }
    if (right.type == CFMT_TT_PointerOrReference) return 190;
    if (right.type == CFMT_TT_LambdaArrow) return 110;
    if (left.kind == CFMT_TOK_equal && right.kind == CFMT_TOK_l_brace) return 160;
    if (left.type == CFMT_TT_CastRParen) return 100;
    if (left.kind == CFMT_TOK_kw_struct || left.kind == CFMT_TOK_kw_union) return 5000;
    if (left.kind == CFMT_TOK_comment) return 1000;
    if (left.type == CFMT_TT_RangeBasedForLoopColon || left.type == CFMT_TT_InheritanceColon ||
        left.type == CFMT_TT_CtorInitializerColon) return 2;
    if (member_access(right)) {
        if (right.next_operator && closes_scope(describe(get, get(right.next_operator).previous)) &&
            costs->member_access > 35) return 35;
        return costs->member_access;
    }
    if (right.type == CFMT_TT_TrailingAnnotation && describe(get, right.next).kind != CFMT_TOK_l_paren) {
        if (non_comment(get, costs->first, true).type == CFMT_TT_ObjCMethodSpecifier) return 10;
        unsigned base = left.kind == CFMT_TOK_r_paren ? 100 : 120;
        return base + (right.text.len < 10 ? 50u : 0u);
    }
    if (left.kind == CFMT_TOK_equal && non_comment(get, costs->first, true).kind == CFMT_TOK_kw_for) return 4;
    if (right.type == CFMT_TT_SelectorName) return 0;
    if (left.kind == CFMT_TOK_colon && left.type == CFMT_TT_ObjCMethodExpr)
        return costs->might_be_function ? 50 : 500;
    if (left.kind == CFMT_TOK_l_paren) {
        if (costs->open_paren) return costs->open_paren;
        if (in_function) return 100;
        CFmtCostToken before = describe(get, left.previous);
        if (before.kind == CFMT_TOK_kw_for || before.kind == CFMT_TOK_kw__Generic || is_if(get, before))
            return 1000;
    }
    if (left.kind == CFMT_TOK_equal && in_function) return 110;
    if (right.kind == CFMT_TOK_r_brace) return 1;
    if (left.type == CFMT_TT_TemplateOpener) return 100;
    if (opens_scope(left)) return left.parameters > 1 ? costs->first_argument : 19;
    if (left.type == CFMT_TT_UnaryOperator) return 60;
    if ((left.kind == CFMT_TOK_plus || left.kind == CFMT_TOK_comma) &&
        (left.next_operator || left.operator_index != 0)) {
        CFmtCostToken before = describe(get, left.previous);
        if (cfmt_token_is_label_string(before.kind, before.text)) return 50;
    }
    bool left_label = cfmt_token_is_label_string(left.kind, left.text);
    if (right.kind == CFMT_TOK_plus && left_label && (right.next_operator || right.operator_index != 0)) return 25;
    if (left.kind == CFMT_TOK_comma) return 1;
    if (right.kind == CFMT_TOK_lessless) {
        if (left_label && (right.next_operator || right.operator_index != 1)) return 25;
        return left.kind != CFMT_TOK_r_paren || right.operator_index > 0 ? 2 : 1;
    }
    if (left.closes_template) return costs->template_declaration;
    if (left.type == CFMT_TT_ConditionalExpr) return CFMT_PREC_CONDITIONAL;
    CFmtPrecedence level = cfmt_token_precedence(left.kind);
    if (level == CFMT_PREC_UNKNOWN) level = cfmt_token_precedence(right.kind);
    if (level == CFMT_PREC_ASSIGNMENT) return costs->assignment;
    return level == CFMT_PREC_UNKNOWN ? 3 : (unsigned)level;
}

void cfmt_unbreakable_tail_lengths(void *last, CFmtCostDescribe get, void (*set_length)(void *, unsigned))
{
    unsigned length = 0;
    for (void *token = last; token; ) {
        CFmtCostToken info = get(token);
        set_length(token, length);
        if (info.can_break || info.kind == CFMT_TOK_comment || info.kind == CFMT_TOK_string_literal)
            length = 0;
        else
            length += info.column_width + info.spaces;
        token = info.previous;
    }
}
