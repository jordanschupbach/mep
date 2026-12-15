// Tokenization and whitespace rules for the Common Lisp formatter.
#include "lisp_format_lex.h"

typedef struct LispFormatLexer {
    StrView source;
    LispFormatLexed result;
    ARRAY(size_t) opens;
    size_t error_offset;
} LispFormatLexer;

bool lisp_format_is_whitespace(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f';
}

bool lisp_format_is_digit(char ch) {
    return ch >= '0' && ch <= '9';
}

size_t lisp_format_utf8_width(unsigned char ch) {
    if (ch < 0x80) return 1;
    if ((ch >> 5) == 6) return 2;
    if ((ch >> 4) == 14) return 3;
    if ((ch >> 3) == 30) return 4;
    return 1;
}

static bool is_terminating(char ch) {
    return ch == '"' || ch == '\'' || ch == '(' || ch == ')' || ch == ',' || ch == ';' || ch == '`';
}

static void fail(LispFormatLexer *lexer, const char *message, size_t offset) {
    lexer->result.error = message;
    lexer->error_offset = offset;
}

static void push_token(LispFormatLexer *lexer, size_t start, size_t end, LispFormatTokenKind kind) {
    array_push(&lexer->result.tokens, ((LispFormatToken){start, end, kind}));
}

static size_t quoted_end(StrView source, size_t start, char terminator) {
    size_t end = start + 1;
    while (end < source.len && source.ptr[end] != terminator)
        end += source.ptr[end] == '\\' ? 2 : 1;
    return end;
}

static size_t atom_end(LispFormatLexer *lexer, size_t pos) {
    StrView source = lexer->source;
    while (pos < source.len) {
        char ch = source.ptr[pos];
        if (ch == '\\') {
            pos += 2;
        } else if (ch == '|') {
            size_t end = quoted_end(source, pos, '|');
            if (end >= source.len) {
                fail(lexer, "unterminated |...| symbol", pos);
                return source.len;
            }
            pos = end + 1;
        } else {
            if (lisp_format_is_whitespace(ch) || is_terminating(ch)) break;
            ++pos;
        }
    }
    return pos < source.len ? pos : source.len;
}

static size_t lex_block_comment(LispFormatLexer *lexer, size_t start) {
    StrView source = lexer->source;
    size_t depth = 1;
    size_t end = start + 2;
    while (end < source.len) {
        if (source.ptr[end] == '|' && end + 1 < source.len && source.ptr[end + 1] == '#') {
            end += 2;
            if (--depth == 0) {
                push_token(lexer, start, end, LISP_FMT_BLOCK);
                return end;
            }
        } else if (source.ptr[end] == '#' && end + 1 < source.len && source.ptr[end + 1] == '|') {
            end += 2;
            ++depth;
        } else {
            ++end;
        }
    }
    fail(lexer, "unterminated #| comment", start);
    return end;
}

static size_t lex_dispatch(LispFormatLexer *lexer, size_t start) {
    StrView source = lexer->source;
    size_t dispatch = start + 1;
    while (dispatch < source.len && lisp_format_is_digit(source.ptr[dispatch])) ++dispatch;
    if (dispatch == source.len) {
        push_token(lexer, start, dispatch, LISP_FMT_ATOM);
        return dispatch;
    }

    char ch = source.ptr[dispatch];
    if (ch == '|' && dispatch == start + 1) return lex_block_comment(lexer, start);

    size_t end = dispatch + 1;
    LispFormatTokenKind kind = LISP_FMT_ATOM;
    switch (ch) {
    case '\\':
        if (end == source.len) {
            fail(lexer, "unterminated character", start);
            return end;
        }
        end += lisp_format_utf8_width((unsigned char)source.ptr[end]);
        if (end > source.len) end = source.len;
        while (end < source.len && !lisp_format_is_whitespace(source.ptr[end]) &&
               !is_terminating(source.ptr[end])) ++end;
        break;
    case '(':
        array_push(&lexer->opens, start);
        kind = LISP_FMT_OPEN;
        break;
    case '\'': case '+': case '-': case '.': case '=':
    case 'p': case 'P': case 'a': case 'A': case 's': case 'S': case 'c': case 'C':
        kind = LISP_FMT_PREFIX;
        break;
    default:
        end = lisp_format_is_whitespace(ch) || is_terminating(ch) ? dispatch : atom_end(lexer, end);
        break;
    }
    push_token(lexer, start, end, kind);
    return end;
}

