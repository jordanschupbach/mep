#include "rust_lex_token.h"

const char* rust_lex_token_spelling(RustLexTokenKind k) {
    switch (k) {
    case RUST_TOK_Eq: return "=";
    case RUST_TOK_Lt: return "<";
    case RUST_TOK_Le: return "<=";
    case RUST_TOK_EqEq: return "==";
    case RUST_TOK_Ne: return "!=";
    case RUST_TOK_Ge: return ">=";
    case RUST_TOK_Gt: return ">";
    case RUST_TOK_AndAnd: return "&&";
    case RUST_TOK_OrOr: return "||";
    case RUST_TOK_Bang: return "!";
    case RUST_TOK_Tilde: return "~";
    case RUST_TOK_Plus: return "+";
    case RUST_TOK_Minus: return "-";
    case RUST_TOK_Star: return "*";
    case RUST_TOK_Slash: return "/";
    case RUST_TOK_Percent: return "%";
    case RUST_TOK_Caret: return "^";
    case RUST_TOK_And: return "&";
    case RUST_TOK_Or: return "|";
    case RUST_TOK_Shl: return "<<";
    case RUST_TOK_Shr: return ">>";
    case RUST_TOK_PlusEq: return "+=";
    case RUST_TOK_MinusEq: return "-=";
    case RUST_TOK_StarEq: return "*=";
    case RUST_TOK_SlashEq: return "/=";
    case RUST_TOK_PercentEq: return "%=";
    case RUST_TOK_CaretEq: return "^=";
    case RUST_TOK_AndEq: return "&=";
    case RUST_TOK_OrEq: return "|=";
    case RUST_TOK_ShlEq: return "<<=";
    case RUST_TOK_ShrEq: return ">>=";
    case RUST_TOK_At: return "@";
    case RUST_TOK_Dot: return ".";
    case RUST_TOK_DotDot: return "..";
    case RUST_TOK_DotDotDot: return "...";
    case RUST_TOK_DotDotEq: return "..=";
    case RUST_TOK_Comma: return ",";
    case RUST_TOK_Semi: return ";";
    case RUST_TOK_Colon: return ":";
    case RUST_TOK_PathSep: return "::";
    case RUST_TOK_RArrow: return "->";
    case RUST_TOK_LArrow: return "<-";
    case RUST_TOK_FatArrow: return "=>";
    case RUST_TOK_Pound: return "#";
    case RUST_TOK_Dollar: return "$";
    case RUST_TOK_Question: return "?";
    case RUST_TOK_SingleQuote: return "'";
    case RUST_TOK_OpenParen: return "(";
    case RUST_TOK_CloseParen: return ")";
    case RUST_TOK_OpenBrace: return "{";
    case RUST_TOK_CloseBrace: return "}";
    case RUST_TOK_OpenBracket: return "[";
    case RUST_TOK_CloseBracket: return "]";
    case RUST_TOK_Literal: return "<literal>";
    case RUST_TOK_Ident: return "<ident>";
    case RUST_TOK_Lifetime: return "<lifetime>";
    case RUST_TOK_DocComment: return "<doc comment>";
    case RUST_TOK_Eof: return "<eof>";
    }
    return "";
}

bool rust_lex_token_is_punct(RustLexTokenKind k) { return k <= RUST_TOK_SingleQuote; }

