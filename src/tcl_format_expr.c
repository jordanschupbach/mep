#include "tcl_format_internal.h"

typedef struct ExpressionParser {
    TclFormatParserState *state;
    TclFormatLexer *lexer;
    int limit;
    TclFormatExprWordFn word;
    void *context;
    TclFormatExprError *error;
} ExpressionParser;

static TclFormatNode *expression(ExpressionParser *parser);
static TclFormatNode *operand(ExpressionParser *parser);

static TclFormatPos position(const ExpressionParser *parser) {
    return parser->lexer->kind == TCL_FMT_TOKEN_EOF ? parser->lexer->cursor : parser->lexer->position;
}

static bool is(const ExpressionParser *parser, const char *text) {
    return parser->lexer->kind != TCL_FMT_TOKEN_EOF && sv_eq_cstr(parser->lexer->value, text);
}

static void next(ExpressionParser *parser) {
    tcl_format_lexer_next(parser->lexer);
}

static TclFormatNode *fail(ExpressionParser *parser, TclFormatExprStatus status) {
    parser->error->status = status;
    return NULL;
}

static TclFormatNode *syntax(ExpressionParser *parser, TclFormatPos at, const char *message, StrView suffix) {
    parser->error->position = at;
    str_append_cstr(&parser->error->message, message);
    str_append(&parser->error->message, suffix);
    return fail(parser, TCL_FMT_EXPR_SYNTAX);
}

static bool expect(ExpressionParser *parser, TclFormatTokenKind kind, const char *message, TclFormatPos at) {
    const bool matched = parser->lexer->kind == kind;
    next(parser);
    if (!matched) syntax(parser, at, message, SV_LIT(""));
    return matched;
}

static TclFormatNode *make(ExpressionParser *parser, TclFormatKind kind, TclFormatPos at, TclFormatPos end) {
    TclFormatNode *node = tcl_format_node_new(&parser->state->arena, kind);
    node->pos = at;
    node->end = end;
    return node;
}

static TclFormatNode *take_operator(ExpressionParser *parser) {
    const TclFormatPos at = position(parser);
    const StrView spelling = parser->lexer->value;
    next(parser);
    TclFormatNode *node = make(parser, TCL_FORMAT_BARE_WORD, at, position(parser));
    str_append(&node->value, spelling);
    return node;
}

static bool separator(const ExpressionParser *parser) {
    return is(parser, ":") || is(parser, ",");
}

static bool good(const ExpressionParser *parser) {
    return parser->error->status == TCL_FMT_EXPR_OK;
}

static TclFormatNode *expression_inner(ExpressionParser *parser) {
    TclFormatNode *left = operand(parser);
    if (!good(parser)) return NULL;
    TclFormatNode *result = left;
    if (parser->lexer->kind != TCL_FMT_TOKEN_EOF && parser->lexer->kind != TCL_FMT_TOKEN_R_PAREN && !separator(parser)) {
        if (is(parser, "?")) {
            TclFormatNode *question = take_operator(parser);
            TclFormatNode *middle = expression(parser);
            if (!good(parser)) return NULL;
            if (!is(parser, ":")) {
                const TclFormatPos at = position(parser);
                next(parser);
                return syntax(parser, at, "expected ':' to continue ternary expression", SV_LIT(""));
            }
            TclFormatNode *colon = take_operator(parser);
            TclFormatNode *right = expression(parser);
            if (!good(parser)) return NULL;
            if (!left || !middle || !right) return fail(parser, TCL_FMT_EXPR_ARGUMENT);
            result = make(parser, TCL_FORMAT_TERNARY_OP, left->pos, right->end);
            TclFormatNode *const children[] = {left, question, middle, colon, right};
            tcl_format_children_append(&result->kids, children, sizeof(children) / sizeof(children[0]));
        } else {
            const TclFormatPos at = position(parser);
            Str spelling = STR_INIT;
            if (!tcl_format_operator(parser->lexer, &spelling)) {
                syntax(parser, at, "invalid operator in expression: ", str_view(&spelling));
                str_free(&spelling);
                return NULL;
            }
            TclFormatNode *op = make(parser, TCL_FORMAT_BARE_WORD, at, position(parser));
            op->value = spelling;
            TclFormatNode *right = expression(parser);
            if (!good(parser)) return NULL;
            if (!left || !right) return fail(parser, TCL_FMT_EXPR_ARGUMENT);
            result = make(parser, TCL_FORMAT_BINARY_OP, left->pos, right->end);
            TclFormatNode *const children[] = {left, op, right};
            tcl_format_children_append(&result->kids, children, sizeof(children) / sizeof(children[0]));
        }
        if (parser->lexer->kind != TCL_FMT_TOKEN_R_PAREN && !separator(parser) &&
            !expect(parser, TCL_FMT_TOKEN_EOF, "expected end of expression", position(parser))) return NULL;
    }
    tcl_format_skip_expr_space(parser->lexer);
    return result;
}

static TclFormatNode *expression(ExpressionParser *parser) {
    if (!tcl_format_depth_enter(&parser->state->expr_depth, parser->limit))
        return fail(parser, TCL_FMT_EXPR_DEPTH);
    tcl_format_skip_expr_space(parser->lexer);
    TclFormatNode *result = expression_inner(parser);
    tcl_format_depth_leave(&parser->state->expr_depth);
    return result;
}

