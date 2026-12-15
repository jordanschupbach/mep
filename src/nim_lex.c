// mep's Nim lexer: a port of the Nim 2.2 compiler's compiler/lexer.nim and
// nimlexbase.nim (MIT, Copyright (c) 2006-2026 Andreas Rumpf). See
// nim_parse.h. Byte lookahead past the source returns NUL, matching the
// compiler's end-of-input sentinel.

#include "nim_parse.h"
#include "nim_number.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static const char kCR = '\r';
static const char kLF = '\n';
static const char kEOF = '\0';

static bool is_symbol_byte(char c) {
    unsigned char u = (unsigned char)c;
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || u >= 0x80;
}
static bool is_symbol_start(char c) {
    unsigned char u = (unsigned char)c;
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || u >= 0x80;
}
static bool is_operator(char c) {
    switch (c) {
        case '+':
        case '-':
        case '*':
        case '/':
        case '\\':
        case '<':
        case '>':
        case '!':
        case '?':
        case '^':
        case '.':
        case '|':
        case '=':
        case '%':
        case '&':
        case '$':
        case '@':
        case '~':
        case ':':
            return true;
        default:
            return false;
    }
}
static bool starts_unicode_operator(char c) {
    unsigned char u = (unsigned char)c;
    return u == 226 || u == 194 || u == 195;
}
static bool is_digit(char c) { return c >= '0' && c <= '9'; }
enum {
    kKeywordLow = 1,                               // wAddr
    kKeywordHigh = NIM_TOK_YIELD - NIM_TOK_SYMBOL, // wYield
    kOprLow = kKeywordHigh + 1,                    // wColon
    kOprHigh = kOprLow + 4,                        // wDotDot
};

const char *nim_token_name(NimTokenKind t) {
    static const char *const kNames[] = {
        "tkInvalid",
        "[EOF]",
        "tkSymbol",
        "addr",
        "and",
        "as",
        "asm",
        "bind",
        "block",
        "break",
        "case",
        "cast",
        "concept",
        "const",
        "continue",
        "converter",
        "defer",
        "discard",
        "distinct",
        "div",
        "do",
        "elif",
        "else",
        "end",
        "enum",
        "except",
        "export",
        "finally",
        "for",
        "from",
        "func",
        "if",
        "import",
        "in",
        "include",
        "interface",
        "is",
        "isnot",
        "iterator",
        "let",
        "macro",
        "method",
        "mixin",
        "mod",
        "nil",
        "not",
        "notin",
        "object",
        "of",
        "or",
        "out",
        "proc",
        "ptr",
        "raise",
        "ref",
        "return",
        "shl",
        "shr",
        "static",
        "template",
        "try",
        "tuple",
        "type",
        "using",
        "var",
        "when",
        "while",
        "xor",
        "yield",
        "tkIntLit",
        "tkInt8Lit",
        "tkInt16Lit",
        "tkInt32Lit",
        "tkInt64Lit",
        "tkUIntLit",
        "tkUInt8Lit",
        "tkUInt16Lit",
        "tkUInt32Lit",
        "tkUInt64Lit",
        "tkFloatLit",
        "tkFloat32Lit",
        "tkFloat64Lit",
        "tkFloat128Lit",
        "tkStrLit",
        "tkRStrLit",
        "tkTripleStrLit",
        "tkGStrLit",
        "tkGTripleStrLit",
        "tkCharLit",
        "tkCustomLit",
        "(",
        ")",
        "[",
        "]",
        "{",
        "}",
        "[.",
        ".]",
        "{.",
        ".}",
        "(.",
        ".)",
        ",",
        ";",
        ":",
        "::",
        "=",
        ".",
        "..",
        "[:",
        "tkOpr",
        "tkComment",
        "`",
    };
    return (unsigned)t < sizeof(kNames) / sizeof(kNames[0]) ? kNames[t] : kNames[0];
}

static char byte_at(StrView source, int pos) { return pos >= 0 && (size_t)pos < source.len ? source.ptr[pos] : '\0'; }

