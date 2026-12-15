#include "c_format_annotating_token.h"

#include "c_format_token_kind.h"
#include "c_format_token_traits.h"

static CFmtAnnotatingToken describe(const CFmtAnnotatingOps *ops, const void *token)
{
    return token ? ops->describe(token) : (CFmtAnnotatingToken){0};
}

static bool fixed_type(uint8_t type)
{
    switch (type) {
    case CFMT_TT_LambdaLSquare:
    case CFMT_TT_LambdaLBrace:
    case CFMT_TT_AttributeMacro:
    case CFMT_TT_IfMacro:
    case CFMT_TT_ForEachMacro:
    case CFMT_TT_FunctionLBrace:
    case CFMT_TT_ImplicitStringLiteral:
    case CFMT_TT_InlineASMBrace:
    case CFMT_TT_LambdaArrow:
    case CFMT_TT_UntouchableMacroFunc:
    case CFMT_TT_StatementAttributeLikeMacro:
    case CFMT_TT_FunctionLikeOrFreestandingMacro:
    case CFMT_TT_EnumLBrace:
    case CFMT_TT_RecordLBrace:
    case CFMT_TT_StructLBrace:
    case CFMT_TT_UnionLBrace:
    case CFMT_TT_BracedListLBrace:
        return true;
    default:
        return false;
    }
}

void cfmt_annotating_reset_token(const CFmtAnnotatingOps *ops, void *token)
{
    if (!token) return;
    CFmtAnnotatingToken info = ops->describe(token);
    if (!info.type_finalized && !fixed_type(info.type)) ops->set_type(token, CFMT_TT_Unknown);
    ops->clear_layout(token);
}

static bool opens_scope(CFmtAnnotatingToken token)
{
    return token.kind == CFMT_TOK_l_paren || token.kind == CFMT_TOK_l_brace ||
           token.kind == CFMT_TOK_l_square || token.type == CFMT_TT_TemplateOpener;
}

static bool starts_with_unary(const CFmtAnnotatingOps *ops, const void *first)
{
    CFmtAnnotatingToken token = describe(ops, first);
    while (token.kind == CFMT_TOK_comment && token.next) token = ops->describe(token.next);
    return token.type == CFMT_TT_UnaryOperator;
}

static void correct_assignment_operators(const CFmtAnnotatingOps *ops, void *previous)
{
    while (previous) {
        CFmtAnnotatingToken token = ops->describe(previous);
        if (!token.previous) break;
        CFmtAnnotatingToken before = ops->describe(token.previous);
        if (before.kind == CFMT_TOK_comma || before.kind == CFMT_TOK_semi) break;
        if (token.kind == CFMT_TOK_r_square || token.kind == CFMT_TOK_r_paren || token.kind == CFMT_TOK_greater) {
            previous = token.matching;
            if (!previous) break;
            token = ops->describe(previous);
            before = describe(ops, token.previous);
        }
        if (opens_scope(token)) break;
        if ((token.type == CFMT_TT_BinaryOperator || token.type == CFMT_TT_UnaryOperator) &&
            (token.kind == CFMT_TOK_star || token.kind == CFMT_TOK_amp || token.kind == CFMT_TOK_ampamp) &&
            token.previous && before.kind != CFMT_TOK_equal) {
            ops->set_type(previous, CFMT_TT_PointerOrReference);
        }
        previous = token.previous;
    }
}

