// Copyright 2016 Google Inc., Apache License 2.0, ported from google-java-format 1.36.1
// (core/src/main/java/com/google/googlejavaformat/java/javadoc/).
//
// GJF's javadoc formatter (JavadocFormatter, JavadocLexer, JavadocWriter, Token,
// NestingStack, CharStream), ported nearly 1:1 so a diff against GJF can be
// localised to the Java method it came from. Names follow the Java ones.
//
// Only the classic `/** ... */` path is ported. GJF also has a Markdown `///`
// path (MarkdownPositions.java), but the reference GJF runs on JDK 21, where
// JavaInputAstVisitor never records markdown javadoc positions (it checks
// Runtime.version().feature() >= 23), so formatJavadoc is only ever called on
// `/** ... */` comments.
//
// Java semantics kept exactly: lengths and columns are UTF-16 code units
// (String.length()); every java.util.regex Pattern is a hand matcher with
// Java's meaning (`\s` = [ \t\n\x0B\f\r], `\w` = [a-zA-Z_0-9], `.` excludes
// line terminators unless DOTALL, CASE_INSENSITIVE is ASCII-only, and `\b`
// on JDK 21 is ASCII-word based but still treats a non-spacing mark (Mn) that
// follows a letter/digit as a word character).

#include "java_gjf_javadoc_lex.h"

/** Java String.length(): UTF-16 code units. A 4-byte UTF-8 sequence is 2 units. */
int java_gjf_doc_utf16_length(StrView s) {
    int n = 0;
    for (size_t i = 0; i < s.len; i++) {
        unsigned char b = (unsigned char)s.ptr[i];
        if ((b & 0xC0U) != 0x80U) n += (b >= 0xF0U) ? 2 : 1;
    }
    return n;
}

/** Decodes the code point at byte `i` (lenient: a bad sequence yields its first byte). */
static uint32_t code_point_at(StrView s, size_t i, size_t *len_out) {
    unsigned char b0 = (unsigned char)s.ptr[i];
    size_t len = 1;
    uint32_t cp = b0;
    if (b0 >= 0xF0U && b0 < 0xF8U) {
        len = 4;
        cp = b0 & 0x07U;
    } else if (b0 >= 0xE0U) {
        len = 3;
        cp = b0 & 0x0FU;
    } else if (b0 >= 0xC0U) {
        len = 2;
        cp = b0 & 0x1FU;
    }
    if (len > 1) {
        if (i + len > s.len) {
            len = 1;
            cp = b0;
        } else {
            for (size_t k = 1; k < len; ++k) {
                unsigned char b = (unsigned char)s.ptr[i + k];
                if ((b & 0xC0U) != 0x80U) {
                    len = 1;
                    cp = b0;
                    break;
                }
                cp = (cp << 6) | (b & 0x3FU);
            }
        }
    }
    if (len_out != NULL) *len_out = len;
    return cp;
}

static bool ascii_word(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/** Java regex `\s` without UNICODE_CHARACTER_CLASS. */
static bool java_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\x0B' || c == '\f' || c == '\r';
}

static char ascii_lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }

typedef struct CpRange {
    uint32_t lo, hi;
} CpRange;

