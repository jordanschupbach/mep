#include "objc_lsp_lex.h"

#include <ctype.h>

bool objc_ident_start(unsigned char c) { return isalpha(c) || c == '_' || c == '$' || c >= 0x80; }
bool objc_ident_char(unsigned char c) { return isalnum(c) || c == '_' || c == '$' || c >= 0x80; }

typedef struct Lexer {
    StrView source;
    size_t pos;
    int line, col;
} Lexer;

static void advance(Lexer *lexer, size_t count) {
    for (size_t i = 0; i < count && lexer->pos < lexer->source.len; ++i) {
        if (lexer->source.ptr[lexer->pos] == '\n') {
            ++lexer->line;
            lexer->col = 0;
        } else {
            ++lexer->col;
        }
        ++lexer->pos;
    }
}

static void lex_string(Lexer *lexer, char quote) {
    advance(lexer, 1);
    while (lexer->pos < lexer->source.len) {
        const char byte = lexer->source.ptr[lexer->pos];
        if (byte == '\n' || byte == quote) break;
        advance(lexer, byte == '\\' && lexer->pos + 1 < lexer->source.len ? 2 : 1);
    }
    if (lexer->pos < lexer->source.len && lexer->source.ptr[lexer->pos] == quote) advance(lexer, 1);
}

static void match_brackets(StrView source, ObjcLex *out) {
    ARRAY(int) stack = ARRAY_INIT;
    for (size_t i = 0; i < out->significant.len; ++i) array_push(&out->match, -1);
    for (size_t i = 0; i < out->significant.len; ++i) {
        const ObjcToken *token = &out->tokens.items[out->significant.items[i]];
        if (token->kind != OBJC_TOKEN_PUNCT || token->end_off - token->off != 1) continue;
        const char byte = source.ptr[token->off];
        if (byte == '(' || byte == '[' || byte == '{') {
            array_push(&stack, (int)i);
        } else if (byte == ')' || byte == ']' || byte == '}') {
            const char open = byte == ')' ? '(' : byte == ']' ? '[' : '{';
            // Discard unbalanced inner brackets when a matching opener is found.
            for (size_t j = stack.len; j-- > 0;) {
                const int partner = stack.items[j];
                const ObjcToken *candidate = &out->tokens.items[out->significant.items[partner]];
                if (source.ptr[candidate->off] == open) {
                    out->match.items[partner] = (int)i;
                    out->match.items[i] = partner;
                    stack.len = j;
                    break;
                }
            }
        }
    }
    array_free(&stack);
}

