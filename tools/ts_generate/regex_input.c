#include "regex_input.h"
#include "regex_unicode.h"

size_t ts_regex_utf8_width(uint32_t c) {
    if (c < 0x80) return 1;
    if (c < 0x800) return 2;
    if (c < 0x10000) return 3;
    return 4;
}

size_t ts_regex_utf8_encode(uint32_t c, char out[4]) {
    const size_t width = ts_regex_utf8_width(c);
    if (width == 1) {
        out[0] = (char)c;
    } else {
        static const unsigned char leading[] = {0, 0, 0xC0, 0xE0, 0xF0};
        for (size_t i = width - 1; i > 0; --i) {
            out[i] = (char)(0x80 | (c & 0x3F));
            c >>= 6;
        }
        out[0] = (char)(leading[width] | c);
    }
    return width;
}

static size_t utf8_lead_width(unsigned char lead) {
    if (lead < 0x80) return 1;
    if (lead >> 5 == 6) return 2;
    if (lead >> 4 == 14) return 3;
    if (lead >> 3 == 30) return 4;
    return 0;
}

// Preserve the parser's byte decoding for malformed and truncated sequences.
static uint32_t decode(const char *bytes, size_t len, size_t width) {
    static const unsigned char masks[] = {0, 0xFF, 0x1F, 0x0F, 0x07};
    uint32_t c = (unsigned char)bytes[0] & masks[width];
    for (size_t i = 1; i < width && i < len; ++i) c = (c << 6) | ((unsigned char)bytes[i] & 0x3Fu);
    return c;
}

bool ts_regex_utf8_single(const char *bytes, size_t len, uint32_t *out) {
    if (!len || utf8_lead_width((unsigned char)bytes[0]) != len) return false;
    *out = decode(bytes, len, len);
    return true;
}

void ts_regex_input_decode(TsRegexInput *input, const char *bytes, size_t len) {
    array_clear(&input->codepoints);
    input->pos = 0;
    for (size_t i = 0; i < len;) {
        size_t width = utf8_lead_width((unsigned char)bytes[i]);
        if (!width) width = 4;
        array_push(&input->codepoints, decode(bytes + i, len - i, width));
        if (width >= len - i) break;
        i += width;
    }
}

void ts_regex_input_free(TsRegexInput *input) {
    array_free(&input->codepoints);
    input->pos = 0;
}

bool ts_regex_input_bump(TsRegexInput *input) {
    if (input->pos == input->codepoints.len) return false;
    return ++input->pos < input->codepoints.len;
}

bool ts_regex_input_bump_if(TsRegexInput *input, const char *prefix) {
    const size_t len = strlen(prefix);
    if (len > input->codepoints.len - input->pos) return false;
    for (size_t i = 0; i < len; ++i)
        if (input->codepoints.items[input->pos + i] != (unsigned char)prefix[i]) return false;
    input->pos += len;
    return true;
}

void ts_regex_input_skip_space(TsRegexInput *input) {
    for (; input->pos < input->codepoints.len; ++input->pos) {
        const uint32_t c = input->codepoints.items[input->pos];
        if (ts_regex_is_whitespace(c)) continue;
        if (c != '#') break;
        while (input->pos + 1 < input->codepoints.len && input->codepoints.items[input->pos] != '\n') ++input->pos;
    }
}

bool ts_regex_input_peek(const TsRegexInput *input, bool skip_space, uint32_t *out) {
    if (input->pos == input->codepoints.len) return false;
    bool in_comment = false;
    for (size_t i = input->pos + 1; i < input->codepoints.len; ++i) {
        const uint32_t c = input->codepoints.items[i];
        if (skip_space) {
            if (ts_regex_is_whitespace(c)) continue;
            if (!in_comment && c == '#') {
                in_comment = true;
                continue;
            }
            if (in_comment && c == '\n') {
                in_comment = false;
                continue;
            }
        }
        *out = c;
        return true;
    }
    return false;
}

bool ts_regex_is_escapable(uint32_t c) {
    switch (c) {
        case '>': case '<': return false;
        default: break;
    }
    return c < 0x80 && !(c >= '0' && c <= '9') && !(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z');
}

bool ts_regex_is_hex(uint32_t c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
