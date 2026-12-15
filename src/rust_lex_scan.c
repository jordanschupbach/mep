#include "rust_lex_scan.h"

#include "rust_lex_text.h"

#include <string.h>

uint32_t rust_lex_scan_peek(const RustLexScan* scan, size_t nth) {
    size_t pos = scan->pos;
    for (size_t k = 0; pos < scan->size; ++k) {
        size_t len;
        uint32_t c = rust_lex_decode_utf8(scan->data, scan->size, pos, &len);
        if (k == nth) return c;
        pos += len;
    }
    return 0;
}

uint32_t rust_lex_scan_first(const RustLexScan* scan) {
    if (scan->pos >= scan->size) return 0;
    unsigned char byte = (unsigned char)scan->data[scan->pos];
    return byte < 0x80 ? byte : rust_lex_scan_peek(scan, 0);
}

bool rust_lex_scan_bump(RustLexScan* scan, uint32_t* out) {
    if (scan->pos >= scan->size) return false;
    size_t len;
    uint32_t c = rust_lex_decode_utf8(scan->data, scan->size, scan->pos, &len);
    scan->pos += len;
    if (out) *out = c;
    return true;
}

static bool eat_decimal_digits(RustLexScan* scan) {
    bool has = false;
    for (;;) {
        uint32_t f = rust_lex_scan_first(scan);
        if (f == '_') {
            rust_lex_scan_bump(scan, NULL);
        } else if (f >= '0' && f <= '9') {
            has = true;
            rust_lex_scan_bump(scan, NULL);
        } else {
            break;
        }
    }
    return has;
}

static bool eat_hexadecimal_digits(RustLexScan* scan) {
    bool has = false;
    for (;;) {
        uint32_t f = rust_lex_scan_first(scan);
        if (f == '_') {
            rust_lex_scan_bump(scan, NULL);
        } else if ((f >= '0' && f <= '9') || (f >= 'a' && f <= 'f') || (f >= 'A' && f <= 'F')) {
            has = true;
            rust_lex_scan_bump(scan, NULL);
        } else {
            break;
        }
    }
    return has;
}

static bool eat_float_exponent(RustLexScan* scan) {
    if (rust_lex_scan_first(scan) == '-' || rust_lex_scan_first(scan) == '+') rust_lex_scan_bump(scan, NULL);
    return eat_decimal_digits(scan);
}

RustLexNumber rust_lex_scan_number(RustLexScan* scan, uint32_t first_digit) {
    RustLexNumber t = {.base = 10};
    uint8_t base = 10;
    if (first_digit == '0') {
        uint32_t f = rust_lex_scan_first(scan);
        if (f == 'b' || f == 'o' || f == 'x') {
            base = f == 'b' ? 2 : f == 'o' ? 8 : 16;
            rust_lex_scan_bump(scan, NULL);
            bool ok = base == 16 ? eat_hexadecimal_digits(scan) : eat_decimal_digits(scan);
            if (!ok) {
                t.base = base;
                t.empty_int = true;
                return t;
            }
        } else if ((f >= '0' && f <= '9') || f == '_') {
            eat_decimal_digits(scan);
        } else if (f != '.' && f != 'e' && f != 'E') {
            t.base = base;
            return t;
        }
    } else {
        eat_decimal_digits(scan);
    }
    t.base = base;
    uint32_t f = rust_lex_scan_first(scan);
    if (f == '.' && rust_lex_scan_peek(scan, 1) != '.' && !rust_lex_is_id_start(rust_lex_scan_peek(scan, 1))) {
        rust_lex_scan_bump(scan, NULL);
        bool empty_exponent = false;
        if (rust_lex_scan_first(scan) >= '0' && rust_lex_scan_first(scan) <= '9') {
            eat_decimal_digits(scan);
            if (rust_lex_scan_first(scan) == 'e' || rust_lex_scan_first(scan) == 'E') {
                rust_lex_scan_bump(scan, NULL);
                empty_exponent = !eat_float_exponent(scan);
            }
        }
        t.floating = true;
        t.empty_exponent = empty_exponent;
    } else if (f == 'e' || f == 'E') {
        rust_lex_scan_bump(scan, NULL);
        t.floating = true;
        t.empty_exponent = !eat_float_exponent(scan);
    }
    return t;
}

