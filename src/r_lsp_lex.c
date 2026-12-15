#include "r_lsp_lex.h"

#include <ctype.h>

typedef struct {
    const StrView *lines;
    size_t count, line, col;
    bool collect_comments;
    RLexResult result;
} Lexer;

static bool is_name_start(char ch) {
    unsigned char byte = (unsigned char)ch;
    return isalpha(byte) || ch == '.' || byte >= 0x80;
}

static bool is_name_char(char ch) {
    unsigned char byte = (unsigned char)ch;
    return isalnum(byte) || ch == '.' || ch == '_' || byte >= 0x80;
}

static bool is_digit(char ch) {
    return isdigit((unsigned char)ch) != 0;
}

static RLexKind keyword_kind(StrView word) {
    static const struct { const char *name; RLexKind kind; } keywords[] = {
        {"if", R_TOKEN_IF}, {"else", R_TOKEN_ELSE}, {"for", R_TOKEN_FOR}, {"while", R_TOKEN_WHILE},
        {"repeat", R_TOKEN_REPEAT}, {"function", R_TOKEN_FUNCTION}, {"break", R_TOKEN_BREAK},
        {"next", R_TOKEN_NEXT}, {"in", R_TOKEN_IN}, {"TRUE", R_TOKEN_TRUE}, {"FALSE", R_TOKEN_FALSE},
        {"NULL", R_TOKEN_NULL}, {"Inf", R_TOKEN_INF}, {"NaN", R_TOKEN_NAN}, {"NA", R_TOKEN_NA},
        {"NA_integer_", R_TOKEN_NA}, {"NA_real_", R_TOKEN_NA}, {"NA_character_", R_TOKEN_NA},
    };
    for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); ++i) {
        if (sv_eq_cstr(word, keywords[i].name)) return keywords[i].kind;
    }
    return R_TOKEN_IDENT;
}

static RLexRange span(size_t line, size_t start, size_t end) {
    return (RLexRange){(int)line, (int)start, (int)line, (int)end};
}

static void push(Lexer *lexer, RLexKind kind, StrView text, RLexRange range) {
    RLexToken token = {.kind = kind, .text = str_from(text), .range = range};
    array_push(&lexer->result.tokens, token);
}

static void newline(Lexer *lexer) {
    const RLexTokens *tokens = &lexer->result.tokens;
    if (!tokens->len || tokens->items[tokens->len - 1].kind == R_TOKEN_NEWLINE) return;
    size_t line = lexer->line < lexer->count ? lexer->line : lexer->count - 1;
    size_t col = lexer->lines[line].len;
    push(lexer, R_TOKEN_NEWLINE, SV_LIT("\n"), span(line, col, col));
}

static void comment(Lexer *lexer, StrView line) {
    if (lexer->collect_comments) {
        StrView text = sv_tail(line, lexer->col);
        RLexComment item = {
            .text = str_from(text), .range = span(lexer->line, lexer->col, line.len),
            .roxygen = sv_starts_with(text, SV_LIT("#'")),
        };
        array_push(&lexer->result.comments, item);
    }
    lexer->col = line.len;
}

static char unescape(char ch) {
    switch (ch) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case '0': return '\0';
    default: return ch;
    }
}

static void string_body(Lexer *lexer, RLexRange range, StrView terminator, bool raw) {
    Str value = {0};
    bool closed = false;
    while (lexer->line < lexer->count) {
        StrView line = lexer->lines[lexer->line];
        if (lexer->col >= line.len) {
            str_push(&value, '\n');
            ++lexer->line;
            lexer->col = 0;
            continue;
        }

        char ch = line.ptr[lexer->col];
        if (!raw && ch == '\\') {
            if (lexer->col + 1 < line.len) {
                str_push(&value, unescape(line.ptr[lexer->col + 1]));
                lexer->col += 2;
            } else {
                lexer->col = line.len;
            }
            continue;
        }
        if (sv_starts_with(sv_tail(line, lexer->col), terminator)) {
            lexer->col += terminator.len;
            closed = true;
            break;
        }
        str_push(&value, ch);
        ++lexer->col;
    }
    range.end_line = (int)(lexer->line < lexer->count ? lexer->line : lexer->count - 1);
    range.end_col = (int)lexer->col;
    RLexToken token = {.kind = R_TOKEN_STR, .text = value, .range = range, .unterminated = !closed};
    array_push(&lexer->result.tokens, token);
}

