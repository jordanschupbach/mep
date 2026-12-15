#include "c_format_spacing.h"

#include "c_format_token_kind.h"
#include "c_format_token_traits.h"

#define K(token, value) ((token).kind == CFMT_TOK_##value)
#define T(token, value) ((token).type == CFMT_TT_##value)
#define B(token, value) ((token).brace == value)

static CFmtSpaceToken describe(const CFmtSpaceRules *rules, const void *token)
{
    return token ? rules->describe(token) : (CFmtSpaceToken){0};
}

static const void *skip_comments(const CFmtSpaceRules *rules, const void *token, bool forwards)
{
    while (token) {
        CFmtSpaceToken info = describe(rules, token);
        if (!K(info, comment)) break;
        token = forwards ? info.next : info.previous;
    }
    return token;
}

static CFmtSpaceToken non_comment(const CFmtSpaceRules *rules, const void *token, bool forwards)
{
    return describe(rules, skip_comments(rules, token, forwards));
}

static bool starts_init(const CFmtSpaceRules *rules)
{
    CFmtSpaceToken first = non_comment(rules, rules->first, true);
    return K(first, kw_for) || K(first, kw_if) || K(first, kw_switch);
}

static bool type_or_identifier(CFmtSpaceToken token)
{
    return K(token, kw_auto) || K(token, identifier) || cfmt_token_is_type_name(token.kind, token.text);
}

static bool pointer_token(CFmtSpaceToken token)
{
    return K(token, star) || K(token, amp) || K(token, ampamp);
}

static bool ends_with_dict(const CFmtSpaceRules *rules, const void *token)
{
    CFmtSpaceToken last = non_comment(rules, token, false);
    return T(last, DictLiteral) && K(non_comment(rules, last.previous, false), at);
}

