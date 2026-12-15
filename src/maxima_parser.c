#include "maxima_parser.h"

#include <setjmp.h>
#include <string.h>

enum { comma_lbp = 10, user_default_bp = 180 };

typedef struct Parser {
    MxDocument *doc;
    size_t pos;
    int depth, statement_node;
    jmp_buf recover;
    MxLexOperator operator_scratch;
    ARRAY(StrView) reported_ops;
    Str message, description;
} Parser;

// Children and argument lists live in the document arena, so aborting an
// expression leaves no temporary heap allocation to unwind.
#define NODE_PUSH(parser, array, value)                                                                                \
    do {                                                                                                               \
        if ((array)->len == (array)->cap) {                                                                            \
            const size_t capacity = (array)->cap ? xmul((array)->cap, 2) : 2;                                          \
            void *items = arena_alloc(&(parser)->doc->arena, xmul(capacity, sizeof(*(array)->items)));                 \
            if ((array)->len) memcpy(items, (array)->items, (array)->len * sizeof(*(array)->items));                   \
            (array)->items = items;                                                                                    \
            (array)->cap = capacity;                                                                                   \
        }                                                                                                              \
        (array)->items[(array)->len++] = (value);                                                                      \
    } while (0)

static const MxAstNode *at(const Parser *p, int index) {
    static const MxAstNode empty = {0};
    return index >= 0 && (size_t)index < p->doc->nodes.len ? &p->doc->nodes.items[index] : &empty;
}

static MxLexRange span(MxLexRange from, MxLexRange to) {
    from.end_line = to.end_line;
    from.end_col = to.end_col;
    return from;
}

static int add(Parser *p, MxAstNode node) {
    array_push(&p->doc->nodes, node);
    return (int)p->doc->nodes.len - 1;
}

static const MxLexToken *ahead(const Parser *p, size_t n) {
    const size_t last = p->doc->tokens.tokens.len - 1;
    return &p->doc->tokens.tokens.items[n < last - p->pos ? p->pos + n : last];
}

static const MxLexToken *cur(const Parser *p) { return ahead(p, 0); }
static bool at_end(const Parser *p) { return cur(p)->kind == MX_LEX_END; }

static void bump(Parser *p) {
    if (!at_end(p)) ++p->pos;
}

static void report(Parser *p, MxLexRange range, StrView code, StrView message) {
    if (p->doc->errors.len) {
        const MxLexRange last = array_last(&p->doc->errors).range;
        if (last.line == range.line && last.col == range.col) return;
    }
    StrView owned = sv_make(arena_strndup(&p->doc->arena, message.ptr, message.len), message.len);
    array_push(&p->doc->errors, ((MxLexError){range, code, owned}));
}

static _Noreturn void fail(Parser *p, MxLexRange range, StrView code, StrView message) {
    report(p, range, code, message);
    longjmp(p->recover, 1);
}

static StrView describe(Parser *p, const MxLexToken *token) {
    if (token->kind == MX_LEX_END) return SV_LIT("the end of the file");
    if (token->kind == MX_LEX_STR) return SV_LIT("a string");
    str_clear(&p->description);
    if (token->kind == MX_LEX_NUM) str_append(&p->description, SV_LIT("the number "));
    str_push(&p->description, '`');
    str_append(&p->description, token->text);
    str_push(&p->description, '`');
    return str_view(&p->description);
}

static const MxLexOperator *find_operator(Parser *p, StrView text) {
    for (size_t i = 0; i < p->doc->operators.len; ++i) {
        const MxOperatorDecl *op = &p->doc->operators.items[i];
        if (!sv_eq(op->text, text)) continue;
        p->operator_scratch = (MxLexOperator){NULL, op->lbp, op->rbp ? op->rbp : op->lbp, op->prefix_bp, op->postfix};
        return &p->operator_scratch;
    }
    return mx_lex_find_operator(text);
}

