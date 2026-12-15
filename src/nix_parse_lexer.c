// Longest-match scanner following Nix's libexpr lexer rules and locations.
#include "nix_parse_lexer.h"

#include <ctype.h>
#include <errno.h>

#include "base/array.h"
#include "nix_parse_tables.h"

typedef enum State { INITIAL, DEFAULT, STRING, IND_STRING, INPATH, INPATH_SLASH, PATH_START } State;
typedef NixLexToken Token;

typedef struct Lexer {
    Arena *arena;
    StrView source;
    bool pipe_operators;
    size_t pos;
    ARRAY(State) states;
    ARRAY(NixParseComment) comments;
    int begin, end, stash_begin, stash_end;
} Lexer;

static bool is_path_char(unsigned char c) { return isalnum(c) || c == '.' || c == '_' || c == '-' || c == '+'; }

static bool is_id_start(unsigned char c) { return isalpha(c) || c == '_'; }
static bool is_id_char(unsigned char c) { return isalnum(c) || c == '_' || c == '\'' || c == '-'; }
static bool is_uri_char(unsigned char c) { return isalnum(c) || strchr("%/?:@&=+$,-_.!~*'", c) != NULL; }

static const char *const keywords[] = {"if", "then", "else", "assert", "with", "let", "in", "rec", "inherit", "or"};
static const int keyword_tokens[] = {T_IF, T_THEN, T_ELSE, T_ASSERT, T_WITH, T_LET, T_IN_KW, T_REC, T_INHERIT, T_OR_KW};

// Backslash escapes and CR/CRLF normalization for string literals.
static StrView unescape(Arena *arena, StrView text) {
    if (sv_find_any(text, "\\\r", 0) == SV_NPOS) return text;
    char *out = arena_alloc(arena, text.len);
    size_t written = 0;
    for (size_t i = 0; i < text.len;) {
        char c = text.ptr[i++];
        if (c == '\\' && i < text.len) {
            c = text.ptr[i++];
            out[written++] = c == 'n' ? '\n' : c == 'r' ? '\r' : c == 't' ? '\t' : c;
        } else if (c == '\r') {
            out[written++] = '\n';
            if (i < text.len && text.ptr[i] == '\n') ++i;
        } else {
            out[written++] = c;
        }
    }
    return sv_make(out, written);
}

static State top(const Lexer *lexer) { return lexer->states.items[lexer->states.len - 1]; }
static void push(Lexer *lexer, State state) { array_push(&lexer->states, state); }
static void pop(Lexer *lexer) {
    if (lexer->states.len > 1) --lexer->states.len;
}

static void adjust(Lexer *lexer, size_t len) {
    lexer->stash_begin = lexer->begin;
    lexer->stash_end = lexer->end;
    lexer->begin = lexer->end;
    lexer->end += (int)len;
}

static void unstash(Lexer *lexer) {
    lexer->begin = lexer->stash_begin;
    lexer->end = lexer->stash_end;
}

static unsigned char at(const Lexer *lexer, size_t pos) {
    return pos < lexer->source.len ? (unsigned char)lexer->source.ptr[pos] : 0;
}

static bool at_end(const Lexer *lexer, size_t pos) { return pos >= lexer->source.len; }

static bool starts(const Lexer *lexer, size_t pos, const char *text) {
    return pos < lexer->source.len && sv_starts_with(sv_tail(lexer->source, pos), sv_from_cstr(text));
}

static void emit(Lexer *lexer, Token *token, int kind, size_t len) {
    adjust(lexer, len);
    *token = (Token){
        .tok = kind,
        .begin = lexer->begin,
        .end = lexer->end,
        .src_start = (int)lexer->pos,
        .src_end = (int)(lexer->pos + len),
        .text = sv_sub(lexer->source, lexer->pos, len),
    };
    lexer->pos += len;
}

