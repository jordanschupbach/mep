#include "gfx/type1.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "gfx/rasterizer.h"

// StandardEncoding (Type 1 spec Appendix E / CFF standard strings 1-149
// in that same order): code -> name.
static const char *const kStandardNames[149] = {
    "space", "exclam", "quotedbl", "numbersign", "dollar", "percent", "ampersand", "quoteright", "parenleft",
    "parenright", "asterisk", "plus", "comma", "hyphen", "period", "slash", "zero", "one", "two", "three", "four",
    "five", "six", "seven", "eight", "nine", "colon", "semicolon", "less", "equal", "greater", "question", "at", "A",
    "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X",
    "Y", "Z", "bracketleft", "backslash", "bracketright", "asciicircum", "underscore", "quoteleft", "a", "b", "c",
    "d", "e", "f", "g", "h", "i", "j", "k", "l", "m", "n", "o", "p", "q", "r", "s", "t", "u", "v", "w", "x", "y", "z",
    "braceleft", "bar", "braceright", "asciitilde", "exclamdown", "cent", "sterling", "fraction", "yen", "florin",
    "section", "currency", "quotesingle", "quotedblleft", "guillemotleft", "guilsinglleft", "guilsinglright", "fi",
    "fl", "endash", "dagger", "daggerdbl", "periodcentered", "paragraph", "bullet", "quotesinglbase", "quotedblbase",
    "quotedblright", "guillemotright", "ellipsis", "perthousand", "questiondown", "grave", "acute", "circumflex",
    "tilde", "macron", "breve", "dotaccent", "dieresis", "ring", "cedilla", "hungarumlaut", "ogonek", "caron",
    "emdash", "AE", "ordfeminine", "Lslash", "Oslash", "OE", "ordmasculine", "ae", "dotlessi", "lslash", "oslash",
    "oe", "germandbls"};

// code -> index into kStandardNames + 1 (0 = unencoded); same table as
// gfx/cff.c's Standard Encoding code -> SID.
static const uint8_t kStandardCodeToIndex[256] = {
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,    // 0-15
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,    // 16-31
    1,   2,   3,   4,   5,   6,   7,   8,   9,   10,  11,  12,  13,  14,  15,  16,   // 32-47
    17,  18,  19,  20,  21,  22,  23,  24,  25,  26,  27,  28,  29,  30,  31,  32,   // 48-63
    33,  34,  35,  36,  37,  38,  39,  40,  41,  42,  43,  44,  45,  46,  47,  48,   // 64-79
    49,  50,  51,  52,  53,  54,  55,  56,  57,  58,  59,  60,  61,  62,  63,  64,   // 80-95
    65,  66,  67,  68,  69,  70,  71,  72,  73,  74,  75,  76,  77,  78,  79,  80,   // 96-111
    81,  82,  83,  84,  85,  86,  87,  88,  89,  90,  91,  92,  93,  94,  95,  0,    // 112-127
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,    // 128-143
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,    // 144-159
    0,   96,  97,  98,  99,  100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110,  // 160-175
    0,   111, 112, 113, 114, 0,   115, 116, 117, 118, 119, 120, 121, 122, 0,   123,  // 176-191
    0,   124, 125, 126, 127, 128, 129, 130, 131, 0,   132, 133, 0,   134, 135, 136,  // 192-207
    137, 0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,    // 208-223
    0,   138, 0,   139, 0,   0,   0,   0,   140, 141, 142, 143, 0,   0,   0,   0,    // 224-239
    0,   144, 0,   0,   0,   145, 0,   0,   146, 147, 148, 149, 0,   0,   0,   0,    // 240-255
};

// -- owned byte buffers ------------------------------------------------------

typedef struct Bytes {
    unsigned char *items;
    size_t len, cap;
} Bytes;

static T1Blob blob_take(Bytes *b) {
    T1Blob out = {b->items, b->len};
    if (!out.data) out.data = (unsigned char *)xmalloc(1);  // an empty blob still owns a buffer
    b->items = NULL;
    b->len = b->cap = 0;
    return out;
}

static void blob_free(T1Blob *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
}