#define B(pos) byte_at(lexer->cursor.source, (pos))

static int column_at(const NimLexer *lexer, int pos) {
    const int delta = pos - lexer->cursor.line_start;
    return delta < 0 ? -delta : delta;
}

static int newline(NimLexer *lexer, int pos) { return nim_lex_newline(&lexer->cursor, pos); }

static void report_at(NimLexer *lexer, int col, StrView message, bool warning) {
    if (lexer->diagnostic) lexer->diagnostic(lexer->context, lexer->cursor.line, col, message, warning);
}

static void number_diagnostic(void *context, int offset, StrView message, bool warning) {
    NimLexer *lexer = context;
    report_at(lexer, column_at(lexer, offset), message, warning);
}

static void invalid_token(NimLexer *lexer, char c) {
    Str message = str_printf("invalid token: %c (\\%u)", c, (unsigned int)(unsigned char)c);
    report_at(lexer, column_at(lexer, lexer->cursor.pos), str_view(&message), false);
    str_free(&message);
}

static void get_number(NimLexer *lexer, NimToken *tok) {
    _Static_assert(NIM_TOK_FLOAT128_LIT - NIM_TOK_INT_LIT == NIM_NUM_FLOAT128, "numeric token order");
    const NimNumber number = nim_number_scan(lexer->cursor.source, lexer->cursor.pos, number_diagnostic, lexer);
    tok->type =
        number.kind == NIM_NUM_CUSTOM ? NIM_TOK_CUSTOM_LIT : (NimTokenKind)((int)NIM_TOK_INT_LIT + (int)number.kind);
    tok->base = number.base;
    tok->offset_a = lexer->cursor.pos;
    tok->offset_b = number.end - 1;
    str_free(&tok->literal);
    tok->literal = number.literal;
    tok->i_number = number.integer;
    tok->f_number = number.floating;
    lexer->cursor.pos = number.end;
}

static void store_literal(NimToken *tok, NimLiteral result) {
    str_free(&tok->literal);
    tok->literal = result.text;
    tok->offset_a = result.offset_a;
    tok->offset_b = result.offset_b;
}

static void get_string(NimLexer *lexer, NimToken *tok, NimStringMode mode) {
    const NimLiteral result = nim_string_scan(&lexer->cursor, mode, lexer->diagnostic, lexer->context);
    tok->type = result.triple               ? NIM_TOK_TRIPLE_STR_LIT
                : mode == NIM_STRING_NORMAL ? NIM_TOK_STR_LIT
                                            : NIM_TOK_R_STR_LIT;
    store_literal(tok, result);
}

static void get_character(NimLexer *lexer, NimToken *tok) {
    store_literal(tok, nim_character_scan(&lexer->cursor, lexer->diagnostic, lexer->context));
}

void nim_lexer_init(NimLexer *lexer, StrView source, bool nimpretty, NimLiteralDiagnostic diagnostic, void *context) {
    *lexer = (NimLexer){
        .cursor = {.source = source, .line = 1},
        .diagnostic = diagnostic,
        .context = context,
        .indent_ahead = -1,
        .nimpretty = nimpretty,
    };
    if (sv_starts_with(source, SV_LIT("\xef\xbb\xbf"))) lexer->cursor.pos = lexer->cursor.line_start = 3;
    nim_ident_init(&lexer->cache);
}

void nim_lexer_free(NimLexer *lexer) {
    nim_ident_free(&lexer->cache);
    array_free(&lexer->plain_comments);
    *lexer = (NimLexer){0};
}

void nim_token_free(NimToken *tok) {
    str_free(&tok->literal);
    *tok = (NimToken){0};
}

bool nim_token_is_keyword(NimTokenKind kind) { return kind >= NIM_TOK_ADDR && kind <= NIM_TOK_YIELD; }

