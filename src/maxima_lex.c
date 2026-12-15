#include "maxima_lex.h"

#include <ctype.h>

bool mx_lex_is_name_char(char c) {
    const unsigned char u = (unsigned char)c;
    // Bytes above ASCII are part of a name: Maxima's `alphabetp` accepts
    // whatever the host Lisp calls a letter, which on a Unicode-capable
    // build includes accented names, and a UTF-8 continuation byte must
    // never split an identifier in half here.
    if (u >= 0x80) return true;
    return isalnum(u) != 0 || c == '_' || c == '%';
}

bool mx_lex_is_name_start(char c) {
    const unsigned char u = (unsigned char)c;
    if (u >= 0x80) return true;
    return isalpha(u) != 0 || c == '_' || c == '%';
}

// Maxima's own lbp/rbp, read out of a live image (`(get '$+ 'lbp)`) and
// written down. Longest spelling first within a shared prefix, since the
// lexer matches greedily: `::=` must beat `::`, which must beat `:`.
static const MxLexOperator operators[] = {
    {"::=", 180, 20, 0, false},  // macro definition
    {":=", 180, 20, 0, false},   // function definition
    {"::", 180, 20, 0, false},   // assign to the value of the left side
    {":", 180, 20, 0, false},    // assignment
    {"!!", 160, 0, 0, true},     // double factorial
    {"!", 160, 0, 0, true},      // factorial
    {"^^", 140, 139, 0, false},  // non-commutative exponent
    {"**", 140, 139, 0, false},  // exponent, FORTRAN spelling
    {"^", 140, 139, 0, false},   // exponent (right-associative: rbp < lbp)
    {".", 130, 129, 0, false},   // non-commutative product
    {"*", 120, 120, 0, false},
    {"/", 120, 120, 0, false},
    // Prefix `+`/`-` bind at 134 -- tighter than `*` (120), looser than
    // `^` (140), which is why `-x^2` is `-(x^2)` and `-a*b` is `(-a)*b`.
    {"+", 100, 100, 134, false},
    {"-", 100, 100, 134, false},
    {"->", 80, 80, 0, false},  // used by pattern-matching packages
    {"<=", 80, 80, 0, false},
    {">=", 80, 80, 0, false},
    {"#", 80, 80, 0, false},  // not equal
    {"<", 80, 80, 0, false},
    {">", 80, 80, 0, false},
    {"=", 80, 80, 0, false},  // an equation, not an assignment
    {"not", 0, 0, 70, false},
    {"and", 65, 65, 0, false},
    {"or", 60, 60, 0, false},
    {"@", 200, 201, 0, false},  // a defstruct field
};

const MxLexOperator *mx_lex_operators(size_t *count) {
    *count = sizeof(operators) / sizeof(operators[0]);
    return operators;
}

const MxLexOperator *mx_lex_find_operator(StrView text) {
    for (size_t i = 0; i < sizeof(operators) / sizeof(operators[0]); ++i)
        if (sv_eq(text, sv_from_cstr(operators[i].text))) return &operators[i];
    return NULL;
}

typedef struct Keyword {
    const char *text;
    MxLexKind kind;
} Keyword;

// Maxima is case-sensitive, so these exact spellings and no others.
// `and`/`or`/`not` are operators rather than keywords and live in
// kOperators instead.
static const Keyword keywords[] = {
    {"if", MX_LEX_IF},         {"then", MX_LEX_THEN}, {"else", MX_LEX_ELSE},
    {"elseif", MX_LEX_ELSEIF}, {"for", MX_LEX_FOR},   {"from", MX_LEX_FROM},
    {"step", MX_LEX_STEP},     {"next", MX_LEX_NEXT}, {"thru", MX_LEX_THRU},
    {"while", MX_LEX_WHILE},   {"unless", MX_LEX_UNLESS}, {"do", MX_LEX_DO},
};

typedef struct Lexer {
    const StrView *lines, *user_ops;
    size_t line_count, user_count;
    int line, col;
    bool collect_comments, collect_errors;
    MxLexResult *result;
} Lexer;

static bool at_end(const Lexer *lexer) { return (size_t)lexer->line >= lexer->line_count; }

static char raw_peek(const Lexer *lexer, size_t ahead) {
    if (at_end(lexer)) return '\0';
    const StrView line = lexer->lines[lexer->line];
    const size_t index = (size_t)lexer->col + ahead;
    return index < line.len ? line.ptr[index] : '\n';
}

