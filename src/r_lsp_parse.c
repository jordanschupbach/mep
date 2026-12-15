#include "r_lsp_parse_native.h"
#include "r_lsp_parse_rules.h"

typedef struct {
    RLexTokens tokens;
    size_t pos;
    int brace_depth, nl_suppress;
    Str description;
    RAst out;
} Parser;

static int parse_expr(Parser *parser, int min_prec);
static int parse_unary(Parser *parser);
static int parse_postfix(Parser *parser, int expr);
static int parse_primary(Parser *parser);
static int parse_paren(Parser *parser);
static int parse_block(Parser *parser);
static int parse_if(Parser *parser);
static int parse_for(Parser *parser);
static int parse_while(Parser *parser);
static int parse_repeat(Parser *parser);
static int parse_function(Parser *parser);
static void parse_args(Parser *parser, RLexKind closing, RAstArgs *out);
static RAstArg parse_one_arg(Parser *parser, RLexKind closing);

static RLexToken raw_current(const Parser *parser) { return parser->tokens.items[parser->pos]; }

static RLexToken current(Parser *parser) {
    while (parser->nl_suppress > 0 && raw_current(parser).kind == R_TOKEN_NEWLINE &&
           parser->pos + 1 < parser->tokens.len) {
        ++parser->pos;
    }
    return raw_current(parser);
}

static const RLexToken *peek(Parser *parser, size_t ahead) {
    current(parser);
    size_t at = parser->pos + ahead;
    return &parser->tokens.items[at < parser->tokens.len ? at : parser->tokens.len - 1];
}

static bool at(Parser *parser, RLexKind kind) { return current(parser).kind == kind; }

static bool at_op(Parser *parser, const char *text) {
    RLexToken token = current(parser);
    return token.kind == R_TOKEN_OP && sv_eq_cstr(str_view(&token.text), text);
}

static RLexToken advance(Parser *parser) {
    RLexToken token = current(parser);
    if (parser->pos + 1 < parser->tokens.len)
        ++parser->pos;
    return token;
}

static void skip_newlines(Parser *parser) {
    while (at(parser, R_TOKEN_NEWLINE))
        advance(parser);
}

static RLexRange previous_range(const Parser *parser) {
    return parser->tokens.items[parser->pos ? parser->pos - 1 : 0].range;
}

static RLexRange span(RLexRange from, RLexRange to) {
    return (RLexRange){from.line, from.col, to.end_line, to.end_col};
}

static int new_node(Parser *parser, RAstKind kind, RLexRange range, StrView text) {
    RAstNode node = {.kind = kind, .range = range, .text = str_from(text)};
    array_push(&parser->out.nodes, node);
    return (int)parser->out.nodes.len - 1;
}

static RAstNode *node_at(Parser *parser, int index) { return &parser->out.nodes.items[index]; }

static void close_node(Parser *parser, int index, RLexRange start) {
    node_at(parser, index)->range = span(start, previous_range(parser));
}

static void report(Parser *parser, RLexRange range, const char *code, Str message) {
    if (parser->out.errors.len >= R_PARSE_MAX_ERRORS) {
        str_free(&message);
        return;
    }
    RAstError error = {.range = range, .code = code, .message = message};
    array_push(&parser->out.errors, error);
}

static StrView describe(Parser *parser, RLexToken token) {
    str_free(&parser->description);
    parser->description = r_lsp_describe_token(token.kind, str_view(&token.text));
    return str_view(&parser->description);
}

static Str join_message(const StrView *parts, size_t count) {
    Str text = {0};
    for (size_t i = 0; i < count; ++i)
        str_append(&text, parts[i]);
    return text;
}

static bool expect(Parser *parser, RLexKind kind, const char *code, const char *what) {
    RLexToken token = current(parser);
    if (token.kind == kind) {
        advance(parser);
        return true;
    }
    StrView parts[] = {SV_LIT("Expected "), sv_from_cstr(what), SV_LIT(" but found "), describe(parser, token),
                       SV_LIT(".")};
    report(parser, token.range, code, join_message(parts, sizeof(parts) / sizeof(parts[0])));
    return false;
}