static void emit_end(const Lexer *lexer, Token *token) {
    const int pos = (int)(lexer->pos < lexer->source.len ? lexer->pos : lexer->source.len);
    *token = (Token){.tok = T_END, .begin = lexer->begin, .end = lexer->end, .src_start = pos, .src_end = pos};
}

static void set_error(Token *token, StrView error, const char *code, int pos) {
    token->error = error;
    token->error_code = sv_from_cstr(code);
    token->error_offset = pos;
}

static void invalid_number(Lexer *lexer, Token *token, StrView prefix, const char *code) {
    const size_t len = prefix.len + token->text.len + 1;
    char *text = arena_alloc(lexer->arena, len);
    memcpy(text, prefix.ptr, prefix.len);
    memcpy(text + prefix.len, token->text.ptr, token->text.len);
    text[len - 1] = '\'';
    set_error(token, sv_make(text, len), code, token->begin);
}

typedef struct Candidate {
    size_t len;
    int rule;
    int tok;
} Candidate;

static void offer(Candidate *best, size_t len, int rule, int tok) {
    if (len > best->len || (len == best->len && len > 0 && rule < best->rule)) *best = (Candidate){len, rule, tok};
}

static bool lex_string(Lexer *lexer, Token *t);
static bool lex_ind_string(Lexer *lexer, Token *t);
static bool lex_in_path(Lexer *lexer, Token *t);

