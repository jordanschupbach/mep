#include "c_format_scope_annotation.h"

#include "c_format_token_kind.h"
#include "c_format_token_traits.h"

static CFmtScopeToken describe(const CFmtScopeAnnotation *parser, const void *token)
{
    return token ? parser->describe(token) : (CFmtScopeToken){0};
}

static uint64_t angle_key(const void *token)
{
    return (uint64_t)(uintptr_t)token;
}

static bool parse_angle_body(const CFmtScopeAnnotation *parser, void *left)
{
    void *context = parser->context;
    bool ternary = false, maybe_angles = true;
    for (void *at = parser->current(context); at; at = parser->current(context)) {
        CFmtScopeToken token = parser->describe(at);
        bool in_expression = parser->expression(context, 1);
        if (token.kind == CFMT_TOK_greater) {
            CFmtScopeToken next = describe(parser, token.next);
            if (token.type != CFMT_TT_TemplateCloser) {
                if (next.kind == CFMT_TOK_greater && parser->describe(left).parent_bracket != CFMT_TOK_less &&
                    token.text.len && token.text.ptr + 1 == next.text.ptr) return false;
                if (in_expression && ternary && next.kind != CFMT_TOK_l_paren && next.kind != CFMT_TOK_l_brace)
                    return false;
                if (!maybe_angles) return false;
            }
            parser->match(left, at);
            parser->set_type(at, CFMT_TT_TemplateCloser);
            if (cfmt_token_is_literal(next.kind)) return false;
            parser->advance(context);
            return true;
        }
        if (token.kind == CFMT_TOK_r_paren || token.kind == CFMT_TOK_r_square || token.kind == CFMT_TOK_r_brace)
            return false;
        CFmtScopeToken prev = describe(parser, token.previous);
        if (maybe_angles && in_expression && prev.type == CFMT_TT_BinaryOperator &&
            (prev.kind == CFMT_TOK_pipepipe || prev.kind == CFMT_TOK_ampamp)) maybe_angles = false;
        if (prev.kind == CFMT_TOK_question || prev.kind == CFMT_TOK_colon) ternary = true;
        parser->count_parameter(context, left, at);
        if (!parser->consume(context)) return false;
    }
    return false;
}

static bool try_angle(const CFmtScopeAnnotation *parser)
{
    void *context = parser->context;
    void *left = describe(parser, parser->current(context)).previous;
    if (!left || intmap_has(parser->failed_angles, angle_key(left))) return false;
    void *before_left = parser->describe(left).previous;
    CFmtScopeToken before = describe(parser, before_left);
    if (cfmt_token_is_literal(before.kind) || before.kind == CFMT_TOK_r_brace ||
        (before.kind == CFMT_TOK_r_paren && parser->depth(context) > 1)) return false;
    parser->parent_bracket(context, left);
    parser->enter(context, CFMT_TOK_less, 12);
    parser->set_mode(context, false, before_left ? CFMT_CONTEXT_TEMPLATE_ARGUMENT : CFMT_CONTEXT_UNKNOWN);
    bool matched = parse_angle_body(parser, left);
    parser->leave(context);
    return matched;
}

void cfmt_annotate_less(const CFmtScopeAnnotation *parser, void *left)
{
    if (try_angle(parser)) {
        parser->set_type(left, CFMT_TT_TemplateOpener);
    } else {
        parser->set_type(left, CFMT_TT_BinaryOperator);
        intmap_put(parser->failed_angles, angle_key(left), NULL);
        parser->set_current(parser->context, left);
        parser->advance(parser->context);
    }
}

bool cfmt_annotate_untouchable_parens(const CFmtScopeAnnotation *parser)
{
    void *context = parser->context;
    size_t depth = 1;
    for (void *at = parser->current(context); at; at = parser->current(context)) {
        parser->finalize(at);
        uint16_t kind = parser->describe(at).kind;
        if (kind == CFMT_TOK_l_paren) ++depth;
        if (kind == CFMT_TOK_r_paren) --depth;
        parser->advance(context);
        if (!depth) return true;
    }
    return false;
}