int nim_unicode_operator_length(StrView source, bool *mul) {
    const unsigned char first = source.len > 0 ? (unsigned char)source.ptr[0] : 0;
    const unsigned char second = source.len > 1 ? (unsigned char)source.ptr[1] : 0;
    const unsigned char third = source.len > 2 ? (unsigned char)source.ptr[2] : 0;
    bool m = true;
    int len = 0;
    if (first == 226) {
        if (second == 136) {
            switch (third) {
                case 152:
                case 153:
                case 167:
                case 169:
                    len = 3;
                    break;
                case 168:
                case 170:
                    len = 3;
                    m = false;
                    break;
                default:
                    break;
            }
        } else if (second == 138) {
            switch (third) {
                case 147:
                case 151:
                case 152:
                case 153:
                case 155:
                case 160:
                case 161:
                    len = 3;
                    break;
                case 148:
                case 149:
                case 150:
                case 158:
                case 159:
                    len = 3;
                    m = false;
                    break;
                default:
                    break;
            }
        } else if (second == 152 && third == 133) {
            len = 3;
        }
    } else if (first == 194) {
        if (second == 177) {
            len = 2;
            m = false;
        }
    } else if (first == 195) {
        if (second == 151) len = 2;
    }
    if (mul) *mul = m;
    return len;
}

static void get_symbol(NimLexer *lexer, NimToken *tok) {
    int pos = lexer->cursor.pos;
    tok->offset_a = pos;
    while (true) {
        char c = B(pos);
        if ((c >= 'a' && c <= 'z') || is_digit(c) || (c >= 'A' && c <= 'Z')) {
            pos++;
        } else if (c == '_') {
            if (!is_symbol_byte(B(pos + 1))) {
                report_at(lexer, column_at(lexer, lexer->cursor.pos), SV_LIT("invalid token: trailing underscore"),
                          false);
                break;
            }
            pos++;
        } else if ((unsigned char)c >= 0x80) {
            if (starts_unicode_operator(c) &&
                nim_unicode_operator_length(sv_tail(lexer->cursor.source, (size_t)pos), NULL) != 0)
                break;
            pos++;
        } else {
            break;
        }
    }
    tok->offset_b = pos - 1;
    int id = 0;
    tok->ident = nim_ident_get(
        &lexer->cache, sv_sub(lexer->cursor.source, (size_t)lexer->cursor.pos, (size_t)(pos - lexer->cursor.pos)), &id);
    tok->has_ident = true;
    if (id < kKeywordLow || id > kKeywordHigh)
        tok->type = NIM_TOK_SYMBOL;
    else
        tok->type = (NimTokenKind)(id + NIM_TOK_SYMBOL);
    lexer->cursor.pos = pos;
}

static void end_operator(NimLexer *lexer, NimToken *tok, int pos) {
    int id = 0;
    tok->ident = nim_ident_get(
        &lexer->cache, sv_sub(lexer->cursor.source, (size_t)lexer->cursor.pos, (size_t)(pos - lexer->cursor.pos)), &id);
    tok->has_ident = true;
    if (id < kOprLow || id > kOprHigh)
        tok->type = NIM_TOK_OPR;
    else
        tok->type = (NimTokenKind)(id - kOprLow + NIM_TOK_COLON);
    lexer->cursor.pos = pos;
}

static void get_operator(NimLexer *lexer, NimToken *tok) {
    int pos = lexer->cursor.pos;
    tok->offset_a = pos;
    while (true) {
        char c = B(pos);
        if (is_operator(c)) {
            pos++;
        } else if (starts_unicode_operator(c)) {
            int n = nim_unicode_operator_length(sv_tail(lexer->cursor.source, (size_t)pos), NULL);
            if (n == 0) break;
            pos += n;
        } else {
            break;
        }
    }
    end_operator(lexer, tok, pos);
    tok->offset_b = pos - 1;
    tok->spacing = (uint8_t)(tok->spacing & ~(NIM_TRAILING | NIM_SPACING_EOF));
    bool trailing = false;
    while (B(pos) == ' ') {
        pos++;
        trailing = true;
    }
    if (B(pos) == kCR || B(pos) == kLF || B(pos) == kEOF)
        tok->spacing |= NIM_SPACING_EOF;
    else if (trailing)
        tok->spacing |= NIM_TRAILING;
}

