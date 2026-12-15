#include "r_format_parse_state.h"
#include "r_format_text.h"

typedef struct {
    const RFLexResult *lex;
    size_t p;
    int depth, nest, error_line;
    RFComments pending;
    Str error;
} RFParseState;

static RFNode *parse_expr(RFParseState *state, int min_prec);

static void fail(RFParseState *state, StrView message) {
    if (state->error.len) return;
    state->error = str_from(message);
    state->error_line = state->lex->tokens.items[state->p].line;
}

static void trivia(RFParseState *state) {
    const RFToken *token = &state->lex->tokens.items[state->p];
    while (token->kind == RF_COMMENT) {
        r_format_add_comment(&state->pending, token->text, token->blanks);
        ++state->p;
        ++token;
    }
}

static void rewind(RFParseState *state, size_t cursor, size_t pending_count) {
    state->p = cursor;
    while (state->pending.len > pending_count) {
        str_free(&state->pending.items[--state->pending.len].text);
    }
}

static void state_free(RFParseState *state) {
    rewind(state, 0, 0);
    array_free(&state->pending);
    str_free(&state->error);
}

static void statements(RFParseState *state, RFTokenKind stop, RFNode *block) {
    const RFToken *tokens = state->lex->tokens.items;
    while (!state->error.len) {
        trivia(state);
        while (tokens[state->p].kind == RF_SEMI) {
            ++state->p;
            trivia(state);
        }
        const RFToken *token = &tokens[state->p];
        if (token->kind == stop || token->kind == RF_EOF) break;
        int blanks = state->pending.len ? state->pending.items[0].blanks : token->blanks;
        RFNode *statement = parse_expr(state, 1);
        if (!statement) break;
        statement->stmt_blanks = blanks;
        token = &tokens[state->p];
        if (token->kind == RF_COMMENT && token->newlines == 0) {
            str_set(&statement->trailing, token->text);
            ++state->p;
        }
        r_format_node_add_child(block, statement);
        r_format_hoist_comments(statement);
        r_format_normalize_assignment(statement);
    }

    trivia(state);
    block->tail = state->pending;
    state->pending = (RFComments){0};
}

static RFArg *begin_argument(RFParseState *state, RFNode *call) {
    RFArg arg = {.leading = state->pending};
    state->pending = (RFComments){0};
    array_push(&call->args, arg);
    return &call->args.items[call->args.len - 1];
}

static void argument_comment(RFParseState *state, RFArg *arg) {
    const RFToken *token = &state->lex->tokens.items[state->p];
    if (token->kind == RF_COMMENT && token->newlines == 0) {
        str_set(&arg->trailing, token->text);
        ++state->p;
    }
}

static void args(RFParseState *state, RFTokenKind close, RFNode *call) {
    const RFToken *tokens = state->lex->tokens.items;
    ++state->depth;
    bool after_comma = false;
    while (!state->error.len) {
        trivia(state);
        const RFToken *token = &tokens[state->p];
        if (token->kind == close || token->kind == RF_EOF ||
            (close == RF_RBRACK && token->kind == RF_RBRACE)) {
            // A trailing comma leaves a missing argument, which is meaningful in a subscript.
            if (after_comma) begin_argument(state, call);
            break;
        }
        RFArg *arg = begin_argument(state, call);
        if (token->kind == RF_IDENT || token->kind == RF_STR) {
            const RFToken *next = r_format_peek_significant(state->lex, state->p, 1);
            if (next->kind == RF_OP && sv_eq_cstr(next->text, "=")) {
                arg->name = r_format_node_new(RF_LEAF, token->text);
                ++state->p;
                trivia(state);
                ++state->p;
            }
        }
        trivia(state);
        RFTokenKind kind = tokens[state->p].kind;
        if (kind != close && kind != RF_COMMA) {
            arg->value = parse_expr(state, 1);
            if (!arg->value) break;
        }
        argument_comment(state, arg);
        after_comma = tokens[state->p].kind == RF_COMMA;
        if (!after_comma) break;
        ++state->p;
        if (!arg->trailing.len) argument_comment(state, arg);
    }
    trivia(state);
    call->tail = state->pending;
    state->pending = (RFComments){0};
    --state->depth;
}

/* Limit recursive parsing and the depth handed to the printer and AST destructor. */
enum { MAX_NEST = 1000 };

static const RFToken *current(const RFParseState *state) {
    return &state->lex->tokens.items[state->p];
}

static bool keyword(const RFParseState *state, const char *word) {
    return current(state)->kind == RF_IDENT && sv_eq_cstr(current(state)->text, word);
}

static bool expect(RFParseState *state, RFTokenKind kind, const char *description) {
    trivia(state);
    if (current(state)->kind == kind) {
        ++state->p;
        return true;
    }
    Str message = str_from(sv_from_cstr("expected "));
    str_append_cstr(&message, description);
    fail(state, str_view(&message));
    str_free(&message);
    return false;
}

