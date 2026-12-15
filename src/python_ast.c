#include "python_ast_native.h"

#include "base/sort.h"
#include "python_literals.h"

#include <ctype.h>

typedef struct {
    PythonTokenKind kind;
    StrView text, prefix;
    PyPos start, end;
    bool unterminated;
} PythonParseToken;

typedef struct {
    const PythonParseToken *tokens;
    size_t count, index;
    PythonLexErrors *errors;
    int depth;
    bool reported_deep;
} PythonParseCursor;

static PyNode *parse_test(PythonParseCursor *cursor);
static PyNode *parse_lambda(PythonParseCursor *cursor);
static PyNode *parse_yield(PythonParseCursor *cursor);
static PyNode *parse_or_test(PythonParseCursor *cursor);
static PyNode *parse_target(PythonParseCursor *cursor);
static PyNode *parse_target_list(PythonParseCursor *cursor, const char *stop);
static PyNode *parse_test_list(PythonParseCursor *cursor);

static void report(PythonParseCursor *cursor, PyPos start, PyPos end, const char *code, StrView message) {
    if (!cursor->errors) return;
    for (size_t i = 0; i < cursor->errors->len; ++i) {
        if (cursor->errors->items[i].start.line == start.line) return;
    }
    if (end.line == start.line && end.col <= start.col) end.col = start.col + 1;
    PythonLexError error = {{start.line, start.col}, {end.line, end.col}, code, str_from(message)};
    array_push(cursor->errors, error);
}

static const PythonParseToken *ahead(const PythonParseCursor *cursor, size_t n) {
    size_t at = cursor->index + n;
    return &cursor->tokens[at < cursor->count ? at : cursor->count - 1];
}

static PythonTokenKind kind(const PythonParseCursor *cursor) {
    return ahead(cursor, 0)->kind;
}

static void advance(PythonParseCursor *cursor) {
    if (cursor->index + 1 < cursor->count) ++cursor->index;
}

static PyPos previous_end(const PythonParseCursor *cursor) {
    return cursor->index > 0 ? cursor->tokens[cursor->index - 1].end : (PyPos){0, 0};
}

static bool at(const PythonParseCursor *cursor, PythonTokenKind expected, const char *text) {
    const PythonParseToken *token = ahead(cursor, 0);
    return token->kind == expected && sv_eq_cstr(token->text, text);
}

static bool accept(PythonParseCursor *cursor, PythonTokenKind expected, const char *text) {
    if (!at(cursor, expected, text)) return false;
    advance(cursor);
    return true;
}

static void describe_token(const PythonParseToken *token, Str *message) {
    switch (token->kind) {
    case PY_TOKEN_END: str_append(message, SV_LIT("end of file")); break;
    case PY_TOKEN_NEWLINE: str_append(message, SV_LIT("end of line")); break;
    case PY_TOKEN_INDENT: str_append(message, SV_LIT("an indented block")); break;
    case PY_TOKEN_DEDENT: str_append(message, SV_LIT("the end of this block")); break;
    default:
        str_push(message, '\'');
        str_append(message, token->text);
        str_push(message, '\'');
        break;
    }
}

static void expected(PythonParseCursor *cursor, const char *code, const char *label) {
    if (!cursor->errors) return;
    const PythonParseToken *token = ahead(cursor, 0);
    Str message = str_from_cstr("Expected ");
    str_append_cstr(&message, label);
    str_append(&message, SV_LIT(", found "));
    describe_token(token, &message);
    report(cursor, token->start, token->end, code, str_view(&message));
    str_free(&message);
}

static bool expect(PythonParseCursor *cursor, PythonTokenKind kind, const char *text, const char *label) {
    if (accept(cursor, kind, text)) return true;
    expected(cursor, "expected-token", label);
    return false;
}

static Str expect_name(PythonParseCursor *cursor) {
    const PythonParseToken *token = ahead(cursor, 0);
    if (token->kind == PY_TOKEN_NAME) {
        advance(cursor);
        return str_from(token->text);
    }
    expected(cursor, "expected-name", "a name");
    return (Str){0};
}

static void dotted_tail(PythonParseCursor *cursor, Str *out) {
    while (at(cursor, PY_TOKEN_OP, ".") && ahead(cursor, 1)->kind == PY_TOKEN_NAME) {
        advance(cursor);
        str_push(out, '.');
        str_append(out, ahead(cursor, 0)->text);
        advance(cursor);
    }
}

static PyNode *make_node(PyNodeKind kind, PyPos start) {
    PyNode *node = xcalloc(1, sizeof(*node));
    node->kind = kind;
    node->start = start;
    node->end = start;
    return node;
}

static PyNode *alias(PythonParseCursor *cursor, bool dotted) {
    PyPos start = ahead(cursor, 0)->start;
    PyNode *node = make_node(PY_NODE_ALIAS, start);
    node->name_pos = start;
    node->name = expect_name(cursor);
    if (dotted) dotted_tail(cursor, &node->name);
    if (accept(cursor, PY_TOKEN_KEYWORD, "as")) node->str_value = expect_name(cursor);
    node->end = previous_end(cursor);
    return node;
}

static PyNode *parse_import(PythonParseCursor *cursor) {
    PyNode *node = make_node(PY_NODE_IMPORT, ahead(cursor, 0)->start);
    advance(cursor);
    do {
        array_push(&node->kids, alias(cursor, true));
    } while (accept(cursor, PY_TOKEN_OP, ","));
    node->end = previous_end(cursor);
    return node;
}

static PyNode *parse_import_from(PythonParseCursor *cursor) {
    PyNode *node = make_node(PY_NODE_IMPORT_FROM, ahead(cursor, 0)->start);
    advance(cursor);
    while (at(cursor, PY_TOKEN_OP, ".") || at(cursor, PY_TOKEN_OP, "...")) {
        str_append(&node->name, ahead(cursor, 0)->text);
        advance(cursor);
    }
    if (!at(cursor, PY_TOKEN_KEYWORD, "import")) {
        Str name = expect_name(cursor);
        str_append(&node->name, str_view(&name));
        str_free(&name);
        dotted_tail(cursor, &node->name);
    }
    expect(cursor, PY_TOKEN_KEYWORD, "import", "'import'");
    if (accept(cursor, PY_TOKEN_OP, "*")) {
        PyNode *star = make_node(PY_NODE_ALIAS, previous_end(cursor));
        star->name = str_from_cstr("*");
        array_push(&node->kids, star);
    } else {
        bool parenthesized = accept(cursor, PY_TOKEN_OP, "(");
        do {
            if (parenthesized && at(cursor, PY_TOKEN_OP, ")")) break;
            array_push(&node->kids, alias(cursor, false));
        } while (accept(cursor, PY_TOKEN_OP, ","));
        if (parenthesized) expect(cursor, PY_TOKEN_OP, ")", "')'");
    }
    node->end = previous_end(cursor);
    return node;
}

static void parse_skip_newlines(PythonParseCursor *cursor) {
    while (kind(cursor) == PY_TOKEN_NEWLINE) advance(cursor);
}

static void parse_recover_line(PythonParseCursor *cursor) {
    PythonTokenKind token = kind(cursor);
    while (token != PY_TOKEN_END && token != PY_TOKEN_NEWLINE) {
        if (token == PY_TOKEN_INDENT || token == PY_TOKEN_DEDENT) return;
        advance(cursor);
        token = kind(cursor);
    }
    if (token == PY_TOKEN_NEWLINE) advance(cursor);
}

static void parse_skip_block(PythonParseCursor *cursor) {
    if (kind(cursor) != PY_TOKEN_INDENT) return;
    int level = 0;
    do {
        if (kind(cursor) == PY_TOKEN_INDENT) ++level;
        if (kind(cursor) == PY_TOKEN_DEDENT) --level;
        advance(cursor);
    } while (kind(cursor) != PY_TOKEN_END && level > 0);
}

static void parse_recover_statement(PythonParseCursor *cursor) {
    parse_recover_line(cursor);
    parse_skip_newlines(cursor);
    parse_skip_block(cursor);
}

static bool at_line_end(const PythonParseCursor *cursor) {
    PythonTokenKind token = kind(cursor);
    return token == PY_TOKEN_NEWLINE || token == PY_TOKEN_END || token == PY_TOKEN_DEDENT ||
           at(cursor, PY_TOKEN_OP, ";");
}

static bool python2_call(const PythonParseCursor *cursor) {
    const PythonParseToken *next = ahead(cursor, 1);
    switch (next->kind) {
    case PY_TOKEN_STRING:
    case PY_TOKEN_NUMBER:
    case PY_TOKEN_NAME:
        return true;
    case PY_TOKEN_KEYWORD:
        return sv_eq_cstr(next->text, "not") || sv_eq_cstr(next->text, "None") ||
               sv_eq_cstr(next->text, "True") || sv_eq_cstr(next->text, "False") ||
               sv_eq_cstr(next->text, "lambda");
    case PY_TOKEN_OP:
        return sv_eq_cstr(next->text, ">>");
    default:
        return false;
    }
}

static PyNodeKind simple_statement_kind(const PythonParseToken *token) {
    static const struct { const char *keyword; PyNodeKind kind; } statements[] = {
        {"pass", PY_NODE_PASS}, {"break", PY_NODE_BREAK}, {"continue", PY_NODE_CONTINUE},
        {"return", PY_NODE_RETURN}, {"raise", PY_NODE_RAISE}, {"global", PY_NODE_GLOBAL},
        {"nonlocal", PY_NODE_NONLOCAL}, {"del", PY_NODE_DELETE}, {"assert", PY_NODE_ASSERT},
    };
    if (token->kind == PY_TOKEN_KEYWORD) {
        for (size_t i = 0; i < sizeof(statements) / sizeof(statements[0]); ++i) {
            if (sv_eq_cstr(token->text, statements[i].keyword)) return statements[i].kind;
        }
    }
    return PY_NODE_PLACEHOLDER;
}

static PyNode *parse_expr_statement(PythonParseCursor *cursor);