static bool recover_as_operator(Parser *p, const MxLexToken *token) {
    if (token->kind != MX_LEX_OP || !token->text.len || mx_lex_is_name_start(token->text.ptr[0])) return false;
    for (size_t i = 0; i < p->reported_ops.len; ++i)
        if (sv_eq(p->reported_ops.items[i], token->text)) return true;
    array_push(&p->reported_ops, token->text);
    str_clear(&p->message);
    str_push(&p->message, '`');
    str_append(&p->message, token->text);
    str_append(&p->message,
               SV_LIT("` is not one of Maxima's operators. A package this file loads may declare it with infix(\""));
    str_append(&p->message, token->text);
    str_append(&p->message, SV_LIT("\"); without one, Maxima stops here."));
    report(p, token->range, SV_LIT("undeclared-operator"), str_view(&p->message));
    return true;
}

static bool starts_nothing(const MxLexToken *token) {
    switch (token->kind) {
    case MX_LEX_END:
    case MX_LEX_SEMI:
    case MX_LEX_DOLLAR:
    case MX_LEX_COMMA:
    case MX_LEX_RPAREN:
    case MX_LEX_RBRACKET:
    case MX_LEX_RBRACE:
    case MX_LEX_LABEL:
    case MX_LEX_THEN:
    case MX_LEX_ELSE:
    case MX_LEX_ELSEIF:
    case MX_LEX_DO:
        return true;
    default:
        return false;
    }
}

static int parse_expr(Parser *p, int bp);
static int parse_prefix(Parser *p);
static int parse_paren(Parser *p);
static int parse_bracketed(Parser *p, MxReaderKind kind, MxLexKind closer, const char *closer_text);
static int parse_call(Parser *p, int callee);
static int parse_subscript(Parser *p, int object);
static int parse_if(Parser *p);
static int parse_do(Parser *p);
static int parse_expr_inner(Parser *p, int bp);

static int parse_expr(Parser *p, int bp) {
    if (p->depth >= MX_MAX_NESTING) {
        str_clear(&p->message);
        str_appendf(&p->message,
                    "This expression nests more than %d levels deep; Maxima's own reader would not manage it either.",
                    MX_MAX_NESTING);
        fail(p, cur(p)->range, SV_LIT("too-deep"), str_view(&p->message));
    }
    ++p->depth;
    const int result = parse_expr_inner(p, bp);
    --p->depth;
    return result;
}

static int parse_expr_inner(Parser *p, int bp) {
    int left = parse_prefix(p);
    while (true) {
        const MxLexToken t = *cur(p);
        if (t.kind == MX_LEX_COMMA) {
            if (bp >= comma_lbp) return left;
            // A comma at statement level is Maxima's `ev` shorthand:
            // `integrate(x, x), x = 2`.
            const MxLexToken op = t;
            bump(p);
            const int right = parse_expr(p, comma_lbp);
            MxAstNode node = {0};
            node.kind = MX_READER_BINARY;
            node.text = SV_LIT(",");
            node.range = span(at(p, left)->range, at(p, right)->range);
            NODE_PUSH(p, &node.kids, left);
            NODE_PUSH(p, &node.kids, right);
            left = add(p, node);
            (void)op;
            continue;
        }
        if (t.kind == MX_LEX_LPAREN) {
            if (bp >= 200) return left;
            left = parse_call(p, left);
            continue;
        }
        if (t.kind == MX_LEX_LBRACKET) {
            if (bp >= 200) return left;
            left = parse_subscript(p, left);
            continue;
        }
        if (t.kind == MX_LEX_IDENT) {
            // A word the file declared as an infix operator:
            // `a cross b` after `infix("cross")`. An undeclared word
            // is never treated this way -- that is what a missing
            // terminator looks like, and silently reading it as an
            // operator would hide the error.
            const MxLexOperator *word = find_operator(p, t.text);
            if (word == NULL || word->lbp == 0 || word->lbp <= bp) return left;
            const MxLexToken tok = t;
            bump(p);
            if (word->postfix) {
                MxAstNode node = {0};
                node.kind = MX_READER_POSTFIX;
                node.text = tok.text;
                node.range = span(at(p, left)->range, tok.range);
                NODE_PUSH(p, &node.kids, left);
                left = add(p, node);
                continue;
            }
            const int rhs = parse_expr(p, word->rbp);
            MxAstNode node = {0};
            node.kind = MX_READER_BINARY;
            node.text = tok.text;
            node.range = span(at(p, left)->range, at(p, rhs)->range);
            NODE_PUSH(p, &node.kids, left);
            NODE_PUSH(p, &node.kids, rhs);
            left = add(p, node);
            continue;
        }
        if (t.kind != MX_LEX_OP) return left;
        const MxLexOperator *op = find_operator(p, t.text);
        if (op == NULL || op->lbp == 0) {
            if (!recover_as_operator(p, &t)) return left;
            if (user_default_bp <= bp) return left;
            const MxLexToken unknown = t;
            bump(p);
            const int rhs = parse_expr(p, user_default_bp);
            MxAstNode node = {0};
            node.kind = MX_READER_BINARY;
            node.text = unknown.text;
            node.range = span(at(p, left)->range, at(p, rhs)->range);
            NODE_PUSH(p, &node.kids, left);
            NODE_PUSH(p, &node.kids, rhs);
            left = add(p, node);
            continue;
        }
        if (op->lbp <= bp) return left;
        const MxLexToken tok = t;
        bump(p);
        if (op->postfix) {
            MxAstNode node = {0};
            node.kind = MX_READER_POSTFIX;
            node.text = tok.text;
            node.range = span(at(p, left)->range, tok.range);
            NODE_PUSH(p, &node.kids, left);
            left = add(p, node);
            continue;
        }
        const int right = parse_expr(p, op->rbp);
        MxAstNode node = {0};
        node.kind = MX_READER_BINARY;
        node.text = tok.text;
        node.range = span(at(p, left)->range, at(p, right)->range);
        NODE_PUSH(p, &node.kids, left);
        NODE_PUSH(p, &node.kids, right);
        left = add(p, node);
    }
}

