#include "r_format_lex.h"

#include "r_format_text.h"



typedef struct {
    StrView source;
    size_t offset;
    int line, newlines;
    RFLexResult result;
} Scanner;

static char at(const Scanner *scan, size_t ahead) {
    return ahead < scan->source.len - scan->offset ? scan->source.ptr[scan->offset + ahead] : '\0';
}

static bool digit(char ch) { return ch >= '0' && ch <= '9'; }
static bool hex_digit(char ch) { return digit(ch) || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F'); }

static bool ident_start(unsigned char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '.' || ch >= 0x80;
}

static void fail(Scanner *scan, StrView message) {
    if (scan->result.error.len) return;
    scan->result.error = str_from(message);
    scan->result.error_line = scan->line;
}

static bool raw_string(Scanner *scan) {
    char quote = at(scan, 1);
    size_t open_at = 2;
    while (at(scan, open_at) == '-') ++open_at;
    char open = at(scan, open_at);
    char close = open == '(' ? ')' : (open == '[' ? ']' : (open == '{' ? '}' : '\0'));
    if (!close) return false;
    Str terminator = {0};
    str_push(&terminator, close);
    str_append(&terminator, sv_sub(scan->source, scan->offset + 2, open_at - 2));
    str_push(&terminator, quote);
    size_t end = sv_find(scan->source, str_view(&terminator), scan->offset + open_at + 1);
    if (end == SV_NPOS) {
        fail(scan, SV_LIT("unterminated raw string"));
        scan->offset = scan->source.len;
    } else {
        end += terminator.len;
        while (scan->offset < end) {
            if (at(scan, 0) == '\n') ++scan->line;
            ++scan->offset;
        }
    }
    str_free(&terminator);
    return true;
}

static void quoted(Scanner *scan, char quote) {
    ++scan->offset;
    while (scan->offset < scan->source.len) {
        char ch = at(scan, 0);
        ++scan->offset;
        if (ch == quote) return;
        if (ch == '\\' && scan->offset < scan->source.len) {
            ch = at(scan, 0);
            ++scan->offset;
        }
        if (ch == '\n') ++scan->line;
    }
    fail(scan, quote == '`' ? SV_LIT("unterminated backtick name") : SV_LIT("unterminated string"));
}

static void number(Scanner *scan) {
    bool hex = at(scan, 0) == '0' && (at(scan, 1) == 'x' || at(scan, 1) == 'X');
    if (hex) scan->offset += 2;
    while (at(scan, 0) == '.' || (hex ? hex_digit(at(scan, 0)) : digit(at(scan, 0)))) {
        ++scan->offset;
    }
    char expo = at(scan, 0);
    if (hex ? expo == 'p' || expo == 'P' : expo == 'e' || expo == 'E') {
        ++scan->offset;
        if (at(scan, 0) == '+' || at(scan, 0) == '-') ++scan->offset;
        while (digit(at(scan, 0))) ++scan->offset;
    }
    if (at(scan, 0) == 'L' || at(scan, 0) == 'i') ++scan->offset;
}

static RFTokenKind punctuation(Scanner *scan) {
    static const struct { const char *text; RFTokenKind kind; } punctuation[] = {
        {":::", RF_OP}, {"<<-", RF_OP}, {"->>", RF_OP}, {"::", RF_OP}, {"<-", RF_OP}, {"->", RF_OP},
        {"<=", RF_OP}, {">=", RF_OP}, {"==", RF_OP}, {"!=", RF_OP}, {"&&", RF_OP}, {"||", RF_OP},
        {"|>", RF_OP}, {"**", RF_OP}, {"[[", RF_LBRACK2}, {"(", RF_LPAREN}, {")", RF_RPAREN},
        {"{", RF_LBRACE}, {"}", RF_RBRACE}, {"[", RF_LBRACK}, {"]", RF_RBRACK}, {",", RF_COMMA}, {";", RF_SEMI},
    };
    StrView tail = sv_tail(scan->source, scan->offset);
    if (at(scan, 0) == '%') {
        size_t end = 1;
        while (end < tail.len && tail.ptr[end] != '%' && tail.ptr[end] != '\n') ++end;
        if (end < tail.len && tail.ptr[end] == '%') scan->offset += end + 1;
        else {
            fail(scan, SV_LIT("unterminated %operator%"));
            ++scan->offset;
        }
        return RF_OP;
    }
    for (size_t i = 0; i < sizeof(punctuation) / sizeof(punctuation[0]); ++i) {
        StrView text = sv_from_cstr(punctuation[i].text);
        if (sv_starts_with(tail, text)) {
            scan->offset += text.len;
            return punctuation[i].kind;
        }
    }
    char ch = tail.ptr[0];
    ++scan->offset;
    if (sv_find_char(SV_LIT("+-*/^<>!&|~?:=@$\\"), ch, 0) != SV_NPOS) return RF_OP;
    Str message = str_from(SV_LIT("unexpected character '"));
    str_push(&message, ch);
    str_push(&message, '\'');
    fail(scan, str_view(&message));
    str_free(&message);
    return RF_EOF;
}

static void push(Scanner *scan, RFTokenKind kind, StrView text, int line) {
    RFToken token = {kind, text, line, scan->newlines, scan->newlines > 1 ? scan->newlines - 1 : 0};
    array_push(&scan->result.tokens, token);
    scan->newlines = 0;
}

RFLexResult r_format_lex(StrView source) {
    Scanner scan = {.source = source, .line = 1};
    while (scan.offset < source.len) {
        char ch = at(&scan, 0);
        if (ch == '\n') {
            ++scan.newlines;
            ++scan.line;
            ++scan.offset;
            continue;
        }
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\f' || ch == '\v') {
            ++scan.offset;
            continue;
        }
        size_t start = scan.offset;
        int line = scan.line;
        RFTokenKind kind;
        if (ch == '#') {
            while (scan.offset < source.len && at(&scan, 0) != '\n') ++scan.offset;
            kind = RF_COMMENT;
        } else if (ch == '"' || ch == '\'' || ch == '`') {
            quoted(&scan, ch);
            kind = ch == '`' ? RF_IDENT : RF_STR;
        } else if ((ch == 'r' || ch == 'R') && (at(&scan, 1) == '"' || at(&scan, 1) == '\'') && raw_string(&scan)) {
            kind = RF_STR;
        } else if (digit(ch) || (ch == '.' && digit(at(&scan, 1)))) {
            number(&scan);
            kind = RF_NUM;
        } else if (ident_start((unsigned char)ch)) {
            do {
                ++scan.offset;
                ch = at(&scan, 0);
            } while (ident_start((unsigned char)ch) || digit(ch) || ch == '_');
            kind = RF_IDENT;
        } else {
            kind = punctuation(&scan);
            if (kind == RF_EOF) continue;
        }
        push(&scan, kind, sv_sub(source, start, scan.offset - start), line);
    }
    push(&scan, RF_EOF, (StrView){0}, scan.line);
    return scan.result;
}