int nim_token_precedence(const NimToken *tok) {
    enum { kMul = 9, kPlus = 8 };
    switch (tok->type) {
        case NIM_TOK_OPR: {
            const StrView s = tok->ident;
            if (s.len == 0) return 2;
            char rc = s.ptr[0];
            if (s.len > 1 && s.ptr[s.len - 1] == '>' &&
                (s.ptr[s.len - 2] == '-' || s.ptr[s.len - 2] == '~' || s.ptr[s.len - 2] == '='))
                return 0;
            const bool assignment = s.ptr[s.len - 1] == '=';
            switch (rc) {
                case '$':
                case '^':
                    return assignment ? 1 : 10;
                case '*':
                case '%':
                case '/':
                case '\\':
                    return assignment ? 1 : kMul;
                case '~':
                    return 8;
                case '+':
                case '-':
                case '|':
                    return assignment ? 1 : kPlus;
                case '&':
                    return assignment ? 1 : 7;
                case '=':
                case '<':
                case '>':
                case '!':
                    return 5;
                case '.':
                    return assignment ? 1 : 6;
                case '?':
                    return 2;
                default:
                    if (starts_unicode_operator(rc)) {
                        if (s.ptr[s.len - 1] == '=') return 1;
                        bool mul = true;
                        int n = nim_unicode_operator_length(s, &mul);
                        if (n != 0) return mul ? kMul : kPlus;
                        return 2;
                    }
                    return assignment ? 1 : 2;
            }
        }
        case NIM_TOK_DIV:
        case NIM_TOK_MOD:
        case NIM_TOK_SHL:
        case NIM_TOK_SHR:
            return 9;
        case NIM_TOK_DOT_DOT:
            return 6;
        case NIM_TOK_IN:
        case NIM_TOK_NOTIN:
        case NIM_TOK_IS:
        case NIM_TOK_ISNOT:
        case NIM_TOK_OF:
        case NIM_TOK_AS:
        case NIM_TOK_FROM:
            return 5;
        case NIM_TOK_AND:
            return 4;
        case NIM_TOK_OR:
        case NIM_TOK_XOR:
        case NIM_TOK_PTR:
        case NIM_TOK_REF:
            return 3;
        default:
            return -10;
    }
}

static void skip_multi_line_comment(NimLexer *lexer, NimToken *tok, int start, bool is_doc) {
    int pos = start;
    int to_strip = 0;
    tok->offset_a = pos;
    if (is_doc) {
        to_strip = column_at(lexer, pos);
        while (B(pos) == ' ') {
            pos++;
            to_strip++;
        }
        while (B(pos) == kCR || B(pos) == kLF) {
            pos = newline(lexer, pos);
            to_strip = 0;
            while (B(pos) == ' ') {
                pos++;
                to_strip++;
            }
        }
    }
    int nesting = 0;
    while (true) {
        char c = B(pos);
        if (c == '#') {
            if (is_doc) {
                if (B(pos + 1) == '#' && B(pos + 2) == '[') nesting++;
                str_push(&tok->literal, '#');
            } else if (B(pos + 1) == '[') {
                nesting++;
            }
            pos++;
        } else if (c == ']') {
            if (is_doc) {
                if (B(pos + 1) == '#' && B(pos + 2) == '#') {
                    if (nesting == 0) {
                        tok->offset_b = pos + 2;
                        pos += 3;
                        break;
                    }
                    nesting--;
                }
                str_push(&tok->literal, ']');
            } else if (B(pos + 1) == '#') {
                if (nesting == 0) {
                    tok->offset_b = pos + 1;
                    pos += 2;
                    break;
                }
                nesting--;
            }
            pos++;
        } else if (c == kCR || c == kLF) {
            tok->offset_b = pos;
            pos = newline(lexer, pos);
            if (lexer->nimpretty) str_push(&tok->literal, '\n');
            if (is_doc) {
                if (!lexer->nimpretty) str_push(&tok->literal, '\n');
                int k = to_strip;
                while (B(pos) == ' ' && k > 0) {
                    pos++;
                    k--;
                }
            }
        } else if (c == kEOF) {
            tok->offset_b = pos;
            report_at(lexer, pos - lexer->cursor.line_start, SV_LIT("end of multiline comment expected"), false);
            break;
        } else {
            if (is_doc || lexer->nimpretty) str_push(&tok->literal, c);
            pos++;
        }
    }
    lexer->cursor.pos = pos;
    if (lexer->nimpretty) tok->comment_offset_b = pos - 1;
}

