#include "cpp_pp_condition.h"

CppPpDirectiveKind cpp_pp_directive_kind(StrView word) {
    static const struct { const char *word; CppPpDirectiveKind kind; } directives[] = {
        {"include", CPP_PP_INCLUDE}, {"include_next", CPP_PP_INCLUDE}, {"import", CPP_PP_INCLUDE},
        {"define", CPP_PP_DEFINE}, {"undef", CPP_PP_UNDEF}, {"if", CPP_PP_IF}, {"ifdef", CPP_PP_IFDEF},
        {"ifndef", CPP_PP_IFNDEF}, {"elif", CPP_PP_ELIF}, {"elifdef", CPP_PP_ELIFDEF}, {"elifndef", CPP_PP_ELIFNDEF},
        {"else", CPP_PP_ELSE}, {"endif", CPP_PP_ENDIF}, {"pragma", CPP_PP_PRAGMA}, {"error", CPP_PP_ERROR},
        {"warning", CPP_PP_WARNING}, {"line", CPP_PP_LINE},
    };
    for (size_t i = 0; i < sizeof(directives) / sizeof(*directives); i++) {
        if (sv_eq_cstr(word, directives[i].word)) return directives[i].kind;
    }
    return CPP_PP_UNKNOWN;
}

static int64_t signed_bits(uint64_t bits) {
    if (bits <= INT64_MAX) return (int64_t)bits;
    return -1 - (int64_t)(UINT64_MAX - bits);
}

static int64_t integer_literal(StrView text) {
    Str digits = STR_INIT;
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] != '\'') str_push(&digits, text.ptr[i]);
    }
    size_t len = digits.len;
    while (len) {
        const char c = digits.ptr[len - 1];
        if (c != 'u' && c != 'U' && c != 'l' && c != 'L' && c != 'z' && c != 'Z') break;
        len--;
    }
    str_truncate(&digits, len);
    int64_t value = 0;
    if (digits.len > 2 && digits.ptr[0] == '0' && (digits.ptr[1] == 'b' || digits.ptr[1] == 'B')) {
        uint64_t bits = 0;
        for (size_t i = 2; i < digits.len; i++) bits = bits * 2 + (digits.ptr[i] == '1');
        value = signed_bits(bits);
    } else if (digits.len) {
        value = strtoll(str_cstr(&digits), NULL, 0);
    }
    str_free(&digits);
    return value;
}

static int64_t char_literal(StrView text) {
    const size_t open = sv_find_char(text, '\'', 0);
    if (open == SV_NPOS || text.len - open < 2) return 0;
    const size_t i = open + 1;
    if (text.ptr[i] == '\\' && i + 1 < text.len) {
        const unsigned char escape = (unsigned char)text.ptr[i + 1];
        switch (escape) {
            case 'n': return '\n';
            case 't': return '\t';
            case 'r': return '\r';
            case '0': return 0;
            default: return escape;
        }
    }
    return (unsigned char)text.ptr[i];
}

typedef enum Op {
    OP_NONE, OP_OR, OP_AND, OP_BIT_OR, OP_BIT_XOR, OP_BIT_AND, OP_EQ, OP_NE,
    OP_LT, OP_GT, OP_LE, OP_GE, OP_SHL, OP_SHR, OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD,
} Op;

typedef struct BinaryOp {
    const char *spelling;
    Op kind;
    int precedence;
} BinaryOp;

static BinaryOp binary_op(StrView word) {
    static const BinaryOp operators[] = {
        {"||", OP_OR, 1}, {"&&", OP_AND, 2}, {"|", OP_BIT_OR, 3}, {"^", OP_BIT_XOR, 4},
        {"&", OP_BIT_AND, 5}, {"==", OP_EQ, 6}, {"!=", OP_NE, 6}, {"<", OP_LT, 7},
        {">", OP_GT, 7}, {"<=", OP_LE, 7}, {">=", OP_GE, 7}, {"<<", OP_SHL, 8},
        {">>", OP_SHR, 8}, {"+", OP_ADD, 9}, {"-", OP_SUB, 9}, {"*", OP_MUL, 10},
        {"/", OP_DIV, 10}, {"%", OP_MOD, 10},
    };
    for (size_t i = 0; i < sizeof(operators) / sizeof(*operators); i++) {
        if (sv_eq_cstr(word, operators[i].spelling)) return operators[i];
    }
    return (BinaryOp){0};
}