static bool at_statement_end(const Parser *parser) { return r_lsp_statement_end(raw_current(parser).kind); }

static void sync_statement(Parser *parser) {
    while (!at_statement_end(parser))
        advance(parser);
}

/** @brief Checks that a statement really ended where it did, recovering when it did not. */
static void end_statement(Parser *parser) {
    if (at_statement_end(parser))
        return;
    report(parser, raw_current(parser).range, "syntax-error",
           join_message((StrView[]){SV_LIT("Unexpected "), describe(parser, raw_current(parser)),
                                    SV_LIT(" after a complete expression.")},
                        3));
    sync_statement(parser);
}

// --- Expressions ---------------------------------------------------

/**
 * @brief Parses an expression by precedence climbing.
 * @param min_prec the lowest operator precedence this call may absorb
 * @return the node index, or -1 when nothing could be parsed
 */
static int parse_expr(Parser *parser, int min_prec) {
    int lhs = parse_unary(parser);
    if (lhs < 0)
        return -1;
    while (true) {
        bool right = false;
        const RLexToken token = current(parser);
        const int prec = r_lsp_binary_precedence(token.kind, str_view(&token.text), &right);
        if (prec < 0 || prec < min_prec)
            break;
        const RLexToken op = advance(parser);
        if (op.unterminated) {
            report(parser, op.range, "unterminated-operator",
                   join_message((StrView[]){SV_LIT("The special operator "), str_view(&op.text),
                                            SV_LIT(" is missing its '%'.")},
                                3));
        }
        skip_newlines(parser); // a trailing operator continues the expression onto the next line
        const int rhs = parse_expr(parser, right ? prec : prec + 1);
        const RLexRange start = node_at(parser, lhs)->range;
        const int node = new_node(parser, R_AST_BINARY, start, str_view(&op.text));
        array_push(&node_at(parser, node)->kids, lhs);
        if (rhs >= 0) {
            array_push(&node_at(parser, node)->kids, rhs);
            node_at(parser, node)->range = span(start, node_at(parser, rhs)->range);
        } else {
            report(parser, op.range, "missing-operand",
                   join_message(
                       (StrView[]){SV_LIT("Nothing follows the operator '"), str_view(&op.text), SV_LIT("'.")}, 3));
            node_at(parser, node)->range = span(start, op.range);
        }
        lhs = node;
    }
    return lhs;
}

/** @brief Parses a prefix operator, or falls through to a postfixed primary. */
static int parse_unary(Parser *parser) {
    const RLexToken token = current(parser);
    const int operand_prec = r_lsp_unary_precedence(token.kind, str_view(&token.text));
    if (operand_prec > 0) {
        const RLexToken op = advance(parser);
        skip_newlines(parser);
        const int operand = parse_expr(parser, operand_prec);
        const int node = new_node(parser, R_AST_UNARY, op.range, str_view(&op.text));
        if (operand >= 0) {
            array_push(&node_at(parser, node)->kids, operand);
            node_at(parser, node)->range = span(op.range, node_at(parser, operand)->range);
        } else {
            report(parser, op.range, "missing-operand",
                   join_message(
                       (StrView[]){SV_LIT("Nothing follows the operator '"), str_view(&op.text), SV_LIT("'.")}, 3));
        }
        return node;
    }
    const int primary = parse_primary(parser);
    if (primary < 0)
        return -1;
    return parse_postfix(parser, primary);
}