static void scan_comment(NimLexer *lexer, NimToken *tok) {
    int pos = lexer->cursor.pos;
    tok->type = NIM_TOK_COMMENT;
    if (lexer->nimpretty) tok->comment_offset_a = pos;
    if (B(pos + 2) == '[') {
        skip_multi_line_comment(lexer, tok, pos + 3, true);
        return;
    }
    tok->offset_a = pos;
    pos += 2;
    int to_strip = 0;
    bool strip_init = false;
    while (true) {
        if (!strip_init) {
            while (B(pos) == ' ') {
                pos++;
                to_strip++;
            }
            if (B(pos) == kCR || B(pos) == kLF)
                to_strip = 0;
            else
                strip_init = true;
        }
        while (B(pos) != kCR && B(pos) != kLF && B(pos) != kEOF) str_push(&tok->literal, B(pos++));
        tok->offset_b = pos;
        pos = newline(lexer, pos);
        int indent = 0;
        while (B(pos) == ' ') {
            pos++;
            indent++;
        }
        if (B(pos) == '#' && B(pos + 1) == '#') {
            str_push(&tok->literal, '\n');
            pos += 2;
            if (strip_init) {
                int k = to_strip;
                while (B(pos) == ' ' && k > 0) {
                    pos++;
                    k--;
                }
            }
        } else {
            if ((unsigned char)B(pos) > ' ') lexer->indent_ahead = indent;
            tok->offset_b = pos;
            break;
        }
    }
    lexer->cursor.pos = pos;
    if (lexer->nimpretty) tok->comment_offset_b = pos - 1;
}

static void skip(NimLexer *lexer, NimToken *tok) {
    int pos = lexer->cursor.pos;
    tok->offset_a = pos;
    tok->spacing = (uint8_t)(tok->spacing & ~NIM_LEADING);
    bool has_comment = false;
    int comment_indent = lexer->curr_line_indent;
    if (lexer->nimpretty) {
        tok->comment_offset_a = pos;
        tok->comment_offset_b = pos;
        tok->line = -1;
    }
    while (true) {
        char c = B(pos);
        if (c == ' ') {
            pos++;
            tok->spacing |= NIM_LEADING;
        } else if (c == '\t') {
            report_at(lexer, pos - lexer->cursor.line_start, SV_LIT("tabs are not allowed, use spaces instead"), false);
            pos++;
        } else if (c == kCR || c == kLF) {
            pos = newline(lexer, pos);
            int indent = 0;
            while (true) {
                if (B(pos) == ' ') {
                    pos++;
                    indent++;
                } else if (B(pos) == '#' && B(pos + 1) == '[') {
                    if (lexer->nimpretty) {
                        has_comment = true;
                        if (tok->line < 0) {
                            tok->line = lexer->cursor.line;
                            comment_indent = indent;
                        }
                    }
                    int cstart = pos;
                    skip_multi_line_comment(lexer, tok, pos + 2, false);
                    pos = lexer->cursor.pos;
                    array_push(&lexer->plain_comments, ((NimCommentSpan){cstart, pos}));
                } else {
                    break;
                }
            }
            tok->spacing = (uint8_t)(tok->spacing & ~NIM_LEADING);
            if (lexer->nimpretty && B(pos) == '#' && tok->line < 0) comment_indent = indent;
            if ((unsigned char)B(pos) > ' ' && (B(pos) != '#' || B(pos + 1) == '#')) {
                tok->indent = indent;
                lexer->curr_line_indent = indent;
                break;
            }
        } else if (c == '#') {
            if (B(pos + 1) == '#') break;
            if (lexer->nimpretty) {
                has_comment = true;
                if (tok->line < 0) tok->line = lexer->cursor.line;
            }
            int cstart = pos;
            if (B(pos + 1) == '[') {
                skip_multi_line_comment(lexer, tok, pos + 2, false);
                pos = lexer->cursor.pos;
            } else {
                tok->offset_a = pos;
                while (B(pos) != kCR && B(pos) != kLF && B(pos) != kEOF) {
                    if (lexer->nimpretty) str_push(&tok->literal, B(pos));
                    pos++;
                }
                tok->offset_b = pos + 1;
                if (lexer->nimpretty) tok->comment_offset_b = pos + 1;
            }
            array_push(&lexer->plain_comments, ((NimCommentSpan){cstart, pos}));
        } else {
            break;
        }
    }
    lexer->cursor.pos = pos;
    if (lexer->nimpretty && has_comment) {
        tok->comment_offset_b = pos - 1;
        tok->type = NIM_TOK_COMMENT;
        tok->indent = comment_indent;
    }
}