static void *skip_comments(const CFmtScopeAnnotation *parser, void *at, bool forward)
{
    while (at) {
        CFmtScopeToken token = parser->describe(at);
        if (token.kind != CFMT_TOK_comment) break;
        at = forward ? token.next : token.previous;
    }
    return at;
}

static bool is_if(const CFmtScopeAnnotation *parser, CFmtScopeToken token)
{
    if (token.kind == CFMT_TOK_kw_if) return true;
    if (token.kind == CFMT_TOK_comment)
        token = describe(parser, skip_comments(parser, token.previous, false));
    return (token.kind == CFMT_TOK_kw_constexpr || token.kind == CFMT_TOK_identifier) &&
           describe(parser, skip_comments(parser, token.previous, false)).kind == CFMT_TOK_kw_if;
}

static bool lambda_parameter_list(const CFmtScopeAnnotation *parser, CFmtScopeToken open)
{
    CFmtScopeToken previous = describe(parser, open.previous);
    if (previous.kind == CFMT_TOK_greater && describe(parser, previous.matching).type == CFMT_TT_TemplateOpener) {
        open = parser->describe(previous.matching);
        previous = describe(parser, open.previous);
    }
    return previous.kind == CFMT_TOK_r_square &&
           describe(parser, previous.matching).type == CFMT_TT_LambdaLSquare;
}

static bool pointer_operator(uint16_t kind)
{
    return kind == CFMT_TOK_star || kind == CFMT_TOK_amp || kind == CFMT_TOK_ampamp;
}

static bool attribute(CFmtScopeToken token)
{
    return token.kind == CFMT_TOK_kw___attribute || token.kind == CFMT_TOK_kw___declspec ||
           token.type == CFMT_TT_AttributeMacro;
}

static bool type_name(CFmtScopeToken token)
{
    return cfmt_token_is_type_name(token.kind, token.text);
}

static void begin_parens(const CFmtParenAnnotation *parser, void *opening, void *before_noncomment)
{
    const CFmtScopeAnnotation *scope = parser->scope;
    void *context = scope->context;
    CFmtScopeToken open = scope->describe(opening);
    CFmtScopeToken before = describe(scope, open.previous);
    CFmtScopeToken matching = describe(scope, before.matching);
    if (before.kind == CFMT_TOK_kw_static_assert || before.kind == CFMT_TOK_kw_while ||
        before.kind == CFMT_TOK_l_paren || before.kind == CFMT_TOK_comma ||
        before.type == CFMT_TT_CastRParen || before.type == CFMT_TT_BinaryOperator || is_if(scope, before)) {
        parser->set_flag(context, CFMT_SCOPE_EXPRESSION, true);
    } else if (lambda_parameter_list(scope, open)) {
        scope->set_type(opening, CFMT_TT_LambdaDefinitionLParen);
        parser->set_flag(context, CFMT_SCOPE_EXPRESSION, false);
    } else if (before.kind == CFMT_TOK_kw__Generic) {
        scope->set_mode(context, true, CFMT_CONTEXT_GENERIC_SELECTION);
    } else if (parser->in_directive && before.kind != CFMT_TOK_identifier) {
        parser->set_flag(context, CFMT_SCOPE_EXPRESSION, true);
    } else if (parser->flags(context, 1) & CFMT_SCOPE_CARET) {
        parser->set_flag(context, CFMT_SCOPE_EXPRESSION, false);
    } else if (before.type == CFMT_TT_ForEachMacro) {
        scope->set_mode(context, false, CFMT_CONTEXT_FOR_EACH_MACRO);
    } else if (matching.type == CFMT_TT_ObjCBlockLParen || matching.type == CFMT_TT_FunctionTypeLParen) {
        parser->set_flag(context, CFMT_SCOPE_EXPRESSION, false);
    } else if (!parser->must_be_declaration && (!parser->in_directive || parser->macro_in_scope)) {
        parser->set_flag(context, CFMT_SCOPE_EXPRESSION, before.kind != CFMT_TOK_kw_for);
    }
    if (scope->describe(opening).type != CFMT_TT_Unknown || !before_noncomment) return;
    CFmtScopeToken prev = scope->describe(before_noncomment);
    if (attribute(prev)) {
        scope->set_type(opening, CFMT_TT_AttributeLParen);
    } else if (prev.kind == CFMT_TOK_kw_typeof || prev.kind == CFMT_TOK_kw__Atomic) {
        scope->set_type(opening, CFMT_TT_TypeDeclarationParen);
        if (prev.kind == CFMT_TOK_kw_typeof) parser->set_flag(context, CFMT_SCOPE_EXPRESSION, true);
    }
}