/** @brief Applies every postfix construct that follows an expression: calls, subscripts, `$`, `@`, `::`. */
static int parse_postfix(Parser *parser, int expr) {
    int lhs = expr;
    while (true) {
        if (at(parser, R_TOKEN_LPAREN)) {
            const RLexRange start = node_at(parser, lhs)->range;
            advance(parser);

            ++parser->nl_suppress;
            const int node = new_node(parser, R_AST_CALL, start, (StrView){0});
            array_push(&node_at(parser, node)->kids, lhs);
            RAstArgs args = {0};
            parse_args(parser, R_TOKEN_RPAREN, &args);
            node_at(parser, node)->args = args;
            if (!expect(parser, R_TOKEN_RPAREN, "unclosed-call", "')' to close the call")) {
                close_node(parser, node, start);
                --parser->nl_suppress;
                return node;
            }
            close_node(parser, node, start);
            --parser->nl_suppress;
            lhs = node;
            continue;
        }
        if (at(parser, R_TOKEN_LBRACKET) || at(parser, R_TOKEN_DBL_LBRACKET)) {
            const bool dbl = at(parser, R_TOKEN_DBL_LBRACKET);
            const RLexRange start = node_at(parser, lhs)->range;
            advance(parser);

            ++parser->nl_suppress;
            const int node = new_node(parser, R_AST_INDEX, start, dbl ? SV_LIT("[[") : SV_LIT("["));
            array_push(&node_at(parser, node)->kids, lhs);
            RAstArgs args = {0};
            parse_args(parser, R_TOKEN_RBRACKET, &args);
            node_at(parser, node)->args = args;
            const bool closed = expect(parser, R_TOKEN_RBRACKET, "unclosed-index",
                                       dbl ? "']]' to close the subscript" : "']' to close the subscript");
            if (dbl && closed)
                expect(parser, R_TOKEN_RBRACKET, "unclosed-index", "a second ']' to close '[['");
            close_node(parser, node, start);
            --parser->nl_suppress;
            if (!closed)
                return node;
            lhs = node;
            continue;
        }
        if (at_op(parser, "$") || at_op(parser, "@") || at_op(parser, "::") || at_op(parser, ":::")) {
            const RLexRange start = node_at(parser, lhs)->range;
            const RLexToken op = advance(parser);
            skip_newlines(parser);
            int rhs = -1;
            if (at(parser, R_TOKEN_IDENT) || at(parser, R_TOKEN_STR)) {
                const RLexToken name = advance(parser);
                rhs = new_node(parser, name.kind == R_TOKEN_STR ? R_AST_STR : R_AST_IDENT, name.range,
                               str_view(&name.text));
            } else if (at(parser, R_TOKEN_LPAREN)) {
                rhs = parse_primary(parser); // x$(dynamic) -- rare but legal
            } else {
                report(parser, current(parser).range, "syntax-error",
                       join_message((StrView[]){SV_LIT("Expected a name after '"), str_view(&op.text),
                                                SV_LIT("' but found "), describe(parser, current(parser)),
                                                SV_LIT(".")},
                                    5));
            }
            const int node = new_node(parser, R_AST_BINARY, start, str_view(&op.text));
            array_push(&node_at(parser, node)->kids, lhs);
            if (rhs >= 0)
                array_push(&node_at(parser, node)->kids, rhs);
            close_node(parser, node, start);
            lhs = node;
            continue;
        }
        return lhs;
    }
}

/**
 * @brief Parses a comma-separated argument list, including R's empty slots (`x[, 1]`, `switch(a = , 1)`).
 * @param closing the token kind that ends the list (not consumed here)
 * @param out receives one entry per argument, in order
 */
static void parse_args(Parser *parser, RLexKind closing, RAstArgs *out) {
    skip_newlines(parser);
    if (at(parser, closing) || at(parser, R_TOKEN_END))
        return;
    while (true) {
        RAstArg arg = parse_one_arg(parser, closing);
        array_push(out, arg);
        skip_newlines(parser);
        if (at(parser, R_TOKEN_COMMA)) {
            advance(parser);
            skip_newlines(parser);
            continue;
        }
        break;
    }
}