static int parse_prefix(Parser *p) {
    const MxLexToken t = *cur(p);
    switch (t.kind) {
    case MX_LEX_NUM: {
        bump(p);
        MxAstNode n = {0};
        n.kind = MX_READER_NUM;
        n.text = t.text;
        n.range = t.range;
        return add(p, n);
    }
    case MX_LEX_STR: {
        bump(p);
        MxAstNode n = {0};
        n.kind = MX_READER_STR;
        n.text = t.text;
        n.range = t.range;
        return add(p, n);
    }
    case MX_LEX_IDENT: {
        // `prefix("grad")` makes `grad x` a real expression, and
        // the vector-algebra package leans on that.
        const MxLexOperator *word = find_operator(p, t.text);
        if (word != NULL && word->prefix_bp != 0 && !starts_nothing(ahead(p, 1))) {
            bump(p);
            const int operand = parse_expr(p, word->prefix_bp);
            MxAstNode n = {0};
            n.kind = MX_READER_UNARY;
            n.text = t.text;
            n.range = span(t.range, at(p, operand)->range);
            NODE_PUSH(p, &n.kids, operand);
            return add(p, n);
        }
        bump(p);
        MxAstNode n = {0};
        n.kind = MX_READER_IDENT;
        n.text = t.text;
        n.range = t.range;
        return add(p, n);
    }
    case MX_LEX_LISP: {
        bump(p);
        MxAstNode n = {0};
        n.kind = MX_READER_LISP;
        n.text = t.text;
        n.range = t.range;
        return add(p, n);
    }
    case MX_LEX_QUOTE:
    case MX_LEX_QUOTE_EVAL: {
        bump(p);
        const int operand = parse_expr(p, 190);
        MxAstNode n = {0};
        n.kind = MX_READER_QUOTE;
        n.text = t.text;
        n.range = span(t.range, at(p, operand)->range);
        NODE_PUSH(p, &n.kids, operand);
        return add(p, n);
    }
    case MX_LEX_LPAREN:
        return parse_paren(p);
    case MX_LEX_LBRACKET:
        return parse_bracketed(p, MX_READER_LIST, MX_LEX_RBRACKET, "]");
    case MX_LEX_LBRACE:
        return parse_bracketed(p, MX_READER_SET, MX_LEX_RBRACE, "}");
    case MX_LEX_IF:
        return parse_if(p);
    case MX_LEX_FOR:
    case MX_LEX_FROM:
    case MX_LEX_STEP:
    case MX_LEX_NEXT:
    case MX_LEX_THRU:
    case MX_LEX_WHILE:
    case MX_LEX_UNLESS:
    case MX_LEX_DO:
        return parse_do(p);
    case MX_LEX_OP: {
        const MxLexOperator *op = find_operator(p, t.text);
        if (op != NULL && op->prefix_bp != 0) {
            bump(p);
            const int operand = parse_expr(p, op->prefix_bp);
            MxAstNode n = {0};
            n.kind = MX_READER_UNARY;
            n.text = t.text;
            n.range = span(t.range, at(p, operand)->range);
            NODE_PUSH(p, &n.kids, operand);
            return add(p, n);
        }
        if (op != NULL) {
            {
                str_clear(&p->message);
                str_append(&p->message, SV_LIT("`"));
                str_append(&p->message, t.text);
                str_append(&p->message, SV_LIT("` needs a value on its left, but the expression starts here."));
                fail(p, t.range, SV_LIT("syntax-error"), str_view(&p->message));
            }
        }
        {
            str_clear(&p->message);
            str_append(&p->message, SV_LIT("`"));
            str_append(&p->message, t.text);
            str_append(&p->message, SV_LIT("` is not something Maxima can read here."));
            fail(p, t.range, SV_LIT("syntax-error"), str_view(&p->message));
        }
    }
    case MX_LEX_THEN:
    case MX_LEX_ELSE:
    case MX_LEX_ELSEIF: {
        str_clear(&p->message);
        str_append(&p->message, SV_LIT("`"));
        str_append(&p->message, t.text);
        str_append(&p->message, SV_LIT("` appears with no `if` for it to belong to."));
        fail(p, t.range, SV_LIT("syntax-error"), str_view(&p->message));
    }
    case MX_LEX_RPAREN:
    case MX_LEX_RBRACKET:
    case MX_LEX_RBRACE: {
        str_clear(&p->message);
        str_append(&p->message, SV_LIT("`"));
        str_append(&p->message, t.text);
        str_append(&p->message, SV_LIT("` closes something that was never opened."));
        fail(p, t.range, SV_LIT("unmatched-bracket"), str_view(&p->message));
    }
    case MX_LEX_COMMA:
        fail(p, t.range, SV_LIT("syntax-error"), SV_LIT("An expression is missing before this comma."));
    case MX_LEX_LABEL:
        fail(p, t.range, SV_LIT("bad-label"), SV_LIT("A `&&` tag needs a name in front of it."));
    case MX_LEX_SEMI:
    case MX_LEX_DOLLAR: {
        str_clear(&p->message);
        str_append(&p->message, SV_LIT("There is no expression before this `"));
        str_append(&p->message, t.text);
        str_append(&p->message, SV_LIT("`; Maxima reads an empty statement as an error."));
        fail(p, t.range, SV_LIT("empty-statement"), str_view(&p->message));
    }
    case MX_LEX_END:
        fail(p, t.range, SV_LIT("syntax-error"), SV_LIT("The file ends in the middle of an expression."));
    }
    fail(p, t.range, SV_LIT("syntax-error"), SV_LIT("Unreadable input."));
}