static void raw_advance(Lexer *lexer) {
    if (at_end(lexer)) return;
    if ((size_t)lexer->col >= lexer->lines[lexer->line].len) {
        ++lexer->line;
        lexer->col = 0;
    } else {
        ++lexer->col;
    }
}

// Maxima removes a backslash followed by a newline before tokenization.
static void sync_lines(Lexer *lexer) {
    while (!at_end(lexer) && raw_peek(lexer, 0) == '\\' && raw_peek(lexer, 1) == '\n') {
        raw_advance(lexer);
        raw_advance(lexer);
    }
}

static MxLexRange here(Lexer *lexer) {
    sync_lines(lexer);
    return (MxLexRange){lexer->line, lexer->col, lexer->line, lexer->col};
}

static char peek(Lexer *lexer, size_t ahead) {
    sync_lines(lexer);
    return raw_peek(lexer, ahead);
}

static void advance(Lexer *lexer) {
    sync_lines(lexer);
    raw_advance(lexer);
}

static void error(Lexer *lexer, MxLexRange range, StrView code, StrView message) {
    if (lexer->collect_errors) array_push(&lexer->result->errors, ((MxLexError){range, code, message}));
}

static StrView keep_text(Lexer *lexer, StrView text) {
    if (!text.len) return (StrView){0};
    return sv_make(arena_strndup(&lexer->result->text, text.ptr, text.len), text.len);
}

static MxLexToken make(Lexer *lexer, MxLexKind kind, MxLexRange range, StrView text) {
    range.end_line = lexer->line;
    range.end_col = lexer->col;
    return (MxLexToken){kind, keep_text(lexer, text), range, false};
}

static MxLexToken finish(Lexer *lexer, MxLexKind kind, MxLexRange range, Str *text) {
    const MxLexToken token = make(lexer, kind, range, str_view(text));
    str_free(text);
    return token;
}

// Maxima's reader counts nested comment delimiters.
static void read_comment(Lexer *lexer) {
    const MxLexRange start = here(lexer);
    Str text = {0};
    int depth = 0;
    while (!at_end(lexer)) {
        const char c = peek(lexer, 0);
        if (c == '/' && peek(lexer, 1) == '*') {
            depth++;
            str_append(&text, SV_LIT("/*"));
            advance(lexer);
            advance(lexer);
            continue;
        }
        if (c == '*' && peek(lexer, 1) == '/') {
            depth--;
            str_append(&text, SV_LIT("*/"));
            advance(lexer);
            advance(lexer);
            if (depth == 0) break;
            continue;
        }
        str_push(&text, c);
        advance(lexer);
    }
    MxLexRange range = start;
    range.end_line = lexer->line;
    range.end_col = lexer->col;
    if (depth != 0) {
        error(lexer, range, SV_LIT("unterminated-comment"), SV_LIT("This comment is never closed (`*/` is missing)."));
    }
    if (lexer->collect_comments)
        array_push(&lexer->result->comments, ((MxLexComment){keep_text(lexer, str_view(&text)), range}));
    str_free(&text);
}

static void skip_trivia(Lexer *lexer) {
    while (!at_end(lexer)) {
        const char c = peek(lexer, 0);
        // Form feed and vertical tab are whitespace to Maxima's own
        // reader, and a page break between sections is ordinary
        // house style in the shipped packages (ode2.mac has four).
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v') {
            advance(lexer);
            continue;
        }
        // A backslash at end of line joins it to the next one and
        // produces no token of its own: `[ \` then `"a", \` is a
        // two-element list, not a list with two stray names in it.
        if (c == '\\' && peek(lexer, 1) == '\n') {
            advance(lexer);
            advance(lexer);
            continue;
        }
        if (c == '/' && peek(lexer, 1) == '*') {
            read_comment(lexer);
            continue;
        }
        return;
    }
}

static bool matches_ahead(Lexer *lexer, StrView text) {
    for (size_t i = 0; i < text.len; ++i)
        if (peek(lexer, i) != text.ptr[i]) return false;
    return true;
}

static MxLexToken read_string(Lexer *lexer, MxLexRange start) {
    advance(lexer);  // the opening quote
    Str value = {0};
    bool closed = false;
    while (!at_end(lexer)) {
        const char c = peek(lexer, 0);
        if (c == '\\') {
            advance(lexer);
            if (at_end(lexer)) break;
            // Maxima's `scan-string` takes the next character
            // literally, whatever it is -- there is no \n escape,
            // and a backslash before a newline continues the string.
            str_push(&value, peek(lexer, 0));
            advance(lexer);
            continue;
        }
        if (c == '"') {
            advance(lexer);
            closed = true;
            break;
        }
        str_push(&value, c);
        advance(lexer);
    }
    MxLexToken t = finish(lexer, MX_LEX_STR, start, &value);
    if (!closed) {
        t.unterminated = true;
        error(lexer, t.range, SV_LIT("unterminated-string"), SV_LIT("This string is never closed (a `\"` is missing)."));
    }
    return t;
}

