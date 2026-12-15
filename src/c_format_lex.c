#include "c_format_lex.h"

#include "c_format_lex_support.h"

typedef struct Lexer {
    CFmtRawLexer raw;
    CFmtLexTokens tokens;
    unsigned tab_width, column, trailing_whitespace;
    bool first, stashed, formatting_disabled;
} Lexer;

static void whitespace(Lexer *lexer, CFmtLexToken *token, StrView text, unsigned length) {
    bool escaped = false;
    for (size_t i = 0; i < text.len; i++) {
        const char ch = text.ptr[i];
        switch (ch) {
            case '\r':
            case '\n':
                if (ch == '\r' && i + 1 < text.len && text.ptr[i + 1] == '\n') break;
                token->newlines++;
                if (!escaped) token->unescaped_newline = true;
                escaped = false;
                token->last_newline_offset = (unsigned)(length + i + 1);
                lexer->column = 0;
                break;
            case '\f':
            case '\v':
                lexer->column = 0;
                break;
            case ' ':
                lexer->column++;
                break;
            case '\t':
                if (lexer->tab_width) lexer->column += lexer->tab_width - lexer->column % lexer->tab_width;
                break;
            case '\\':
            case '?':
            case '/':
                escaped = true;
                break;
            default:
                break;
        }
    }
}

static bool any_space(char c) {
    return c == ' ' || c == '\t' || c == '\v' || c == '\f' || c == '\n' || c == '\r';
}

static void split_line_comment(Lexer *lexer, CFmtLexToken *token, size_t start) {
    if (!sv_starts_with(token->text, SV_LIT("//"))) return;
    size_t slash = sv_find_char(token->text, '\\', 0);
    while (slash != SV_NPOS) {
        const size_t after = slash + 1;
        if (after < token->text.len && token->text.ptr[after] == '\n') {
            size_t next = after + 1;
            while (next < token->text.len && any_space(token->text.ptr[next])) next++;
            if (sv_starts_with(sv_tail(token->text, next), SV_LIT("//"))) {
                token->text.len = after;
                lexer->raw.position = start + after;
                return;
            }
        }
        slash = sv_find_char(token->text, '\\', after);
    }
}

static CFmtLexToken stashed_token(Lexer *lexer) {
    lexer->stashed = false;
    const CFmtLexToken *previous = &array_last(&lexer->tokens);
    const size_t offset = (size_t)(previous->text.ptr - lexer->raw.text.ptr) + 1;
    return (CFmtLexToken){
        .text = sv_sub(lexer->raw.text, offset, 1), .kind = previous->kind,
        .whitespace_start = offset, .whitespace_end = offset,
        .width = 1, .column = previous->column + 1, .finalized = previous->finalized,
    };
}

static bool next_token(Lexer *lexer, CFmtLexToken *token) {
    if (lexer->stashed) {
        *token = stashed_token(lexer);
        return true;
    }
    *token = (CFmtLexToken){.first = lexer->first};
    lexer->first = false;
    CFmtRawToken raw = cfmt_raw_next(&lexer->raw);
    token->whitespace_start = raw.start - lexer->trailing_whitespace;
    unsigned length = lexer->trailing_whitespace;
    while (raw.whitespace) {
        const StrView text = sv_sub(lexer->raw.text, raw.start, raw.length);
        whitespace(lexer, token, text, length);
        length += (unsigned)text.len;
        raw = cfmt_raw_next(&lexer->raw);
    }
    if (raw.start > lexer->raw.text.len) return false;
    token->kind = raw.kind;
    token->text = sv_sub(lexer->raw.text, raw.start, raw.length);
    if (token->kind == CFMT_TOK_unknown && token->text.len && token->text.ptr[0] == '"') {
        token->kind = CFMT_TOK_string_literal;
        token->unterminated = true;
    }
    if (token->kind == CFMT_TOK_comment && cfmt_format_toggle(token->text, true)) lexer->formatting_disabled = false;
    token->finalized = lexer->formatting_disabled;
    if (token->kind == CFMT_TOK_comment && cfmt_format_toggle(token->text, false)) lexer->formatting_disabled = true;
    if (token->kind == CFMT_TOK_unknown) token->type = CFMT_TT_ImplicitStringLiteral;
    if (token->kind == CFMT_TOK_comment) split_line_comment(lexer, token, raw.start);

    token->whitespace_end = token->whitespace_start + length;
    token->column = lexer->column;
    lexer->trailing_whitespace = 0;
    if (token->kind == CFMT_TOK_comment) {
        const size_t original = token->text.len;
        while (token->text.len) {
            const char ch = token->text.ptr[token->text.len - 1];
            if (ch != ' ' && ch != '\t' && ch != '\v' && ch != '\f') break;
            token->text.len--;
        }
        lexer->trailing_whitespace = (unsigned)(original - token->text.len);
    } else if (token->kind == CFMT_TOK_identifier) {
        token->kind = cfmt_keyword(token->text);
        token->identifier = true;
        token->pp_kind = cfmt_pp_keyword(token->text);
    } else if (token->kind == CFMT_TOK_greatergreater || token->kind == CFMT_TOK_lessless) {
        token->kind = token->kind == CFMT_TOK_greatergreater ? CFMT_TOK_greater : CFMT_TOK_less;
        token->text.len = 1;
        lexer->column++;
        lexer->stashed = true;
    }

    const size_t newline = sv_find_char(token->text, '\n', 0);
    if (newline == SV_NPOS) {
        token->width = cfmt_column_width_tabs(token->text, lexer->column, lexer->tab_width);
        lexer->column += token->width;
    } else {
        token->multiline = true;
        token->width = cfmt_column_width_tabs(sv_sub(token->text, 0, newline), lexer->column, lexer->tab_width);
        const size_t last = sv_rfind_char(token->text, '\n');
        token->last_line_width = cfmt_column_width_tabs(sv_tail(token->text, last + 1), 0, lexer->tab_width);
        lexer->column = token->last_line_width;
    }

    if (token->identifier) {
        const uint8_t known = cfmt_macro_type(token->text);
        const CFmtLexToken *previous = lexer->tokens.len ? &array_last(&lexer->tokens) : NULL;
        if (known != CFMT_TT_Unknown && !(previous && previous->identifier && previous->pp_kind == CFMT_PP_define)) {
            token->type = known;
            if (known == CFMT_TT_IfMacro) token->kind = CFMT_TOK_kw_if;
        }
    }
    return true;
}