// ---- pattern lengths at p (0 = no match) ----
static size_t path_char_run(Lexer *lexer, size_t i) {
    size_t n = 0;
    while (!at_end(lexer, i + n) && is_path_char(at(lexer, i + n))) n++;
    return n;
}
// {PATH_CHAR}*(\/{PATH_CHAR}+)+\/?   (prefix = 0: the leading run is required to be empty)
static size_t match_path(Lexer *lexer, size_t i, bool allow_prefix) {
    size_t n = allow_prefix ? path_char_run(lexer, i) : 0;
    int segs = 0;
    while (at(lexer, i + n) == '/' && !at_end(lexer, i + n)) {
        size_t r = path_char_run(lexer, i + n + 1);
        if (r == 0) break;
        n += 1 + r;
        segs++;
    }
    if (segs == 0) return 0;
    if (at(lexer, i + n) == '/' && !at_end(lexer, i + n)) n++;
    return n;
}
// {PATH_CHAR}*\/
static size_t match_path_segment(Lexer *lexer, size_t i) {
    size_t n = path_char_run(lexer, i);
    return at(lexer, i + n) == '/' && !at_end(lexer, i + n) ? n + 1 : 0;
}
static size_t match_home_path(Lexer *lexer, size_t i) { // \~(\/{PATH_CHAR}+)+\/?
    if (at(lexer, i) != '~') return 0;
    size_t n = match_path(lexer, i + 1, false);
    return n ? n + 1 : 0;
}
static size_t match_search_path(Lexer *lexer, size_t i) { // \<{PATH_CHAR}+(\/{PATH_CHAR}+)*\>
    if (at(lexer, i) != '<') return 0;
    size_t n = 1, r = path_char_run(lexer, i + 1);
    if (!r) return 0;
    n += r;
    while (at(lexer, i + n) == '/' && !at_end(lexer, i + n)) {
        size_t r2 = path_char_run(lexer, i + n + 1);
        if (!r2) break;
        n += 1 + r2;
    }
    return at(lexer, i + n) == '>' && !at_end(lexer, i + n) ? n + 1 : 0;
}
static size_t match_uri(Lexer *lexer, size_t i) {
    if (at_end(lexer, i) || !isalpha(at(lexer, i))) return 0;
    size_t n = 1;
    while (!at_end(lexer, i + n) &&
           (isalnum(at(lexer, i + n)) || at(lexer, i + n) == '+' || at(lexer, i + n) == '-' || at(lexer, i + n) == '.'))
        n++;
    if (at(lexer, i + n) != ':' || at_end(lexer, i + n)) return 0;
    n++;
    size_t r = 0;
    while (!at_end(lexer, i + n + r) && is_uri_char(at(lexer, i + n + r))) r++;
    return r ? n + r : 0;
}
static size_t match_id(Lexer *lexer, size_t i) {
    if (at_end(lexer, i) || !is_id_start(at(lexer, i))) return 0;
    size_t n = 1;
    while (!at_end(lexer, i + n) && is_id_char(at(lexer, i + n))) n++;
    return n;
}
static size_t match_int(Lexer *lexer, size_t i) {
    size_t n = 0;
    while (!at_end(lexer, i + n) && isdigit(at(lexer, i + n))) n++;
    return n;
}
// (([1-9][0-9]*\.[0-9]*)|(0?\.[0-9]+))([Ee][+-]?[0-9]+)?
static size_t match_float(Lexer *lexer, size_t i) {
    size_t best = 0;
    if (!at_end(lexer, i) && at(lexer, i) >= '1' && at(lexer, i) <= '9') {
        size_t n = 1 + match_int(lexer, i + 1);
        if (at(lexer, i + n) == '.' && !at_end(lexer, i + n)) best = n + 1 + match_int(lexer, i + n + 1);
    }
    {
        size_t n = at(lexer, i) == '0' && !at_end(lexer, i) ? 1 : 0;
        const size_t prefixes[] = {n, 0};
        for (size_t j = 0; j < 2; ++j) {
            const size_t z = prefixes[j];
            if (at(lexer, i + z) == '.' && !at_end(lexer, i + z)) {
                size_t d = match_int(lexer, i + z + 1);
                if (d && z + 1 + d > best) best = z + 1 + d;
            }
        }
    }
    if (!best) return 0;
    if ((at(lexer, i + best) == 'e' || at(lexer, i + best) == 'E') && !at_end(lexer, i + best)) {
        size_t k = best + 1;
        if (at(lexer, i + k) == '+' || at(lexer, i + k) == '-') k++;
        size_t d = match_int(lexer, i + k);
        if (d) best = k + d;
    }
    return best;
}
static size_t match_block_comment(Lexer *lexer, size_t i) { // \/\*([^*]|\*+[^*/])*\*+\/
    if (at(lexer, i) != '/' || at(lexer, i + 1) != '*' || at_end(lexer, i + 1)) return 0;
    size_t k = i + 2;
    while (!at_end(lexer, k)) {
        if (at(lexer, k) == '*') {
            size_t j = k;
            while (!at_end(lexer, j) && at(lexer, j) == '*') j++;
            if (at_end(lexer, j)) return 0;
            if (at(lexer, j) == '/') return j + 1 - i;
            k = j + 1;
        } else {
            k++;
        }
    }
    return 0;
}