static void update_context(const CFmtAnnotatingOps *ops, CFmtAnnotatingContext *context, CFmtAnnotatingToken token)
{
    if (cfmt_token_precedence(token.kind) == CFMT_PREC_ASSIGNMENT &&
        describe(ops, context->first).kind != CFMT_TOK_kw_return) {
        *context->expression = true;
        if (!starts_with_unary(ops, context->first)) correct_assignment_operators(ops, token.previous);
        return;
    }
    if (token.kind == CFMT_TOK_lessless || token.kind == CFMT_TOK_kw_return) {
        *context->expression = true;
        return;
    }
    if (token.type == CFMT_TT_TrailingReturnArrow || token.type == CFMT_TT_LambdaArrow ||
        (token.kind == CFMT_TOK_identifier && sv_eq_cstr(token.text, "assert"))) {
        *context->expression = false;
        return;
    }
    CFmtAnnotatingToken previous = describe(ops, token.previous);
    if (previous.type == CFMT_TT_CtorInitializerColon) {
        *context->expression = true;
        *context->current_kind = CFMT_CONTEXT_CTOR_INITIALIZER;
    } else if (previous.type == CFMT_TT_InheritanceColon) {
        *context->current_kind = CFMT_CONTEXT_INHERITANCE_LIST;
    } else if (token.kind == CFMT_TOK_r_paren || token.kind == CFMT_TOK_greater || token.kind == CFMT_TOK_comma) {
        void *at = token.previous;
        while (previous.kind == CFMT_TOK_star || previous.kind == CFMT_TOK_amp) {
            ops->set_type(at, CFMT_TT_PointerOrReference);
            at = previous.previous;
            previous = describe(ops, at);
        }
        if (context->must_be_declaration && context->first_kind != CFMT_CONTEXT_CTOR_INITIALIZER)
            *context->expression = false;
    } else if (token.kind == CFMT_TOK_semi || token.kind == CFMT_TOK_exclaim) {
        *context->expression = true;
    }
}

static void determine_type(const CFmtAnnotatingOps *ops, CFmtAnnotatingContext *context, void *at);

void *cfmt_annotating_advance(const CFmtAnnotatingOps *ops, CFmtAnnotatingContext *context, void *token)
{
    if (!token) return NULL;
    ops->set_nesting(token, context->depth, context->binding_strength);
    update_context(ops, context, ops->describe(token));
    determine_type(ops, context, token);
    void *following = ops->describe(token).next;
    cfmt_annotating_reset_token(ops, following);
    return following;
}

static void *skip_comments(const CFmtAnnotatingOps *ops, void *at, bool forward)
{
    while (at) {
        CFmtAnnotatingToken token = ops->describe(at);
        if (token.kind != CFMT_TOK_comment) break;
        at = forward ? token.next : token.previous;
    }
    return at;
}

static bool attribute(CFmtAnnotatingToken token)
{
    return token.kind == CFMT_TOK_kw___attribute || token.kind == CFMT_TOK_kw___declspec ||
           token.type == CFMT_TT_AttributeMacro;
}

static bool type_name(CFmtAnnotatingToken token)
{
    return cfmt_token_is_type_name(token.kind, token.text);
}

static bool unary_operator(uint16_t kind)
{
    return kind == CFMT_TOK_plus || kind == CFMT_TOK_plusplus || kind == CFMT_TOK_minus ||
           kind == CFMT_TOK_minusminus || kind == CFMT_TOK_exclaim || kind == CFMT_TOK_tilde ||
           kind == CFMT_TOK_kw_sizeof || kind == CFMT_TOK_kw_alignof;
}

static bool pointer_operator(uint16_t kind)
{
    return kind == CFMT_TOK_star || kind == CFMT_TOK_amp || kind == CFMT_TOK_ampamp;
}

static bool qualified_pointer(const CFmtAnnotatingOps *ops, void *at)
{
    while (at) {
        CFmtAnnotatingToken token = ops->describe(at);
        if (token.type == CFMT_TT_AttributeRParen) {
            CFmtAnnotatingToken before = describe(ops, describe(ops, token.matching).previous);
            if (attribute(before)) {
                at = before.previous;
                continue;
            }
        } else if (token.type == CFMT_TT_AttributeSquare) {
            void *before = describe(ops, token.matching).previous;
            if (before) {
                at = before;
                continue;
            }
        } else if (cfmt_token_is_pointer_qualifier(token.kind, attribute(token))) {
            at = token.previous;
            continue;
        }
        return token.type == CFMT_TT_PointerOrReference;
    }
    return false;
}