// Use unsigned arithmetic for operations that can overflow on a partial or
// malformed expression. Interpret the result as a signed 64-bit value again.
static int64_t apply(Op op, int64_t left, int64_t right) {
    const uint64_t a = (uint64_t)left, b = (uint64_t)right;
    switch (op) {
        case OP_OR: return left != 0 || right != 0;
        case OP_AND: return left != 0 && right != 0;
        case OP_BIT_OR: return signed_bits(a | b);
        case OP_BIT_XOR: return signed_bits(a ^ b);
        case OP_BIT_AND: return signed_bits(a & b);
        case OP_EQ: return left == right;
        case OP_NE: return left != right;
        case OP_LT: return left < right;
        case OP_GT: return left > right;
        case OP_LE: return left <= right;
        case OP_GE: return left >= right;
        case OP_SHL: return b < 64 ? signed_bits(a << b) : 0;
        case OP_SHR:
            if (b >= 64) return 0;
            return signed_bits(left < 0 ? ~(~a >> b) : a >> b);
        case OP_ADD: return signed_bits(a + b);
        case OP_SUB: return signed_bits(a - b);
        case OP_MUL: return signed_bits(a * b);
        case OP_DIV:
            if (!right) return 0;
            if (left == INT64_MIN && right == -1) return INT64_MIN;
            return left / right;
        case OP_MOD:
            if (!right || (left == INT64_MIN && right == -1)) return 0;
            return left % right;
        case OP_NONE: return left;
    }
    return left;
}

typedef struct Condition {
    const CppPpToken *tokens;
    size_t count, cursor;
    bool *certain;
} Condition;

static bool op_is(const CppPpToken *token, const char *word) {
    return token->kind == CPP_LEX_OP && sv_eq_cstr(token->text, word);
}

static bool eat(Condition *condition, const char *word) {
    if (condition->cursor >= condition->count || !op_is(&condition->tokens[condition->cursor], word)) return false;
    condition->cursor++;
    return true;
}

static void skip_arguments(Condition *condition) {
    int depth = 0;
    do {
        const CppPpToken *token = &condition->tokens[condition->cursor++];
        if (op_is(token, "(")) depth++;
        if (op_is(token, ")")) depth--;
    } while (condition->cursor < condition->count && depth > 0);
}

static int64_t conditional(Condition *condition, int depth);

static int64_t unary(Condition *condition, int depth) {
    if (depth > 64 || condition->cursor >= condition->count) return 0;
    if (eat(condition, "!")) return unary(condition, depth + 1) == 0;
    if (eat(condition, "-")) return signed_bits(0 - (uint64_t)unary(condition, depth + 1));
    if (eat(condition, "+")) return unary(condition, depth + 1);
    if (eat(condition, "~")) return signed_bits(~(uint64_t)unary(condition, depth + 1));
    if (eat(condition, "(")) {
        const int64_t value = conditional(condition, depth + 1);
        eat(condition, ")");
        return value;
    }
    const CppPpToken *token = &condition->tokens[condition->cursor++];
    if (token->kind == CPP_LEX_NUMBER) return integer_literal(token->text);
    if (token->kind == CPP_LEX_CHAR) return char_literal(token->text);
    if (token->kind == CPP_LEX_KEYWORD) {
        if (sv_eq_cstr(token->text, "true")) return 1;
        if (sv_eq_cstr(token->text, "false")) return 0;
    }
    if (token->kind == CPP_LEX_IDENT || token->kind == CPP_LEX_KEYWORD) {
        if (condition->cursor < condition->count && op_is(&condition->tokens[condition->cursor], "(")) {
            skip_arguments(condition);
        }
        // The server assumes compiler feature queries succeed, even without a build configuration.
        if (sv_starts_with(token->text, SV_LIT("__has_"))) return 1;
        if (condition->certain) *condition->certain = false;
    }
    return 0;
}

static int64_t binary(Condition *condition, int min_precedence, int depth) {
    if (depth > 64) return 0;
    int64_t left = unary(condition, depth);
    while (condition->cursor < condition->count && condition->tokens[condition->cursor].kind == CPP_LEX_OP) {
        const BinaryOp op = binary_op(condition->tokens[condition->cursor].text);
        if (op.kind == OP_NONE || op.precedence < min_precedence) break;
        condition->cursor++;
        const int64_t right = binary(condition, op.precedence + 1, depth + 1);
        left = apply(op.kind, left, right);
    }
    return left;
}

static int64_t conditional(Condition *condition, int depth) {
    const int64_t value = binary(condition, 0, depth);
    if (!eat(condition, "?")) return value;
    const int64_t yes = conditional(condition, depth + 1);
    const int64_t no = eat(condition, ":") ? conditional(condition, depth + 1) : 0;
    return value ? yes : no;
}

int64_t cpp_pp_condition(const CppPpToken *tokens, size_t count, bool *certain) {
    Condition condition = {.tokens = tokens, .count = count, .certain = certain};
    return conditional(&condition, 0);
}