static bool starts_negative_number(const NimLexer *lexer) {
    const int pos = lexer->cursor.pos;
    if (B(pos) != '-' || !is_digit(B(pos + 1))) return false;
    if (pos == 1) return true;
    switch (B(pos - 1)) {
        case ' ':
        case '\t':
        case '\n':
        case '\r':
        case ',':
        case ';':
        case '(':
        case '[':
        case '{':
            return true;
        default:
            return false;
    }
}

void nim_lexer_next(NimLexer *lexer, NimToken *tok) {
    nim_token_free(tok);
    if (lexer->indent_ahead >= 0) {
        tok->indent = lexer->indent_ahead;
        lexer->curr_line_indent = lexer->indent_ahead;
        lexer->indent_ahead = -1;
    } else {
        tok->indent = -1;
    }
    skip(lexer, tok);
    if (lexer->nimpretty && tok->type == NIM_TOK_COMMENT) {
        lexer->indent_ahead = lexer->curr_line_indent;
        tok->start = tok->comment_offset_a;
        tok->end = lexer->cursor.pos;
        return;
    }
    char c = B(lexer->cursor.pos);
    tok->line = lexer->cursor.line;
    tok->col = column_at(lexer, lexer->cursor.pos);
    tok->start = lexer->cursor.pos;
    if (is_symbol_start(c) && c != 'r' && c != 'R' && !starts_unicode_operator(c)) {
        get_symbol(lexer, tok);
    } else {
        switch (c) {
            case '#':
                scan_comment(lexer, tok);
                break;
            case '*':
                if (B(lexer->cursor.pos + 1) == ':' && !is_operator(B(lexer->cursor.pos + 2)))
                    end_operator(lexer, tok, lexer->cursor.pos + 1);
                else
                    get_operator(lexer, tok);
                break;
            case ',':
                tok->type = NIM_TOK_COMMA;
                lexer->cursor.pos++;
                break;
            case 'r':
            case 'R':
                if (B(lexer->cursor.pos + 1) == '"') {
                    lexer->cursor.pos++;
                    get_string(lexer, tok, NIM_STRING_RAW);
                } else {
                    get_symbol(lexer, tok);
                }
                break;
            case '(':
                lexer->cursor.pos++;
                if (B(lexer->cursor.pos) == '.' && B(lexer->cursor.pos + 1) != '.') {
                    tok->type = NIM_TOK_PAR_DOT_LE;
                    lexer->cursor.pos++;
                } else
                    tok->type = NIM_TOK_PAR_LE;
                break;
            case ')':
                tok->type = NIM_TOK_PAR_RI;
                lexer->cursor.pos++;
                break;
            case '[':
                lexer->cursor.pos++;
                if (B(lexer->cursor.pos) == '.' && B(lexer->cursor.pos + 1) != '.') {
                    tok->type = NIM_TOK_BRACKET_DOT_LE;
                    lexer->cursor.pos++;
                } else if (B(lexer->cursor.pos) == ':') {
                    tok->type = NIM_TOK_BRACKET_LE_COLON;
                    lexer->cursor.pos++;
                } else
                    tok->type = NIM_TOK_BRACKET_LE;
                break;
            case ']':
                tok->type = NIM_TOK_BRACKET_RI;
                lexer->cursor.pos++;
                break;
            case '.':
                if (B(lexer->cursor.pos + 1) == ']') {
                    tok->type = NIM_TOK_BRACKET_DOT_RI;
                    lexer->cursor.pos += 2;
                } else if (B(lexer->cursor.pos + 1) == '}') {
                    tok->type = NIM_TOK_CURLY_DOT_RI;
                    lexer->cursor.pos += 2;
                } else if (B(lexer->cursor.pos + 1) == ')') {
                    tok->type = NIM_TOK_PAR_DOT_RI;
                    lexer->cursor.pos += 2;
                } else
                    get_operator(lexer, tok);
                break;
            case '{':
                lexer->cursor.pos++;
                if (B(lexer->cursor.pos) == '.' && B(lexer->cursor.pos + 1) != '.') {
                    tok->type = NIM_TOK_CURLY_DOT_LE;
                    lexer->cursor.pos++;
                } else
                    tok->type = NIM_TOK_CURLY_LE;
                break;
            case '}':
                tok->type = NIM_TOK_CURLY_RI;
                lexer->cursor.pos++;
                break;
            case ';':
                tok->type = NIM_TOK_SEMI_COLON;
                lexer->cursor.pos++;
                break;
            case '`':
                tok->type = NIM_TOK_ACCENT;
                lexer->cursor.pos++;
                break;
            case '_':
                lexer->cursor.pos++;
                if (!is_symbol_byte(B(lexer->cursor.pos)) && B(lexer->cursor.pos) != '_') {
                    tok->type = NIM_TOK_SYMBOL;
                    tok->ident = nim_ident_get(&lexer->cache, SV_LIT("_"), NULL);
                    tok->has_ident = true;
                } else {
                    str_push(&tok->literal, c);
                    tok->type = NIM_TOK_INVALID;
                    invalid_token(lexer, c);
                }
                break;
            case '"': {
                const NimStringMode mode = lexer->cursor.pos > 0 && is_symbol_byte(B(lexer->cursor.pos - 1))
                                               ? NIM_STRING_GENERALIZED
                                               : NIM_STRING_NORMAL;
                get_string(lexer, tok, mode);
                if (mode == NIM_STRING_GENERALIZED) tok->type = (NimTokenKind)(tok->type + 2);
                break;
            }
            case '\'':
                tok->type = NIM_TOK_CHAR_LIT;
                get_character(lexer, tok);
                tok->type = NIM_TOK_CHAR_LIT;
                break;
            default:
                if (starts_unicode_operator(c)) {
                    if (nim_unicode_operator_length(sv_tail(lexer->cursor.source, (size_t)lexer->cursor.pos), NULL) !=
                        0)
                        get_operator(lexer, tok);
                    else
                        get_symbol(lexer, tok);
                } else if (is_digit(c) || starts_negative_number(lexer)) {
                    get_number(lexer, tok);
                    char d = B(lexer->cursor.pos);
                    if (is_symbol_byte(d) || d == '_') {
                        if (!(starts_unicode_operator(d) &&
                              nim_unicode_operator_length(sv_tail(lexer->cursor.source, (size_t)lexer->cursor.pos),
                                                          NULL) != 0))
                            report_at(lexer, column_at(lexer, lexer->cursor.pos),
                                      SV_LIT("invalid token: no whitespace between number and identifier"), false);
                    }
                } else if (is_operator(c)) {
                    get_operator(lexer, tok);
                } else if (c == kEOF) {
                    tok->type = NIM_TOK_EOF;
                    tok->indent = 0;
                } else {
                    str_push(&tok->literal, c);
                    tok->type = NIM_TOK_INVALID;
                    invalid_token(lexer, c);
                    lexer->cursor.pos++;
                }
                break;
        }
    }
    tok->end = lexer->cursor.pos;
}

