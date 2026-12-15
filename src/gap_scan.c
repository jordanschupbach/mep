// GAP scanner. See gap_expression.h for the reader's syntax and compatibility goals.
#include "gap_scan.h"

typedef struct GapKeyword {
    const char *spelling;
    GapTokenKind kind;
} GapKeyword;

static const GapKeyword keywords[] = {
    {"and", GAP_TOKEN_And},         {"atomic", GAP_TOKEN_Atomic},     {"break", GAP_TOKEN_Break},       {"continue", GAP_TOKEN_Continue},
    {"do", GAP_TOKEN_Do},           {"elif", GAP_TOKEN_Elif},         {"else", GAP_TOKEN_Else},         {"end", GAP_TOKEN_End},
    {"false", GAP_TOKEN_False},     {"fi", GAP_TOKEN_Fi},             {"for", GAP_TOKEN_For},           {"function", GAP_TOKEN_Function},
    {"if", GAP_TOKEN_If},           {"in", GAP_TOKEN_In},             {"local", GAP_TOKEN_Local},       {"mod", GAP_TOKEN_Mod},
    {"not", GAP_TOKEN_Not},         {"od", GAP_TOKEN_Od},             {"or", GAP_TOKEN_Or},             {"readonly", GAP_TOKEN_Readonly},
    {"readwrite", GAP_TOKEN_Readwrite}, {"rec", GAP_TOKEN_Rec},       {"repeat", GAP_TOKEN_Repeat},     {"return", GAP_TOKEN_Return},
    {"then", GAP_TOKEN_Then},       {"true", GAP_TOKEN_True},         {"until", GAP_TOKEN_Until},       {"while", GAP_TOKEN_While},
    {"quit", GAP_TOKEN_Quit},       {"QUIT", GAP_TOKEN_QQuit},        {"IsBound", GAP_TOKEN_IsBound},   {"Unbind", GAP_TOKEN_Unbind},
    {"TryNextMethod", GAP_TOKEN_TryNextMethod}, {"Info", GAP_TOKEN_Info}, {"Assert", GAP_TOKEN_Assert},
};

static bool is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool is_digit(int c) { return c >= '0' && c <= '9'; }
static bool is_octal(int c) { return c >= '0' && c <= '7'; }
static bool is_hex(int c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
// A character that continues an identifier (a backslash starts an escape).
static bool is_ident_char(int c) { return is_alpha(c) || is_digit(c) || c == '_' || c == '@' || c == '\\'; }

void gap_scan_init(GapScanner *scanner, StrView text) {
    *scanner = (GapScanner){.text = text};
    array_push(&scanner->line_starts, 0);
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == '\n') array_push(&scanner->line_starts, (uint32_t)(i + 1));
    }
}

void gap_scan_free(GapScanner *scanner) { array_free(&scanner->line_starts); }

int gap_scan_line(const GapScanner *scanner, size_t offset) {
    uint32_t off = (uint32_t)offset;
    size_t lo = 0, hi = scanner->line_starts.len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (scanner->line_starts.items[mid] <= off) lo = mid + 1;
        else hi = mid;
    }
    return (int)lo - 1;
}

static int col_of(const GapScanner *scanner, size_t off) {
    return (int)(off - scanner->line_starts.items[gap_scan_line(scanner, off)]);
}

static size_t skip_cont(const GapScanner *scanner, size_t p) {
    while (p < scanner->text.len && scanner->text.ptr[p] == '\\') {
        if (p + 1 < scanner->text.len && scanner->text.ptr[p + 1] == '\n') {
            p += 2;
        } else if (p + 2 < scanner->text.len && scanner->text.ptr[p + 1] == '\r' && scanner->text.ptr[p + 2] == '\n') {
            p += 3;
        } else {
            break;
        }
    }
    return p;
}

static int cur(const GapScanner *scanner) { return scanner->pos < scanner->text.len ? (unsigned char)scanner->text.ptr[scanner->pos] : -1; }

