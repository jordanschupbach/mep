#include "c_ast_condition.h"

#include "base/array.h"
#include "c_ast_lex.h"

#include <stdint.h>
#include <stdlib.h>

typedef ARRAY(StrView) TokenList;

typedef struct Value {
    int64_t number;
    bool known;
} Value;

typedef struct Evaluator {
    TokenList tokens;
    size_t cursor;
    unsigned macro_depth;
    CAstMacroLookup lookup;
    void *context;
} Evaluator;

static Value evaluate(StrView text, CAstMacroLookup lookup, void *context, unsigned macro_depth);
static Value conditional(Evaluator *eval);

static bool digit(char c) { return c >= '0' && c <= '9'; }
static bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }

static TokenList tokenize(StrView text) {
    TokenList result = ARRAY_INIT;
    size_t pos = 0;
    while (pos < text.len) {
        const size_t start = pos;
        const char c = text.ptr[pos];
        if (space(c)) {
            pos++;
            continue;
        }
        if (c_ast_ident_start((unsigned char)c) || digit(c)) {
            const bool number = digit(c);
            do {
                pos++;
            } while (pos < text.len &&
                     (c_ast_ident_char((unsigned char)text.ptr[pos]) || (number && text.ptr[pos] == '.')));
        } else if (c == '\'') {
            pos++;
            while (pos < text.len && text.ptr[pos] != '\'') {
                pos += text.ptr[pos] == '\\' && pos + 1 < text.len ? 2u : 1u;
            }
            if (pos < text.len) pos++;
        } else {
            const size_t length = c_ast_punctuator_length(sv_tail(text, pos));
            if (!length) {
                pos++;
                continue;
            }
            pos += length;
        }
        array_push(&result, sv_sub(text, start, pos - start));
    }
    return result;
}

static Value known(int64_t number) { return (Value){number, true}; }
static Value unknown(void) { return (Value){0}; }

static CAstTruth truth(Value value) {
    return !value.known ? C_AST_UNKNOWN : value.number ? C_AST_TRUE : C_AST_FALSE;
}

static StrView peek(const Evaluator *eval) {
    return eval->cursor < eval->tokens.len ? eval->tokens.items[eval->cursor] : (StrView){0};
}

static bool eat(Evaluator *eval, const char *token) {
    if (!sv_eq_cstr(peek(eval), token)) return false;
    eval->cursor++;
    return true;
}

static int64_t character(StrView token) {
    if (token.len < 3) return 0;
    if (token.ptr[1] != '\\') return (unsigned char)token.ptr[1];
    switch (token.ptr[2]) {
        case 'n': return '\n';
        case 't': return '\t';
        case 'r': return '\r';
        case '0': return 0;
        default: return (unsigned char)token.ptr[2];
    }
}

static Value primary(Evaluator *eval) {
    if (eat(eval, "(")) {
        const Value value = conditional(eval);
        eat(eval, ")");
        return value;
    }
    const StrView token = peek(eval);
    if (!token.len) return unknown();
    eval->cursor++;
    if (sv_eq_cstr(token, "defined")) {
        const bool parens = eat(eval, "(");
        const StrView name = peek(eval);
        if (name.len) eval->cursor++;
        if (parens) eat(eval, ")");
        if (sv_eq_cstr(name, "__cplusplus")) return known(0);
        CAstMacroValue macro;
        return eval->lookup && eval->lookup(eval->context, name, &macro) ? known(macro.defined) : unknown();
    }
    if (digit(token.ptr[0])) {
        Str number = str_from(token);
        const int64_t value = strtoll(str_cstr(&number), NULL, 0);
        str_free(&number);
        return known(value);
    }
    if (token.ptr[0] == '\'') return known(character(token));
    if (sv_eq_cstr(token, "__cplusplus")) return known(0);
    CAstMacroValue macro;
    if (c_ast_ident_start((unsigned char)token.ptr[0]) && eval->macro_depth < 8 &&
        eval->lookup && eval->lookup(eval->context, token, &macro) && macro.defined && !macro.function_like) {
        return evaluate(macro.body, eval->lookup, eval->context, eval->macro_depth + 1);
    }
    return unknown();
}

// Convert two's-complement bits without an out-of-range signed cast.
static int64_t signed_bits(uint64_t value) {
    return value <= INT64_MAX ? (int64_t)value : -1 - (int64_t)(UINT64_MAX - value);
}