#undef B

int nim_indent_width(StrView source) {
    NimLexer lexer;
    nim_lexer_init(&lexer, source, true, NULL, NULL);
    NimToken token = {0};
    NimTokenKind previous = NIM_TOK_EOF;
    int result = 0;
    do {
        nim_lexer_next(&lexer, &token);
        if (token.indent > 0 && (previous == NIM_TOK_COLON || previous == NIM_TOK_EQUALS || previous == NIM_TOK_TYPE ||
                                 previous == NIM_TOK_CONST || previous == NIM_TOK_LET || previous == NIM_TOK_VAR ||
                                 previous == NIM_TOK_USING)) {
            result = token.indent;
            break;
        }
        previous = token.type;
    } while (token.type != NIM_TOK_EOF);
    nim_token_free(&token);
    nim_lexer_free(&lexer);
    return result;
}

static Str float_text(double number) {
    if (isnan(number)) return str_from(SV_LIT("nan"));
    if (isinf(number)) return str_from(number > 0 ? SV_LIT("inf") : SV_LIT("-inf"));
    char bytes[64];
    for (int precision = 1; precision <= 17; ++precision) {
        snprintf(bytes, sizeof(bytes), "%.*g", precision, number);
        if (strtod(bytes, NULL) == number) break;
    }
    Str out = str_from(sv_from_cstr(bytes));
    if (sv_find_any(str_view(&out), ".en", 0) == SV_NPOS) str_append_cstr(&out, ".0");
    return out;
}