static int peek(const GapScanner *scanner, int k) {
    size_t p = scanner->pos;
    for (int i = 0; i < k && p < scanner->text.len; i++) p = skip_cont(scanner, p + 1);
    return p < scanner->text.len ? (unsigned char)scanner->text.ptr[p] : -1;
}

static void adv(GapScanner *scanner) {
    if (scanner->pos < scanner->text.len) scanner->pos = skip_cont(scanner, scanner->pos + 1);
}

static void set_error(GapScanner *scanner, GapScanToken *t, const char *msg) {
    if (t->error) return;
    t->error = msg;
    // GAP reports a scanner error at the line it has reached.
    t->line = gap_scan_line(scanner, (scanner->pos < scanner->text.len ? scanner->pos : scanner->text.len));
    t->col = t->line == gap_scan_line(scanner, t->begin) ? col_of(scanner, t->begin) : -1;
}

static void ident_run(GapScanner *scanner, Str *name, bool *escaped) {
    for (;;) {
        const int c = cur(scanner);
        if (c == '\\') {
            adv(scanner);
            const int e = cur(scanner);
            if (e < 0) break;
            str_push(name, (char)e);
            *escaped = true;
            adv(scanner);
        } else if (c >= 0 && is_ident_char(c)) {
            str_push(name, (char)c);
            adv(scanner);
        } else {
            break;
        }
    }
}

GapTokenKind gap_scan_keyword(StrView name) {
    for (size_t i = 0; i < sizeof keywords / sizeof keywords[0]; i++) {
        if (sv_eq_cstr(name, keywords[i].spelling)) return keywords[i].kind;
    }
    return GAP_TOKEN_Ident;
}

static void finish_ident(GapScanner *scanner, GapScanToken *t, bool escaped) {
    t->kind = escaped ? GAP_TOKEN_Ident : gap_scan_keyword(str_view(&t->name));
    if (t->name.len > 1023) set_error(scanner, t, "Identifiers in GAP must consist of at most 1023 characters.");
}

static void scan_ident(GapScanner *scanner, GapScanToken *t) {
    bool escaped = false;
    ident_run(scanner, &t->name, &escaped);
    finish_ident(scanner, t, escaped);
}

static void float_tail(GapScanner *scanner, GapScanToken *t) {
    int c = cur(scanner);
    if (c == 'e' || c == 'E' || c == 'd' || c == 'D' || c == 'q' || c == 'Q') {
        adv(scanner);
        if (cur(scanner) == '+' || cur(scanner) == '-') adv(scanner);
        if (!is_digit(cur(scanner))) {
            set_error(scanner, t, "Badly formed number: need at least one digit in the exponent");
            return;
        }
        while (is_digit(cur(scanner))) adv(scanner);
    }
    if (is_alpha(cur(scanner))) adv(scanner);
    if (cur(scanner) == '_') {
        adv(scanner);
        if (is_alpha(cur(scanner))) adv(scanner);
    }
    c = cur(scanner);
    if (c >= 0 && is_ident_char(c)) set_error(scanner, t, "Badly formed number");
}

static void scan_number(GapScanner *scanner, GapScanToken *t, bool after_dot) {
    Str digits = {0};
    while (is_digit(cur(scanner))) {
        str_push(&digits, (char)cur(scanner));
        adv(scanner);
    }
    const int c = cur(scanner);
    if (c >= 0 && is_ident_char(c)) {
        // Digits then letters: an identifier (`2x`, `1e5`).
        t->name = digits;
        bool escaped = false;
        ident_run(scanner, &t->name, &escaped);
        finish_ident(scanner, t, escaped);
        return;
    }
    str_free(&digits);
    if (!after_dot && c == '.' && peek(scanner, 1) != '.') {
        t->kind = GAP_TOKEN_Float;
        adv(scanner);
        while (is_digit(cur(scanner))) adv(scanner);
        float_tail(scanner, t);
        return;
    }
    t->kind = GAP_TOKEN_Int;
}