static PyNode *parse_simple_statement(PythonParseCursor *cursor) {
    if (at(cursor, PY_TOKEN_KEYWORD, "import")) return parse_import(cursor);
    if (at(cursor, PY_TOKEN_KEYWORD, "from")) return parse_import_from(cursor);
    const PythonParseToken *token = ahead(cursor, 0);
    PyNodeKind statement = simple_statement_kind(token);
    if (statement == PY_NODE_PLACEHOLDER) {
        bool print = at(cursor, PY_TOKEN_NAME, "print");
        bool exec = at(cursor, PY_TOKEN_NAME, "exec");
        if ((print || exec) && python2_call(cursor)) {
            if (cursor->errors) {
                report(cursor, token->start, token->end, print ? "python2-print" : "python2-exec",
                               print ? SV_LIT("Python 2 print statement; use print(...)") :
                                       SV_LIT("Python 2 exec statement; use exec(...)"));
            }
            parse_recover_line(cursor);
            return NULL;
        }
        return parse_expr_statement(cursor);
    }

    PyNode *node = make_node(statement, token->start);
    advance(cursor);
    switch (statement) {
    case PY_NODE_RETURN:
        if (!at_line_end(cursor)) array_push(&node->kids, parse_test_list(cursor));
        break;
    case PY_NODE_RAISE:
        if (!at_line_end(cursor)) {
            array_push(&node->kids, parse_test(cursor));
            if (accept(cursor, PY_TOKEN_KEYWORD, "from")) {
                array_push(&node->kids, parse_test(cursor));
            }
        }
        break;
    case PY_NODE_GLOBAL:
    case PY_NODE_NONLOCAL:
        do {
            PyNode *name = make_node(PY_NODE_NAME, ahead(cursor, 0)->start);
            name->name = expect_name(cursor);
            name->end = previous_end(cursor);
            array_push(&node->kids, name);
        } while (accept(cursor, PY_TOKEN_OP, ","));
        break;
    case PY_NODE_DELETE:
        do {
            array_push(&node->targets, parse_target(cursor));
        } while (accept(cursor, PY_TOKEN_OP, ",") && !at_line_end(cursor));
        break;
    case PY_NODE_ASSERT:
        array_push(&node->kids, parse_test(cursor));
        if (accept(cursor, PY_TOKEN_OP, ",")) array_push(&node->kids, parse_test(cursor));
        break;
    default:
        break;
    }
    node->end = previous_end(cursor);
    return node;
}

// Binary operators, from loosest to tightest.
static const char *const kBinaryLevels[][6] = {
    {"|"}, {"^"}, {"&"}, {"<<", ">>"}, {"+", "-"}, {"*", "/", "//", "%", "@"},
};

static PyNode *parse_and_test(PythonParseCursor *cursor);
static PyNode *parse_not_test(PythonParseCursor *cursor);
static PyNode *parse_comparison(PythonParseCursor *cursor);
static PyNode *parse_binary(PythonParseCursor *cursor, size_t level);
static PyNode *parse_factor(PythonParseCursor *cursor);
static PyNode *parse_power(PythonParseCursor *cursor);
static PyNode *parse_atom_trailers(PythonParseCursor *cursor);

static bool python_parse_enter_expression(PythonParseCursor *cursor) {
    if (cursor->depth + 1 < 150) {
        ++cursor->depth;
        return true;
    }
    if (!cursor->reported_deep) {
        cursor->reported_deep = true;
        const PythonParseToken *token = ahead(cursor, 0);
        if (cursor->errors) {
            report(cursor, token->start, token->end, "too-deep",
                           SV_LIT("Expression nests too deeply to analyze"));
        }
    }
    return false;
}

/** @brief Parses a test, optionally a walrus assignment (`n := f()`). */
static PyNode *parse_named_test(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    const PythonParseToken *next = ahead(cursor, 1);
    if (kind(cursor) == PY_TOKEN_NAME && next->kind == PY_TOKEN_OP && sv_eq_cstr(next->text, ":=")) {
        PyNode *target = make_node(PY_NODE_NAME, start);
        target->name = str_from(ahead(cursor, 0)->text);
        target->end = ahead(cursor, 0)->end;
        advance(cursor);
        advance(cursor);
        PyNode *node = make_node(PY_NODE_NAMED_EXPR, start);
        array_push(&node->targets, target);
        array_push(&node->kids, parse_test(cursor));
        node->end = previous_end(cursor);
        return node;
    }
    return parse_test(cursor);
}

/** @brief Parses a conditional expression, a lambda, or anything looser below them. */
static PyNode *parse_test(PythonParseCursor *cursor) {
    if (!python_parse_enter_expression(cursor)) {
        PyNode *bad = make_node(PY_NODE_PLACEHOLDER, ahead(cursor, 0)->start);
        parse_recover_line(cursor);
        return bad;
    }
    PyNode *node = NULL;
    if (at(cursor, PY_TOKEN_KEYWORD, "lambda")) {
        node = parse_lambda(cursor);
    } else if (at(cursor, PY_TOKEN_KEYWORD, "yield")) {
        node = parse_yield(cursor);
    } else {
        PyPos start = ahead(cursor, 0)->start;
        PyNode *value = parse_or_test(cursor);
        node = value;
        if (accept(cursor, PY_TOKEN_KEYWORD, "if")) {
            node = make_node(PY_NODE_IF_EXP, start);
            array_push(&node->kids, value);
            array_push(&node->kids, parse_or_test(cursor));
            if (expect(cursor, PY_TOKEN_KEYWORD, "else", "'else'")) array_push(&node->kids, parse_test(cursor));
            node->end = previous_end(cursor);
        }
    }
    --cursor->depth;
    return node;
}

/** @brief Parses `lambda params: body`. */
static PyNode *parse_lambda(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    advance(cursor);
    PyNode *node = make_node(PY_NODE_LAMBDA, start);
    while (!at(cursor, PY_TOKEN_OP, ":") && !at_line_end(cursor)) {
        PyNode *param = make_node(PY_NODE_PARAM, ahead(cursor, 0)->start);
        if (at(cursor, PY_TOKEN_OP, "/")) {
            param->str_value = str_from_cstr("/");  // end of positional-only parameters
            advance(cursor);
            param->end = previous_end(cursor);
            array_push(&node->params, param);
            if (!accept(cursor, PY_TOKEN_OP, ",")) break;
            continue;
        }
        if (at(cursor, PY_TOKEN_OP, "*") || at(cursor, PY_TOKEN_OP, "**")) {
            param->str_value = str_from(ahead(cursor, 0)->text);
            advance(cursor);
            if (kind(cursor) != PY_TOKEN_NAME) {
                // A bare `*` separating keyword-only parameters.
                param->end = previous_end(cursor);
                array_push(&node->params, param);
                if (!accept(cursor, PY_TOKEN_OP, ",")) break;
                continue;
            }
        }
        param->name_pos = ahead(cursor, 0)->start;
        param->name = expect_name(cursor);
        if (accept(cursor, PY_TOKEN_OP, "=")) array_push(&param->kids, parse_test(cursor));
        param->end = previous_end(cursor);
        array_push(&node->params, param);
        if (!accept(cursor, PY_TOKEN_OP, ",")) break;
    }
    if (expect(cursor, PY_TOKEN_OP, ":", "':'")) array_push(&node->kids, parse_test(cursor));
    node->end = previous_end(cursor);
    return node;
}

/** @brief Parses `yield`/`yield from`. */
static PyNode *parse_yield(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    advance(cursor);
    if (accept(cursor, PY_TOKEN_KEYWORD, "from")) {
        PyNode *node = make_node(PY_NODE_YIELD_FROM, start);
        array_push(&node->kids, parse_test(cursor));
        node->end = previous_end(cursor);
        return node;
    }
    PyNode *node = make_node(PY_NODE_YIELD, start);
    if (!at_line_end(cursor) && !at(cursor, PY_TOKEN_OP, ")") && !at(cursor, PY_TOKEN_OP, "]") &&
        !at(cursor, PY_TOKEN_OP, "}") && !at(cursor, PY_TOKEN_OP, ",")) {
        array_push(&node->kids, parse_test_list(cursor));
    }
    node->end = previous_end(cursor);
    return node;
}

/** @brief Parses `a or b`. */
static PyNode *parse_or_test(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    PyNode *left = parse_and_test(cursor);
    if (!at(cursor, PY_TOKEN_KEYWORD, "or")) return left;
    PyNode *node = make_node(PY_NODE_BOOL_OP, start);
    node->name = str_from_cstr("or");
    array_push(&node->kids, left);
    while (accept(cursor, PY_TOKEN_KEYWORD, "or")) array_push(&node->kids, parse_and_test(cursor));
    node->end = previous_end(cursor);
    return node;
}

/** @brief Parses `a and b`. */
static PyNode *parse_and_test(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    PyNode *left = parse_not_test(cursor);
    if (!at(cursor, PY_TOKEN_KEYWORD, "and")) return left;
    PyNode *node = make_node(PY_NODE_BOOL_OP, start);
    node->name = str_from_cstr("and");
    array_push(&node->kids, left);
    while (accept(cursor, PY_TOKEN_KEYWORD, "and")) array_push(&node->kids, parse_not_test(cursor));
    node->end = previous_end(cursor);
    return node;
}

/** @brief Parses `not a`. */
static PyNode *parse_not_test(PythonParseCursor *cursor) {
    if (!at(cursor, PY_TOKEN_KEYWORD, "not")) return parse_comparison(cursor);
    const PyPos start = ahead(cursor, 0)->start;
    advance(cursor);
    if (!python_parse_enter_expression(cursor)) return make_node(PY_NODE_PLACEHOLDER, start);
    PyNode *node = make_node(PY_NODE_UNARY_OP, start);
    node->name = str_from_cstr("not");
    array_push(&node->kids, parse_not_test(cursor));
    --cursor->depth;
    node->end = previous_end(cursor);
    return node;
}

