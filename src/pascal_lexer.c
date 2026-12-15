#include "pascal_lexer.h"

#include <ctype.h>
#include <string.h>

void pascal_lower(StrView source, Str *out) {
    str_set(out, source);
    for (size_t i = 0; i < out->len; ++i) out->ptr[i] = (char)tolower((unsigned char)out->ptr[i]);
}

bool pascal_is_reserved(StrView word) {
    static const char *const words[] = {
        "and", "array", "as", "asm", "begin", "bitpacked", "case",
        "class", "const", "constructor", "destructor", "dispinterface", "div", "do",
        "downto", "else", "end", "except", "exports", "false", "file",
        "finalization", "finally", "for", "function", "generic", "goto", "if",
        "implementation", "in", "inherited", "initialization", "inline", "interface", "is",
        "label", "library", "mod", "nil", "not", "object", "of",
        "operator", "or", "out", "packed", "procedure", "program", "property",
        "raise", "record", "repeat", "resourcestring", "self", "set", "shl",
        "shr", "specialize", "string", "then", "threadvar", "to", "true",
        "try", "type", "unit", "until", "uses", "var", "while",
        "with", "xor",
    };
    char lower[17];
    if (!word.len || word.len >= sizeof(lower)) return false;
    for (size_t i = 0; i < word.len; ++i) lower[i] = (char)tolower((unsigned char)word.ptr[i]);
    const StrView key = sv_make(lower, word.len);
    size_t first = 0, last = sizeof(words) / sizeof(*words);
    while (first < last) {
        const size_t middle = first + (last - first) / 2;
        const int order = sv_cmp(key, sv_from_cstr(words[middle]));
        if (!order) return true;
        if (order < 0) last = middle;
        else first = middle + 1;
    }
    return false;
}

typedef struct PascalLexer {
    StrView source;
    PascalLexResult *result;
    int line;
} PascalLexer;

static bool ident_start(unsigned char c) { return isalpha(c) || c == '_' || c >= 0x80; }
static bool ident_char(unsigned char c) { return isalnum(c) || c == '_' || c >= 0x80; }

static void push(PascalLexer *lexer, PascalTokenKind kind, size_t start, size_t end,
                 int start_line, size_t start_line_off) {
    const PascalToken token = {
        .kind = kind, .text = sv_sub(lexer->source, start, end - start), .offset = start,
        .line = start_line, .col = (int)(start - start_line_off), .end_line = lexer->line,
    };
    array_push(&lexer->result->tokens, token);
}

static void fail(PascalLexer *lexer, const char *message, int line) {
    if (lexer->result->error.len) return;
    str_set(&lexer->result->error, sv_from_cstr(message));
    lexer->result->error_line = line;
}

static bool two_byte_operator(const char *text) {
    static const char *const operators[] = {
        ":=", "+=", "-=", "*=", "/=", "<=", ">=", "<>", "><", "..", "**", "<<", ">>", "@@",
    };
    for (size_t i = 0; i < sizeof(operators) / sizeof(*operators); ++i)
        if (text[0] == operators[i][0] && text[1] == operators[i][1]) return true;
    return false;
}

