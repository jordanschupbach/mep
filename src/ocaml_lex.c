// Shared tokenization for the OCaml formatter and language server.
#include "ocaml_lex.h"

#include <ctype.h>
#include <string.h>

static bool is_symbol(char c) { return c != 0 && strchr("!$%&*+-./:<=>?@^|~", c) != NULL; }
static bool is_id_start(unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80; }
static bool is_id_char(unsigned char c) { return is_id_start(c) || (c >= '0' && c <= '9') || c == '\''; }
static bool is_lower(unsigned char c) { return (c >= 'a' && c <= 'z') || c == '_'; }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }

static bool is_keyword(StrView word) {
    static const char *const keywords[] = {
        "and", "as", "assert", "asr", "begin", "class", "constraint", "do", "done", "downto", "else", "end",
        "exception", "external", "for", "fun", "function", "functor", "if", "in", "include", "inherit",
        "initializer", "land", "lazy", "let", "lor", "lsl", "lsr", "lxor", "match", "method", "mod", "module",
        "mutable", "new", "nonrec", "object", "of", "open", "or", "private", "rec", "sig", "struct", "then", "to",
        "try", "type", "val", "virtual", "when", "while", "with"
    };
    for (size_t i = 0; i < sizeof keywords / sizeof *keywords; ++i) {
        if (sv_eq_cstr(word, keywords[i])) return true;
    }
    return false;
}

typedef struct Lexer {
    StrView source;
    size_t pos, line_start;
    int line;
} Lexer;

static char at(const Lexer *lexer, size_t k) { return k < lexer->source.len ? lexer->source.ptr[k] : '\0'; }
static void newline(Lexer *lexer) { lexer->line++; lexer->line_start = lexer->pos + 1; }
// Advances over lexer->source.ptr[lexer->pos] (tracking lines).
static void step(Lexer *lexer) {
    if (lexer->source.ptr[lexer->pos] == '\n') newline(lexer);
    lexer->pos++;
}

// "..." starting at lexer->pos (on the quote). False when unterminated.
static bool skip_string(Lexer *lexer) {
    step(lexer);
    while (lexer->pos < lexer->source.len) {
        const char c = lexer->source.ptr[lexer->pos];
        if (c == '\\' && lexer->pos + 1 < lexer->source.len) { step(lexer); step(lexer); continue; }
        if (c == '"') { lexer->pos++; return true; }
        step(lexer);
    }
    return false;
}

// {id|...|id} at lexer->pos (on the brace), when it is one: the id's length (or -1).
static int quoted_id(const Lexer *lexer, size_t k) {
    if (at(lexer, k) != '{') return -1;
    size_t j = k + 1;
    if (at(lexer, j) == '%') {  // {%ext|...|} and {%ext id|...|id}
        j++;
        if (at(lexer, j) == '%') j++;
        const size_t name = j;
        while (is_id_char((unsigned char)at(lexer, j)) || at(lexer, j) == '.') j++;
        if (j == name) return -1;
        if (at(lexer, j) == ' ') {
            j++;
            while (is_lower((unsigned char)at(lexer, j))) j++;
        }
        return at(lexer, j) == '|' ? (int)(j - k) : -1;
    }
    while (is_lower((unsigned char)at(lexer, j))) j++;
    return at(lexer, j) == '|' ? (int)(j - k) : -1;
}

static bool skip_quoted(Lexer *lexer) {
    // The delimiter id: after the last space (or after `{`) up to `|`.
    const size_t open = lexer->pos;
    while (lexer->source.ptr[lexer->pos] != '|') lexer->pos++;
    size_t idb = lexer->pos;
    while (idb > open + 1 && is_lower((unsigned char)(lexer->source.ptr[idb - 1]))) idb--;
    if (idb > open + 1 && lexer->source.ptr[idb - 1] != ' ' && lexer->source.ptr[idb - 1] != '{') idb = lexer->pos;  // {%ext|: no id
    const StrView id = sv_sub(lexer->source, idb, lexer->pos - idb);
    lexer->pos++;
    while (lexer->pos < lexer->source.len) {
        if (at(lexer, lexer->pos) == '|' && at(lexer, lexer->pos + 1 + id.len) == '}' &&
            sv_eq(sv_sub(lexer->source, lexer->pos + 1, id.len), id)) {
            lexer->pos += id.len + 2;
            return true;
        }
        step(lexer);
    }
    return false;
}