Str nim_token_string(const NimToken *tok) {
    const NimTokenKind kind = tok->type;
    if (kind >= NIM_TOK_INT_LIT && kind <= NIM_TOK_INT64_LIT) return str_printf("%" PRId64, tok->i_number);
    if (kind >= NIM_TOK_FLOAT_LIT && kind <= NIM_TOK_FLOAT64_LIT) return float_text(tok->f_number);
    if (kind == NIM_TOK_INVALID || (kind >= NIM_TOK_STR_LIT && kind <= NIM_TOK_CHAR_LIT) || kind == NIM_TOK_COMMENT)
        return str_from(str_view(&tok->literal));
    if ((kind >= NIM_TOK_PAR_LE && kind <= NIM_TOK_COLON) || kind == NIM_TOK_EOF || kind == NIM_TOK_ACCENT)
        return str_from(sv_from_cstr(nim_token_name(kind)));
    return str_from(tok->has_ident ? tok->ident : (StrView){0});
}

Str nim_pretty_token(const NimToken *tok) {
    if (!nim_token_is_keyword(tok->type)) return nim_token_string(tok);
    Str text = str_from(SV_LIT("keyword "));
    str_append(&text, tok->ident);
    return text;
}

static StrView own_text(Arena *arena, StrView text) {
    return text.len ? sv_make(arena_strndup(arena, text.ptr, text.len), text.len) : (StrView){0};
}

static void collect_error(void *context, int line, int col, StrView message, bool warning) {
    if (warning) return;
    NimTokens *result = context;
    array_push(&result->errors, ((NimLexDiagnostic){line, col, own_text(&result->text, message), false}));
}

NimTokens nim_tokenize(StrView source) {
    NimTokens result = {0};
    arena_init(&result.text);
    NimLexer lexer;
    nim_lexer_init(&lexer, source, true, collect_error, &result);
    NimTokenKind kind;
    do {
        NimToken token = {0};
        nim_lexer_next(&lexer, &token);
        token.ident = own_text(&result.text, token.ident);
        kind = token.type;
        array_push(&result.tokens, token);
    } while (kind != NIM_TOK_EOF && result.tokens.len < 50000000);
    nim_lexer_free(&lexer);
    return result;
}

void nim_tokens_free(NimTokens *result) {
    for (size_t i = 0; i < result->tokens.len; ++i) nim_token_free(&result->tokens.items[i]);
    array_free(&result->tokens);
    array_free(&result->errors);
    arena_free(&result->text);
    *result = (NimTokens){0};
}