bool rust_lex_scan_single_quoted_string(RustLexScan* scan) {
    if (rust_lex_scan_peek(scan, 1) == '\'' && rust_lex_scan_first(scan) != '\\') {
        rust_lex_scan_bump(scan, NULL);
        rust_lex_scan_bump(scan, NULL);
        return true;
    }
    for (;;) {
        uint32_t f = rust_lex_scan_first(scan);
        if (f == '\'') {
            rust_lex_scan_bump(scan, NULL);
            return true;
        } else if (f == '/') {
            break;
        } else if (f == '\n' && rust_lex_scan_peek(scan, 1) != '\'') {
            break;
        } else if (f == 0 && scan->pos >= scan->size) {
            break;
        } else if (f == '\\') {
            rust_lex_scan_bump(scan, NULL);
            rust_lex_scan_bump(scan, NULL);
        } else {
            rust_lex_scan_bump(scan, NULL);
        }
    }
    return false;
}

bool rust_lex_scan_double_quoted_string(RustLexScan* scan) {
    uint32_t c = 0;
    while (rust_lex_scan_bump(scan, &c)) {
        if (c == '"') return true;
        if (c == '\\' && (rust_lex_scan_first(scan) == '\\' || rust_lex_scan_first(scan) == '"')) rust_lex_scan_bump(scan, NULL);
    }
    return false;
}

RustLexRawString rust_lex_scan_raw_string(RustLexScan* scan) {
    RustLexRawString r = {0};
    uint32_t max_hashes = 0;
    uint32_t eaten = 0;
    while (rust_lex_scan_first(scan) == '#') {
        ++eaten;
        rust_lex_scan_bump(scan, NULL);
    }
    uint32_t n_start = eaten;
    uint32_t c = 0;
    if (!rust_lex_scan_bump(scan, &c) || c != '"') {
        r.err = RUST_LEX_RAW_INVALID_STARTER;
        r.bad_char = c;
        return r;
    }
    for (;;) {
        const char* quote = memchr(scan->data + scan->pos, '"', scan->size - scan->pos);
        if (!quote) {
            scan->pos = scan->size;
            r.err = RUST_LEX_RAW_NO_TERMINATOR;
            r.expected = n_start;
            r.found = max_hashes;
            return r;
        }
        scan->pos = (size_t)(quote - scan->data) + 1;
        uint32_t n_end = 0;
        while (rust_lex_scan_first(scan) == '#' && n_end < n_start) {
            ++n_end;
            rust_lex_scan_bump(scan, NULL);
        }
        if (n_end == n_start) {
            if (n_start > 255) {
                r.err = RUST_LEX_RAW_TOO_MANY_DELIMITERS;
                r.found = n_start;
            }
            r.n_hashes = n_start;
            return r;
        }
        if (n_end > max_hashes) max_hashes = n_end;
    }
}

RustLexGuardedString rust_lex_scan_guarded_string(RustLexScan* scan) {
    size_t start = scan->pos;
    RustLexGuardedString g = {0};
    uint32_t n_start = 0;
    while (rust_lex_scan_first(scan) == '#') {
        ++n_start;
        rust_lex_scan_bump(scan, NULL);
    }
    if (rust_lex_scan_first(scan) != '"') {
        return g;
    }
    g.has_quote = true;
    rust_lex_scan_bump(scan, NULL);
    bool terminated = rust_lex_scan_double_quoted_string(scan);
    if (!terminated) {
        g.n_hashes = n_start;
        g.terminated = false;
        g.token_len = (uint32_t)(scan->pos - start);

        return g;
    }
    uint32_t n_end = 0;
    while (rust_lex_scan_first(scan) == '#' && n_end < n_start) {
        ++n_end;
        rust_lex_scan_bump(scan, NULL);
    }
    if (rust_lex_is_id_start(rust_lex_scan_first(scan))) {
        do {
            rust_lex_scan_bump(scan, NULL);
        } while (rust_lex_is_id_continue(rust_lex_scan_first(scan)));
    }
    g.n_hashes = n_start;
    g.terminated = true;
    g.token_len = (uint32_t)(scan->pos - start);

    return g;
}

static RustLexRawToken mk(RustLexRawKind k) {
    RustLexRawToken t = {.terminated = true, .base = BASE_Decimal, .n_hashes = -1};
    t.kind = k;
    return t;
}

static void eat_while(RustLexScan* scan, bool (*predicate)(uint32_t)) {
    while (scan->pos < scan->size && predicate(rust_lex_scan_first(scan)))
        rust_lex_scan_bump(scan, NULL);
}

static void eat_identifier(RustLexScan* scan) {
    if (!rust_lex_is_id_start(rust_lex_scan_first(scan))) return;
    rust_lex_scan_bump(scan, NULL);
    eat_while(scan, rust_lex_is_id_continue);
}