static void escape(GapScanner *scanner, GapScanToken *t) {
    adv(scanner);
    const int e = cur(scanner);
    if (e < 0) return;
    if (e == '0' && peek(scanner, 1) == 'x') {
        adv(scanner);
        adv(scanner);
        for (int i = 0; i < 2; i++) {
            if (!is_hex(cur(scanner))) {
                set_error(scanner, t, "Expecting hexadecimal digit");
                return;
            }
            adv(scanner);
        }
        return;
    }
    if (is_octal(e)) {
        adv(scanner);
        if (!is_octal(cur(scanner))) {
            set_error(scanner, t, e == '0' ? "Expecting hexadecimal escape, or two more octal digits"
                                 : "Expecting octal digit");
            return;
        }
        adv(scanner);
        if (!is_octal(cur(scanner))) {
            set_error(scanner, t, "Expecting octal digit");
            return;
        }
        adv(scanner);
        return;
    }
    adv(scanner);
}

static void scan_string(GapScanner *scanner, GapScanToken *t) {
    t->kind = GAP_TOKEN_String;
    if (peek(scanner, 1) == '"' && peek(scanner, 2) == '"') {
        adv(scanner);
        adv(scanner);
        adv(scanner);
        for (;;) {
            if (cur(scanner) < 0) {
                set_error(scanner, t, "String must end with \"\"\" before end of file");
                t->col = -1;
                return;
            }
            if (cur(scanner) == '"' && peek(scanner, 1) == '"' && peek(scanner, 2) == '"') {
                adv(scanner);
                adv(scanner);
                adv(scanner);
                return;
            }
            adv(scanner);
        }
    }
    adv(scanner);
    for (;;) {
        const int c = cur(scanner);
        if (c < 0) {
            set_error(scanner, t, "String must end with \" before end of file");
            return;
        }
        if (c == '"') {
            adv(scanner);
            return;
        }
        if (c == '\n') {
            set_error(scanner, t, "String must not include <newline>");
            return;
        }
        if (c == '\\') {
            escape(scanner, t);
            if (t->error) return;
            continue;
        }
        adv(scanner);
    }
}

static void scan_char(GapScanner *scanner, GapScanToken *t) {
    t->kind = GAP_TOKEN_Char;
    adv(scanner);
    const int c = cur(scanner);
    if (c == '\n') {
        set_error(scanner, t, "Character literal must not include <newline>");
        return;
    }
    if (c == '\\') {
        escape(scanner, t);
        if (t->error) return;
    } else if (c >= 0) {
        adv(scanner);
    }
    if (cur(scanner) != '\'') {
        set_error(scanner, t, "Missing single quote in character constant");
        return;
    }
    adv(scanner);
}

static void punct(GapScanner *scanner, GapScanToken *token, GapTokenKind kind, int count) {
    token->kind = kind;
    for (int i = 0; i < count; i++) adv(scanner);
}

