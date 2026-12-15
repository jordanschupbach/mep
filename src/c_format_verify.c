#include "c_format_verify.h"

#include "c_format_lex.h"

typedef struct ProofToken {
    Str text;
    size_t offset;
    uint16_t kind;
    bool in_directive, define_paren_adjacent;
} ProofToken;

typedef ARRAY(ProofToken) ProofTokens;

static bool comment_space(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\v' || ch == '\f' || ch == '\r';
}

static void append_comment_words(Str *words, StrView text) {
    const bool block = sv_starts_with(text, SV_LIT("/*"));
    if (block) {
        text = sv_tail(text, 2);
        if (sv_ends_with(text, SV_LIT("*/"))) text.len -= 2;
    }
    size_t start = 0;
    for (;;) {
        const size_t newline = sv_find_char(text, '\n', start);
        const size_t end = newline == SV_NPOS ? text.len : newline;
        StrView line = sv_sub(text, start, end - start);
        size_t left = 0;
        while (left < line.len && comment_space(line.ptr[left])) left++;
        line = sv_tail(line, left);
        if (!block) {
            while (sv_starts_with(line, SV_LIT("//"))) {
                size_t skip = 2;
                while (skip < line.len &&
                       (line.ptr[skip] == '/' || line.ptr[skip] == '!' || line.ptr[skip] == '<' ||
                        line.ptr[skip] == ':')) skip++;
                line = sv_tail(line, skip);
            }
        } else if (start) {
            size_t skip = 0;
            while (skip < line.len && line.ptr[skip] == '*') skip++;
            line = sv_tail(line, skip);
        }

        size_t i = 0;
        while (i < line.len) {
            while (i < line.len && (comment_space(line.ptr[i]) || line.ptr[i] == '\\')) i++;
            const size_t before = words->len;
            // Reflow can make a literal '*' look like a block comment decoration.
            while (i < line.len && !comment_space(line.ptr[i])) {
                if (line.ptr[i] != '*') str_push(words, line.ptr[i]);
                i++;
            }
            if (words->len != before) str_push(words, ' ');
        }
        if (newline == SV_NPOS) break;
        start = newline + 1;
    }
}

static bool is_string(uint16_t kind) {
    return kind == CFMT_TOK_string_literal || kind == CFMT_TOK_wide_string_literal ||
           kind == CFMT_TOK_utf8_string_literal || kind == CFMT_TOK_utf16_string_literal ||
           kind == CFMT_TOK_utf32_string_literal;
}

static bool concatenate(ProofTokens *out, const CFmtLexToken *token, bool in_directive) {
    if (!is_string(token->kind) || !out->len) return false;
    ProofToken *previous = &array_last(out);
    if (!is_string(previous->kind) || previous->in_directive != in_directive) return false;
    const size_t quote = sv_find_char(token->text, '"', 0);
    if (quote == SV_NPOS || token->text.len - quote < 2 || !previous->text.len ||
        previous->text.ptr[previous->text.len - 1] != '"') return false;
    previous->text.len--;
    str_append(&previous->text, sv_tail(token->text, quote + 1));
    return true;
}

static void flush_comment(ProofTokens *out, ProofToken *pending) {
    if (!pending->text.len) return;
    array_push(out, *pending);
    pending->text = (Str){0};
}

static bool proof_tokens(StrView text, ProofTokens *out) {
    CFmtLexTokens tokens;
    if (!text.ptr) text = SV_LIT("");
    if (!cfmt_lex(text, 8, &tokens)) return false;

    bool in_directive = false;
    size_t define_name = SV_NPOS;
    ProofToken pending = {.kind = CFMT_TOK_comment};
    for (size_t i = 0; i < tokens.len; i++) {
        const CFmtLexToken *token = &tokens.items[i];
        if (token->unescaped_newline || token->first) in_directive = token->kind == CFMT_TOK_hash;
        const size_t offset = (size_t)(token->text.ptr - text.ptr);
        if (token->kind == CFMT_TOK_comment) {
            if (!pending.text.len) {
                pending.offset = offset;
                pending.in_directive = in_directive;
            }
            append_comment_words(&pending.text, token->text);
            continue;
        }
        flush_comment(out, &pending);
        if (token->kind == CFMT_TOK_eof) break;

        bool adjacent = false;
        if (i && i - 1 == define_name) {
            adjacent = token->kind == CFMT_TOK_l_paren && token->whitespace_start == token->whitespace_end;
            define_name = SV_NPOS;
        }
        if (token->identifier && token->pp_kind == CFMT_PP_define && i && tokens.items[i - 1].kind == CFMT_TOK_hash &&
            i + 1 < tokens.len) {
            define_name = i + 1;
        }
        if (!concatenate(out, token, in_directive)) {
            array_push(out, ((ProofToken){str_from(token->text), offset, token->kind, in_directive, adjacent}));
        }
    }
    flush_comment(out, &pending);
    cfmt_lex_free(&tokens);
    return true;
}

static void free_proof(ProofTokens *tokens) {
    for (size_t i = 0; i < tokens->len; i++) str_free(&tokens->items[i].text);
    array_free(tokens);
}

static bool equal(const ProofToken *a, const ProofToken *b) {
    return a->kind == b->kind && a->in_directive == b->in_directive &&
           a->define_paren_adjacent == b->define_paren_adjacent && sv_eq(str_view(&a->text), str_view(&b->text));
}

static void append_shortened(Str *message, const Str *text) {
    if (text->len > 40) {
        str_append(message, sv_sub(str_view(text), 0, 37));
        str_append(message, SV_LIT("..."));
    } else {
        str_append(message, str_view(text));
    }
}

CFmtVerifyStatus cfmt_verify(StrView original, StrView formatted, bool debug, Str *message, int *error_line) {
    *message = (Str){0};
    *error_line = 0;
    ProofTokens before = ARRAY_INIT;
    ProofTokens after = ARRAY_INIT;
    CFmtVerifyStatus status = CFMT_VERIFY_LEX_ERROR;
    if (proof_tokens(original, &before) && proof_tokens(formatted, &after)) {
        size_t i = 0;
        while (i < before.len && i < after.len && equal(&before.items[i], &after.items[i])) i++;
        status = i == before.len && i == after.len ? CFMT_VERIFY_SAME : CFMT_VERIFY_DIFFERENT;
        if (status == CFMT_VERIFY_DIFFERENT) {
            *message = str_from(SV_LIT("the formatted text did not read back the same (a formatter bug); left unchanged"));
            if (i < before.len) {
                *error_line = 1;
                for (size_t j = 0; j < before.items[i].offset && j < original.len; j++) {
                    if (original.ptr[j] == '\n') (*error_line)++;
                }
                if (debug && i < after.len) {
                    str_append(message, SV_LIT(": `"));
                    append_shortened(message, &before.items[i].text);
                    str_append(message, SV_LIT("` became `"));
                    append_shortened(message, &after.items[i].text);
                    str_push(message, '`');
                }
            }
        }
    }
    free_proof(&before);
    free_proof(&after);
    return status;
}