static void eat_until(RustLexScan* scan, char byte) {
    const char* match = memchr(scan->data + scan->pos, (unsigned char)byte, scan->size - scan->pos);
    scan->pos = match ? (size_t)(match - scan->data) : scan->size;
}

static bool starts_with(const RustLexScan* scan, const char* prefix, size_t len) {
    return len <= scan->size - scan->pos && memcmp(scan->data + scan->pos, prefix, len) == 0;
}

static size_t find_bytes(const RustLexScan* scan, size_t start, const char* needle, size_t len) {
    for (size_t pos = start; len <= scan->size - pos; ++pos)
        if (memcmp(scan->data + pos, needle, len) == 0) return pos;
    return SIZE_MAX;
}

static bool invalid_ident_continue(uint32_t c) {
    return rust_lex_is_id_continue(c) || (c >= 0x80 && rust_lex_is_emoji_char(c)) || c == 0x200D;
}

static bool frontmatter_info_continue(uint32_t c) {
    return rust_lex_is_id_continue(c) || c == '-' || c == '.';
}

static size_t frontmatter_recovery(const RustLexScan* scan) {
    size_t pos = find_bytes(scan, scan->pos, "\n---", 4);
    if (pos != SIZE_MAX) return pos + 1;

    pos = find_bytes(scan, scan->pos, "\nuse ", 5);
    if (pos != SIZE_MAX) return pos;
    pos = find_bytes(scan, scan->pos, "\n//!", 4);
    if (pos != SIZE_MAX) return pos;
    pos = find_bytes(scan, scan->pos, "\n#![", 4);
    if (pos != SIZE_MAX) return pos;

    size_t base = scan->pos;
    for (;;) {
        pos = find_bytes(scan, base, "---", 3);
        if (pos == SIZE_MAX) return pos;
        size_t line = pos;
        while (line > base && scan->data[line - 1] != '\n') --line;
        while (line < pos && (scan->data[line] == ' ' || scan->data[line] == '\t')) ++line;
        if (line == pos) return pos;
        base = pos + 3;
    }
}

static RustLexRawToken frontmatter(RustLexScan* scan, bool invalid_ws) {
    size_t opening = scan->pos;
    while (rust_lex_scan_first(scan) == '-') rust_lex_scan_bump(scan, NULL);
    size_t fence_len = scan->pos - opening + 1;
    eat_while(scan, rust_lex_is_horizontal_whitespace);
    if (rust_lex_is_id_start(rust_lex_scan_first(scan))) {
        rust_lex_scan_bump(scan, NULL);
        eat_while(scan, frontmatter_info_continue);
    }
    eat_while(scan, rust_lex_is_horizontal_whitespace);
    RustLexRawToken t = mk(RAWKIND_Frontmatter);
    t.fm_invalid_ws = invalid_ws;
    t.fm_invalid_infostring = rust_lex_scan_first(scan) != '\n';

    for (size_t pos = scan->pos; pos < scan->size; ++pos) {
        if (scan->data[pos] != '\n') continue;
        size_t end = pos + 1;
        while (end < scan->size && end - pos <= fence_len && scan->data[end] == '-') ++end;
        if (end - pos - 1 == fence_len) {
            scan->pos = end;
            eat_until(scan, '\n');
            return t;
        }
    }
    size_t recovery = frontmatter_recovery(scan);
    scan->pos = recovery == SIZE_MAX ? scan->size : recovery;
    eat_until(scan, '\n');
    return t;
}

static RustLexRawToken line_comment(RustLexScan* scan) {
    rust_lex_scan_bump(scan, NULL);
    RustLexRawToken t = mk(RAWKIND_LineComment);
    if (rust_lex_scan_first(scan) == '!')
        t.doc = RAW_DOC_INNER;
    else if (rust_lex_scan_first(scan) == '/' && rust_lex_scan_peek(scan, 1) != '/')
        t.doc = RAW_DOC_OUTER;
    eat_until(scan, '\n');
    return t;
}