static bool skip_comment(Lexer *lexer) {
    int depth = 0;
    while (lexer->pos < lexer->source.len) {
        const char c = lexer->source.ptr[lexer->pos];
        if (c == '(' && at(lexer, lexer->pos + 1) == '*') { depth++; lexer->pos += 2; continue; }
        if (c == '*' && at(lexer, lexer->pos + 1) == ')') {
            lexer->pos += 2;
            if (--depth == 0) return true;
            continue;
        }
        if (c == '"') {
            const Lexer saved = *lexer;
            if (!skip_string(lexer)) {
                *lexer = saved;
                step(lexer);
            }
            continue;
        }
        if (c == '{' && quoted_id(lexer, lexer->pos) > 0) {
            const Lexer saved = *lexer;
            if (!skip_quoted(lexer)) {
                *lexer = saved;
                step(lexer);
            }
            continue;
        }
        if (c == '\'' && at(lexer, lexer->pos + 1) == '"' && at(lexer, lexer->pos + 2) == '\'') { lexer->pos += 3; continue; }
        if (c == '\'' && at(lexer, lexer->pos + 1) == '\\' && at(lexer, lexer->pos + 2) == '"' && at(lexer, lexer->pos + 3) == '\'') { lexer->pos += 4; continue; }
        step(lexer);
    }
    return false;
}

// A char literal at lexer->pos (on the quote): its length, or 0 when this is a type variable / quote.
static size_t char_length(const Lexer *lexer) {
    if (at(lexer, lexer->pos + 1) == '\\') {
        // Past the escaped character itself: '\'' and '\\' close on the next quote.
        for (size_t k = lexer->pos + 3; k < lexer->pos + 14 && k < lexer->source.len; k++) {
            if (lexer->source.ptr[k] == '\'') return k + 1 - lexer->pos;
            if (lexer->source.ptr[k] == '\n') return 0;
        }
        return 0;
    }
    if (at(lexer, lexer->pos + 1) != '\0' && at(lexer, lexer->pos + 1) != '\n' && at(lexer, lexer->pos + 2) == '\'') return 3;
    // A UTF-8 character between quotes ('é' is not OCaml, but lex it as one token).
    const unsigned char b = (unsigned char)at(lexer, lexer->pos + 1);
    if (b >= 0xC0) {
        size_t n = b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : 2;
        if (at(lexer, lexer->pos + 1 + n) == '\'') return n + 2;
    }
    return 0;
}

static void skip_digits(Lexer *lexer, bool based) {
    char c = at(lexer, lexer->pos);
    while (c == '_' || (based ? isxdigit((unsigned char)c) : is_digit(c))) {
        c = at(lexer, ++lexer->pos);
    }
}

static void skip_number(Lexer *lexer, char first, char next) {
    bool based = first == '0' && (next == 'x' || next == 'X' || next == 'o' ||
                                  next == 'O' || next == 'b' || next == 'B');
    if (based) lexer->pos += 2;
    skip_digits(lexer, based);
    if (at(lexer, lexer->pos) == '.') {
        ++lexer->pos;
        skip_digits(lexer, based);
    }

    char exponent = at(lexer, lexer->pos);
    char sign = at(lexer, lexer->pos + 1);
    bool valid_exponent = based ? exponent == 'p' || exponent == 'P' : exponent == 'e' || exponent == 'E';
    if (valid_exponent && (is_digit(sign) ||
                           ((sign == '+' || sign == '-') && is_digit(at(lexer, lexer->pos + 2))))) {
        lexer->pos += 2;
        skip_digits(lexer, false);
    }
    if (isalpha((unsigned char)at(lexer, lexer->pos))) ++lexer->pos;
}