void t1_font_info_init(T1FontInfo *info) {
    memset(info, 0, sizeof *info);
    info->font_matrix[0] = 0.001;
    info->font_matrix[3] = 0.001;
    for (int c = 0; c < 256; ++c) info->builtin_encoding[c] = -1;
}

void t1_font_info_free(T1FontInfo *info) {
    for (size_t i = 0; i < info->glyph_names.len; i++) free(info->glyph_names.items[i]);
    for (size_t i = 0; i < info->charstrings.len; i++) blob_free(&info->charstrings.items[i]);
    for (size_t i = 0; i < info->subrs.len; i++) blob_free(&info->subrs.items[i]);
    array_free(&info->glyph_names);
    array_free(&info->charstrings);
    array_free(&info->subrs);
    t1_font_info_init(info);
}

// -- eexec / charstring decryption (Type 1 spec chapter 7) ------------------

static void decrypt(const unsigned char *p, size_t len, uint16_t r, int skip, Bytes *out) {
    const uint16_t c1 = 52845, c2 = 22719;
    array_reserve(out, len);
    for (size_t i = 0; i < len; ++i) {
        const unsigned char c = p[i];
        const unsigned char plain = (unsigned char)(c ^ (r >> 8));
        r = (uint16_t)(((unsigned)c + r) * c1 + c2);  // (unsigned: the int product overflowed)
        if ((int)i >= skip) array_push(out, plain);
    }
}