static void quoted_error(RFParseState *state, const char *prefix, StrView text) {
    Str message = str_from(sv_from_cstr(prefix));
    str_append(&message, text);
    str_append_cstr(&message, "'");
    fail(state, str_view(&message));
    str_free(&message);
}

static RFNode *branch(RFNodeKind kind, StrView text, RFNode *left, RFNode *right) {
    RFNode *node = r_format_node_new(kind, text);
    r_format_node_add_child(node, left);
    if (right) r_format_node_add_child(node, right);
    return node;
}

static RFNode *postfix(RFParseState *state, RFNode *base) {
    while (!state->error.len) {
        const RFToken *token = current(state);
        if (!state->depth && token->newlines) break;
        if (token->kind == RF_LPAREN || token->kind == RF_LBRACK || token->kind == RF_LBRACK2) {
            bool call = token->kind == RF_LPAREN;
            RFTokenKind close = call ? RF_RPAREN : RF_RBRACK;
            base = branch(call ? RF_CALL : RF_INDEX, (StrView){0}, base, NULL);
            base->bracket2 = token->kind == RF_LBRACK2;
            ++state->p;
            args(state, close, base);
            if (!expect(state, close, call ? "')'" : "']'") ||
                (base->bracket2 && !expect(state, close, "']]'"))) break;
            continue;
        }
        StrView op = token->text;
        if (token->kind != RF_OP ||
            !(sv_eq_cstr(op, "$") || sv_eq_cstr(op, "@") || sv_eq_cstr(op, "::") || sv_eq_cstr(op, ":::"))) break;
        ++state->p;
        trivia(state);
        token = current(state);
        if (token->kind != RF_IDENT && token->kind != RF_STR) {
            quoted_error(state, "expected a name after '", op);
            break;
        }
        RFNode *name = r_format_node_new(RF_LEAF, token->text);
        ++state->p;
        base = branch(RF_BINARY, op, base, name);
    }
    if (!state->error.len) return base;
    r_format_node_free(base);
    return NULL;
}

static RFNode *condition(RFParseState *state, const char *description) {
    if (!expect(state, RF_LPAREN, description)) return NULL;
    ++state->depth;
    RFNode *value = parse_expr(state, 1);
    trivia(state);
    --state->depth;
    if (value && expect(state, RF_RPAREN, "')'")) return value;
    r_format_node_free(value);
    return NULL;
}

static RFNode *control(RFParseState *state, RFNodeKind kind, const char *description) {
    ++state->p;
    RFNode *cond = condition(state, description);
    if (!cond) return NULL;
    RFNode *body = parse_expr(state, 1);
    if (!body) {
        r_format_node_free(cond);
        return NULL;
    }
    RFNode *node = branch(kind, (StrView){0}, cond, body);
    if (kind == RF_IF) {
        size_t cursor = state->p;
        size_t pending = state->pending.len;
        trivia(state);
        if (keyword(state, "else")) {
            ++state->p;
            RFNode *alt = parse_expr(state, 1);
            if (!alt) {
                r_format_node_free(node);
                return NULL;
            }
            r_format_node_add_child(node, alt);
        } else {
            rewind(state, cursor, pending);
        }
    }
    return node;
}

static RFNode *parse_for(RFParseState *state) {
    ++state->p;
    if (!expect(state, RF_LPAREN, "'(' after 'for'")) return NULL;
    ++state->depth;
    trivia(state);
    if (!expect(state, RF_IDENT, "a loop variable")) return NULL;
    StrView variable = state->lex->tokens.items[state->p - 1].text;
    trivia(state);
    if (!keyword(state, "in")) {
        fail(state, sv_from_cstr("expected 'in'"));
        return NULL;
    }
    ++state->p;
    RFNode *seq = parse_expr(state, 1);
    if (!seq) return NULL;
    trivia(state);
    --state->depth;
    if (!expect(state, RF_RPAREN, "')'")) {
        r_format_node_free(seq);
        return NULL;
    }
    RFNode *body = parse_expr(state, 1);
    if (!body) {
        r_format_node_free(seq);
        return NULL;
    }
    RFNode *node = branch(RF_FOR, (StrView){0}, r_format_node_new(RF_LEAF, variable), seq);
    r_format_node_add_child(node, body);
    return node;
}

static RFNode *function(RFParseState *state, StrView spelling) {
    ++state->p;
    if (!expect(state, RF_LPAREN, "'(' after 'function'")) return NULL;
    RFNode *node = r_format_node_new(RF_FUNC, spelling);
    args(state, RF_RPAREN, node);
    if (expect(state, RF_RPAREN, "')'")) {
        RFNode *body = parse_expr(state, 1);
        if (body) {
            r_format_node_add_child(node, body);
            return node;
        }
    }
    r_format_node_free(node);
    return NULL;
}