LispFormatLexed lisp_format_lex(StrView source) {
    LispFormatLexer lexer = {.source = source};
    size_t pos = 0;
    while (pos < source.len && !lexer.result.error) {
        char ch = source.ptr[pos];
        if (lisp_format_is_whitespace(ch)) {
            ++pos;
        } else if (ch == ';') {
            size_t end = sv_find_char(source, '\n', pos);
            if (end == SV_NPOS) end = source.len;
            push_token(&lexer, pos, end, LISP_FMT_COMMENT);
            pos = end;
        } else if (ch == '"') {
            size_t end = quoted_end(source, pos, '"');
            if (end >= source.len) {
                fail(&lexer, "unterminated string", pos);
                break;
            }
            push_token(&lexer, pos, end + 1, LISP_FMT_STRING);
            pos = end + 1;
        } else if (ch == '(') {
            array_push(&lexer.opens, pos);
            push_token(&lexer, pos, pos + 1, LISP_FMT_OPEN);
            ++pos;
        } else if (ch == ')') {
            if (!lexer.opens.len) {
                fail(&lexer, "unmatched close paren", pos);
                break;
            }
            --lexer.opens.len;
            push_token(&lexer, pos, pos + 1, LISP_FMT_CLOSE);
            ++pos;
        } else if (ch == '\'' || ch == '`') {
            push_token(&lexer, pos, pos + 1, LISP_FMT_PREFIX);
            ++pos;
        } else if (ch == ',') {
            size_t end = pos + 1;
            if (end < source.len && (source.ptr[end] == '@' || source.ptr[end] == '.')) ++end;
            push_token(&lexer, pos, end, LISP_FMT_PREFIX);
            pos = end;
        } else if (ch == '#') {
            pos = lex_dispatch(&lexer, pos);
        } else {
            size_t end = atom_end(&lexer, pos);
            push_token(&lexer, pos, end, LISP_FMT_ATOM);
            pos = end;
        }
    }
    if (!lexer.result.error && lexer.opens.len) fail(&lexer, "unclosed paren", lexer.opens.items[0]);
    if (lexer.result.error) {
        int line = 1;
        for (size_t i = 0; i < lexer.error_offset; ++i)
            if (source.ptr[i] == '\n') ++line;
        lexer.result.error_line = line;
    }
    array_free(&lexer.opens);
    return lexer.result;
}

void lisp_format_lex_free(LispFormatLexed *lexed) {
    array_free(&lexed->tokens);
    lexed->error = NULL;
    lexed->error_line = 0;
}

static bool is_blank(char ch) {
    return ch == ' ' || ch == '\t';
}

static StrView strip_blanks(StrView text) {
    while (text.len && is_blank(text.ptr[text.len - 1])) --text.len;
    return text;
}

static StrView token_text(StrView source, const LispFormatToken *token) {
    StrView text = sv_sub(source, token->start, token->end - token->start);
    return token->kind == LISP_FMT_COMMENT ? strip_blanks(text) : text;
}

bool lisp_format_same_tokens(StrView left, const LispFormatTokens *left_tokens,
                             StrView right, const LispFormatTokens *right_tokens) {
    if (left_tokens->len != right_tokens->len) return false;
    for (size_t i = 0; i < left_tokens->len; ++i) {
        const LispFormatToken *a = &left_tokens->items[i];
        const LispFormatToken *b = &right_tokens->items[i];
        if (a->kind != b->kind || !sv_eq(token_text(left, a), token_text(right, b))) return false;
    }
    return true;
}

// The first line loses its trailing blanks. The last line keeps its margin.
static void append_gap(Str *out, StrView gap) {
    if (sv_find_char(gap, '\n', 0) == SV_NPOS) {
        str_append(out, gap);
        return;
    }
    StrView line;
    sv_split_next(&gap, '\n', &line);
    str_append(out, strip_blanks(line));
    int blanks = 0;
    while (sv_split_next(&gap, '\n', &line)) {
        if (gap.ptr) {
            line = strip_blanks(line);
            if (line.len) blanks = 0;
            else if (++blanks > 2) continue;
        }
        str_push(out, '\n');
        str_append(out, line);
    }
}

static bool closers_carry_comment(StrView source, const LispFormatTokens *tokens, size_t index) {
    const LispFormatToken *t = tokens->items;
    while (index + 1 < tokens->len && t[index + 1].kind == LISP_FMT_CLOSE &&
           sv_find_char(source, '\n', t[index].end) >= t[index + 1].start) ++index;
    return index + 1 < tokens->len && t[index + 1].kind == LISP_FMT_COMMENT &&
           sv_find_char(source, '\n', t[index].end) >= t[index + 1].start;
}

Str lisp_format_fix_gaps(StrView source, const LispFormatTokens *tokens) {
    Str out = {0};
    if (!tokens->len) return out;
    str_reserve(&out, source.len);
    const LispFormatToken *t = tokens->items;
    append_gap(&out, sv_sub(source, 0, t[0].start));
    for (size_t i = 0; i < tokens->len; ++i) {
        str_append(&out, token_text(source, &t[i]));
        if (i + 1 == tokens->len) {
            // Trailing blank lines go, but a form feed stays.
            Str tail = {0};
            append_gap(&tail, sv_tail(source, t[i].end));
            StrView kept = str_view(&tail);
            while (kept.len && (is_blank(kept.ptr[kept.len - 1]) || kept.ptr[kept.len - 1] == '\n')) --kept.len;
            str_append(&out, kept);
            str_free(&tail);
            break;
        }
        StrView gap = sv_sub(source, t[i].end, t[i + 1].start - t[i].end);
        bool multiline = sv_find_char(gap, '\n', 0) != SV_NPOS;
        if (t[i + 1].kind == LISP_FMT_CLOSE && t[i].kind != LISP_FMT_COMMENT &&
            !(multiline && closers_carry_comment(source, tokens, i + 1))) continue;
        if (t[i].kind == LISP_FMT_OPEN && !multiline && t[i + 1].kind != LISP_FMT_COMMENT) continue;
        append_gap(&out, gap);
    }
    str_push(&out, '\n');
    return out;
}