ObjcLex objc_lex(StrView source) {
    ObjcLex out = {0};
    Lexer lexer = {.source = source};
    bool line_start = true;
    while (lexer.pos < source.len) {
        const char c = source.ptr[lexer.pos];
        const char next = source.len - lexer.pos > 1 ? source.ptr[lexer.pos + 1] : '\0';
        if (c == '\n') {
            advance(&lexer, 1);
            line_start = true;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            advance(&lexer, 1);
            continue;
        }
        if (c == '\\' && (next == '\n' || next == '\r')) {
            advance(&lexer, 1);
            continue;
        }
        ObjcToken t = {0};
        t.off = lexer.pos;
        t.line = lexer.line;
        t.col = lexer.col;
        if (c == '#' && line_start) {
            // A preprocessor line, continuations included (a comment inside ends it at the line end).
            while (lexer.pos < source.len && source.ptr[lexer.pos] != '\n') {
                const char current = source.ptr[lexer.pos];
                const char following = source.len - lexer.pos > 1 ? source.ptr[lexer.pos + 1] : '\0';
                if (current == '\\' && following == '\n') {
                    advance(&lexer, 2);
                    continue;
                }
                if (current == '/' && following == '*') {
                    const size_t close = sv_find(source, SV_LIT("*/"), lexer.pos + 2);
                    advance(&lexer, (close == SV_NPOS ? source.len : close + 2) - lexer.pos);
                    continue;
                }
                if (current == '/' && following == '/') {
                    while (lexer.pos < source.len && source.ptr[lexer.pos] != '\n') advance(&lexer, 1);
                    break;
                }
                advance(&lexer, 1);
            }
            t.kind = OBJC_TOKEN_PREPROC;
        } else if (c == '/' && next == '/') {
            const bool doc = lexer.pos + 2 < source.len && (source.ptr[lexer.pos + 2] == '/' || source.ptr[lexer.pos + 2] == '!') &&
                             !(lexer.pos + 3 < source.len && source.ptr[lexer.pos + 2] == '/' && source.ptr[lexer.pos + 3] == '/');
            while (lexer.pos < source.len && source.ptr[lexer.pos] != '\n') advance(&lexer, 1);
            t.kind = doc ? OBJC_TOKEN_DOC : OBJC_TOKEN_COMMENT;
        } else if (c == '/' && next == '*') {
            const bool doc = lexer.pos + 2 < source.len && (source.ptr[lexer.pos + 2] == '*' || source.ptr[lexer.pos + 2] == '!') &&
                             !(lexer.pos + 3 < source.len && source.ptr[lexer.pos + 3] == '/');
            const size_t close = sv_find(source, SV_LIT("*/"), lexer.pos + 2);
            advance(&lexer, (close == SV_NPOS ? source.len : close + 2) - lexer.pos);
            t.kind = doc ? OBJC_TOKEN_DOC : OBJC_TOKEN_COMMENT;
        } else if (c == '@' && next == '"') {
            advance(&lexer, 1);
            lex_string(&lexer, '"');
            t.kind = OBJC_TOKEN_STRING;
        } else if (c == '@' && objc_ident_start((unsigned char)next)) {
            advance(&lexer, 1);
            while (lexer.pos < source.len && objc_ident_char((unsigned char)source.ptr[lexer.pos])) advance(&lexer, 1);
            t.kind = OBJC_TOKEN_AT_WORD;
        } else if (c == '"') {
            lex_string(&lexer, '"');
            t.kind = OBJC_TOKEN_STRING;
        } else if (c == '\'') {
            lex_string(&lexer, '\'');
            t.kind = OBJC_TOKEN_CHAR;
        } else if (objc_ident_start((unsigned char)c)) {
            // L"..", u8"..": a prefixed string.
            size_t e = lexer.pos;
            while (e < source.len && objc_ident_char((unsigned char)source.ptr[e])) e++;
            if (e < source.len && (source.ptr[e] == '"' || source.ptr[e] == '\'') && e - lexer.pos <= 2 &&
                (source.ptr[lexer.pos] == 'L' || source.ptr[lexer.pos] == 'u' || source.ptr[lexer.pos] == 'U')) {
                advance(&lexer, e - lexer.pos);
                lex_string(&lexer, source.ptr[lexer.pos]);
                t.kind = OBJC_TOKEN_STRING;
            } else {
                advance(&lexer, e - lexer.pos);
                t.kind = OBJC_TOKEN_IDENT;
            }
        } else if (isdigit((unsigned char)c) ||
                   (c == '.' && isdigit((unsigned char)next))) {
            while (lexer.pos < source.len) {
                const char d = source.ptr[lexer.pos];
                if (isalnum((unsigned char)d) || d == '.' || d == '_' || d == '\'') {
                    const bool exp = (d == 'e' || d == 'E' || d == 'p' || d == 'P');
                    advance(&lexer, 1);
                    if (exp && lexer.pos < source.len && (source.ptr[lexer.pos] == '+' || source.ptr[lexer.pos] == '-'))
                        advance(&lexer, 1);
                } else {
                    break;
                }
            }
            t.kind = OBJC_TOKEN_NUMBER;
        } else {
            static const char *const kOps[] = {"...", "<<=", ">>=", "->", "++", "--", "<<", ">>", "<=", ">=", "==",
                                               "!=", "&&", "||", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=",
                                               "::"};
            size_t n = 1;
            for (size_t i = 0; i < sizeof(kOps) / sizeof(*kOps); ++i) {
                const char *op = kOps[i];
                const size_t len = strlen(op);
                if (sv_starts_with(sv_tail(source, lexer.pos), sv_make(op, len))) {
                    n = len;
                    break;
                }
            }
            advance(&lexer, n);
            t.kind = OBJC_TOKEN_PUNCT;
        }
        t.end_off = lexer.pos;
        t.end_line = lexer.line;
        t.end_col = lexer.col;
        if (t.kind != OBJC_TOKEN_COMMENT && t.kind != OBJC_TOKEN_DOC) {
            line_start = false;
            if (t.kind != OBJC_TOKEN_PREPROC) array_push(&out.significant, (int)out.tokens.len);
        }
        array_push(&out.tokens, t);
    }
    match_brackets(source, &out);
    return out;
}

void objc_lex_free(ObjcLex *lex) {
    array_free(&lex->match);
    array_free(&lex->significant);
    array_free(&lex->tokens);
}