static RustLexRawToken block_comment(RustLexScan* scan) {
    rust_lex_scan_bump(scan, NULL);
    RustLexRawToken t = mk(RAWKIND_BlockComment);
    if (rust_lex_scan_first(scan) == '!')
        t.doc = RAW_DOC_INNER;
    else if (rust_lex_scan_first(scan) == '*' && !(rust_lex_scan_peek(scan, 1) == '*' || rust_lex_scan_peek(scan, 1) == '/'))
        t.doc = RAW_DOC_OUTER;
    size_t depth = 1;
    uint32_t c = 0;
    while (rust_lex_scan_bump(scan, &c)) {
        if (c == '/' && rust_lex_scan_first(scan) == '*') {
            rust_lex_scan_bump(scan, NULL);
            ++depth;
        } else if (c == '*' && rust_lex_scan_first(scan) == '/') {
            rust_lex_scan_bump(scan, NULL);
            --depth;
            if (depth == 0) break;
        }
    }
    t.terminated = depth == 0;
    return t;
}

static RustLexRawToken invalid_ident(RustLexScan* scan) {
    eat_while(scan, invalid_ident_continue);
    return mk(RAWKIND_InvalidIdent);
}

static RustLexRawToken ident_or_unknown_prefix(RustLexScan* scan) {
    eat_while(scan, rust_lex_is_id_continue);
    uint32_t c = rust_lex_scan_first(scan);
    if (c == '#' || c == '"' || c == '\'') return mk(RAWKIND_UnknownPrefix);
    if (c >= 0x80 && rust_lex_is_emoji_char(c)) return invalid_ident(scan);
    return mk(RAWKIND_Ident);
}

static RustLexRawToken c_or_byte_string(RustLexScan* scan, size_t start, bool is_byte) {
    uint32_t f = rust_lex_scan_first(scan), s = rust_lex_scan_peek(scan, 1);
    RustLexRawToken t = mk(RAWKIND_Literal);
    if (f == '\'' && is_byte) {
        rust_lex_scan_bump(scan, NULL);
        bool terminated = rust_lex_scan_single_quoted_string(scan);
        t.lit = RAWLIT_Byte;
        t.terminated = terminated;
        t.suffix_start = (uint32_t)(scan->pos - start);
        if (terminated) eat_identifier(scan);
        return t;
    }
    if (f == '"') {
        rust_lex_scan_bump(scan, NULL);
        bool terminated = rust_lex_scan_double_quoted_string(scan);
        t.lit = is_byte ? RAWLIT_ByteStr : RAWLIT_CStr;
        t.terminated = terminated;
        t.suffix_start = (uint32_t)(scan->pos - start);
        if (terminated) eat_identifier(scan);
        return t;
    }
    if (f == 'r' && (s == '"' || s == '#')) {
        rust_lex_scan_bump(scan, NULL);
        RustLexRawString res = rust_lex_scan_raw_string(scan);
        t.lit = is_byte ? RAWLIT_RawByteStr : RAWLIT_RawCStr;
        t.suffix_start = (uint32_t)(scan->pos - start);
        if (res.err == RUST_LEX_RAW_NONE) {
            eat_identifier(scan);
            t.n_hashes = (int)res.n_hashes;
        }
        return t;
    }
    return ident_or_unknown_prefix(scan);
}

static RustLexRawToken lifetime_or_char(RustLexScan* scan, size_t start) {
    bool can_be_a_lifetime;
    if (rust_lex_scan_peek(scan, 1) == '\'')
        can_be_a_lifetime = false;
    else
        can_be_a_lifetime = rust_lex_is_id_start(rust_lex_scan_first(scan)) || (rust_lex_scan_first(scan) >= '0' && rust_lex_scan_first(scan) <= '9');
    if (!can_be_a_lifetime) {
        bool terminated = rust_lex_scan_single_quoted_string(scan);
        RustLexRawToken t = mk(RAWKIND_Literal);
        t.lit = RAWLIT_Char;
        t.terminated = terminated;
        t.suffix_start = (uint32_t)(scan->pos - start);
        if (terminated) eat_identifier(scan);
        return t;
    }
    if (rust_lex_scan_first(scan) == 'r' && rust_lex_scan_peek(scan, 1) == '#' && rust_lex_is_id_start(rust_lex_scan_peek(scan, 2))) {
        rust_lex_scan_bump(scan, NULL);
        rust_lex_scan_bump(scan, NULL);
        rust_lex_scan_bump(scan, NULL);
        eat_while(scan, rust_lex_is_id_continue);
        return mk(RAWKIND_RawLifetime);
    }
    bool starts_with_number = rust_lex_scan_first(scan) >= '0' && rust_lex_scan_first(scan) <= '9';
    rust_lex_scan_bump(scan, NULL);
    eat_while(scan, rust_lex_is_id_continue);
    if (rust_lex_scan_first(scan) == '\'') {
        rust_lex_scan_bump(scan, NULL);
        RustLexRawToken t = mk(RAWKIND_Literal);
        t.lit = RAWLIT_Char;
        t.terminated = true;
        t.suffix_start = (uint32_t)(scan->pos - start);
        return t;
    }
    if (rust_lex_scan_first(scan) == '#' && !starts_with_number) return mk(RAWKIND_UnknownPrefixLifetime);
    RustLexRawToken t = mk(RAWKIND_Lifetime);
    t.starts_with_number = starts_with_number;
    return t;
}

