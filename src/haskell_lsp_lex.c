#include "haskell_lsp_lex.h"

#include <ctype.h>
#include <string.h>

bool haskell_id_start(unsigned char c) { return isalpha(c) || c == '_' || c >= 0x80; }
bool haskell_id_char(unsigned char c) { return isalnum(c) || c == '_' || c == '\'' || c >= 0x80; }
bool haskell_symbol_char(unsigned char c) { return c != 0 && strchr("!#$%&*+./<=>?@\\^|-~:", c) != NULL; }

static bool contains(StrView name, const char *const *words, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (sv_eq_cstr(name, words[i])) return true;
    }
    return false;
}

bool haskell_keyword(StrView name) {
    static const char *const words[] = {
        "case", "class", "data", "default", "deriving", "do", "else", "foreign", "if", "import", "in", "infix",
        "infixl", "infixr", "instance", "let", "module", "newtype", "of", "then", "type", "where", "_", "mdo",
    };
    return contains(name, words, sizeof(words) / sizeof(*words));
}

static bool reserved_op(StrView name) {
    static const char *const words[] = {"..", ":", "::", "=", "\\", "|", "<-", "->", "@", "~", "=>"};
    return contains(name, words, sizeof(words) / sizeof(*words));
}

static HaskellToken *push_token(HaskellTokens *out, StrView source, int line, size_t line_start,
                                 HaskellTokenKind kind, size_t a, size_t b, int start_line, size_t start_offset) {
    StrView text = sv_sub(source, a, b - a);
    HaskellToken token = {.kind = kind, .text = text, .name = text, .line = start_line,
                          .col = (int)(a - start_offset), .end_line = line, .end_col = (int)(b - line_start), .off = a};
    array_push(out, token);
    return &out->items[out->len - 1];
}

