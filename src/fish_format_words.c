#include "fish_format_words.h"

#include "fish_tokenizer.h"

static bool next_word(FishTokenizer *tokenizer, FishToken *token) {
    const FishTokenizerOps ops = {0};
    while (fish_tokenizer_next(tokenizer, &ops, token)) {
        if (token->type != FISH_TOKEN_End) return true;
    }
    return false;
}

static void word_text(const FishTokenizer *tokenizer, const FishToken *token, FishUnescaped *decoded,
                      const char32_t **text, size_t *len) {
    *text = tokenizer->text + token->offset;
    size_t available = tokenizer->len - token->offset;
    *len = token->length < available ? token->length : available;
    if (token->type == FISH_TOKEN_String && fish_unescape(*text, *len, false, true, false, decoded)) {
        *text = decoded->items;
        *len = decoded->len;
    }
}

static int source_line(const char32_t *text, size_t offset) {
    int line = 1;
    for (size_t i = 0; i < offset; i++) {
        if (text[i] == U'\n') line++;
    }
    return line;
}

bool fish_format_same_words(const char32_t *before, size_t before_len,
                            const char32_t *after, size_t after_len, int *line) {
    const unsigned flags = FISH_TOK_SHOW_COMMENTS | FISH_TOK_CONTINUE_AFTER_ERROR;
    FishTokenizer original = fish_tokenizer(before, before_len, flags);
    FishTokenizer formatted = fish_tokenizer(after, after_len, flags);
    FishUnescaped original_word = ARRAY_INIT, formatted_word = ARRAY_INIT;
    bool same;
    *line = 0;
    for (;;) {
        FishToken left, right;
        bool have_left = next_word(&original, &left);
        bool have_right = next_word(&formatted, &right);
        same = have_left == have_right;
        if (same && have_left) {
            const char32_t *left_text, *right_text;
            size_t left_len, right_len;
            word_text(&original, &left, &original_word, &left_text, &left_len);
            word_text(&formatted, &right, &formatted_word, &right_text, &right_len);
            same = left.type == right.type && left_len == right_len &&
                   (!left_len || memcmp(left_text, right_text, left_len * sizeof *left_text) == 0);
        }
        if (!same && have_left) *line = source_line(before, left.offset);
        if (!same || !have_left) break;
    }
    fish_unescaped_free(&original_word);
    fish_unescaped_free(&formatted_word);
    return same;
}

bool fish_format_bare_word(const char32_t *text, size_t len, FishUnescaped *out) {
    if (!fish_unescape(text, len, true, false, true, out)) return false;
    size_t count = 0;
    for (size_t i = 0; i < out->len; i++) {
        char32_t c = out->items[i];
        if (c == FISH_INTERNAL_SEPARATOR) continue;
        if (!fish_valid_var_name_char(c) && c != U'-' && c != U'/') return false;
        out->items[count++] = c;
    }
    out->len = count;
    return count != 0;
}