static void close_parens(const CFmtParenAnnotation *parser, void *opening, void *closing, void *before_noncomment,
                         bool might_function, bool probably_function, CFmtParameterPacking packing)
{
    const CFmtScopeAnnotation *scope = parser->scope;
    CFmtScopeToken open = scope->describe(opening);
    CFmtScopeToken close = scope->describe(closing);
    CFmtScopeToken previous = describe(scope, close.previous);
    CFmtScopeToken next = describe(scope, close.next);
    if (previous.type == CFMT_TT_PointerOrReference &&
        (previous.previous == opening || describe(scope, previous.previous).kind == CFMT_TOK_coloncolon))
        might_function = true;
    if (might_function && probably_function &&
        (next.kind == CFMT_TOK_l_paren || (next.kind == CFMT_TOK_l_square &&
         (parser->must_be_declaration || type_name(describe(scope, before_noncomment)))))) {
        bool block = describe(scope, open.next).kind == CFMT_TOK_caret;
        scope->set_type(opening, block ? CFMT_TT_ObjCBlockLParen : CFMT_TT_FunctionTypeLParen);
        open = scope->describe(opening);
    }
    scope->match(opening, closing);
    if (next.kind == CFMT_TOK_l_brace && describe(scope, open.previous).kind == CFMT_TOK_l_paren) {
        for (void *at = opening; at && at != closing;) {
            CFmtScopeToken token = scope->describe(at);
            if (token.type == CFMT_TT_BinaryOperator && pointer_operator(token.kind))
                scope->set_type(at, CFMT_TT_PointerOrReference);
            at = token.next;
        }
    }
    if (open.type == CFMT_TT_AttributeLParen) scope->set_type(closing, CFMT_TT_AttributeRParen);
    if (open.type == CFMT_TT_TypeDeclarationParen) scope->set_type(closing, CFMT_TT_TypeDeclarationParen);
    if (describe(scope, open.previous).type == CFMT_TT_AttributeSquare)
        scope->set_type(closing, CFMT_TT_AttributeSquare);
    parser->set_packing(opening, packing);
    scope->advance(scope->context);
}

static void fix_if_declaration(const CFmtParenAnnotation *parser, void *first, void *semicolon)
{
    const CFmtScopeAnnotation *scope = parser->scope;
    while (first && first != semicolon) {
        CFmtScopeToken token = scope->describe(first);
        if (token.kind == CFMT_TOK_equal || token.kind == CFMT_TOK_l_paren || token.kind == CFMT_TOK_l_brace) break;
        if (pointer_operator(token.kind)) parser->set_finalized_type(first, CFMT_TT_PointerOrReference);
        first = token.next;
    }
}

