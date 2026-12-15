#include "php_lex.h"

#include <ctype.h>
#include <string.h>

static bool ident_start(unsigned char c) { return isalpha(c) || c == '_' || c >= 0x80; }
static bool ident_char(unsigned char c) { return isalnum(c) || c == '_' || c >= 0x80; }

static const char *const keywords[] = {
    "abstract", "and", "array", "as", "break", "callable", "case", "catch",
    "class", "clone", "const", "continue", "declare", "default", "die", "do",
    "echo", "else", "elseif", "empty", "enddeclare", "endfor", "endforeach", "endif",
    "endswitch", "endwhile", "eval", "exit", "extends", "final", "finally", "fn",
    "for", "foreach", "function", "global", "goto", "if", "implements", "include",
    "include_once", "instanceof", "insteadof", "interface", "isset", "list", "match", "namespace",
    "new", "or", "print", "private", "protected", "public", "readonly", "require",
    "require_once", "return", "static", "switch", "throw", "trait", "try", "unset",
    "use", "var", "while", "xor", "yield",
};

bool php_is_keyword(StrView word) {
    char lower[13];
    if (!word.len || word.len >= sizeof(lower)) return false;
    for (size_t i = 0; i < word.len; ++i) lower[i] = (char)tolower((unsigned char)word.ptr[i]);
    const StrView folded = sv_make(lower, word.len);
    size_t first = 0, end = sizeof(keywords) / sizeof(keywords[0]);
    while (first < end) {
        const size_t mid = first + (end - first) / 2;
        const int order = sv_cmp(folded, sv_from_cstr(keywords[mid]));
        if (!order) return true;
        if (order < 0) end = mid;
        else first = mid + 1;
    }
    return false;
}

static const char *const operators[] = {
    "<<=", ">>=", "**=", "...", "<=>", "===", "!==", "?\?=", "?->",
    "**", "++", "--", "->", "=>", "::", "==", "!=", "<>", "<=", ">=", "&&", "||", "??", "+=", "-=", "*=",
    "/=", ".=", "%=", "&=", "|=", "^=", "<<", ">>", "#[",
};

typedef struct {
    StrView source;
    PhpTokens tokens;
    bool code;
    size_t pos, line_start;
    int line;
} Lexer;

static void advance_to(Lexer *lex, size_t end) {
    for (; lex->pos < end; ++lex->pos) {
        if (lex->source.ptr[lex->pos] == '\n') {
            ++lex->line;
            lex->line_start = lex->pos + 1;
        }
    }
}

static void emit(Lexer *lex, PhpTokenKind kind, size_t end) {
    const size_t start = lex->pos;
    PhpToken token = {
        .kind = kind,
        .text = sv_sub(lex->source, start, end - start),
        .offset = start,
        .line = lex->line,
        .col = (int)(start - lex->line_start),
    };
    advance_to(lex, end);
    token.end_line = lex->line;
    if (end > start && lex->source.ptr[end - 1] == '\n') --token.end_line;
    array_push(&lex->tokens, token);
}

static bool at(const Lexer *lex, const char *literal, size_t pos) {
    return sv_starts_with(sv_tail(lex->source, pos), sv_from_cstr(literal));
}

static bool at_i(const Lexer *lex, const char *literal, size_t pos) {
    const StrView word = sv_from_cstr(literal);
    return sv_eq_ignore_ascii_case(sv_sub(lex->source, pos, word.len), word);
}

static size_t skip_quoted(const Lexer *lex, size_t j);

// The length of an open tag at `pos` (<?php followed by a blank or the end, <?=, <?), else 0.
static size_t open_tag_at(const Lexer *lex, size_t pos) {
    if (!at(lex, "<?", pos)) return 0;
    if (at_i(lex, "<?php", pos)) {
        const size_t after = pos + 5;
        if (after >= lex->source.len || isspace((unsigned char)lex->source.ptr[after])) return 5;
        return 0;
    }
    if (at(lex, "<?=", pos)) return 3;
    if (pos + 2 < lex->source.len && lex->source.ptr[pos + 2] == 'x' && at(lex, "<?xml", pos)) return 0;
    return 2;
}