// Character.getType(c) == NON_SPACING_MARK on JDK 21 (Unicode 15.0), generated
// from the reference JVM.
static const CpRange kNonSpacingMarks[] = {
    {0x300,0x36F},{0x483,0x487},{0x591,0x5BD},{0x5BF,0x5BF},{0x5C1,0x5C2},{0x5C4,0x5C5},
    {0x5C7,0x5C7},{0x610,0x61A},{0x64B,0x65F},{0x670,0x670},{0x6D6,0x6DC},{0x6DF,0x6E4},
    {0x6E7,0x6E8},{0x6EA,0x6ED},{0x711,0x711},{0x730,0x74A},{0x7A6,0x7B0},{0x7EB,0x7F3},
    {0x7FD,0x7FD},{0x816,0x819},{0x81B,0x823},{0x825,0x827},{0x829,0x82D},{0x859,0x85B},
    {0x898,0x89F},{0x8CA,0x8E1},{0x8E3,0x902},{0x93A,0x93A},{0x93C,0x93C},{0x941,0x948},
    {0x94D,0x94D},{0x951,0x957},{0x962,0x963},{0x981,0x981},{0x9BC,0x9BC},{0x9C1,0x9C4},
    {0x9CD,0x9CD},{0x9E2,0x9E3},{0x9FE,0x9FE},{0xA01,0xA02},{0xA3C,0xA3C},{0xA41,0xA42},
    {0xA47,0xA48},{0xA4B,0xA4D},{0xA51,0xA51},{0xA70,0xA71},{0xA75,0xA75},{0xA81,0xA82},
    {0xABC,0xABC},{0xAC1,0xAC5},{0xAC7,0xAC8},{0xACD,0xACD},{0xAE2,0xAE3},{0xAFA,0xAFF},
    {0xB01,0xB01},{0xB3C,0xB3C},{0xB3F,0xB3F},{0xB41,0xB44},{0xB4D,0xB4D},{0xB55,0xB56},
    {0xB62,0xB63},{0xB82,0xB82},{0xBC0,0xBC0},{0xBCD,0xBCD},{0xC00,0xC00},{0xC04,0xC04},
    {0xC3C,0xC3C},{0xC3E,0xC40},{0xC46,0xC48},{0xC4A,0xC4D},{0xC55,0xC56},{0xC62,0xC63},
    {0xC81,0xC81},{0xCBC,0xCBC},{0xCBF,0xCBF},{0xCC6,0xCC6},{0xCCC,0xCCD},{0xCE2,0xCE3},
    {0xD00,0xD01},{0xD3B,0xD3C},{0xD41,0xD44},{0xD4D,0xD4D},{0xD62,0xD63},{0xD81,0xD81},
    {0xDCA,0xDCA},{0xDD2,0xDD4},{0xDD6,0xDD6},{0xE31,0xE31},{0xE34,0xE3A},{0xE47,0xE4E},
    {0xEB1,0xEB1},{0xEB4,0xEBC},{0xEC8,0xECE},{0xF18,0xF19},{0xF35,0xF35},{0xF37,0xF37},
    {0xF39,0xF39},{0xF71,0xF7E},{0xF80,0xF84},{0xF86,0xF87},{0xF8D,0xF97},{0xF99,0xFBC},
    {0xFC6,0xFC6},{0x102D,0x1030},{0x1032,0x1037},{0x1039,0x103A},{0x103D,0x103E},{0x1058,0x1059},
    {0x105E,0x1060},{0x1071,0x1074},{0x1082,0x1082},{0x1085,0x1086},{0x108D,0x108D},{0x109D,0x109D},
    {0x135D,0x135F},{0x1712,0x1714},{0x1732,0x1733},{0x1752,0x1753},{0x1772,0x1773},{0x17B4,0x17B5},
    {0x17B7,0x17BD},{0x17C6,0x17C6},{0x17C9,0x17D3},{0x17DD,0x17DD},{0x180B,0x180D},{0x180F,0x180F},
    {0x1885,0x1886},{0x18A9,0x18A9},{0x1920,0x1922},{0x1927,0x1928},{0x1932,0x1932},{0x1939,0x193B},
    {0x1A17,0x1A18},{0x1A1B,0x1A1B},{0x1A56,0x1A56},{0x1A58,0x1A5E},{0x1A60,0x1A60},{0x1A62,0x1A62},
    {0x1A65,0x1A6C},{0x1A73,0x1A7C},{0x1A7F,0x1A7F},{0x1AB0,0x1ABD},{0x1ABF,0x1ACE},{0x1B00,0x1B03},
    {0x1B34,0x1B34},{0x1B36,0x1B3A},{0x1B3C,0x1B3C},{0x1B42,0x1B42},{0x1B6B,0x1B73},{0x1B80,0x1B81},
    {0x1BA2,0x1BA5},{0x1BA8,0x1BA9},{0x1BAB,0x1BAD},{0x1BE6,0x1BE6},{0x1BE8,0x1BE9},{0x1BED,0x1BED},
    {0x1BEF,0x1BF1},{0x1C2C,0x1C33},{0x1C36,0x1C37},{0x1CD0,0x1CD2},{0x1CD4,0x1CE0},{0x1CE2,0x1CE8},
    {0x1CED,0x1CED},{0x1CF4,0x1CF4},{0x1CF8,0x1CF9},{0x1DC0,0x1DFF},{0x20D0,0x20DC},{0x20E1,0x20E1},
    {0x20E5,0x20F0},{0x2CEF,0x2CF1},{0x2D7F,0x2D7F},{0x2DE0,0x2DFF},{0x302A,0x302D},{0x3099,0x309A},
    {0xA66F,0xA66F},{0xA674,0xA67D},{0xA69E,0xA69F},{0xA6F0,0xA6F1},{0xA802,0xA802},{0xA806,0xA806},
    {0xA80B,0xA80B},{0xA825,0xA826},{0xA82C,0xA82C},{0xA8C4,0xA8C5},{0xA8E0,0xA8F1},{0xA8FF,0xA8FF},
    {0xA926,0xA92D},{0xA947,0xA951},{0xA980,0xA982},{0xA9B3,0xA9B3},{0xA9B6,0xA9B9},{0xA9BC,0xA9BD},
    {0xA9E5,0xA9E5},{0xAA29,0xAA2E},{0xAA31,0xAA32},{0xAA35,0xAA36},{0xAA43,0xAA43},{0xAA4C,0xAA4C},
    {0xAA7C,0xAA7C},{0xAAB0,0xAAB0},{0xAAB2,0xAAB4},{0xAAB7,0xAAB8},{0xAABE,0xAABF},{0xAAC1,0xAAC1},
    {0xAAEC,0xAAED},{0xAAF6,0xAAF6},{0xABE5,0xABE5},{0xABE8,0xABE8},{0xABED,0xABED},{0xFB1E,0xFB1E},
    {0xFE00,0xFE0F},{0xFE20,0xFE2F},{0x101FD,0x101FD},{0x102E0,0x102E0},{0x10376,0x1037A},{0x10A01,0x10A03},
    {0x10A05,0x10A06},{0x10A0C,0x10A0F},{0x10A38,0x10A3A},{0x10A3F,0x10A3F},{0x10AE5,0x10AE6},{0x10D24,0x10D27},
    {0x10EAB,0x10EAC},{0x10EFD,0x10EFF},{0x10F46,0x10F50},{0x10F82,0x10F85},{0x11001,0x11001},{0x11038,0x11046},
    {0x11070,0x11070},{0x11073,0x11074},{0x1107F,0x11081},{0x110B3,0x110B6},{0x110B9,0x110BA},{0x110C2,0x110C2},
    {0x11100,0x11102},{0x11127,0x1112B},{0x1112D,0x11134},{0x11173,0x11173},{0x11180,0x11181},{0x111B6,0x111BE},
    {0x111C9,0x111CC},{0x111CF,0x111CF},{0x1122F,0x11231},{0x11234,0x11234},{0x11236,0x11237},{0x1123E,0x1123E},
    {0x11241,0x11241},{0x112DF,0x112DF},{0x112E3,0x112EA},{0x11300,0x11301},{0x1133B,0x1133C},{0x11340,0x11340},
    {0x11366,0x1136C},{0x11370,0x11374},{0x11438,0x1143F},{0x11442,0x11444},{0x11446,0x11446},{0x1145E,0x1145E},
    {0x114B3,0x114B8},{0x114BA,0x114BA},{0x114BF,0x114C0},{0x114C2,0x114C3},{0x115B2,0x115B5},{0x115BC,0x115BD},
    {0x115BF,0x115C0},{0x115DC,0x115DD},{0x11633,0x1163A},{0x1163D,0x1163D},{0x1163F,0x11640},{0x116AB,0x116AB},
    {0x116AD,0x116AD},{0x116B0,0x116B5},{0x116B7,0x116B7},{0x1171D,0x1171F},{0x11722,0x11725},{0x11727,0x1172B},
    {0x1182F,0x11837},{0x11839,0x1183A},{0x1193B,0x1193C},{0x1193E,0x1193E},{0x11943,0x11943},{0x119D4,0x119D7},
    {0x119DA,0x119DB},{0x119E0,0x119E0},{0x11A01,0x11A0A},{0x11A33,0x11A38},{0x11A3B,0x11A3E},{0x11A47,0x11A47},
    {0x11A51,0x11A56},{0x11A59,0x11A5B},{0x11A8A,0x11A96},{0x11A98,0x11A99},{0x11C30,0x11C36},{0x11C38,0x11C3D},
    {0x11C3F,0x11C3F},{0x11C92,0x11CA7},{0x11CAA,0x11CB0},{0x11CB2,0x11CB3},{0x11CB5,0x11CB6},{0x11D31,0x11D36},
    {0x11D3A,0x11D3A},{0x11D3C,0x11D3D},{0x11D3F,0x11D45},{0x11D47,0x11D47},{0x11D90,0x11D91},{0x11D95,0x11D95},
    {0x11D97,0x11D97},{0x11EF3,0x11EF4},{0x11F00,0x11F01},{0x11F36,0x11F3A},{0x11F40,0x11F40},{0x11F42,0x11F42},
    {0x13440,0x13440},{0x13447,0x13455},{0x16AF0,0x16AF4},{0x16B30,0x16B36},{0x16F4F,0x16F4F},{0x16F8F,0x16F92},
    {0x16FE4,0x16FE4},{0x1BC9D,0x1BC9E},{0x1CF00,0x1CF2D},{0x1CF30,0x1CF46},{0x1D167,0x1D169},{0x1D17B,0x1D182},
    {0x1D185,0x1D18B},{0x1D1AA,0x1D1AD},{0x1D242,0x1D244},{0x1DA00,0x1DA36},{0x1DA3B,0x1DA6C},{0x1DA75,0x1DA75},
    {0x1DA84,0x1DA84},{0x1DA9B,0x1DA9F},{0x1DAA1,0x1DAAF},{0x1E000,0x1E006},{0x1E008,0x1E018},{0x1E01B,0x1E021},
    {0x1E023,0x1E024},{0x1E026,0x1E02A},{0x1E08F,0x1E08F},{0x1E130,0x1E136},{0x1E2AE,0x1E2AE},{0x1E2EC,0x1E2EF},
    {0x1E4EC,0x1E4EF},{0x1E8D0,0x1E8D6},{0x1E944,0x1E94A},{0xE0100,0xE01EF},
};