/** @brief Parses a comparison chain (`a < b <= c`, `x is not None`, `k not in d`). */
static PyNode *parse_comparison(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    PyNode *left = parse_binary(cursor, 0);
    PyNode *node = NULL;
    while (true) {
        StrView op;
        StrView text = ahead(cursor, 0)->text;
        const PythonParseToken *next = ahead(cursor, 1);
        if (kind(cursor) == PY_TOKEN_OP &&
            (sv_eq_cstr(text, "<") || sv_eq_cstr(text, ">") || sv_eq_cstr(text, "==") ||
             sv_eq_cstr(text, ">=") || sv_eq_cstr(text, "<=") || sv_eq_cstr(text, "!="))) {
            op = text;
            advance(cursor);
        } else if (at(cursor, PY_TOKEN_KEYWORD, "in")) {
            op = SV_LIT("in");
            advance(cursor);
        } else if (at(cursor, PY_TOKEN_KEYWORD, "not") && next->kind == PY_TOKEN_KEYWORD && sv_eq_cstr(next->text, "in")) {
            op = SV_LIT("not in");
            advance(cursor);
            advance(cursor);
        } else if (at(cursor, PY_TOKEN_KEYWORD, "is")) {
            op = SV_LIT("is");
            advance(cursor);
            if (accept(cursor, PY_TOKEN_KEYWORD, "not")) op = SV_LIT("is not");
        } else {
            break;
        }
        if (!node) {
            node = make_node(PY_NODE_COMPARE, start);
            array_push(&node->kids, left);
        }
        if (node->name.len) str_push(&node->name, ' ');
        str_append(&node->name, op);
        array_push(&node->kids, parse_binary(cursor, 0));
    }
    if (!node) return left;
    node->end = previous_end(cursor);
    return node;
}

/** @brief Parses one precedence level of binary operators, climbing to tighter levels first. */
static PyNode *parse_binary(PythonParseCursor *cursor, size_t level) {
    if (level >= sizeof(kBinaryLevels) / sizeof(kBinaryLevels[0])) return parse_factor(cursor);
    if (!python_parse_enter_expression(cursor)) return make_node(PY_NODE_PLACEHOLDER, ahead(cursor, 0)->start);
    const PyPos start = ahead(cursor, 0)->start;
    PyNode *left = parse_binary(cursor, level + 1);
    while (kind(cursor) == PY_TOKEN_OP) {
        const char *const *ops = kBinaryLevels[level];
        size_t i = 0;
        while (ops[i] && !sv_eq_cstr(ahead(cursor, 0)->text, ops[i])) ++i;
        if (!ops[i]) break;
        const StrView op = ahead(cursor, 0)->text;
        advance(cursor);
        PyNode *node = make_node(PY_NODE_BIN_OP, start);
        node->name = str_from(op);
        array_push(&node->kids, left);
        array_push(&node->kids, parse_binary(cursor, level + 1));
        node->end = previous_end(cursor);
        left = node;
    }
    --cursor->depth;
    return left;
}

/** @brief Parses unary `+`/`-`/`~` and `await`. */
static PyNode *parse_factor(PythonParseCursor *cursor) {
    if (at(cursor, PY_TOKEN_OP, "+") || at(cursor, PY_TOKEN_OP, "-") || at(cursor, PY_TOKEN_OP, "~")) {
        const PyPos start = ahead(cursor, 0)->start;
        const StrView op = ahead(cursor, 0)->text;
        advance(cursor);
        if (!python_parse_enter_expression(cursor)) return make_node(PY_NODE_PLACEHOLDER, start);
        PyNode *node = make_node(PY_NODE_UNARY_OP, start);
        node->name = str_from(op);
        array_push(&node->kids, parse_factor(cursor));
        --cursor->depth;
        node->end = previous_end(cursor);
        return node;
    }
    if (at(cursor, PY_TOKEN_KEYWORD, "await")) {
        const PyPos start = ahead(cursor, 0)->start;
        advance(cursor);
        PyNode *node = make_node(PY_NODE_AWAIT, start);
        array_push(&node->kids, parse_factor(cursor));
        node->end = previous_end(cursor);
        return node;
    }
    return parse_power(cursor);
}

/** @brief Parses `a ** b`, which binds tighter than unary minus on its left and looser on its right. */
static PyNode *parse_power(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    PyNode *base = parse_atom_trailers(cursor);
    if (!at(cursor, PY_TOKEN_OP, "**")) return base;
    advance(cursor);
    PyNode *node = make_node(PY_NODE_BIN_OP, start);
    node->name = str_from_cstr("**");
    array_push(&node->kids, base);
    array_push(&node->kids, parse_factor(cursor));
    node->end = previous_end(cursor);
    return node;
}


static PyNode *parse_star_or_named(PythonParseCursor *cursor);

static bool async_for(const PythonParseCursor *cursor) {
    const PythonParseToken *next = ahead(cursor, 1);
    return at(cursor, PY_TOKEN_KEYWORD, "async") && next->kind == PY_TOKEN_KEYWORD &&
           sv_eq_cstr(next->text, "for");
}

static void parse_comprehension(PythonParseCursor *cursor, PyNode *owner) {
    do {
        bool is_async = async_for(cursor);
        if (is_async) advance(cursor);
        PyPos start = ahead(cursor, 0)->start;
        if (!accept(cursor, PY_TOKEN_KEYWORD, "for")) break;
        PyNode *clause = make_node(PY_NODE_COMPREHENSION, start);
        clause->is_async = is_async;
        array_push(&clause->targets, parse_target_list(cursor, "in"));
        expect(cursor, PY_TOKEN_KEYWORD, "in", "'in'");
        array_push(&clause->kids, parse_or_test(cursor));
        while (accept(cursor, PY_TOKEN_KEYWORD, "if")) {
            array_push(&clause->kids, parse_named_test(cursor));
        }
        clause->end = previous_end(cursor);
        array_push(&owner->kids, clause);
    } while (at(cursor, PY_TOKEN_KEYWORD, "for") || at(cursor, PY_TOKEN_KEYWORD, "async"));
}

static PyNode *parse_call(PythonParseCursor *cursor, PyNode *callee) {
    PyNode *call = make_node(PY_NODE_CALL, callee->start);
    array_push(&call->kids, callee);
    expect(cursor, PY_TOKEN_OP, "(", "'('");
    while (!at(cursor, PY_TOKEN_OP, ")") && kind(cursor) != PY_TOKEN_END) {
        const PythonParseToken *token = ahead(cursor, 0);
        const PythonParseToken *next = ahead(cursor, 1);
        if (token->kind == PY_TOKEN_NEWLINE || token->kind == PY_TOKEN_DEDENT) break;
        PyNode *arg;
        if (at(cursor, PY_TOKEN_OP, "*") || at(cursor, PY_TOKEN_OP, "**")) {
            arg = make_node(PY_NODE_STARRED, token->start);
            arg->name = str_from(token->text);
            advance(cursor);
            array_push(&arg->kids, parse_test(cursor));
            arg->end = previous_end(cursor);
        } else if (token->kind == PY_TOKEN_NAME && next->kind == PY_TOKEN_OP && sv_eq_cstr(next->text, "=")) {
            arg = make_node(PY_NODE_KEYWORD, token->start);
            arg->name = str_from(token->text);
            advance(cursor);
            advance(cursor);
            array_push(&arg->kids, parse_test(cursor));
            arg->end = previous_end(cursor);
        } else {
            arg = parse_named_test(cursor);
            if (at(cursor, PY_TOKEN_KEYWORD, "for") || async_for(cursor)) {
                PyNode *generator = make_node(PY_NODE_GENERATOR_EXP, arg->start);
                array_push(&generator->kids, arg);
                parse_comprehension(cursor, generator);
                generator->end = previous_end(cursor);
                arg = generator;
            }
        }
        array_push(&call->kids, arg);
        if (!accept(cursor, PY_TOKEN_OP, ",")) break;
    }
    expect(cursor, PY_TOKEN_OP, ")", "')'");
    call->end = previous_end(cursor);
    return call;
}

static PyNode *slice_item(PythonParseCursor *cursor) {
    PyPos start = ahead(cursor, 0)->start;
    PyNode *first = NULL;
    if (!at(cursor, PY_TOKEN_OP, ":")) {
        first = parse_star_or_named(cursor);
        if (!at(cursor, PY_TOKEN_OP, ":")) return first;
    }
    PyNode *slice = make_node(PY_NODE_SLICE, start);
    array_push(&slice->kids, first ? first : make_node(PY_NODE_PLACEHOLDER, start));
    while (accept(cursor, PY_TOKEN_OP, ":")) {
        PyNode *bound;
        if (at(cursor, PY_TOKEN_OP, "]") || at(cursor, PY_TOKEN_OP, ",") || at(cursor, PY_TOKEN_OP, ":")) {
            bound = make_node(PY_NODE_PLACEHOLDER, ahead(cursor, 0)->start);
        } else {
            bound = parse_test(cursor);
        }
        array_push(&slice->kids, bound);
    }
    slice->end = previous_end(cursor);
    return slice;
}

static PyNode *subscript_index(PythonParseCursor *cursor) {
    PyPos start = ahead(cursor, 0)->start;
    PyNodeArray items = {0};
    while (!at(cursor, PY_TOKEN_OP, "]") && kind(cursor) != PY_TOKEN_END && kind(cursor) != PY_TOKEN_NEWLINE) {
        array_push(&items, slice_item(cursor));
        if (!accept(cursor, PY_TOKEN_OP, ",")) break;
    }
    if (items.len == 1) {
        PyNode *only = items.items[0];
        array_free(&items);
        return only;
    }
    PyNode *tuple = make_node(PY_NODE_TUPLE, start);
    tuple->kids = items;
    tuple->end = previous_end(cursor);
    return tuple;
}

static PyNode *attribute(PythonParseCursor *cursor, PyNode *owner) {
    PyNode *node = make_node(PY_NODE_ATTRIBUTE, owner->start);
    array_push(&node->kids, owner);
    const PythonParseToken *token = ahead(cursor, 0);
    node->name_pos = token->start;
    if ((token->kind == PY_TOKEN_NAME || token->kind == PY_TOKEN_KEYWORD) && token->text.len) {
        node->name = str_from(token->text);
        advance(cursor);
    } else if (cursor->errors) {
        report(cursor, token->start, token->end, "expected-name",
                       SV_LIT("Expected an attribute name after '.'"));
    }
    node->end = previous_end(cursor);
    return node;
}

static PyNode *parse_atom(PythonParseCursor *cursor);
static PyNode *parse_string_run(PythonParseCursor *cursor);

static PyNode *parse_atom_trailers(PythonParseCursor *cursor) {
    if (!python_parse_enter_expression(cursor)) {
        return make_node(PY_NODE_PLACEHOLDER, ahead(cursor, 0)->start);
    }
    PyNode *node = parse_atom(cursor);
    while (true) {
        if (accept(cursor, PY_TOKEN_OP, ".")) {
            node = attribute(cursor, node);
        } else if (at(cursor, PY_TOKEN_OP, "(")) {
            node = parse_call(cursor, node);
        } else if (accept(cursor, PY_TOKEN_OP, "[")) {
            PyNode *subscript = make_node(PY_NODE_SUBSCRIPT, node->start);
            array_push(&subscript->kids, node);
            array_push(&subscript->kids, subscript_index(cursor));
            expect(cursor, PY_TOKEN_OP, "]", "']'");
            subscript->end = previous_end(cursor);
            node = subscript;
        } else {
            break;
        }
    }
    --cursor->depth;
    return node;
}