static bool merge_string_macro(CFmtLexTokens *tokens, unsigned tab_width) {
    if (tokens->len < 4) return false;
    CFmtLexToken *start = &tokens->items[tokens->len - 4];
    const CFmtLexToken *close = &start[3];
    CFmtLexToken string = start[2];
    if (close->kind != CFMT_TOK_r_paren || string.kind != CFMT_TOK_string_literal || string.multiline ||
        start[1].kind != CFMT_TOK_l_paren || !sv_eq_cstr(start->text, "_T")) return false;
    string.text = sv_make(start->text.ptr, (size_t)(close->text.ptr + close->text.len - start->text.ptr));
    string.first = start->first;
    string.last_newline_offset = start->last_newline_offset;
    string.whitespace_start = start->whitespace_start;
    string.whitespace_end = start->whitespace_end;
    string.column = start->column;
    string.width = cfmt_column_width_tabs(string.text, string.column, tab_width);
    string.newlines = start->newlines;
    string.unescaped_newline = start->unescaped_newline;
    *start = string;
    tokens->len -= 3;
    return true;
}

static bool merge_left_shift(CFmtLexTokens *tokens) {
    if (tokens->len < 3) return false;
    const size_t first = tokens->len - 3;
    CFmtLexToken *start = &tokens->items[first];
    if (start[0].kind != CFMT_TOK_less || start[1].kind != CFMT_TOK_less ||
        start[1].whitespace_start != start[1].whitespace_end ||
        (first && tokens->items[first - 1].kind == CFMT_TOK_less) || start[2].kind == CFMT_TOK_less) return false;
    start->kind = CFMT_TOK_lessless;
    start->text.len = 2;
    start->width++;
    start[1] = start[2];
    tokens->len--;
    return true;
}

static void merge_for_each(CFmtLexTokens *tokens) {
    if (tokens->len < 2) return;
    CFmtLexToken *start = &tokens->items[tokens->len - 2];
    const CFmtLexToken *each = &start[1];
    if (start->kind != CFMT_TOK_kw_for || each->kind != CFMT_TOK_identifier || !sv_eq_cstr(each->text, "each")) return;
    start->type = CFMT_TT_ForEachMacro;
    start->text.len = (size_t)(each->text.ptr + each->text.len - start->text.ptr);
    start->width += each->width;
    tokens->len--;
}

bool cfmt_lex(StrView text, unsigned tab_width, CFmtLexTokens *out) {
    // Preserve a valid pointer for empty input and zero-length EOF views.
    if (!text.ptr) text = SV_LIT("");
    Lexer lexer = {.raw = {.text = text}, .tab_width = tab_width, .first = true};
    for (;;) {
        CFmtLexToken token;
        if (!next_token(&lexer, &token)) {
            array_free(&lexer.tokens);
            *out = (CFmtLexTokens){0};
            return false;
        }
        array_push(&lexer.tokens, token);
        if (!merge_string_macro(&lexer.tokens, tab_width) && !merge_left_shift(&lexer.tokens)) {
            merge_for_each(&lexer.tokens);
        }
        if (array_last(&lexer.tokens).kind == CFMT_TOK_eof) break;
    }
    *out = lexer.tokens;
    return true;
}

void cfmt_lex_free(CFmtLexTokens *tokens) { array_free(tokens); }