// One step of yylex. Returns true when *t is a token for the parser.
static bool next(Lexer *lexer, Token *t) {
    *t = (Token){0};
    const State st = top(lexer);
    if (st == STRING) return lex_string(lexer, t);
    if (st == IND_STRING) return lex_ind_string(lexer, t);
    if (st == INPATH || st == INPATH_SLASH) return lex_in_path(lexer, t);
    if (st == PATH_START) {
        pop(lexer);
        push(lexer, INPATH_SLASH);
        if (at(lexer, lexer->pos) == '~') {
            emit(lexer, t, T_HPATH, 2);
        } else {
            emit(lexer, t, T_PATH, match_path_segment(lexer, lexer->pos));
        }
        return true;
    }
    if (at_end(lexer, lexer->pos)) {
        emit_end(lexer, t);
        return true;
    }
    // Every DEFAULT rule's match length; the longest wins, the earliest rule on a tie.
    Candidate best = {0, 1 << 30, 0};
    const size_t id = match_id(lexer, lexer->pos);
    for (size_t k = 0; k < sizeof(keywords) / sizeof(*keywords); k++) {
        const size_t n = strlen(keywords[k]);
        if (starts(lexer, lexer->pos, keywords[k])) offer(&best, n, 0, keyword_tokens[k]);
    }
    if (starts(lexer, lexer->pos, "...")) offer(&best, 3, 1, T_ELLIPSIS);
    static const struct {
        const char *op;
        int tok;
    } kOps[] = {{"==", T_EQ},     {"!=", T_NEQ},       {"<=", T_LEQ},      {">=", T_GEQ},
                {"&&", T_AND},    {"||", T_OR},        {"->", T_IMPL},     {"//", T_UPDATE},
                {"++", T_CONCAT}, {"<|", T_PIPE_FROM}, {"|>", T_PIPE_INTO}};
    for (size_t i = 0; i < sizeof(kOps) / sizeof(*kOps); ++i) {
        if (starts(lexer, lexer->pos, kOps[i].op)) offer(&best, 2, 2, kOps[i].tok);
    }
    offer(&best, id, 3, T_ID);
    offer(&best, match_int(lexer, lexer->pos), 4, T_INT_LIT);
    offer(&best, match_float(lexer, lexer->pos), 5, T_FLOAT_LIT);
    if (starts(lexer, lexer->pos, "${")) offer(&best, 2, 6, T_DOLLAR_CURLY);
    if (at(lexer, lexer->pos) == '}') offer(&best, 1, 7, T_RBRACE);
    if (at(lexer, lexer->pos) == '{') offer(&best, 1, 8, T_LBRACE);
    if (at(lexer, lexer->pos) == '"') offer(&best, 1, 9, T_QUOTE);
    if (starts(lexer, lexer->pos, "''")) {
        size_t n = 2;
        while (at(lexer, lexer->pos + n) == ' ' && !at_end(lexer, lexer->pos + n)) n++;
        offer(&best, at(lexer, lexer->pos + n) == '\n' && !at_end(lexer, lexer->pos + n) ? n + 1 : 2, 10,
              T_IND_STRING_OPEN);
    }
    {
        const size_t seg = match_path_segment(lexer, lexer->pos);
        if (seg && starts(lexer, lexer->pos + seg, "${")) offer(&best, seg + 2, 11, -1);
        if (starts(lexer, lexer->pos, "~/${")) offer(&best, 4, 11, -1);
    }
    offer(&best, match_path(lexer, lexer->pos, true), 12, T_PATH);
    offer(&best, match_home_path(lexer, lexer->pos), 13, T_HPATH);
    offer(&best, match_search_path(lexer, lexer->pos), 14, T_SPATH);
    offer(&best, match_uri(lexer, lexer->pos), 15, T_URI);
    offer(&best, match_block_comment(lexer, lexer->pos), 16, -2);
    {
        size_t n = 0;
        while (!at_end(lexer, lexer->pos + n) && strchr(" \t\r\n", at(lexer, lexer->pos + n)) &&
               at(lexer, lexer->pos + n) != 0)
            n++;
        offer(&best, n, 17, -3);
    }
    if (at(lexer, lexer->pos) == '#') {
        size_t n = 1;
        while (!at_end(lexer, lexer->pos + n) && at(lexer, lexer->pos + n) != '\r' && at(lexer, lexer->pos + n) != '\n')
            n++;
        offer(&best, n, 18, -4);
    }
    offer(&best, 1, 20, -5); // {ANY}

    switch (best.rule) {
    case 6:
        push(lexer, DEFAULT);
        emit(lexer, t, T_DOLLAR_CURLY, 2);
        return true;
    case 7:
        if (top(lexer) != INITIAL) pop(lexer);
        emit(lexer, t, T_RBRACE, 1);
        return true;
    case 8:
        push(lexer, DEFAULT);
        emit(lexer, t, T_LBRACE, 1);
        return true;
    case 9:
        push(lexer, STRING);
        emit(lexer, t, T_QUOTE, 1);
        return true;
    case 10:
        push(lexer, IND_STRING);
        emit(lexer, t, T_IND_STRING_OPEN, best.len);
        return true;
    case 11: // {PATH_SEG}\$\{ | {HPATH_START}\$\{ -- yyless(0): only the state changes
        adjust(lexer, best.len);
        unstash(lexer);
        push(lexer, PATH_START);
        return false;
    case 12:
    case 13:
        push(lexer, lexer->source.ptr[lexer->pos + best.len - 1] == '/' ? INPATH_SLASH : INPATH);
        emit(lexer, t, best.tok, best.len);
        return true;
    case 16:
    case 18: {
        NixParseComment c = {0};
        c.start = (int)(lexer->pos);
        c.end = (int)(lexer->pos + best.len);
        c.block = best.rule == 16;
        c.doc = c.block && best.len >= 5 && lexer->source.ptr[lexer->pos + 2] == '*' &&
                lexer->source.ptr[lexer->pos + 3] != '/' && lexer->source.ptr[lexer->pos + 3] != '*';
        array_push(&lexer->comments, c);
        adjust(lexer, best.len);
        lexer->pos += best.len;
        return false;
    }
    case 17:
        adjust(lexer, best.len);
        lexer->pos += best.len;
        return false;
    case 20: {
        const unsigned char c = at(lexer, lexer->pos);
        int tok = T_UNDEF;
        switch (c) {
        case 0:
            tok = T_END;
            break; // a NUL byte reads as the end of input
        case ':':
            tok = T_COLON;
            break;
        case '@':
            tok = T_AT;
            break;
        case ';':
            tok = T_SEMI;
            break;
        case '!':
            tok = T_BANG;
            break;
        case '.':
            tok = T_DOT;
            break;
        case '(':
            tok = T_LPAREN;
            break;
        case ')':
            tok = T_RPAREN;
            break;
        case '[':
            tok = T_LBRACK;
            break;
        case ']':
            tok = T_RBRACK;
            break;
        case '=':
            tok = T_ASSIGN;
            break;
        case ',':
            tok = T_COMMA;
            break;
        case '<':
            tok = T_LT;
            break;
        case '>':
            tok = T_GT;
            break;
        case '+':
            tok = T_PLUS;
            break;
        case '-':
            tok = T_MINUS;
            break;
        case '*':
            tok = T_STAR;
            break;
        case '/':
            tok = T_SLASH;
            break;
        case '?':
            tok = T_QUESTION;
            break;
        default:
            break;
        }
        emit(lexer, t, tok, 1);
        if (tok == T_END) lexer->pos = lexer->source.len; // nothing after it is read
        return true;
    }
    default:
        break;
    }
    emit(lexer, t, best.tok, best.len);
    if (best.tok == T_INT_LIT) {
        // string2Int<int64_t>: digits only, must fit.
        StrView digits = t->text;
        if (digits.len >= 19) {
            size_t leading = 0;
            while (leading + 1 < digits.len && digits.ptr[leading] == '0') ++leading;
            digits = sv_tail(digits, leading);
            if (digits.len > 19 || (digits.len == 19 && sv_cmp(digits, SV_LIT("9223372036854775807")) > 0))
                invalid_number(lexer, t, SV_LIT("invalid integer '"), "invalid-integer");
        }
    } else if (best.tok == T_FLOAT_LIT) {
        const char *literal = arena_strndup(lexer->arena, t->text.ptr, t->text.len);
        errno = 0;
        (void)strtod(literal, NULL);
        if (errno) invalid_number(lexer, t, SV_LIT("invalid float '"), "invalid-float");
    } else if ((best.tok == T_PIPE_FROM || best.tok == T_PIPE_INTO) && !lexer->pipe_operators) {
        set_error(t,
                  SV_LIT("experimental Nix feature 'pipe-operators' is disabled; add '--extra-experimental-features "
                         "pipe-operators' to enable it"),
                  "experimental-feature", t->begin);
    }
    return true;
}