static bool is_hex(unsigned char c) { return isxdigit(c) != 0; }
static int hex_val(unsigned char c) { return isdigit(c) ? c - '0' : (tolower(c) - 'a' + 10); }
static bool is_ws(unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\0'; }

// Byte-string find (std::string::find): `needle` at or after `from`, or SIZE_MAX.
static size_t find_bytes(const unsigned char *s, size_t n, size_t from, const char *needle) {
    const size_t m = strlen(needle);
    if (from > n || m > n - from) return SIZE_MAX;
    for (size_t i = from; i + m <= n; i++) {
        if (memcmp(s + i, needle, m) == 0) return i;
    }
    return SIZE_MAX;
}

// -- tiny PostScript-ish tokenizer over a byte range -----------------------

typedef struct Scanner {
    const unsigned char *s;
    size_t n;
    size_t pos;
} Scanner;

// A token: a view into the scanned bytes.
typedef struct Tok {
    const unsigned char *p;
    size_t len;
} Tok;

static bool tok_is(Tok t, const char *lit) { return t.len == strlen(lit) && memcmp(t.p, lit, t.len) == 0; }

static bool sc_end(const Scanner *sc) { return sc->pos >= sc->n; }

static void sc_skip_ws(Scanner *sc) {
    while (sc->pos < sc->n && is_ws(sc->s[sc->pos])) ++sc->pos;
}

// Next whitespace/delimiter-separated token ('/' and '[' ']' '{' '}' are their own delimiters, PostScript-style).
static Tok sc_token(Scanner *sc) {
    sc_skip_ws(sc);
    Tok t = {sc->s + (sc->pos < sc->n ? sc->pos : sc->n), 0};
    if (sc_end(sc)) return t;
    const size_t start = sc->pos;
    const unsigned char c = sc->s[sc->pos];
    if (c == '[' || c == ']' || c == '{' || c == '}') {
        ++sc->pos;
        t.len = 1;
        return t;
    }
    if (c == '/') ++sc->pos;
    while (sc->pos < sc->n) {
        const unsigned char d = sc->s[sc->pos];
        if (is_ws(d) || d == '/' || d == '[' || d == ']' || d == '{' || d == '}' || d == '(') break;
        ++sc->pos;
    }
    t.len = sc->pos - start;
    return t;
}

// The token as a NUL-terminated string, for strtol/strtod (tokens never
// hold a NUL: it counts as whitespace). Caller frees.
static char *tok_cstr(Tok t) {
    char *s = (char *)xmalloc(t.len + 1);
    memcpy(s, t.p, t.len);
    s[t.len] = '\0';
    return s;
}

static bool sc_int(Scanner *sc, int *out) {
    const Tok t = sc_token(sc);
    if (t.len == 0) return false;
    char *s = tok_cstr(t);
    char *end = NULL;
    const long v = strtol(s, &end, 10);
    const bool ok = end != s;
    free(s);
    if (!ok) return false;
    *out = (int)v;
    return true;
}

// Parses `/Encoding` out of the cleartext portion.
static void parse_encoding(const unsigned char *clear, size_t n, T1FontInfo *info, Tok *code_names) {
    const size_t at = find_bytes(clear, n, 0, "/Encoding");
    if (at == SIZE_MAX) return;
    Scanner sc = {clear, n, at};
    sc_token(&sc);  // "/Encoding"
    const Tok first = sc_token(&sc);
    if (tok_is(first, "StandardEncoding")) {
        info->encoding_standard = true;
        for (int c = 0; c < 256; ++c) {
            const char *nm = t1_standard_encoding_name(c);
            if (nm) {
                const Tok t = {(const unsigned char *)nm, strlen(nm)};
                code_names[c] = t;
            }
        }
        return;
    }
    // Custom: `256 array 0 1 255 {1 index exch /.notdef put} for` then
    // `dup <code> /<name> put` entries, ending at `readonly def`/`def`.
    int guard = 0;
    while (!sc_end(&sc) && guard++ < 100000) {
        const Tok t = sc_token(&sc);
        if (t.len == 0 || tok_is(t, "readonly") || tok_is(t, "def")) break;
        if (!tok_is(t, "dup")) continue;
        int code = 0;
        if (!sc_int(&sc, &code)) continue;
        const Tok name = sc_token(&sc);
        if (name.len < 2 || name.p[0] != '/') continue;
        const Tok put = sc_token(&sc);
        if (!tok_is(put, "put")) continue;
        if (code >= 0 && code < 256) {
            const Tok nm = {name.p + 1, name.len - 1};
            code_names[code] = nm;
        }
    }
}

static void parse_font_matrix(const unsigned char *clear, size_t n, T1FontInfo *info) {
    const size_t at = find_bytes(clear, n, 0, "/FontMatrix");
    if (at == SIZE_MAX) return;
    Scanner sc = {clear, n, at};
    sc_token(&sc);
    if (!tok_is(sc_token(&sc), "[")) return;
    double vals[6];
    for (int k = 0; k < 6; ++k) {
        const Tok t = sc_token(&sc);
        if (t.len == 0 || tok_is(t, "]")) return;
        char *s = tok_cstr(t);
        vals[k] = strtod(s, NULL);
        free(s);
    }
    for (int k = 0; k < 6; ++k) info->font_matrix[k] = vals[k];
}

// Reads one `<len> RD <len bytes>` binary blob (the token before the
// data being any name, "RD"/"-|" being the conventional ones) starting
// at the length integer; advances past the blob.
static bool read_blob(Scanner *sc, Tok *out) {
    int len = 0;
    if (!sc_int(sc, &len) || len < 0) return false;
    const Tok rd = sc_token(sc);
    if (rd.len == 0) return false;
    ++sc->pos;  // exactly one space separates the RD token from the binary data
    if (sc->pos + (size_t)len > sc->n) return false;
    out->p = sc->s + sc->pos;
    out->len = (size_t)len;
    sc->pos += (size_t)len;
    return true;
}

static T1Blob decrypt_cs(Tok raw, int len_iv) {
    Bytes b = {NULL, 0, 0};
    if (len_iv < 0) {  // lenIV -1: charstrings stored unencrypted
        array_reserve(&b, raw.len);
        if (raw.len) memcpy(b.items, raw.p, raw.len);
        b.len = raw.len;
    } else {
        decrypt(raw.p, raw.len, 4330, len_iv, &b);
    }
    return blob_take(&b);
}

static void parse_private(const unsigned char *priv, size_t n, T1FontInfo *info) {
    int len_iv = 4;
    size_t at = find_bytes(priv, n, 0, "/lenIV");
    if (at != SIZE_MAX) {
        Scanner sc = {priv, n, at};
        sc_token(&sc);
        sc_int(&sc, &len_iv);
    }

    at = find_bytes(priv, n, 0, "/Subrs");
    if (at != SIZE_MAX) {
        Scanner sc = {priv, n, at};
        sc_token(&sc);
        int count = 0;
        if (sc_int(&sc, &count) && count > 0 && count < 65536) {
            for (size_t k = 0; k < info->subrs.len; k++) blob_free(&info->subrs.items[k]);
            array_clear(&info->subrs);
            for (int i = 0; i < count; ++i) {
                Bytes empty = {NULL, 0, 0};
                array_push(&info->subrs, blob_take(&empty));
            }
            for (int i = 0; i < count; ++i) {
                const size_t dup = find_bytes(priv, n, sc.pos, "dup ");
                if (dup == SIZE_MAX) break;
                sc.pos = dup + 4;
                int idx = 0;
                Tok blob;
                if (!sc_int(&sc, &idx) || !read_blob(&sc, &blob)) break;
                if (idx >= 0 && idx < count) {
                    blob_free(&info->subrs.items[idx]);
                    info->subrs.items[idx] = decrypt_cs(blob, len_iv);
                }
            }
        }
    }

    const size_t cs_at = find_bytes(priv, n, 0, "/CharStrings");
    if (cs_at == SIZE_MAX) return;
    Scanner sc = {priv, n, cs_at};
    sc_token(&sc);
    const size_t begin = find_bytes(priv, n, sc.pos, "begin");
    if (begin == SIZE_MAX) return;
    sc.pos = begin + 5;
    int guard = 0;
    while (!sc_end(&sc) && guard++ < 70000) {
        sc_skip_ws(&sc);
        if (sc_end(&sc)) break;
        if (sc.n - sc.pos >= 3 && memcmp(priv + sc.pos, "end", 3) == 0) break;
        const Tok t = sc_token(&sc);
        if (t.len < 2 || t.p[0] != '/') continue;  // e.g. a stray "ND"/"|-" token between entries
        Tok blob;
        if (!read_blob(&sc, &blob)) break;
        const Tok nm = {t.p + 1, t.len - 1};
        array_push(&info->glyph_names, tok_cstr(nm));
        array_push(&info->charstrings, decrypt_cs(blob, len_iv));
    }
    info->num_glyphs = (int)info->charstrings.len;
}

// -- Type 1 charstring interpreter (Type 1 spec chapter 6) ------------------

// An outline under construction: contours whose segments sit back to
// back in `segs` (only the newest contour ever grows, so each one's
// segments are contiguous).
typedef struct OutlineContour {
    float start_x, start_y;
    size_t first, n;
} OutlineContour;

typedef struct Outline {
    struct {
        OutlineContour *items;
        size_t len, cap;
    } contours;
    struct {
        RasterSegment *items;
        size_t len, cap;
    } segs;
} Outline;

static void outline_free(Outline *o) {
    array_free(&o->contours);
    array_free(&o->segs);
}

typedef struct DoubleArray {
    double *items;
    size_t len, cap;
} DoubleArray;

typedef struct T1Interp {
    const T1FontInfo *info;
    DoubleArray stack;
    DoubleArray ps_stack;  // what `pop` retrieves after callothersubr
    double x, y;
    double sbx;
    double advance;
    bool open_contour;
    bool in_flex;
    DoubleArray flex_points;  // x, y pairs
    Outline outline;
    int depth;
    bool done;
    // seac request (composed by build_glyph_contours)
    bool has_seac;
    double seac_asb, seac_adx, seac_ady;
    int seac_bchar, seac_achar;
} T1Interp;

static void t1_move_to(T1Interp *t, double nx, double ny) {
    t->x = nx;
    t->y = ny;
    if (t->in_flex) {
        array_push(&t->flex_points, t->x);
        array_push(&t->flex_points, t->y);
        return;
    }
    const OutlineContour c = {(float)t->x, (float)t->y, t->outline.segs.len, 0};
    array_push(&t->outline.contours, c);
    t->open_contour = true;
}

// Appends to the newest contour. (HEAD indexed contours.back() even when
// a flex-time moveto had left none -- undefined; such a segment is dropped.)
static void add_segment(T1Interp *t, RasterSegment e) {
    if (t->outline.contours.len == 0) return;
    array_push(&t->outline.segs, e);
    array_last(&t->outline.contours).n++;
}

static void t1_line_to(T1Interp *t, double nx, double ny) {
    if (!t->open_contour) t1_move_to(t, t->x, t->y);
    t->x = nx;
    t->y = ny;
    RasterSegment e;
    memset(&e, 0, sizeof e);
    e.x = (float)t->x;
    e.y = (float)t->y;
    add_segment(t, e);
}

static void t1_curve_to(T1Interp *t, double c1x, double c1y, double c2x, double c2y, double ex, double ey) {
    if (!t->open_contour) t1_move_to(t, t->x, t->y);
    RasterSegment e;
    memset(&e, 0, sizeof e);
    e.is_curve = true;
    e.c1x = (float)c1x;
    e.c1y = (float)c1y;
    e.c2x = (float)c2x;
    e.c2y = (float)c2y;
    e.x = (float)ex;
    e.y = (float)ey;
    add_segment(t, e);
    t->x = ex;
    t->y = ey;
}

static void t1_rrcurve_to(T1Interp *t, double dx1, double dy1, double dx2, double dy2, double dx3, double dy3) {
    const double c1x = t->x + dx1, c1y = t->y + dy1;
    const double c2x = c1x + dx2, c2y = c1y + dy2;
    t1_curve_to(t, c1x, c1y, c2x, c2y, c2x + dx3, c2y + dy3);
}

static void t1_call_other_subr(T1Interp *t) {
    if (t->stack.len < 2) {
        array_clear(&t->stack);
        return;
    }
    const int othersubr = (int)array_pop(&t->stack);
    int n = (int)array_pop(&t->stack);
    if (n < 0 || (size_t)n > t->stack.len) n = (int)t->stack.len;
    const size_t nargs = (size_t)n;
    double *args = (double *)xmalloc(xmul(nargs + 1, sizeof(double)));
    if (nargs) memcpy(args, t->stack.items + t->stack.len - nargs, nargs * sizeof(double));
    t->stack.len -= nargs;
    array_clear(&t->ps_stack);
    switch (othersubr) {
        case 0: {  // flex end: args = flex depth, end x, end y; 7 collected points (reference + 6)
            t->in_flex = false;
            const size_t npts = t->flex_points.len / 2;
            if (npts >= 7) {
                const double *p = t->flex_points.items + (npts - 6) * 2;
                t1_curve_to(t, p[0], p[1], p[2], p[3], p[4], p[5]);
                t1_curve_to(t, p[6], p[7], p[8], p[9], p[10], p[11]);
            }
            array_clear(&t->flex_points);
            const double end_x = nargs >= 3 ? args[1] : t->x;
            const double end_y = nargs >= 3 ? args[2] : t->y;
            array_push(&t->ps_stack, end_y);  // popped second
            array_push(&t->ps_stack, end_x);  // popped first
            break;
        }
        case 1:  // flex start
            t->in_flex = true;
            array_clear(&t->flex_points);
            break;
        case 2:  // flex point marker: the preceding rmoveto already collected it
            break;
        case 3:  // hint replacement: `pop` yields the subr# for the following callsubr
            array_push(&t->ps_stack, nargs == 0 ? 3 : args[0]);
            break;
        default:  // unknown: hand the arguments back in order through `pop`
            for (size_t k = nargs; k-- > 0;) array_push(&t->ps_stack, args[k]);
            break;
    }
    free(args);
}

static double arg(const T1Interp *t, size_t k) { return k < t->stack.len ? t->stack.items[k] : 0.0; }

static void run_charstring(const T1Blob *cs, T1Interp *t) {
    if (t->depth > 15 || t->done) return;
    ++t->depth;
    const unsigned char *p = cs->data;
    const size_t len = cs->len;
    size_t i = 0;
    while (i < len && !t->done) {
        const unsigned char v = p[i++];
        if (v >= 32) {
            if (v <= 246) {
                array_push(&t->stack, (double)((int)v - 139));
            } else if (v <= 250) {
                if (i >= len) break;
                const double d = (double)(((int)v - 247) * 256 + p[i++] + 108);
                array_push(&t->stack, d);
            } else if (v <= 254) {
                if (i >= len) break;
                const double d = (double)(-((int)v - 251) * 256 - p[i++] - 108);
                array_push(&t->stack, d);
            } else {
                if (i + 4 > len) break;
                const int32_t n = (int32_t)(((uint32_t)p[i] << 24) | ((uint32_t)p[i + 1] << 16) | ((uint32_t)p[i + 2] << 8) | p[i + 3]);
                i += 4;
                array_push(&t->stack, (double)n);
            }
            continue;
        }
        switch (v) {
            case 13:  // hsbw: sbx wx
                t->sbx = arg(t, 0);
                t->advance = arg(t, 1);
                t->x = t->sbx;
                t->y = 0;
                array_clear(&t->stack);
                break;
            case 9:  // closepath
                t->open_contour = false;  // contours are implicitly closed by the rasterizer
                array_clear(&t->stack);
                break;
            case 1:  // hstem
            case 3:  // vstem
                array_clear(&t->stack);
                break;
            case 21:  // rmoveto
                t1_move_to(t, t->x + arg(t, 0), t->y + arg(t, 1));
                array_clear(&t->stack);
                break;
            case 22:  // hmoveto
                t1_move_to(t, t->x + arg(t, 0), t->y);
                array_clear(&t->stack);
                break;
            case 4:  // vmoveto
                t1_move_to(t, t->x, t->y + arg(t, 0));
                array_clear(&t->stack);
                break;
            case 5:  // rlineto
                t1_line_to(t, t->x + arg(t, 0), t->y + arg(t, 1));
                array_clear(&t->stack);
                break;
            case 6:  // hlineto
                t1_line_to(t, t->x + arg(t, 0), t->y);
                array_clear(&t->stack);
                break;
            case 7:  // vlineto
                t1_line_to(t, t->x, t->y + arg(t, 0));
                array_clear(&t->stack);
                break;
            case 8:  // rrcurveto
                t1_rrcurve_to(t, arg(t, 0), arg(t, 1), arg(t, 2), arg(t, 3), arg(t, 4), arg(t, 5));
                array_clear(&t->stack);
                break;
            case 30:  // vhcurveto: dy1 dx2 dy2 dx3
                t1_rrcurve_to(t, 0, arg(t, 0), arg(t, 1), arg(t, 2), arg(t, 3), 0);
                array_clear(&t->stack);
                break;
            case 31:  // hvcurveto: dx1 dx2 dy2 dy3
                t1_rrcurve_to(t, arg(t, 0), 0, arg(t, 1), arg(t, 2), 0, arg(t, 3));
                array_clear(&t->stack);
                break;
            case 10: {  // callsubr
                if (t->stack.len == 0) break;
                const int idx = (int)array_pop(&t->stack);
                if (idx >= 0 && (size_t)idx < t->info->subrs.len) run_charstring(&t->info->subrs.items[idx], t);
                break;
            }
            case 11:  // return
                --t->depth;
                return;
            case 14:  // endchar
                t->done = true;
                break;
            case 12: {
                if (i >= len) break;
                const unsigned char v2 = p[i++];
                switch (v2) {
                    case 0:  // dotsection
                    case 1:  // vstem3
                    case 2:  // hstem3
                        array_clear(&t->stack);
                        break;
                    case 6:  // seac: asb adx ady bchar achar
                        t->has_seac = true;
                        t->seac_asb = arg(t, 0);
                        t->seac_adx = arg(t, 1);
                        t->seac_ady = arg(t, 2);
                        t->seac_bchar = (int)arg(t, 3);
                        t->seac_achar = (int)arg(t, 4);
                        array_clear(&t->stack);
                        t->done = true;
                        break;
                    case 7:  // sbw: sbx sby wx wy
                        t->sbx = arg(t, 0);
                        t->x = arg(t, 0);
                        t->y = arg(t, 1);
                        t->advance = arg(t, 2);
                        array_clear(&t->stack);
                        break;
                    case 12:  // div
                        if (t->stack.len >= 2) {
                            const double b = array_pop(&t->stack);
                            const double a = array_pop(&t->stack);
                            array_push(&t->stack, b != 0 ? a / b : 0);
                        }
                        break;
                    case 16:  // callothersubr
                        t1_call_other_subr(t);
                        break;
                    case 17:  // pop
                        if (t->ps_stack.len != 0) {
                            const double d = array_pop(&t->ps_stack);
                            array_push(&t->stack, d);
                        } else {
                            array_push(&t->stack, 0.0);
                        }
                        break;
                    case 33:  // setcurrentpoint
                        t->x = arg(t, 0);
                        t->y = arg(t, 1);
                        array_clear(&t->stack);
                        break;
                    default:
                        array_clear(&t->stack);
                        break;
                }
                break;
            }
            default:
                array_clear(&t->stack);
                break;
        }
    }
    --t->depth;
}

static void build_glyph_contours(const T1FontInfo *info, int gid, Outline *out, double dx, double dy, double *advance, int depth) {
    if (depth > 4 || gid < 0 || gid >= info->num_glyphs) return;
    T1Interp t;
    memset(&t, 0, sizeof t);
    t.info = info;
    run_charstring(&info->charstrings.items[gid], &t);
    if (advance) *advance = t.advance;
    for (size_t k = 0; k < t.outline.contours.len; k++) {
        OutlineContour c = t.outline.contours.items[k];
        if (c.n == 0) continue;
        const size_t first = out->segs.len;
        for (size_t j = 0; j < c.n; j++) {
            RasterSegment e = t.outline.segs.items[c.first + j];
            if (dx != 0 || dy != 0) {
                e.x += (float)dx;
                e.y += (float)dy;
                e.c1x += (float)dx;
                e.c1y += (float)dy;
                e.c2x += (float)dx;
                e.c2y += (float)dy;
            }
            array_push(&out->segs, e);
        }
        if (dx != 0 || dy != 0) {
            c.start_x += (float)dx;
            c.start_y += (float)dy;
        }
        c.first = first;
        array_push(&out->contours, c);
    }
    const bool has_seac = t.has_seac;
    const double sbx = t.sbx, asb = t.seac_asb, adx = t.seac_adx, ady = t.seac_ady;
    const int bchar = t.seac_bchar, achar = t.seac_achar;
    array_free(&t.stack);
    array_free(&t.ps_stack);
    array_free(&t.flex_points);
    outline_free(&t.outline);
    if (has_seac) {
        const char *bname = t1_standard_encoding_name(bchar);
        const char *aname = t1_standard_encoding_name(achar);
        const int base = bname ? t1_gid_for_name(info, bname, strlen(bname)) : -1;
        const int accent = aname ? t1_gid_for_name(info, aname, strlen(aname)) : -1;
        if (base >= 0) build_glyph_contours(info, base, out, dx, dy, NULL, depth + 1);
        // The accent's sidebearing point lands at (sbx + adx, ady) relative
        // to the composite's origin; its own hsbw already moved it to asb.
        if (accent >= 0) build_glyph_contours(info, accent, out, dx + sbx + adx - asb, dy + ady, NULL, depth + 1);
    }
}

const char *t1_standard_encoding_name(int code) {
    if (code < 0 || code > 255) return NULL;
    const int idx = kStandardCodeToIndex[code];
    return idx == 0 ? NULL : kStandardNames[idx - 1];
}

int t1_gid_for_name(const T1FontInfo *info, const char *name, size_t len) {
    for (size_t i = 0; i < info->glyph_names.len; ++i) {
        const char *g = info->glyph_names.items[i];
        if (strlen(g) == len && memcmp(g, name, len) == 0) return (int)i;
    }
    return -1;
}

bool t1_init_font(T1FontInfo *info, const unsigned char *data, int data_size) {
    t1_font_info_free(info);
    if (!data || data_size < 16) return false;

    // PFB container: strip the 6-byte segment headers, concatenating segments.
    Bytes flat = {NULL, 0, 0};
    if (data[0] == 0x80) {
        size_t pos = 0;
        while (pos + 6 <= (size_t)data_size && data[pos] == 0x80) {
            const uint8_t type = data[pos + 1];
            if (type == 3) break;
            uint32_t seg_len = (uint32_t)data[pos + 2] | ((uint32_t)data[pos + 3] << 8) | ((uint32_t)data[pos + 4] << 16) |
                               ((uint32_t)data[pos + 5] << 24);
            pos += 6;
            if (pos + seg_len > (size_t)data_size) seg_len = (uint32_t)data_size - (uint32_t)pos;
            array_reserve(&flat, flat.len + seg_len);
            if (seg_len) memcpy(flat.items + flat.len, data + pos, seg_len);
            flat.len += seg_len;
            pos += seg_len;
        }
    } else {
        array_reserve(&flat, (size_t)data_size);
        memcpy(flat.items, data, (size_t)data_size);
        flat.len = (size_t)data_size;
    }

    bool ok = false;
    Bytes cipher = {NULL, 0, 0}, priv = {NULL, 0, 0};
    const size_t eexec = find_bytes(flat.items, flat.len, 0, "eexec");
    if (eexec == SIZE_MAX) goto done;
    // The cleartext portion is flat[0, eexec).
    size_t pos = eexec + 5;
    while (pos < flat.len && is_ws(flat.items[pos])) ++pos;
    if (pos >= flat.len) goto done;

    // Hex-encoded eexec section (PFA on disk) vs. raw binary (PFB, PDF).
    bool hex = pos + 4 <= flat.len;
    for (size_t k = 0; hex && k < 4; ++k) hex = is_hex(flat.items[pos + k]);
    if (hex) {
        int hi = -1;
        for (size_t k = pos; k < flat.len; ++k) {
            const unsigned char c = flat.items[k];
            if (is_ws(c)) continue;
            if (!is_hex(c)) break;
            if (hi < 0) {
                hi = hex_val(c);
            } else {
                array_push(&cipher, (unsigned char)((hi << 4) | hex_val(c)));
                hi = -1;
            }
        }
        decrypt(cipher.items, cipher.len, 55665, 4, &priv);
    } else {
        decrypt(flat.items + pos, flat.len - pos, 55665, 4, &priv);
    }

    parse_font_matrix(flat.items, eexec, info);
    Tok code_names[256];
    memset(code_names, 0, sizeof code_names);
    parse_encoding(flat.items, eexec, info, code_names);
    parse_private(priv.items, priv.len, info);
    if (info->num_glyphs == 0) goto done;
    for (int c = 0; c < 256; ++c) {
        if (code_names[c].len != 0) info->builtin_encoding[c] = t1_gid_for_name(info, (const char *)code_names[c].p, code_names[c].len);
    }
    ok = true;
done:
    array_free(&flat);
    array_free(&cipher);
    array_free(&priv);
    return ok;
}

double t1_get_glyph_advance(const T1FontInfo *info, int gid) {
    if (gid < 0 || gid >= info->num_glyphs) return 0;
    Outline scratch;
    memset(&scratch, 0, sizeof scratch);
    double advance = 0;
    build_glyph_contours(info, gid, &scratch, 0, 0, &advance, 0);
    outline_free(&scratch);
    return advance;
}

unsigned char *t1_get_glyph_bitmap_matrix(const T1FontInfo *info, float a, float b, float c, float d, int gid, int *width,
                                          int *height, int *xoff, int *yoff, float dx, float dy) {
    *width = *height = *xoff = *yoff = 0;
    if (gid < 0 || gid >= info->num_glyphs) return NULL;
    Outline o;
    memset(&o, 0, sizeof o);
    build_glyph_contours(info, gid, &o, 0, 0, NULL, 0);
    RasterContour *cs = (RasterContour *)xmalloc(xmul(o.contours.len + 1, sizeof *cs));
    for (size_t k = 0; k < o.contours.len; k++) {
        const OutlineContour *oc = &o.contours.items[k];
        const RasterContour rc = {oc->start_x, oc->start_y, o.segs.items + oc->first, oc->n};
        cs[k] = rc;
    }
    unsigned char *out = raster_outline(cs, o.contours.len, a, b, c, d, width, height, xoff, yoff, dx, dy);
    free(cs);
    outline_free(&o);
    return out;
}

unsigned char *t1_get_glyph_bitmap(const T1FontInfo *info, float scale_x, float scale_y, int gid, int *width, int *height,
                                   int *xoff, int *yoff) {
    return t1_get_glyph_bitmap_matrix(info, scale_x, 0, 0, -scale_y, gid, width, height, xoff, yoff, 0.0f, 0.0f);
}

void t1_free_bitmap(unsigned char *bitmap) { free(bitmap); }
