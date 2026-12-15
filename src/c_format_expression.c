#include "c_format_expression.h"

#include "base/array.h"
#include "c_format_token_kind.h"

enum {
    PRECEDENCE_UNARY = CFMT_PREC_POINTER_TO_MEMBER + 1,
    PRECEDENCE_MEMBER_ACCESS,
};

typedef struct ExpressionParser {
    const CFmtExpressionSink *sink;
    void *current;
    ARRAY(void *) unary_tokens;
} ExpressionParser;

static CFmtExpressionToken describe(const ExpressionParser *parser, const void *token)
{
    return token ? parser->sink->describe(token) : (CFmtExpressionToken){0};
}

static bool opens_scope(CFmtExpressionToken token)
{
    return token.kind == CFMT_TOK_l_paren || token.kind == CFMT_TOK_l_brace ||
           token.kind == CFMT_TOK_l_square || token.type == CFMT_TT_TemplateOpener;
}

static bool closes_scope(CFmtExpressionToken token)
{
    return token.kind == CFMT_TOK_r_paren || token.kind == CFMT_TOK_r_brace ||
           token.kind == CFMT_TOK_r_square || token.type == CFMT_TT_TemplateCloser;
}

static bool trailing_comment(const ExpressionParser *parser, CFmtExpressionToken token)
{
    return token.kind == CFMT_TOK_comment &&
           (token.type == CFMT_TT_LineComment || !token.next || describe(parser, token.next).newlines > 0);
}

static void next(ExpressionParser *parser, bool skip_leading_comments)
{
    parser->current = describe(parser, parser->current).next;
    while (parser->current) {
        CFmtExpressionToken token = describe(parser, parser->current);
        if ((!skip_leading_comments && token.newlines != 0) || !trailing_comment(parser, token)) break;
        parser->current = token.next;
    }
}

static int current_precedence(const ExpressionParser *parser, CFmtExpressionToken token)
{
    if (!parser->current) return -1;
    if (token.type == CFMT_TT_ConditionalExpr) return CFMT_PREC_CONDITIONAL;
    CFmtExpressionToken after = {0};
    if (token.type == CFMT_TT_SelectorName || token.kind == CFMT_TOK_comment) {
        after = describe(parser, token.next);
        while (after.kind == CFMT_TOK_comment) after = describe(parser, after.next);
    }
    if (token.type == CFMT_TT_SelectorName && after.type == CFMT_TT_DictLiteral) return CFMT_PREC_ASSIGNMENT;
    if (token.type == CFMT_TT_LambdaArrow) return CFMT_PREC_COMMA;
    if (token.kind == CFMT_TOK_semi || token.type == CFMT_TT_InlineASMColon || token.type == CFMT_TT_SelectorName ||
        (token.kind == CFMT_TOK_comment && after.type == CFMT_TT_SelectorName)) return 0;
    if (token.type == CFMT_TT_RangeBasedForLoopColon) return CFMT_PREC_COMMA;
    if (token.type == CFMT_TT_BinaryOperator || token.kind == CFMT_TOK_comma)
        return (int)cfmt_token_precedence(token.kind);
    if ((token.kind == CFMT_TOK_period || token.kind == CFMT_TOK_arrow) && token.type != CFMT_TT_TrailingReturnArrow)
        return PRECEDENCE_MEMBER_ACCESS;
    return -1;
}

static void add_group(ExpressionParser *parser, void *start, CFmtPrecedence precedence)
{
    parser->sink->open_group(start, precedence);
    void *end = describe(parser, parser->current).previous;
    while (end) {
        CFmtExpressionToken token = describe(parser, end);
        if (token.kind != CFMT_TOK_comment) {
            parser->sink->close_group(end, precedence);
            break;
        }
        end = token.previous;
    }
}

static void parse(ExpressionParser *parser, int precedence);

static void parse_unary(ExpressionParser *parser)
{
    size_t start = parser->unary_tokens.len;
    while (describe(parser, parser->current).type == CFMT_TT_UnaryOperator) {
        array_push(&parser->unary_tokens, parser->current);
        next(parser, true);
    }
    parse(parser, PRECEDENCE_MEMBER_ACCESS);
    while (parser->unary_tokens.len > start)
        add_group(parser, array_pop(&parser->unary_tokens), CFMT_PREC_UNKNOWN);
}

static void parse_conditional(ExpressionParser *parser)
{
    while (trailing_comment(parser, describe(parser, parser->current))) next(parser, true);
    void *start = parser->current;
    parse(parser, CFMT_PREC_LOGICAL_OR);
    if (describe(parser, parser->current).kind != CFMT_TOK_question) return;
    next(parser, true);
    parse(parser, CFMT_PREC_ASSIGNMENT);
    if (describe(parser, parser->current).type != CFMT_TT_ConditionalExpr) return;
    next(parser, true);
    parse(parser, CFMT_PREC_ASSIGNMENT);
    add_group(parser, start, CFMT_PREC_CONDITIONAL);
}

static void parse(ExpressionParser *parser, int precedence)
{
    CFmtExpressionToken token = describe(parser, parser->current);
    while (token.kind == CFMT_TOK_kw_return ||
           (token.kind == CFMT_TOK_colon && (token.type == CFMT_TT_ObjCMethodExpr || token.type == CFMT_TT_DictLiteral))) {
        next(parser, true);
        token = describe(parser, parser->current);
    }
    if (!parser->current || precedence > PRECEDENCE_MEMBER_ACCESS) return;
    if (precedence == CFMT_PREC_CONDITIONAL) {
        parse_conditional(parser);
        return;
    }
    if (precedence == PRECEDENCE_UNARY) {
        parse_unary(parser);
        return;
    }
    void *start = parser->current;
    void *latest_operator = NULL;
    unsigned operator_index = 0;
    while (parser->current) {
        parse(parser, precedence + 1);
        token = describe(parser, parser->current);
        int actual = current_precedence(parser, token);
        if (precedence == actual && token.type == CFMT_TT_SelectorName) {
            if (latest_operator) add_group(parser, start, (CFmtPrecedence)precedence);
            start = parser->current;
        }
        if (!parser->current || (closes_scope(token) && token.matching) ||
            (actual != -1 && actual < precedence) ||
            (actual == CFMT_PREC_CONDITIONAL && precedence == CFMT_PREC_ASSIGNMENT && token.kind == CFMT_TOK_colon))
            break;
        if (opens_scope(token)) {
            while (parser->current && (!closes_scope(token) || opens_scope(token))) {
                next(parser, true);
                parse(parser, 0);
                token = describe(parser, parser->current);
            }
            next(parser, true);
        } else {
            if (actual == precedence) {
                if (latest_operator) parser->sink->link_operator(latest_operator, parser->current);
                latest_operator = parser->current;
                parser->sink->operator_index(parser->current, operator_index++);
            }
            next(parser, precedence > 0);
        }
    }
    if (latest_operator && (parser->current || precedence > 0)) {
        CFmtPrecedence group = precedence == PRECEDENCE_MEMBER_ACCESS ? CFMT_PREC_UNKNOWN : (CFmtPrecedence)precedence;
        add_group(parser, start, group);
    }
}

void cfmt_annotate_expression(void *first, const CFmtExpressionSink *sink)
{
    ExpressionParser parser = {.sink = sink, .current = first};
    parse(&parser, 0);
    array_free(&parser.unary_tokens);
}