static int parse_paren(Parser *p) {
    const MxLexToken open = *cur(p);
    bump(p);
    MxAstNode n = {0};
    n.kind = MX_READER_PAREN;
    if (cur(p)->kind == MX_LEX_RPAREN) {
        fail(p, span(open.range, cur(p)->range), SV_LIT("empty-parens"),
             SV_LIT("`()` is not an expression Maxima can read."));
    }
    while (true) {
        NODE_PUSH(p, &n.kids, parse_expr(p, comma_lbp));
        if (cur(p)->kind == MX_LEX_COMMA) {
            bump(p);
            continue;
        }
        break;
    }
    if (cur(p)->kind != MX_LEX_RPAREN) {
        {
            str_clear(&p->message);
            str_append(&p->message, SV_LIT("Expected `)` to close the `(` opened on line "));
            str_appendf(&p->message, "%d", open.range.line + 1);
            str_append(&p->message, SV_LIT(", but found "));
            str_append(&p->message, describe(p, cur(p)));
            str_append(&p->message, SV_LIT("."));
            fail(p, cur(p)->range, SV_LIT("unclosed-paren"), str_view(&p->message));
        }
    }
    n.range = span(open.range, cur(p)->range);
    bump(p);
    return add(p, n);
}

static int parse_bracketed(Parser *p, MxReaderKind kind, MxLexKind closer, const char *closer_text) {
    const MxLexToken open = *cur(p);
    bump(p);
    MxAstNode n = {0};
    n.kind = kind;
    if (cur(p)->kind != closer) {
        while (true) {
            NODE_PUSH(p, &n.kids, parse_expr(p, comma_lbp));
            if (cur(p)->kind == MX_LEX_COMMA) {
                bump(p);
                continue;
            }
            break;
        }
    }
    if (cur(p)->kind != closer) {
        {
            str_clear(&p->message);
            str_append(&p->message, SV_LIT("Expected `"));
            str_append(&p->message, sv_from_cstr(closer_text));
            str_append(&p->message, SV_LIT("` to close the `"));
            str_append(&p->message, open.text);
            str_append(&p->message, SV_LIT("` opened on line "));
            str_appendf(&p->message, "%d", open.range.line + 1);
            str_append(&p->message, SV_LIT(", but found "));
            str_append(&p->message, describe(p, cur(p)));
            str_append(&p->message, SV_LIT("."));
            fail(p, cur(p)->range, SV_LIT("unclosed-bracket"), str_view(&p->message));
        }
    }
    n.range = span(open.range, cur(p)->range);
    bump(p);
    return add(p, n);
}