static bool parse_parens_body(const CFmtParenAnnotation *parser, void *opening, bool if_condition)
{
    const CFmtScopeAnnotation *scope = parser->scope;
    void *context = scope->context;
    CFmtScopeToken open = scope->describe(opening);
    void *before_noncomment = skip_comments(scope, open.previous, false);
    if (describe(scope, open.previous).type == CFMT_TT_UntouchableMacroFunc) {
        scope->finalize(opening);
        return cfmt_annotate_untouchable_parens(scope);
    }
    begin_parens(parser, opening, before_noncomment);
    bool might_function = !scope->expression(context, 1);
    uint16_t first = describe(scope, scope->current(context)).kind;
    bool probably_function = pointer_operator(first) || first == CFMT_TOK_caret;
    bool multiple_lines = false, multiple_parameters = false;
    bool range_loop = describe(scope, open.previous).kind == CFMT_TOK_kw_for;
    void *for_in = NULL;
    for (void *at = scope->current(context); at; at = scope->current(context)) {
        CFmtScopeToken token = scope->describe(at);
        CFmtScopeToken previous = describe(scope, token.previous);
        CFmtScopeToken before = describe(scope, previous.previous);
        CFmtScopeToken next = describe(scope, token.next);
        if (previous.type == CFMT_TT_PointerOrReference &&
            (before.kind == CFMT_TOK_l_paren || before.kind == CFMT_TOK_coloncolon)) probably_function = true;
        if (token.kind == CFMT_TOK_comma) might_function = false;
        if (previous.type == CFMT_TT_BinaryOperator) parser->set_flag(context, CFMT_SCOPE_EXPRESSION, true);
        if (token.kind == CFMT_TOK_r_paren) {
            CFmtParameterPacking packing = !multiple_lines ? CFMT_PACK_INCONCLUSIVE :
                multiple_parameters ? CFMT_PACK_BIN : CFMT_PACK_ONE_PER_LINE;
            close_parens(parser, opening, at, before_noncomment, might_function, probably_function, packing);
            return true;
        }
        if (token.kind == CFMT_TOK_r_square || token.kind == CFMT_TOK_r_brace) return false;
        if (token.kind == CFMT_TOK_l_brace && scope->describe(opening).type == CFMT_TT_ObjCBlockLParen)
            scope->set_type(opening, CFMT_TT_Unknown);
        if (token.kind == CFMT_TOK_comma && token.next && !next.unescaped_newline) {
            bool trailing = next.kind == CFMT_TOK_comment &&
                (next.type == CFMT_TT_LineComment || !next.next || describe(scope, next.next).newlines > 0);
            if (!trailing) multiple_parameters = true;
        }
        bool function_open = token.kind == CFMT_TOK_l_paren &&
            (next.kind == CFMT_TOK_star || next.kind == CFMT_TOK_amp || next.kind == CFMT_TOK_caret);
        if ((previous.kind == CFMT_TOK_kw_const || previous.kind == CFMT_TOK_kw_auto || type_name(previous)) &&
            token.kind != CFMT_TOK_l_brace && (token.kind != CFMT_TOK_l_paren || function_open))
            parser->set_flag(context, CFMT_SCOPE_EXPRESSION, false);
        if (token.kind == CFMT_TOK_semi || token.kind == CFMT_TOK_colon) {
            range_loop = false;
            if (for_in) scope->set_type(for_in, CFMT_TT_Unknown);
            for_in = NULL;
        }
        if (if_condition && token.kind == CFMT_TOK_semi)
            fix_if_declaration(parser, scope->describe(opening).next, at);
        if (range_loop && token.kind == CFMT_TOK_identifier && sv_eq_cstr(token.text, "in")) {
            for_in = at;
            scope->set_type(at, CFMT_TT_ObjCForIn);
        }
        if (token.kind == CFMT_TOK_comma) parser->set_flag(context, CFMT_SCOPE_CAN_BE_EXPRESSION, true);
        if (!scope->consume(context)) return false;
        scope->count_parameter(context, opening, at);
        if (describe(scope, scope->current(context)).unescaped_newline) multiple_lines = true;
    }
    return false;
}