bool cfmt_annotating_ends_cast(const CFmtAnnotatingOps *ops, const void *at, bool in_directive)
{
    CFmtAnnotatingToken token = ops->describe(at);
    void *opening = token.matching;
    if (!opening || !token.previous || token.previous == opening || !token.next) return false;
    CFmtAnnotatingToken open = ops->describe(opening);
    CFmtAnnotatingToken before = ops->describe(token.previous);
    CFmtAnnotatingToken after = ops->describe(token.next);
    void *before_opening = skip_comments(ops, open.previous, false);
    if (before_opening) {
        CFmtAnnotatingToken lead = ops->describe(before_opening);
        if (lead.kind == CFMT_TOK_r_paren && lead.type != CFMT_TT_CastRParen) {
            before_opening = describe(ops, lead.matching).previous;
            if (!before_opening) return false;
            lead = ops->describe(before_opening);
        }
        if (lead.identifier && lead.kind != CFMT_TOK_kw_return && lead.kind != CFMT_TOK_kw_case &&
            !(lead.kind == CFMT_TOK_identifier && sv_eq_cstr(lead.text, "in"))) return false;
        if (lead.kind == CFMT_TOK_at || lead.kind == CFMT_TOK_r_square ||
            lead.type == CFMT_TT_TemplateCloser || lead.kind == CFMT_TOK_ellipsis) return false;
    }
    if (after.kind == CFMT_TOK_question || (after.kind == CFMT_TOK_ampamp && !type_name(before))) return false;
    if (after.kind == CFMT_TOK_kw_volatile || after.kind == CFMT_TOK_kw_const || after.kind == CFMT_TOK_arrow ||
        (after.kind == CFMT_TOK_identifier && (sv_eq_cstr(after.text, "override") || sv_eq_cstr(after.text, "final"))) ||
        ops->is_cpp_attribute(token.next)) return false;
    if (after.kind == CFMT_TOK_kw_sizeof || after.kind == CFMT_TOK_kw_alignof ||
        (cfmt_token_is_literal(after.kind) && after.kind != CFMT_TOK_string_literal)) return true;
    bool non_variable_template = before.type == CFMT_TT_TemplateCloser &&
        skip_comments(ops, describe(ops, before.matching).previous, false);
    bool parens_are_type = non_variable_template || before.type == CFMT_TT_TypeDeclarationParen ||
                           type_name(before) || qualified_pointer(ops, token.previous);
    bool could_end_declaration = after.kind == CFMT_TOK_equal || after.kind == CFMT_TOK_semi ||
                                 after.kind == CFMT_TOK_l_brace || after.kind == CFMT_TOK_greater;
    if (parens_are_type && !could_end_declaration) return true;
    if (!before_opening) return false;
    for (void *inner = open.next; inner && inner != at; inner = ops->describe(inner).next) {
        if (ops->describe(inner).type == CFMT_TT_BinaryOperator) return false;
    }
    if (after.kind == CFMT_TOK_identifier) return true;
    if (after.kind == CFMT_TOK_l_paren) {
        for (CFmtAnnotatingToken prior = before; prior.kind == CFMT_TOK_identifier;) {
            void *previous = prior.previous;
            prior = describe(ops, previous);
            if (prior.kind == CFMT_TOK_coloncolon) {
                previous = prior.previous;
                prior = describe(ops, previous);
            }
            if (previous == opening) return true;
        }
    }
    if (!after.next) return false;
    if (after.kind == CFMT_TOK_l_brace && after.braced_initializer) return true;
    bool amp_or_star = after.kind == CFMT_TOK_amp || after.kind == CFMT_TOK_star;
    uint16_t following = ops->describe(after.next).kind;
    if (!(unary_operator(after.kind) || amp_or_star) || after.kind == CFMT_TOK_plus ||
        (following != CFMT_TOK_identifier && following != CFMT_TOK_numeric_constant)) return false;
    if (amp_or_star && (following == CFMT_TOK_numeric_constant || in_directive)) return false;
    if (in_directive && after.kind == CFMT_TOK_minus) return false;
    if (before.kind == CFMT_TOK_r_paren) {
        if (before.type == CFMT_TT_CastRParen) return false;
        CFmtAnnotatingToken prior = describe(ops, describe(ops, before.matching).previous);
        return prior.kind == CFMT_TOK_r_paren &&
               describe(ops, prior.matching).type == CFMT_TT_FunctionTypeLParen;
    }
    for (void *inner = token.previous; inner != opening;) {
        if (!inner) return false;
        CFmtAnnotatingToken item = ops->describe(inner);
        if (item.kind != CFMT_TOK_kw_const && item.kind != CFMT_TOK_identifier && item.kind != CFMT_TOK_coloncolon)
            return false;
        inner = item.previous;
    }
    return true;
}