static bool nonspacing_mark(uint32_t cp) {
    size_t lo = 0;
    size_t hi = sizeof(kNonSpacingMarks) / sizeof(kNonSpacingMarks[0]);
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (cp < kNonSpacingMarks[mid].lo) {
            hi = mid;
        } else if (cp > kNonSpacingMarks[mid].hi) {
            lo = mid + 1;
        } else {
            return true;
        }
    }
    return false;
}

/**
 * Java `\b` at byte `i` where the character before `i` is known to be an ASCII
 * letter or digit (true for every `\b` in these patterns). On JDK 21 the right
 * side is a word character if it is ASCII [A-Za-z0-9_], or a non-spacing mark
 * with a letter/digit base before it (always so here). Region end = no char.
 */
static bool word_boundary(StrView s, size_t i) {
    if (i >= s.len) return true;
    if (ascii_word(s.ptr[i])) return false;
    return !nonspacing_mark(code_point_at(s, i, NULL));
}

static bool starts_with_at(StrView s, size_t pos, StrView prefix) {
    return pos <= s.len && sv_starts_with(sv_tail(s, pos), prefix);
}

static StrView java_trim(StrView value) {
    size_t b = 0, e = value.len;
    while (b < e && (unsigned char)value.ptr[b] <= 0x20u) b++;
    while (e > b && (unsigned char)value.ptr[e - 1] <= 0x20u) e--;
    return sv_sub(value, b, e - b);
}

