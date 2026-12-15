#include "lisp_reader_tokens.h"

#include <ctype.h>
#include <string.h>

bool lisp_reader_is_digit(char c) { return c >= '0' && c <= '9'; }

/** @brief The standard readtable's whitespace[2] characters. */
bool lisp_reader_is_whitespace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

/** @brief The terminating macro characters: a token ends at any of these. `#` is non-terminating. */
bool lisp_reader_is_terminating(char c) {
    return c == '"' || c == '\'' || c == '(' || c == ')' || c == ',' || c == ';' || c == '`';
}

/** @brief Upcases one ASCII byte and leaves every other byte (including UTF-8 continuation bytes) alone. */
char lisp_reader_upcase_ascii(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c; }

/** @brief Matches `[sign] digit+` starting at `i`, returning the index past it, or npos. */
static size_t match_digits(StrView t, size_t i) {
    const size_t start = i;
    while (i < t.len && lisp_reader_is_digit(t.ptr[i])) i++;
    return i == start ? SV_NPOS : i;
}

static bool is_exponent_marker(char c) {
    const char u = lisp_reader_upcase_ascii(c);
    return u == 'E' || u == 'S' || u == 'F' || u == 'D' || u == 'L';
}

static bool digit_ok(char c, int radix) {
    int value;
    if (c >= '0' && c <= '9') value = c - '0';
    else if (c >= 'a' && c <= 'z') value = c - 'a' + 10;
    else if (c >= 'A' && c <= 'Z') value = c - 'A' + 10;
    else return false;
    return value < radix;
}

/** @brief Reports whether a token is a rational in `radix` ([sign] digits, or a ratio of them). */
bool lisp_reader_is_rational(StrView t, int radix, bool *zero_denominator) {
    *zero_denominator = false;
    size_t i = 0;
    if (i < t.len && (t.ptr[i] == '+' || t.ptr[i] == '-')) i++;
    const size_t num_start = i;
    while (i < t.len && digit_ok(t.ptr[i], radix)) i++;
    if (i == num_start) return false;
    if (i == t.len) return true;
    if (t.ptr[i] != '/') return false;
    i++;
    const size_t den_start = i;
    bool all_zero = true;
    while (i < t.len && digit_ok(t.ptr[i], radix)) {
        if (t.ptr[i] != '0') all_zero = false;
        i++;
    }
    if (i == den_start || i != t.len) return false;
    *zero_denominator = all_zero;
    return true;
}

// The character names an implementation is required or commonly known to
// accept (CLHS 13.1.7, plus the semi-standard and ASCII control names
// SBCL, CCL, ECL and CLISP all read). A name outside this set is still
// accepted when it has the shape of a Unicode name (`Greek_Small_Letter_Alpha`)
// or a code point (`U+03BB`), which is how every Unicode-aware Lisp spells
// the rest.
static const char *const kCharNames[] = {
    "SPACE", "NEWLINE", "TAB",   "PAGE",  "RUBOUT", "LINEFEED", "RETURN", "BACKSPACE", "NUL",   "NULL",
    "BELL",  "ESCAPE",  "ESC",   "ALTMODE", "DELETE", "DEL",    "SOH",    "STX",       "ETX",   "EOT",
    "ENQ",   "ACK",     "BEL",   "BS",    "HT",     "LF",       "NL",     "VT",        "FF",    "NP",
    "CR",    "SO",      "SI",    "DLE",   "DC1",    "DC2",      "DC3",    "DC4",       "NAK",   "SYN",
    "ETB",   "CAN",     "EM",    "SUB",   "FS",     "GS",       "RS",     "US",        "SP",    "LINE_FEED",
    "FORM_FEED", "NO-BREAK_SPACE", "NBSP",
};

static bool known_char_name(StrView name, StrView upper);

/** @brief Levenshtein distance with an ASCII uppercase character name. */
static int distance(StrView name, StrView standard) {
    int prev[sizeof("BACKSPACE")], current[sizeof("BACKSPACE")];
    for (size_t j = 0; j <= standard.len; ++j) prev[j] = (int)j;
    for (size_t i = 1; i <= name.len; ++i) {
        current[0] = (int)i;
        for (size_t j = 1; j <= standard.len; ++j) {
            int remove = prev[j] + 1;
            int insert = current[j - 1] + 1;
            int replace = prev[j - 1] + (name.ptr[i - 1] != standard.ptr[j - 1]);
            int best = remove < insert ? remove : insert;
            current[j] = best < replace ? best : replace;
        }
        memcpy(prev, current, (standard.len + 1) * sizeof(prev[0]));
    }
    return prev[standard.len];
}