static PyNode *parse_parenthesized(PythonParseCursor *cursor);
static PyNode *parse_list_display(PythonParseCursor *cursor);
static PyNode *parse_brace_display(PythonParseCursor *cursor);

static void report_unexpected_atom(PythonParseCursor *cursor) {
    if (!cursor->errors) return;
    const PythonParseToken *token = ahead(cursor, 0);
    Str message = str_from_cstr("Unexpected ");
    describe_token(token, &message);
    str_append(&message, SV_LIT(" in expression"));
    report(cursor, token->start, token->end, "unexpected-token", str_view(&message));
    str_free(&message);
}

/** @brief Parses a function's parenthesized parameter list, annotations and defaults included. */
static void parse_params(PythonParseCursor *cursor, PyNodeArray *out) {
    expect(cursor, PY_TOKEN_OP, "(", "'('");
    while (!at(cursor, PY_TOKEN_OP, ")") && kind(cursor) != PY_TOKEN_END) {
        if (kind(cursor) == PY_TOKEN_NEWLINE || kind(cursor) == PY_TOKEN_DEDENT) break;
        const PyPos start = ahead(cursor, 0)->start;
        PyNode *param = make_node(PY_NODE_PARAM, start);
        if (at(cursor, PY_TOKEN_OP, "/")) {
            param->str_value = str_from_cstr("/");  // end of positional-only parameters
            advance(cursor);
            param->end = previous_end(cursor);
            array_push(out, param);
            if (!accept(cursor, PY_TOKEN_OP, ",")) break;
            continue;
        }
        if (at(cursor, PY_TOKEN_OP, "*") || at(cursor, PY_TOKEN_OP, "**")) {
            param->str_value = str_from(ahead(cursor, 0)->text);
            advance(cursor);
            if (kind(cursor) != PY_TOKEN_NAME) {
                // A bare `*` separating keyword-only parameters.
                param->end = previous_end(cursor);
                array_push(out, param);
                if (!accept(cursor, PY_TOKEN_OP, ",")) break;
                continue;
            }
        }
        param->name_pos = ahead(cursor, 0)->start;
        param->name = expect_name(cursor);
        if (accept(cursor, PY_TOKEN_OP, ":")) array_push(&param->kids, parse_test(cursor));
        if (accept(cursor, PY_TOKEN_OP, "=")) {
            if (!param->kids.len) array_push(&param->kids, make_node(PY_NODE_PLACEHOLDER, ahead(cursor, 0)->start));
            array_push(&param->kids, parse_test(cursor));
        }
        param->end = previous_end(cursor);
        array_push(out, param);
        if (!accept(cursor, PY_TOKEN_OP, ",")) break;
    }
    expect(cursor, PY_TOKEN_OP, ")", "')'");
}

// --- Atoms --------------------------------------------------------

/** @brief Parses a primary expression: a name, a literal, or a bracketed display/comprehension. */
static PyNode *parse_atom(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    if (kind(cursor) == PY_TOKEN_NAME) {
        PyNode *node = make_node(PY_NODE_NAME, start);
        node->name = str_from(ahead(cursor, 0)->text);
        node->name_pos = start;
        node->end = ahead(cursor, 0)->end;
        advance(cursor);
        return node;
    }
    if (kind(cursor) == PY_TOKEN_NUMBER) {
        PyNode *node = make_node(PY_NODE_NUMBER, start);
        node->name = str_from(ahead(cursor, 0)->text);
        node->end = ahead(cursor, 0)->end;
        advance(cursor);
        return node;
    }
    if (kind(cursor) == PY_TOKEN_STRING) return parse_string_run(cursor);
    if (at(cursor, PY_TOKEN_KEYWORD, "None") || at(cursor, PY_TOKEN_KEYWORD, "True") || at(cursor, PY_TOKEN_KEYWORD, "False")) {
        PyNode *node = make_node(PY_NODE_CONSTANT, start);
        node->name = str_from(ahead(cursor, 0)->text);
        node->end = ahead(cursor, 0)->end;
        advance(cursor);
        return node;
    }
    if (at(cursor, PY_TOKEN_OP, "...")) {
        PyNode *node = make_node(PY_NODE_CONSTANT, start);
        node->name = str_from_cstr("...");
        node->end = ahead(cursor, 0)->end;
        advance(cursor);
        return node;
    }
    if (at(cursor, PY_TOKEN_KEYWORD, "lambda")) return parse_lambda(cursor);
    if (at(cursor, PY_TOKEN_OP, "(")) return parse_parenthesized(cursor);
    if (at(cursor, PY_TOKEN_OP, "[")) return parse_list_display(cursor);
    if (at(cursor, PY_TOKEN_OP, "{")) return parse_brace_display(cursor);
    // Nothing here can start an expression. Consume it unless it is a
    // structural token the statement loops need to see, so the parser
    // always makes progress.
    report_unexpected_atom(cursor);
    PyNode *bad = make_node(PY_NODE_PLACEHOLDER, start);
    if (kind(cursor) != PY_TOKEN_NEWLINE && kind(cursor) != PY_TOKEN_DEDENT && kind(cursor) != PY_TOKEN_END) {
        advance(cursor);
    }
    bad->end = previous_end(cursor);
    return bad;
}

/** @brief Parses `(...)`: an empty tuple, a parenthesized expression, a tuple, a generator or a yield. */
static PyNode *parse_parenthesized(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    advance(cursor);
    if (at(cursor, PY_TOKEN_OP, ")")) {
        PyNode *tup = make_node(PY_NODE_TUPLE, start);
        advance(cursor);
        tup->end = previous_end(cursor);
        return tup;
    }
    if (at(cursor, PY_TOKEN_KEYWORD, "yield")) {
        PyNode *y = parse_yield(cursor);
        expect(cursor, PY_TOKEN_OP, ")", "')'");
        return y;
    }
    PyNode *first = parse_star_or_named(cursor);
    if (at(cursor, PY_TOKEN_KEYWORD, "for") || async_for(cursor)) {
        PyNode *gen = make_node(PY_NODE_GENERATOR_EXP, start);
        array_push(&gen->kids, first);
        parse_comprehension(cursor, gen);
        expect(cursor, PY_TOKEN_OP, ")", "')'");
        gen->end = previous_end(cursor);
        return gen;
    }
    if (at(cursor, PY_TOKEN_OP, ",")) {
        PyNode *tup = make_node(PY_NODE_TUPLE, start);
        array_push(&tup->kids, first);
        while (accept(cursor, PY_TOKEN_OP, ",")) {
            if (at(cursor, PY_TOKEN_OP, ")")) break;
            array_push(&tup->kids, parse_star_or_named(cursor));
        }
        expect(cursor, PY_TOKEN_OP, ")", "')'");
        tup->end = previous_end(cursor);
        return tup;
    }
    expect(cursor, PY_TOKEN_OP, ")", "')'");
    // A parenthesized expression keeps the parentheses' span, so
    // hover and selection ranges cover what the reader sees.
    first->start = start;
    first->end = previous_end(cursor);
    return first;
}

/** @brief Parses `[...]`: a list display or a list comprehension. */
static PyNode *parse_list_display(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    advance(cursor);
    if (accept(cursor, PY_TOKEN_OP, "]")) {
        PyNode *empty = make_node(PY_NODE_LIST, start);
        empty->end = previous_end(cursor);
        return empty;
    }
    PyNode *first = parse_star_or_named(cursor);
    if (at(cursor, PY_TOKEN_KEYWORD, "for") || async_for(cursor)) {
        PyNode *comp = make_node(PY_NODE_LIST_COMP, start);
        array_push(&comp->kids, first);
        parse_comprehension(cursor, comp);
        expect(cursor, PY_TOKEN_OP, "]", "']'");
        comp->end = previous_end(cursor);
        return comp;
    }
    PyNode *node = make_node(PY_NODE_LIST, start);
    array_push(&node->kids, first);
    while (accept(cursor, PY_TOKEN_OP, ",")) {
        if (at(cursor, PY_TOKEN_OP, "]")) break;
        array_push(&node->kids, parse_star_or_named(cursor));
    }
    expect(cursor, PY_TOKEN_OP, "]", "']'");
    node->end = previous_end(cursor);
    return node;
}