/** CLASSIC_NEWLINE_PATTERN = "[ \t]*\n[ \t]*[*]?[ \t]?" */
static size_t match_classic_newline(StrView s, size_t p) {
    size_t i = p;
    while (i < s.len && (s.ptr[i] == ' ' || s.ptr[i] == '\t')) ++i;
    if (i >= s.len || s.ptr[i] != '\n') return SV_NPOS;
    ++i;
    while (i < s.len && (s.ptr[i] == ' ' || s.ptr[i] == '\t')) ++i;
    if (i < s.len && s.ptr[i] == '*') ++i;
    if (i < s.len && (s.ptr[i] == ' ' || s.ptr[i] == '\t')) ++i;
    return i;
}

/** FOOTER_TAG_PATTERN = "@(param\\s+<\\w+>|[a-z]\\w*)" */
static size_t match_footer_tag(StrView s, size_t p) {
    if (p >= s.len || s.ptr[p] != '@') return SV_NPOS;
    size_t i = p + 1;
    if (starts_with_at(s, i, SV_LIT("param"))) {
        size_t j = i + 5;
        size_t k = j;
        while (k < s.len && java_space(s.ptr[k])) ++k;
        if (k > j && k < s.len && s.ptr[k] == '<') {
            size_t w = k + 1;
            size_t x = w;
            while (x < s.len && ascii_word(s.ptr[x])) ++x;
            if (x > w && x < s.len && s.ptr[x] == '>') return x + 1;
        }
    }
    if (i < s.len && s.ptr[i] >= 'a' && s.ptr[i] <= 'z') {
        ++i;
        while (i < s.len && ascii_word(s.ptr[i])) ++i;
        return i;
    }
    return SV_NPOS;
}

/** "<!--\\s*MOE:" + which + "\\s*-->" */
static size_t match_moe_strip(StrView s, size_t p, StrView which) {
    if (!starts_with_at(s, p, SV_LIT("<!--"))) return SV_NPOS;
    size_t i = p + 4;
    while (i < s.len && java_space(s.ptr[i])) ++i;
    if (!starts_with_at(s, i, SV_LIT("MOE:"))) return SV_NPOS;
    i += 4;
    if (!starts_with_at(s, i, which)) return SV_NPOS;
    i += which.len;
    while (i < s.len && java_space(s.ptr[i])) ++i;
    if (!starts_with_at(s, i, SV_LIT("-->"))) return SV_NPOS;
    return i + 3;
}

/** HTML_COMMENT_PATTERN = "<!--.*?-->" with DOTALL */
static size_t match_html_comment(StrView s, size_t p) {
    if (!starts_with_at(s, p, SV_LIT("<!--"))) return SV_NPOS;
    size_t e = sv_find(s, SV_LIT("-->"), p + 4);
    return e == SV_NPOS ? SV_NPOS : e + 3;
}

