// rust_lex_text.c -- Rust lexer Unicode and character classes.
//
// Ported from rustc_parse/rustc_lexer (rust-lang/rust 1.97.1, MIT OR
// Apache-2.0) and rustc-literal-escaper 0.0.7 (MIT OR Apache-2.0).

#include "rust_lex_text.h"

typedef struct {
    uint32_t lo;
    uint32_t hi;
} CpRange;
typedef struct {
    uint32_t cp;
    uint8_t ascii;
} SubstEntry;

#include "rust_lex_tables.inc"

static const char* const kSubstAscii[] = {" ", "!", "\"", "&", "'", "(", ")", "*", "+", ",", "-", ".", "/",
                                   ":", ";", "<", "=", "==", ">", "?", "[", "\\", "]", "_", "{", "}"};

static bool in_ranges(const CpRange* table, size_t count, uint32_t c) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (c < table[mid].lo)
            hi = mid;
        else if (c > table[mid].hi)
            lo = mid + 1;
        else
            return true;
    }
    return false;
}

// unicode-properties' Emoji property, approximated by its main blocks
// (only used to classify identifiers containing emoji as invalid).
bool rust_lex_is_emoji_char(uint32_t c) {
    static const CpRange kEmoji[] = {
        {0xA9, 0xA9},       {0xAE, 0xAE},       {0x203C, 0x203C},   {0x2049, 0x2049},   {0x2122, 0x2122},
        {0x2139, 0x2139},   {0x2194, 0x2199},   {0x21A9, 0x21AA},   {0x231A, 0x231B},   {0x2328, 0x2328},
        {0x23CF, 0x23CF},   {0x23E9, 0x23F3},   {0x23F8, 0x23FA},   {0x24C2, 0x24C2},   {0x25AA, 0x25AB},
        {0x25B6, 0x25B6},   {0x25C0, 0x25C0},   {0x25FB, 0x25FE},   {0x2600, 0x27BF},   {0x2934, 0x2935},
        {0x2B05, 0x2B07},   {0x2B1B, 0x2B1C},   {0x2B50, 0x2B50},   {0x2B55, 0x2B55},   {0x3030, 0x3030},
        {0x303D, 0x303D},   {0x3297, 0x3297},   {0x3299, 0x3299},   {0x1F000, 0x1FAFF},
    };
    return in_ranges(kEmoji, sizeof(kEmoji) / sizeof(*kEmoji), c);
}

uint32_t rust_lex_decode_utf8(const char* s, size_t size, size_t i, size_t* len) {
    unsigned char c = (unsigned char)s[i];
    if (c < 0x80) {
        *len = 1;
        return c;
    }
    size_t n = 0;
    uint32_t cp = 0;
    if ((c & 0xE0) == 0xC0) {
        n = 2;
        cp = c & 0x1Fu;
    } else if ((c & 0xF0) == 0xE0) {
        n = 3;
        cp = c & 0x0Fu;
    } else if ((c & 0xF8) == 0xF0) {
        n = 4;
        cp = c & 0x07u;
    } else {
        *len = 1;
        return 0xFFFD;
    }
    if (n > size - i) {
        *len = 1;
        return 0xFFFD;
    }
    for (size_t k = 1; k < n; ++k) {
        unsigned char cc = (unsigned char)s[i + k];
        if ((cc & 0xC0) != 0x80) {
            *len = 1;
            return 0xFFFD;
        }
        cp = (cp << 6) | (cc & 0x3Fu);
    }
    *len = n;
    return cp;
}

bool rust_lex_is_whitespace(uint32_t c) {
    switch (c) {
    case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x85: case 0x2028: case 0x2029: case 0x200E:
    case 0x200F: case 0x09: case 0x20:
        return true;
    default:
        return false;
    }
}

bool rust_lex_is_horizontal_whitespace(uint32_t c) { return c == 0x09 || c == 0x20; }

bool rust_lex_is_id_start(uint32_t c) {
    if (c < 0x80) return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    return in_ranges(kXidStart, sizeof(kXidStart) / sizeof(*kXidStart), c);
}

bool rust_lex_is_id_continue(uint32_t c) {
    if (c < 0x80) return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (c >= '0' && c <= '9');
    return in_ranges(kXidContinue, sizeof(kXidContinue) / sizeof(*kXidContinue), c);
}

const char* rust_lex_ascii_substitution(uint32_t c) {
    const char* ascii = NULL;
    for (size_t i = 0; i < sizeof(kSubst) / sizeof(*kSubst); ++i)
        if (kSubst[i].cp == c)
            ascii = kSubstAscii[kSubst[i].ascii];
    return ascii;
}

size_t rust_lex_line_starts(const char* src, size_t size, bool include_trailing_line, uint32_t* starts) {
    size_t count = 1;
    if (starts) starts[0] = 0;
    for (size_t i = 0; i < size; ++i) {
        if (src[i] == '\n' && (include_trailing_line || i + 1 < size)) {
            if (starts) starts[count] = (uint32_t)(i + 1);
            ++count;
        }
    }
    return count;
}

size_t rust_lex_line_at(const uint32_t* starts, size_t count, uint32_t offset) {
    size_t lo = 0, hi = count;
    while (lo + 1 < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (starts[mid] <= offset) lo = mid;
        else hi = mid;
    }
    return lo;
}
