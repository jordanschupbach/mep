#include "c_format_directive_annotation.h"

#include "c_format_token_kind.h"

static CFmtAnnotationToken describe(const CFmtTokenAnnotationParser *parser, const void *token)
{
    return token ? parser->describe(token) : (CFmtAnnotationToken){0};
}

static CFmtAnnotationToken current(const CFmtTokenAnnotationParser *parser)
{
    return describe(parser, parser->current(parser->context));
}

static void next(const CFmtTokenAnnotationParser *parser)
{
    parser->advance(parser->context);
}

static void include_directive(const CFmtTokenAnnotationParser *parser)
{
    if (current(parser).kind != CFMT_TOK_less) return;
    next(parser);
    for (void *at = parser->current(parser->context); at; at = parser->current(parser->context)) {
        CFmtAnnotationToken token = parser->describe(at);
        if (token.kind != CFMT_TOK_comment && !sv_starts_with(token.text, SV_LIT("//")))
            parser->set_type(at, CFMT_TT_ImplicitStringLiteral);
        next(parser);
    }
}

bool cfmt_annotating_has_include_name(StrView text)
{
    return sv_eq_cstr(text, "__has_include") || sv_eq_cstr(text, "__has_include_next");
}

void cfmt_annotating_has_include(const CFmtTokenAnnotationParser *parser)
{
    if (current(parser).kind != CFMT_TOK_l_paren) return;
    next(parser);
    include_directive(parser);
    next(parser);
}

static void warning_or_error(const CFmtTokenAnnotationParser *parser)
{
    next(parser);
    next(parser);
    for (void *at = parser->current(parser->context); at; at = parser->current(parser->context)) {
        parser->set_type(at, CFMT_TT_ImplicitStringLiteral);
        next(parser);
    }
}

static void pragma(const CFmtTokenAnnotationParser *parser)
{
    next(parser);
    CFmtAnnotationToken token = current(parser);
    if (token.kind != CFMT_TOK_identifier) return;
    bool mark_or_region = sv_eq_cstr(token.text, "mark") || sv_eq_cstr(token.text, "region");
    if (!mark_or_region && !sv_eq_cstr(token.text, "option")) return;
    next(parser);
    next(parser);
    for (void *at = parser->current(parser->context); at; at = parser->current(parser->context)) {
        if (mark_or_region || describe(parser, parser->describe(at).previous).type == CFMT_TT_BinaryOperator)
            parser->set_type(at, CFMT_TT_ImplicitStringLiteral);
        next(parser);
    }
}

static CFmtLineType preprocessor_directive(const CFmtTokenAnnotationParser *parser)
{
    CFmtLineType type = CFMT_LINE_DIRECTIVE;
    next(parser);
    void *at = parser->current(parser->context);
    if (!at) return type;
    CFmtAnnotationToken directive = parser->describe(at);
    if (directive.kind == CFMT_TOK_numeric_constant) {
        parser->set_spaces(at, 1);
        return type;
    }
    if (!directive.identifier) return type;
    switch (directive.directive) {
    case CFMT_PP_include:
    case CFMT_PP_include_next:
    case CFMT_PP_import:
        next(parser);
        include_directive(parser);
        type = CFMT_LINE_IMPORT;
        break;
    case CFMT_PP_error:
    case CFMT_PP_warning:
        warning_or_error(parser);
        break;
    case CFMT_PP_pragma:
        pragma(parser);
        break;
    case CFMT_PP_if_:
    case CFMT_PP_elif:
        parser->begin_expression(parser->context);
        next(parser);
        at = parser->current(parser->context);
        if (at) parser->set_spaces(at, 1);
        cfmt_annotating_parse_line(parser);
        break;
    default:
        break;
    }
    for (at = parser->current(parser->context); at; at = parser->current(parser->context)) {
        next(parser);
        CFmtAnnotationToken token = parser->describe(at);
        if (token.kind == CFMT_TOK_l_paren)
            parser->parens(parser->context);
        else if (cfmt_annotating_has_include_name(token.text))
            cfmt_annotating_has_include(parser);
    }
    return type;
}

CFmtLineType cfmt_annotating_parse_line(const CFmtTokenAnnotationParser *parser)
{
    if (!parser->current(parser->context)) return CFMT_LINE_INVALID;
    parser->reset_template_attempts(parser->context);
    CFmtAnnotationToken token = current(parser);
    if (!parser->macro_body && token.kind == CFMT_TOK_hash)
        return preprocessor_directive(parser);
    if (token.identifier && token.directive == CFMT_PP_import) {
        uint16_t kind = describe(parser, token.next).kind;
        if (kind == CFMT_TOK_string_literal || kind == CFMT_TOK_identifier || kind == CFMT_TOK_kw_static) {
            next(parser);
            include_directive(parser);
            return CFMT_LINE_IMPORT;
        }
    }
    if (token.kind == CFMT_TOK_less && describe(parser, parser->last).kind == CFMT_TOK_greater) {
        include_directive(parser);
        return CFMT_LINE_IMPORT;
    }
    while (parser->current(parser->context)) {
        if (!parser->consume(parser->context)) return CFMT_LINE_INVALID;
    }
    token = describe(parser, parser->first);
    while (token.kind == CFMT_TOK_comment && token.next) token = parser->describe(token.next);
    return token.type == CFMT_TT_ObjCMethodSpecifier ? CFMT_LINE_OBJC_METHOD : CFMT_LINE_OTHER;
}
