#include "ada_lsp_internal.h"

const char *const ada_keywords[] = {
    "abort",    "abs",     "abstract",  "accept",    "access",    "aliased",   "all",     "and",        "array",
    "at",       "begin",   "body",      "case",      "constant",  "declare",   "delay",   "delta",      "digits",
    "do",       "else",    "elsif",     "end",       "entry",     "exception", "exit",    "for",        "function",
    "generic",  "goto",    "if",        "in",        "interface", "is",        "limited", "loop",       "mod",
    "new",      "not",     "null",      "of",        "or",        "others",    "out",     "overriding", "package",
    "parallel", "pragma",  "private",   "procedure", "protected", "raise",     "range",   "record",     "rem",
    "renames",  "requeue", "return",    "reverse",   "select",    "separate",  "some",    "subtype",    "synchronized",
    "tagged",   "task",    "terminate", "then",      "type",      "until",     "use",     "when",       "while",
    "with",     "xor",     NULL};
bool ada_reserved(StrView name) {
    for (size_t i = 0; ada_keywords[i]; i++)
        if (sv_eq_ignore_ascii_case(name, sv_from_cstr(ada_keywords[i]))) return true;
    return false;
}
const char *ada_kind_word(DeclKind k) {
    switch (k) {
        case DK_PACKAGE: return "package";
        case DK_INSTANCE: return "package";
        case DK_PROCEDURE: return "procedure";
        case DK_FUNCTION: return "function";
        case DK_ENTRY: return "entry";
        case DK_TASK: return "task";
        case DK_PROTECTED: return "protected";
        case DK_TYPE: return "type";
        case DK_SUBTYPE: return "subtype";
        case DK_COMPONENT: return "component";
        case DK_OBJECT: return "object";
        case DK_CONSTANT: return "constant";
        case DK_EXCEPTION: return "exception";
        case DK_VALUE: return "value";
    }
    return "";
}

static void push_token(Arena *a, Tokens *out, int *prev, const char *s, size_t line_start, int line, TokenKind kind,
                       size_t start, size_t end) {
    Token t = {kind, sv_make(s + start, end - start), start, line, (int)(start - line_start)};
    if (ada_code_token(t)) *prev = (int)out->len;
    arena_push(a, out, t);
}
Tokens ada_lex(Arena *a, StrView source) {
    const char *s = source.ptr;
    size_t n = source.len, line_start = 0;
    int line = 0, prev_sig = -1;
    Tokens out = {0};
    out.cap = source.len / 4 + 16;
    out.items = arena_alloc(a, xmul(out.cap, sizeof(Token)));
    size_t i = 0;
    while (i < n) {
        const unsigned char c = (unsigned char)(s[i]);
        if (c == '\n') {
            push_token(a, &out, &prev_sig, s, line_start, line, TK_NEWLINE, i, i + 1);
            line++;
            line_start = i + 1;
            i++;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            i++;
            continue;
        }
        if (c == '-' && i + 1 < n && s[i + 1] == '-') {
            size_t j = i;
            while (j < n && s[j] != '\n')
                j++;
            size_t e = j;
            while (e > i && (s[e - 1] == '\r' || s[e - 1] == ' ' || s[e - 1] == '\t'))
                e--;
            push_token(a, &out, &prev_sig, s, line_start, line, TK_COMMENT, i, e);
            i = j;
            continue;
        }
        if (isalpha(c) || c >= 0x80 || c == '_') {
            size_t j = i + 1;
            while (j < n && ada_ident_char((unsigned char)(s[j])))
                j++;
            push_token(a, &out, &prev_sig, s, line_start, line, TK_IDENT, i, j);
            i = j;
            continue;
        }
        if (isdigit(c)) {
            size_t j = i;
            while (j < n && (isdigit((unsigned char)(s[j])) || s[j] == '_'))
                j++;
            if (j < n && (s[j] == '#' || s[j] == ':') && j + 1 < n && isxdigit((unsigned char)(s[j + 1]))) {
                const char mark = s[j];
                size_t k = j + 1;
                while (k < n && (isxdigit((unsigned char)(s[k])) || s[k] == '_' || s[k] == '.'))
                    k++;
                if (k < n && s[k] == mark) j = k + 1;
            } else if (j + 1 < n && s[j] == '.' && isdigit((unsigned char)(s[j + 1]))) {
                j++;
                while (j < n && (isdigit((unsigned char)(s[j])) || s[j] == '_'))
                    j++;
            }
            if (j < n && (s[j] == 'e' || s[j] == 'E')) {
                size_t k = j + 1;
                if (k < n && (s[k] == '+' || s[k] == '-')) k++;
                if (k < n && isdigit((unsigned char)(s[k]))) {
                    while (k < n && (isdigit((unsigned char)(s[k])) || s[k] == '_'))
                        k++;
                    j = k;
                }
            }
            push_token(a, &out, &prev_sig, s, line_start, line, TK_NUMBER, i, j);
            i = j;
            continue;
        }
        if (c == '"') {
            size_t j = i + 1;
            while (j < n && s[j] != '\n') {
                if (s[j] == '"') {
                    if (j + 1 < n && s[j + 1] == '"') {
                        j += 2;
                        continue;
                    }
                    j++;
                    break;
                }
                j++;
            }
            push_token(a, &out, &prev_sig, s, line_start, line, TK_STRING, i, j);
            i = j;
            continue;
        }
        if (c == '\'') {
            // A tick (X'Image, T'(...)) after a name, `)`, `]` or `all`; else a character literal.
            bool tick = false;
            if (prev_sig >= 0) {
                const Token p = out.items[(size_t)prev_sig];
                if (p.kind == TK_IDENT) {

                    tick = !ada_reserved(p.text) || sv_eq_ignore_ascii_case(p.text, SV_LIT("all"));
                } else if (sv_eq_cstr(p.text, ")") || sv_eq_cstr(p.text, "]")) {
                    tick = true;
                }
            }
            if (!tick && i + 2 < n) {
                size_t j = i + 2;
                if ((unsigned char)(s[i + 1]) >= 0x80) {
                    while (j < n && ((unsigned char)(s[j]) & 0xC0) == 0x80)
                        j++;
                }
                if (j < n && s[j] == '\'') {
                    push_token(a, &out, &prev_sig, s, line_start, line, TK_CHAR, i, j + 1);
                    i = j + 1;
                    continue;
                }
            }
            push_token(a, &out, &prev_sig, s, line_start, line, TK_PUNCT, i, i + 1);
            i++;
            continue;
        }
        if (i + 1 < n) {
            const char d = s[i + 1];
            const bool two = (c == '=' && d == '>') || (c == '.' && d == '.') || (c == '*' && d == '*') ||
                             (c == ':' && d == '=') || (c == '/' && d == '=') || (c == '>' && d == '=') ||
                             (c == '<' && d == '=') || (c == '<' && d == '<') || (c == '>' && d == '>') ||
                             (c == '<' && d == '>');
            if (two) {
                push_token(a, &out, &prev_sig, s, line_start, line, TK_PUNCT, i, i + 2);
                i += 2;
                continue;
            }
        }
        push_token(a, &out, &prev_sig, s, line_start, line, TK_PUNCT, i, i + 1);
        i++;
    }
    return out;
}