static bool lex_string(Lexer *lexer, Token *t) {
    if (at_end(lexer, lexer->pos)) {
        emit_end(lexer, t);
        return true;
    }
    // ([^\$\"\\]|\$[^\{\"\\]|\\{ANY}|\$\\{ANY})+ -- its pieces are determined by the next characters,
    // so the greedy scan is the longest match.
    size_t n = 0;
    while (!at_end(lexer, lexer->pos + n)) {
        const unsigned char c = at(lexer, lexer->pos + n);
        if (c == '"') break;
        if (c == '\\') {
            if (at_end(lexer, lexer->pos + n + 1)) break;
            n += 2;
        } else if (c == '$') {
            if (at_end(lexer, lexer->pos + n + 1)) break;
            const unsigned char d = at(lexer, lexer->pos + n + 1);
            if (d == '{' || d == '"') break;
            if (d == '\\') {
                if (at_end(lexer, lexer->pos + n + 2)) break;
                n += 3;
            } else {
                n += 2;
            }
        } else {
            n++;
        }
    }
    // The trailing-context rule: ...\$/\" takes a final `$` before the closing quote.
    if (at(lexer, lexer->pos + n) == '$' && !at_end(lexer, lexer->pos + n + 1) && at(lexer, lexer->pos + n + 1) == '"')
        n++;
    if (n > 0) {
        emit(lexer, t, T_STR, n);
        t->text = unescape(lexer->arena, t->text);
        return true;
    }
    if (starts(lexer, lexer->pos, "${")) {
        push(lexer, DEFAULT);
        emit(lexer, t, T_DOLLAR_CURLY, 2);
        return true;
    }
    if (at(lexer, lexer->pos) == '"') {
        pop(lexer);
        emit(lexer, t, T_QUOTE, 1);
        return true;
    }
    // \$|\\|\$\\ -- only at the end of input; returns EOF.
    size_t len =
        (at(lexer, lexer->pos) == '$' && at(lexer, lexer->pos + 1) == '\\' && !at_end(lexer, lexer->pos + 1)) ? 2 : 1;
    emit(lexer, t, T_END, len);
    lexer->pos = lexer->source.len;
    return true;
}

