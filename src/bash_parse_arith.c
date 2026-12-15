#include "bash_parse_arith.h"
#include "bash_parse_lex.h"

#include <string.h>

static size_t skip_end(size_t pos, const BashArithSpan *skip, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (pos >= skip[i].start && pos < skip[i].end) return skip[i].end;
    }
    return pos;
}

static bool is_increment(char first, char second) {
    return (first == '+' || first == '-') && first == second;
}

static bool is_assigned(const char *text, BashArithSpan expression, BashArithSpan name) {
    size_t pos = name.end;
    if (pos < expression.end && text[pos] == '[') {
        size_t depth = 0;
        while (pos < expression.end) {
            char c = text[pos++];
            if (c == '[') ++depth;
            if (c == ']' && --depth == 0) break;
        }
    }
    while (pos < expression.end && (bash_lex_is_blank(text[pos]) || text[pos] == '\n')) ++pos;
    if (pos < expression.end) {
        char first = text[pos];
        char second = pos + 1 < expression.end ? text[pos + 1] : 0;
        if (first == '=' && second != '=') return true;
        if (first && second == '=' && strchr("+-*/%&^|", first)) return true;
        if (is_increment(first, second)) return true;
        if ((first == '<' || first == '>') && second == first &&
            expression.end - pos > 2 && text[pos + 2] == '=') return true;
    }

    pos = name.start;
    while (pos > expression.start && bash_lex_is_blank(text[pos - 1])) --pos;
    return pos - expression.start >= 2 && is_increment(text[pos - 2], text[pos - 1]);
}

void bash_arith_scan_refs(StrView source, BashArithSpan expression,
                          const BashArithSpan *skip, size_t skip_count,
                          BashArithRefFn *report, void *context) {
    if (expression.start >= expression.end || expression.end > source.len) return;
    const char *text = source.ptr;
    size_t pos = expression.start;
    while (pos < expression.end) {
        size_t next = skip_end(pos, skip, skip_count);
        if (next != pos) {
            pos = next;
            continue;
        }

        char c = text[pos];
        if (c == '\'') {
            ++pos;
            const char *close = memchr(text + pos, '\'', expression.end - pos);
            pos = close ? (size_t)(close - text) + 1 : expression.end;
        } else if (bash_lex_is_digit(c)) {
            do {
                ++pos;
            } while (pos < expression.end &&
                     (bash_lex_is_name_char(text[pos]) || text[pos] == '#' || text[pos] == '@'));
        } else if (bash_lex_is_name_start(c)) {
            size_t start = pos++;
            while (pos < expression.end && bash_lex_is_name_char(text[pos])) ++pos;
            BashArithSpan name = {start, pos};
            report(context, name, is_assigned(text, expression, name));
        } else {
            ++pos;
        }
    }
}

static bool arith_dollar_expands(char next) {
    return next == '(' || next == '{' || next == '[' || bash_lex_is_name_char(next) ||
           (next && strchr("@*#?-$!", next));
}

BashArithAction bash_arith_scan_next(StrView text, BashArithCloser closer, size_t *pos, int *depth) {
    while (*pos < text.len) {
        char c = text.ptr[*pos];
        size_t next = bash_lex_normalize(text.ptr, text.len, *pos + 1);
        char lookahead = next < text.len ? text.ptr[next] : 0;
        if (c == '(' || (c == '[' && closer == BASH_ARITH_BRACKET)) {
            ++*depth;
        } else if (c == ')' || (c == ']' && closer == BASH_ARITH_BRACKET)) {
            if (*depth > 0) {
                --*depth;
            } else if (closer == BASH_ARITH_PARENS) {
                return lookahead == ')' ? BASH_ARITH_STOP : BASH_ARITH_UNEXPECTED_PAREN;
            } else if (closer == BASH_ARITH_BRACKET && c == ']') {
                return BASH_ARITH_STOP;
            } else if (closer == BASH_ARITH_SEMICOLON && lookahead == ')') {
                return BASH_ARITH_MISSING_EXPRESSION;
            }
        } else if (c == ';' && closer == BASH_ARITH_SEMICOLON && *depth == 0) {
            return BASH_ARITH_STOP;
        }

        if (c == '$' && arith_dollar_expands(lookahead)) return BASH_ARITH_DOLLAR;
        if (c == '`') return BASH_ARITH_BACKQUOTE;
        if (c == '"') return BASH_ARITH_DOUBLE_QUOTE;
        if (c == '\'') return BASH_ARITH_SINGLE_QUOTE;
        if (c == '\\') next = bash_lex_normalize(text.ptr, text.len, *pos + 2);
        *pos = next;
    }
    return BASH_ARITH_EOF;
}