void pascal_lex(StrView source, PascalLexResult *result) {
    *result = (PascalLexResult){0};
    PascalLexer lexer = {.source = source, .result = result};
    array_reserve(&result->tokens, source.len / 4 + 16);
    const char *bytes = source.ptr;
    const size_t n = source.len;
    size_t i = 0, line_start = 0;
    while (i < n) {
        const unsigned char c = (unsigned char)bytes[i];
        if (c == '\n') {
            push(&lexer, PASCAL_NEWLINE, i, i + 1, lexer.line, line_start);
            i++;
            lexer.line++;
            line_start = i;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            i++;
            continue;
        }
        const size_t start = i;
        const int sl = lexer.line;
        const size_t sls = line_start;
        // Comments and directives.
        if (c == '/' && i + 1 < n && bytes[i + 1] == '/') {
            const bool doc = i + 2 < n && bytes[i + 2] == '/' && !(i + 3 < n && bytes[i + 3] == '/');
            while (i < n && bytes[i] != '\n') i++;
            size_t e = i;
            while (e > start && bytes[e - 1] == '\r') e--;
            push(&lexer, doc ? PASCAL_DOC_COMMENT : PASCAL_COMMENT, start, e, sl, sls);
            continue;
        }
        if (c == '{' || (c == '(' && i + 1 < n && bytes[i + 1] == '*')) {
            const bool brace = c == '{';
            const size_t body = start + (brace ? 1 : 2);
            const bool directive = body < n && bytes[body] == '$';
            const bool doc = !directive && body < n && bytes[body] == '*' &&
                             !(!brace && body + 1 < n && bytes[body + 1] == ')');
            i = body;
            bool closed = false;
            while (i < n) {
                if (brace && bytes[i] == '}') {
                    i++;
                    closed = true;
                    break;
                }
                if (!brace && bytes[i] == '*' && i + 1 < n && bytes[i + 1] == ')') {
                    i += 2;
                    closed = true;
                    break;
                }
                if (bytes[i] == '\n') {
                    lexer.line++;
                    line_start = i + 1;
                }
                i++;
            }
            if (!closed) fail(&lexer, brace ? "unterminated { comment" : "unterminated (* comment", sl);
            push(&lexer, directive ? PASCAL_DIRECTIVE : (doc ? PASCAL_DOC_COMMENT : PASCAL_COMMENT), start, i, sl, sls);
            continue;
        }
        if (c == '\'') {
            i++;
            bool closed = false;
            while (i < n && bytes[i] != '\n') {
                if (bytes[i] == '\'') {
                    if (i + 1 < n && bytes[i + 1] == '\'') {
                        i += 2;
                        continue;
                    }
                    i++;
                    closed = true;
                    break;
                }
                i++;
            }
            if (!closed) fail(&lexer, "unterminated string", sl);
            push(&lexer, PASCAL_STRING, start, i, sl, sls);
            continue;
        }
        if (c == '#') {
            i++;
            if (i < n && bytes[i] == '$') {
                i++;
                while (i < n && isxdigit((unsigned char)bytes[i])) i++;
            } else {
                while (i < n && isdigit((unsigned char)bytes[i])) i++;
            }
            push(&lexer, i > start + 1 ? PASCAL_CHAR : PASCAL_PUNCT, start, i, sl, sls);
            continue;
        }
        if (c == '$' && i + 1 < n && isxdigit((unsigned char)bytes[i + 1])) {
            i++;
            while (i < n && isxdigit((unsigned char)bytes[i])) i++;
            push(&lexer, PASCAL_NUMBER, start, i, sl, sls);
            continue;
        }
        if (c == '%' && i + 1 < n && (bytes[i + 1] == '0' || bytes[i + 1] == '1')) {
            i++;
            while (i < n && (bytes[i] == '0' || bytes[i] == '1' || bytes[i] == '_')) i++;
            push(&lexer, PASCAL_NUMBER, start, i, sl, sls);
            continue;
        }
        if (c == '&' && i + 1 < n && bytes[i + 1] >= '0' && bytes[i + 1] <= '7') {
            i++;
            while (i < n && bytes[i] >= '0' && bytes[i] <= '7') i++;
            push(&lexer, PASCAL_NUMBER, start, i, sl, sls);
            continue;
        }
        if (isdigit(c)) {
            while (i < n && (isdigit((unsigned char)bytes[i]) || bytes[i] == '_')) i++;
            if (i + 1 < n && bytes[i] == '.' && isdigit((unsigned char)bytes[i + 1])) {
                i++;
                while (i < n && isdigit((unsigned char)bytes[i])) i++;
            }
            if (i < n && (bytes[i] == 'e' || bytes[i] == 'E')) {
                size_t j = i + 1;
                if (j < n && (bytes[j] == '+' || bytes[j] == '-')) j++;
                if (j < n && isdigit((unsigned char)bytes[j])) {
                    i = j;
                    while (i < n && isdigit((unsigned char)bytes[i])) i++;
                }
            }
            push(&lexer, PASCAL_NUMBER, start, i, sl, sls);
            continue;
        }
        if (ident_start(c) || (c == '&' && i + 1 < n && ident_start((unsigned char)bytes[i + 1]))) {
            i++;
            while (i < n && ident_char((unsigned char)bytes[i])) i++;
            push(&lexer, PASCAL_IDENTIFIER, start, i, sl, sls);
            continue;
        }
        // Operators and punctuation.
        if (i + 1 < n && two_byte_operator(bytes + i)) {
            i += 2;
            push(&lexer, PASCAL_OPERATOR, start, i, sl, sls);
            continue;
        }
        i++;
        if (strchr("()[],;:.", c) != NULL) {
            push(&lexer, PASCAL_PUNCT, start, i, sl, sls);
        } else {
            push(&lexer, PASCAL_OPERATOR, start, i, sl, sls);
        }
    }
}

void pascal_lex_free(PascalLexResult *result) {
    array_free(&result->tokens);
    str_free(&result->error);
}