static bool lex_ind_string(Lexer *lexer, Token *t) {
    if (at_end(lexer, lexer->pos)) {
        emit_end(lexer, t);
        return true;
    }
    // ([^\$\']|\$[^\{\']|\'[^\'\$])+
    size_t n = 0;
    while (!at_end(lexer, lexer->pos + n)) {
        const unsigned char c = at(lexer, lexer->pos + n);
        if (c == '$' || c == '\'') {
            if (at_end(lexer, lexer->pos + n + 1)) break;
            const unsigned char d = at(lexer, lexer->pos + n + 1);
            if (c == '$' && (d == '{' || d == '\'')) break;
            if (c == '\'' && (d == '\'' || d == '$')) break;
            n += 2;
        } else {
            n++;
        }
    }
    if (n > 0) {
        emit(lexer, t, T_IND_STR, n);
        t->has_indent = true;
        return true;
    }
    if (starts(lexer, lexer->pos, "''$")) {
        emit(lexer, t, T_IND_STR, 3);
        t->text = SV_LIT("$");
        return true;
    }
    if (starts(lexer, lexer->pos, "'''")) {
        emit(lexer, t, T_IND_STR, 3);
        t->text = SV_LIT("''");
        return true;
    }
    if (lexer->source.len - lexer->pos >= 4 && starts(lexer, lexer->pos, "''\\")) {
        emit(lexer, t, T_IND_STR, 4);
        t->text = unescape(lexer->arena, sv_tail(t->text, 2));
        return true;
    }
    if (starts(lexer, lexer->pos, "${")) {
        push(lexer, DEFAULT);
        emit(lexer, t, T_DOLLAR_CURLY, 2);
        return true;
    }
    if (starts(lexer, lexer->pos, "''")) {
        pop(lexer);
        emit(lexer, t, T_IND_STRING_CLOSE, 2);
        return true;
    }
    if (at(lexer, lexer->pos) == '$') {
        emit(lexer, t, T_IND_STR, 1);
        t->text = SV_LIT("$");
        return true;
    }
    emit(lexer, t, T_IND_STR, 1); // a lone '
    t->text = SV_LIT("'");
    return true;
}