bool rust_lex_token_glue(RustLexTokenKind a, RustLexTokenKind b, RustLexTokenKind* out) {
    switch (a) {
    case RUST_TOK_Eq:
        if (b == RUST_TOK_Eq) { *out = RUST_TOK_EqEq; return true; }
        if (b == RUST_TOK_Gt) { *out = RUST_TOK_FatArrow; return true; }
        return false;
    case RUST_TOK_Lt:
        if (b == RUST_TOK_Eq) { *out = RUST_TOK_Le; return true; }
        if (b == RUST_TOK_Lt) { *out = RUST_TOK_Shl; return true; }
        if (b == RUST_TOK_Le) { *out = RUST_TOK_ShlEq; return true; }
        if (b == RUST_TOK_Minus) { *out = RUST_TOK_LArrow; return true; }
        return false;
    case RUST_TOK_Gt:
        if (b == RUST_TOK_Eq) { *out = RUST_TOK_Ge; return true; }
        if (b == RUST_TOK_Gt) { *out = RUST_TOK_Shr; return true; }
        if (b == RUST_TOK_Ge) { *out = RUST_TOK_ShrEq; return true; }
        return false;
    case RUST_TOK_Bang: if (b == RUST_TOK_Eq) { *out = RUST_TOK_Ne; return true; } return false;
    case RUST_TOK_Plus: if (b == RUST_TOK_Eq) { *out = RUST_TOK_PlusEq; return true; } return false;
    case RUST_TOK_Minus:
        if (b == RUST_TOK_Eq) { *out = RUST_TOK_MinusEq; return true; }
        if (b == RUST_TOK_Gt) { *out = RUST_TOK_RArrow; return true; }
        return false;
    case RUST_TOK_Star: if (b == RUST_TOK_Eq) { *out = RUST_TOK_StarEq; return true; } return false;
    case RUST_TOK_Slash: if (b == RUST_TOK_Eq) { *out = RUST_TOK_SlashEq; return true; } return false;
    case RUST_TOK_Percent: if (b == RUST_TOK_Eq) { *out = RUST_TOK_PercentEq; return true; } return false;
    case RUST_TOK_Caret: if (b == RUST_TOK_Eq) { *out = RUST_TOK_CaretEq; return true; } return false;
    case RUST_TOK_And:
        if (b == RUST_TOK_Eq) { *out = RUST_TOK_AndEq; return true; }
        if (b == RUST_TOK_And) { *out = RUST_TOK_AndAnd; return true; }
        return false;
    case RUST_TOK_Or:
        if (b == RUST_TOK_Eq) { *out = RUST_TOK_OrEq; return true; }
        if (b == RUST_TOK_Or) { *out = RUST_TOK_OrOr; return true; }
        return false;
    case RUST_TOK_Shl: if (b == RUST_TOK_Eq) { *out = RUST_TOK_ShlEq; return true; } return false;
    case RUST_TOK_Shr: if (b == RUST_TOK_Eq) { *out = RUST_TOK_ShrEq; return true; } return false;
    case RUST_TOK_Dot:
        if (b == RUST_TOK_Dot) { *out = RUST_TOK_DotDot; return true; }
        if (b == RUST_TOK_DotDot) { *out = RUST_TOK_DotDotDot; return true; }
        return false;
    case RUST_TOK_DotDot:
        if (b == RUST_TOK_Dot) { *out = RUST_TOK_DotDotDot; return true; }
        if (b == RUST_TOK_Eq) { *out = RUST_TOK_DotDotEq; return true; }
        return false;
    case RUST_TOK_Colon: if (b == RUST_TOK_Colon) { *out = RUST_TOK_PathSep; return true; } return false;
    default: return false;
    }
}

static RustLexTokenKind close_for_open(RustLexTokenKind kind) {
    switch (kind) {
    case RUST_TOK_OpenParen: return RUST_TOK_CloseParen;
    case RUST_TOK_OpenBrace: return RUST_TOK_CloseBrace;
    case RUST_TOK_OpenBracket: return RUST_TOK_CloseBracket;
    default: return RUST_TOK_Eof;
    }
}

static bool is_close(RustLexTokenKind kind) {
    return kind == RUST_TOK_CloseParen || kind == RUST_TOK_CloseBrace || kind == RUST_TOK_CloseBracket;
}

static void append_close(RustLexBalancedToken* output, size_t* count,
                         size_t open, size_t source, RustLexTokenKind synthetic_close) {
    output[open].partner = (uint32_t)*count;
    output[(*count)++] = (RustLexBalancedToken){source, (uint32_t)open, synthetic_close};
}

