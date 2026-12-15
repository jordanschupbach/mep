#include "c_format_consume_annotation.h"

#include "c_format_token_kind.h"

static CFmtScopeToken describe(const CFmtScopeAnnotation *scope, const void *token)
{
    return token ? scope->describe(token) : (CFmtScopeToken){0};
}

static void *skip_comments(const CFmtScopeAnnotation *scope, void *at, bool forward)
{
    while (at) {
        CFmtScopeToken token = scope->describe(at);
        if (token.kind != CFMT_TOK_comment) break;
        at = forward ? token.next : token.previous;
    }
    return at;
}

static CFmtScopeToken current(const CFmtScopeAnnotation *scope)
{
    return describe(scope, scope->current(scope->context));
}

void cfmt_annotating_count_parameter(const CFmtScopeAnnotation *scope, const CFmtParameterSink *sink,
                                     void *left, void *at)
{
    CFmtScopeToken opening = scope->describe(left);
    CFmtScopeToken token = scope->describe(at);
    unsigned count = opening.parameters;
    unsigned blocks = opening.block_parameters;
    if (token.kind == CFMT_TOK_l_brace && token.block) ++blocks;
    if (token.kind == CFMT_TOK_comma) {
        sink->counts(left, count + 1, blocks);
        sink->comma(sink->context, left, at);
    } else if (!count && token.kind != CFMT_TOK_comment) {
        sink->counts(left, 1, blocks);
    } else if (blocks != opening.block_parameters) {
        sink->counts(left, count, blocks);
    }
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

static bool control_keyword(uint16_t kind)
{
    return kind == CFMT_TOK_kw_if || kind == CFMT_TOK_kw_switch || kind == CFMT_TOK_kw_case ||
           kind == CFMT_TOK_kw_default || kind == CFMT_TOK_kw_for || kind == CFMT_TOK_kw_while;
}

static bool calling_convention(uint16_t kind)
{
    return kind == CFMT_TOK_kw___cdecl || kind == CFMT_TOK_kw___stdcall || kind == CFMT_TOK_kw___fastcall ||
           kind == CFMT_TOK_kw___thiscall || kind == CFMT_TOK_kw___regcall || kind == CFMT_TOK_kw___vectorcall;
}

static void selector_colon(const CFmtConsumeAnnotation *parser, void *colon, void *prev, bool objc_decl)
{
    const CFmtBracketAnnotation *brackets = parser->brackets;
    const CFmtScopeAnnotation *scope = brackets->scope;
    void *context = scope->context;
    scope->set_type(colon, CFMT_TT_ObjCMethodExpr);
    CFmtScopeToken selector = scope->describe(prev);
    CFmtScopeToken before = describe(scope, selector.previous);
    unsigned longest = brackets->longest_selector(context);
    bool after_selector = before.type == CFMT_TT_CastRParen ||
                          (before.type == CFMT_TT_ObjCMethodExpr && before.kind == CFMT_TOK_colon);
    bool unknown = objc_decl && selector.kind == CFMT_TOK_identifier && selector.type == CFMT_TT_Unknown;
    if (selector.previous && after_selector && before.kind != CFMT_TOK_r_square && longest && !unknown) return;

    scope->set_type(prev, CFMT_TT_SelectorName);
    void *first = brackets->first_selector(context);
    if (!first) {
        first = prev;
        brackets->set_first_selector(context, first);
    } else if (selector.width > longest) {
        parser->set_longest_selector(context, selector.width);
    }
    unsigned parts = scope->describe(first).selector_parts;
    parser->set_parameter_index(prev, parts);
    brackets->set_selector_parts(first, parts + 1);
}

static bool annotate_colon(const CFmtConsumeAnnotation *parser, void *at, void *previous, void *next_noncomment)
{
    if (!previous) return false;
    const CFmtBracketAnnotation *brackets = parser->brackets;
    const CFmtScopeAnnotation *scope = brackets->scope;
    void *context = scope->context;
    if (scope->describe(at).type_finalized) return true;
    unsigned flags = brackets->flags(context, 0);
    CFmtScopeToken first = describe(scope, brackets->first);
    CFmtScopeToken first_noncomment = describe(scope, skip_comments(scope, brackets->first, true));
    CFmtScopeToken prev = scope->describe(previous);
    CFmtScopeToken next = describe(scope, next_noncomment);
    bool objc_decl = first_noncomment.type == CFMT_TT_ObjCMethodSpecifier;
    if (first.kind == CFMT_TOK_kw_asm) {
        scope->set_type(at, CFMT_TT_InlineASMColon);
    } else if (flags & CFMT_SCOPE_DICT_COLON) {
        scope->set_type(at, CFMT_TT_DictLiteral);
    } else if ((flags & CFMT_SCOPE_OBJC_COLON) || objc_decl) {
        selector_colon(parser, at, previous, objc_decl);
    } else if (flags & CFMT_SCOPE_RANGE_COLON) {
        scope->set_type(at, CFMT_TT_RangeBasedForLoopColon);
        for (void *p = previous; p;) {
            CFmtScopeToken token = scope->describe(p);
            if (token.kind == CFMT_TOK_semi || token.kind == CFMT_TOK_l_paren) break;
            if (pointer_operator(token.kind)) parser->set_finalized_type(p, CFMT_TT_PointerOrReference);
            p = token.previous;
        }
    } else if (brackets->mode(context) == CFMT_CONTEXT_GENERIC_SELECTION) {
        scope->set_type(at, CFMT_TT_GenericSelectionColon);
        if (pointer_operator(prev.kind)) parser->set_finalized_type(previous, CFMT_TT_PointerOrReference);
    } else if (current(scope).kind == CFMT_TOK_numeric_constant ||
               (prev.type == CFMT_TT_StartOfName && cfmt_annotation_in_class(parser->scopes))) {
        scope->set_type(at, CFMT_TT_BitFieldColon);
    } else if (scope->depth(context) == 1 && first_noncomment.kind != CFMT_TOK_kw_enum &&
               first_noncomment.kind != CFMT_TOK_kw_case && first_noncomment.kind != CFMT_TOK_kw_default &&
               !(first_noncomment.kind == CFMT_TOK_kw_typedef &&
                 describe(scope, skip_comments(scope, first_noncomment.next, true)).kind == CFMT_TOK_kw_enum)) {
        scope->set_type(at, prev.kind == CFMT_TOK_r_paren ? CFMT_TT_CtorInitializerColon : CFMT_TT_InheritanceColon);
    } else if (prev.identifier && next_noncomment &&
               (next.kind == CFMT_TOK_r_paren || next.kind == CFMT_TOK_comma ||
                (next.identifier && describe(scope, next.next).kind == CFMT_TOK_colon))) {
        scope->set_type(at, CFMT_TT_ObjCMethodExpr);
    }
    return true;
}

static void conditional(const CFmtConsumeAnnotation *parser)
{
    const CFmtScopeAnnotation *scope = parser->brackets->scope;
    void *context = scope->context;
    for (void *at = scope->current(context); at; at = scope->current(context)) {
        CFmtScopeToken token = scope->describe(at);
        if (token.kind == CFMT_TOK_colon && token.type == CFMT_TT_Unknown) {
            scope->set_type(at, CFMT_TT_ConditionalExpr);
            scope->advance(context);
            return;
        }
        if (!cfmt_annotating_consume(parser)) return;
    }
}

static void annotate_comma(const CFmtConsumeAnnotation *parser, void *at)
{
    const CFmtBracketAnnotation *brackets = parser->brackets;
    const CFmtScopeAnnotation *scope = brackets->scope;
    void *context = scope->context;
    CFmtAnnotatingContextKind mode = brackets->mode(context);
    if (mode == CFMT_CONTEXT_CTOR_INITIALIZER) {
        scope->set_type(at, CFMT_TT_CtorInitializerComma);
    } else if (mode == CFMT_CONTEXT_INHERITANCE_LIST) {
        scope->set_type(at, CFMT_TT_InheritanceComma);
    } else {
        void *name = parser->first_start_of_name(context);
        if (name) {
            uint16_t first = describe(scope, skip_comments(scope, brackets->first, true)).kind;
            if (scope->depth(context) == 1 || first == CFMT_TOK_kw_for || first == CFMT_TOK_kw_if ||
                first == CFMT_TOK_kw_switch)
                parser->mark_multi_variable(context, name);
        }
    }
    if (mode == CFMT_CONTEXT_FOR_EACH_MACRO) brackets->set_flag(context, CFMT_SCOPE_EXPRESSION, true);
}

bool cfmt_annotating_consume(const CFmtConsumeAnnotation *parser)
{
    const CFmtBracketAnnotation *brackets = parser->brackets;
    const CFmtScopeAnnotation *scope = brackets->scope;
    void *context = scope->context;
    void *at = scope->current(context);
    if (!at) return false;
    CFmtScopeToken token = scope->describe(at);
    CFmtScopeToken before = describe(scope, skip_comments(scope, token.previous, false));
    if (before.kind == CFMT_TOK_r_square && before.type == CFMT_TT_AttributeSquare &&
        control_keyword(token.kind) && token.newlines > 0) parser->force_break(at);

    scope->advance(context);
    token = scope->describe(at);
    void *previous = skip_comments(scope, token.previous, false);
    void *next_noncomment = skip_comments(scope, token.next, true);
    CFmtScopeToken prev = describe(scope, previous);
    switch (token.kind) {
    case CFMT_TOK_plus:
    case CFMT_TOK_minus:
        if (!previous && parser->must_be_declaration) scope->set_type(at, CFMT_TT_ObjCMethodSpecifier);
        break;
    case CFMT_TOK_colon:
        return annotate_colon(parser, at, previous, next_noncomment);
    case CFMT_TOK_kw_if:
    case CFMT_TOK_kw_while: {
        bool condition = token.kind == CFMT_TOK_kw_if;
        uint16_t next = current(scope).kind;
        if (condition && (next == CFMT_TOK_kw_constexpr || next == CFMT_TOK_identifier)) scope->advance(context);
        if (current(scope).kind == CFMT_TOK_l_paren) {
            scope->advance(context);
            return parser->parens(context, condition);
        }
        break;
    }
    case CFMT_TOK_kw_for:
        brackets->set_flag(context, CFMT_SCOPE_RANGE_COLON, true);
        if (current(scope).kind != CFMT_TOK_l_paren) return false;
        scope->advance(context);
        return parser->parens(context, false);
    case CFMT_TOK_l_paren:
        if (!parser->parens(context, false)) return false;
        if (parser->must_be_declaration && scope->depth(context) == 1 && !scope->expression(context, 0) &&
            describe(scope, skip_comments(scope, brackets->first, true)).kind != CFMT_TOK_l_paren &&
            scope->describe(at).type != CFMT_TT_TypeDeclarationParen) {
            prev = describe(scope, previous);
            if (!attribute(prev) && prev.type != CFMT_TT_BinaryOperator) parser->set_function_decl(context, at);
        }
        break;
    case CFMT_TOK_l_square:
        return cfmt_annotate_square(brackets);
    case CFMT_TOK_l_brace:
        cfmt_annotation_push_scope(parser->scopes, token.type == CFMT_TT_StructLBrace ||
            token.type == CFMT_TT_UnionLBrace ? CFMT_SCOPE_CLASS : CFMT_SCOPE_OTHER);
        return cfmt_annotate_brace(brackets, parser->scopes);
    case CFMT_TOK_less:
        cfmt_annotate_less(scope, at);
        break;
    case CFMT_TOK_r_paren:
    case CFMT_TOK_r_square:
        return false;
    case CFMT_TOK_r_brace:
        cfmt_annotation_pop_scope(parser->scopes);
        return previous == NULL;
    case CFMT_TOK_greater:
        if (token.type == CFMT_TT_Unknown) scope->set_type(at, CFMT_TT_BinaryOperator);
        if (prev.type == CFMT_TT_TemplateCloser) parser->directives->set_spaces(at, 1);
        break;
    case CFMT_TOK_question:
        conditional(parser);
        break;
    case CFMT_TOK_comma:
        annotate_comma(parser, at);
        break;
    case CFMT_TOK_identifier:
        if (cfmt_annotating_has_include_name(token.text)) cfmt_annotating_has_include(parser->directives);
        if (describe(scope, next_noncomment).kind == CFMT_TOK_l_paren &&
            calling_convention(describe(scope, previous).kind)) {
            parser->set_finalized_type(at, CFMT_TT_FunctionDeclarationName);
            parser->set_finalized_type(next_noncomment, CFMT_TT_FunctionDeclarationLParen);
        }
        break;
    default:
        break;
    }
    return true;
}