static bool function_delimiter(const ExpressionParser *parser) {
    return parser->lexer->kind == TCL_FMT_TOKEN_R_PAREN || parser->lexer->kind == TCL_FMT_TOKEN_EOF;
}

static TclFormatNode *function(ExpressionParser *parser, TclFormatNode *name) {
    while (parser->lexer->kind == TCL_FMT_TOKEN_WS || parser->lexer->kind == TCL_FMT_TOKEN_BS_NL) next(parser);
    if (!expect(parser, TCL_FMT_TOKEN_L_PAREN, "expected open paren after function name", name->pos)) return NULL;
    TclFormatChildren children = {0};
    bool missing = false;
    tcl_format_children_append(&children, &name, 1);
    while (!function_delimiter(parser)) {
        TclFormatNode *arg = expression(parser);
        if (!good(parser)) break;
        missing = missing || !arg;
        tcl_format_children_append(&children, &arg, 1);
        if (function_delimiter(parser)) break;
        const TclFormatPos at = position(parser);
        const bool comma = is(parser, ",");
        next(parser);
        if (!comma) {
            syntax(parser, at, "expected comma between function arguments", SV_LIT(""));
            break;
        }
        if (function_delimiter(parser)) {
            // A trailing comma still starts an argument, just as the original grammar did.
            arg = expression(parser);
            if (good(parser)) {
                missing = missing || !arg;
                tcl_format_children_append(&children, &arg, 1);
            }
        }
    }
    TclFormatNode *result = NULL;
    if (good(parser) && expect(parser, TCL_FMT_TOKEN_R_PAREN, "expected close paren after function arguments", name->pos)) {
        if (missing) fail(parser, TCL_FMT_EXPR_ARGUMENT);
        else {
            result = make(parser, TCL_FORMAT_FUNCTION, name->pos, position(parser));
            result->kids = children;
            return result;
        }
    }
    array_free(&children);
    return result;
}

static TclFormatNode *operand_inner(ExpressionParser *parser) {
    const TclFormatTokenKind kind = parser->lexer->kind;
    const TclFormatPos at = position(parser);
    switch (kind) {
    case TCL_FMT_TOKEN_DOLLAR:
    case TCL_FMT_TOKEN_QUOTE:
    case TCL_FMT_TOKEN_L_BRACE:
    case TCL_FMT_TOKEN_L_BRACKET: {
        TclFormatNode *node = NULL;
        if (!parser->word(parser->context, kind, &node)) {
            if (good(parser)) fail(parser, TCL_FMT_EXPR_CALLBACK);
            return NULL;
        }
        return node;
    }
    case TCL_FMT_TOKEN_L_PAREN: {
        next(parser);
        TclFormatNode *inner = expression(parser);
        if (!good(parser)) return NULL;
        if (!inner) return fail(parser, TCL_FMT_EXPR_ARGUMENT);
        if (!expect(parser, TCL_FMT_TOKEN_R_PAREN, "reached EOF without finding match for paren", inner->pos))
            return NULL;
        TclFormatNode *node = make(parser, TCL_FORMAT_PAREN_EXPRESSION, at, position(parser));
        tcl_format_children_append(&node->kids, &inner, 1);
        return node;
    }
    default:
        break;
    }
    if (tcl_format_unary_operator(parser->lexer)) {
        TclFormatNode *op = take_operator(parser);
        TclFormatNode *right = operand(parser);
        if (!good(parser)) return NULL;
        if (!right) return fail(parser, TCL_FMT_EXPR_ARGUMENT);
        TclFormatNode *node = make(parser, TCL_FORMAT_UNARY_OP, at, right->end);
        TclFormatNode *const children[] = {op, right};
        tcl_format_children_append(&node->kids, children, sizeof(children) / sizeof(children[0]));
        return node;
    }
    Str spelling = STR_INIT;
    const TclFormatOperand type = tcl_format_bare_operand(parser->lexer, &spelling);
    if (type == TCL_FMT_OPERAND_INVALID) {
        syntax(parser, at, "invalid bareword in expression: ", str_view(&spelling));
        str_free(&spelling);
        return NULL;
    }
    TclFormatNode *node = make(parser, TCL_FORMAT_BARE_WORD, at, position(parser));
    node->value = spelling;
    return type == TCL_FMT_OPERAND_FUNCTION ? function(parser, node) : node;
}

static TclFormatNode *operand(ExpressionParser *parser) {
    if (!tcl_format_depth_enter(&parser->state->expr_depth, parser->limit))
        return fail(parser, TCL_FMT_EXPR_DEPTH);
    tcl_format_skip_expr_space(parser->lexer);
    TclFormatNode *result = operand_inner(parser);
    if (good(parser)) tcl_format_skip_expr_space(parser->lexer);
    tcl_format_depth_leave(&parser->state->expr_depth);
    return result;
}

TclFormatNode *tcl_format_expression(TclFormatParserState *state, TclFormatLexer *lexer, int depth_limit,
                                     TclFormatExprWordFn word, void *context, TclFormatExprError *error) {
    ExpressionParser parser = {state, lexer, depth_limit, word, context, error};
    return expression(&parser);
}