/** @brief Parses one argument: an optional `name =` followed by an optional value. */
static RAstArg parse_one_arg(Parser *parser, RLexKind closing) {
    RAstArg arg = {.value = -1};
    const bool named = (at(parser, R_TOKEN_IDENT) || at(parser, R_TOKEN_STR) || at(parser, R_TOKEN_DOTS)) &&
                       peek(parser, 1)->kind == R_TOKEN_OP && sv_eq_cstr(str_view(&peek(parser, 1)->text), "=");
    if (named) {
        const RLexToken name = advance(parser);
        arg.name = str_from(str_view(&name.text));
        arg.name_range = name.range;
        advance(parser); // the '='
        skip_newlines(parser);
    }
    if (at(parser, R_TOKEN_COMMA) || at(parser, closing) || at(parser, R_TOKEN_END)) {
        arg.value = -1; // an empty slot: `x[, 1]`, or `switch(a = , b = 1)`
        return arg;
    }
    arg.value = parse_expr(parser, R_PREC_ARG);
    if (arg.value < 0)
        sync_statement(parser);
    return arg;
}

/** @brief Parses a literal, name, keyword construct, block or parenthesized expression. */
static int parse_primary(Parser *parser) {
    const RLexToken tok = current(parser);
    switch (tok.kind) {
    case R_TOKEN_NUM:
        advance(parser);
        return new_node(parser, R_AST_NUM, tok.range, str_view(&tok.text));
    case R_TOKEN_STR:
        advance(parser);
        if (tok.unterminated) {
            report(parser, tok.range, "unterminated-string",
                   str_from(SV_LIT("This string literal is never closed.")));
        }
        return new_node(parser, R_AST_STR, tok.range, str_view(&tok.text));
    case R_TOKEN_TRUE:
    case R_TOKEN_FALSE:
        advance(parser);
        return new_node(parser, R_AST_BOOL, tok.range, str_view(&tok.text));
    case R_TOKEN_NULL:
        advance(parser);
        return new_node(parser, R_AST_NULL, tok.range, str_view(&tok.text));
    case R_TOKEN_NA:
        advance(parser);
        return new_node(parser, R_AST_NA, tok.range, str_view(&tok.text));
    case R_TOKEN_INF:
        advance(parser);
        return new_node(parser, R_AST_INF, tok.range, str_view(&tok.text));
    case R_TOKEN_NAN:
        advance(parser);
        return new_node(parser, R_AST_NAN, tok.range, str_view(&tok.text));
    case R_TOKEN_DOTS:
        advance(parser);
        return new_node(parser, R_AST_DOTS, tok.range, str_view(&tok.text));
    case R_TOKEN_BREAK:
        advance(parser);
        return new_node(parser, R_AST_BREAK, tok.range, str_view(&tok.text));
    case R_TOKEN_NEXT:
        advance(parser);
        return new_node(parser, R_AST_NEXT, tok.range, str_view(&tok.text));
    case R_TOKEN_IDENT:
        advance(parser);
        if (tok.unterminated) {
            report(parser, tok.range, "unterminated-name",
                   str_from(SV_LIT("This `backquoted name` is never closed.")));
        }
        return new_node(parser, R_AST_IDENT, tok.range, str_view(&tok.text));
    case R_TOKEN_LPAREN:
        return parse_paren(parser);
    case R_TOKEN_LBRACE:
        return parse_block(parser);
    case R_TOKEN_IF:
        return parse_if(parser);
    case R_TOKEN_FOR:
        return parse_for(parser);
    case R_TOKEN_WHILE:
        return parse_while(parser);
    case R_TOKEN_REPEAT:
        return parse_repeat(parser);
    case R_TOKEN_FUNCTION:
        return parse_function(parser);
    case R_TOKEN_ELSE:
        advance(parser);
        report(parser, tok.range, "dangling-else", str_from(SV_LIT("'else' without a matching 'if'.")));
        return new_node(parser, R_AST_ERROR, tok.range, str_view(&tok.text));
    default:
        break;
    }
    report(parser, tok.range, "syntax-error",
           join_message((StrView[]){SV_LIT("Unexpected "), describe(parser, tok),
                                    SV_LIT(" where an expression was expected.")},
                        3));
    return -1;
}