static bool unary_by_usage(CFmtAnnotatingToken previous)
{
    switch (previous.kind) {
    case CFMT_TOK_l_paren: case CFMT_TOK_comma: case CFMT_TOK_colon: case CFMT_TOK_semi:
    case CFMT_TOK_equal: case CFMT_TOK_question: case CFMT_TOK_l_square: case CFMT_TOK_l_brace:
    case CFMT_TOK_kw_case: case CFMT_TOK_kw_return: case CFMT_TOK_kw_sizeof:
        return true;
    default:
        return previous.type == CFMT_TT_ConditionalExpr || previous.type == CFMT_TT_CastRParen ||
               previous.type == CFMT_TT_UnaryOperator || previous.type == CFMT_TT_BinaryOperator;
    }
}

static bool amp_or_member(uint16_t kind)
{
    return kind == CFMT_TOK_amp || kind == CFMT_TOK_period || kind == CFMT_TOK_arrow;
}

uint8_t cfmt_annotating_star_amp(const CFmtAnnotatingOps *ops, const void *at, bool expression,
                                bool template_argument, bool saw_caret, bool class_scope)
{
    CFmtAnnotatingToken token = ops->describe(at);
    void *previous_at = skip_comments(ops, token.previous, false);
    if (!previous_at) return CFMT_TT_UnaryOperator;
    CFmtAnnotatingToken previous = ops->describe(previous_at);
    if (type_name(previous)) return CFMT_TT_PointerOrReference;
    void *next_at = skip_comments(ops, token.next, true);
    if (!next_at) return CFMT_TT_PointerOrReference;
    CFmtAnnotatingToken next = ops->describe(next_at);
    if (next.kind == CFMT_TOK_greater) {
        ops->set_finalized_type(next_at, CFMT_TT_TemplateCloser);
        return CFMT_TT_PointerOrReference;
    }
    if (next.kind == CFMT_TOK_arrow || next.kind == CFMT_TOK_equal || next.kind == CFMT_TOK_comma ||
        next.kind == CFMT_TOK_r_paren || cfmt_token_is_pointer_qualifier(next.kind, attribute(next)) ||
        (next.kind == CFMT_TOK_l_brace && !skip_comments(ops, next.next, true))) return CFMT_TT_PointerOrReference;
    if (previous.kind == CFMT_TOK_coloncolon ||
        (previous.kind == CFMT_TOK_r_paren && previous.type == CFMT_TT_TypeDeclarationParen))
        return CFMT_TT_PointerOrReference;
    if (unary_by_usage(previous)) return CFMT_TT_UnaryOperator;
    if ((next.kind == CFMT_TOK_l_square && next.type != CFMT_TT_LambdaLSquare) ||
        next.kind == CFMT_TOK_semi ||
        (previous.kind == CFMT_TOK_r_brace && token.kind == CFMT_TOK_star && !previous.matching))
        return CFMT_TT_PointerOrReference;
    if (cfmt_token_is_literal(previous.kind) || previous.kind == CFMT_TOK_r_paren ||
        previous.kind == CFMT_TOK_r_square || previous.kind == CFMT_TOK_r_brace ||
        previous.kind == CFMT_TOK_kw_true || previous.kind == CFMT_TOK_kw_false) return CFMT_TT_BinaryOperator;

    CFmtAnnotatingToken next_non_paren = next;
    while (next_non_paren.kind == CFMT_TOK_l_paren)
        next_non_paren = describe(ops, skip_comments(ops, next_non_paren.next, true));
    if (cfmt_token_is_literal(next_non_paren.kind) || next_non_paren.kind == CFMT_TOK_kw_true ||
        next_non_paren.kind == CFMT_TOK_kw_false || unary_operator(next_non_paren.kind)) return CFMT_TT_BinaryOperator;
    if (template_argument && next.kind == CFMT_TOK_identifier) return CFMT_TT_BinaryOperator;
    if (token.kind == CFMT_TOK_ampamp &&
        (next.kind == CFMT_TOK_l_paren || next.kind == CFMT_TOK_star || next.kind == CFMT_TOK_amp))
        return CFMT_TT_BinaryOperator;
    void *after_next = NULL;
    CFmtAnnotatingToken after = {0};
    if (next.kind == CFMT_TOK_identifier) {
        after_next = skip_comments(ops, next.next, true);
        after = describe(ops, after_next);
        if (after.kind == CFMT_TOK_arrow) return CFMT_TT_BinaryOperator;
        if (pointer_operator(after.kind)) {
            ops->set_finalized_type(after_next, CFMT_TT_BinaryOperator);
            return CFMT_TT_BinaryOperator;
        }
    }
    if (expression && !saw_caret) return CFMT_TT_BinaryOperator;
    if (class_scope) return CFMT_TT_PointerOrReference;
    if (token.kind == CFMT_TOK_amp && previous.kind == CFMT_TOK_identifier && next.kind == CFMT_TOK_identifier &&
        after_next && (amp_or_member(after.kind) || after.kind == CFMT_TOK_semi)) {
        void *before_previous = skip_comments(ops, previous.previous, false);
        if (!before_previous || amp_or_member(ops->describe(before_previous).kind)) return CFMT_TT_BinaryOperator;
    }
    return CFMT_TT_PointerOrReference;
}