/** @brief Parses `{...}`: a dict or set display, or either one's comprehension. */
static PyNode *parse_brace_display(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    advance(cursor);
    if (at(cursor, PY_TOKEN_OP, "}")) {
        PyNode *node = make_node(PY_NODE_DICT, start);
        advance(cursor);
        node->end = previous_end(cursor);
        return node;
    }
    // `{**a, **b}` is a dict merge; `{*a, *b}` is a set union.
    if (at(cursor, PY_TOKEN_OP, "**")) {
        PyNode *node = make_node(PY_NODE_DICT, start);
        while (true) {
            if (accept(cursor, PY_TOKEN_OP, "**")) {
                array_push(&node->kids, make_node(PY_NODE_PLACEHOLDER, ahead(cursor, 0)->start));
                array_push(&node->kids, parse_or_test(cursor));
            } else {
                array_push(&node->kids, parse_test(cursor));
                expect(cursor, PY_TOKEN_OP, ":", "':'");
                array_push(&node->kids, parse_test(cursor));
            }
            if (!accept(cursor, PY_TOKEN_OP, ",")) break;
            if (at(cursor, PY_TOKEN_OP, "}")) break;
        }
        expect(cursor, PY_TOKEN_OP, "}", "'}'");
        node->end = previous_end(cursor);
        return node;
    }
    PyNode *first = parse_star_or_named(cursor);
    if (at(cursor, PY_TOKEN_OP, ":")) {
        advance(cursor);
        PyNode *value = parse_test(cursor);
        if (at(cursor, PY_TOKEN_KEYWORD, "for") || async_for(cursor)) {
            PyNode *comp = make_node(PY_NODE_DICT_COMP, start);
            array_push(&comp->kids, first);
            array_push(&comp->kids, value);
            parse_comprehension(cursor, comp);
            expect(cursor, PY_TOKEN_OP, "}", "'}'");
            comp->end = previous_end(cursor);
            return comp;
        }
        PyNode *node = make_node(PY_NODE_DICT, start);
        array_push(&node->kids, first);
        array_push(&node->kids, value);
        while (accept(cursor, PY_TOKEN_OP, ",")) {
            if (at(cursor, PY_TOKEN_OP, "}")) break;
            if (accept(cursor, PY_TOKEN_OP, "**")) {
                array_push(&node->kids, make_node(PY_NODE_PLACEHOLDER, ahead(cursor, 0)->start));
                array_push(&node->kids, parse_or_test(cursor));
                continue;
            }
            array_push(&node->kids, parse_test(cursor));
            expect(cursor, PY_TOKEN_OP, ":", "':'");
            array_push(&node->kids, parse_test(cursor));
        }
        expect(cursor, PY_TOKEN_OP, "}", "'}'");
        node->end = previous_end(cursor);
        return node;
    }
    if (at(cursor, PY_TOKEN_KEYWORD, "for") || async_for(cursor)) {
        PyNode *comp = make_node(PY_NODE_SET_COMP, start);
        array_push(&comp->kids, first);
        parse_comprehension(cursor, comp);
        expect(cursor, PY_TOKEN_OP, "}", "'}'");
        comp->end = previous_end(cursor);
        return comp;
    }
    PyNode *node = make_node(PY_NODE_SET, start);
    array_push(&node->kids, first);
    while (accept(cursor, PY_TOKEN_OP, ",")) {
        if (at(cursor, PY_TOKEN_OP, "}")) break;
        array_push(&node->kids, parse_star_or_named(cursor));
    }
    expect(cursor, PY_TOKEN_OP, "}", "'}'");
    node->end = previous_end(cursor);
    return node;
}


static PyNode *parse_target(PythonParseCursor *cursor) {
    PyPos start = ahead(cursor, 0)->start;
    if (!accept(cursor, PY_TOKEN_OP, "*")) return parse_atom_trailers(cursor);
    PyNode *node = make_node(PY_NODE_STARRED, start);
    node->name = str_from_cstr("*");
    array_push(&node->kids, parse_target(cursor));
    node->end = previous_end(cursor);
    return node;
}

static PyNode *parse_target_list(PythonParseCursor *cursor, const char *stop) {
    PyPos start = ahead(cursor, 0)->start;
    PyNodeArray items = {0};
    while (!at(cursor, PY_TOKEN_KEYWORD, stop)) {
        array_push(&items, parse_target(cursor));
        if (!accept(cursor, PY_TOKEN_OP, ",")) break;
        if (at(cursor, PY_TOKEN_KEYWORD, stop) || at_line_end(cursor) || at(cursor, PY_TOKEN_OP, ":")) break;
    }
    if (items.len == 1) {
        PyNode *only = items.items[0];
        array_free(&items);
        return only;
    }
    PyNode *tuple = make_node(PY_NODE_TUPLE, start);
    tuple->kids = items;
    tuple->end = previous_end(cursor);
    return tuple;
}

static PyNode *parse_star_or_named(PythonParseCursor *cursor) {
    if (!at(cursor, PY_TOKEN_OP, "*") && !at(cursor, PY_TOKEN_OP, "**")) {
        return parse_named_test(cursor);
    }
    const PythonParseToken *token = ahead(cursor, 0);
    advance(cursor);
    PyNode *node = make_node(PY_NODE_STARRED, token->start);
    node->name = str_from(token->text);
    array_push(&node->kids, parse_test(cursor));
    node->end = previous_end(cursor);
    return node;
}

static PyNode *parse_test_list(PythonParseCursor *cursor) {
    PyPos start = ahead(cursor, 0)->start;
    PyNode *first = parse_star_or_named(cursor);
    if (!at(cursor, PY_TOKEN_OP, ",")) return first;
    PyNode *tuple = make_node(PY_NODE_TUPLE, start);
    array_push(&tuple->kids, first);
    while (accept(cursor, PY_TOKEN_OP, ",")) {
        if (at_line_end(cursor) || at(cursor, PY_TOKEN_OP, "=") || at(cursor, PY_TOKEN_OP, ")") ||
            at(cursor, PY_TOKEN_OP, "]") || at(cursor, PY_TOKEN_OP, "}") || at(cursor, PY_TOKEN_OP, ":")) break;
        array_push(&tuple->kids, parse_star_or_named(cursor));
    }
    tuple->end = previous_end(cursor);
    return tuple;
}

static PyNode *assignment_value(PythonParseCursor *cursor) {
    if (at(cursor, PY_TOKEN_KEYWORD, "yield")) return parse_yield(cursor);
    return parse_test_list(cursor);
}

static PyNode *parse_expr_statement(PythonParseCursor *cursor) {
    PyPos start = ahead(cursor, 0)->start;
    PyNode *first = parse_test_list(cursor);
    PyNode *node;
    if (accept(cursor, PY_TOKEN_OP, ":")) {
        node = make_node(PY_NODE_ANN_ASSIGN, start);
        array_push(&node->targets, first);
        array_push(&node->kids, parse_test(cursor));
        if (accept(cursor, PY_TOKEN_OP, "=")) array_push(&node->kids, parse_test_list(cursor));
    } else if (accept(cursor, PY_TOKEN_OP, "=")) {
        node = make_node(PY_NODE_ASSIGN, start);
        array_push(&node->targets, first);
        PyNode *value = assignment_value(cursor);
        while (accept(cursor, PY_TOKEN_OP, "=")) {
            array_push(&node->targets, value);
            value = assignment_value(cursor);
        }
        array_push(&node->kids, value);
    } else {
        static const char *const augmented[] = {
            "+=", "-=", "*=", "/=", "//=", "%=", "@=", "&=", "|=", "^=", ">>=", "<<=", "**=",
        };
        for (size_t i = 0; i < sizeof(augmented) / sizeof(augmented[0]); ++i) {
            const char *op = augmented[i];
            if (!accept(cursor, PY_TOKEN_OP, op)) continue;
            node = make_node(PY_NODE_AUG_ASSIGN, start);
            node->name = str_from_cstr(op);
            array_push(&node->targets, first);
            array_push(&node->kids, assignment_value(cursor));
            node->end = previous_end(cursor);
            return node;
        }
        node = make_node(PY_NODE_EXPR_STMT, start);
        array_push(&node->kids, first);
    }
    node->end = previous_end(cursor);
    return node;
}

static void free_nodes(PyNodeArray *nodes) {
    for (size_t i = 0; i < nodes->len; ++i) python_node_free(nodes->items[i]);
    array_free(nodes);
}

static void report_at_token(PythonParseCursor *cursor, const char *code, StrView message) {
    if (!cursor->errors) return;
    const PythonParseToken *token = ahead(cursor, 0);
    report(cursor, token->start, token->end, code, message);
}

static void expect_newline(PythonParseCursor *cursor) {
    PythonTokenKind token = kind(cursor);
    if (token == PY_TOKEN_NEWLINE) {
        advance(cursor);
        return;
    }
    if (token == PY_TOKEN_END || token == PY_TOKEN_DEDENT) return;
    if (cursor->errors) {
        Str message = str_from_cstr("Unexpected ");
        describe_token(ahead(cursor, 0), &message);
        str_append(&message, SV_LIT(" after end of statement"));
        report_at_token(cursor, "unexpected-token", str_view(&message));
        str_free(&message);
    }
    parse_recover_line(cursor);
}

static void finish_compound(PyNode *n);
static void parse_suite(PythonParseCursor *cursor, PyNodeArray *body);
static void parse_statement_into(PythonParseCursor *cursor, PyNodeArray *out);
static void parse_decorated(PythonParseCursor *cursor, PyNodeArray *out);
static PyNode *parse_if(PythonParseCursor *cursor);
static PyNode *parse_while(PythonParseCursor *cursor);
static PyNode *parse_for(PythonParseCursor *cursor, bool is_async);
static PyNode *parse_try(PythonParseCursor *cursor);
static PyNode *parse_with(PythonParseCursor *cursor, bool is_async);
static bool looks_like_parenthesized_with_items(PythonParseCursor *cursor);
static PyNode *parse_with_item(PythonParseCursor *cursor);
static PyNode *parse_function_def(PythonParseCursor *cursor, bool is_async);
static PyNode *parse_class_def(PythonParseCursor *cursor);
static void skip_type_params(PythonParseCursor *cursor);
static bool is_match_statement(PythonParseCursor *cursor);
static PyNode *parse_match(PythonParseCursor *cursor);
static void parse_pattern(PythonParseCursor *cursor, PyNode *case_node);
static void collect_pattern_captures(PythonParseCursor *cursor, PyNode *pat, PyNode *case_node);
static bool is_type_alias_statement(PythonParseCursor *cursor);
static PyNode *parse_type_alias(PythonParseCursor *cursor);
static void parse_simple_line_into(PythonParseCursor *cursor, PyNodeArray *out);

/** @brief Sets a compound statement's end to the last line of its own suites. */
static void finish_compound(PyNode *n) {
    // Deliberately ignores the node's current end, which the caller
    // set from the last consumed token -- and the last token of a
    // block is its DEDENT, which the tokenizer emits at the start of
    // the *next* statement's line. A `class` whose range reached onto
    // the following line would fold and outline one line too far.
    bool any = false;
    PyPos end = n->start;
    const PyNodeArray *groups[] = {&n->body, &n->orelse, &n->finalbody, &n->handlers};
    for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); ++i) {
        const PyNodeArray *group = groups[i];
        if (!group->len) continue;
        PyPos last = group->items[group->len - 1]->end;
        if (!any || last.line > end.line || (last.line == end.line && last.col > end.col)) end = last;
        any = true;
    }
    if (any) n->end = end;
}