RustLexRawToken rust_lex_scan_advance(RustLexScan* scan, bool* frontmatter_allowed) {
    size_t start = scan->pos;
    uint32_t c = 0;
    if (!rust_lex_scan_bump(scan, &c)) return mk(RAWKIND_Eof);
    RustLexRawToken t;
    if (*frontmatter_allowed && rust_lex_is_whitespace(c)) {
        uint32_t last = c;
        while (rust_lex_is_whitespace(rust_lex_scan_first(scan))) {
            uint32_t cc = 0;
            if (!rust_lex_scan_bump(scan, &cc)) break;
            last = cc;
        }
        if (last != '\n' && starts_with(scan, "---", 3)) {
            rust_lex_scan_bump(scan, NULL);
            t = frontmatter(scan, true);
        } else {
            t = mk(RAWKIND_Whitespace);
        }
    } else if (c == '-' && *frontmatter_allowed && starts_with(scan, "--", 2)) {
        t = frontmatter(scan, false);
    } else if (c == '/' && rust_lex_scan_first(scan) == '/') {
        t = line_comment(scan);
    } else if (c == '/' && rust_lex_scan_first(scan) == '*') {
        t = block_comment(scan);
    } else if (c == '/') {
        t = mk(RAWKIND_Slash);
    } else if (rust_lex_is_whitespace(c)) {
        eat_while(scan, rust_lex_is_whitespace);
        t = mk(RAWKIND_Whitespace);
    } else if (c == 'r' && rust_lex_scan_first(scan) == '#' && rust_lex_is_id_start(rust_lex_scan_peek(scan, 1))) {
        rust_lex_scan_bump(scan, NULL);
        eat_identifier(scan);
        t = mk(RAWKIND_RawIdent);
    } else if (c == 'r' && (rust_lex_scan_first(scan) == '#' || rust_lex_scan_first(scan) == '"')) {
        RustLexRawString res = rust_lex_scan_raw_string(scan);
        t = mk(RAWKIND_Literal);
        t.lit = RAWLIT_RawStr;
        t.suffix_start = (uint32_t)(scan->pos - start);
        if (res.err == RUST_LEX_RAW_NONE) {
            eat_identifier(scan);
            t.n_hashes = (int)res.n_hashes;
        }
    } else if (c == 'b') {
        t = c_or_byte_string(scan, start, true);
    } else if (c == 'c') {
        t = c_or_byte_string(scan, start, false);
    } else if (c >= '0' && c <= '9') {
        t = mk(RAWKIND_Literal);
        RustLexNumber number = rust_lex_scan_number(scan, c);
        t.base = number.base;
        t.lit = number.floating ? RAWLIT_Float : RAWLIT_Int;
        t.empty_int = number.empty_int;
        t.empty_exponent = number.empty_exponent;
        t.suffix_start = (uint32_t)(scan->pos - start);
        eat_identifier(scan);
    } else if (rust_lex_is_id_start(c)) {
        t = ident_or_unknown_prefix(scan);
    } else if (c == '#' && (rust_lex_scan_first(scan) == '"' || rust_lex_scan_first(scan) == '#')) {
        rust_lex_scan_bump(scan, NULL);
        t = mk(RAWKIND_GuardedStrPrefix);
    } else {
        switch (c) {
        case ';': t = mk(RAWKIND_Semi); break;
        case ',': t = mk(RAWKIND_Comma); break;
        case '.': t = mk(RAWKIND_Dot); break;
        case '(': t = mk(RAWKIND_OpenParen); break;
        case ')': t = mk(RAWKIND_CloseParen); break;
        case '{': t = mk(RAWKIND_OpenBrace); break;
        case '}': t = mk(RAWKIND_CloseBrace); break;
        case '[': t = mk(RAWKIND_OpenBracket); break;
        case ']': t = mk(RAWKIND_CloseBracket); break;
        case '@': t = mk(RAWKIND_At); break;
        case '#': t = mk(RAWKIND_Pound); break;
        case '~': t = mk(RAWKIND_Tilde); break;
        case '?': t = mk(RAWKIND_Question); break;
        case ':': t = mk(RAWKIND_Colon); break;
        case '$': t = mk(RAWKIND_Dollar); break;
        case '=': t = mk(RAWKIND_Eq); break;
        case '!': t = mk(RAWKIND_Bang); break;
        case '<': t = mk(RAWKIND_Lt); break;
        case '>': t = mk(RAWKIND_Gt); break;
        case '-': t = mk(RAWKIND_Minus); break;
        case '&': t = mk(RAWKIND_And); break;
        case '|': t = mk(RAWKIND_Or); break;
        case '+': t = mk(RAWKIND_Plus); break;
        case '*': t = mk(RAWKIND_Star); break;
        case '^': t = mk(RAWKIND_Caret); break;
        case '%': t = mk(RAWKIND_Percent); break;
        case '\'': t = lifetime_or_char(scan, start); break;
        case '"': {
            bool terminated = rust_lex_scan_double_quoted_string(scan);
            t = mk(RAWKIND_Literal);
            t.lit = RAWLIT_Str;
            t.terminated = terminated;
            t.suffix_start = (uint32_t)(scan->pos - start);
            if (terminated) eat_identifier(scan);
            break;
        }
        default:
            if (c >= 0x80 && rust_lex_is_emoji_char(c))
                t = invalid_ident(scan);
            else
                t = mk(RAWKIND_Unknown);
        }
    }
    if (*frontmatter_allowed && t.kind != RAWKIND_Whitespace) *frontmatter_allowed = false;
    t.len = (uint32_t)(scan->pos - start);
    return t;
}