HaskellTokens haskell_lex(StrView s) {
    HaskellTokens out = ARRAY_INIT;
    array_reserve(&out, s.len / 4);
    size_t i = 0;
    int line = 0;
    size_t line_start = 0;
    const size_t n = s.len;
    while (i < n) {
        const unsigned char c = (unsigned char)(s.ptr[i]);
        if (c == '\n') {
            i++;
            line++;
            line_start = i;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            i++;
            continue;
        }
        const size_t a = i;
        const int l0 = line;
        const size_t ls0 = line_start;
        // CPP (`#if`, `#define`) and a shebang: a `#` in column 0 starts a directive line.
        if (c == '#' && i == line_start && i + 1 < n && (isalpha((unsigned char)(s.ptr[i + 1])) || s.ptr[i + 1] == '!')) {
            while (i < n && s.ptr[i] != '\n') {
                if (s.ptr[i] == '\\' && i + 1 < n && s.ptr[i + 1] == '\n') {
                    i += 2;
                    line++;
                    line_start = i;
                    continue;
                }
                i++;
            }
            push_token(&out, s, line, line_start, HS_TOK_CPP, a, i, l0, ls0);
            continue;
        }
        if (c == '{' && i + 1 < n && s.ptr[i + 1] == '-') {
            const bool pragma = i + 2 < n && s.ptr[i + 2] == '#';
            int depth = 0;
            while (i < n) {
                if (s.ptr[i] == '{' && i + 1 < n && s.ptr[i + 1] == '-') {
                    depth++;
                    i += 2;
                } else if (s.ptr[i] == '-' && i + 1 < n && s.ptr[i + 1] == '}') {
                    depth--;
                    i += 2;
                    if (depth == 0) break;
                } else {
                    if (s.ptr[i] == '\n') {
                        line++;
                        line_start = i + 1;
                    }
                    i++;
                }
            }
            push_token(&out, s, line, line_start, pragma ? HS_TOK_PRAGMA : HS_TOK_COMMENT, a, i, l0, ls0);
            continue;
        }
        if (haskell_symbol_char(c)) {
            size_t j = i;
            while (j < n && haskell_symbol_char((unsigned char)(s.ptr[j]))) j++;
            bool dashes = j - i >= 2;
            for (size_t k = i; k < j && dashes; k++) dashes = s.ptr[k] == '-';
            if (dashes) {
                while (i < n && s.ptr[i] != '\n') i++;
                push_token(&out, s, line, line_start, HS_TOK_COMMENT, a, i, l0, ls0);
                continue;
            }
            i = j;
            const StrView op = sv_sub(s, a, j - a);
            push_token(&out, s, line, line_start, reserved_op(op) ? HS_TOK_RESERVED_OP : op.ptr[0] == ':' ? HS_TOK_CON_SYM : HS_TOK_VAR_SYM, a, j, l0, ls0);
            continue;
        }
        if (haskell_id_start(c)) {
            // A name, qualified by any number of `Conid.` segments.
            size_t seg = i;  // start of the current segment
            for (;;) {
                size_t j = seg;
                while (j < n && haskell_id_char((unsigned char)(s.ptr[j]))) j++;
                const bool upper = isupper((unsigned char)(s.ptr[seg])) != 0;
                if (upper && j + 1 < n && s.ptr[j] == '.') {
                    const unsigned char d = (unsigned char)(s.ptr[j + 1]);
                    if (haskell_id_start(d)) {
                        seg = j + 1;
                        continue;
                    }
                    if (haskell_symbol_char(d)) {
                        // A qualified operator: `M.+`, `P.>>=`.
                        size_t k = j + 1;
                        while (k < n && haskell_symbol_char((unsigned char)(s.ptr[k]))) k++;
                        i = k;
                        HaskellToken *t = push_token(&out, s, line, line_start, s.ptr[j + 1] == ':' ? HS_TOK_CON_SYM : HS_TOK_VAR_SYM, a, k, l0, ls0);
                        t->qual = sv_sub(s, a, j - a);
                        t->name = sv_sub(s, j + 1, k - j - 1);
                        goto next;
                    }
                }
                i = j;
                {
                    const StrView whole = sv_sub(s, a, j - a);
                    const StrView last = sv_sub(s, seg, j - seg);
                    HaskellTokenKind kind = upper ? HS_TOK_CON_ID : HS_TOK_VAR_ID;
                    if (seg == a && haskell_keyword(whole)) kind = HS_TOK_KEYWORD;
                    HaskellToken *t = push_token(&out, s, line, line_start, kind, a, j, l0, ls0);
                    if (seg > a) t->qual = sv_sub(s, a, seg - a - 1);
                    t->name = last;
                }
                break;
            }
            continue;
        }
        if (isdigit(c)) {
            i++;
            while (i < n && (isalnum((unsigned char)(s.ptr[i])) || s.ptr[i] == '_' ||
                             (s.ptr[i] == '.' && i + 1 < n && isdigit((unsigned char)(s.ptr[i + 1]))) ||
                             ((s.ptr[i] == '+' || s.ptr[i] == '-') && (s.ptr[i - 1] == 'e' || s.ptr[i - 1] == 'E') &&
                              !(s.ptr[a] == '0' && i > a + 1 && (s.ptr[a + 1] == 'x' || s.ptr[a + 1] == 'X'))))) {
                i++;
            }
            push_token(&out, s, line, line_start, HS_TOK_NUMBER, a, i, l0, ls0);
            continue;
        }
        if (c == '"') {
            i++;
            while (i < n && s.ptr[i] != '"') {
                if (s.ptr[i] == '\\' && i + 1 < n) {
                    if (isspace((unsigned char)(s.ptr[i + 1]))) {
                        // A string gap: `\` whitespace `\`.
                        i++;
                        while (i < n && isspace((unsigned char)(s.ptr[i]))) {
                            if (s.ptr[i] == '\n') {
                                line++;
                                line_start = i + 1;
                            }
                            i++;
                        }
                        if (i < n && s.ptr[i] == '\\') i++;
                        continue;
                    }
                    i += 2;
                    continue;
                }
                if (s.ptr[i] == '\n') break;
                i++;
            }
            if (i < n && s.ptr[i] == '"') i++;
            push_token(&out, s, line, line_start, HS_TOK_STRING, a, i, l0, ls0);
            continue;
        }
        if (c == '\'') {
            // 'x', '\n', '\'' -- else a Template Haskell quote ('name, ''Type).
            size_t j = i + 1;
            if (j < n && s.ptr[j] == '\\') {
                j++;
                while (j < n && s.ptr[j] != '\'' && s.ptr[j] != '\n' && j - i < 12) j++;
            } else if (j < n && s.ptr[j] != '\n') {
                j++;
                while (j < n && ((unsigned char)(s.ptr[j]) & 0xC0) == 0x80) j++;
            }
            if (j < n && s.ptr[j] == '\'' && j > i + 1) {
                i = j + 1;
                push_token(&out, s, line, line_start, HS_TOK_CHAR, a, i, l0, ls0);
                continue;
            }
            i++;
            push_token(&out, s, line, line_start, HS_TOK_SPECIAL, a, i, l0, ls0);
            continue;
        }
        i++;
        push_token(&out, s, line, line_start, HS_TOK_SPECIAL, a, i, l0, ls0);
    next:;
    }
    int last_line = -1;
    for (size_t j = 0; j < out.len; j++) {
        HaskellToken *t = &out.items[j];
        if (t->kind == HS_TOK_COMMENT || t->kind == HS_TOK_PRAGMA || t->kind == HS_TOK_CPP) continue;
        t->first = t->line != last_line;
        last_line = t->end_line;
    }
    return out;
}

void haskell_tokens_free(HaskellTokens *tokens) {
    array_free(tokens);
}