static int parse_call(Parser *p, int callee) {
    const MxLexToken open = *cur(p);
    // Maxima's own `def-led |$(|` refuses `number(...)` outright, and
    // the reason to copy that rather than build a call node is that
    // `8(3*x)` is what a dropped `*` or `+` looks like -- the one
    // shape juxtaposition can still be caught at.
    if (at(p, callee)->kind == MX_READER_NUM) {
        {
            str_clear(&p->message);
            str_append(&p->message, SV_LIT("A number cannot be called. An operator is missing between `"));
            str_append(&p->message, at(p, callee)->text);
            str_append(&p->message, SV_LIT("` and this `(`."));
            fail(p, open.range, SV_LIT("syntax-error"), str_view(&p->message));
        }
    }
    bump(p);
    MxAstNode n = {0};
    n.kind = MX_READER_CALL;
    NODE_PUSH(p, &n.kids, callee);
    if (cur(p)->kind != MX_LEX_RPAREN) {
        while (true) {
            MxAstArg arg = {0};
            arg.value = parse_expr(p, comma_lbp);
            arg.range = at(p, arg.value)->range;
            NODE_PUSH(p, &n.args, arg);
            if (cur(p)->kind == MX_LEX_COMMA) {
                bump(p);
                continue;
            }
            break;
        }
    }
    if (cur(p)->kind != MX_LEX_RPAREN) {
        {
            str_clear(&p->message);
            str_append(&p->message, SV_LIT("Expected `)` to close the argument list opened on line "));
            str_appendf(&p->message, "%d", open.range.line + 1);
            str_append(&p->message, SV_LIT(", but found "));
            str_append(&p->message, describe(p, cur(p)));
            str_append(&p->message, SV_LIT("."));
            fail(p, cur(p)->range, SV_LIT("unclosed-paren"), str_view(&p->message));
        }
    }
    n.range = span(at(p, callee)->range, cur(p)->range);
    bump(p);
    return add(p, n);
}

static int parse_subscript(Parser *p, int object) {
    const MxLexToken open = *cur(p);
    if (at(p, object)->kind == MX_READER_NUM) {
        {
            str_clear(&p->message);
            str_append(&p->message, SV_LIT("A number cannot be subscripted. An operator is missing between `"));
            str_append(&p->message, at(p, object)->text);
            str_append(&p->message, SV_LIT("` and this `[`."));
            fail(p, open.range, SV_LIT("syntax-error"), str_view(&p->message));
        }
    }
    bump(p);
    MxAstNode n = {0};
    n.kind = MX_READER_INDEX;
    NODE_PUSH(p, &n.kids, object);
    if (cur(p)->kind == MX_LEX_RBRACKET) {
        fail(p, span(open.range, cur(p)->range), SV_LIT("empty-subscript"),
             SV_LIT("A subscript needs at least one index."));
    }
    while (true) {
        MxAstArg arg = {0};
        arg.value = parse_expr(p, comma_lbp);
        arg.range = at(p, arg.value)->range;
        NODE_PUSH(p, &n.args, arg);
        if (cur(p)->kind == MX_LEX_COMMA) {
            bump(p);
            continue;
        }
        break;
    }
    if (cur(p)->kind != MX_LEX_RBRACKET) {
        {
            str_clear(&p->message);
            str_append(&p->message, SV_LIT("Expected `]` to close the subscript opened on line "));
            str_appendf(&p->message, "%d", open.range.line + 1);
            str_append(&p->message, SV_LIT(", but found "));
            str_append(&p->message, describe(p, cur(p)));
            str_append(&p->message, SV_LIT("."));
            fail(p, cur(p)->range, SV_LIT("unclosed-bracket"), str_view(&p->message));
        }
    }
    n.range = span(at(p, object)->range, cur(p)->range);
    bump(p);
    return add(p, n);
}