static bool lex_in_path(Lexer *lexer, Token *t) {
    const bool slash = top(lexer) == INPATH_SLASH;
    if (!at_end(lexer, lexer->pos) && starts(lexer, lexer->pos, "${")) {
        pop(lexer);
        push(lexer, INPATH);
        push(lexer, DEFAULT);
        emit(lexer, t, T_DOLLAR_CURLY, 2);
        return true;
    }
    if (!at_end(lexer, lexer->pos)) {
        // {PATH}|{PATH_SEG}|{PATH_CHAR}+
        size_t n = match_path(lexer, lexer->pos, true);
        const size_t segment = match_path_segment(lexer, lexer->pos), run = path_char_run(lexer, lexer->pos);
        if (segment > n) n = segment;
        if (run > n) n = run;
        if (n > 0) {
            pop(lexer);
            push(lexer, lexer->source.ptr[lexer->pos + n - 1] == '/' ? INPATH_SLASH : INPATH);
            emit(lexer, t, T_STR, n);
            return true;
        }
    }
    // Anything else ends the path.
    if (!at_end(lexer, lexer->pos)) adjust(lexer, 1);
    if (slash) {
        // "path has a trailing slash", raised at CUR_POS; carry on as if the path had ended.
        const int at = lexer->begin;
        unstash(lexer);
        pop(lexer);
        t->tok = T_PATH_END;
        t->begin = lexer->begin;
        t->end = lexer->end;
        t->src_start = t->src_end = (int)(lexer->pos);
        set_error(t, SV_LIT("path has a trailing slash"), "trailing-slash", at);
        return true;
    }
    unstash(lexer);
    pop(lexer);
    t->tok = T_PATH_END;
    t->begin = lexer->begin;
    t->end = lexer->end;
    t->src_start = t->src_end = (int)(lexer->pos);
    return true;
}

static const void *arena_copy(Arena *arena, const void *items, size_t count, size_t element_size) {
    if (!count) return NULL;
    const size_t size = xmul(count, element_size);
    void *out = arena_alloc(arena, size);
    memcpy(out, items, size);
    return out;
}

NixParseLexed nix_parse_lex(Arena *arena, StrView source, bool pipe_operators) {
    Lexer lexer = {.arena = arena, .source = source, .pipe_operators = pipe_operators};
    push(&lexer, INITIAL);
    ARRAY(Token) tokens = ARRAY_INIT;
    for (;;) {
        Token token;
        if (!next(&lexer, &token)) continue;
        array_push(&tokens, token);
        if (token.tok == T_END) break;
    }
    const NixParseLexed lexed = {
        .tokens = arena_copy(arena, tokens.items, tokens.len, sizeof(*tokens.items)),
        .token_count = tokens.len,
        .comments = arena_copy(arena, lexer.comments.items, lexer.comments.len, sizeof(*lexer.comments.items)),
        .comment_count = lexer.comments.len,
    };
    array_free(&tokens);
    array_free(&lexer.comments);
    array_free(&lexer.states);
    return lexed;
}

bool nix_parse_is_identifier(StrView text) {
    if (!text.len || !is_id_start((unsigned char)text.ptr[0])) return false;
    for (size_t i = 1; i < text.len; ++i)
        if (!is_id_char((unsigned char)text.ptr[i])) return false;
    for (size_t i = 0; i < sizeof(keywords) / sizeof(*keywords); ++i)
        if (sv_eq_cstr(text, keywords[i])) return false;
    return true;
}