uint8_t cfmt_annotating_plus_minus_caret(const CFmtAnnotatingOps *ops, const void *at)
{
    void *previous_at = skip_comments(ops, ops->describe(at).previous, false);
    CFmtAnnotatingToken previous = describe(ops, previous_at);
    return !previous_at || unary_by_usage(previous) || previous.kind == CFMT_TOK_at ? CFMT_TT_UnaryOperator
                                                                                   : CFMT_TT_BinaryOperator;
}

uint8_t cfmt_annotating_increment(const CFmtAnnotatingOps *ops, const void *at)
{
    CFmtAnnotatingToken previous = describe(ops, skip_comments(ops, ops->describe(at).previous, false));
    if (previous.type != CFMT_TT_CastRParen && (previous.kind == CFMT_TOK_r_paren ||
        previous.kind == CFMT_TOK_r_square || previous.kind == CFMT_TOK_identifier)) return CFMT_TT_TrailingUnaryOperator;
    return CFMT_TT_UnaryOperator;
}

static bool all_upper(StrView text)
{
    for (size_t i = 0; i < text.len; ++i)
        if (text.ptr[i] >= 'a' && text.ptr[i] <= 'z') return false;
    return true;
}

static bool starts_name(const CFmtAnnotatingOps *ops, const CFmtAnnotatingContext *context, CFmtAnnotatingToken token)
{
    if (!token.previous || token.kind != CFMT_TOK_identifier || token.type == CFMT_TT_ClassHeadName) return false;
    CFmtAnnotatingToken before = ops->describe(token.previous);
    if (sv_eq_cstr(token.text, "final") && before.type == CFMT_TT_ClassHeadName) return false;
    void *next_at = skip_comments(ops, token.next, true);
    CFmtAnnotatingToken next = describe(ops, next_at);
    if ((!next_at && !context->macro_body) || pointer_operator(next.kind) || next.type == CFMT_TT_ClassHeadName ||
        next.kind == CFMT_TOK_string_literal || (context->in_pragma && next.kind == CFMT_TOK_identifier)) return false;
    if (before.kind == CFMT_TOK_identifier &&
        (sv_eq_cstr(before.text, "instanceof") || sv_eq_cstr(before.text, "as"))) return false;
    void *previous = skip_comments(ops, token.previous, false);
    CFmtAnnotatingToken prev = describe(ops, previous);
    while (prev.kind == CFMT_TOK_kw_const) {
        previous = skip_comments(ops, prev.previous, false);
        prev = describe(ops, previous);
    }
    if (!previous) return false;
    if (prev.type == CFMT_TT_TemplateCloser) {
        void *before_template = describe(ops, prev.matching).previous;
        return before_template && ops->describe(before_template).kind != CFMT_TOK_period;
    }
    if ((prev.kind == CFMT_TOK_r_paren && prev.type == CFMT_TT_TypeDeclarationParen) ||
        prev.type == CFMT_TT_AttributeRParen) return true;
    if (prev.kind == CFMT_TOK_identifier && describe(ops, prev.previous).kind == CFMT_TOK_hash) return false;
    if ((prev.kind == CFMT_TOK_identifier || prev.kind == CFMT_TOK_kw_auto) &&
        prev.type != CFMT_TT_StatementAttributeLikeMacro) return true;
    return prev.type == CFMT_TT_PointerOrReference || type_name(prev);
}