static int parse_if(Parser *p) {
    const MxLexToken open = *cur(p);
    bump(p);
    MxAstNode n = {0};
    n.kind = MX_READER_IF;
    MxLexRange end = open.range;
    while (true) {
        MxAstArg cond = {0};
        cond.name = SV_LIT("cond");
        cond.value = parse_expr(p, 45);
        cond.range = at(p, cond.value)->range;
        NODE_PUSH(p, &n.args, cond);
        if (cur(p)->kind != MX_LEX_THEN) {
            {
                str_clear(&p->message);
                str_append(&p->message, SV_LIT("Expected `then` after this condition, but found "));
                str_append(&p->message, describe(p, cur(p)));
                str_append(&p->message, SV_LIT("."));
                fail(p, cur(p)->range, SV_LIT("missing-then"), str_view(&p->message));
            }
        }
        bump(p);
        MxAstArg then_arg = {0};
        then_arg.name = SV_LIT("then");
        then_arg.value = parse_expr(p, 25);
        then_arg.range = at(p, then_arg.value)->range;
        end = then_arg.range;
        NODE_PUSH(p, &n.args, then_arg);
        if (cur(p)->kind == MX_LEX_ELSEIF) {
            bump(p);
            continue;
        }
        if (cur(p)->kind == MX_LEX_ELSE) {
            bump(p);
            MxAstArg else_arg = {0};
            else_arg.name = SV_LIT("else");
            else_arg.value = parse_expr(p, 25);
            else_arg.range = at(p, else_arg.value)->range;
            end = else_arg.range;
            NODE_PUSH(p, &n.args, else_arg);
        }
        break;
    }
    n.range = span(open.range, end);
    return add(p, n);
}

static int parse_do(Parser *p) {
    const MxLexToken open = *cur(p);
    MxAstNode n = {0};
    n.kind = MX_READER_DO;
    MxLexRange end = open.range;
    while (true) {
        MxLexToken clause = *cur(p);
        StrView name = {0};
        switch (clause.kind) {
        case MX_LEX_FOR:
            name = SV_LIT("for");
            break;
        case MX_LEX_FROM:
            name = SV_LIT("from");
            break;
        case MX_LEX_STEP:
            name = SV_LIT("step");
            break;
        case MX_LEX_NEXT:
            name = SV_LIT("next");
            break;
        case MX_LEX_THRU:
            name = SV_LIT("thru");
            break;
        case MX_LEX_WHILE:
            name = SV_LIT("while");
            break;
        case MX_LEX_UNLESS:
            name = SV_LIT("unless");
            break;
        case MX_LEX_DO:
            name = SV_LIT("do");
            break;
        case MX_LEX_IDENT:
            // `in` is reserved only in a loop header.
            if (sv_eq(clause.text, SV_LIT("in"))) name = SV_LIT("in");
            break;
        case MX_LEX_OP:
            if (sv_eq(clause.text, SV_LIT(":"))) name = SV_LIT("from");
            break;
        default:
            break;
        }
        if (!name.len) {
            str_clear(&p->message);
            str_append(&p->message, SV_LIT("Expected another loop clause or `do`, but found "));
            str_append(&p->message, describe(p, &clause));
            str_push(&p->message, '.');
            fail(p, clause.range, SV_LIT("missing-do"), str_view(&p->message));
        }
        bump(p);
        MxAstArg arg = {0};
        arg.name = name;
        arg.range = clause.range;
        // Maxima's own right binding powers per clause: `for` takes a
        // bare name (200), the ranges take expressions (95), the
        // conditions take clauses (45) and the body takes everything
        // down to the terminator (25).
        int rbp = 25;
        if (sv_eq(name, SV_LIT("for")))
            rbp = 200;
        else if (sv_eq(name, SV_LIT("from")) || sv_eq(name, SV_LIT("in")) || sv_eq(name, SV_LIT("step")) ||
                 sv_eq(name, SV_LIT("thru")))
            rbp = 95;
        else if (sv_eq(name, SV_LIT("while")) || sv_eq(name, SV_LIT("unless")) || sv_eq(name, SV_LIT("next")))
            rbp = 45;
        arg.value = parse_expr(p, rbp);
        end = at(p, arg.value)->range;
        NODE_PUSH(p, &n.args, arg);
        if (sv_eq(name, SV_LIT("do"))) break;
    }
    n.range = span(open.range, end);
    return add(p, n);
}

