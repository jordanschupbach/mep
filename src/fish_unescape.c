#include "fish_unescape.h"

#include "fish_parse_lex.h"

static char32_t codepoint_at(const char32_t *input, size_t len, size_t index) {
    return index < len ? input[index] : U'\0';
}

static void append_decoded(void *ctx, char32_t cp, size_t byte) {
    (void)byte;
    FishUnescaped *out = ctx;
    array_push(out, cp);
}

static int digit_in(char32_t c, int base) {
    int d = -1;
    if (c >= '0' && c <= '9') d = (int)(c - '0');
    else if (c >= 'a' && c <= 'z') d = (int)(c - 'a') + 10;
    else if (c >= 'A' && c <= 'Z') d = (int)(c - 'A') + 10;
    return d >= 0 && d < base ? d : -1;
}

// Reads a backslash escape outside quotes; returns the characters consumed, 0 on error.
static size_t read_unquoted_escape(const char32_t *input, size_t len, FishUnescaped *result,
                                   bool allow_incomplete, bool special) {
    bool have_char = false;
    char32_t result_char = 0;
    bool errored = false;
    size_t in_pos = 1;
    Str byte_buffer = {0};
    for (;;) {
        const char32_t c = codepoint_at(input, len, in_pos);
        in_pos++;
        if (c == '\0') {
            in_pos--;
            if (!allow_incomplete) errored = true;
        } else if ((c >= '0' && c <= '7') || c == 'u' || c == 'U' || c == 'x' || c == 'X') {
            uint64_t res = 0;
            int chars = 2, base = 16;
            bool byte_literal = false;
            uint64_t max_val = 0x7F;
            if (c == 'u') {
                chars = 4;
                max_val = 0xFFFF;
            } else if (c == 'U') {
                chars = 8;
                max_val = 0x10FFFF;
            } else if (c == 'x' || c == 'X') {
                byte_literal = true;
                max_val = 0xFF;
            } else {
                base = 8;
                chars = 3;
                in_pos--;
            }
            for (int i = 0; i < chars; i++) {
                const int d = digit_in(codepoint_at(input, len, in_pos), base);
                if (d < 0) {
                    if (i == 0) errored = true;
                    break;
                }
                res = res * (uint64_t)base + (uint64_t)d;
                in_pos++;
            }
            if (!errored && res <= max_val) {
                if (byte_literal) {
                    str_push(&byte_buffer, (char)res);
                    have_char = false;
                    if (codepoint_at(input, len, in_pos) == '\\' && (codepoint_at(input, len, in_pos + 1) == 'x' || codepoint_at(input, len, in_pos + 1) == 'X')) {
                        in_pos++;
                        continue;
                    }
                } else {
                    char32_t ch = (char32_t)res;
                    if (ch >= 0xD800 && ch <= 0xDFFF) ch = 0xFFFD;
                    have_char = true;
                    result_char = ch;
                }
            } else {
                errored = true;
            }
        } else if (c == 'a') {
            have_char = true, result_char = 0x07;
        } else if (c == 'b') {
            have_char = true, result_char = 0x08;
        } else if (c == 'c') {
            const char32_t s = codepoint_at(input, len, in_pos);
            in_pos++;
            if (s >= 'a' && s <= 'a' + 32) {
                have_char = true, result_char = s - 'a' + 1;
            } else if (s >= 'A' && s <= 'A' + 32) {
                have_char = true, result_char = s - 'A' + 1;
            } else {
                errored = true;
            }
        } else if (c == 'e') {
            have_char = true, result_char = 0x1B;
        } else if (c == 'f') {
            have_char = true, result_char = 0x0C;
        } else if (c == 'n') {
            have_char = true, result_char = '\n';
        } else if (c == 'r') {
            have_char = true, result_char = '\r';
        } else if (c == 't') {
            have_char = true, result_char = '\t';
        } else if (c == 'v') {
            have_char = true, result_char = 0x0B;
        } else if (c == '\n') {
            have_char = false;
        } else {
            if (special) array_push(result, FISH_INTERNAL_SEPARATOR);
            have_char = true, result_char = c;
        }
        if (!errored && byte_buffer.len)
            fish_decode_utf8(str_view(&byte_buffer), append_decoded, result);
        break;
    }
    str_free(&byte_buffer);
    if (errored) return 0;
    if (have_char) {
        if (fish_reserved_codepoint(result_char)) return 0;
        array_push(result, result_char);
    }
    return in_pos;
}

void fish_unescaped_free(FishUnescaped *out) {
    array_free(out);
}