static void name(Lexer *lexer, StrView line) {
    size_t start = lexer->col;
    while (lexer->col < line.len && is_name_char(line.ptr[lexer->col])) ++lexer->col;
    if (start == lexer->col) ++lexer->col;
    StrView word = sv_sub(line, start, lexer->col - start);
    RLexKind kind = keyword_kind(word);
    if (sv_eq_cstr(word, "...") || (word.len > 2 && sv_starts_with(word, SV_LIT("..")) && is_digit(word.ptr[2]))) {
        kind = R_TOKEN_DOTS;
    }
    push(lexer, kind, word, span(lexer->line, start, lexer->col));
}

static void raw_string(Lexer *lexer, StrView line) {
    size_t start = lexer->col;
    size_t open_at = start + 2;
    while (open_at < line.len && line.ptr[open_at] == '-') ++open_at;
    char open = open_at < line.len ? line.ptr[open_at] : '(';
    if (open != '(' && open != '[' && open != '{') {
        name(lexer, line);
        return;
    }

    Str terminator = {0};
    str_push(&terminator, open == '(' ? ')' : (open == '[' ? ']' : '}'));
    str_append(&terminator, sv_sub(line, start + 2, open_at - start - 2));
    str_push(&terminator, line.ptr[start + 1]);
    lexer->col = open_at + 1;
    string_body(lexer, span(lexer->line, start, start), str_view(&terminator), true);
    str_free(&terminator);
}

static void scan_delimited(Lexer *lexer, StrView line, char delimiter, RLexKind kind) {
    size_t start = lexer->col;
    size_t end = sv_find_char(line, delimiter, start + 1);
    bool closed = end != SV_NPOS;
    if (!closed) end = line.len;
    size_t next = end + (size_t)closed;
    bool backtick = delimiter == '`';
    StrView text = backtick ? sv_sub(line, start + 1, end - start - 1)
                            : sv_sub(line, start, next - start);
    RLexToken token = {.kind = kind, .text = str_from(text), .range = span(lexer->line, start, next),
                       .backticked = backtick, .unterminated = !closed};
    array_push(&lexer->result.tokens, token);
    lexer->col = next;
}

static void number(Lexer *lexer, StrView line) {
    size_t start = lexer->col, at = start;
    char first = line.ptr[at];
    if (first == '0' && at + 1 < line.len && (line.ptr[at + 1] == 'x' || line.ptr[at + 1] == 'X')) {
        at += 2;
        while (at < line.len && isxdigit((unsigned char)line.ptr[at])) ++at;
    } else {
        while (at < line.len && is_digit(line.ptr[at])) ++at;
        if (at < line.len && line.ptr[at] == '.') {
            ++at;
            while (at < line.len && is_digit(line.ptr[at])) ++at;
        }
        if (at < line.len && (line.ptr[at] == 'e' || line.ptr[at] == 'E')) {
            size_t digit = at + 1;
            if (digit < line.len && (line.ptr[digit] == '+' || line.ptr[digit] == '-')) ++digit;
            if (digit < line.len && is_digit(line.ptr[digit])) {
                at = digit + 1;
                while (at < line.len && is_digit(line.ptr[at])) ++at;
            }
        }
    }
    if (at < line.len && (line.ptr[at] == 'L' || line.ptr[at] == 'i')) ++at;
    push(lexer, R_TOKEN_NUM, sv_sub(line, start, at - start), span(lexer->line, start, at));
    lexer->col = at;
}