static void *until_matching_paren(const CFmtAnnotatingOps *ops, void *at)
{
    int depth = 0;
    while (at) {
        CFmtAnnotatingToken token = ops->describe(at);
        if (token.kind == CFMT_TOK_l_paren) ++depth;
        if (token.kind == CFMT_TOK_r_paren) --depth;
        if (depth < 1) break;
        at = token.next;
    }
    return at;
}

static bool deduction_guide(const CFmtAnnotatingOps *ops, void *at)
{
    CFmtAnnotatingToken token = ops->describe(at);
    CFmtAnnotatingToken previous = describe(ops, token.previous);
    if (previous.kind != CFMT_TOK_r_paren) return false;
    CFmtAnnotatingToken head = describe(ops, skip_comments(ops, at, true));
    if (head.kind != CFMT_TOK_arrow) return false;
    CFmtAnnotatingToken name = describe(ops, skip_comments(ops, head.next, true));
    if (name.kind != CFMT_TOK_identifier ||
        describe(ops, skip_comments(ops, name.next, true)).kind != CFMT_TOK_less) return false;
    CFmtAnnotatingToken after = describe(ops, token.next);
    void *closer = after.next;
    int depth = 0;
    while (closer) {
        CFmtAnnotatingToken next = ops->describe(closer);
        if (next.kind == CFMT_TOK_l_paren) {
            closer = until_matching_paren(ops, closer);
            if (!closer) break;
            next = ops->describe(closer);
        }
        if (next.kind == CFMT_TOK_less) ++depth;
        if (next.kind == CFMT_TOK_greater) --depth;
        if (depth < 1) break;
        closer = next.next;
    }
    if (!closer || describe(ops, ops->describe(closer).next).kind != CFMT_TOK_semi) return false;
    void *lead = describe(ops, previous.matching).previous;
    return lead && sv_eq(ops->describe(lead).text, after.text);
}

static bool standalone_annotation(const CFmtAnnotatingOps *ops, CFmtAnnotatingToken token)
{
    if (!token.matching || !token.next) return false;
    CFmtAnnotatingToken next = ops->describe(token.next);
    if (cfmt_token_precedence(next.kind) > CFMT_PREC_COMMA) return false;
    switch (next.kind) {
    case CFMT_TOK_semi: case CFMT_TOK_colon: case CFMT_TOK_l_brace: case CFMT_TOK_l_paren:
    case CFMT_TOK_comma: case CFMT_TOK_period: case CFMT_TOK_arrow: case CFMT_TOK_coloncolon:
        return false;
    default:
        break;
    }
    CFmtAnnotatingToken open = ops->describe(token.matching);
    if (!open.next || ops->describe(open.next).kind == CFMT_TOK_caret || !open.previous) return false;
    CFmtAnnotatingToken before = ops->describe(open.previous);
    return before.kind == CFMT_TOK_identifier && all_upper(before.text) &&
           (!before.previous || ops->describe(before.previous).closes_template);
}