/** @brief Parses `: <suite>`, either an indented block or the statements after the colon on one line. */
static void parse_suite(PythonParseCursor *cursor, PyNodeArray *body) {
    if (!expect(cursor, PY_TOKEN_OP, ":", "':'")) {
        parse_recover_statement(cursor);
        return;
    }
    if (kind(cursor) == PY_TOKEN_NEWLINE) {
        advance(cursor);
        parse_skip_newlines(cursor);
        if (kind(cursor) != PY_TOKEN_INDENT) {
            report_at_token(cursor, "expected-block", SV_LIT("Expected an indented block"));
            return;
        }
        advance(cursor);
        while (kind(cursor) != PY_TOKEN_END && kind(cursor) != PY_TOKEN_DEDENT) {
            if (kind(cursor) == PY_TOKEN_NEWLINE) {
                advance(cursor);
                continue;
            }
            if (kind(cursor) == PY_TOKEN_INDENT) {
                report_at_token(cursor, "unexpected-indent", SV_LIT("Unexpected indentation"));
                parse_skip_block(cursor);
                continue;
            }
            const size_t before = cursor->index;
            parse_statement_into(cursor, body);
            if (cursor->index == before) advance(cursor);  // never spin on a token nothing consumes
        }
        if (kind(cursor) == PY_TOKEN_DEDENT) advance(cursor);
        return;
    }
    // `if x: return 1` -- simple statements, on this line only.
    parse_simple_line_into(cursor, body);
}

// --- Statements ---------------------------------------------------

/** @brief Parses one statement (or one `;`-joined line of them) and appends it to `out`. */
static void parse_statement_into(PythonParseCursor *cursor, PyNodeArray *out) {
    const size_t before = cursor->index;
    if (at(cursor, PY_TOKEN_OP, "@")) {
        parse_decorated(cursor, out);
    } else if (at(cursor, PY_TOKEN_KEYWORD, "if")) {
        array_push(out, parse_if(cursor));
    } else if (at(cursor, PY_TOKEN_KEYWORD, "while")) {
        array_push(out, parse_while(cursor));
    } else if (at(cursor, PY_TOKEN_KEYWORD, "for")) {
        array_push(out, parse_for(cursor, false));
    } else if (at(cursor, PY_TOKEN_KEYWORD, "try")) {
        array_push(out, parse_try(cursor));
    } else if (at(cursor, PY_TOKEN_KEYWORD, "with")) {
        array_push(out, parse_with(cursor, false));
    } else if (at(cursor, PY_TOKEN_KEYWORD, "def")) {
        array_push(out, parse_function_def(cursor, false));
    } else if (at(cursor, PY_TOKEN_KEYWORD, "class")) {
        array_push(out, parse_class_def(cursor));
    } else if (at(cursor, PY_TOKEN_KEYWORD, "async")) {
        const PyPos start = ahead(cursor, 0)->start;
        advance(cursor);
        if (at(cursor, PY_TOKEN_KEYWORD, "def")) {
            PyNode *fn = parse_function_def(cursor, true);
            fn->start = start;
            array_push(out, fn);
        } else if (at(cursor, PY_TOKEN_KEYWORD, "for")) {
            PyNode *fr = parse_for(cursor, true);
            fr->start = start;
            array_push(out, fr);
        } else if (at(cursor, PY_TOKEN_KEYWORD, "with")) {
            PyNode *wi = parse_with(cursor, true);
            wi->start = start;
            array_push(out, wi);
        } else {
            report_at_token(cursor, "bad-async", SV_LIT("'async' must be followed by 'def', 'for' or 'with'"));
            parse_recover_statement(cursor);
        }
    } else if (is_match_statement(cursor)) {
        array_push(out, parse_match(cursor));
    } else if (is_type_alias_statement(cursor)) {
        array_push(out, parse_type_alias(cursor));
    } else {
        parse_simple_line_into(cursor, out);
    }
    if (cursor->index == before) advance(cursor);
}

/** @brief Parses a `@decorator` run followed by the `def`/`class` it decorates. */
static void parse_decorated(PythonParseCursor *cursor, PyNodeArray *out) {
    PyNodeArray decorators = {0};
    while (at(cursor, PY_TOKEN_OP, "@")) {
        const PyPos start = ahead(cursor, 0)->start;
        advance(cursor);
        PyNode *expr = parse_named_test(cursor);
        expr->start = start;
        array_push(&decorators, expr);
        expect_newline(cursor);
        parse_skip_newlines(cursor);
    }
    bool is_async = false;
    if (at(cursor, PY_TOKEN_KEYWORD, "async") && ahead(cursor, 1)->kind == PY_TOKEN_KEYWORD && sv_eq_cstr(ahead(cursor, 1)->text, "def")) {
        is_async = true;
        advance(cursor);
    }
    PyNode *target;
    if (at(cursor, PY_TOKEN_KEYWORD, "def")) {
        target = parse_function_def(cursor, is_async);
    } else if (at(cursor, PY_TOKEN_KEYWORD, "class")) {
        target = parse_class_def(cursor);
    } else {
        report_at_token(cursor, "bad-decorator", SV_LIT("Expected a 'def' or 'class' after a decorator"));
        free_nodes(&decorators);
        parse_recover_statement(cursor);
        return;
    }
    if (decorators.len) target->start = decorators.items[0]->start;
    target->decorators = decorators;
    array_push(out, target);
}

/** @brief Parses `if`/`elif`/`else`, each `elif` becoming a nested If in the previous `orelse`. */
static PyNode *parse_if(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    advance(cursor);  // 'if' / 'elif'
    PyNode *node = make_node(PY_NODE_IF, start);
    array_push(&node->kids, parse_named_test(cursor));
    parse_suite(cursor, &node->body);
    parse_skip_newlines(cursor);
    if (at(cursor, PY_TOKEN_KEYWORD, "elif")) {
        array_push(&node->orelse, parse_if(cursor));
    } else if (at(cursor, PY_TOKEN_KEYWORD, "else")) {
        advance(cursor);
        parse_suite(cursor, &node->orelse);
    }
    node->end = previous_end(cursor);
    finish_compound(node);
    return node;
}

/** @brief Parses `while ...:` with its optional `else`. */
static PyNode *parse_while(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    advance(cursor);
    PyNode *node = make_node(PY_NODE_WHILE, start);
    array_push(&node->kids, parse_named_test(cursor));
    parse_suite(cursor, &node->body);
    parse_skip_newlines(cursor);
    if (at(cursor, PY_TOKEN_KEYWORD, "else")) {
        advance(cursor);
        parse_suite(cursor, &node->orelse);
    }
    node->end = previous_end(cursor);
    finish_compound(node);
    return node;
}

/** @brief Parses `for targets in iterable:` with its optional `else`. */
static PyNode *parse_for(PythonParseCursor *cursor, bool is_async) {
    const PyPos start = ahead(cursor, 0)->start;
    advance(cursor);
    PyNode *node = make_node(PY_NODE_FOR, start);
    node->is_async = is_async;
    PyNode *targets = parse_target_list(cursor, "in");
    array_push(&node->targets, targets);
    expect(cursor, PY_TOKEN_KEYWORD, "in", "'in'");
    array_push(&node->kids, parse_test_list(cursor));
    parse_suite(cursor, &node->body);
    parse_skip_newlines(cursor);
    if (at(cursor, PY_TOKEN_KEYWORD, "else")) {
        advance(cursor);
        parse_suite(cursor, &node->orelse);
    }
    node->end = previous_end(cursor);
    finish_compound(node);
    return node;
}

/** @brief Parses `try`/`except`/`except*`/`else`/`finally`. */
static PyNode *parse_try(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    advance(cursor);
    PyNode *node = make_node(PY_NODE_TRY, start);
    parse_suite(cursor, &node->body);
    parse_skip_newlines(cursor);
    bool saw_bare = false;
    while (at(cursor, PY_TOKEN_KEYWORD, "except")) {
        const PyPos hstart = ahead(cursor, 0)->start;
        advance(cursor);
        PyNode *handler = make_node(PY_NODE_EXCEPT_HANDLER, hstart);
        handler->is_async = accept(cursor, PY_TOKEN_OP, "*");  // `except*` (exception groups)
        if (!at(cursor, PY_TOKEN_OP, ":")) {
            if (saw_bare) {
                report_at_token(cursor, "except-after-bare", SV_LIT("A bare 'except:' must be the last except clause"));
            }
            array_push(&handler->kids, parse_test(cursor));
            if (at(cursor, PY_TOKEN_OP, ",")) {
                // Python 3.14 (PEP 758) allows an unparenthesized
                // list of exception types here, which is spelled
                // exactly like Python 2's `except ValueError, err:`.
                // They are told apart by what the last item looks
                // like: one bare lowercase name is a Python 2
                // capture, anything else (a second class, a dotted
                // name, a capitalized one) is a type list.
                PyNodeArray extra = {0};
                while (accept(cursor, PY_TOKEN_OP, ",")) {
                    if (at(cursor, PY_TOKEN_OP, ":") || at_line_end(cursor)) break;
                    array_push(&extra, parse_test(cursor));
                }
                if (extra.len == 1 && extra.items[0]->kind == PY_NODE_NAME && extra.items[0]->name.len &&
                    islower((unsigned char)extra.items[0]->name.ptr[0]) != 0) {
                    PyNode *capture = extra.items[0];
                    if (cursor->errors) {
                        Str message = str_from_cstr("Python 2 except syntax; use 'except ");
                        str_append(&message, str_view(&handler->kids.items[0]->name));
                        str_append(&message, SV_LIT(" as "));
                        str_append(&message, str_view(&capture->name));
                        str_append(&message, SV_LIT(":'"));
                        report(cursor, capture->start, capture->end, "python2-except", str_view(&message));
                        str_free(&message);
                    }
                    handler->name = str_from(str_view(&capture->name));
                    handler->str_value = str_from(str_view(&capture->name));
                    free_nodes(&extra);
                } else {
                    for (size_t i = 0; i < extra.len; ++i) array_push(&handler->kids, extra.items[i]);
                    array_free(&extra);
                }
            }
            if (accept(cursor, PY_TOKEN_KEYWORD, "as")) {
                str_free(&handler->name);
                str_free(&handler->str_value);
                handler->name = expect_name(cursor);
                handler->str_value = str_from(str_view(&handler->name));
            }
        } else {
            saw_bare = true;
        }
        parse_suite(cursor, &handler->body);
        handler->end = previous_end(cursor);
        finish_compound(handler);
        array_push(&node->handlers, handler);
        parse_skip_newlines(cursor);
    }
    if (at(cursor, PY_TOKEN_KEYWORD, "else")) {
        advance(cursor);
        parse_suite(cursor, &node->orelse);
        parse_skip_newlines(cursor);
    }
    if (at(cursor, PY_TOKEN_KEYWORD, "finally")) {
        advance(cursor);
        parse_suite(cursor, &node->finalbody);
    }
    if (!node->handlers.len && !node->finalbody.len) {
        report_at_token(cursor, "try-without-except", SV_LIT("'try' needs an 'except' or a 'finally' clause"));
    }
    node->end = previous_end(cursor);
    finish_compound(node);
    return node;
}