bool cfmt_annotate_parens(const CFmtParenAnnotation *parser, bool if_condition)
{
    const CFmtScopeAnnotation *scope = parser->scope;
    void *context = scope->context;
    void *opening = describe(scope, scope->current(context)).previous;
    if (!opening) return false;
    scope->parent_bracket(context, opening);
    bool range = scope->depth(context) == 1 && (parser->flags(context, 0) & CFMT_SCOPE_RANGE_COLON);
    scope->enter(context, CFMT_TOK_l_paren, 1);
    parser->set_flag(context, CFMT_SCOPE_RANGE_COLON, range);
    bool result = parse_parens_body(parser, opening, if_condition);
    scope->leave(context);
    return result;
}

static bool structured_binding(const CFmtScopeAnnotation *scope, CFmtScopeToken token)
{
    if (token.kind != CFMT_TOK_l_square) return false;
    do {
        token = describe(scope, skip_comments(scope, token.previous, false));
    } while (token.kind == CFMT_TOK_kw_const || token.kind == CFMT_TOK_kw_volatile ||
             token.kind == CFMT_TOK_amp || token.kind == CFMT_TOK_ampamp);
    return token.kind == CFMT_TOK_kw_auto;
}

static bool unary_kind(uint16_t kind)
{
    return kind == CFMT_TOK_plus || kind == CFMT_TOK_plusplus || kind == CFMT_TOK_minus ||
           kind == CFMT_TOK_minusminus || kind == CFMT_TOK_exclaim || kind == CFMT_TOK_tilde ||
           kind == CFMT_TOK_kw_sizeof || kind == CFMT_TOK_kw_alignof;
}

static bool objc_parent(CFmtScopeToken token)
{
    return token.kind == CFMT_TOK_colon || token.kind == CFMT_TOK_l_square || token.kind == CFMT_TOK_l_paren ||
           token.kind == CFMT_TOK_kw_return || unary_kind(token.kind) || token.type == CFMT_TT_ObjCForIn ||
           token.type == CFMT_TT_CastRParen || cfmt_token_precedence(token.kind) > CFMT_PREC_UNKNOWN;
}

static bool initializer_parent(CFmtScopeToken token)
{
    return token.type == CFMT_TT_BinaryOperator || token.type == CFMT_TT_TemplateCloser ||
           token.kind == CFMT_TOK_at || token.kind == CFMT_TOK_comma || token.kind == CFMT_TOK_l_paren ||
           token.kind == CFMT_TOK_l_square || token.kind == CFMT_TOK_question || token.kind == CFMT_TOK_colon ||
           token.kind == CFMT_TOK_kw_return || token.kind == CFMT_TOK_kw_default;
}

static void close_square(const CFmtBracketAnnotation *parser, void *left, void *at, void *parent,
                         bool attr, bool inner, bool objc, bool colon)
{
    const CFmtScopeAnnotation *scope = parser->scope;
    void *context = scope->context;
    CFmtScopeToken token = scope->describe(at);
    CFmtScopeToken prev = describe(scope, token.previous);
    if (attr) {
        scope->set_type(at, CFMT_TT_AttributeSquare);
        if (!inner) parser->set_attribute_end(at, true);
    }
    if ((describe(scope, token.next).kind == CFMT_TOK_l_paren || prev.previous == left) &&
        scope->describe(left).type == CFMT_TT_ObjCMethodExpr) {
        objc = false;
        scope->set_type(left, CFMT_TT_Unknown);
    }
    if (objc && token.previous != left) {
        scope->set_type(at, CFMT_TT_ObjCMethodExpr);
        if (!colon && prev.type == CFMT_TT_Unknown && prev.identifier)
            scope->set_type(token.previous, CFMT_TT_SelectorName);
        if (describe(scope, parent).type == CFMT_TT_PointerOrReference)
            parser->overwrite_type(parent, CFMT_TT_BinaryOperator);
    }
    scope->match(left, at);
    void *selector = parser->first_selector(context);
    if (!selector) {
        void *previous = skip_comments(scope, token.previous, false);
        if (describe(scope, previous).type == CFMT_TT_SelectorName) {
            parser->set_selector_parts(previous, 1);
            parser->set_first_selector(context, previous);
            selector = previous;
        }
    } else {
        parser->set_parameters(left, scope->describe(selector).selector_parts);
    }
    if (selector) parser->set_selector_length(
        selector, scope->describe(left).block_parameters > 1 ? 0 : parser->longest_selector(context));
    scope->advance(context);
}

