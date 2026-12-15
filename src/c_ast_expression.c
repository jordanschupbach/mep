#include "c_ast_expression.h"

static bool one_of(StrView text, const char *const *set, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (sv_eq_cstr(text, set[i])) return true;
    }
    return false;
}

int c_ast_binary_precedence(StrView operator_text) {
    static const struct {
        const char *text;
        int precedence;
    } operators[] = {
        {"||", 1}, {"&&", 2}, {"|", 3}, {"^", 4}, {"&", 5}, {"==", 6}, {"!=", 6},
        {"<", 7}, {">", 7}, {"<=", 7}, {">=", 7}, {"<<", 8}, {">>", 8},
        {"+", 9}, {"-", 9}, {"*", 10}, {"/", 10}, {"%", 10},
    };
    for (size_t i = 0; i < sizeof operators / sizeof operators[0]; i++) {
        if (sv_eq_cstr(operator_text, operators[i].text)) return operators[i].precedence;
    }
    return 0;
}

bool c_ast_assignment_operator(StrView operator_text) {
    static const char *const operators[] = {"=", "+=", "-=", "*=", "/=", "%=", "<<=", ">>=", "&=", "^=", "|="};
    return one_of(operator_text, operators, sizeof operators / sizeof operators[0]);
}

bool c_ast_prefix_operator(StrView operator_text) {
    static const char *const operators[] = {"++", "--", "&", "*", "+", "-", "~", "!"};
    return one_of(operator_text, operators, sizeof operators / sizeof operators[0]);
}

bool c_ast_starts_unary_operand(CAstTokenKind kind, StrView text) {
    switch (kind) {
        case C_AST_IDENT:
        case C_AST_NUMBER:
        case C_AST_STRING:
        case C_AST_CHAR:
            return true;
        case C_AST_KEYWORD: {
            static const char *const names[] = {
                "sizeof", "_Alignof", "__alignof__", "_Generic", "__real__", "__imag__", "__extension__",
            };
            return sv_starts_with(text, SV_LIT("__builtin_")) || one_of(text, names, sizeof names / sizeof names[0]);
        }
        case C_AST_PUNCT:
            return sv_eq_cstr(text, "(") || c_ast_prefix_operator(text);
        default:
            return false;
    }
}

static char decode_escape(char c) {
    switch (c) {
        case 'n': return '\n';
        case 't': return '\t';
        case 'r': return '\r';
        case '0': return '\0';
        case 'a': return '\a';
        case 'b': return '\b';
        case 'f': return '\f';
        case 'v': return '\v';
        default: return c;
    }
}

void c_ast_decode_string(Str *out, StrView raw) {
    const size_t open = sv_find_char(raw, '"', 0);
    if (open == SV_NPOS) return;
    for (size_t i = open + 1; i < raw.len; i++) {
        const char c = raw.ptr[i];
        if (c == '"') break;
        if (c == '\\' && i + 1 < raw.len) {
            str_push(out, decode_escape(raw.ptr[++i]));
        } else {
            str_push(out, c);
        }
    }
}