/** @brief Parses `( expr )`. */
static int parse_paren(Parser *parser) {
    const RLexRange start = current(parser).range;
    advance(parser);

    ++parser->nl_suppress;
    skip_newlines(parser);
    const int inner = parse_expr(parser, R_PREC_HELP);
    skip_newlines(parser);
    const int node = new_node(parser, R_AST_PAREN, start, (StrView){0});
    if (inner >= 0)
        array_push(&node_at(parser, node)->kids, inner);
    expect(parser, R_TOKEN_RPAREN, "unclosed-paren", "')' to close '('");
    close_node(parser, node, start);
    --parser->nl_suppress;
    return node;
}

/** @brief Parses a `{ ... }` block, one statement per newline or `;`. */
static int parse_block(Parser *parser) {
    const RLexRange start = current(parser).range;
    advance(parser);

    int saved_suppression = parser->nl_suppress;
    parser->nl_suppress = 0;
    parser->brace_depth++;
    const int node = new_node(parser, R_AST_BLOCK, start, (StrView){0});
    while (!at(parser, R_TOKEN_RBRACE) && !at(parser, R_TOKEN_END)) {
        if (at(parser, R_TOKEN_NEWLINE) || at(parser, R_TOKEN_SEMI)) {
            advance(parser);
            continue;
        }
        const size_t before = parser->pos;
        const int stmt = parse_expr(parser, R_PREC_HELP);
        if (stmt >= 0)
            array_push(&node_at(parser, node)->kids, stmt);
        end_statement(parser);
        if (parser->pos == before)
            advance(parser);
    }
    parser->brace_depth--;
    expect(parser, R_TOKEN_RBRACE, "unclosed-brace", "'}' to close '{'");
    close_node(parser, node, start);
    parser->nl_suppress = saved_suppression;
    return node;
}

/** @brief Parses `if (cond) expr` and its optional `else` branch. */
static int parse_if(Parser *parser) {
    const RLexRange start = current(parser).range;
    advance(parser);
    const int node = new_node(parser, R_AST_IF, start, (StrView){0});
    if (!expect(parser, R_TOKEN_LPAREN, "syntax-error", "'(' after 'if'")) {
        close_node(parser, node, start);
        return node;
    }
    {

        ++parser->nl_suppress;
        const int cond = parse_expr(parser, R_PREC_HELP);
        if (cond >= 0)
            array_push(&node_at(parser, node)->kids, cond);
        expect(parser, R_TOKEN_RPAREN, "unclosed-paren", "')' to close the 'if' condition");
        --parser->nl_suppress;
    }
    skip_newlines(parser);
    const int then_branch = parse_expr(parser, R_PREC_HELP);
    if (then_branch >= 0)
        array_push(&node_at(parser, node)->kids, then_branch);
    // `else` may sit on its own line inside a block, but at top level
    // R has already ended the statement by then -- so report that
    // rather than silently accepting a file R itself would reject.
    const size_t save = parser->pos;
    bool crossed_newline = false;
    while (at(parser, R_TOKEN_NEWLINE)) {
        crossed_newline = true;
        advance(parser);
    }
    if (at(parser, R_TOKEN_ELSE)) {
        const RLexToken else_tok = current(parser);
        if (crossed_newline && parser->brace_depth == 0) {
            report(parser, else_tok.range, "else-at-top-level",
                   str_from(SV_LIT("At top level 'else' must be on the same line as the end of the 'if' branch.")));
        }
        advance(parser);
        skip_newlines(parser);
        const int else_branch = parse_expr(parser, R_PREC_HELP);
        if (else_branch >= 0)
            array_push(&node_at(parser, node)->kids, else_branch);
    } else {
        parser->pos = save; // the newlines belong to the enclosing statement list
    }
    close_node(parser, node, start);
    return node;
}