/** SNIPPET_TAG_OPEN_PATTERN = "[{]@snippet\\b" */
static size_t match_snippet_open(StrView s, size_t p) {
    if (!starts_with_at(s, p, SV_LIT("{@snippet"))) return SV_NPOS;
    size_t e = p + 9;
    return word_boundary(s, e) ? e : SV_NPOS;
}

/** INLINE_TAG_OPEN_PATTERN = "[{]@\\w*" */
static size_t match_inline_open(StrView s, size_t p) {
    if (!starts_with_at(s, p, SV_LIT("{@"))) return SV_NPOS;
    size_t i = p + 2;
    while (i < s.len && ascii_word(s.ptr[i])) ++i;
    return i;
}

/** CLASSIC_LITERAL_PATTERN = ".[^ \t\n@<{}*]*" with DOTALL */
static size_t match_literal(StrView s, size_t p) {
    if (p >= s.len) return SV_NPOS;
    size_t len = 1;
    code_point_at(s, p, &len);
    size_t i = p + len;
    while (i < s.len) {
        char c = s.ptr[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '@' || c == '<' || c == '{' || c == '}' || c == '*') break;
        ++i;
    }
    return i;
}


typedef enum Context {
    NO_CONTEXT,
    PRE, CODE, TABLE, SNIPPET, BRACE, INLINE,
} Context;

#define CONTEXT_BIT(c) (1u << (c))

typedef struct Lexer {
    StrView text;
    ARRAY(Context) stack;
    size_t position;
    size_t run_start, run_end;
    size_t cache_from, cache_gt;
    bool cache_valid;
    bool since_newline;
} Lexer;

typedef struct HtmlTag {
    const char *names[3];
    Context context;
    JavaGjfDocKind open, close;
} HtmlTag;

static unsigned contexts(const Lexer *lexer) {
    unsigned mask = 0;
    for (size_t i = 0; i < lexer->stack.len; i++) mask |= CONTEXT_BIT(lexer->stack.items[i]);
    return mask;
}

static bool preserve(unsigned mask) {
    return (mask & (CONTEXT_BIT(PRE) | CONTEXT_BIT(CODE) | CONTEXT_BIT(TABLE) | CONTEXT_BIT(SNIPPET))) != 0;
}

static void pop_through(Lexer *lexer, Context target) {
    for (size_t i = lexer->stack.len; i-- > 0;) {
        if (lexer->stack.items[i] != target) continue;
        lexer->stack.len = i;
        return;
    }
}

static bool name_at(StrView text, StrView name) {
    if (text.len < name.len) return false;
    for (size_t i = 0; i < name.len; i++) {
        char c = ascii_lower(text.ptr[i]);
        if (name.ptr[i] == '#') {
            if (c < '1' || c > '6') return false;
        } else if (c != name.ptr[i]) {
            return false;
        }
    }
    return true;
}

static size_t next_gt(Lexer *lexer, size_t from) {
    if (lexer->cache_valid && from >= lexer->cache_from &&
        (lexer->cache_gt == SV_NPOS || from <= lexer->cache_gt)) return lexer->cache_gt;
    lexer->cache_from = from;
    lexer->cache_gt = sv_find_char(lexer->text, '>', from);
    lexer->cache_valid = true;
    return lexer->cache_gt;
}

static size_t html_tag(Lexer *lexer, const HtmlTag *tag, bool closing) {
    size_t i = lexer->position + (closing ? 2u : 1u);
    StrView text = sv_tail(lexer->text, i);
    for (size_t k = 0; k < sizeof(tag->names) / sizeof(tag->names[0]) && tag->names[k]; k++) {
        StrView name = sv_from_cstr(tag->names[k]);
        if (!name_at(text, name) || !word_boundary(lexer->text, i + name.len)) continue;
        size_t end = next_gt(lexer, i + name.len);
        return end == SV_NPOS ? end : end + 1;
    }
    return SV_NPOS;
}

static size_t match_newline(Lexer *lexer) {
    StrView text = lexer->text;
    size_t p = lexer->position;
    if (text.ptr[p] == ' ' || text.ptr[p] == '\t') {
        if (p < lexer->run_start || p >= lexer->run_end) {
            lexer->run_start = p;
            lexer->run_end = p;
            while (lexer->run_end < text.len && (text.ptr[lexer->run_end] == ' ' || text.ptr[lexer->run_end] == '\t')) {
                lexer->run_end++;
            }
        }
        if (lexer->run_end >= text.len || text.ptr[lexer->run_end] != '\n') return SV_NPOS;
    }
    return match_classic_newline(text, p);
}