static RFNode *primary(RFParseState *state) {
    const RFToken *token = current(state);
    switch (token->kind) {
    case RF_IDENT:
        if (keyword(state, "if")) return control(state, RF_IF, "'(' after 'if'");
        if (keyword(state, "while")) return control(state, RF_WHILE, "'(' after 'while'");
        if (keyword(state, "for")) return parse_for(state);
        if (keyword(state, "function")) return function(state, token->text);
        if (keyword(state, "repeat")) {
            ++state->p;
            RFNode *body = parse_expr(state, 1);
            return body ? branch(RF_REPEAT, (StrView){0}, body, NULL) : NULL;
        }
        ++state->p;
        return postfix(state, r_format_node_new(RF_LEAF, token->text));
    case RF_NUM:
    case RF_STR:
        ++state->p;
        return postfix(state, r_format_node_new(RF_LEAF, token->text));
    case RF_LPAREN: {
        ++state->p;
        ++state->depth;
        RFNode *inner = parse_expr(state, 1);
        if (!inner) return NULL;
        RFNode *node = branch(RF_PAREN, (StrView){0}, inner, NULL);
        trivia(state);
        node->tail = state->pending;
        state->pending = (RFComments){0};
        --state->depth;
        if (expect(state, RF_RPAREN, "')'")) return postfix(state, node);
        r_format_node_free(node);
        return NULL;
    }
    case RF_LBRACE: {
        ++state->p;
        int saved = state->depth;
        state->depth = 0;
        RFNode *node = r_format_node_new(RF_BLOCK, (StrView){0});
        statements(state, RF_RBRACE, node);
        state->depth = saved;
        if (expect(state, RF_RBRACE, "'}'")) return postfix(state, node);
        r_format_node_free(node);
        return NULL;
    }
    case RF_OP:
        if (sv_eq_cstr(token->text, "\\")) return function(state, token->text);
        break;
    default:
        break;
    }
    quoted_error(state, "unexpected '", token->kind == RF_EOF ? sv_from_cstr("end of file") : token->text);
    return NULL;
}

static int prefix_precedence(const RFToken *token) {
    if (token->kind != RF_OP) return 0;
    if (sv_eq_cstr(token->text, "-") || sv_eq_cstr(token->text, "+")) return 14;
    if (sv_eq_cstr(token->text, "!")) return 8;
    if (sv_eq_cstr(token->text, "~")) return 5;
    return sv_eq_cstr(token->text, "?") ? 1 : 0;
}

static RFNode *unary(RFParseState *state) {
    if (++state->nest > MAX_NEST) {
        fail(state, sv_from_cstr("expression nested too deeply"));
        --state->nest;
        return NULL;
    }
    trivia(state);
    RFComments leading = state->pending;
    state->pending = (RFComments){0};
    const RFToken *token = current(state);
    int precedence = prefix_precedence(token);
    RFNode *node;
    if (precedence) {
        ++state->p;
        RFNode *operand = parse_expr(state, precedence);
        node = operand ? branch(RF_UNARY, token->text, operand, NULL) : NULL;
    } else {
        node = primary(state);
    }
    --state->nest;
    if (node) {
        node->leading = leading;
        node->blanks = token->blanks;
    } else {
        for (size_t i = 0; i < leading.len; ++i) str_free(&leading.items[i].text);
        array_free(&leading);
    }
    return node;
}

static RFNode *parse_expr(RFParseState *state, int min_prec) {
    RFNode *left = unary(state);
    if (!left) return NULL;
    int chain = 0;
    for (;;) {
        const RFToken *token = current(state);
        if ((!state->depth && token->newlines) || token->kind != RF_OP) return left;
        StrView op = token->text;
        int prec = r_format_binary_precedence(op);
        if (!prec || prec < min_prec) return left;
        if (state->nest + ++chain > MAX_NEST) {
            fail(state, sv_from_cstr("expression nested too deeply"));
            break;
        }
        ++state->p;
        token = current(state);
        StrView trailing = {0};
        if (token->kind == RF_COMMENT && !token->newlines) {
            trailing = token->text;
            ++state->p;
        }
        RFNode *right = parse_expr(state, r_format_right_associative(op) ? prec : prec + 1);
        if (!right) break;
        left = branch(RF_BINARY, sv_eq_cstr(op, "**") ? sv_from_cstr("^") : op, left, right);
        str_set(&left->op_trailing, trailing);
    }
    r_format_node_free(left);
    return NULL;
}

RFNode *r_format_parse(const RFLexResult *lex, Str *error, int *error_line) {
    RFParseState state = {.lex = lex};
    RFNode *root = r_format_node_new(RF_BLOCK, (StrView){0});
    statements(&state, RF_EOF, root);
    if (!state.error.len && current(&state)->kind != RF_EOF) {
        quoted_error(&state, "unexpected '", current(&state)->text);
    }
    if (state.error.len) {
        *error = state.error;
        state.error = (Str){0};
        *error_line = state.error_line;
        r_format_node_free(root);
        root = NULL;
    }
    state_free(&state);
    return root;
}