// Return the cooked kind for raw punctuation and EOF.
RustLexTokenKind rust_lex_scan_token_kind(RustLexRawKind kind) {
    switch (kind) {
    case RAWKIND_Semi: return RUST_TOK_Semi;
    case RAWKIND_Comma: return RUST_TOK_Comma;
    case RAWKIND_Dot: return RUST_TOK_Dot;
    case RAWKIND_OpenParen: return RUST_TOK_OpenParen;
    case RAWKIND_CloseParen: return RUST_TOK_CloseParen;
    case RAWKIND_OpenBrace: return RUST_TOK_OpenBrace;
    case RAWKIND_CloseBrace: return RUST_TOK_CloseBrace;
    case RAWKIND_OpenBracket: return RUST_TOK_OpenBracket;
    case RAWKIND_CloseBracket: return RUST_TOK_CloseBracket;
    case RAWKIND_At: return RUST_TOK_At;
    case RAWKIND_Pound: return RUST_TOK_Pound;
    case RAWKIND_Tilde: return RUST_TOK_Tilde;
    case RAWKIND_Question: return RUST_TOK_Question;
    case RAWKIND_Colon: return RUST_TOK_Colon;
    case RAWKIND_Dollar: return RUST_TOK_Dollar;
    case RAWKIND_Eq: return RUST_TOK_Eq;
    case RAWKIND_Bang: return RUST_TOK_Bang;
    case RAWKIND_Lt: return RUST_TOK_Lt;
    case RAWKIND_Gt: return RUST_TOK_Gt;
    case RAWKIND_Minus: return RUST_TOK_Minus;
    case RAWKIND_And: return RUST_TOK_And;
    case RAWKIND_Or: return RUST_TOK_Or;
    case RAWKIND_Plus: return RUST_TOK_Plus;
    case RAWKIND_Star: return RUST_TOK_Star;
    case RAWKIND_Slash: return RUST_TOK_Slash;
    case RAWKIND_Caret: return RUST_TOK_Caret;
    case RAWKIND_Percent: return RUST_TOK_Percent;
    default: return RUST_TOK_Eof;
    }
}

size_t rust_lex_scan_strip_shebang(const char* data, size_t size) {
    if (size < 2 || data[0] != '#' || data[1] != '!') return 0;
    RustLexScan scan = {data, size, 2};
    bool allow_frontmatter = false;
    for (;;) {
        RustLexRawToken token = rust_lex_scan_advance(&scan, &allow_frontmatter);
        if (token.kind == RAWKIND_Whitespace) continue;
        if ((token.kind == RAWKIND_LineComment || token.kind == RAWKIND_BlockComment) &&
            token.doc == RAW_DOC_NONE) continue;
        if (token.kind == RAWKIND_OpenBracket) return 0;
        break;
    }
    const char* newline = memchr(data, '\n', size);
    return newline ? (size_t)(newline - data) : size;
}