static size_t consume_token(Lexer *lexer, JavaGjfDocKind *kind) {
    size_t pos = lexer->position;
    StrView text = lexer->text;
    unsigned mask = contexts(lexer);
    bool preserving = preserve(mask);
    size_t end = match_newline(lexer);
    if (end != SV_NPOS) {
        lexer->since_newline = false;
        *kind = preserving ? GJF_DOC_FORCED_NEWLINE : GJF_DOC_WHITESPACE;
        return end;
    }
    if (text.ptr[pos] == ' ' || text.ptr[pos] == '\t') {
        *kind = preserving ? GJF_DOC_LITERAL : GJF_DOC_WHITESPACE;
        return pos + 1;
    }
    if (!lexer->since_newline) {
        end = match_footer_tag(text, pos);
        if (end != SV_NPOS) {
            if (lexer->stack.len) return SV_NPOS;
            lexer->since_newline = true;
            *kind = GJF_DOC_FOOTER_JAVADOC_TAG_START;
            return end;
        }
    }
    lexer->since_newline = true;

    const unsigned inline_contexts = CONTEXT_BIT(SNIPPET) | CONTEXT_BIT(INLINE);
    const unsigned brace_contexts = inline_contexts | CONTEXT_BIT(BRACE);
    *kind = GJF_DOC_LITERAL;
    end = match_snippet_open(text, pos);
    if (end != SV_NPOS) {
        Context context = mask & brace_contexts ? BRACE : SNIPPET;
        array_push(&lexer->stack, context);
        if (context == SNIPPET) *kind = GJF_DOC_SNIPPET_BEGIN;
        return end;
    }
    end = match_inline_open(text, pos);
    if (end != SV_NPOS) {
        array_push(&lexer->stack, INLINE);
        return end;
    }
    if (text.ptr[pos] == '{') {
        if (mask & brace_contexts) array_push(&lexer->stack, BRACE);
        return pos + 1;
    }
    if (text.ptr[pos] == '}') {
        if (lexer->stack.len && (CONTEXT_BIT(array_last(&lexer->stack)) & brace_contexts)) {
            if (array_pop(&lexer->stack) == SNIPPET) *kind = GJF_DOC_SNIPPET_END;
        }
        return pos + 1;
    }

    if (text.ptr[pos] != '<' || (mask & inline_contexts)) return match_literal(text, pos);
    bool closing = starts_with_at(text, pos, SV_LIT("</"));
    static const HtmlTag preserving_tags[] = {
        {{"pre"}, PRE, GJF_DOC_PRE_OPEN_TAG, GJF_DOC_PRE_CLOSE_TAG},
        {{"code"}, CODE, GJF_DOC_CODE_OPEN_TAG, GJF_DOC_CODE_CLOSE_TAG},
        {{"table"}, TABLE, GJF_DOC_TABLE_OPEN_TAG, GJF_DOC_TABLE_CLOSE_TAG},
    };
    for (size_t i = 0; i < sizeof(preserving_tags) / sizeof(preserving_tags[0]); i++) {
        const HtmlTag *tag = &preserving_tags[i];
        end = html_tag(lexer, tag, closing);
        if (end == SV_NPOS) continue;
        if (closing) {
            pop_through(lexer, tag->context);
            if (!preserve(contexts(lexer))) *kind = tag->close;
        } else {
            array_push(&lexer->stack, tag->context);
            if (!preserving) *kind = tag->open;
        }
        return end;
    }
    if (preserving) return match_literal(text, pos);

    static const HtmlTag structural_tags[] = {
        {{"p"}, NO_CONTEXT, GJF_DOC_PARAGRAPH_OPEN_TAG, GJF_DOC_PARAGRAPH_CLOSE_TAG},
        {{"ul", "ol", "dl"}, NO_CONTEXT, GJF_DOC_LIST_OPEN_TAG, GJF_DOC_LIST_CLOSE_TAG},
        {{"li", "dt", "dd"}, NO_CONTEXT, GJF_DOC_LIST_ITEM_OPEN_TAG, GJF_DOC_LIST_ITEM_CLOSE_TAG},
        {{"blockquote"}, NO_CONTEXT, GJF_DOC_BLOCK_QUOTE_OPEN_TAG, GJF_DOC_BLOCK_QUOTE_CLOSE_TAG},
        {{"h#"}, NO_CONTEXT, GJF_DOC_HEADER_OPEN_TAG, GJF_DOC_HEADER_CLOSE_TAG},
        {{"br"}, NO_CONTEXT, GJF_DOC_BR_TAG, GJF_DOC_LITERAL},
    };
    for (size_t i = 0; i < sizeof(structural_tags) / sizeof(structural_tags[0]); i++) {
        const HtmlTag *tag = &structural_tags[i];
        if (closing && tag->close == GJF_DOC_LITERAL) continue;
        end = html_tag(lexer, tag, closing);
        if (end == SV_NPOS) continue;
        *kind = closing ? tag->close : tag->open;
        return end;
    }
    end = match_moe_strip(text, pos, SV_LIT("begin_intracomment_strip"));
    if (end != SV_NPOS) {
        *kind = GJF_DOC_MOE_BEGIN_STRIP_COMMENT;
        return end;
    }
    end = match_moe_strip(text, pos, SV_LIT("end_intracomment_strip"));
    if (end != SV_NPOS) {
        *kind = GJF_DOC_MOE_END_STRIP_COMMENT;
        return end;
    }
    end = match_html_comment(text, pos);
    if (end != SV_NPOS) {
        *kind = GJF_DOC_HTML_COMMENT;
        return end;
    }
    return match_literal(text, pos);
}