/** @brief Parses `for (var in seq) body`. */
static int parse_for(Parser *parser) {
    const RLexRange start = current(parser).range;
    advance(parser);
    const int node = new_node(parser, R_AST_FOR, start, (StrView){0});
    if (!expect(parser, R_TOKEN_LPAREN, "syntax-error", "'(' after 'for'")) {
        close_node(parser, node, start);
        return node;
    }
    {

        ++parser->nl_suppress;
        // The new node has to exist before `node` is borrowed again:
        // new_node(parser) can reallocate the arena, which would leave a reference
        // taken across the call dangling.
        int var_node = -1;
        if (at(parser, R_TOKEN_IDENT)) {
            const RLexToken var = advance(parser);
            var_node = new_node(parser, R_AST_IDENT, var.range, str_view(&var.text));
        } else {
            report(parser, current(parser).range, "syntax-error",
                   join_message((StrView[]){SV_LIT("Expected a loop variable but found "),
                                            describe(parser, current(parser)), SV_LIT(".")},
                                3));
            var_node = new_node(parser, R_AST_ERROR, current(parser).range, (StrView){0});
        }
        array_push(&node_at(parser, node)->kids, var_node);
        skip_newlines(parser);
        expect(parser, R_TOKEN_IN, "syntax-error", "'in' after the loop variable");
        skip_newlines(parser);
        const int seq = parse_expr(parser, R_PREC_HELP);
        if (seq >= 0)
            array_push(&node_at(parser, node)->kids, seq);
        expect(parser, R_TOKEN_RPAREN, "unclosed-paren", "')' to close the 'for' header");
        --parser->nl_suppress;
    }
    skip_newlines(parser);
    const int body = parse_expr(parser, R_PREC_HELP);
    if (body >= 0)
        array_push(&node_at(parser, node)->kids, body);
    close_node(parser, node, start);
    return node;
}

/** @brief Parses `while (cond) body`. */
static int parse_while(Parser *parser) {
    const RLexRange start = current(parser).range;
    advance(parser);
    const int node = new_node(parser, R_AST_WHILE, start, (StrView){0});
    if (!expect(parser, R_TOKEN_LPAREN, "syntax-error", "'(' after 'while'")) {
        close_node(parser, node, start);
        return node;
    }
    {

        ++parser->nl_suppress;
        const int cond = parse_expr(parser, R_PREC_HELP);
        if (cond >= 0)
            array_push(&node_at(parser, node)->kids, cond);
        expect(parser, R_TOKEN_RPAREN, "unclosed-paren", "')' to close the 'while' condition");
        --parser->nl_suppress;
    }
    skip_newlines(parser);
    const int body = parse_expr(parser, R_PREC_HELP);
    if (body >= 0)
        array_push(&node_at(parser, node)->kids, body);
    close_node(parser, node, start);
    return node;
}

/** @brief Parses `repeat body`. */
static int parse_repeat(Parser *parser) {
    const RLexRange start = current(parser).range;
    advance(parser);
    skip_newlines(parser);
    const int node = new_node(parser, R_AST_REPEAT, start, (StrView){0});
    const int body = parse_expr(parser, R_PREC_HELP);
    if (body >= 0)
        array_push(&node_at(parser, node)->kids, body);
    close_node(parser, node, start);
    return node;
}