static bool is_terminator(MxLexKind kind) { return kind == MX_LEX_SEMI || kind == MX_LEX_DOLLAR; }

static void skip_to_terminator(Parser *p) {
    int depth = 0;
    while (!at_end(p)) {
        const MxLexKind kind = cur(p)->kind;
        if (kind == MX_LEX_LPAREN || kind == MX_LEX_LBRACKET || kind == MX_LEX_LBRACE) ++depth;
        if (kind == MX_LEX_RPAREN || kind == MX_LEX_RBRACKET || kind == MX_LEX_RBRACE) --depth;
        if (depth <= 0 && is_terminator(kind)) return;
        bump(p);
    }
}

static void parse_labelled_expression(Parser *p) {
    p->statement_node = parse_expr(p, 0);
    while (cur(p)->kind == MX_LEX_LABEL) {
        const int tag = p->statement_node;
        if (at(p, tag)->kind != MX_READER_IDENT)
            report(p, at(p, tag)->range, SV_LIT("bad-label"),
                   SV_LIT("A `&&` tag has to be a plain name; this is an expression."));
        bump(p);
        if (is_terminator(cur(p)->kind) || at_end(p)) return;
        const int labelled = parse_expr(p, 0);
        MxAstNode node = {
            .kind = MX_READER_LABEL,
            .text = at(p, tag)->text,
            .range = span(at(p, tag)->range, at(p, labelled)->range),
        };
        NODE_PUSH(p, &node.kids, tag);
        NODE_PUSH(p, &node.kids, labelled);
        p->statement_node = add(p, node);
    }
}

static void consume_terminator(Parser *p, MxAstStatement *statement, MxLexRange *end) {
    statement->terminated = true;
    statement->terminator = cur(p)->kind == MX_LEX_SEMI ? ';' : '$';
    *end = cur(p)->range;
    bump(p);
}

static void parse_statement(Parser *p) {
    const MxLexRange start = cur(p)->range;
    const MxLexToken next = *ahead(p, 1);
    if (cur(p)->kind == MX_LEX_OP && sv_eq(cur(p)->text, SV_LIT(":")) && next.kind == MX_LEX_IDENT &&
        (sv_eq(next.text, SV_LIT("lisp")) || sv_eq(next.text, SV_LIT("lisp_quiet")))) {
        MxLexRange end = next.range;
        bump(p);
        bump(p);
        while (!at_end(p) && cur(p)->range.line == start.line) {
            end = cur(p)->range;
            bump(p);
        }
        const MxAstNode node = {.kind = MX_READER_LISP_ESC, .range = span(start, end), .text = SV_LIT(":lisp")};
        const MxAstStatement statement = {add(p, node), true, ';', node.range};
        array_push(&p->doc->statements, statement);
        return;
    }

    p->statement_node = -1;
    p->depth = 0;
    bool aborted = false;
    if (setjmp(p->recover) == 0) {
        parse_labelled_expression(p);
    } else {
        aborted = true;
        skip_to_terminator(p);
    }
    MxAstStatement statement = {.node = p->statement_node, .terminator = ';'};
    MxLexRange end = statement.node >= 0 ? at(p, statement.node)->range : start;
    if (is_terminator(cur(p)->kind)) {
        consume_terminator(p, &statement, &end);
    } else if (!aborted && !at_end(p)) {
        str_clear(&p->message);
        str_append(&p->message, SV_LIT("Expected `;` or `$` to end this statement, but found "));
        str_append(&p->message, describe(p, cur(p)));
        str_push(&p->message, '.');
        report(p, cur(p)->range, SV_LIT("syntax-error"), str_view(&p->message));
        skip_to_terminator(p);
        if (is_terminator(cur(p)->kind)) consume_terminator(p, &statement, &end);
    } else if (!aborted && statement.node >= 0) {
        report(p, end, SV_LIT("missing-terminator"),
               SV_LIT("The file ends without a `;` or `$` after this expression; Maxima reads past the end of it."));
    }
    statement.range = span(start, end);
    if (statement.node >= 0 || aborted) array_push(&p->doc->statements, statement);
}