static void determine_type(const CFmtAnnotatingOps *ops, CFmtAnnotatingContext *context, void *at)
{
    CFmtAnnotatingToken token = ops->describe(at);
    if (token.type != CFMT_TT_Unknown) return;
    CFmtAnnotatingToken previous = describe(ops, token.previous);
    if (starts_name(ops, context, token) && (!context->might_be_function || context->depth != 0)) {
        context->first_start_of_name = at;
        ops->set_type(at, CFMT_TT_StartOfName);
    } else if (token.kind == CFMT_TOK_semi) {
        context->first_start_of_name = NULL;
    } else if (token.kind == CFMT_TOK_kw_auto || token.kind == CFMT_TOK_kw___auto_type) {
        context->saw_auto = true;
    } else if ((token.kind == CFMT_TOK_arrow &&
                ((context->saw_auto && context->might_be_function && context->depth == 0 &&
                  previous.kind != CFMT_TOK_identifier) || (previous.kind == CFMT_TOK_r_brace && previous.block))) ||
               deduction_guide(ops, at)) {
        ops->set_type(at, CFMT_TT_TrailingReturnArrow);
    } else if (pointer_operator(token.kind)) {
        ops->set_type(at, cfmt_annotating_star_amp(ops, at, context->can_be_expression && *context->expression,
                                                 *context->current_kind == CFMT_CONTEXT_TEMPLATE_ARGUMENT,
                                                 context->saw_caret, context->class_scope));
    } else if (token.kind == CFMT_TOK_minus || token.kind == CFMT_TOK_plus || token.kind == CFMT_TOK_caret) {
        uint8_t type = cfmt_annotating_plus_minus_caret(ops, at);
        ops->set_type(at, type);
        if (type == CFMT_TT_UnaryOperator && token.kind == CFMT_TOK_caret) context->saw_caret = true;
    } else if (token.kind == CFMT_TOK_minusminus || token.kind == CFMT_TOK_plusplus) {
        ops->set_type(at, cfmt_annotating_increment(ops, at));
    } else if (token.kind == CFMT_TOK_exclaim || token.kind == CFMT_TOK_tilde) {
        ops->set_type(at, CFMT_TT_UnaryOperator);
    } else if (token.kind == CFMT_TOK_question) {
        ops->set_type(at, CFMT_TT_ConditionalExpr);
    } else if (cfmt_token_precedence(token.kind) > CFMT_PREC_COMMA &&
               previous.kind != CFMT_TOK_l_square && token.kind != CFMT_TOK_greater) {
        ops->set_type(at, CFMT_TT_BinaryOperator);
    } else if (token.kind == CFMT_TOK_comment) {
        if (!sv_starts_with(token.text, SV_LIT("/*")))
            ops->set_type(at, CFMT_TT_LineComment);
        else if (token.text.len >= 4 && sv_ends_with(token.text, SV_LIT("*/")))
            ops->set_type(at, CFMT_TT_BlockComment);
        else
            ops->set_kind(at, CFMT_TOK_unknown);
    } else if (token.kind == CFMT_TOK_r_paren) {
        if (cfmt_annotating_ends_cast(ops, at, context->in_directive)) ops->set_type(at, CFMT_TT_CastRParen);
        if (standalone_annotation(ops, token)) ops->set_type(at, CFMT_TT_FunctionAnnotationRParen);
    } else if (token.kind == CFMT_TOK_period) {
        CFmtAnnotatingToken before = describe(ops, skip_comments(ops, token.previous, false));
        if (before.kind == CFMT_TOK_comma || before.kind == CFMT_TOK_l_brace)
            ops->set_type(at, CFMT_TT_DesignatedInitializerPeriod);
    } else if (token.identifier && previous.type == CFMT_TT_CastRParen &&
               describe(ops, describe(ops, previous.matching).previous).type == CFMT_TT_ObjCMethodSpecifier) {
        ops->set_type(at, CFMT_TT_SelectorName);
    } else if ((token.kind == CFMT_TOK_identifier || token.kind == CFMT_TOK_kw_const) && token.previous &&
               previous.kind != CFMT_TOK_equal && previous.kind != CFMT_TOK_at &&
               previous.type != CFMT_TT_CtorInitializerComma && previous.type != CFMT_TT_CtorInitializerColon &&
               context->might_be_function && context->depth == 0) {
        ops->set_type(at, CFMT_TT_TrailingAnnotation);
    }
}