static MxLexToken read_lisp_name(Lexer *lexer, MxLexRange start) {
    Str text = {0};
    str_push(&text, '?');
    advance(lexer);
    if (peek(lexer, 0) == '"') {
        const MxLexToken str = read_string(lexer, here(lexer));
        str_push(&text, '"');
        str_append(&text, str.text);
        str_push(&text, '"');
        return finish(lexer, MX_LEX_LISP, start, &text);
    }
    if (peek(lexer, 0) == ':') {
        str_push(&text, ':');
        advance(lexer);
    }
    // Maxima's `scan-token` reads at least one character after the
    // `?`, whatever it is, and only then starts testing: `?princ('?
    // in\ )` in the integral-equations package really does name the
    // Lisp symbol `| in |`, space and all.
    bool first = true;
    while (!at_end(lexer)) {
        const char c = peek(lexer, 0);
        if (!first && !(mx_lex_is_name_char(c) || c == '-' || c == '\\')) break;
        if (c == '\n') break;
        if (c == '\\') {
            advance(lexer);
            if (at_end(lexer)) break;
        }
        str_push(&text, peek(lexer, 0));
        advance(lexer);
        first = false;
    }
    return finish(lexer, MX_LEX_LISP, start, &text);
}

static MxLexToken read_number(Lexer *lexer, MxLexRange start) {
    Str text = {0};
    while (isdigit((unsigned char)peek(lexer, 0)) != 0) {
        str_push(&text, peek(lexer, 0));
        advance(lexer);
    }
    if (peek(lexer, 0) == '.') {
        str_push(&text, '.');
        advance(lexer);
        while (isdigit((unsigned char)peek(lexer, 0)) != 0) {
            str_push(&text, peek(lexer, 0));
            advance(lexer);
        }
    }
    // Maxima's exponent markers: `e`/`d`/`s`/`l`/`f` are floats of
    // various host precisions and `b` is a bigfloat. All of them take
    // an optional sign and at least one digit.
    const char marker = peek(lexer, 0);
    const bool is_marker = marker == 'e' || marker == 'E' || marker == 'b' || marker == 'B' || marker == 'd' ||
                           marker == 'D' || marker == 's' || marker == 'S' || marker == 'l' || marker == 'L' ||
                           marker == 'f' || marker == 'F';
    if (is_marker) {
        const size_t sign_at = (peek(lexer, 1) == '+' || peek(lexer, 1) == '-') ? 1 : 0;
        if (isdigit((unsigned char)peek(lexer, 1 + sign_at)) != 0) {
            str_push(&text, marker);
            advance(lexer);
            if (sign_at != 0) {
                str_push(&text, peek(lexer, 0));
                advance(lexer);
            }
            while (isdigit((unsigned char)peek(lexer, 0)) != 0) {
                str_push(&text, peek(lexer, 0));
                advance(lexer);
            }
        }
    }
    return finish(lexer, MX_LEX_NUM, start, &text);
}

static MxLexToken read_name(Lexer *lexer, MxLexRange start) {
    Str text = {0};
    while (!at_end(lexer)) {
        const char c = peek(lexer, 0);
        if (c == '\\') {
            // A backslash makes the next character part of the name,
            // which is how a Maxima name can contain a space or a
            // `+`. The escape itself is not part of the name -- and
            // a backslash at end of line is a continuation, so
            // `ab\` + `cd` is the single name `abcd`.
            if (peek(lexer, 1) == '\n') {
                advance(lexer);
                advance(lexer);
                continue;
            }
            advance(lexer);
            if (at_end(lexer)) break;
            str_push(&text, peek(lexer, 0));
            advance(lexer);
            continue;
        }
        if (!mx_lex_is_name_char(c)) break;
        str_push(&text, c);
        advance(lexer);
    }
    const StrView name = str_view(&text);
    for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); ++i)
        if (sv_eq(name, sv_from_cstr(keywords[i].text))) return finish(lexer, keywords[i].kind, start, &text);
    const MxLexOperator *op = mx_lex_find_operator(name);
    return finish(lexer, op && mx_lex_is_name_start(op->text[0]) ? MX_LEX_OP : MX_LEX_IDENT, start, &text);
}