static void punct(Lexer *lexer, StrView line) {
    static const struct { const char *text; RLexKind kind; } punctuators[] = {
        {"<<-", R_TOKEN_OP}, {"->>", R_TOKEN_OP}, {":::", R_TOKEN_OP},
        {"<-", R_TOKEN_OP}, {"->", R_TOKEN_OP}, {"<=", R_TOKEN_OP}, {">=", R_TOKEN_OP}, {"==", R_TOKEN_OP},
        {"!=", R_TOKEN_OP}, {"&&", R_TOKEN_OP}, {"||", R_TOKEN_OP}, {"|>", R_TOKEN_OP}, {"::", R_TOKEN_OP},
        {":=", R_TOKEN_OP}, {"**", R_TOKEN_OP}, {"[[", R_TOKEN_DBL_LBRACKET},
        {"(", R_TOKEN_LPAREN}, {")", R_TOKEN_RPAREN}, {"{", R_TOKEN_LBRACE}, {"}", R_TOKEN_RBRACE},
        {"[", R_TOKEN_LBRACKET}, {"]", R_TOKEN_RBRACKET}, {",", R_TOKEN_COMMA}, {";", R_TOKEN_SEMI},
    };
    size_t start = lexer->col;
    StrView tail = sv_tail(line, start);
    if (sv_starts_with(tail, SV_LIT("\\("))) {
        push(lexer, R_TOKEN_FUNCTION, SV_LIT("\\"), span(lexer->line, start, start + 1));
        ++lexer->col;
        return;
    }
    for (size_t i = 0; i < sizeof(punctuators) / sizeof(punctuators[0]); ++i) {
        StrView text = sv_from_cstr(punctuators[i].text);
        if (!sv_starts_with(tail, text)) continue;
        lexer->col += text.len;
        push(lexer, punctuators[i].kind, text, span(lexer->line, start, lexer->col));
        return;
    }
    push(lexer, R_TOKEN_OP, sv_sub(tail, 0, 1), span(lexer->line, start, start + 1));
    ++lexer->col;
}

RLexResult r_lsp_tokenize(const StrView *lines, size_t count, bool collect_comments) {
    const StrView empty_line = SV_LIT("");
    Lexer lexer = {.lines = count ? lines : &empty_line, .count = count ? count : 1,
                   .collect_comments = collect_comments};
    while (lexer.line < lexer.count) {
        StrView line = lexer.lines[lexer.line];
        if (lexer.col >= line.len) {
            newline(&lexer);
            ++lexer.line;
            lexer.col = 0;
            continue;
        }
        char ch = line.ptr[lexer.col];
        char next = lexer.col + 1 < line.len ? line.ptr[lexer.col + 1] : '\0';
        if (isspace((unsigned char)ch)) {
            ++lexer.col;
        } else if (ch == '#') {
            comment(&lexer, line);
        } else if (ch == '"' || ch == '\'') {
            RLexRange range = span(lexer.line, lexer.col, lexer.col);
            ++lexer.col;
            string_body(&lexer, range, sv_make(&ch, 1), false);
        } else if ((ch == 'r' || ch == 'R') && (next == '"' || next == '\'')) {
            raw_string(&lexer, line);
        } else if (ch == '`' || ch == '%') {
            scan_delimited(&lexer, line, ch, ch == '`' ? R_TOKEN_IDENT : R_TOKEN_OP);
        } else if (is_digit(ch) || (ch == '.' && is_digit(next))) {
            number(&lexer, line);
        } else if (is_name_start(ch) || ch == '_') {
            name(&lexer, line);
        } else {
            punct(&lexer, line);
        }
    }
    newline(&lexer);
    push(&lexer, R_TOKEN_END, (StrView){0}, span(lexer.line, lexer.col, lexer.col));
    return lexer.result;
}

void r_lsp_lex_free(RLexResult *result) {
    for (size_t i = 0; i < result->tokens.len; ++i) str_free(&result->tokens.items[i].text);
    for (size_t i = 0; i < result->comments.len; ++i) str_free(&result->comments.items[i].text);
    array_free(&result->tokens);
    array_free(&result->comments);
}

bool r_lsp_range_contains(RLexRange range, int line, int col) {
    if (line < range.line || line > range.end_line) return false;
    if (line == range.line && col < range.col) return false;
    return line != range.end_line || col < range.end_col;
}