/** @brief Parses `with a as b, c:` (parenthesized item lists included). */
static PyNode *parse_with(PythonParseCursor *cursor, bool is_async) {
    const PyPos start = ahead(cursor, 0)->start;
    advance(cursor);
    PyNode *node = make_node(PY_NODE_WITH, start);
    node->is_async = is_async;
    // PEP 617 allows the whole item list to be parenthesized, and
    // that is spelled like a parenthesized expression until an `as`
    // or a trailing comma turns up inside it -- so the shape is
    // decided by a lookahead rather than by backtracking.
    if (at(cursor, PY_TOKEN_OP, "(") && looks_like_parenthesized_with_items(cursor)) {
        advance(cursor);
        while (!at(cursor, PY_TOKEN_OP, ")") && kind(cursor) != PY_TOKEN_END && kind(cursor) != PY_TOKEN_NEWLINE) {
            array_push(&node->kids, parse_with_item(cursor));
            if (!accept(cursor, PY_TOKEN_OP, ",")) break;
        }
        expect(cursor, PY_TOKEN_OP, ")", "')'");
    } else {
        do {
            array_push(&node->kids, parse_with_item(cursor));
        } while (accept(cursor, PY_TOKEN_OP, ","));
    }
    parse_suite(cursor, &node->body);
    node->end = previous_end(cursor);
    finish_compound(node);
    return node;
}

/** @brief Reports whether the `(` at the cursor opens a with-item list rather than one expression. */
static bool looks_like_parenthesized_with_items(PythonParseCursor *cursor) {
    int level = 0;
    for (size_t k = 0; cursor->index + k < cursor->count; k++) {
        const PythonParseToken *t = &cursor->tokens[cursor->index + k];
        if (t->kind == PY_TOKEN_NEWLINE || t->kind == PY_TOKEN_END) return false;
        if (t->kind == PY_TOKEN_KEYWORD && sv_eq_cstr(t->text, "as") && level == 1) return true;
        if (t->kind != PY_TOKEN_OP) continue;
        if (sv_eq_cstr(t->text, "(") || sv_eq_cstr(t->text, "[") || sv_eq_cstr(t->text, "{")) {
            level++;
        } else if (sv_eq_cstr(t->text, ")") || sv_eq_cstr(t->text, "]") || sv_eq_cstr(t->text, "}")) {
            level--;
            if (level == 0) {
                // `with (a, b,):` -- a trailing comma is only legal
                // in an item list, never in a tuple this position
                // would accept.
                const PythonParseToken *prev = &cursor->tokens[cursor->index + k - 1];
                return prev->kind == PY_TOKEN_OP && sv_eq_cstr(prev->text, ",");
            }
        }
    }
    return false;
}

/** @brief Parses one `expr [as target]` context-manager item. */
static PyNode *parse_with_item(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    PyNode *item = make_node(PY_NODE_WITH_ITEM, start);
    array_push(&item->kids, parse_test(cursor));
    if (accept(cursor, PY_TOKEN_KEYWORD, "as")) array_push(&item->targets, parse_target(cursor));
    item->end = previous_end(cursor);
    return item;
}

/** @brief Parses `def name(params) -> ann:`. */
static PyNode *parse_function_def(PythonParseCursor *cursor, bool is_async) {
    const PyPos start = ahead(cursor, 0)->start;
    advance(cursor);  // 'def'
    PyNode *node = make_node(PY_NODE_FUNCTION_DEF, start);
    node->is_async = is_async;
    node->name_pos = ahead(cursor, 0)->start;
    node->name = expect_name(cursor);
    node->end = previous_end(cursor);
    finish_compound(node);
    skip_type_params(cursor);
    if (at(cursor, PY_TOKEN_OP, "(")) {
        parse_params(cursor, &node->params);
    } else {
        report_at_token(cursor, "expected-token", SV_LIT("Expected '(' after the function name"));
    }
    if (accept(cursor, PY_TOKEN_OP, "->")) array_push(&node->kids, parse_test(cursor));
    parse_suite(cursor, &node->body);
    node->end = previous_end(cursor);
    finish_compound(node);
    return node;
}

/** @brief Parses `class Name(bases):`. */
static PyNode *parse_class_def(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    advance(cursor);
    PyNode *node = make_node(PY_NODE_CLASS_DEF, start);
    node->name_pos = ahead(cursor, 0)->start;
    node->name = expect_name(cursor);
    node->end = previous_end(cursor);
    finish_compound(node);
    skip_type_params(cursor);
    if (at(cursor, PY_TOKEN_OP, "(")) {
        PyNode *call = parse_call(cursor, make_node(PY_NODE_PLACEHOLDER, ahead(cursor, 0)->start));
        // kids[0] is the placeholder callee; the rest are the bases
        // and keyword arguments (`metaclass=`).
        for (size_t k = 1; k < call->kids.len; ++k) {
            array_push(&node->kids, call->kids.items[k]);
            call->kids.items[k] = NULL;
        }
        python_node_free(call);
    }
    parse_suite(cursor, &node->body);
    node->end = previous_end(cursor);
    finish_compound(node);
    return node;
}

/** @brief Skips a PEP 695 bracketed type-parameter list, which binds names this server does not track. */
static void skip_type_params(PythonParseCursor *cursor) {
    if (!at(cursor, PY_TOKEN_OP, "[")) return;
    int level = 0;
    do {
        if (at(cursor, PY_TOKEN_OP, "[")) level++;
        if (at(cursor, PY_TOKEN_OP, "]")) level--;
        advance(cursor);
    } while (kind(cursor) != PY_TOKEN_END && level > 0);
}

/** @brief Reports whether the current token starts a `match` statement rather than using `match` as a name. */
static bool is_match_statement(PythonParseCursor *cursor) {
    if (!at(cursor, PY_TOKEN_NAME, "match")) return false;
    // The subject expression can be anything, so the test is
    // structural: scan this logical line for a ':' at bracket depth 0
    // ending it. `match = 1` and `match(x)` both fail that test.
    if (ahead(cursor, 1)->kind == PY_TOKEN_OP &&
        (sv_eq_cstr(ahead(cursor, 1)->text, "=") || sv_eq_cstr(ahead(cursor, 1)->text, ".") || sv_eq_cstr(ahead(cursor, 1)->text, ",") || sv_eq_cstr(ahead(cursor, 1)->text, ")") ||
         sv_eq_cstr(ahead(cursor, 1)->text, "]") || sv_eq_cstr(ahead(cursor, 1)->text, ":"))) {
        return false;
    }
    int level = 0;
    for (size_t k = 1; cursor->index + k < cursor->count; k++) {
        const PythonParseToken *t = &cursor->tokens[cursor->index + k];
        if (t->kind == PY_TOKEN_NEWLINE || t->kind == PY_TOKEN_END) return false;
        if (t->kind != PY_TOKEN_OP) continue;
        if (sv_eq_cstr(t->text, "(") || sv_eq_cstr(t->text, "[") || sv_eq_cstr(t->text, "{")) level++;
        if (sv_eq_cstr(t->text, ")") || sv_eq_cstr(t->text, "]") || sv_eq_cstr(t->text, "}")) level--;
        if (sv_eq_cstr(t->text, "=") && level == 0) return false;
        if (sv_eq_cstr(t->text, ":") && level == 0) {
            return ahead(cursor, k + 1)->kind == PY_TOKEN_NEWLINE;
        }
    }
    return false;
}

/** @brief Parses `match subject:` and its `case` clauses. */
static PyNode *parse_match(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    advance(cursor);  // 'match'
    PyNode *node = make_node(PY_NODE_MATCH, start);
    array_push(&node->kids, parse_test_list(cursor));
    if (!expect(cursor, PY_TOKEN_OP, ":", "':'")) {
        parse_recover_statement(cursor);
        node->end = previous_end(cursor);
        finish_compound(node);
        return node;
    }
    expect_newline(cursor);
    parse_skip_newlines(cursor);
    if (kind(cursor) != PY_TOKEN_INDENT) {
        report_at_token(cursor, "expected-block", SV_LIT("Expected an indented block of 'case' clauses"));
        node->end = previous_end(cursor);
        finish_compound(node);
        return node;
    }
    advance(cursor);
    while (kind(cursor) != PY_TOKEN_END && kind(cursor) != PY_TOKEN_DEDENT) {
        if (kind(cursor) == PY_TOKEN_NEWLINE) {
            advance(cursor);
            continue;
        }
        if (!at(cursor, PY_TOKEN_NAME, "case")) {
            report_at_token(cursor, "expected-case", SV_LIT("Expected a 'case' clause"));
            parse_recover_statement(cursor);
            continue;
        }
        const PyPos cstart = ahead(cursor, 0)->start;
        advance(cursor);
        PyNode *case_node = make_node(PY_NODE_CASE, cstart);
        parse_pattern(cursor, case_node);
        if (at(cursor, PY_TOKEN_KEYWORD, "if")) {
            advance(cursor);
            array_push(&case_node->kids, parse_named_test(cursor));
        }
        parse_suite(cursor, &case_node->body);
        case_node->end = previous_end(cursor);
        finish_compound(case_node);
        finish_compound(node);
        array_push(&node->body, case_node);
        parse_skip_newlines(cursor);
    }
    if (kind(cursor) == PY_TOKEN_DEDENT) advance(cursor);
    node->end = previous_end(cursor);
    finish_compound(node);
    return node;
}