size_t rust_lex_balance_delimiters(const RustLexTokenKind* kinds, size_t count,
                                  size_t* stack, RustLexBalancedToken* output) {
    size_t depth = 0;
    size_t used = 0;
    for (size_t i = 0; i < count; ++i) {
        RustLexTokenKind kind = kinds[i];
        if (is_close(kind)) {
            size_t match = depth;
            while (match > 0 && close_for_open(kinds[output[stack[match - 1]].source_index]) != kind)
                --match;
            if (match == 0) continue;

            while (depth > match) {
                size_t open = stack[--depth];
                append_close(output, &used, open, i, close_for_open(kinds[output[open].source_index]));
            }
            append_close(output, &used, stack[--depth], i, RUST_TOK_Eof);
            continue;
        }
        if (kind == RUST_TOK_Eof) {
            while (depth > 0) {
                size_t open = stack[--depth];
                append_close(output, &used, open, i, close_for_open(kinds[output[open].source_index]));
            }
        } else if (close_for_open(kind) != RUST_TOK_Eof) {
            stack[depth++] = used;
        }
        output[used++] = (RustLexBalancedToken){i, UINT32_MAX, RUST_TOK_Eof};
    }
    return used;
}

static const char* mismatched_message(RustLexTokenKind kind) {
    switch (kind) {
    case RUST_TOK_CloseParen: return "mismatched closing delimiter: `)`";
    case RUST_TOK_CloseBracket: return "mismatched closing delimiter: `]`";
    default: return "mismatched closing delimiter: `}`";
    }
}

static const char* unexpected_message(RustLexTokenKind kind) {
    switch (kind) {
    case RUST_TOK_CloseParen: return "unexpected closing delimiter: `)`";
    case RUST_TOK_CloseBracket: return "unexpected closing delimiter: `]`";
    default: return "unexpected closing delimiter: `}`";
    }
}

size_t rust_lex_check_delimiters(const RustLexDelimiterToken* tokens, size_t count,
                                size_t* stack, RustLexDelimiterError* errors) {
    size_t depth = 0;
    size_t used = 0;
    const RustLexDelimiterToken* last_mismatch = NULL;
    for (size_t i = 0; i < count;) {
        const RustLexDelimiterToken* token = &tokens[i];
        RustLexTokenKind kind = token->kind;
        if (close_for_open(kind) != RUST_TOK_Eof) {
            stack[depth++] = i++;
            continue;
        }
        if (kind == RUST_TOK_Eof) {
            if (depth != 0)
                errors[used++] = (RustLexDelimiterError){
                    "this file contains an unclosed delimiter", token->lo, token->hi, kind};
            break;
        }
        if (!is_close(kind)) {
            ++i;
            continue;
        }
        if (depth == 0) {
            // rustc drops previous paren and bracket mismatches on this path.
            size_t kept = 0;
            for (size_t j = 0; j < used; ++j)
                if (errors[j].close == RUST_TOK_CloseBrace) errors[kept++] = errors[j];
            used = kept;
            errors[used++] = (RustLexDelimiterError){unexpected_message(kind), token->lo, token->hi, kind};
            break;
        }

        const RustLexDelimiterToken* open = &tokens[stack[--depth]];
        if (close_for_open(open->kind) == kind) {
            ++i;
            continue;
        }
        if (!last_mismatch || last_mismatch->lo != token->lo || last_mismatch->hi != token->hi) {
            last_mismatch = token;
            const RustLexDelimiterToken* primary = open->lo < token->lo ? open : token;
            errors[used++] = (RustLexDelimiterError){mismatched_message(kind), primary->lo, primary->hi, kind};
        }
        size_t match = depth;
        while (match != 0 && close_for_open(tokens[stack[match - 1]].kind) != kind) --match;
        if (match == 0) ++i;
    }
    return used;
}