static bool space_between(const CFmtSpaceRules *rules, const void *left_ptr, const void *at,
                          CFmtSpaceToken left, CFmtSpaceToken right)
{
    if (K(left, kw_return) && !(K(right, semi) || K(right, r_paren) || K(right, hashhash))) return true;
    if (K(right, hashhash)) return K(left, hash);
    if (K(left, hashhash) || K(left, hash)) return K(right, hash);
    if (B(left, CFMT_BRACE_BLOCK) && K(right, r_brace) && right.matching == left_ptr && !rules->has_children)
        return false; // SpaceInEmptyBlock
    if (K(left, kw_auto) &&
        (T(right, LambdaLBrace) || T(right, FunctionLBrace) || T(right, FunctionTypeLParen)))
        return true;
    if (K(left, kw_auto) && (K(right, l_paren) || K(right, l_brace))) return false;
    const void *before_left = left.previous;
    if (K(left, l_paren) || K(right, r_paren)) return false; // SpacesInParens: Never
    if (K(right, semi) || K(right, comma)) return false;
    if (K(left, exclaim) || K(left, tilde)) return false;
    if (K(left, at) && (K(right, identifier) || K(right, string_literal) || K(right, char_constant) ||
                        K(right, numeric_constant) || K(right, l_paren) || K(right, l_brace) ||
                        K(right, kw_true) || K(right, kw_false))) {
        return false;
    }
    if (K(left, colon)) return !T(left, ObjCMethodExpr);
    if (K(left, coloncolon)) return false;
    if (K(left, less) || (K(right, greater) || K(right, less))) return false;
    if (K(right, ellipsis)) {
        return cfmt_token_is_literal(left.kind) ||
               (K(left, identifier) && before_left && K(describe(rules, before_left), kw_case));
    }
    if (K(left, l_square) && K(right, amp)) return false;
    if (T(right, PointerOrReference)) {
        if (K(left, r_paren) && rules->function_decl) {
            if (!left.matching) return true;
            const void *before_match = skip_comments(rules, describe(rules, left.matching).previous, false);
            if (!before_match || !T(left, TypeDeclarationParen)) return true;
        }
        if (cfmt_token_is_literal(left.kind)) return true;
        if (type_or_identifier(left) && right.next && describe(rules, right.next).next &&
            T(describe(rules, describe(rules, right.next).next), RangeBasedForLoopColon)) {
            return rules->pointer_alignment != CFMT_POINTER_LEFT;
        }
        return !(T(left, PointerOrReference) || K(left, l_paren)) &&
               (rules->pointer_alignment != CFMT_POINTER_LEFT ||
                (rules->multi_variable_decl &&
                 (left.nesting == 0 || (left.nesting == 1 && starts_init(rules)))));
    }
    if (T(right, FunctionTypeLParen) && !K(left, l_paren) &&
        (!T(left, PointerOrReference) ||
         (rules->pointer_alignment != CFMT_POINTER_RIGHT && !rules->multi_variable_decl))) {
        return true;
    }
    if (T(left, PointerOrReference)) {
        if (cfmt_token_is_literal(right.kind)) return true;
        if (T(right, BlockComment)) return true;
        if (K(right, identifier) && (sv_eq_cstr(right.text, "override") || sv_eq_cstr(right.text, "final")) &&
            !T(right, StartOfName))
            return true;
        if (K(right, l_brace) && B(right, CFMT_BRACE_BLOCK)) return true;
        if (before_left && type_or_identifier(describe(rules, before_left)) && right.next &&
            T(describe(rules, right.next), RangeBasedForLoopColon))
            return rules->pointer_alignment != CFMT_POINTER_RIGHT;
        if (T(right, PointerOrReference) || T(right, ArraySubscriptLSquare) || K(right, l_paren)) return false;
        if (rules->pointer_alignment == CFMT_POINTER_RIGHT) return false;
        if (rules->multi_variable_decl &&
            (left.nesting == describe(rules, rules->first).nesting ||
             ((left.nesting == describe(rules, rules->first).nesting + 1) && starts_init(rules)))) {
            return false;
        }
        if (!before_left) return false;
        if (K(describe(rules, before_left), coloncolon)) {
            if (!K(left, star)) return false;
            CFmtSpaceToken first = non_comment(rules, at, true);
            if (!K(first, identifier) || !K(non_comment(rules, first.next, true), r_paren)) return true;
            const void *lparen = describe(rules, right.next).matching;
            return !lparen || !T(describe(rules, lparen), FunctionTypeLParen);
        }
        return !(K(describe(rules, before_left), l_paren) || K(describe(rules, before_left), l_square));
    }
    if (K(left, ellipsis) && before_left && pointer_token(describe(rules, before_left)))
        return rules->pointer_alignment != CFMT_POINTER_RIGHT;
    if (K(right, star) && K(left, l_paren)) return false;
    if (K(left, star) && pointer_token(right)) return false;
    if (pointer_token(right)) {
        const void *prior = left_ptr;
        while (prior) {
            CFmtSpaceToken token = describe(rules, prior);
            if (K(token, identifier) || cfmt_token_is_type_name(token.kind, token.text) ||
                K(token, coloncolon)) {
                prior = skip_comments(rules, token.previous, false);
                continue;
            }
            if (T(token, TemplateCloser) && token.matching) {
                prior = skip_comments(rules, describe(rules, token.matching).previous, false);
                continue;
            }
            if (K(token, kw_const) || K(token, kw_volatile))
                return rules->pointer_alignment != CFMT_POINTER_LEFT;
            break;
        }
    }
    // SpacesInContainerLiterals: true in LLVM style.
    if (K(left, l_square)) return T(left, ArrayInitializerLSquare) && !K(right, r_square);
    if (K(right, r_square))
        return right.matching && T(describe(rules, right.matching), ArrayInitializerLSquare);
    if (K(right, l_square) &&
        !(T(right, ObjCMethodExpr) || T(right, LambdaLSquare) || T(right, DesignatedInitializerLSquare) ||
          T(right, StructuredBindingLSquare) || T(right, AttributeSquare)) &&
        !(K(left, numeric_constant) || T(left, DictLiteral))) {
        return false;
    }
    if (K(left, l_brace) && K(right, r_brace)) return left.has_children;
    if ((K(left, l_brace) && !B(left, CFMT_BRACE_BLOCK)) ||
        (K(right, r_brace) && right.matching && !B(describe(rules, right.matching), CFMT_BRACE_BLOCK))) {
        return false; // Cpp11BracedListStyle
    }
    if (T(left, BlockComment)) {
        StrView text = left.text;
        return !sv_ends_with(text, SV_LIT("=*/"));
    }
    if (T(left, TemplateCloser) && T(right, AttributeSquare)) return true;
    if (K(right, l_paren)) {
        if (T(left, TemplateCloser) && !T(right, FunctionTypeLParen))
            return rules->before_parens == CFMT_PARENS_ALWAYS;
        if (T(left, AttributeRParen) || (K(left, r_square) && T(left, AttributeSquare))) return true;
        if (T(left, ForEachMacro)) return true; // AfterForeachMacros
        if (T(left, IfMacro)) return true;      // AfterIfMacros
        if (K(left, semi)) return true;
        CFmtSpaceToken last = non_comment(rules, left_ptr, false);
        bool left_is_if =
            K(left, kw_if) || ((K(last, kw_constexpr) || (K(last, identifier) && !rules->preprocessor)) &&
                               K(non_comment(rules, last.previous, false), kw_if));
        if ((K(left, kw_for) || K(left, kw_while) || K(left, kw_switch) || K(left, kw_case) ||
             T(left, ForEachMacro) || T(left, ObjCForIn)) ||
            (left.identifier && left.directive == CFMT_PP_elif) || left_is_if || T(right, ConditionLParen)) {
            return rules->before_parens != CFMT_PARENS_NEVER; // AfterControlStatements
        }
        if (rules->function_decl && T(right, FunctionDeclarationLParen))
            return rules->before_parens == CFMT_PARENS_ALWAYS;
        if (!rules->preprocessor && K(left, r_square) && left.matching &&
            T(describe(rules, left.matching), LambdaLSquare)) {
            return rules->before_parens == CFMT_PARENS_ALWAYS;
        }
        if (!before_left ||
            !(K(describe(rules, before_left), period) || K(describe(rules, before_left), arrow))) {
            if (K(left, identifier) && sv_eq_cstr(left.text, "__except"))
                return rules->before_parens != CFMT_PARENS_NEVER;
        }
        if (!rules->preprocessor && (left.identifier || K(left, r_paren)))
            return rules->before_parens == CFMT_PARENS_ALWAYS;
        return false;
    }
    if (K(left, at)) return false;
    if (T(right, UnaryOperator)) {
        return !(K(left, l_paren) || K(left, l_square) || K(left, at)) &&
               (!K(left, colon) || !T(left, ObjCMethodExpr));
    }
    if (((K(left, identifier) || K(left, greater) || K(left, r_square) || K(left, r_paren)) ||
         cfmt_token_is_type_name(left.kind, left.text)) &&
        K(right, l_brace) && skip_comments(rules, right.next, true) && !B(right, CFMT_BRACE_BLOCK)) {
        return false;
    }
    if (K(left, period) || K(right, period)) return false;
    if (K(right, hash) && K(left, identifier) &&
        (sv_eq_cstr(left.text, "L") || sv_eq_cstr(left.text, "u") || sv_eq_cstr(left.text, "U") ||
         sv_eq_cstr(left.text, "u8") || sv_eq_cstr(left.text, "LR") || sv_eq_cstr(left.text, "uR") ||
         sv_eq_cstr(left.text, "UR") || sv_eq_cstr(left.text, "u8R"))) {
        return false;
    }
    if (T(left, TemplateCloser) && left.matching && describe(rules, left.matching).previous &&
        (K(describe(rules, describe(rules, left.matching).previous), period) ||
         K(describe(rules, describe(rules, left.matching).previous), coloncolon))) {
        return false;
    }
    if (T(left, TemplateCloser) && K(right, l_square)) return false;
    if (K(left, l_brace) && ends_with_dict(rules, left_ptr)) return false;
    if (K(right, r_brace) && ends_with_dict(rules, right.matching)) return false;
    if (T(right, TrailingAnnotation) && (K(right, amp) || K(right, ampamp)) &&
        (K(left, kw_const) || K(left, kw_volatile)) && (!right.next || K(describe(rules, right.next), semi))) {
        return rules->pointer_alignment != CFMT_POINTER_LEFT;
    }
    return true;
}