/** @brief Parses a `case` pattern, collecting its capture names as targets and its other names as loads. */
static void parse_pattern(PythonParseCursor *cursor, PyNode *case_node) {
    // Patterns are close enough to expressions to reuse the
    // expression parser for their shape; what differs is meaning, so
    // the *names* are classified here: a bare name (not dotted, not
    // called) captures, everything else is a value being matched.
    while (true) {
        // ParseOrTest, not ParseTest: a pattern is never a
        // conditional expression, and `case x if guard:` would
        // otherwise parse the guard as the `if` of a ternary and then
        // demand an `else`.
        PyNode *pat = parse_or_test(cursor);
        if (accept(cursor, PY_TOKEN_KEYWORD, "as")) {
            PyNode *cap = make_node(PY_NODE_NAME, ahead(cursor, 0)->start);
            cap->name = expect_name(cursor);
            cap->end = previous_end(cursor);
            array_push(&case_node->targets, cap);
        }
        collect_pattern_captures(cursor, pat, case_node);
        array_push(&case_node->kids, NULL);
        memmove(case_node->kids.items + 1, case_node->kids.items, (case_node->kids.len - 1) * sizeof(PyNode *));
        case_node->kids.items[0] = pat;
        if (!accept(cursor, PY_TOKEN_OP, ",")) break;
        if (at(cursor, PY_TOKEN_OP, ":")) break;
    }
}

/** @brief Walks a parsed pattern, moving its bare names (the captures) into the case's target list. */
static void collect_pattern_captures(PythonParseCursor *cursor, PyNode *pat, PyNode *case_node) {
    if (pat == NULL) return;
    if (pat->kind == PY_NODE_NAME) {
        if (!sv_eq_cstr(str_view(&pat->name), "_")) {
            PyNode *cap = make_node(PY_NODE_NAME, pat->start);
            cap->name = str_from(str_view(&pat->name));
            cap->end = pat->end;
            array_push(&case_node->targets, cap);
            pat->kind = PY_NODE_PLACEHOLDER;  // no longer a load
        }
        return;
    }
    if (pat->kind == PY_NODE_CALL) {
        // `Point(x=px, y=py)`: the callee is a value, the keyword
        // values are sub-patterns.
        for (size_t k = 1; k < pat->kids.len; k++) {
            PyNode *arg = pat->kids.items[k];
            collect_pattern_captures(cursor, arg->kind == PY_NODE_KEYWORD && arg->kids.len ? arg->kids.items[0] : arg,
                                   case_node);
        }
        return;
    }
    if (pat->kind == PY_NODE_LIST || pat->kind == PY_NODE_TUPLE || pat->kind == PY_NODE_SET ||
        pat->kind == PY_NODE_STARRED) {
        for (size_t k = 0; k < pat->kids.len; ++k) collect_pattern_captures(cursor, pat->kids.items[k], case_node);
        return;
    }
    if (pat->kind == PY_NODE_DICT) {
        for (size_t k = 1; k < pat->kids.len; k += 2) collect_pattern_captures(cursor, pat->kids.items[k], case_node);
        return;
    }
    if (pat->kind == PY_NODE_BIN_OP && sv_eq_cstr(str_view(&pat->name), "|")) {
        for (size_t k = 0; k < pat->kids.len; ++k) collect_pattern_captures(cursor, pat->kids.items[k], case_node);
    }
}

/** @brief Reports whether this is a PEP 695 `type X = ...` alias rather than a use of the name `type`. */
static bool is_type_alias_statement(PythonParseCursor *cursor) {
    if (!at(cursor, PY_TOKEN_NAME, "type")) return false;
    if (ahead(cursor, 1)->kind != PY_TOKEN_NAME) return false;
    const PythonParseToken *after = ahead(cursor, 2);
    if (after->kind == PY_TOKEN_OP && sv_eq_cstr(after->text, "=")) return true;
    return after->kind == PY_TOKEN_OP && sv_eq_cstr(after->text, "[");
}

/** @brief Parses `type Alias = <expr>`. */
static PyNode *parse_type_alias(PythonParseCursor *cursor) {
    const PyPos start = ahead(cursor, 0)->start;
    advance(cursor);  // 'type'
    PyNode *node = make_node(PY_NODE_TYPE_ALIAS, start);
    node->name = expect_name(cursor);
    node->end = previous_end(cursor);
    skip_type_params(cursor);
    if (expect(cursor, PY_TOKEN_OP, "=", "'='")) array_push(&node->kids, parse_test(cursor));
    node->end = previous_end(cursor);
    expect_newline(cursor);
    return node;
}

// --- Simple statements --------------------------------------------

/** @brief Parses a whole logical line of `;`-separated simple statements. */
static void parse_simple_line_into(PythonParseCursor *cursor, PyNodeArray *out) {
    while (true) {
        const size_t before = cursor->index;
        PyNode *stmt = parse_simple_statement(cursor);
        if (stmt) array_push(out, stmt);
        if (cursor->index == before) {
            parse_recover_line(cursor);
            return;
        }
        if (accept(cursor, PY_TOKEN_OP, ";")) {
            if (kind(cursor) == PY_TOKEN_NEWLINE || kind(cursor) == PY_TOKEN_END) break;
            continue;
        }
        break;
    }
    expect_newline(cursor);
}


static PyNode *parse_module(PythonParseCursor *cursor) {
    PyNode *module = make_node(PY_NODE_MODULE, (PyPos){0, 0});
    parse_skip_newlines(cursor);
    while (kind(cursor) != PY_TOKEN_END) {
        if (kind(cursor) == PY_TOKEN_INDENT) {
            report_at_token(cursor, "unexpected-indent", SV_LIT("Unexpected indentation"));
            parse_skip_block(cursor);
        } else if (kind(cursor) == PY_TOKEN_DEDENT) {
            advance(cursor);
        } else {
            parse_statement_into(cursor, &module->body);
            parse_skip_newlines(cursor);
        }
    }
    if (module->body.len) module->end = module->body.items[module->body.len - 1]->end;
    return module;
}

static PythonLexResult tokenize_recovering(const StrView *lines, size_t count, bool metadata) {
    PythonLexResult lex = python_tokenize(lines, count, false, metadata, metadata);
    for (size_t i = 0; i < lex.errors.len; ++i) {
        if (strcmp(lex.errors.items[i].code, "unclosed-bracket") != 0) continue;
        python_lex_result_free(&lex);
        return python_tokenize(lines, count, true, metadata, metadata);
    }
    return lex;
}

static PythonParseToken *parse_tokens(const PythonTokens *tokens) {
    PythonParseToken *views = xcalloc(tokens->len, sizeof(*views));
    for (size_t i = 0; i < tokens->len; ++i) {
        const PythonToken *token = &tokens->items[i];
        views[i] = (PythonParseToken){
            .kind = token->kind, .text = str_view(&token->text), .prefix = str_view(&token->str_prefix),
            .start = {token->start.line, token->start.col}, .end = {token->end.line, token->end.col},
            .unterminated = token->unterminated,
        };
    }
    return views;
}

static void parse_interpolation(PythonParseCursor *parent, const PythonInterpolation *part, PyNode *node) {
    ARRAY(StrView) lines = {0};
    StrView rest = part->expression;
    StrView line;
    while (sv_split_next(&rest, '\n', &line)) array_push(&lines, line);
    PythonLexResult lex = tokenize_recovering(lines.items, lines.len, false);
    array_free(&lines);
    PythonParseToken *tokens = parse_tokens(&lex.tokens);
    PythonParseCursor cursor = {.tokens = tokens, .count = lex.tokens.len, .errors = &lex.errors};
    while (kind(&cursor) == PY_TOKEN_INDENT) advance(&cursor);
    PyNode *expression;
    if (kind(&cursor) == PY_TOKEN_END || kind(&cursor) == PY_TOKEN_NEWLINE) {
        expression = make_node(PY_NODE_PLACEHOLDER, ahead(&cursor, 0)->start);
    } else {
        expression = parse_test_list(&cursor);
    }
    python_node_shift(expression, part->start.line, part->start.col);
    array_push(&node->kids, expression);
    if (parent->errors) {
        for (size_t i = 0; i < lex.errors.len; ++i) {
            PythonLexError error = lex.errors.items[i];
            if (!error.start.line) error.start.col += part->start.col;
            if (!error.end.line) error.end.col += part->start.col;
            error.start.line += part->start.line;
            error.end.line += part->start.line;
            array_push(parent->errors, error);
        }
        lex.errors.len = 0;
    }
    free(tokens);
    python_lex_result_free(&lex);
}

static PyNode *parse_string_run(PythonParseCursor *cursor) {
    PyNode *node = make_node(PY_NODE_STR, ahead(cursor, 0)->start);
    while (kind(cursor) == PY_TOKEN_STRING) {
        const PythonParseToken *token = ahead(cursor, 0);
        str_append(&node->name, token->text);
        Str decoded = python_decode_string(token->text, token->prefix, token->unterminated);
        str_append(&node->str_value, str_view(&decoded));
        str_free(&decoded);
        if (sv_find_char(token->prefix, 'f', 0) != SV_NPOS) {
            node->kind = PY_NODE_F_STRING;
            PythonPosition start = {token->start.line, token->start.col};
            PythonInterpolations parts = python_string_interpolations(token->text, start, token->unterminated);
            for (size_t i = 0; i < parts.len; ++i) parse_interpolation(cursor, &parts.items[i], node);
            python_interpolations_free(&parts);
        }
        node->end = token->end;
        advance(cursor);
    }
    return node;
}

static int compare_error_positions(const void *a, const void *b, void *context) {
    (void)context;
    const PythonLexError *left = a, *right = b;
    if (left->start.line != right->start.line) return left->start.line < right->start.line ? -1 : 1;
    return (left->start.col > right->start.col) - (left->start.col < right->start.col);
}

static void order_errors(PythonLexErrors *errors) {
    sort_stable(errors->items, errors->len, sizeof(*errors->items), compare_error_positions, NULL);
    size_t keep = 0;
    for (size_t i = 0; i < errors->len; ++i) {
        PythonLexError *error = &errors->items[i];
        if (keep && !compare_error_positions(error, &errors->items[keep - 1], NULL)) {
            str_free(&error->message);
        } else {
            errors->items[keep++] = *error;
        }
    }
    errors->len = keep;
}

PythonParseResult python_parse(const StrView *lines, size_t count) {
    PythonParseResult result = {.lex = tokenize_recovering(lines, count, true)};
    PythonParseToken *tokens = parse_tokens(&result.lex.tokens);
    PythonParseCursor cursor = {.tokens = tokens, .count = result.lex.tokens.len, .errors = &result.lex.errors};
    result.module = parse_module(&cursor);
    free(tokens);
    order_errors(&result.lex.errors);
    return result;
}

void python_parse_result_free(PythonParseResult *result) {
    python_node_free(result->module);
    result->module = NULL;
    python_lex_result_free(&result->lex);
}