static bool square_body(const CFmtBracketAnnotation *parser, void *left, void *parent, bool attr, bool inner, bool objc)
{
    const CFmtScopeAnnotation *scope = parser->scope;
    void *context = scope->context;
    bool colon = false;
    for (void *at = scope->current(context); at; at = scope->current(context)) {
        CFmtScopeToken token = scope->describe(at);
        CFmtScopeToken opening = scope->describe(left);
        if (token.kind == CFMT_TOK_r_square) {
            close_square(parser, left, at, parent, attr, inner, objc, colon);
            return true;
        }
        if (token.kind == CFMT_TOK_r_paren || token.kind == CFMT_TOK_r_brace) return false;
        if (token.kind == CFMT_TOK_colon) {
            CFmtScopeToken prev = describe(scope, token.previous);
            if (attr && describe(scope, skip_comments(scope, token.previous, false)).kind == CFMT_TOK_identifier &&
                sv_eq_cstr(describe(scope, prev.previous).text, "using")) {
                scope->set_type(at, CFMT_TT_AttributeColon);
            } else if (!parser->in_pragma && (opening.type == CFMT_TT_ArraySubscriptLSquare ||
                                              opening.type == CFMT_TT_DesignatedInitializerLSquare)) {
                scope->set_type(left, CFMT_TT_ObjCMethodExpr);
                objc = true;
                parser->set_flag(context, CFMT_SCOPE_OBJC_COLON, true);
                if (describe(scope, parent).kind == CFMT_TOK_r_paren) scope->set_type(parent, CFMT_TT_CastRParen);
            }
            colon = true;
        }
        if (token.kind == CFMT_TOK_comma && opening.type == CFMT_TT_ObjCMethodExpr && !colon)
            scope->set_type(left, CFMT_TT_ArrayInitializerLSquare);
        if (!scope->consume(context)) return false;
        scope->count_parameter(context, left, at);
    }
    return false;
}