static Str normalize_line_endings(StrView input) {
    Str out = {0};
    str_reserve(&out, input.len);
    for (size_t i = 0; i < input.len; i++) {
        char c = input.ptr[i];
        if (c == '\r') {
            str_push(&out, '\n');
            if (i + 1 < input.len && input.ptr[i + 1] == '\n') i++;
        } else {
            str_push(&out, c);
        }
    }
    return out;
}

static void push(JavaGjfDocTokens *out, JavaGjfDocKind kind, StrView value) {
    array_push(out, ((JavaGjfDocToken){kind, value}));
}

static StrView stash(Arena *arena, const Str *value) {
    return sv_make(arena_strndup(arena, str_cstr(value), value->len), value->len);
}

static void join_adjacent(JavaGjfDocLex *result) {
    JavaGjfDocTokens source = result->tokens, out = {0};
    Str literal = {0}, whitespace = {0};
    size_t i = 0;
    while (i < source.len) {
        const JavaGjfDocToken *token = &source.items[i];
        if (token->kind == GJF_DOC_LITERAL) {
            str_append(&literal, token->value);
            i++;
            continue;
        }
        if (!literal.len && token->kind != GJF_DOC_WHITESPACE) {
            array_push(&out, *token);
            i++;
            continue;
        }
        str_clear(&whitespace);
        while (i < source.len && source.items[i].kind == GJF_DOC_WHITESPACE) {
            str_append(&whitespace, source.items[i++].value);
        }
        if (literal.len && i < source.len && source.items[i].kind == GJF_DOC_LITERAL &&
            sv_starts_with(source.items[i].value, SV_LIT("@"))) {
            str_push(&literal, ' ');
            str_append(&literal, source.items[i++].value);
            continue;
        }
        if (literal.len) {
            push(&out, GJF_DOC_LITERAL, stash(&result->joined, &literal));
            str_clear(&literal);
        }
        if (whitespace.len) push(&out, GJF_DOC_WHITESPACE, stash(&result->joined, &whitespace));
    }
    str_free(&literal);
    str_free(&whitespace);
    array_free(&source);
    result->tokens = out;
}

static void infer_paragraphs(JavaGjfDocLex *result) {
    JavaGjfDocTokens source = result->tokens, out = {0};
    for (size_t i = 0; i < source.len; i++) {
        const JavaGjfDocToken *token = &source.items[i];
        if (i > 0 && i + 1 < source.len && token->kind == GJF_DOC_WHITESPACE &&
            source.items[i - 1].kind == GJF_DOC_LITERAL && source.items[i + 1].kind == GJF_DOC_LITERAL) {
            size_t first = sv_find_char(token->value, '\n', 0);
            array_push(&out, *token);
            if (first != SV_NPOS && sv_find_char(token->value, '\n', first + 1) != SV_NPOS) {
                push(&out, GJF_DOC_PARAGRAPH_OPEN_TAG, SV_LIT("<p>"));
            }
        } else {
            array_push(&out, *token);
        }
    }
    array_free(&source);
    result->tokens = out;
}

static void optionalize_after_links(JavaGjfDocTokens *tokens) {
    for (size_t i = 1; i < tokens->len; i++) {
        const JavaGjfDocToken *previous = &tokens->items[i - 1];
        StrView text = previous->value;
        if (tokens->items[i].kind == GJF_DOC_WHITESPACE && previous->kind == GJF_DOC_LITERAL &&
            text.len >= 6 && sv_starts_with(text, SV_LIT("href=")) &&
            sv_find_char(text, '>', 0) == text.len - 1) {
            tokens->items[i].kind = GJF_DOC_OPTIONAL_LINE_BREAK;
        }
    }
}

static bool pre_code(StrView text) {
    size_t i = 0;
    while (i < text.len && (text.ptr[i] == ' ' || text.ptr[i] == '\t')) i++;
    return sv_eq_cstr(sv_tail(text, i), "{@code");
}