static void html(Lexer *lex) {
    size_t j = lex->pos;
    while (j < lex->source.len && open_tag_at(lex, j) == 0) j++;
    if (j > lex->pos) emit(lex, PHP_TOK_INLINE_HTML, j);
    if (lex->pos < lex->source.len) {
        emit(lex, PHP_TOK_OPEN_TAG, lex->pos + open_tag_at(lex, lex->pos));
        lex->code = true;
    }
}

// Skips a {$...} / ${...} interpolation starting at `j` (on the `{`); returns the index after its `}`.
static size_t skip_braced(const Lexer *lex, size_t j) {
    int depth = 0;
    while (j < lex->source.len) {
        const char c = lex->source.ptr[j];
        if (c == '{') {
            depth++;
        } else if (c == '}') {
            if (--depth <= 0) return j + 1;
        } else if (c == '\'' || c == '"' || c == '`') {
            j = skip_quoted(lex, j);
            continue;
        }
        j++;
    }
    return j;
}

// Index after the quoted string starting at `j`.
static size_t skip_quoted(const Lexer *lex, size_t j) {
    const char q = lex->source.ptr[j++];
    while (j < lex->source.len) {
        const char c = lex->source.ptr[j];
        if (c == '\\') {
            j += 2;
            continue;
        }
        if (c == q) return j + 1;
        if (q != '\'' && c == '{' && j + 1 < lex->source.len && lex->source.ptr[j + 1] == '$') {
            j = skip_braced(lex, j);
            continue;
        }
        if (q != '\'' && c == '$' && j + 1 < lex->source.len && lex->source.ptr[j + 1] == '{') {
            j = skip_braced(lex, j + 1);
            continue;
        }
        j++;
    }
    return lex->source.len;
}

// <<<ID / <<<"ID" / <<<'ID' at lex->pos: the end of the literal (after the closing label), or 0 if not one.
static size_t heredoc_end(const Lexer *lex) {
    size_t j = lex->pos + 3;
    while (j < lex->source.len && (lex->source.ptr[j] == ' ' || lex->source.ptr[j] == '\t')) j++;
    char quote = 0;
    if (j < lex->source.len && (lex->source.ptr[j] == '\'' || lex->source.ptr[j] == '"')) quote = lex->source.ptr[j++];
    if (j >= lex->source.len || !ident_start((unsigned char)lex->source.ptr[j])) return 0;
    const size_t ls = j;
    while (j < lex->source.len && ident_char((unsigned char)lex->source.ptr[j])) j++;
    const StrView label = sv_sub(lex->source, ls, j - ls);
    if (quote) {
        if (j >= lex->source.len || lex->source.ptr[j] != quote) return 0;
        j++;
    }
    if (j < lex->source.len && lex->source.ptr[j] == '\r') j++;
    if (j >= lex->source.len || lex->source.ptr[j] != '\n') return 0;
    j++;
    // Lines until one whose first non-blank text is the label, not followed by a name character.
    while (j < lex->source.len) {
        size_t k = j;
        while (k < lex->source.len && (lex->source.ptr[k] == ' ' || lex->source.ptr[k] == '\t')) k++;
        if (sv_starts_with(sv_tail(lex->source, k), label) &&
            (k + label.len >= lex->source.len || !ident_char((unsigned char)lex->source.ptr[k + label.len]))) {
            return k + label.len;
        }
        const size_t nl = sv_find_char(lex->source, '\n', j);
        if (nl == SV_NPOS) return lex->source.len;
        j = nl + 1;
    }
    return lex->source.len;
}