static void scan_punct(GapScanner *scanner, GapScanToken *t) {
    const int c = cur(scanner);
    const int n = peek(scanner, 1);
    switch (c) {
    case ':': n == '=' ? punct(scanner, t, GAP_TOKEN_Assign, 2) : punct(scanner, t, GAP_TOKEN_Colon, 1); break;
    case '<': n == '=' ? punct(scanner, t, GAP_TOKEN_Le, 2) : n == '>' ? punct(scanner, t, GAP_TOKEN_Ne, 2) : punct(scanner, t, GAP_TOKEN_Lt, 1); break;
    case '>': n == '=' ? punct(scanner, t, GAP_TOKEN_Ge, 2) : punct(scanner, t, GAP_TOKEN_Gt, 1); break;
    case '=': punct(scanner, t, GAP_TOKEN_Eq, 1); break;
    case '+': punct(scanner, t, GAP_TOKEN_Plus, 1); break;
    case '-': n == '>' ? punct(scanner, t, GAP_TOKEN_Arrow, 2) : punct(scanner, t, GAP_TOKEN_Minus, 1); break;
    case '*': punct(scanner, t, GAP_TOKEN_Star, 1); break;
    case '/': punct(scanner, t, GAP_TOKEN_Slash, 1); break;
    case '^': punct(scanner, t, GAP_TOKEN_Caret, 1); break;
    case '~': punct(scanner, t, GAP_TOKEN_Tilde, 1); break;
    case ',': punct(scanner, t, GAP_TOKEN_Comma, 1); break;
    case '(': punct(scanner, t, GAP_TOKEN_LParen, 1); break;
    case ')': punct(scanner, t, GAP_TOKEN_RParen, 1); break;
    case '[': punct(scanner, t, GAP_TOKEN_LBracket, 1); break;
    case ']': punct(scanner, t, GAP_TOKEN_RBracket, 1); break;
    case '{': punct(scanner, t, GAP_TOKEN_LBrace, 1); break;
    case '}': punct(scanner, t, GAP_TOKEN_RBrace, 1); break;
    case ';': n == ';' ? punct(scanner, t, GAP_TOKEN_DualSemi, 2) : punct(scanner, t, GAP_TOKEN_Semi, 1); break;
    case '!':
        if (n == '.') {
            punct(scanner, t, GAP_TOKEN_BangDot, 2);
        } else if (n == '[') {
            punct(scanner, t, GAP_TOKEN_BangBracket, 2);
        } else {
            punct(scanner, t, GAP_TOKEN_Illegal, 1);
        }
        break;
    case '.':
        if (n == '.') {
            if (peek(scanner, 2) == '.') {
                t->kind = GAP_TOKEN_DotDotDot;
                adv(scanner);
                adv(scanner);
                adv(scanner);
            } else {
                punct(scanner, t, GAP_TOKEN_DotDot, 2);
            }
        } else {
            punct(scanner, t, GAP_TOKEN_Dot, 1);
        }
        break;
    case '?':
        // `?topic`: the rest of the line is the help request.
        t->kind = GAP_TOKEN_Help;
        while (scanner->pos < scanner->text.len && scanner->text.ptr[scanner->pos] != '\n') scanner->pos++;
        break;
    default: punct(scanner, t, GAP_TOKEN_Illegal, 1); break;
    }
}

GapScanToken gap_scan_next(GapScanner *scanner, bool after_dot, GapScanCommentFn comment, void *ctx) {
    scanner->pos = skip_cont(scanner, scanner->pos);
    bool newline = false;
    for (;;) {
        const int c = cur(scanner);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f') {
            adv(scanner);
        } else if (c == '\n') {
            newline = true;
            adv(scanner);
        } else if (c == '#') {
            // A comment runs to the end of its line; a backslash before the newline does not continue it.
            GapScanComment cm;
            cm.begin = (uint32_t)scanner->pos;
            cm.pragma = scanner->pos + 1 < scanner->text.len && scanner->text.ptr[scanner->pos + 1] == '%';
            size_t e = scanner->pos;
            while (e < scanner->text.len && scanner->text.ptr[e] != '\n') e++;
            cm.end = (uint32_t)e;
            cm.line = gap_scan_line(scanner, cm.begin);
            cm.col = col_of(scanner, cm.begin);
            if (comment) comment(ctx, cm);
            scanner->pos = skip_cont(scanner, e);
        } else {
            break;
        }
    }
    GapScanToken t = {0};
    t.newline_before = newline;
    t.begin = (uint32_t)scanner->pos;
    t.line = gap_scan_line(scanner, scanner->pos);
    t.col = col_of(scanner, scanner->pos);
    const int c = cur(scanner);
    if (c < 0) {
        t.kind = GAP_TOKEN_Eof;
    } else if (is_digit(c)) {
        scan_number(scanner, &t, after_dot);
    } else if (is_alpha(c) || c == '_' || c == '@' || c == '\\') {
        scan_ident(scanner, &t);
    } else if (c == '"') {
        scan_string(scanner, &t);
    } else if (c == '\'') {
        scan_char(scanner, &t);
    } else {
        scan_punct(scanner, &t);
    }
    t.end = (uint32_t)scanner->pos;
    return t;
}