static MxLexToken next_token(Lexer *lexer) {
    const MxLexRange start = here(lexer);
    const char c = peek(lexer, 0);

    if (c == '"') return read_string(lexer, start);
    if (c == '?') return read_lisp_name(lexer, start);
    if (isdigit((unsigned char)c) != 0) return read_number(lexer, start);
    // A dot that a digit follows is the start of a number, not the
    // non-commutative product: `2.3.4` lexes as `2.3` then `.4`,
    // which is exactly why Maxima rejects it.
    if (c == '.' && isdigit((unsigned char)peek(lexer, 1)) != 0) return read_number(lexer, start);
    if (mx_lex_is_name_start(c) || c == '\\') return read_name(lexer, start);

    switch (c) {
        case '(': advance(lexer); return make(lexer, MX_LEX_LPAREN, start, SV_LIT("("));
        case ')': advance(lexer); return make(lexer, MX_LEX_RPAREN, start, SV_LIT(")"));
        case '[': advance(lexer); return make(lexer, MX_LEX_LBRACKET, start, SV_LIT("["));
        case ']': advance(lexer); return make(lexer, MX_LEX_RBRACKET, start, SV_LIT("]"));
        case '{': advance(lexer); return make(lexer, MX_LEX_LBRACE, start, SV_LIT("{"));
        case '}': advance(lexer); return make(lexer, MX_LEX_RBRACE, start, SV_LIT("}"));
        case ',': advance(lexer); return make(lexer, MX_LEX_COMMA, start, SV_LIT(","));
        case ';': advance(lexer); return make(lexer, MX_LEX_SEMI, start, SV_LIT(";"));
        case '$': advance(lexer); return make(lexer, MX_LEX_DOLLAR, start, SV_LIT("$"));
        case '\'':
            advance(lexer);
            if (peek(lexer, 0) == '\'') {
                advance(lexer);
                return make(lexer, MX_LEX_QUOTE_EVAL, start, SV_LIT("''"));
            }
            return make(lexer, MX_LEX_QUOTE, start, SV_LIT("'"));
        default: break;
    }

    // `&&` tags the statement that follows with a name. It is not an
    // operator (Maxima gives it a left binding power of -1, the same
    // as a terminator); mread-raw handles it itself, and so does
    // ParseStatement below.
    if (c == '&' && peek(lexer, 1) == '&') {
        advance(lexer);
        advance(lexer);
        return make(lexer, MX_LEX_LABEL, start, SV_LIT("&&"));
    }
    // What this file declared for itself beats the built-in table, and
    // longest match wins within each: `@@` is one operator where
    // something said so, and two `@`s otherwise.
    StrView best = {0};
    for (size_t i = 0; i < lexer->user_count; ++i) {
        const StrView text = lexer->user_ops[i];
        if (text.len > best.len && !mx_lex_is_name_start(text.ptr[0]) && matches_ahead(lexer, text)) best = text;
    }
    if (best.len) {
        for (size_t i = 0; i < best.len; ++i) advance(lexer);
        return make(lexer, MX_LEX_OP, start, best);
    }
    for (size_t i = 0; i < sizeof(operators) / sizeof(operators[0]); ++i) {
        const StrView text = sv_from_cstr(operators[i].text);
        if (!mx_lex_is_name_start(text.ptr[0]) && matches_ahead(lexer, text)) {
            for (size_t j = 0; j < text.len; ++j) advance(lexer);
            return make(lexer, MX_LEX_OP, start, text);
        }
    }

    // Anything else is a character Maxima's reader would not accept
    // here. Emit it as a one-character operator token so the parser
    // can report it in context rather than the lexer guessing.
    advance(lexer);
    return make(lexer, MX_LEX_OP, start, sv_make(&c, 1));
}

void mx_lex_free(MxLexResult *result) {
    array_free(&result->tokens);
    array_free(&result->comments);
    array_free(&result->errors);
    arena_free(&result->text);
}

void mx_lex(const StrView *lines, size_t line_count, const StrView *user_ops, size_t operator_count,
            bool collect_comments, bool collect_errors, MxLexResult *out) {
    MxLexResult result = {0};
    arena_init(&result.text);
    Lexer lexer = {lines, user_ops, line_count, operator_count, 0, 0, collect_comments, collect_errors, &result};
    while (true) {
        skip_trivia(&lexer);
        if (at_end(&lexer)) break;
        const MxLexToken token = next_token(&lexer);
        array_push(&result.tokens, token);
    }
    array_push(&result.tokens, ((MxLexToken){.kind = MX_LEX_END, .range = here(&lexer)}));
    mx_lex_free(out);
    *out = result;
}