static void deindent_block(JavaGjfDocTokens *out, const JavaGjfDocToken *tokens, size_t begin, size_t end) {
    while (begin < end && tokens[begin].kind == GJF_DOC_FORCED_NEWLINE) begin++;
    while (end > begin && tokens[end - 1].kind == GJF_DOC_FORCED_NEWLINE) end--;
    if (begin == end) return;
    JavaGjfDocToken last = tokens[end - 1];
    bool trailing_brace = last.kind == GJF_DOC_LITERAL && sv_ends_with(last.value, SV_LIT("}"));
    bool new_line = trailing_brace && java_gjf_doc_utf16_length(last.value) > 1;
    if (trailing_brace) {
        last.value.len--;
        if (!new_line) end--;
    }
    size_t indent = SV_NPOS;
    for (size_t i = begin; i < end; i++) {
        JavaGjfDocToken token = i + 1 == end && new_line ? last : tokens[i];
        if (token.kind != GJF_DOC_LITERAL) continue;
        size_t j = 0;
        while (j < token.value.len && token.value.ptr[j] == ' ') j++;
        if (j < token.value.len && j < indent) indent = j;
    }
    push(out, GJF_DOC_FORCED_NEWLINE, SV_LIT("\n"));
    for (size_t i = begin; i < end; i++) {
        JavaGjfDocToken token = i + 1 == end && new_line ? last : tokens[i];
        if (token.kind == GJF_DOC_LITERAL && indent > 0 && indent < (size_t)java_gjf_doc_utf16_length(token.value)) {
            token.value = sv_tail(token.value, indent);
        }
        array_push(out, token);
    }
    if (new_line) push(out, GJF_DOC_FORCED_NEWLINE, SV_LIT(""));
    if (trailing_brace) push(out, GJF_DOC_LITERAL, SV_LIT("}"));
    else push(out, GJF_DOC_FORCED_NEWLINE, SV_LIT("\n"));
}

static void deindent_pre_code(JavaGjfDocLex *result) {
    JavaGjfDocTokens source = result->tokens, out = {0};
    size_t i = 0;
    while (i < source.len) {
        JavaGjfDocToken token = source.items[i++];
        array_push(&out, token);
        if (token.kind != GJF_DOC_PRE_OPEN_TAG) continue;
        size_t begin = i;
        while (i < source.len && source.items[i].kind == GJF_DOC_FORCED_NEWLINE) i++;
        if (i >= source.len) break;
        if (source.items[i].kind != GJF_DOC_LITERAL || !pre_code(source.items[i].value)) {
            while (begin <= i) array_push(&out, source.items[begin++]);
            i++;
            continue;
        }
        push(&out, GJF_DOC_LITERAL, java_trim(source.items[i++].value));
        begin = i;
        while (i < source.len && source.items[i].kind != GJF_DOC_PRE_CLOSE_TAG) i++;
        deindent_block(&out, source.items, begin, i);
    }
    array_free(&source);
    result->tokens = out;
}

bool java_gjf_doc_lex(JavaGjfDocLex *out, StrView raw) {
    *out = (JavaGjfDocLex){0};
    out->text = normalize_line_endings(raw);
    arena_init(&out->joined);
    StrView text = str_view(&out->text);
    if (!sv_starts_with(text, SV_LIT("/**")) || !sv_ends_with(text, SV_LIT("*/")) ||
        java_gjf_doc_utf16_length(text) <= 4) {
        java_gjf_doc_lex_free(out);
        return false;
    }
    Lexer lexer = {.text = sv_sub(text, 3, text.len - 5)};
    push(&out->tokens, GJF_DOC_BEGIN_JAVADOC, SV_LIT("/**"));
    bool valid = true;
    while (lexer.position < lexer.text.len) {
        JavaGjfDocKind kind = GJF_DOC_LITERAL;
        size_t end = consume_token(&lexer, &kind);
        if (end == SV_NPOS || end <= lexer.position) {
            valid = false;
            break;
        }
        push(&out->tokens, kind, sv_sub(lexer.text, lexer.position, end - lexer.position));
        lexer.position = end;
    }
    valid = valid && !lexer.stack.len;
    array_free(&lexer.stack);
    if (!valid) {
        java_gjf_doc_lex_free(out);
        return false;
    }
    push(&out->tokens, GJF_DOC_END_JAVADOC, SV_LIT("*/"));
    join_adjacent(out);
    infer_paragraphs(out);
    optionalize_after_links(&out->tokens);
    deindent_pre_code(out);
    return true;
}

void java_gjf_doc_lex_free(JavaGjfDocLex *result) {
    array_free(&result->tokens);
    arena_free(&result->joined);
    str_free(&result->text);
}