bool cfmt_space_required_before(const CFmtSpaceRules *rules, const void *at)
{
    CFmtSpaceToken right = describe(rules, at);
    CFmtSpaceToken left = describe(rules, right.previous);
    if (left.finalized) return right.whitespace_before;
    if (right.identifier && left.identifier) return true;
    if (K(left, star) && K(right, comment)) return true;
    if (K(right, period) && K(left, numeric_constant)) return true;
    if (K(left, identifier) && sv_eq_cstr(left.text, "import") && (K(right, less) || K(right, ellipsis)))
        return true;
    if (T(right, AfterPPDirective)) return true;
    if (K(left, ellipsis) && K(right, identifier) && K(describe(rules, rules->first), identifier) &&
        sv_eq_cstr(describe(rules, rules->first).text, "import")) {
        return false;
    }
    if ((T(left, AttributeRParen) || T(left, AttributeMacro)) && K(right, coloncolon)) return true;
    if (K(left, identifier) && K(right, numeric_constant))
        return (right.text.len ? right.text.ptr[0] : 0) != '.';
    if (left.identifier && cfmt_token_is_literal(right.kind)) return true;
    if (T(left, ImplicitStringLiteral)) return right.whitespace_before;
    if (rules->objc_method) {
        if (T(left, ObjCMethodSpecifier)) return true;
        if (K(left, r_paren) && !T(left, AttributeRParen) && right.identifier) return false;
    }
    if ((T(right, TrailingReturnArrow) || T(right, LambdaArrow)) ||
        (T(left, TrailingReturnArrow) || T(left, LambdaArrow))) {
        return true;
    }
    if (K(left, comma)) return true;
    if (K(right, comma)) return false;
    if (T(right, ObjCBlockLParen)) return true;
    if (T(right, CtorInitializerColon)) return true;
    if (T(left, BitFieldColon)) return true;
    if (K(right, colon)) {
        if (T(right, CaseLabelColon)) return false;
        if (T(right, GotoLabelColon)) return false;
        if (!skip_comments(rules, right.next, true)) return false;
        if (T(right, ObjCMethodExpr)) return false;
        if (K(left, question)) return false;
        if (T(right, InlineASMColon) && K(left, coloncolon)) return false;
        if (T(right, DictLiteral)) return true;
        if (T(right, AttributeColon)) return false;
        if (T(right, GenericSelectionColon)) return false;
        if (T(right, BitFieldColon)) return true;
        return true;
    }
    if (((K(left, minus) || K(left, minusminus)) && (K(right, minus) || K(right, minusminus))) ||
        ((K(left, plus) || K(left, plusplus)) && (K(right, plus) || K(right, plusplus)))) {
        return true;
    }
    if (T(left, UnaryOperator)) return false; // SpaceAfterLogicalNot is disabled.
    if (T(left, CastRParen)) return rules->after_cast || (T(right, BinaryOperator) || T(right, SelectorName));
    if (K(left, greater) && K(right, greater)) return false;
    if (K(right, arrow) || K(left, arrow) || K(left, period) ||
        (K(right, period) && !T(right, DesignatedInitializerPeriod))) {
        return false;
    }
    if (!rules->before_assignment && !T(left, TemplateCloser) &&
        cfmt_token_precedence(right.kind) == CFMT_PREC_ASSIGNMENT) {
        return false;
    }
    if (K(right, coloncolon) && K(left, identifier)) return right.whitespace_before;
    if (K(right, coloncolon) && !(K(left, l_brace) || K(left, comment) || K(left, l_paren))) {
        return !(K(left, l_paren) || K(left, r_paren) || K(left, l_square) || T(left, TemplateOpener) ||
                 T(left, TemplateCloser));
    }
    if (T(left, TemplateOpener) != T(right, TemplateCloser)) return false;
    if (K(left, r_paren) && !T(left, TypeDeclarationParen) && T(right, PointerOrReference) &&
        (K(right, amp) || K(right, ampamp))) {
        return true;
    }
    if (T(right, StructuredBindingLSquare))
        return !(K(left, amp) || K(left, ampamp)) || rules->pointer_alignment != CFMT_POINTER_RIGHT;
    if (right.next && T(describe(rules, right.next), StructuredBindingLSquare) &&
        (K(right, amp) || K(right, ampamp)))
        return rules->pointer_alignment != CFMT_POINTER_LEFT;
    if ((T(right, BinaryOperator) && !K(left, l_paren)) ||
        ((T(left, BinaryOperator) || T(left, ConditionalExpr)) && !K(right, r_paren))) {
        return true;
    }
    if (K(right, less) && !K(left, l_paren) && rules->import) return true;
    if (T(right, TrailingUnaryOperator)) return false;
    return space_between(rules, right.previous, at, left, right);
}