void gap_scan_rescan_float(GapScanner *scanner, GapScanToken *t) {
    scanner->pos = t->begin;
    t->error = NULL;
    t->kind = GAP_TOKEN_Float;
    adv(scanner);  // the '.'
    bool digits = false;
    while (is_digit(cur(scanner))) {
        digits = true;
        adv(scanner);
    }
    if (!digits) {
        set_error(scanner, t, "Badly formed number: need a digit before or after the decimal point");
    } else {
        float_tail(scanner, t);
    }
    t->end = (uint32_t)scanner->pos;
}

const char *gap_token_name(GapTokenKind kind) {
    switch (kind) {
    case GAP_TOKEN_Eof: return "<end-of-file>";
    case GAP_TOKEN_Ident: return "identifier";
    case GAP_TOKEN_Int: return "integer";
    case GAP_TOKEN_Float: return "float";
    case GAP_TOKEN_String: return "string";
    case GAP_TOKEN_Char: return "character";
    case GAP_TOKEN_Assign: return ":=";
    case GAP_TOKEN_Colon: return ":";
    case GAP_TOKEN_Eq: return "=";
    case GAP_TOKEN_Ne: return "<>";
    case GAP_TOKEN_Lt: return "<";
    case GAP_TOKEN_Le: return "<=";
    case GAP_TOKEN_Gt: return ">";
    case GAP_TOKEN_Ge: return ">=";
    case GAP_TOKEN_Plus: return "+";
    case GAP_TOKEN_Minus: return "-";
    case GAP_TOKEN_Star: return "*";
    case GAP_TOKEN_Slash: return "/";
    case GAP_TOKEN_Caret: return "^";
    case GAP_TOKEN_Tilde: return "~";
    case GAP_TOKEN_Dot: return ".";
    case GAP_TOKEN_DotDot: return "..";
    case GAP_TOKEN_DotDotDot: return "...";
    case GAP_TOKEN_BangDot: return "!.";
    case GAP_TOKEN_BangBracket: return "![";
    case GAP_TOKEN_Arrow: return "->";
    case GAP_TOKEN_LParen: return "(";
    case GAP_TOKEN_RParen: return ")";
    case GAP_TOKEN_LBracket: return "[";
    case GAP_TOKEN_RBracket: return "]";
    case GAP_TOKEN_LBrace: return "{";
    case GAP_TOKEN_RBrace: return "}";
    case GAP_TOKEN_Comma: return ",";
    case GAP_TOKEN_Semi: return ";";
    case GAP_TOKEN_DualSemi: return ";;";
    case GAP_TOKEN_Help: return "?";
    case GAP_TOKEN_Illegal: return "illegal character";
    default:
        for (size_t i = 0; i < sizeof keywords / sizeof keywords[0]; i++) {
            if (keywords[i].kind == kind) return keywords[i].spelling;
        }
        return "?";
    }
}

bool gap_token_is_keyword(GapTokenKind kind) {
    return kind >= GAP_TOKEN_And && kind <= GAP_TOKEN_Assert;
}

bool gap_scan_function_after(StrView text, size_t offset) {
    for (;;) {
        while (offset < text.len) {
            char c = text.ptr[offset];
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != '\f') break;
            offset++;
        }
        if (offset >= text.len || text.ptr[offset] != '#') break;
        while (offset < text.len && text.ptr[offset] != '\n') offset++;
    }
    return offset <= text.len && text.len - offset >= 8 &&
           sv_eq(sv_sub(text, offset, 8), SV_LIT("function")) &&
           (text.len - offset == 8 || !is_ident_char((unsigned char)text.ptr[offset + 8]));
}