void mx_document_free(MxDocument *doc) {
    mx_lex_free(&doc->probe);
    mx_lex_free(&doc->tokens);
    array_free(&doc->operators);
    array_free(&doc->nodes);
    array_free(&doc->statements);
    array_free(&doc->errors);
    arena_free(&doc->arena);
}

void mx_parse_document(const StrView *lines, size_t count, MxDocument *out) {
    MxDocument doc = {0};
    arena_init(&doc.arena);
    mx_lex(lines, count, NULL, 0, false, false, &doc.probe);
    mx_scan_operator_declarations(doc.probe.tokens.items, doc.probe.tokens.len, &doc.operators);
    MxPackageNames packages = {0};
    mx_scan_loaded_packages(doc.probe.tokens.items, doc.probe.tokens.len, &packages);
    mx_append_package_operators(&packages, &doc.operators);
    array_free(&packages);

    StrView *spellings = xcalloc(doc.operators.len, sizeof(*spellings));
    for (size_t i = 0; i < doc.operators.len; ++i)
        spellings[i] = doc.operators.items[i].text;
    mx_lex(lines, count, spellings, doc.operators.len, true, true, &doc.tokens);
    free(spellings);
    for (size_t i = 0; i < doc.tokens.errors.len; ++i)
        array_push(&doc.errors, doc.tokens.errors.items[i]);

    Parser parser = {.doc = &doc};
    while (!at_end(&parser)) {
        const size_t before = parser.pos;
        parse_statement(&parser);
        if (parser.pos == before) ++parser.pos;
    }
    str_free(&parser.message);
    str_free(&parser.description);
    array_free(&parser.reported_ops);
    mx_document_free(out);
    *out = doc;
}

struct MxReader {
    MxDocument result;
};

MxReader *mx_reader_parse(StrView text) {
    MxReader *reader = calloc(1, sizeof(*reader));
    if (!reader) return NULL;
    ARRAY(StrView) lines = {0};
    const char *bytes = text.ptr ? text.ptr : "";
    for (size_t start = 0;;) {
        size_t end = start;
        while (end < text.len && bytes[end] != '\n')
            ++end;
        array_push(&lines, sv_make(bytes + start, end - start));
        if (end == text.len) break;
        start = end + 1;
    }
    mx_parse_document(lines.items, lines.len, &reader->result);
    array_free(&lines);
    return reader;
}

void mx_reader_free(MxReader *reader) {
    if (!reader) return;
    mx_document_free(&reader->result);
    free(reader);
}

static MxReaderRange reader_range(MxLexRange range) {
    return (MxReaderRange){range.line, range.col, range.end_line, range.end_col};
}

size_t mx_reader_statement_count(const MxReader *reader) { return reader->result.statements.len; }

int mx_reader_statement(const MxReader *reader, size_t index) { return reader->result.statements.items[index].node; }

MxReaderNode mx_reader_node(const MxReader *reader, int index) {
    const MxAstNode *node = &reader->result.nodes.items[index];
    return (MxReaderNode){node->kind,    reader_range(node->range), node->text, node->kids.items, node->kids.len,
                          node->args.len};
}

MxReaderArg mx_reader_arg(const MxReader *reader, int node, size_t index) {
    const MxAstArg arg = reader->result.nodes.items[node].args.items[index];
    return (MxReaderArg){arg.name, arg.value};
}

size_t mx_reader_error_count(const MxReader *reader) { return reader->result.errors.len; }

MxReaderError mx_reader_error(const MxReader *reader, size_t index) {
    const MxLexError error = reader->result.errors.items[index];
    return (MxReaderError){reader_range(error.range), error.code, error.message};
}

size_t mx_reader_user_operator_count(const MxReader *reader) { return reader->result.operators.len; }
