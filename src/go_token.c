#include "go_token.h"

#include "go_unicode.inc"

static const char *const spellings[] = {
#define GO_TOKEN_KIND(name, spelling) spelling,
#include "go_token_kinds.inc"
#undef GO_TOKEN_KIND
};

static bool in_table(const uint32_t (*ranges)[2], size_t count, uint32_t rune) {
    size_t lo = 0;
    size_t hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (rune < ranges[mid][0]) hi = mid;
        else if (rune > ranges[mid][1]) lo = mid + 1;
        else return true;
    }
    return false;
}

bool go_unicode_is_letter(uint32_t rune) {
    if (rune < 0x80) return (rune | 0x20) >= 'a' && (rune | 0x20) <= 'z';
    return in_table(kGoLetter, sizeof kGoLetter / sizeof *kGoLetter, rune);
}

bool go_unicode_is_digit(uint32_t rune) {
    if (rune < 0x80) return rune >= '0' && rune <= '9';
    return in_table(kGoDigit, sizeof kGoDigit / sizeof *kGoDigit, rune);
}

bool go_unicode_is_space(uint32_t rune) {
    if (rune <= 0xFF) {
        return rune == '\t' || rune == '\n' || rune == '\v' || rune == '\f' ||
               rune == '\r' || rune == ' ' || rune == 0x85 || rune == 0xA0;
    }
    return in_table(kGoSpace, sizeof kGoSpace / sizeof *kGoSpace, rune);
}

bool go_unicode_is_upper(uint32_t rune) {
    if (rune < 0x80) return rune >= 'A' && rune <= 'Z';
    return in_table(kGoUpper, sizeof kGoUpper / sizeof *kGoUpper, rune);
}

bool go_unicode_is_lower(uint32_t rune) {
    if (rune < 0x80) return rune >= 'a' && rune <= 'z';
    return in_table(kGoLower, sizeof kGoLower / sizeof *kGoLower, rune);
}

bool go_unicode_is_punct(uint32_t rune) {
    return in_table(kGoPunct, sizeof kGoPunct / sizeof *kGoPunct, rune);
}

bool go_unicode_is_print(uint32_t rune) {
    return rune == ' ' || in_table(kGoPrint, sizeof kGoPrint / sizeof *kGoPrint, rune);
}

uint32_t go_unicode_decode_last(StrView text, int *width) {
    if (!text.len) {
        *width = 0;
        return UTF8_REPLACEMENT;
    }
    size_t start = text.len - 1;
    const unsigned char last = (unsigned char)text.ptr[start];
    if (last < 0x80) {
        *width = 1;
        return last;
    }
    const size_t limit = text.len >= 4 ? text.len - 4 : 0;
    while (start > limit && ((unsigned char)text.ptr[start] & 0xC0) == 0x80) --start;
    uint32_t rune;
    const size_t consumed = utf8_decode(text.ptr + start, text.len - start, &rune);
    if (start + consumed != text.len) {
        *width = 1;
        return UTF8_REPLACEMENT;
    }
    *width = (int)consumed;
    return rune;
}

StrView go_unicode_trim_space(StrView text) {
    while (text.len) {
        uint32_t rune;
        const size_t width = utf8_decode(text.ptr, text.len, &rune);
        if (!go_unicode_is_space(rune)) break;
        text = sv_tail(text, width);
    }
    while (text.len) {
        int width;
        const uint32_t rune = go_unicode_decode_last(text, &width);
        if (!go_unicode_is_space(rune)) break;
        text.len -= (size_t)width;
    }
    return text;
}

const char *go_token_string(GoToken token) {
    return token < sizeof spellings / sizeof *spellings ? spellings[token] : "token(?)";
}

int go_token_precedence(GoToken token) {
    switch (token) {
        case GO_TOK_LOR: return 1;
        case GO_TOK_LAND: return 2;
        case GO_TOK_EQL: case GO_TOK_NEQ: case GO_TOK_LSS: case GO_TOK_LEQ: case GO_TOK_GTR: case GO_TOK_GEQ: return 3;
        case GO_TOK_ADD: case GO_TOK_SUB: case GO_TOK_OR: case GO_TOK_XOR: return 4;
        case GO_TOK_MUL: case GO_TOK_QUO: case GO_TOK_REM: case GO_TOK_SHL: case GO_TOK_SHR: case GO_TOK_AND: case GO_TOK_AND_NOT:
            return 5;
        default: return GO_LOWEST_PREC;
    }
}

GoToken go_token_lookup(StrView text) {
    if (text.len >= 2 && text.len <= 11) {
        for (GoToken token = GO_TOK_BREAK; token <= GO_TOK_VAR; ++token) {
            if (sv_eq_cstr(text, spellings[token])) return token;
        }
    }
    return GO_TOK_IDENT;
}

bool go_token_is_identifier(StrView text) {
    if (!text.len || go_token_lookup(text) != GO_TOK_IDENT) return false;
    for (size_t i = 0; i < text.len;) {
        uint32_t rune;
        const size_t width = utf8_decode(text.ptr + i, text.len - i, &rune);
        if (!go_unicode_is_letter(rune) && rune != '_' && !(i && go_unicode_is_digit(rune))) return false;
        i += width;
    }
    return true;
}

bool go_token_is_exported(StrView text) {
    if (!text.len) return false;
    uint32_t rune;
    utf8_decode(text.ptr, text.len, &rune);
    return go_unicode_is_upper(rune);
}