static Value unary(Evaluator *eval) {
    if (eat(eval, "!")) {
        const Value value = unary(eval);
        return value.known ? known(!value.number) : value;
    }
    if (eat(eval, "-")) {
        const Value value = unary(eval);
        return value.known ? known(signed_bits(0 - (uint64_t)value.number)) : value;
    }
    if (eat(eval, "+")) return unary(eval);
    if (eat(eval, "~")) {
        const Value value = unary(eval);
        return value.known ? known(~value.number) : value;
    }
    return primary(eval);
}

typedef enum Operator {
    OP_OR, OP_AND, OP_BIT_OR, OP_XOR, OP_BIT_AND, OP_EQ, OP_NE, OP_LT, OP_GT, OP_LE, OP_GE,
    OP_LEFT, OP_RIGHT, OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD,
} Operator;

typedef struct BinaryOp {
    const char *text;
    Operator op;
    unsigned precedence;
} BinaryOp;

static const BinaryOp operators[] = {
    {"||", OP_OR, 1}, {"&&", OP_AND, 2}, {"|", OP_BIT_OR, 3}, {"^", OP_XOR, 4}, {"&", OP_BIT_AND, 5},
    {"==", OP_EQ, 6}, {"!=", OP_NE, 6}, {"<", OP_LT, 7}, {">", OP_GT, 7}, {"<=", OP_LE, 7}, {">=", OP_GE, 7},
    {"<<", OP_LEFT, 8}, {">>", OP_RIGHT, 8}, {"+", OP_ADD, 9}, {"-", OP_SUB, 9},
    {"*", OP_MUL, 10}, {"/", OP_DIV, 10}, {"%", OP_MOD, 10},
};

static const BinaryOp *binary_operator(StrView token) {
    for (size_t i = 0; i < sizeof operators / sizeof operators[0]; i++) {
        if (sv_eq_cstr(token, operators[i].text)) return &operators[i];
    }
    return NULL;
}

static Value apply(Operator op, Value a, Value b) {
    const int64_t x = a.number;
    const int64_t y = b.number;
    if (op == OP_OR) {
        if (truth(a) == C_AST_TRUE || truth(b) == C_AST_TRUE) return known(1);
        return a.known && b.known ? known(0) : unknown();
    }
    if (op == OP_AND) {
        if (truth(a) == C_AST_FALSE || truth(b) == C_AST_FALSE) return known(0);
        return a.known && b.known ? known(1) : unknown();
    }
    if (!a.known || !b.known) return unknown();
    switch (op) {
        case OP_BIT_OR: return known(x | y);
        case OP_XOR: return known(x ^ y);
        case OP_BIT_AND: return known(x & y);
        case OP_EQ: return known(x == y);
        case OP_NE: return known(x != y);
        case OP_LT: return known(x < y);
        case OP_GT: return known(x > y);
        case OP_LE: return known(x <= y);
        case OP_GE: return known(x >= y);
        case OP_LEFT: return y < 0 || y > 63 ? unknown() : known(signed_bits((uint64_t)x << y));
        case OP_RIGHT:
            if (y < 0 || y > 63) return unknown();
            return known(x < 0 ? -1 - ((-1 - x) >> y) : x >> y);
        case OP_ADD: return known(signed_bits((uint64_t)x + (uint64_t)y));
        case OP_SUB: return known(signed_bits((uint64_t)x - (uint64_t)y));
        case OP_MUL: return known(signed_bits((uint64_t)x * (uint64_t)y));
        case OP_DIV: return !y || (x == INT64_MIN && y == -1) ? unknown() : known(x / y);
        case OP_MOD: return !y || (x == INT64_MIN && y == -1) ? unknown() : known(x % y);
        case OP_AND:
        case OP_OR:
            break;
    }
    return unknown();
}

static Value binary(Evaluator *eval, unsigned minimum) {
    Value left = unary(eval);
    const BinaryOp *op;
    while ((op = binary_operator(peek(eval))) && op->precedence >= minimum) {
        eval->cursor++;
        left = apply(op->op, left, binary(eval, op->precedence + 1));
    }
    return left;
}

static Value conditional(Evaluator *eval) {
    const Value condition = binary(eval, 1);
    if (!eat(eval, "?")) return condition;
    const Value yes = conditional(eval);
    const Value no = eat(eval, ":") ? conditional(eval) : unknown();
    if (!condition.known) return unknown();
    return condition.number ? yes : no;
}

static Value evaluate(StrView text, CAstMacroLookup lookup, void *context, unsigned macro_depth) {
    Evaluator eval = {.tokens = tokenize(text), .macro_depth = macro_depth, .lookup = lookup, .context = context};
    const Value result = conditional(&eval);
    array_free(&eval.tokens);
    return result;
}

CAstTruth c_ast_condition(StrView expression, CAstMacroLookup lookup, void *context) {
    return truth(evaluate(expression, lookup, context, 0));
}