const RFToken *r_format_peek_significant(const RFLexResult *lex, size_t cursor, int ahead) {
    for (size_t i = cursor; i < lex->tokens.len; ++i) {
        const RFToken *token = &lex->tokens.items[i];
        if (token->kind != RF_COMMENT && ahead-- == 0) return token;
    }
    return &lex->tokens.items[lex->tokens.len - 1];
}

void r_format_lex_free(RFLexResult *lex) {
    array_free(&lex->tokens);
    str_free(&lex->error);
}

static const RFToken *next_significant(const RFLexResult *lex, size_t *index) {
    while (lex->tokens.items[*index].kind == RF_SEMI) ++*index;
    return &lex->tokens.items[(*index)++];
}

static StrView canonical_operator(StrView text) {
    if (sv_eq_cstr(text, "**")) return SV_LIT("^");
    if (sv_eq_cstr(text, "=")) return SV_LIT("<-");
    return text;
}

static bool equivalent(const RFToken *a, const RFToken *b) {
    if (a->kind == RF_EOF || b->kind == RF_EOF) return a->kind == b->kind;
    if (a->kind == RF_COMMENT || a->kind == RF_STR || a->kind == RF_OP ||
        b->kind == RF_COMMENT || b->kind == RF_STR || b->kind == RF_OP) {
        if (a->kind != b->kind) return false;
        if (a->kind == RF_OP) return sv_eq(canonical_operator(a->text), canonical_operator(b->text));
        Str left = a->kind == RF_COMMENT ? r_format_normalize_comment(a->text) : r_format_string_value(a->text);
        Str right = b->kind == RF_COMMENT ? r_format_normalize_comment(b->text) : r_format_string_value(b->text);
        bool equal = sv_eq(str_view(&left), str_view(&right));
        str_free(&left);
        str_free(&right);
        return equal;
    }
    return sv_eq(a->text, b->text);
}

bool r_format_tokens_equivalent(StrView original, StrView formatted) {
    RFLexResult left = r_format_lex(original), right = r_format_lex(formatted);
    size_t i = 0, j = 0;
    bool same;
    for (;;) {
        const RFToken *a = next_significant(&left, &i), *b = next_significant(&right, &j);
        same = equivalent(a, b);
        if (!same || a->kind == RF_EOF) break;
    }
    r_format_lex_free(&left);
    r_format_lex_free(&right);
    return same;
}