/** @brief Parses `function(formals) body`, including the `\(x)` shorthand. */
static int parse_function(Parser *parser) {
    const RLexRange start = current(parser).range;
    const RLexToken kw = advance(parser);
    const int node = new_node(parser, R_AST_FUNCTION, start, str_view(&kw.text));
    if (!expect(parser, R_TOKEN_LPAREN, "syntax-error", "'(' after 'function'")) {
        close_node(parser, node, start);
        return node;
    }
    RAstArgs formals = {0};
    {

        ++parser->nl_suppress;
        if (!at(parser, R_TOKEN_RPAREN)) {
            while (true) {
                RAstArg formal = {.value = -1};
                if (at(parser, R_TOKEN_IDENT) || at(parser, R_TOKEN_DOTS)) {
                    const RLexToken name = advance(parser);
                    formal.name = str_from(str_view(&name.text));
                    formal.name_range = name.range;
                } else if (at(parser, R_TOKEN_RPAREN) || at(parser, R_TOKEN_COMMA)) {
                    report(parser, current(parser).range, "syntax-error",
                           str_from(SV_LIT("Empty formal argument in the function header.")));
                } else {
                    report(parser, current(parser).range, "syntax-error",
                           join_message((StrView[]){SV_LIT("Expected a formal argument name but found "),
                                                    describe(parser, current(parser)), SV_LIT(".")},
                                        3));
                    sync_statement(parser);
                    break;
                }
                skip_newlines(parser);
                if (at_op(parser, "=")) {
                    advance(parser);
                    skip_newlines(parser);
                    formal.value = parse_expr(parser, R_PREC_ARG);
                    skip_newlines(parser);
                }
                array_push(&formals, formal);
                if (at(parser, R_TOKEN_COMMA)) {
                    advance(parser);
                    skip_newlines(parser);
                    continue;
                }
                break;
            }
        }
        node_at(parser, node)->args = formals;
        expect(parser, R_TOKEN_RPAREN, "unclosed-paren", "')' to close the function header");
        --parser->nl_suppress;
    }
    skip_newlines(parser);
    const int body = parse_expr(parser, R_PREC_HELP);
    if (body >= 0) {
        array_push(&node_at(parser, node)->kids, body);
    } else {
        report(parser, previous_range(parser), "syntax-error", str_from(SV_LIT("This function has no body.")));
    }
    close_node(parser, node, start);
    return node;
}

RAst r_lsp_parse(const StrView *lines, size_t count) {
    RLexResult lex = r_lsp_tokenize(lines, count, true);
    Parser parser = {.tokens = lex.tokens, .out = {.comments = lex.comments}};
    lex.comments = (RLexComments){0};
    while (!at(&parser, R_TOKEN_END)) {
        RLexToken token = current(&parser);
        if (token.kind == R_TOKEN_NEWLINE || token.kind == R_TOKEN_SEMI) {
            advance(&parser);
            continue;
        }
        if (token.kind == R_TOKEN_RBRACE || token.kind == R_TOKEN_RPAREN || token.kind == R_TOKEN_RBRACKET) {
            StrView parts[] = {SV_LIT("Unmatched "), describe(&parser, token), SV_LIT(".")};
            report(&parser, token.range, "unmatched-bracket",
                   join_message(parts, sizeof(parts) / sizeof(parts[0])));
            advance(&parser);
            continue;
        }
        size_t before = parser.pos;
        int statement = parse_expr(&parser, R_PREC_HELP);
        if (statement >= 0)
            array_push(&parser.out.roots, statement);
        end_statement(&parser);
        if (parser.pos == before)
            advance(&parser);
    }
    r_lsp_lex_free(&lex);
    str_free(&parser.description);
    return parser.out;
}

void r_lsp_parse_free(RAst *result) {
    for (size_t i = 0; i < result->nodes.len; ++i) {
        RAstNode *node = &result->nodes.items[i];
        str_free(&node->text);
        array_free(&node->kids);
        for (size_t j = 0; j < node->args.len; ++j)
            str_free(&node->args.items[j].name);
        array_free(&node->args);
    }
    for (size_t i = 0; i < result->comments.len; ++i)
        str_free(&result->comments.items[i].text);
    for (size_t i = 0; i < result->errors.len; ++i)
        str_free(&result->errors.items[i].message);
    array_free(&result->nodes);
    array_free(&result->roots);
    array_free(&result->comments);
    array_free(&result->errors);
}