static void code(Lexer *lex) {
    const char c = lex->source.ptr[lex->pos];
    const unsigned char uc = (unsigned char)c;
    if (c == '\n') {
        emit(lex, PHP_TOK_NEWLINE, lex->pos + 1);
        return;
    }
    if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
        advance_to(lex, lex->pos + 1);
        return;
    }
    if (at(lex, "?>", lex->pos)) {
        emit(lex, PHP_TOK_CLOSE_TAG, lex->pos + 2);
        lex->code = false;
        // PHP eats one newline right after ?>; it stays a Newline token here for the line structure.
        if (lex->pos < lex->source.len && lex->source.ptr[lex->pos] == '\n') emit(lex, PHP_TOK_NEWLINE, lex->pos + 1);
        else if (at(lex, "\r\n", lex->pos)) emit(lex, PHP_TOK_NEWLINE, lex->pos + 2);
        return;
    }
    if (at(lex, "/*", lex->pos)) {
        size_t e = sv_find(lex->source, SV_LIT("*/"), lex->pos + 2);
        e = e == SV_NPOS ? lex->source.len : e + 2;
        const bool doc = at(lex, "/**", lex->pos) && lex->pos + 3 < lex->source.len && lex->source.ptr[lex->pos + 3] != '/' && e - lex->pos > 4;
        emit(lex, doc ? PHP_TOK_DOC_COMMENT : PHP_TOK_COMMENT, e);
        return;
    }
    if (at(lex, "//", lex->pos) || (c == '#' && !at(lex, "#[", lex->pos))) {
        size_t j = lex->pos;
        while (j < lex->source.len && lex->source.ptr[j] != '\n' && !at(lex, "?>", j)) j++;
        size_t e = j;
        while (e > lex->pos && (lex->source.ptr[e - 1] == ' ' || lex->source.ptr[e - 1] == '\t' || lex->source.ptr[e - 1] == '\r')) e--;
        emit(lex, PHP_TOK_COMMENT, e);
        return;
    }
    if (c == '$' && lex->pos + 1 < lex->source.len && ident_start((unsigned char)lex->source.ptr[lex->pos + 1])) {
        size_t j = lex->pos + 1;
        while (j < lex->source.len && ident_char((unsigned char)lex->source.ptr[j])) j++;
        emit(lex, PHP_TOK_VARIABLE, j);
        return;
    }
    if (ident_start(uc) || (c == '\\' && lex->pos + 1 < lex->source.len && ident_start((unsigned char)lex->source.ptr[lex->pos + 1]))) {
        size_t j = lex->pos;
        if (lex->source.ptr[j] == '\\') j++;
        for (;;) {
            while (j < lex->source.len && ident_char((unsigned char)lex->source.ptr[j])) j++;
            if (j + 1 < lex->source.len && lex->source.ptr[j] == '\\' && ident_start((unsigned char)lex->source.ptr[j + 1])) {
                j++;
                continue;
            }
            break;
        }
        const StrView word = sv_sub(lex->source, lex->pos, j - lex->pos);
        const bool kw = sv_find_char(word, '\\', 0) == SV_NPOS && php_is_keyword(word);
        emit(lex, kw ? PHP_TOK_KEYWORD : PHP_TOK_NAME, j);
        return;
    }
    if (isdigit(uc) || (c == '.' && lex->pos + 1 < lex->source.len && isdigit((unsigned char)lex->source.ptr[lex->pos + 1]))) {
        size_t j = lex->pos;
        if (c == '0' && j + 1 < lex->source.len && strchr("xXbBoO", lex->source.ptr[j + 1])) {
            j += 2;
            while (j < lex->source.len && (isxdigit((unsigned char)lex->source.ptr[j]) || lex->source.ptr[j] == '_')) j++;
        } else {
            while (j < lex->source.len && (isdigit((unsigned char)lex->source.ptr[j]) || lex->source.ptr[j] == '_')) j++;
            if (j < lex->source.len && lex->source.ptr[j] == '.' && !at(lex, "..", j)) {
                j++;
                while (j < lex->source.len && (isdigit((unsigned char)lex->source.ptr[j]) || lex->source.ptr[j] == '_')) j++;
            }
            if (j < lex->source.len && (lex->source.ptr[j] == 'e' || lex->source.ptr[j] == 'E')) {
                size_t k = j + 1;
                if (k < lex->source.len && (lex->source.ptr[k] == '+' || lex->source.ptr[k] == '-')) k++;
                if (k < lex->source.len && isdigit((unsigned char)lex->source.ptr[k])) {
                    j = k;
                    while (j < lex->source.len && (isdigit((unsigned char)lex->source.ptr[j]) || lex->source.ptr[j] == '_')) j++;
                }
            }
        }
        emit(lex, PHP_TOK_NUMBER, j);
        return;
    }
    if (c == '\'' || c == '"' || c == '`') {
        emit(lex, PHP_TOK_STRING, skip_quoted(lex, lex->pos));
        return;
    }
    if (at(lex, "<<<", lex->pos)) {
        const size_t e = heredoc_end(lex);
        if (e) {
            emit(lex, PHP_TOK_HEREDOC, e);
            return;
        }
    }
    for (size_t idx = 0; idx < sizeof(operators) / sizeof(operators[0]); ++idx) {
        const char *op = operators[idx];
        if (at(lex, op, lex->pos)) {
            emit(lex, PHP_TOK_OPERATOR, lex->pos + strlen(op));
            return;
        }
    }
    // A UTF-8 BOM or any other byte: one operator character (a whole UTF-8 sequence).
    size_t j = lex->pos + 1;
    if (uc >= 0x80) {
        while (j < lex->source.len && ((unsigned char)lex->source.ptr[j] & 0xC0) == 0x80) j++;
    }
    emit(lex, PHP_TOK_OPERATOR, j);
}
// Keywords used as member, function, or constant names.
static void demote(PhpTokens *tokens) {
    size_t prev = SV_NPOS;
    for (size_t i = 0; i < tokens->len; ++i) {
        PhpToken *token = &tokens->items[i];
        if (token->kind == PHP_TOK_NEWLINE || token->kind == PHP_TOK_COMMENT || token->kind == PHP_TOK_DOC_COMMENT) continue;
        if (token->kind == PHP_TOK_KEYWORD && prev != SV_NPOS) {
            const PhpToken p = tokens->items[prev];
            if (p.kind == PHP_TOK_OPERATOR &&
                (sv_eq_cstr(p.text, "->") || sv_eq_cstr(p.text, "?->") || sv_eq_cstr(p.text, "::"))) {
                token->kind = PHP_TOK_NAME;
            } else if (p.kind == PHP_TOK_KEYWORD &&
                       (sv_eq_ignore_ascii_case(p.text, SV_LIT("function")) ||
                        sv_eq_ignore_ascii_case(p.text, SV_LIT("const")))) {
                token->kind = PHP_TOK_NAME;
            } else if (p.kind == PHP_TOK_OPERATOR && sv_eq_cstr(p.text, "&") && prev > 0) {
                size_t j = prev;
                while (j > 0) {
                    const PhpToken earlier = tokens->items[--j];
                    if (earlier.kind == PHP_TOK_NEWLINE || earlier.kind == PHP_TOK_COMMENT) continue;
                    if (earlier.kind == PHP_TOK_KEYWORD && sv_eq_ignore_ascii_case(earlier.text, SV_LIT("function"))) {
                        token->kind = PHP_TOK_NAME;
                    }
                    break;
                }
            }
        }
        prev = i;
    }
}

PhpTokens php_lex(StrView source, bool start_in_code) {
    Lexer lexer = {.source = source, .code = start_in_code};
    while (lexer.pos < source.len) {
        if (lexer.code) code(&lexer);
        else html(&lexer);
    }
    demote(&lexer.tokens);
    return lexer.tokens;
}

void php_tokens_free(PhpTokens *tokens) { array_free(tokens); }