const char *lisp_reader_character_suggestion(StrView name) {
    static const char *const standard[] = {
        "SPACE", "NEWLINE", "TAB", "PAGE", "RUBOUT", "LINEFEED",
        "RETURN", "BACKSPACE", "ESCAPE", "DELETE",
    };
    // Longer names cannot be within two edits of a standard name.
    char uppercase[sizeof("BACKSPACE") + 1];
    if (name.len > sizeof uppercase) return NULL;
    for (size_t i = 0; i < name.len; ++i) uppercase[i] = lisp_reader_upcase_ascii(name.ptr[i]);
    StrView up = sv_make(uppercase, name.len);
    if (known_char_name(name, up)) return NULL;
    for (size_t i = 0; i < sizeof standard / sizeof standard[0]; ++i) {
        StrView candidate = sv_from_cstr(standard[i]);
        size_t limit = candidate.len >= 5 ? 2 : 1;
        if (up.len + limit < candidate.len || up.len > candidate.len + limit) continue;
        if (distance(up, candidate) <= (int)limit) return standard[i];
    }
    return NULL;
}

/** @brief Reports whether `name` (2+ characters, as written after `#\`) is a character name a Lisp reads. */
static bool known_char_name(StrView name, StrView up) {
    for (size_t i = 0; i < sizeof kCharNames / sizeof kCharNames[0]; ++i)
        if (sv_eq_cstr(up, kCharNames[i])) return true;
    // A Unicode name: SBCL and friends read any character's name with
    // spaces as underscores. Anything with an underscore or with
    // non-ASCII bytes is given the benefit of the doubt.
    for (size_t i = 0; i < name.len; ++i) {
        char c = name.ptr[i];
        if (c == '_' || (unsigned char)c >= 0x80) return true;
    }
    // A code point: U+3BB, u3BB, x3bb (CCL and SBCL both).
    size_t i = 0;
    if (up.len > 2 && up.ptr[0] == 'U' && up.ptr[1] == '+') i = 2;
    else if (up.len > 1 && (up.ptr[0] == 'U' || up.ptr[0] == 'X')) i = 1;
    if (i > 0) {
        bool hex = true;
        for (size_t k = i; k < up.len; k++) {
            if (isxdigit((unsigned char)(up.ptr[k])) == 0) hex = false;
        }
        if (hex) return true;
    }
    // Control-character notation (`#\^A`, `#\C-a`) some implementations accept.
    if (up.len >= 2 && up.ptr[0] == '^') return true;
    return false;
}

/** @brief The byte length of the UTF-8 sequence a lead byte starts (1 for anything malformed). */
size_t lisp_reader_utf8_width(unsigned char lead) {
    if (lead < 0x80) return 1;
    if ((lead >> 5) == 0x6) return 2;
    if ((lead >> 4) == 0xE) return 3;
    if ((lead >> 3) == 0x1E) return 4;
    return 1;
}

bool lisp_reader_is_number(StrView t) {
    if (!t.len) return false;
    size_t i = 0;
    if (t.ptr[i] == '+' || t.ptr[i] == '-') i++;
    if (i >= t.len) return false;
    // integer: digits [.]   ratio: digits / digits
    size_t after = match_digits(t, i);
    if (after != SV_NPOS) {
        if (after == t.len) return true;
        if (t.ptr[after] == '/') {
            const size_t den = match_digits(t, after + 1);
            return den == t.len;
        }
        if (t.ptr[after] == '.' && after + 1 == t.len) return true;
        // float: digits [. digits*] exponent | digits . digits+ [exponent]
        size_t j = after;
        bool has_fraction = false;
        if (t.ptr[j] == '.') {
            j++;
            const size_t frac = match_digits(t, j);
            if (frac != SV_NPOS) {
                j = frac;
                has_fraction = true;
            }
        }
        if (j == t.len) return has_fraction;
        if (is_exponent_marker(t.ptr[j])) {
            j++;
            if (j < t.len && (t.ptr[j] == '+' || t.ptr[j] == '-')) j++;
            const size_t exp = match_digits(t, j);
            return exp == t.len;
        }
        return false;
    }
    // float with no integer part: . digits+ [exponent]
    if (t.ptr[i] != '.') return false;
    size_t j = match_digits(t, i + 1);
    if (j == SV_NPOS) return false;
    if (j == t.len) return true;
    if (!is_exponent_marker(t.ptr[j])) return false;
    j++;
    if (j < t.len && (t.ptr[j] == '+' || t.ptr[j] == '-')) j++;
    return match_digits(t, j) == t.len;
}
