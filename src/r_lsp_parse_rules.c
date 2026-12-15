#include "r_lsp_parse_rules.h"

// R's precedence from ?Syntax. Postfix expressions bind more tightly
// and are handled by the parser before it looks for binary operators.
int r_lsp_binary_precedence(RLexKind kind, StrView text, bool *right_associative) {
    *right_associative = false;
    if (kind != R_TOKEN_OP) return -1;
    static const struct { const char *text; int precedence; bool right; } operators[] = {
        {"?", R_PREC_HELP, false}, {"=", R_PREC_EQ, true},
        {"<-", R_PREC_ASSIGN, true}, {"<<-", R_PREC_ASSIGN, true}, {":=", R_PREC_ASSIGN, true},
        {"->", R_PREC_RIGHT, false}, {"->>", R_PREC_RIGHT, false}, {"~", R_PREC_TILDE, false},
        {"||", R_PREC_OR, false}, {"|", R_PREC_OR, false}, {"&&", R_PREC_AND, false}, {"&", R_PREC_AND, false},
        {"==", R_PREC_COMPARE, false}, {"!=", R_PREC_COMPARE, false}, {"<", R_PREC_COMPARE, false},
        {">", R_PREC_COMPARE, false}, {"<=", R_PREC_COMPARE, false}, {">=", R_PREC_COMPARE, false},
        {"+", R_PREC_ADD, false}, {"-", R_PREC_ADD, false}, {"*", R_PREC_MUL, false}, {"/", R_PREC_MUL, false},
        {"|>", R_PREC_SPECIAL, false}, {":", R_PREC_COLON, false},
        {"^", R_PREC_POWER, true}, {"**", R_PREC_POWER, true},
    };
    if (text.len >= 2 && text.ptr[0] == '%') return R_PREC_SPECIAL;
    for (size_t i = 0; i < sizeof(operators) / sizeof(operators[0]); ++i) {
        if (sv_eq_cstr(text, operators[i].text)) {
            *right_associative = operators[i].right;
            return operators[i].precedence;
        }
    }
    return -1;
}

int r_lsp_unary_precedence(RLexKind kind, StrView text) {
    if (kind != R_TOKEN_OP || text.len != 1) return -1;
    switch (text.ptr[0]) {
    case '-':
    case '+': return R_PREC_UNARY;
    case '!': return R_PREC_NOT + 1;
    case '~': return R_PREC_TILDE;
    case '?': return R_PREC_HELP;
    default: return -1;
    }
}

Str r_lsp_describe_token(RLexKind kind, StrView text) {
    switch (kind) {
    case R_TOKEN_END: return str_from(SV_LIT("end of file"));
    case R_TOKEN_NEWLINE: return str_from(SV_LIT("end of line"));
    case R_TOKEN_STR: return str_from(SV_LIT("a string"));
    case R_TOKEN_NUM: return str_from(SV_LIT("a number"));
    default: {
        Str description = str_from(SV_LIT("'"));
        str_append(&description, text);
        str_push(&description, '\'');
        return description;
    }
    }
}

bool r_lsp_statement_end(RLexKind kind) {
    return kind == R_TOKEN_END || kind == R_TOKEN_NEWLINE || kind == R_TOKEN_SEMI || kind == R_TOKEN_RBRACE;
}