bool fish_unescape(const char32_t *input, size_t len, bool special, bool allow_incomplete,
                   bool no_backslashes, FishUnescaped *result) {
    array_clear(result);
    ARRAY(size_t) braces = ARRAY_INIT;
    ARRAY(size_t) vars_or_seps = ARRAY_INIT;
    long brace_count = 0;
    size_t potential_word_start = SIZE_MAX;
    bool errored = false;
    enum { Unquoted, Single, Double } mode = Unquoted;
    static const char32_t self[] = U"%self";
    const size_t self_len = sizeof self / sizeof *self - 1;
    size_t pos = 0;
    while (pos < len && !errored) {
        const char32_t c = input[pos];
        bool append = true;
        char32_t ch = c;
        if (mode == Unquoted) {
            if (c == '\\' && !no_backslashes) {
                const size_t n = read_unquoted_escape(input + pos, len - pos, result, allow_incomplete, special);
                if (n) pos += n - 1;
                else errored = true;
                append = false;
            } else if (c == '~' && special && (pos == 0 || pos == potential_word_start)) {
                ch = FISH_HOME_DIRECTORY;
            } else if (c == '%' && special && pos == 0 && len == self_len &&
                       memcmp(input, self, self_len * sizeof *self) == 0) {
                ch = FISH_PROCESS_EXPAND_SELF;
                pos += self_len - 1;
            } else if (c == '*' && special) {
                if (result->len && array_last(result) == FISH_ANY_STRING) {
                    (void)array_pop(result);
                    ch = FISH_ANY_STRING_RECURSIVE;
                } else {
                    ch = FISH_ANY_STRING;
                }
            } else if (c == '$' && special) {
                const bool is_cmdsub = pos + 1 < len && input[pos + 1] == '(';
                if (!is_cmdsub) {
                    ch = FISH_VARIABLE_EXPAND;
                    array_push(&vars_or_seps, pos);
                }
            } else if (c == '{' && special) {
                brace_count++;
                ch = FISH_BRACE_BEGIN;
                array_push(&braces, result->len);
                potential_word_start = pos + 1;
            } else if (c == '}' && special) {
                brace_count--;
                ch = FISH_BRACE_END;
                if (braces.len) {
                    const size_t brace = array_pop(&braces);
                    if (!vars_or_seps.len || array_last(&vars_or_seps) < brace) {
                        result->items[brace] = '{';
                        for (size_t i = brace + 1; i < result->len; i++)
                            if (result->items[i] == FISH_BRACE_SPACE) result->items[i] = ' ';
                        ch = '}';
                    }
                    while (vars_or_seps.len && array_last(&vars_or_seps) > brace) (void)array_pop(&vars_or_seps);
                }
            } else if (c == ',' && special && brace_count > 0) {
                ch = FISH_BRACE_SEP;
                array_push(&vars_or_seps, pos);
                potential_word_start = pos + 1;
            } else if (c == ' ' && special && brace_count > 0) {
                ch = FISH_BRACE_SPACE;
            } else if (c == '\'') {
                mode = Single;
                append = special;
                ch = FISH_INTERNAL_SEPARATOR;
            } else if (c == '"') {
                mode = Double;
                append = special;
                ch = FISH_INTERNAL_SEPARATOR;
            }
        } else if (mode == Single) {
            if (c == '\\') {
                const char32_t n = codepoint_at(input, len, pos + 1);
                if (n == '\\' || n == '\'') {
                    ch = n;
                    pos++;
                } else if (n == '\0') {
                    if (!allow_incomplete) {
                        errored = true;
                    } else {
                        pos++;
                        ch = '\\';
                    }
                }
            } else if (c == '\'') {
                append = special;
                ch = FISH_INTERNAL_SEPARATOR;
                mode = Unquoted;
            }
        } else {
            if (c == '"') {
                mode = Unquoted;
                append = special;
                ch = FISH_INTERNAL_SEPARATOR;
            } else if (c == '\\') {
                const char32_t n = codepoint_at(input, len, pos + 1);
                if (n == '\0') {
                    if (!allow_incomplete) errored = true;
                    else ch = '\0';
                } else if (n == '\\' || n == '$' || n == '"') {
                    ch = n;
                    pos++;
                } else if (n == '\n') {
                    append = false;
                    pos++;
                }
            } else if (c == '$' && special) {
                ch = FISH_VARIABLE_EXPAND_SINGLE;
                array_push(&vars_or_seps, pos);
            }
        }
        if (append && !errored) array_push(result, ch);
        pos++;
    }
    array_free(&braces);
    array_free(&vars_or_seps);
    return !errored;
}