static bool lex_one(Lexer *lexer, OcamlToken *t, const char **error) {
    const char c = lexer->source.ptr[lexer->pos];
    const char n = at(lexer, lexer->pos + 1);
    if (c == '(' && n == '*') {
        t->kind = OCAML_TOKEN_COMMENT;
        if (!skip_comment(lexer)) { *error = "unterminated comment"; return false; }
        return true;
    }
    if (c == '"') {
        t->kind = OCAML_TOKEN_STRING;
        if (!skip_string(lexer)) { *error = "unterminated string"; return false; }
        return true;
    }
    if (c == '{' && quoted_id(lexer, lexer->pos) > 0) {
        t->kind = OCAML_TOKEN_QSTRING;
        if (!skip_quoted(lexer)) { *error = "unterminated quoted string"; return false; }
        return true;
    }
    if (c == '#' && lexer->pos == lexer->line_start && (isalpha((unsigned char)n) || is_digit(n) ||
                                         (n == ' ' && is_digit(at(lexer, lexer->pos + 2))))) {
        t->kind = OCAML_TOKEN_DIRECTIVE;
        while (lexer->pos < lexer->source.len && lexer->source.ptr[lexer->pos] != '\n') lexer->pos++;
        while (lexer->pos > t->begin && (lexer->source.ptr[lexer->pos - 1] == ' ' || lexer->source.ptr[lexer->pos - 1] == '\t' || lexer->source.ptr[lexer->pos - 1] == '\r')) lexer->pos--;
        return true;
    }
    if (c == '\'') {
        const size_t len = char_length(lexer);
        if (len) {
            t->kind = OCAML_TOKEN_CHAR;
            lexer->pos += len;
            return true;
        }
        if (is_id_start((unsigned char)n)) {
            t->kind = OCAML_TOKEN_TYVAR;
            lexer->pos++;
            while (is_id_char((unsigned char)at(lexer, lexer->pos))) lexer->pos++;
            return true;
        }
        t->kind = OCAML_TOKEN_PUNCT;
        lexer->pos++;
        return true;
    }
    if (c == '`' && is_id_start((unsigned char)n)) {
        t->kind = OCAML_TOKEN_TAG;
        lexer->pos++;
        while (is_id_char((unsigned char)at(lexer, lexer->pos))) lexer->pos++;
        return true;
    }
    if (is_digit(c)) {
        t->kind = OCAML_TOKEN_NUMBER;
        skip_number(lexer, c, n);
        return true;
    }
    if (is_id_start((unsigned char)c)) {
        while (is_id_char((unsigned char)at(lexer, lexer->pos))) lexer->pos++;
        const StrView word = sv_sub(lexer->source, t->begin, lexer->pos - t->begin);
        if (sv_eq_cstr(word, "true") || sv_eq_cstr(word, "false")) {
            t->kind = OCAML_TOKEN_IDENT;
        } else if (is_keyword(word)) {
            t->kind = OCAML_TOKEN_KEYWORD;
            // Binding operators: let* let+ and* ...
            if ((sv_eq_cstr(word, "let") || sv_eq_cstr(word, "and")) && at(lexer, lexer->pos) != '\0' && strchr("$&*+-/<=>@^|", at(lexer, lexer->pos))) {
                while (is_symbol(at(lexer, lexer->pos)) && at(lexer, lexer->pos) != '.' ) lexer->pos++;
            }
        } else {
            t->kind = (c >= 'A' && c <= 'Z') ? OCAML_TOKEN_UIDENT : OCAML_TOKEN_IDENT;
        }
        return true;
    }
    if ((c == '~' || c == '?') && is_lower((unsigned char)n)) {
        t->kind = OCAML_TOKEN_LABEL;
        lexer->pos++;
        while (is_id_char((unsigned char)at(lexer, lexer->pos))) lexer->pos++;
        if (at(lexer, lexer->pos) == ':') lexer->pos++;  // OCaml's LABEL / OPTLABEL token takes the colon whatever follows
        return true;
    }
    // Punctuation.
    static const char *const kPunct[] = {"[@@@", "[@@", "[%%", "[@", "[%", "[|", "[<", "[>", "{<", ">}", "|]",
                                         ";;", "(", ")", "[", "]", "{", "}", ",", ";"};
    for (size_t k = 0; k < sizeof kPunct / sizeof *kPunct; ++k) {
        StrView punct = sv_from_cstr(kPunct[k]);
        if (sv_starts_with(sv_tail(lexer->source, lexer->pos), punct)) {
            t->kind = OCAML_TOKEN_PUNCT;
            lexer->pos += punct.len;
            return true;
        }
    }
    if (is_symbol(c) || c == '#') {
        t->kind = OCAML_TOKEN_OP;
        if (c == ':') {
            lexer->pos += (n == ':' || n == '=' || n == '>') ? 2 : 1;
            return true;
        }
        if (c == '.') {
            if (n == '.') { lexer->pos += 2; return true; }
            lexer->pos++;
            if (is_symbol(n) || n == '#') while (is_symbol(at(lexer, lexer->pos)) || at(lexer, lexer->pos) == '#') lexer->pos++;  // .%{ .+( dot operators
            return true;
        }
        // Maximal munch, as OCaml's lexer does (`+.`, `|>`, `>>=`, `##`): a boundary inside
        // one of its operators would let the spacing pass split it.
        lexer->pos++;
        while (is_symbol(at(lexer, lexer->pos)) || at(lexer, lexer->pos) == '#') lexer->pos++;
        return true;
    }
    // Anything else (stray bytes): one token per byte.
    t->kind = OCAML_TOKEN_PUNCT;
    lexer->pos++;
    return true;
}

OcamlLex ocaml_lex(StrView source) {
    OcamlLex result = {0};
    Lexer lexer = {.source = source};
    while (lexer.pos < source.len) {
        char byte = source.ptr[lexer.pos];
        if (byte == '\n') {
            step(&lexer);
            continue;
        }
        if (byte == ' ' || byte == '\t' || byte == '\r' || byte == '\f') {
            ++lexer.pos;
            continue;
        }
        OcamlToken token = {
            .begin = lexer.pos, .line = lexer.line, .col = (int)(lexer.pos - lexer.line_start),
        };
        if (!lex_one(&lexer, &token, &result.error)) {
            result.error_line = token.line + 1;
            break;
        }
        token.end = lexer.pos;
        token.end_line = lexer.line;
        token.text = sv_sub(source, token.begin, token.end - token.begin);
        array_push(&result.tokens, token);
    }
    return result;
}

void ocaml_lex_free(OcamlLex *result) {
    array_free(&result->tokens);
    result->error = NULL;
    result->error_line = 0;
}