bool cfmt_annotate_square(const CFmtBracketAnnotation *parser)
{
    const CFmtScopeAnnotation *scope = parser->scope;
    void *context = scope->context;
    CFmtScopeToken first = describe(scope, scope->current(context));
    void *left = first.previous;
    if (!left) return false;
    scope->parent_bracket(context, left);
    CFmtScopeToken opening = scope->describe(left);
    void *parent = skip_comments(scope, opening.previous, false);
    CFmtScopeToken parent_token = describe(scope, parent);
    unsigned flags = parser->flags(context, 0);
    bool array_template = parent_token.type == CFMT_TT_TemplateCloser &&
        ((flags & (CFMT_SCOPE_CAN_BE_EXPRESSION | CFMT_SCOPE_EXPRESSION)) ||
         parser->mode(context) == CFMT_CONTEXT_TEMPLATE_ARGUMENT);
    bool inner = (flags & CFMT_SCOPE_ATTRIBUTE) != 0;
    bool attr = parser->is_attribute_group(left) || inner;
    bool in_asm = describe(scope, skip_comments(scope, parser->first, true)).kind == CFMT_TOK_kw_asm;
    bool binding = structured_binding(scope, opening);
    bool objc = !binding && !in_asm && !array_template && !attr && (flags & CFMT_SCOPE_CAN_BE_EXPRESSION) &&
                opening.type != CFMT_TT_LambdaLSquare && first.kind != CFMT_TOK_l_brace &&
                first.kind != CFMT_TOK_r_square && (!parent || objc_parent(parent_token));
    unsigned binding_increase = 1;
    if (binding) {
        scope->set_type(left, CFMT_TT_StructuredBindingLSquare);
    } else if (opening.type == CFMT_TT_Unknown) {
        if (objc) {
            scope->set_type(left, CFMT_TT_ObjCMethodExpr);
        } else if (in_asm) {
            scope->set_type(left, CFMT_TT_InlineASMSymbolicNameLSquare);
        } else if (attr) {
            scope->set_type(left, CFMT_TT_AttributeSquare);
            if (!inner && opening.previous) parser->set_attribute_end(opening.previous, false);
        } else if (opening.parent_bracket == CFMT_TOK_l_brace &&
                   (parent_token.kind == CFMT_TOK_l_brace || parent_token.kind == CFMT_TOK_comma)) {
            scope->set_type(left, CFMT_TT_DesignatedInitializerLSquare);
        } else if (first.kind == CFMT_TOK_r_square && parent_token.type == CFMT_TT_TemplateCloser) {
            scope->set_type(left, CFMT_TT_ArraySubscriptLSquare);
        } else if (!array_template && initializer_parent(parent_token)) {
            scope->set_type(left, CFMT_TT_ArrayInitializerLSquare);
        } else {
            binding_increase = 10;
            scope->set_type(left, CFMT_TT_ArraySubscriptLSquare);
        }
    }
    scope->enter(context, CFMT_TOK_l_square, binding_increase);
    parser->set_flag(context, CFMT_SCOPE_EXPRESSION, true);
    parser->set_flag(context, CFMT_SCOPE_OBJC_COLON, objc);
    parser->set_flag(context, CFMT_SCOPE_ATTRIBUTE, attr);
    bool result = square_body(parser, left, parent, attr, inner, objc);
    scope->leave(context);
    return result;
}

static bool brace_body(const CFmtBracketAnnotation *parser, CFmtAnnotationScopes *scopes, void *left)
{
    const CFmtScopeAnnotation *scope = parser->scope;
    void *context = scope->context;
    for (void *at = scope->current(context); at; at = scope->current(context)) {
        CFmtScopeToken token = scope->describe(at);
        if (token.kind == CFMT_TOK_r_brace) {
            cfmt_annotation_pop_scope(scopes);
            scope->match(left, at);
            scope->advance(context);
            return true;
        }
        if (token.kind == CFMT_TOK_r_paren || token.kind == CFMT_TOK_r_square) return false;
        scope->count_parameter(context, left, at);
        if (token.kind == CFMT_TOK_colon && scope->describe(left).type == CFMT_TT_Unknown)
            scope->set_type(left, CFMT_TT_DictLiteral);
        if (!scope->consume(context)) return false;
    }
    return true;
}

bool cfmt_annotate_brace(const CFmtBracketAnnotation *parser, CFmtAnnotationScopes *scopes)
{
    const CFmtScopeAnnotation *scope = parser->scope;
    void *context = scope->context;
    void *at = scope->current(context);
    if (!at) return true;
    void *left = scope->describe(at).previous;
    if (!left) return false;
    scope->parent_bracket(context, left);
    if (parser->flags(context, 0) & CFMT_SCOPE_CARET)
        parser->overwrite_type(left, CFMT_TT_ObjCBlockLBrace);
    parser->set_flag(context, CFMT_SCOPE_CARET, false);
    scope->enter(context, CFMT_TOK_l_brace, 1);
    parser->set_flag(context, CFMT_SCOPE_DICT_COLON, true);
    if (scope->describe(left).braced_initializer) parser->set_flag(context, CFMT_SCOPE_EXPRESSION, true);
    bool result = brace_body(parser, scopes, left);
    scope->leave(context);
    return result;
}
