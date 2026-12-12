// The PDF file mep-tex writes when \pdfoutput>0: a page for each shipped
// box (text, rules, literals, colour stacks, forms, annotations, links,
// destinations), Type 1 fonts found through the map file (pdftex.map) and
// embedded as subsets, outlines, and the objects pdfTeX's primitives made
// (tex_pdf.c). The whole file is built in memory and written when the
// job ends. Written from the pdfTeX manual and the PDF reference.

#include <ctype.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/str.h"
#include "deflate.h"
#include "gfx/type1.h"
#include "jpeg_codec.h"
#include "pdf_crypt.h"
#include "pdf_document.h"
#include "pdf_filters.h"
#include "pdf_object.h"
#include "pdf_xref.h"
#include "png_codec.h"
#include "tex/tex_resolver.h"
#include "tex/tex_time.h"
#include "tex/gen/tex_gen.h"
#include "tex/tex_accessors.h"

// Scaled points per big point (72.27/72 * 65536).
#define kSpPerBp 65781.76

// An int32_t map key, as base/map.h keys them (sign-extended).
static uint64_t ikey(int32_t k) { return (uint64_t)(int64_t)k; }

// A length in sp as PDF units (big points), to 1/1000 bp.
static int64_t milli(double sp) { return (int64_t)llround(sp / kSpPerBp * 1000.0); }

// Appends a number of 1/1000 units: as few decimals as it needs.
static void num_append(Str *s, int64_t ml) {
    if (ml < 0) {
        str_push(s, '-');
        ml = -ml;
    }
    str_appendf(s, "%" PRId64, ml / 1000);
    int64_t frac = ml % 1000;
    if (frac != 0) {
        char buf[8];
        snprintf(buf, sizeof buf, ".%03d", (int)frac);
        size_t n = strlen(buf);
        while (buf[n - 1] == '0') n--;
        str_append_n(s, buf, n);
    }
}

static void numd_append(Str *s, double v) { num_append(s, (int64_t)llround(v * 1000.0)); }

// A length in sp, appended in big points.
static void len_append(Str *s, double sp) { num_append(s, milli(sp)); }

// The whole file at `path`; empty if it cannot be read.
static Str read_file(StrView path) {
    Str p = str_from(path);
    Str out = STR_INIT;
    FILE *f = fopen(str_cstr(&p), "rb");
    str_free(&p);
    if (!f) return out;
    char chunk[65536];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) str_append_n(&out, chunk, n);
    fclose(f);
    return out;
}

static StrView sv_str(const Str *s) { return sv_make(s->ptr ? s->ptr : "", s->len); }

static unsigned char byte_at(StrView d, size_t i) { return (unsigned char)d.ptr[i]; }

// --- Sorted sets (what std::set kept) ---------------------------------------------------------

// A set of strings in std::set<std::string> order (bytewise), as a sorted StrList.
static size_t nameset_lower(const StrList *s, StrView k) {
    size_t lo = 0, hi = s->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (sv_cmp(sv_str(&s->items[mid]), k) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static bool nameset_has(const StrList *s, StrView k) {
    const size_t i = nameset_lower(s, k);
    return i < s->len && sv_eq(sv_str(&s->items[i]), k);
}

static bool nameset_insert(StrList *s, StrView k) {
    const size_t i = nameset_lower(s, k);
    if (i < s->len && sv_eq(sv_str(&s->items[i]), k)) return false;
    strlist_push(s, k);
    const Str added = s->items[s->len - 1];
    memmove(s->items + i + 1, s->items + i, (s->len - 1 - i) * sizeof *s->items);
    s->items[i] = added;
    return true;
}

// A set of int32_t in ascending order.
static size_t intset_lower(const TexInt32Array *s, int32_t k) {
    size_t lo = 0, hi = s->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (s->items[mid] < k) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static bool intset_insert(TexInt32Array *s, int32_t k) {
    const size_t i = intset_lower(s, k);
    if (i < s->len && s->items[i] == k) return false;
    array_insert(s, i, k);
    return true;
}

static int cmp_i64(const void *a, const void *b) {
    const int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

// An IntMap's keys (int32_t, sign-extended), ascending as signed numbers: std::map's order.
static int64_t *intmap_signed_keys(const IntMap *m) {
    const size_t n = intmap_len(m);
    int64_t *keys = xmalloc((n > 0 ? n : 1) * sizeof *keys);
    for (size_t i = 0; i < n; i++) keys[i] = (int64_t)intmap_key_at(m, i);
    qsort(keys, n, sizeof *keys, cmp_i64);
    return keys;
}

// --- Type 1 font files --------------------------------------------------------------------

// A Type 1 font split the way /FontFile wants it: the cleartext part and
// the (still encrypted) binary part.
typedef struct Type1Parts {
    Str clear, binary;
} Type1Parts;

static bool split_type1(StrView data, Type1Parts *parts) {
    if (data.len > 0 && byte_at(data, 0) == 0x80) {
        // PFB: segments of ASCII (1) and binary (2) data, then 3 = end
        size_t i = 0;
        bool seen_binary = false;
        while (i + 6 <= data.len && byte_at(data, i) == 0x80) {
            const int type = byte_at(data, i + 1);
            if (type == 3) break;
            const uint32_t len = (uint32_t)byte_at(data, i + 2) | (uint32_t)byte_at(data, i + 3) << 8 |
                                 (uint32_t)byte_at(data, i + 4) << 16 | (uint32_t)byte_at(data, i + 5) << 24;
            i += 6;
            if (i + len > data.len) return false;
            if (type == 1 && !seen_binary) {
                str_append_n(&parts->clear, data.ptr + i, len);
            } else if (type == 2) {
                str_append_n(&parts->binary, data.ptr + i, len);
                seen_binary = true;
            }
            i += len;
        }
        return parts->clear.len > 0 && parts->binary.len > 0;
    }
    // PFA: cleartext up to `eexec`, then hex
    const size_t e = sv_find(data, SV_LIT("eexec"), 0);
    if (e == SV_NPOS) return false;
    size_t i = e + 5;
    while (i < data.len && (data.ptr[i] == '\r' || data.ptr[i] == '\n' || data.ptr[i] == ' ' || data.ptr[i] == '\t')) i++;
    str_set(&parts->clear, sv_make(data.ptr, i));
    int nib = -1;
    int zeros = 0;
    for (; i < data.len; i++) {
        const char ch = data.ptr[i];
        int v;
        if (ch >= '0' && ch <= '9') v = ch - '0';
        else if (ch >= 'a' && ch <= 'f') v = ch - 'a' + 10;
        else if (ch >= 'A' && ch <= 'F') v = ch - 'A' + 10;
        else if (ch == 'c') break;  // cleartomark
        else continue;
        zeros = v == 0 ? zeros + 1 : 0;
        if (zeros > 64) break;  // the trailer's zeros
        if (nib < 0) {
            nib = v;
        } else {
            str_push(&parts->binary, (char)(nib * 16 + v));
            nib = -1;
        }
    }
    return parts->binary.len > 0;
}

static Str eexec(StrView in, bool encrypt) {
    uint16_t r = 55665;
    Str out = STR_INIT;
    str_reserve(&out, in.len);
    for (size_t k = 0; k < in.len; k++) {
        const uint8_t pc = (uint8_t)in.ptr[k];
        uint8_t p;
        if (encrypt) {
            p = (uint8_t)(pc ^ (r >> 8));
            r = (uint16_t)((p + r) * 52845u + 22719u);
        } else {
            p = (uint8_t)(pc ^ (r >> 8));
            r = (uint16_t)((pc + r) * 52845u + 22719u);
        }
        str_push(&out, (char)p);
    }
    return out;
}

// What charstring `cs` uses: the glyphs seac (accented character)
// composes it from, and the Subrs it calls (directly, or through
// OtherSubr 3, hint replacement, which hands its argument to callsubr).
static void scan_charstring(StrView cs, StrList *names, TexInt32Array *subrs) {
    TexInt32Array stack = ARRAY_INIT;
    for (size_t i = 0; i < cs.len;) {
        const int v = byte_at(cs, i);
        if (v >= 32) {
            int32_t n;
            if (v <= 246) {
                n = v - 139;
                i += 1;
            } else if (v <= 250) {
                if (i + 1 >= cs.len) break;
                n = (v - 247) * 256 + byte_at(cs, i + 1) + 108;
                i += 2;
            } else if (v <= 254) {
                if (i + 1 >= cs.len) break;
                n = -(v - 251) * 256 - byte_at(cs, i + 1) - 108;
                i += 2;
            } else {
                if (i + 4 >= cs.len) break;
                n = (int32_t)((uint32_t)byte_at(cs, i + 1) << 24 | (uint32_t)byte_at(cs, i + 2) << 16 |
                              (uint32_t)byte_at(cs, i + 3) << 8 | (uint32_t)byte_at(cs, i + 4));
                i += 5;
            }
            array_push(&stack, n);
        } else if (v == 12) {
            const int op = i + 1 < cs.len ? byte_at(cs, i + 1) : -1;
            if (op == 6 && stack.len >= 2) {  // seac
                for (size_t k = stack.len - 2; k < stack.len; k++) {
                    const char *nm = t1_standard_encoding_name(stack.items[k]);
                    if (nm) nameset_insert(names, sv_from_cstr(nm));
                }
            } else if (op == 16 && stack.len >= 3 && stack.items[stack.len - 1] == 3) {  // callothersubr 3
                intset_insert(subrs, stack.items[stack.len - 3]);
            }
            if (op != 17) array_clear(&stack);  // pop leaves a value for callsubr
            i += 2;
        } else if (v == 10) {  // callsubr
            if (stack.len > 0) intset_insert(subrs, stack.items[stack.len - 1]);
            array_clear(&stack);
            i += 1;
        } else {
            array_clear(&stack);
            i += 1;
        }
    }
    array_free(&stack);
}

static Str charstring_crypt(StrView in, bool encrypt) {
    uint16_t r = 4330;
    Str out = STR_INIT;
    str_reserve(&out, in.len);
    for (size_t k = 0; k < in.len; k++) {
        const uint8_t c = (uint8_t)in.ptr[k];
        const uint8_t p = (uint8_t)(c ^ (r >> 8));
        r = (uint16_t)((unsigned)((encrypt ? p : c) + r) * 52845u + 22719u);
        str_push(&out, (char)p);
    }
    return out;
}

// The private part being subset: the text and a position in it.
typedef struct PrivScan {
    StrView plain;
    size_t i;
} PrivScan;

static void priv_skip_space(PrivScan *ps) {
    while (ps->i < ps->plain.len && (ps->plain.ptr[ps->i] == ' ' || ps->plain.ptr[ps->i] == '\n' ||
                                     ps->plain.ptr[ps->i] == '\r' || ps->plain.ptr[ps->i] == '\t'))
        ps->i++;
}

static size_t priv_number(PrivScan *ps) {
    size_t n = 0;
    while (ps->i < ps->plain.len && ps->plain.ptr[ps->i] >= '0' && ps->plain.ptr[ps->i] <= '9')
        n = n * 10 + (size_t)(ps->plain.ptr[ps->i++] - '0');
    return n;
}

// an entry's binary data: `len RD <bytes>`, leaving i after the bytes
typedef struct PrivBin {
    size_t len_at, rd_at, data_at, len;
} PrivBin;

static PrivBin priv_binary(PrivScan *ps) {
    PrivBin b = {0, 0, 0, 0};
    priv_skip_space(ps);
    b.len_at = ps->i;
    b.len = priv_number(ps);
    priv_skip_space(ps);
    b.rd_at = ps->i;
    while (ps->i < ps->plain.len && ps->plain.ptr[ps->i] != ' ') ps->i++;  // RD or -|
    b.data_at = ps->i + 1;
    ps->i = b.data_at + b.len;
    return b;
}

static void priv_to_eol(PrivScan *ps) {
    while (ps->i < ps->plain.len && ps->plain.ptr[ps->i] != '\n' && ps->plain.ptr[ps->i] != '\r') ps->i++;
}

// `plain` from `pos` on (std::string::substr: empty past the end).
static StrView tail_of(StrView plain, size_t pos) { return sv_tail(plain, pos); }

// The font's private part with only the CharStrings named in `keep` and
// the Subrs numbered in `subrs` (the others become a bare `return`, so
// the numbering holds).
static Str subset_type1_private(StrView plain, const StrList *keep, const TexInt32Array *subrs, int len_iv) {
    PrivScan ps = {plain, 0};
    Str out = STR_INIT;
    // Subrs: `dup <n> <len> RD <bytes> NP`, count times
    const size_t sb = sv_find(plain, SV_LIT("/Subrs"), 0);
    size_t copied = 0;
    if (sb != SV_NPOS) {
        ps.i = sb + 6;
        priv_skip_space(&ps);
        const size_t count = priv_number(&ps);
        const size_t arr = sv_find(plain, SV_LIT("array"), ps.i);
        if (arr != SV_NPOS) {
            ps.i = arr + 5;
            str_append_n(&out, plain.ptr, ps.i);
            Str ret = STR_INIT;
            for (int k = 0; k < (len_iv > 0 ? len_iv : 0); k++) str_push(&ret, '\0');
            str_push(&ret, '\x0b');
            if (len_iv >= 0) {
                Str enc = charstring_crypt(sv_str(&ret), true);
                str_free(&ret);
                ret = enc;
            }
            for (size_t k = 0; k < count; k++) {
                const size_t entry = ps.i;
                priv_skip_space(&ps);
                if (!sv_eq(sv_sub(plain, ps.i, 3), SV_LIT("dup"))) {
                    ps.i = entry;
                    break;
                }
                ps.i += 3;
                priv_skip_space(&ps);
                const size_t n = priv_number(&ps);
                const PrivBin b = priv_binary(&ps);
                if (ps.i > plain.len) {
                    str_free(&ret);
                    str_set(&out, plain);
                    return out;
                }
                const size_t after = ps.i;
                priv_to_eol(&ps);
                const size_t lo = intset_lower(subrs, (int32_t)n);
                const bool listed = lo < subrs->len && subrs->items[lo] == (int32_t)n;
                if (n < 4 || listed) {
                    str_append_n(&out, plain.ptr + entry, ps.i - entry);
                } else {
                    str_append_n(&out, plain.ptr + entry, b.len_at - entry);
                    str_appendf(&out, "%zu ", ret.len);
                    str_append(&out, sv_sub(plain, b.rd_at, b.data_at - 1 - b.rd_at));
                    str_push(&out, ' ');
                    str_append(&out, sv_str(&ret));
                    str_append_n(&out, plain.ptr + after, ps.i - after);
                }
            }
            str_free(&ret);
            copied = ps.i;
        }
    }
    // CharStrings: `/<name> <len> RD <bytes> ND` until `end`
    const size_t cs = sv_find(plain, SV_LIT("/CharStrings"), copied);
    if (cs == SV_NPOS) {
        str_append(&out, tail_of(plain, copied));
        return out;
    }
    str_append(&out, sv_sub(plain, copied, cs - copied));
    ps.i = cs + 12;
    priv_skip_space(&ps);
    const size_t count_at = ps.i;
    priv_number(&ps);
    const size_t count_end = ps.i;
    const size_t begin = sv_find(plain, SV_LIT("begin"), ps.i);
    if (begin == SV_NPOS || count_end == count_at) {
        str_append(&out, tail_of(plain, cs));
        return out;
    }
    ps.i = begin + 5;
    const size_t entries_from = ps.i;
    Str kept = STR_INIT;
    int n = 0;
    for (;;) {
        const size_t entry = ps.i;
        priv_skip_space(&ps);
        if (ps.i >= plain.len || plain.ptr[ps.i] != '/') {
            // `end`: the rest of the font follows unchanged
            str_append(&out, sv_sub(plain, cs, count_at - cs));
            str_appendf(&out, "%d", n);
            str_append(&out, sv_sub(plain, count_end, entries_from - count_end));
            str_append(&out, sv_str(&kept));
            str_append(&out, tail_of(plain, entry));
            str_free(&kept);
            return out;
        }
        size_t j = ps.i + 1;
        while (j < plain.len && !strchr(" \t\r\n/[]{}()<>%", plain.ptr[j])) j++;
        const StrView name = sv_sub(plain, ps.i + 1, j - ps.i - 1);
        ps.i = j;
        priv_binary(&ps);
        if (ps.i > plain.len) {
            str_free(&kept);
            str_set(&out, plain);
            return out;
        }
        priv_to_eol(&ps);
        if (nameset_has(keep, name)) {
            str_append_n(&kept, plain.ptr + entry, ps.i - entry);
            n++;
        }
    }
}

// An encoding file's /Differences-style vector: 256 names (".notdef" where
// none is given), or none at all.
static void read_encoding(StrView text, StrList *names) {
    size_t i = sv_find_char(text, '[', 0);
    if (i == SV_NPOS) return;
    for (i++; i < text.len && names->len < 256;) {
        const char ch = text.ptr[i];
        if (ch == '%') {
            while (i < text.len && text.ptr[i] != '\n') i++;
        } else if (ch == ']') {
            break;
        } else if (ch == '/') {
            size_t j = i + 1;
            while (j < text.len && !strchr(" \t\r\n/[]{}()<>%", text.ptr[j])) j++;
            strlist_push(names, sv_sub(text, i + 1, j - i - 1));
            i = j;
        } else {
            i++;
        }
    }
    while (names->len < 256) strlist_push(names, SV_LIT(".notdef"));
}

static Str find_cleartext(StrView clear, const char *key) {
    Str v = STR_INIT;
    const size_t k = sv_find(clear, sv_from_cstr(key), 0);
    if (k == SV_NPOS) return v;
    const size_t i = k + strlen(key);
    const size_t e = sv_find(clear, SV_LIT("def"), i);
    if (e == SV_NPOS) return v;
    str_set(&v, sv_sub(clear, i, e - i));
    for (size_t c = 0; c < v.len; c++) {
        if (v.ptr[c] == '{' || v.ptr[c] == '}' || v.ptr[c] == '[' || v.ptr[c] == ']') v.ptr[c] = ' ';
    }
    const size_t ro = sv_find(sv_str(&v), SV_LIT("readonly"), 0);
    if (ro != SV_NPOS) str_truncate(&v, ro);
    return v;
}

// --- Content streams ----------------------------------------------------------------------------

// The state of one content stream being made: a page, or a form.
struct TexPdfContent {
    Str s;
    int32_t page_h;          // its height in sp: y = page_h - v
    bool in_text;            // inside BT ... ET
    bool in_array;           // inside [ ... ]TJ
    int32_t font;            // the TeX font Tf selected (-1: none)
    int32_t pdf_font;        // its TexPdfFont (-1: none)
    double size_sp;          // its size
    double extend, slant;
    bool skewed;             // the text matrix set last was not a translation (Td would keep it)
    int64_t line_x, line_y;  // the text line's origin, in milli-bp
    double px;               // where the PDF's text position is now, in sp along the line
    int32_t line_v;          // the line's baseline (TeX's v)
    TexInt32Array fonts;     // TexPdfFont indices used (a sorted set)
    TexInt32Array xforms, ximages;  // (sorted sets)
    TexInt32Array annots;
    Str page_put;            // entries \special{pdf:put @thispage <<...>>} adds to the page
    // links begun by \pdfstartlink and not yet ended: a form's own, or
    // the pages' (where a link goes on from one page to the next)
    TexPdfLinkArray own_links;
    TexPdfLinkArray *links;
    int32_t level;           // nesting of the box being shipped
};

static void content_init(TexPdfContent *pc) {
    memset(pc, 0, sizeof *pc);
    pc->font = -1;
    pc->pdf_font = -1;
    pc->extend = 1;
    pc->links = &pc->own_links;
}

static void link_free(TexPdfLink *l) {
    str_free(&l->head);
    str_free(&l->tail);
}

static void content_free(TexPdfContent *pc) {
    str_free(&pc->s);
    array_free(&pc->fonts);
    array_free(&pc->xforms);
    array_free(&pc->ximages);
    array_free(&pc->annots);
    str_free(&pc->page_put);
    for (size_t k = 0; k < pc->own_links.len; k++) link_free(&pc->own_links.items[k]);
    array_free(&pc->own_links);
}

static void end_array(TexPdfContent *pc) {
    if (pc->in_array) {
        str_append_cstr(&pc->s, ")]TJ\n");
        pc->in_array = false;
    }
}

static void end_text(TexPdfContent *pc) {
    end_array(pc);
    if (pc->in_text) {
        str_append_cstr(&pc->s, "ET\n");
        pc->in_text = false;
    }
    pc->font = -1;
}

int32_t tex_pdf_font_index(TexEngine *E, int32_t fnt) {
    fnt = tex_pdf_font_root(E, fnt);  // a copy is its font (scaled across, if expanded)
    Str tfm = tex_pool_to_string(E, TEX_AT(E, font_name, fnt));
    const int32_t *found = strmap_get(&E->pdf_.font_by_tfm, sv_str(&tfm));
    if (found) {
        const int32_t k = *found;
        str_free(&tfm);
        return k;
    }
    TexPdfFont pf;
    memset(&pf, 0, sizeof pf);
    pf.obj = tex_pdf_new_obj(E, TEX_PDF_OBJ_FONT);
    pf.res = (int32_t)E->pdf_.fonts.len + 1;
    pf.tex_font = fnt;
    pf.tfm = str_from(sv_str(&tfm));
    array_push(&E->pdf_.fonts, pf);
    const int32_t k = (int32_t)E->pdf_.fonts.len - 1;
    *(int32_t *)strmap_put(&E->pdf_.font_by_tfm, sv_str(&tfm), NULL) = k;
    str_free(&tfm);
    return k;
}

Str tex_pool_to_string(TexEngine *E, int32_t s) {
    Str out = STR_INIT;
    if (s < 0 || s >= E->str_ptr) return out;
    for (int32_t k = TEX_AT(E, str_start, s); k < TEX_AT(E, str_start, s + 1); k++)
        str_push(&out, (char)TEX_AT(E, str_pool, k));
    return out;
}

double tex_pdf_char_width(TexEngine *E, int32_t pf, int32_t pc) {
    // the /Widths entry for c, in 1/1000 em, rounded as it is written
    const int32_t fnt = E->pdf_.fonts.items[pf].tex_font;
    if (pc < TEX_AT(E, font_bc, fnt) || pc > TEX_AT(E, font_ec, fnt)) return 0;
    const TexFourQuarters ci = char_info(fnt, pc);
    if (ci.b0 == 0) return 0;
    const double w = (double)char_width(fnt, ci) * 1000.0 / TEX_AT(E, font_size, fnt);
    return (double)llround(w * 10.0) / 10.0;  // to 0.1, as pdfTeX writes them
}

void tex_pdf_out_char(TexEngine *E, TexPdfContent *pc, int32_t fnt, int32_t ch, int32_t h, int32_t v) {
    h += tex_font_letterspace(E, fnt) / 2;  // a letterspaced glyph sits in the middle of its widened box
    if (fnt != pc->font) {
        const int32_t vf = tex_pdf_vf(E, fnt);
        if (vf >= 0) {
            tex_pdf_out_vf_char(E, pc, vf, fnt, ch, h, v);
            return;
        }
        const int32_t pf = tex_pdf_font_index(E, fnt);
        const TexPdfMapEntry *m = tex_pdf_map_entry(E, sv_str(&E->pdf_.fonts.items[pf].tfm));
        const double ext = (m ? m->extend : 1) * (1000 + tex_font_expansion_of(E, fnt)) / 1000.0, sl = m ? m->slant : 0;
        const bool same = pc->in_text && pc->font >= 0 && pf == pc->pdf_font && ext == pc->extend && sl == pc->slant &&
                          TEX_AT(E, font_size, fnt) == TEX_AT(E, font_size, pc->font);
        if (same) {
            pc->font = fnt;  // a copy drawn just as its font is: nothing to change in the PDF
        } else {
            end_array(pc);
            if (!pc->in_text || ext != pc->extend || sl != pc->slant) {
                // a fresh text matrix: the next character positions itself with Tm
                if (!pc->in_text) {
                    str_append_cstr(&pc->s, "BT\n");
                    pc->line_x = pc->line_y = 0;  // BT starts from the identity matrix
                    pc->skewed = false;
                }
                pc->in_text = true;
                pc->extend = ext;
                pc->slant = sl;
                pc->line_v = v + 1;  // force positioning
            }
            pc->font = fnt;
            pc->pdf_font = pf;
            // the size in bp to 4 decimals, as pdfTeX writes it; positions
            // within the line are reckoned in the PDF's units, from that size
            const int64_t size4 = (int64_t)llround(TEX_AT(E, font_size, fnt) / kSpPerBp * 10000.0);
            pc->size_sp = (double)size4 / 10000.0 * kSpPerBp;
            intset_insert(&pc->fonts, pf);
            str_appendf(&pc->s, "/F%" PRId32 " %" PRId64, E->pdf_.fonts.items[pf].res, size4 / 10000);
            if (size4 % 10000 != 0) {
                char buf[8];
                snprintf(buf, sizeof buf, ".%04d", (int)(size4 % 10000));
                size_t n = strlen(buf);
                while (buf[n - 1] == '0') n--;
                str_append_n(&pc->s, buf, n);
            }
            str_append_cstr(&pc->s, " Tf\n");
        }
    }
    if (!pc->in_text) {
        str_append_cstr(&pc->s, "BT\n");
        pc->line_x = pc->line_y = 0;
        pc->skewed = false;
        pc->in_text = true;
        pc->line_v = v + 1;
    }
    const double unit = pc->size_sp * pc->extend / 1000.0;  // sp per 1/1000 text unit
    const double delta = h - pc->px;
    if (v != pc->line_v || fabs(delta) > 100.0 * pc->size_sp) {
        end_array(pc);
        const int64_t x = milli(h), y = milli(pc->page_h - v);
        if (pc->extend != 1 || pc->slant != 0 || pc->skewed) {
            numd_append(&pc->s, pc->extend);
            str_append_cstr(&pc->s, " 0 ");
            numd_append(&pc->s, pc->slant);
            str_append_cstr(&pc->s, " 1 ");
            num_append(&pc->s, x);
            str_push(&pc->s, ' ');
            num_append(&pc->s, y);
            str_append_cstr(&pc->s, " Tm\n");
            pc->skewed = pc->extend != 1 || pc->slant != 0;
        } else {
            num_append(&pc->s, x - pc->line_x);
            str_push(&pc->s, ' ');
            num_append(&pc->s, y - pc->line_y);
            str_append_cstr(&pc->s, " Td\n");
        }
        pc->line_x = x;
        pc->line_y = y;
        pc->line_v = v;
        pc->px = (double)x / 1000.0 * kSpPerBp;
    }
    if (!pc->in_array) {
        str_append_cstr(&pc->s, "[(");
        pc->in_array = true;
    }
    const double d = h - pc->px;
    if (fabs(d) >= unit * 0.5) {
        const int64_t k = (int64_t)llround(-d / unit);
        str_appendf(&pc->s, ")%" PRId64 "(", k);
        pc->px -= (double)k * unit;
    }
    const unsigned char b = (unsigned char)ch;
    if (b == '(' || b == ')' || b == '\\') {
        str_push(&pc->s, '\\');
        str_push(&pc->s, (char)b);
    } else if (b < 32 || b >= 127) {
        char buf[8];
        snprintf(buf, sizeof buf, "\\%03o", b);
        str_append_cstr(&pc->s, buf);
    } else {
        str_push(&pc->s, (char)b);
    }
    E->pdf_.fonts.items[pc->pdf_font].used[b] = true;
    pc->px += tex_pdf_char_width(E, pc->pdf_font, ch) * unit;
}

// --- Virtual fonts --------------------------------------------------------------------------------
//
// A font with a .vf file is virtual, as in pdfTeX (the VF is looked for
// before the map file): each character is drawn by its packet, a little
// DVI program setting characters of the VF's local fonts, rules and
// specials. The character's width is still its TFM's.

static uint32_t vf_unsigned(StrView d, size_t *i, int n) {
    uint32_t v = 0;
    for (int k = 0; k < n && *i < d.len; k++) v = (v << 8) | byte_at(d, (*i)++);
    return v;
}

static int32_t vf_signed(StrView d, size_t *i, int n) {
    const uint32_t v = vf_unsigned(d, i, n);
    if (n < 4 && (v & (1u << (8 * n - 1)))) return (int32_t)v - (1 << (8 * n));
    return (int32_t)v;
}

// a fix_word times a size, rounded as TeX scales TFM dimensions (§571-572)
static int32_t vf_scaled(int32_t fw, int32_t size) {
    int32_t z = size, alpha = 16;
    while (z >= 0x800000) {
        z /= 2;
        alpha += alpha;
    }
    const int32_t beta = 256 / alpha;
    alpha *= z;
    const uint32_t u = (uint32_t)fw;
    const int32_t a = (int32_t)(u >> 24), b = (int32_t)((u >> 16) & 255), c = (int32_t)((u >> 8) & 255),
                  d = (int32_t)(u & 255);
    const int32_t sw = (((d * z) / 256 + c * z) / 256 + b * z) / beta;
    return a == 0 ? sw : a == 255 ? sw - alpha : 0;
}

int32_t tex_pdf_vf_local_font(TexEngine *E, StrView name, int32_t size) {
    for (int32_t lfont = tc_font_base + 1; lfont <= E->font_ptr; lfont++) {
        if (TEX_AT(E, font_size, lfont) != size) continue;
        Str nm = tex_pool_to_string(E, TEX_AT(E, font_name, lfont));
        const bool eq = sv_eq(sv_str(&nm), name);
        str_free(&nm);
        if (eq) return lfont;
    }
    Str c = str_from(name);
    const int32_t lfont = tex_read_font_info(E, tc_null_cs, tex_pool_string(E, str_cstr(&c)), 258 /* "" */, size);
    str_free(&c);
    return lfont == tc_null_font ? -1 : lfont;
}

int32_t tex_pdf_vf(TexEngine *E, int32_t fnt) {
    const int32_t *known = intmap_get(&E->pdf_.vf_of_font, ikey(fnt));
    if (known) return *known;
    *(int32_t *)intmap_put(&E->pdf_.vf_of_font, ikey(fnt), NULL) = -1;
    if (!E->resolver || fnt == tc_null_font) return -1;
    Str vfname = tex_pool_to_string(E, TEX_AT(E, font_name, fnt));
    str_append_cstr(&vfname, ".vf");
    Str path = tex_resolver_find(E->resolver, sv_str(&vfname), TEX_RESOLVE_OTHER);
    str_free(&vfname);
    if (path.len == 0) {
        str_free(&path);
        return -1;
    }
    Str data = read_file(sv_str(&path));
    str_free(&path);
    const StrView d = sv_str(&data);
    if (d.len < 11 || byte_at(d, 0) != 247 || byte_at(d, 1) != 202) {
        str_free(&data);
        return -1;
    }
    size_t i = 2;
    i += 1 + (size_t)byte_at(d, i) + 8;  // the comment, checksum and design size
    TexPdfVirtualFont vf;
    intmap_init(&vf.fonts, sizeof(int32_t));
    intmap_init(&vf.packets, sizeof(Str));
    vf.first = -1;
    while (i < d.len) {
        const int op = byte_at(d, i++);
        if (op <= 242) {
            uint32_t len, cc;
            if (op == 242) {
                len = vf_unsigned(d, &i, 4);
                cc = vf_unsigned(d, &i, 4);
                i += 4;
            } else {
                len = (uint32_t)op;
                cc = vf_unsigned(d, &i, 1);
                i += 3;
            }
            if (i + len > d.len) break;
            bool added = false;
            Str *slot = intmap_put(&vf.packets, ikey((int32_t)cc), &added);
            if (!added) str_free(slot);
            *slot = str_from(sv_sub(d, i, len));
            i += len;
        } else if (op >= 243 && op <= 246) {
            const int32_t k = (int32_t)vf_unsigned(d, &i, op - 242);
            i += 4;  // checksum
            const int32_t s = vf_signed(d, &i, 4);
            i += 4;  // design size
            const int a = (int)vf_unsigned(d, &i, 1), l = (int)vf_unsigned(d, &i, 1);
            if (i + (size_t)(a + l) > d.len) break;
            const StrView name = sv_sub(d, i + (size_t)a, (size_t)l);
            i += (size_t)(a + l);
            const int32_t lfont = tex_pdf_vf_local_font(E, name, vf_scaled(s, TEX_AT(E, font_size, fnt)));
            if (lfont < 0) continue;
            *(int32_t *)intmap_put(&vf.fonts, ikey(k), NULL) = lfont;
            if (vf.first < 0) vf.first = lfont;
        } else {
            break;  // the postamble
        }
    }
    str_free(&data);
    array_push(&E->pdf_.vfs, vf);
    const int32_t n = (int32_t)E->pdf_.vfs.len - 1;
    *(int32_t *)intmap_put(&E->pdf_.vf_of_font, ikey(fnt), NULL) = n;
    return n;
}

// The DVI registers of a packet being drawn.
typedef struct VfRegs {
    int32_t h, v, w, x, y, z;
} VfRegs;

typedef ARRAY(VfRegs) VfRegsArray;

static void vf_set_char(TexEngine *E, TexPdfContent *pc, int32_t lfont, VfRegs *r, int32_t code, bool move) {
    if (lfont < 0) return;
    tex_pdf_out_char(E, pc, lfont, code, r->h, r->v);
    if (move && code >= TEX_AT(E, font_bc, lfont) && code <= TEX_AT(E, font_ec, lfont))
        r->h += char_width(lfont, char_info(lfont, code));
}

static int32_t vf_local(TexEngine *E, int32_t vf, int32_t k) {
    const int32_t *f = intmap_get(&E->pdf_.vfs.items[vf].fonts, ikey(k));
    return f ? *f : -1;
}

void tex_pdf_out_vf_char(TexEngine *E, TexPdfContent *pc, int32_t vf, int32_t fnt, int32_t ch, int32_t h, int32_t v) {
    Str pkt_s;
    int32_t lfont;
    {
        const TexPdfVirtualFont *x = &E->pdf_.vfs.items[vf];
        const Str *p = intmap_get(&x->packets, ikey(ch));
        if (!p || E->pdf_.vf_depth >= 10) return;  // no such character; a VF drawing itself
        pkt_s = str_from(sv_str(p));
        lfont = x->first;
    }
    const StrView pkt = sv_str(&pkt_s);
    const int32_t size = TEX_AT(E, font_size, fnt);
    VfRegs r = {h, v, 0, 0, 0, 0};
    VfRegsArray stack = ARRAY_INIT;
    ++E->pdf_.vf_depth;
    size_t i = 0;
    while (i < pkt.len) {
        const int op = byte_at(pkt, i++);
        if (op < 128) {
            vf_set_char(E, pc, lfont, &r, op, true);
        } else if (op <= 131) {
            vf_set_char(E, pc, lfont, &r, (int32_t)vf_unsigned(pkt, &i, op - 127), true);
        } else if (op == 132 || op == 137) {
            const int32_t a = vf_scaled(vf_signed(pkt, &i, 4), size);
            const int32_t b = vf_scaled(vf_signed(pkt, &i, 4), size);
            if (a > 0 && b > 0) tex_pdf_out_rule(E, pc, r.h, r.v, b, a);
            if (op == 132) r.h += b;
        } else if (op <= 136) {
            vf_set_char(E, pc, lfont, &r, (int32_t)vf_unsigned(pkt, &i, op - 132), false);
        } else if (op == 141) {
            array_push(&stack, r);
        } else if (op == 142) {
            if (stack.len > 0) r = array_pop(&stack);
        } else if (op >= 143 && op <= 146) {
            r.h += vf_scaled(vf_signed(pkt, &i, op - 142), size);
        } else if (op >= 147 && op <= 151) {
            if (op > 147) r.w = vf_scaled(vf_signed(pkt, &i, op - 147), size);
            r.h += r.w;
        } else if (op >= 152 && op <= 156) {
            if (op > 152) r.x = vf_scaled(vf_signed(pkt, &i, op - 152), size);
            r.h += r.x;
        } else if (op >= 157 && op <= 160) {
            r.v += vf_scaled(vf_signed(pkt, &i, op - 156), size);
        } else if (op >= 161 && op <= 165) {
            if (op > 161) r.y = vf_scaled(vf_signed(pkt, &i, op - 161), size);
            r.v += r.y;
        } else if (op >= 166 && op <= 170) {
            if (op > 166) r.z = vf_scaled(vf_signed(pkt, &i, op - 166), size);
            r.v += r.z;
        } else if (op >= 171 && op <= 234) {
            lfont = vf_local(E, vf, op - 171);
        } else if (op >= 235 && op <= 238) {
            lfont = vf_local(E, vf, (int32_t)vf_unsigned(pkt, &i, op - 234));
        } else if (op >= 239 && op <= 242) {
            const uint32_t len = vf_unsigned(pkt, &i, op - 238);
            if (i + len > pkt.len) break;
            tex_pdf_special(E, pc, sv_sub(pkt, i, len), r.h, r.v);
            i += len;
        } else if (op != 138) {
            break;  // not a command a packet may hold
        }
    }
    --E->pdf_.vf_depth;
    array_free(&stack);
    str_free(&pkt_s);
}

void tex_pdf_out_rule(TexEngine *E, TexPdfContent *pc, int32_t h, int32_t v, int32_t w, int32_t ht) {
    (void)E;
    // the rule's lower left corner is at (h, v)
    end_text(pc);
    len_append(&pc->s, h);
    str_push(&pc->s, ' ');
    len_append(&pc->s, pc->page_h - v);
    str_push(&pc->s, ' ');
    len_append(&pc->s, w);
    str_push(&pc->s, ' ');
    len_append(&pc->s, ht);
    str_append_cstr(&pc->s, " re f\n");
}

// `s` (a Num, never empty) negated: its sign dropped, or a minus put in front.
static void neg_append(Str *out, const Str *s) {
    if (s->ptr[0] == '-') {
        str_append(out, sv_tail(sv_str(s), 1));
    } else {
        str_push(out, '-');
        str_append(out, sv_str(s));
    }
}

void tex_pdf_out_literal(TexEngine *E, TexPdfContent *pc, StrView text, int32_t mode, int32_t h, int32_t v) {
    (void)E;
    if (mode == 0) {
        end_text(pc);
        Str x = STR_INIT, y = STR_INIT;
        len_append(&x, h);
        len_append(&y, pc->page_h - v);
        str_append_cstr(&pc->s, "1 0 0 1 ");
        str_append(&pc->s, sv_str(&x));
        str_push(&pc->s, ' ');
        str_append(&pc->s, sv_str(&y));
        str_append_cstr(&pc->s, " cm\n");
        str_append(&pc->s, text);
        str_append_cstr(&pc->s, "\n1 0 0 1 ");
        neg_append(&pc->s, &x);
        str_push(&pc->s, ' ');
        neg_append(&pc->s, &y);
        str_append_cstr(&pc->s, " cm\n");
        str_free(&x);
        str_free(&y);
    } else if (mode == 1) {
        end_text(pc);
        str_append(&pc->s, text);
        str_push(&pc->s, '\n');
    } else {
        end_array(pc);
        str_append(&pc->s, text);
        str_push(&pc->s, '\n');
    }
}

void tex_pdf_colorstack_emit(TexEngine *E, TexPdfContent *pc, int32_t stack, int32_t h, int32_t v) {
    const TexPdfColorStack *cs = &E->pdf_.colorstacks.items[stack];
    const Str *lit = cs->stack.len == 0 ? &cs->initial : &cs->stack.items[cs->stack.len - 1];
    tex_pdf_out_literal(E, pc, sv_str(lit), cs->direct ? 2 : 1, h, v);
}

// A whatsit's token list (mem[p+5]) as text.
static Str list_text(TexEngine *E, int32_t p) {
    if (link(p + 5) != tc_null) return tex_tokens_to_string(E, link(link(p + 5)));
    Str empty = STR_INIT;
    return empty;
}

// A whatsit's own dimension, or the box's where it is running.
static int32_t dim_or(int32_t x, int32_t box_dim) { return x == tc_null_flag ? box_dim : x; }

static void pdf_node_copy(TexPdfNode *dst, const TexPdfNode *src) {
    *dst = *src;
    dst->text = str_from(sv_str(&src->text));
}

void tex_pdf_out_whatsit(TexEngine *E, TexPdfContent *pc, int32_t p, int32_t h, int32_t v, int32_t this_box) {
    const int32_t sub = subtype(p);
    if (sub == tc_open_node || sub == tc_write_node || sub == tc_close_node) {
        tex_out_what(E, p);
        return;
    }
    if (sub == tc_special_node) {
        Str sp = tex_tokens_to_string(E, link(link(p + 1)));  // write_tokens(p), after its reference count
        tex_pdf_special(E, pc, sv_str(&sp), h, v);
        str_free(&sp);
        return;
    }
    if (sub == tc_language_node) return;
    if (E->doing_leaders && sub != tc_pdf_literal_node && sub != tc_pdf_colorstack_node &&
        sub != tc_pdf_setmatrix_node && sub != tc_pdf_save_node && sub != tc_pdf_restore_node &&
        sub != tc_pdf_refxform_node && sub != tc_pdf_refximage_node)
        return;
    TexPdfNode d;
    pdf_node_copy(&d, tex_pdf_node(E, p));  // a copy: rendering a form can add nodes
    switch (sub) {
    case tc_pdf_literal_node: {
        Str text = d.shipout ? tex_pdf_expand_at_shipout(E, link(p + 5)) : list_text(E, p);
        tex_pdf_out_literal(E, pc, sv_str(&text), d.mode, h, v);
        str_free(&text);
        break;
    }
    case tc_pdf_colorstack_node: {
        if (d.stack < 0 || d.stack >= (int32_t)E->pdf_.colorstacks.len) break;
        if (d.mode == 0) {
            Str t = list_text(E, p);
            TexPdfColorStack *cs = &E->pdf_.colorstacks.items[d.stack];
            if (cs->stack.len == 0) strlist_push(&cs->stack, sv_str(&t));
            else str_set(&cs->stack.items[cs->stack.len - 1], sv_str(&t));
            str_free(&t);
        } else if (d.mode == 1) {
            Str t = list_text(E, p);
            TexPdfColorStack *cs = &E->pdf_.colorstacks.items[d.stack];
            strlist_push(&cs->stack, sv_str(&t));
            str_free(&t);
        } else if (d.mode == 2) {
            TexPdfColorStack *cs = &E->pdf_.colorstacks.items[d.stack];
            if (cs->stack.len > 0) {
                str_free(&cs->stack.items[cs->stack.len - 1]);
                cs->stack.len--;
            }
        }
        tex_pdf_colorstack_emit(E, pc, d.stack, h, v);
        break;
    }
    case tc_pdf_setmatrix_node: {
        end_text(pc);
        Str x = STR_INIT, y = STR_INIT;
        len_append(&x, h);
        len_append(&y, pc->page_h - v);
        Str t = list_text(E, p);
        str_append_cstr(&pc->s, "1 0 0 1 ");
        str_append(&pc->s, sv_str(&x));
        str_push(&pc->s, ' ');
        str_append(&pc->s, sv_str(&y));
        str_append_cstr(&pc->s, " cm\n");
        str_append(&pc->s, sv_str(&t));
        str_append_cstr(&pc->s, " 0 0 cm\n1 0 0 1 ");
        neg_append(&pc->s, &x);
        str_push(&pc->s, ' ');
        neg_append(&pc->s, &y);
        str_append_cstr(&pc->s, " cm\n");
        str_free(&t);
        str_free(&x);
        str_free(&y);
        break;
    }
    case tc_pdf_save_node:
        end_text(pc);
        str_append_cstr(&pc->s, "q\n");
        break;
    case tc_pdf_restore_node:
        end_text(pc);
        str_append_cstr(&pc->s, "Q\n");
        break;
    case tc_pdf_save_pos_node:
        E->pdf_.last_x_pos = h;
        E->pdf_.last_y_pos = pc->page_h - v;
        break;
    case tc_pdf_refxform_node: {
        TexPdfObject *o = tex_pdf_obj(E, d.obj);
        if (!o) break;
        if (!o->written) tex_pdf_write_obj(E, d.obj);
        end_text(pc);
        intset_insert(&pc->xforms, d.obj);
        str_append_cstr(&pc->s, "q\n1 0 0 1 ");
        len_append(&pc->s, h);
        str_push(&pc->s, ' ');
        len_append(&pc->s, pc->page_h - v - depth(p));
        str_appendf(&pc->s, " cm\n/Fm%" PRId32 " Do\nQ\n", d.obj);
        break;
    }
    case tc_pdf_refximage_node: {
        TexPdfObject *o = tex_pdf_obj(E, d.obj);
        if (!o) break;
        if (!o->written) tex_pdf_write_obj(E, d.obj);
        o = tex_pdf_obj(E, d.obj);  // writing may have made objects (and moved this one)
        if (!o->image_ok) break;  // an image we could not read
        end_text(pc);
        intset_insert(&pc->ximages, d.obj);
        const int32_t w = width(p), hd = height(p) + depth(p);
        str_append_cstr(&pc->s, "q\n");
        len_append(&pc->s, w);
        str_append_cstr(&pc->s, " 0 0 ");
        len_append(&pc->s, hd);
        str_push(&pc->s, ' ');
        len_append(&pc->s, h);
        str_push(&pc->s, ' ');
        len_append(&pc->s, pc->page_h - v - depth(p));
        str_appendf(&pc->s, " cm\n/Im%" PRId32 " Do\nQ\n", d.obj);
        break;
    }
    case tc_pdf_annot_node: {
        const int32_t w = dim_or(width(p), width(this_box)), ht = dim_or(height(p), height(this_box)),
                      dp = dim_or(depth(p), depth(this_box));
        Str t = list_text(E, p);
        Str body = STR_INIT;
        str_append_cstr(&body, "<< /Type /Annot ");
        str_append(&body, sv_str(&t));
        str_append_cstr(&body, " /Rect [");
        len_append(&body, h);
        str_push(&body, ' ');
        len_append(&body, pc->page_h - v - dp);
        str_push(&body, ' ');
        len_append(&body, h + w);
        str_push(&body, ' ');
        len_append(&body, pc->page_h - v + ht);
        str_append_cstr(&body, "] >>");
        tex_pdf_write_object_text(E, d.obj, sv_str(&body));
        str_free(&body);
        str_free(&t);
        array_push(&pc->annots, d.obj);
        break;
    }
    case tc_pdf_start_link_node: {
        // a `user` action is the rest of the annotation, /Subtype and all
        const bool user = sv_starts_with(sv_str(&d.text), SV_LIT("user "));
        TexPdfLink l;
        memset(&l, 0, sizeof l);
        l.level = pc->level;
        l.width = width(p);
        l.height = height(p);
        l.depth = depth(p);
        Str t = list_text(E, p);
        str_append_cstr(&l.head, "<< /Type /Annot ");
        if (!user) str_append_cstr(&l.head, "/Subtype /Link ");
        str_append(&l.head, sv_str(&t));
        str_free(&t);
        if (user) {
            str_append(&l.tail, sv_tail(sv_str(&d.text), 5));
        } else {
            Str a = tex_pdf_action(E, sv_str(&d.text));
            str_append(&l.tail, sv_str(&a));
            str_free(&a);
        }
        str_append_cstr(&l.tail, " >>");
        l.obj = d.obj;
        l.h = h;
        l.v = v;
        l.box = this_box;
        l.open = true;
        array_push(pc->links, l);
        break;
    }
    case tc_pdf_end_link_node: {
        if (pc->links->len == 0) break;
        const TexPdfLink *l = &pc->links->items[pc->links->len - 1];
        if (l->open) tex_pdf_write_link_part(E, pc, pc->links->len - 1, l->width != tc_null_flag ? l->h + l->width : h);
        link_free(&pc->links->items[pc->links->len - 1]);
        pc->links->len--;
        break;
    }
    case tc_pdf_dest_node: {
        const int32_t m = dimen_par(tc_pdf_dest_margin_code);
        Str pg = STR_INIT;
        str_appendf(&pg, "%" PRId32 " 0 R", tex_pdf_page_object(E, E->pdf_.total_pages + 1));
        Str x = STR_INIT, y = STR_INIT;
        len_append(&x, h - m);
        len_append(&y, pc->page_h - v + m);
        Str arr = STR_INIT;
        str_push(&arr, '[');
        str_append(&arr, sv_str(&pg));
        switch (d.dest_type) {
        case 1: str_append_cstr(&arr, " /Fit]"); break;
        case 2:
            str_append_cstr(&arr, " /FitH ");
            str_append(&arr, sv_str(&y));
            str_push(&arr, ']');
            break;
        case 3:
            str_append_cstr(&arr, " /FitV ");
            str_append(&arr, sv_str(&x));
            str_push(&arr, ']');
            break;
        case 4: str_append_cstr(&arr, " /FitB]"); break;
        case 5:
            str_append_cstr(&arr, " /FitBH ");
            str_append(&arr, sv_str(&y));
            str_push(&arr, ']');
            break;
        case 6:
            str_append_cstr(&arr, " /FitBV ");
            str_append(&arr, sv_str(&x));
            str_push(&arr, ']');
            break;
        case 7: {
            const int32_t w = dim_or(width(p), width(this_box)), ht = dim_or(height(p), height(this_box)),
                          dp = dim_or(depth(p), depth(this_box));
            str_append_cstr(&arr, " /FitR ");
            len_append(&arr, h - m);
            str_push(&arr, ' ');
            len_append(&arr, pc->page_h - v - dp - m);
            str_push(&arr, ' ');
            len_append(&arr, h + w + m);
            str_push(&arr, ' ');
            len_append(&arr, pc->page_h - v + ht + m);
            str_push(&arr, ']');
            break;
        }
        default:
            str_append_cstr(&arr, " /XYZ ");
            str_append(&arr, sv_str(&x));
            str_push(&arr, ' ');
            str_append(&arr, sv_str(&y));
            str_push(&arr, ' ');
            if (d.zoom > 0) numd_append(&arr, (double)d.zoom / 1000.0);
            else str_append_cstr(&arr, "null");
            str_push(&arr, ']');
            break;
        }
        str_free(&pg);
        str_free(&x);
        str_free(&y);
        // a number a link already asked for has its object reserved
        int32_t obj = d.obj;
        if (!d.named) {
            const int32_t *known = intmap_get(&E->pdf_.num_dests, ikey(d.num));
            if (known) obj = *known;
        } else {
            const int32_t *known = strmap_get(&E->pdf_.named_dests, sv_str(&d.text));
            if (known) obj = *known;
        }
        TexPdfObject *o = tex_pdf_obj(E, obj);
        if (o && o->written) {
            if (int_par(tc_pdf_suppress_warning_dup_dest_code) <= 0) {
                tex_print_nl_str(E, "pdfTeX warning (ext4): destination with the same identifier (");
                Str idt = STR_INIT;
                if (d.named) {
                    str_append_cstr(&idt, "name{");
                    str_append(&idt, sv_str(&d.text));
                    str_push(&idt, '}');
                } else {
                    str_appendf(&idt, "num%" PRId32, d.num);
                }
                tex_print_str(E, str_cstr(&idt));
                str_free(&idt);
                tex_print_str(E, ") has been already used, duplicate ignored");
                tex_print_ln(E);
            }
            str_free(&arr);
            break;
        }
        tex_pdf_write_object_text(E, obj, sv_str(&arr));
        str_free(&arr);
        if (d.named) *(int32_t *)strmap_put(&E->pdf_.named_dests, sv_str(&d.text), NULL) = obj;
        else *(int32_t *)intmap_put(&E->pdf_.num_dests, ikey(d.num), NULL) = obj;
        break;
    }
    default:
        break;  // threads, snapping: not drawn
    }
    str_free(&d.text);
}

// The text of a token list expanded now, as \write expands its text when
// the page ships (\pdfliteral shipout).
Str tex_pdf_expand_at_shipout(TexEngine *E, int32_t toks) {
    if (toks == tc_null) {
        Str empty = STR_INIT;
        return empty;
    }
    int32_t q = tex_get_avail(E);
    info(q) = tc_right_brace_token + '}';
    const int32_t r = tex_get_avail(E);
    link(q) = r;
    info(r) = tc_cs_token_flag + tc_end_write;
    tex_begin_token_list(E, q, tc_inserted);
    tex_begin_token_list(E, toks, tc_write_text);
    q = tex_get_avail(E);
    info(q) = tc_left_brace_token + '{';
    tex_begin_token_list(E, q, tc_inserted);
    const int32_t old_mode = mode();
    mode() = 0;
    E->cur_cs = E->write_loc;
    q = tex_scan_toks(E, false, true);
    tex_get_token(E);
    if (E->cur_tok != tc_cs_token_flag + tc_end_write) {
        tex_print_err_str(E, "Unbalanced literal");
        tex_set_help(E, 1, "This \\pdfliteral shipout has fewer real {'s than }'s.");
        tex_error(E);
        do tex_get_token(E);
        while (E->cur_tok != tc_cs_token_flag + tc_end_write);
    }
    mode() = old_mode;
    tex_end_token_list(E);
    Str text = tex_tokens_to_string(E, link(E->def_ref));
    tex_flush_list(E, E->def_ref);
    return text;
}

// One part of a link: its annotation, from where the part began to `right`.
void tex_pdf_write_link_part(TexEngine *E, TexPdfContent *pc, size_t k, int32_t right) {
    TexPdfLink *l = &pc->links->items[k];
    const int32_t ht = l->height == tc_null_flag ? height(l->box) : l->height;
    const int32_t dp = l->depth == tc_null_flag ? depth(l->box) : l->depth;
    const int32_t m = dimen_par(tc_pdf_link_margin_code);
    Str body = STR_INIT;
    str_append(&body, sv_str(&l->head));
    str_append_cstr(&body, " /Rect [");
    len_append(&body, l->h - m);
    str_push(&body, ' ');
    len_append(&body, pc->page_h - l->v - dp - m);
    str_push(&body, ' ');
    len_append(&body, right + m);
    str_push(&body, ' ');
    len_append(&body, pc->page_h - l->v + ht + m);
    str_append_cstr(&body, "] ");
    str_append(&body, sv_str(&l->tail));
    tex_pdf_write_object_text(E, l->obj, sv_str(&body));
    str_free(&body);
    array_push(&pc->annots, l->obj);
    l = &pc->links->items[k];
    l->open = false;
}

// --- dvipdfmx's pdf: specials ---------------------------------------------------------------
//
// \special{pdf:...} as xdvipdfmx reads it, so that what LaTeX writes for
// that driver -- mep's own tagged-PDF macros (doc_export.cpp) among it --
// works here too: obj, stream, put, code, literal, content, docinfo, docview.
// Objects are named @name and referred to by that name anywhere in a
// special; @thispage is the page being shipped out, @catalog the catalog.

static StrView trim(StrView s) {
    size_t b = 0, e = s.len;
    while (b < e && isspace((unsigned char)s.ptr[b])) b++;
    while (e > b && isspace((unsigned char)s.ptr[e - 1])) e--;
    return sv_sub(s, b, e - b);
}

// The first word of `s` and the rest.
static void word(StrView s, StrView *first, StrView *rest) {
    const StrView t = trim(s);
    size_t i = 0;
    while (i < t.len && !isspace((unsigned char)t.ptr[i]) && t.ptr[i] != '<' && t.ptr[i] != '[' && t.ptr[i] != '(') i++;
    *first = sv_sub(t, 0, i);
    *rest = trim(sv_tail(t, i));
}

// The inside of a << ... >> dictionary.
static StrView dict_inside(StrView d) {
    const StrView t = trim(d);
    if (t.len >= 4 && sv_starts_with(t, SV_LIT("<<")) && sv_ends_with(t, SV_LIT(">>"))) return sv_sub(t, 2, t.len - 4);
    return t;
}

int32_t tex_pdf_special_name(TexEngine *E, StrView name) {
    if (sv_eq_cstr(name, "catalog")) {
        if (E->pdf_.catalog_obj == 0) E->pdf_.catalog_obj = tex_pdf_new_obj(E, TEX_PDF_OBJ_OTHER);
        return E->pdf_.catalog_obj;
    }
    const int32_t *known = strmap_get(&E->pdf_.special_names, name);
    if (known) return *known;
    const int32_t n = tex_pdf_new_obj(E, TEX_PDF_OBJ_OTHER);
    *(int32_t *)strmap_put(&E->pdf_.special_names, name, NULL) = n;
    return n;
}

Str tex_pdf_special_refs(TexEngine *E, StrView text) {
    // @name -> "N 0 R" (outside strings)
    Str out = STR_INIT;
    int paren = 0;
    for (size_t i = 0; i < text.len; i++) {
        const char ch = text.ptr[i];
        if (ch == '\\' && paren > 0 && i + 1 < text.len) {
            str_append(&out, sv_sub(text, i, 2));
            i++;
            continue;
        }
        if (ch == '(') paren++;
        if (ch == ')' && paren > 0) paren--;
        if (ch == '@' && paren == 0) {
            size_t j = i + 1;
            while (j < text.len && (isalnum((unsigned char)text.ptr[j]) || strchr("_.:-", text.ptr[j]))) j++;
            if (j > i + 1) {
                const StrView name = sv_sub(text, i + 1, j - i - 1);
                const int32_t n = sv_eq_cstr(name, "thispage") ? tex_pdf_page_object(E, E->pdf_.total_pages + 1)
                                                               : tex_pdf_special_name(E, name);
                str_appendf(&out, "%" PRId32 " 0 R", n);
                i = j - 1;
                continue;
            }
        }
        str_push(&out, ch);
    }
    return out;
}

// The Str slot of special object n, made empty if new (std::map's operator[]).
static Str *special_obj_slot(TexEngine *E, int32_t n) {
    bool added = false;
    Str *slot = intmap_put(&E->pdf_.special_objs, ikey(n), &added);
    if (added) str_init(slot);
    return slot;
}

void tex_pdf_special(TexEngine *E, TexPdfContent *pc, StrView special, int32_t h, int32_t v) {
    // a copy: drawing it may change where `special` points
    Str s_own = str_from(trim(special));
    const StrView s = sv_str(&s_own);
    if (!sv_starts_with(s, SV_LIT("pdf:"))) {
        if (!E->pdf_.warned_special) {
            E->pdf_.warned_special = true;
            tex_print_nl_str(E, "pdfTeX warning: Non-PDF special ignored!");
            tex_print_ln(E);
        }
        str_free(&s_own);
        return;
    }
    StrView cmd, rest;
    word(sv_tail(s, 4), &cmd, &rest);
    if (sv_eq_cstr(cmd, "code")) {
        tex_pdf_out_literal(E, pc, rest, 2, h, v);
    } else if (sv_eq_cstr(cmd, "literal")) {
        StrView w, body;
        word(rest, &w, &body);
        if (sv_eq_cstr(w, "direct")) tex_pdf_out_literal(E, pc, body, 2, h, v);
        else tex_pdf_out_literal(E, pc, rest, 0, h, v);
    } else if (sv_eq_cstr(cmd, "content")) {
        Str lit = STR_INIT;
        str_append_cstr(&lit, "q ");
        str_append(&lit, rest);
        str_append_cstr(&lit, " Q");
        tex_pdf_out_literal(E, pc, sv_str(&lit), 0, h, v);
        str_free(&lit);
    } else if (sv_eq_cstr(cmd, "obj")) {
        StrView name, body;
        word(rest, &name, &body);
        if (name.len >= 2 && name.ptr[0] == '@') {
            const int32_t n = tex_pdf_special_name(E, sv_tail(name, 1));
            if (!intmap_has(&E->pdf_.special_objs, ikey(n))) {  // defined already: dvipdfmx keeps the first
                Str refs = tex_pdf_special_refs(E, body);
                *special_obj_slot(E, n) = refs;
            }
        }
    } else if (sv_eq_cstr(cmd, "put")) {
        StrView name, body;
        word(rest, &name, &body);
        if (name.len >= 2 && name.ptr[0] == '@') {
            const StrView target = sv_tail(name, 1);
            Str value = tex_pdf_special_refs(E, body);
            if (sv_eq_cstr(target, "thispage")) {
                str_push(&pc->page_put, ' ');
                str_append(&pc->page_put, dict_inside(sv_str(&value)));
            } else if (sv_eq_cstr(target, "catalog")) {
                str_push(&E->pdf_.catalog_extra, ' ');
                str_append(&E->pdf_.catalog_extra, dict_inside(sv_str(&value)));
            } else {
                const int32_t n = tex_pdf_special_name(E, target);
                Str *obj = special_obj_slot(E, n);
                const StrView t = trim(sv_str(obj));
                Str next = STR_INIT;
                if (t.len > 0 && t.ptr[t.len - 1] == ']') {
                    str_append(&next, sv_sub(t, 0, t.len - 1));  // an array: one more element
                    str_push(&next, ' ');
                    str_append(&next, sv_str(&value));
                    str_push(&next, ']');
                } else if (t.len >= 2 && sv_ends_with(t, SV_LIT(">>"))) {
                    str_append(&next, sv_sub(t, 0, t.len - 2));  // a dictionary: more entries
                    str_push(&next, ' ');
                    str_append(&next, dict_inside(sv_str(&value)));
                    str_append_cstr(&next, " >>");
                } else {
                    str_append(&next, sv_str(&value));
                }
                str_free(obj);
                *obj = next;
            }
            str_free(&value);
        }
    } else if (sv_eq_cstr(cmd, "stream")) {
        // pdf:stream @name (data)|<hex data> [<< dict >>]
        StrView name, body;
        word(rest, &name, &body);
        if (name.len >= 2 && name.ptr[0] == '@' && body.len > 0) {
            Str data = STR_INIT;
            size_t i = 0;
            bool ok = true;
            if (body.ptr[0] == '<' && !sv_starts_with(body, SV_LIT("<<"))) {
                const size_t e = sv_find_char(body, '>', 0);
                if (e == SV_NPOS) {
                    ok = false;
                } else {
                    int nib = -1;
                    for (size_t k = 1; k < e; k++) {
                        const int dg = isdigit((unsigned char)body.ptr[k])    ? body.ptr[k] - '0'
                                       : isxdigit((unsigned char)body.ptr[k]) ? (tolower(body.ptr[k]) - 'a' + 10)
                                                                              : -1;
                        if (dg < 0) continue;
                        if (nib < 0) {
                            nib = dg;
                        } else {
                            str_push(&data, (char)(nib * 16 + dg));
                            nib = -1;
                        }
                    }
                    i = e + 1;
                }
            } else if (body.ptr[0] == '(') {
                int depth_ = 0;
                for (i = 0; i < body.len; i++) {
                    const char ch = body.ptr[i];
                    if (ch == '\\' && i + 1 < body.len) {
                        str_push(&data, body.ptr[++i]);
                        continue;
                    }
                    if (ch == '(' && depth_++ == 0) continue;
                    if (ch == ')' && --depth_ == 0) {
                        i++;
                        break;
                    }
                    str_push(&data, ch);
                }
            } else {
                ok = false;
            }
            if (ok) {
                const int32_t n = tex_pdf_special_name(E, sv_tail(name, 1));
                Str refs = tex_pdf_special_refs(E, sv_tail(body, i));
                bool added = false;
                TexPdfStream *slot = intmap_put(&E->pdf_.special_streams, ikey(n), &added);
                if (!added) {
                    str_free(&slot->dict);
                    str_free(&slot->data);
                }
                slot->dict = str_from(dict_inside(sv_str(&refs)));
                slot->data = data;
                str_init(&data);
                str_free(&refs);
            }
            str_free(&data);
        }
    } else if (sv_eq_cstr(cmd, "docinfo")) {
        Str refs = tex_pdf_special_refs(E, rest);
        str_push(&E->pdf_.info_extra, ' ');
        str_append(&E->pdf_.info_extra, dict_inside(sv_str(&refs)));
        str_free(&refs);
    } else if (sv_eq_cstr(cmd, "docview")) {
        Str refs = tex_pdf_special_refs(E, rest);
        str_push(&E->pdf_.catalog_extra, ' ');
        str_append(&E->pdf_.catalog_extra, dict_inside(sv_str(&refs)));
        str_free(&refs);
    }
    // others (dest, annot, bann ...): what hyperref's dvipdfmx driver uses;
    // with mep-tex LaTeX takes the pdfTeX driver instead
    str_free(&s_own);
}

// The text of `a`'s ` key{...}` field (braces balanced), or "".
static StrView action_field(StrView a, const char *key) {
    Str pat = STR_INIT;
    str_push(&pat, ' ');
    str_append_cstr(&pat, key);
    str_push(&pat, '{');
    const size_t k = sv_find(a, sv_str(&pat), 0);
    str_free(&pat);
    if (k == SV_NPOS) return sv_make("", 0);
    const size_t b = k + strlen(key) + 2;
    int depth_ = 1;
    size_t e = b;
    for (; e < a.len; e++) {
        if (a.ptr[e] == '{') depth_++;
        else if (a.ptr[e] == '}' && --depth_ == 0) break;
    }
    return sv_sub(a, b, e - b);
}

Str tex_pdf_action(TexEngine *E, StrView a_in) {
    // the action spec scan_pdf_action recorded, as a PDF /A entry
    Str a_own = str_from(a_in);  // NUL-terminated, for atoi
    const StrView a = sv_str(&a_own);
    Str out = STR_INIT;
    if (sv_starts_with(a, SV_LIT("user "))) {
        str_append_cstr(&out, "/A ");
        str_append(&out, sv_tail(a, 5));
    } else if (sv_starts_with(a, SV_LIT("goto"))) {
        const StrView file = action_field(a, "file");
        const char *nw = sv_find(a, SV_LIT(" newwindow"), 0) != SV_NPOS     ? " /NewWindow true"
                         : sv_find(a, SV_LIT(" nonewwindow"), 0) != SV_NPOS ? " /NewWindow false"
                                                                             : "";
        Str dest = STR_INIT;
        const size_t k = sv_find(a, SV_LIT(" num "), 0);
        const size_t k2 = sv_find(a, SV_LIT(" page "), 0);
        if (sv_find(a, SV_LIT(" name{"), 0) != SV_NPOS) {
            str_push(&dest, '(');
            str_append(&dest, action_field(a, "name"));
            str_push(&dest, ')');
        } else if (k != SV_NPOS) {
            const int32_t n = atoi(str_cstr(&a_own) + k + 5);
            if (file.len == 0) {
                const int32_t *known = intmap_get(&E->pdf_.num_dests, ikey(n));
                int32_t obj;
                if (known) {
                    obj = *known;
                } else {
                    obj = tex_pdf_new_obj(E, TEX_PDF_OBJ_DEST);
                    *(int32_t *)intmap_put(&E->pdf_.num_dests, ikey(n), NULL) = obj;  // filled when \pdfdest num n ships
                    tex_pdf_obj(E, obj)->reserved = true;
                }
                str_appendf(&dest, "%" PRId32 " 0 R", obj);
            } else {
                str_appendf(&dest, "%" PRId32, n);
            }
        } else if (k2 != SV_NPOS) {
            const int32_t n = atoi(str_cstr(&a_own) + k2 + 6);
            const size_t b = sv_find_char(a, '{', k2);
            const size_t e = sv_rfind_char(a, '}');
            const StrView spec = b != SV_NPOS && e != SV_NPOS && e > b ? sv_sub(a, b + 1, e - b - 1) : sv_make("", 0);
            str_push(&dest, '[');
            if (file.len == 0) str_appendf(&dest, "%" PRId32 " 0 R", tex_pdf_page_object(E, n));
            else str_appendf(&dest, "%" PRId32, n - 1);
            str_push(&dest, ' ');
            str_append(&dest, spec);
            str_push(&dest, ']');
        }
        if (file.len > 0) {
            str_append_cstr(&out, "/A << /S /GoToR /F (");
            str_append(&out, file);
            str_append_cstr(&out, ") /D ");
            str_append(&out, sv_str(&dest));
            str_append_cstr(&out, nw);
            str_append_cstr(&out, " >>");
        } else {
            str_append_cstr(&out, "/A << /S /GoTo /D ");
            str_append(&out, sv_str(&dest));
            str_append_cstr(&out, " >>");
        }
        str_free(&dest);
    } else if (sv_starts_with(a, SV_LIT("thread"))) {
        const StrView file = action_field(a, "file");
        str_append_cstr(&out, "/A << /S /Thread /D ");
        if (sv_find(a, SV_LIT(" name{"), 0) != SV_NPOS) {
            str_push(&out, '(');
            str_append(&out, action_field(a, "name"));
            str_push(&out, ')');
        } else {
            str_push(&out, '0');
        }
        if (file.len > 0) {
            str_append_cstr(&out, " /F (");
            str_append(&out, file);
            str_push(&out, ')');
        }
        str_append_cstr(&out, " >>");
    }
    str_free(&a_own);
    return out;
}

// std::clamp(v, lo, hi), NaN and all.
static double clampd(double v, double lo, double hi) { return v < lo ? lo : hi < v ? hi : v; }

void tex_pdf_hlist_out(TexEngine *E, TexPdfContent *pc, int32_t this_box, int32_t *cur_h_, int32_t *cur_v_) {
    double cur_glue = 0;
    int32_t cur_g = 0;
    const int32_t g_order = glue_order(this_box), g_sign = glue_sign(this_box);
    const int32_t base_line = *cur_v_, left_edge = *cur_h_;
    ++pc->level;
    for (size_t k = 0; k < pc->links->len; k++) {
        TexPdfLink *l = &pc->links->items[k];
        if (l->level != pc->level || l->open || l->width != tc_null_flag) continue;
        const int32_t obj = tex_pdf_new_obj(E, TEX_PDF_OBJ_LINK);
        l = &pc->links->items[k];
        l->obj = obj;
        l->h = left_edge;
        l->v = base_line;
        l->box = this_box;
        l->open = true;
    }
    int32_t p = list_ptr(this_box);
    while (p != tc_null) {
        if (is_char_node(p)) {
            tex_pdf_out_char(E, pc, type(p), subtype(p), *cur_h_, *cur_v_);
            *cur_h_ += char_width(type(p), char_info(type(p), subtype(p)));
            p = link(p);
            continue;
        }
        int32_t rht = 0, rdp = 0, rwd = 0;
        bool do_rule = false;
        bool next = false;  // a leader box's copies are out: on to the next node
        switch (type(p)) {
        case tc_hlist_node:
        case tc_vlist_node:
            if (list_ptr(p) == tc_null) {
                *cur_h_ += width(p);
            } else {
                const int32_t edge = *cur_h_;
                *cur_v_ = base_line + shift_amount(p);
                if (type(p) == tc_vlist_node) tex_pdf_vlist_out(E, pc, p, cur_h_, cur_v_);
                else tex_pdf_hlist_out(E, pc, p, cur_h_, cur_v_);
                *cur_h_ = edge + width(p);
                *cur_v_ = base_line;
            }
            break;
        case tc_rule_node:
            rht = height(p);
            rdp = depth(p);
            rwd = width(p);
            do_rule = true;
            break;
        case tc_whatsit_node: tex_pdf_out_whatsit(E, pc, p, *cur_h_, *cur_v_, this_box); break;
        case tc_glue_node: {
            const int32_t gl = glue_ptr(p);
            rwd = width(gl) - cur_g;
            if (g_sign != tc_normal) {
                if (g_sign == tc_stretching) {
                    if (stretch_order(gl) == g_order) {
                        cur_glue += stretch(gl);
                        cur_g = (int32_t)lround(clampd(glue_set(this_box) * cur_glue, -1e9, 1e9));
                    }
                } else if (shrink_order(gl) == g_order) {
                    cur_glue -= shrink(gl);
                    cur_g = (int32_t)lround(clampd(glue_set(this_box) * cur_glue, -1e9, 1e9));
                }
            }
            rwd += cur_g;
            if (subtype(p) >= tc_a_leaders) {
                const int32_t leader_box = leader_ptr(p);
                if (type(leader_box) == tc_rule_node) {
                    rht = height(leader_box);
                    rdp = depth(leader_box);
                    do_rule = true;
                    break;
                }
                const int32_t leader_wd = width(leader_box);
                if (leader_wd > 0 && rwd > 0) {
                    rwd += 10;
                    const int32_t edge = *cur_h_ + rwd;
                    int32_t lx = 0;
                    if (subtype(p) == tc_a_leaders) {
                        const int32_t save_h = *cur_h_;
                        *cur_h_ = left_edge + leader_wd * ((*cur_h_ - left_edge) / leader_wd);
                        if (*cur_h_ < save_h) *cur_h_ += leader_wd;
                    } else {
                        const int32_t nq = rwd / leader_wd, nr = rwd % leader_wd;
                        if (subtype(p) == tc_c_leaders) {
                            *cur_h_ += nr / 2;
                        } else {
                            lx = nr / (nq + 1);
                            *cur_h_ += (nr - (nq - 1) * lx) / 2;
                        }
                    }
                    while (*cur_h_ + leader_wd <= edge) {
                        *cur_v_ = base_line + shift_amount(leader_box);
                        const int32_t save_h = *cur_h_;
                        const bool outer = E->doing_leaders;
                        E->doing_leaders = true;
                        if (type(leader_box) == tc_vlist_node) tex_pdf_vlist_out(E, pc, leader_box, cur_h_, cur_v_);
                        else tex_pdf_hlist_out(E, pc, leader_box, cur_h_, cur_v_);
                        E->doing_leaders = outer;
                        *cur_v_ = base_line;
                        *cur_h_ = save_h + leader_wd + lx;
                    }
                    *cur_h_ = edge - 10;
                    next = true;
                    break;
                }
            }
            *cur_h_ += rwd;
            break;
        }
        case tc_kern_node:
        case tc_math_node:
        case tc_margin_kern_node: *cur_h_ += width(p); break;
        case tc_ligature_node: {
            const int32_t q = p + 1;  // lig_char(p)
            tex_pdf_out_char(E, pc, type(q), subtype(q), *cur_h_, *cur_v_);
            *cur_h_ += char_width(type(q), char_info(type(q), subtype(q)));
            break;
        }
        default: break;
        }
        if (next) {
            p = link(p);
            continue;
        }
        if (do_rule) {
            if (rht == tc_null_flag) rht = height(this_box);
            if (rdp == tc_null_flag) rdp = depth(this_box);
            rht += rdp;
            if (rht > 0 && rwd > 0) tex_pdf_out_rule(E, pc, *cur_h_, base_line + rdp, rwd, rht);
            *cur_h_ += rwd;
        }
        p = link(p);
    }
    // a link still open at the end of its line runs to the line's end
    for (size_t k = 0; k < pc->links->len; ++k) {
        const TexPdfLink *l = &pc->links->items[k];
        if (l->open && l->box == this_box && l->width == tc_null_flag)
            tex_pdf_write_link_part(E, pc, k, left_edge + width(this_box));
    }
    --pc->level;
}

void tex_pdf_vlist_out(TexEngine *E, TexPdfContent *pc, int32_t this_box, int32_t *cur_h_, int32_t *cur_v_) {
    double cur_glue = 0;
    int32_t cur_g = 0;
    const int32_t g_order = glue_order(this_box), g_sign = glue_sign(this_box);
    const int32_t left_edge = *cur_h_;
    *cur_v_ -= height(this_box);
    const int32_t top_edge = *cur_v_;
    ++pc->level;
    int32_t p = list_ptr(this_box);
    while (p != tc_null) {
        if (is_char_node(p)) tex_confusion(E, tex_pool_string(E, "vlistout"));
        int32_t rht = 0, rdp = 0, rwd = 0;
        bool do_rule = false;
        bool next = false;  // a leader box's copies are out: on to the next node
        switch (type(p)) {
        case tc_hlist_node:
        case tc_vlist_node:
            if (list_ptr(p) == tc_null) {
                *cur_v_ += height(p) + depth(p);
            } else {
                *cur_v_ += height(p);
                const int32_t save_v = *cur_v_;
                *cur_h_ = left_edge + shift_amount(p);
                if (type(p) == tc_vlist_node) tex_pdf_vlist_out(E, pc, p, cur_h_, cur_v_);
                else tex_pdf_hlist_out(E, pc, p, cur_h_, cur_v_);
                *cur_v_ = save_v + depth(p);
                *cur_h_ = left_edge;
            }
            break;
        case tc_rule_node:
            rht = height(p);
            rdp = depth(p);
            rwd = width(p);
            do_rule = true;
            break;
        case tc_whatsit_node: tex_pdf_out_whatsit(E, pc, p, *cur_h_, *cur_v_, this_box); break;
        case tc_glue_node: {
            const int32_t gl = glue_ptr(p);
            rht = width(gl) - cur_g;
            if (g_sign != tc_normal) {
                if (g_sign == tc_stretching) {
                    if (stretch_order(gl) == g_order) {
                        cur_glue += stretch(gl);
                        cur_g = (int32_t)lround(clampd(glue_set(this_box) * cur_glue, -1e9, 1e9));
                    }
                } else if (shrink_order(gl) == g_order) {
                    cur_glue -= shrink(gl);
                    cur_g = (int32_t)lround(clampd(glue_set(this_box) * cur_glue, -1e9, 1e9));
                }
            }
            rht += cur_g;
            if (subtype(p) >= tc_a_leaders) {
                const int32_t leader_box = leader_ptr(p);
                if (type(leader_box) == tc_rule_node) {
                    rwd = width(leader_box);
                    rdp = 0;
                    do_rule = true;
                    break;
                }
                const int32_t leader_ht = height(leader_box) + depth(leader_box);
                if (leader_ht > 0 && rht > 0) {
                    rht += 10;
                    const int32_t edge = *cur_v_ + rht;
                    int32_t lx = 0;
                    if (subtype(p) == tc_a_leaders) {
                        const int32_t save_v = *cur_v_;
                        *cur_v_ = top_edge + leader_ht * ((*cur_v_ - top_edge) / leader_ht);
                        if (*cur_v_ < save_v) *cur_v_ += leader_ht;
                    } else {
                        const int32_t nq = rht / leader_ht, nr = rht % leader_ht;
                        if (subtype(p) == tc_c_leaders) {
                            *cur_v_ += nr / 2;
                        } else {
                            lx = nr / (nq + 1);
                            *cur_v_ += (nr - (nq - 1) * lx) / 2;
                        }
                    }
                    while (*cur_v_ + leader_ht <= edge) {
                        *cur_h_ = left_edge + shift_amount(leader_box);
                        *cur_v_ += height(leader_box);
                        const int32_t save_v = *cur_v_;
                        const bool outer = E->doing_leaders;
                        E->doing_leaders = true;
                        if (type(leader_box) == tc_vlist_node) tex_pdf_vlist_out(E, pc, leader_box, cur_h_, cur_v_);
                        else tex_pdf_hlist_out(E, pc, leader_box, cur_h_, cur_v_);
                        E->doing_leaders = outer;
                        *cur_h_ = left_edge;
                        *cur_v_ = save_v - height(leader_box) + leader_ht + lx;
                    }
                    *cur_v_ = edge - 10;
                    next = true;
                    break;
                }
            }
            *cur_v_ += rht;
            break;
        }
        case tc_kern_node: *cur_v_ += width(p); break;
        default: break;
        }
        if (next) {
            p = link(p);
            continue;
        }
        if (do_rule) {
            if (rwd == tc_null_flag) rwd = width(this_box);
            rht += rdp;
            *cur_v_ += rht;
            if (rht > 0 && rwd > 0) tex_pdf_out_rule(E, pc, *cur_h_, *cur_v_, rwd, rht);
        }
        p = link(p);
    }
    --pc->level;
}

// --- Objects -----------------------------------------------------------------------------------

void tex_pdf_begin_file(TexEngine *E) {
    if (E->pdf_.started) return;
    E->pdf_.started = true;
    int32_t major = int_par(tc_pdf_major_version_code), minor = int_par(tc_pdf_minor_version_code);
    if (major < 1) major = 1;
    if (minor < 0 || minor > 9) minor = 4;
    str_clear(&E->pdf_.out);
    str_appendf(&E->pdf_.out, "%%PDF-%" PRId32 ".%" PRId32 "\n%%\xD0\xD4\xC5\xD8\n", major, minor);
}

void tex_pdf_begin_obj(TexEngine *E, int32_t n) {
    tex_pdf_begin_file(E);
    if ((int32_t)E->pdf_.offsets.len <= n) {
        const size_t old = E->pdf_.offsets.len;
        array_resize(&E->pdf_.offsets, (size_t)n + 1);
        for (size_t k = old; k < E->pdf_.offsets.len; k++) E->pdf_.offsets.items[k] = -1;
    }
    E->pdf_.offsets.items[n] = (int64_t)E->pdf_.out.len;
    str_appendf(&E->pdf_.out, "%" PRId32 " 0 obj\n", n);
    TexPdfObject *o = tex_pdf_obj(E, n);
    if (o) o->written = true;
}

void tex_pdf_write_object_text(TexEngine *E, int32_t n, StrView body) {
    tex_pdf_begin_obj(E, n);
    str_append(&E->pdf_.out, body);
    str_append_cstr(&E->pdf_.out, "\nendobj\n");
}

void tex_pdf_write_stream(TexEngine *E, int32_t n, StrView dict, StrView data, bool compress) {
    tex_pdf_begin_obj(E, n);
    Str packed = STR_INIT;
    StrView bytes = data;
    Str d = str_from(dict);
    if (compress && int_par(tc_pdf_compress_level_code) > 0 && sv_find(sv_str(&d), SV_LIT("/Filter"), 0) == SV_NPOS) {
        deflate_zlib((const unsigned char *)data.ptr, data.len, &packed);
        bytes = sv_str(&packed);
        str_append_cstr(&d, " /Filter /FlateDecode");
    }
    str_append_cstr(&E->pdf_.out, "<< ");
    str_append(&E->pdf_.out, sv_str(&d));
    str_appendf(&E->pdf_.out, " /Length %zu >>\nstream\n", bytes.len);
    str_append(&E->pdf_.out, bytes);
    str_append_cstr(&E->pdf_.out, "\nendstream\nendobj\n");
    str_free(&packed);
    str_free(&d);
}

bool tex_pdf_writing(TexEngine *E) { return E->pdf_.started || int_par(tc_pdf_output_code) > 0; }

Str tex_pdf_resources(TexEngine *E, const TexPdfContent *pc, StrView extra) {
    Str r = STR_INIT;
    str_append_cstr(&r, "<< /ProcSet [/PDF /Text /ImageB /ImageC /ImageI]");
    if (pc->fonts.len > 0) {
        str_append_cstr(&r, " /Font <<");
        for (size_t i = 0; i < pc->fonts.len; i++) {
            const TexPdfFont *fnt = &E->pdf_.fonts.items[pc->fonts.items[i]];
            str_appendf(&r, " /F%" PRId32 " %" PRId32 " 0 R", fnt->res, fnt->obj);
        }
        str_append_cstr(&r, " >>");
    }
    if (pc->xforms.len > 0 || pc->ximages.len > 0) {
        str_append_cstr(&r, " /XObject <<");
        for (size_t i = 0; i < pc->xforms.len; i++)
            str_appendf(&r, " /Fm%" PRId32 " %" PRId32 " 0 R", pc->xforms.items[i], pc->xforms.items[i]);
        for (size_t i = 0; i < pc->ximages.len; i++)
            str_appendf(&r, " /Im%" PRId32 " %" PRId32 " 0 R", pc->ximages.items[i], pc->ximages.items[i]);
        str_append_cstr(&r, " >>");
    }
    if (extra.len > 0) {
        str_push(&r, ' ');
        str_append(&r, extra);
    }
    str_append_cstr(&r, " >>");
    return r;
}

void tex_pdf_write_obj(TexEngine *E, int32_t n) {
    if (!tex_pdf_writing(E)) return;
    TexPdfObject *o = tex_pdf_obj(E, n);
    if (!o || o->written) return;
    switch (o->kind) {
    case TEX_PDF_OBJ_RAW:
    case TEX_PDF_OBJ_STREAM: {
        if (o->reserved) return;
        Str content = str_from(sv_str(&o->content));
        if (o->from_file) {
            Str path = tex_find_input_file(E, sv_str(&content));
            Str read = read_file(path.len == 0 ? sv_str(&content) : sv_str(&path));
            str_free(&path);
            str_free(&content);
            content = read;
        }
        o = tex_pdf_obj(E, n);
        if (o->kind == TEX_PDF_OBJ_STREAM) {
            Str attr = str_from(sv_str(&o->attr));
            tex_pdf_write_stream(E, n, sv_str(&attr), sv_str(&content), true);
            str_free(&attr);
        } else {
            tex_pdf_write_object_text(E, n, sv_str(&content));
        }
        str_free(&content);
        return;
    }
    case TEX_PDF_OBJ_XFORM: {
        if (o->box == tc_null) return;
        TexPdfContent pc;
        content_init(&pc);
        const int32_t box = o->box;
        pc.page_h = height(box) + depth(box);
        int32_t h = 0, v = height(box);
        if (type(box) == tc_vlist_node) tex_pdf_vlist_out(E, &pc, box, &h, &v);
        else tex_pdf_hlist_out(E, &pc, box, &h, &v);
        end_text(&pc);
        o = tex_pdf_obj(E, n);  // rendering may have made objects
        Str dict = STR_INIT;
        str_append_cstr(&dict, "/Type /XObject /Subtype /Form /BBox [0 0 ");
        len_append(&dict, o->width);
        str_push(&dict, ' ');
        len_append(&dict, o->height + o->depth);
        str_append_cstr(&dict, "] /FormType 1 /Matrix [1 0 0 1 0 0] /Resources ");
        Str res = tex_pdf_resources(E, &pc, sv_str(&o->resources));
        str_append(&dict, sv_str(&res));
        str_free(&res);
        if (o->attr.len > 0) {
            str_push(&dict, ' ');
            str_append(&dict, sv_str(&o->attr));
        }
        tex_pdf_write_stream(E, n, sv_str(&dict), sv_str(&pc.s), true);
        str_free(&dict);
        content_free(&pc);
        tex_flush_node_list(E, box);
        tex_pdf_obj(E, n)->box = tc_null;
        return;
    }
    case TEX_PDF_OBJ_XIMAGE: tex_pdf_write_image(E, n); return;
    default: return;
    }
}

// --- Fonts --------------------------------------------------------------------------------------

void tex_pdf_load_map_file(TexEngine *E, StrView spec) {
    // spec: [+|=|-]file
    char mode = ' ';
    StrView name = spec;
    if (name.len > 0 && (name.ptr[0] == '+' || name.ptr[0] == '=' || name.ptr[0] == '-')) {
        mode = name.ptr[0];
        name = sv_tail(name, 1);
    }
    Str name_own = str_from(name);
    Str path = STR_INIT;
    if (E->resolver) path = tex_resolver_find(E->resolver, sv_str(&name_own), TEX_RESOLVE_OTHER);
    else str_set(&path, sv_str(&name_own));
    Str text = read_file(path.len == 0 ? sv_str(&name_own) : sv_str(&path));
    str_free(&path);
    if (text.len == 0) {
        tex_print_nl_str(E, "pdfTeX warning: cannot open font map file (");
        tex_print_str(E, str_cstr(&name_own));
        tex_print_char(E, ')');
        tex_print_ln(E);
        str_free(&text);
        str_free(&name_own);
        return;
    }
    size_t i = 0;
    Str line = STR_INIT;
    while (i < text.len) {
        size_t e = sv_find_char(sv_str(&text), '\n', i);
        if (e == SV_NPOS) e = text.len;
        str_clear(&line);
        str_push(&line, mode);
        str_append(&line, sv_sub(sv_str(&text), i, e - i));
        tex_pdf_map_line(E, sv_str(&line));
        i = e + 1;
    }
    str_free(&line);
    str_free(&text);
    str_free(&name_own);
}

static void map_skip(StrView line, size_t *i) {
    while (*i < line.len && (line.ptr[*i] == ' ' || line.ptr[*i] == '\t' || line.ptr[*i] == '\r')) (*i)++;
}

static StrView map_word(StrView line, size_t *i) {
    const size_t b = *i;
    while (*i < line.len && line.ptr[*i] != ' ' && line.ptr[*i] != '\t' && line.ptr[*i] != '\r') (*i)++;
    return sv_sub(line, b, *i - b);
}

// atof of a view (std::atof of a std::string: up to its first NUL).
static double sv_atof(StrView v) {
    Str s = str_from(v);
    const double d = atof(str_cstr(&s));
    str_free(&s);
    return d;
}

void tex_pdf_map_line(TexEngine *E, StrView line_in) {
    char mode = line_in.len == 0 ? ' ' : line_in.ptr[0];
    StrView line = sv_tail(line_in, 1);
    if (mode != '+' && mode != '=' && mode != '-' && mode != ' ') {
        line = line_in;
        mode = ' ';
    }
    // tokens: tfm [psname] [flags] ["specials"] [<[enc] [<font]...
    size_t i = 0;
    map_skip(line, &i);
    if (i >= line.len || strchr("%#;*", line.ptr[i])) return;
    TexPdfMapEntry m;
    tex_pdf_map_entry_init(&m);
    str_set(&m.tfm, map_word(line, &i));
    for (;;) {
        map_skip(line, &i);
        if (i >= line.len) break;
        if (line.ptr[i] == '"') {
            const size_t e = sv_find_char(line, '"', i + 1);
            const StrView sp = sv_sub(line, i + 1, (e == SV_NPOS ? line.len : e) - i - 1);
            i = e == SV_NPOS ? line.len : e + 1;
            // "<number> SlantFont", "<number> ExtendFont"
            StrView prev = sv_make("", 0);
            bool have_prev = false;
            for (size_t k = 0; k < sp.len;) {
                while (k < sp.len && sp.ptr[k] == ' ') k++;
                const size_t b = k;
                while (k < sp.len && sp.ptr[k] != ' ') k++;
                if (k > b) {
                    const StrView tok = sv_sub(sp, b, k - b);
                    if (have_prev) {
                        if (sv_eq_cstr(tok, "SlantFont")) m.slant = sv_atof(prev);
                        else if (sv_eq_cstr(tok, "ExtendFont")) m.extend = sv_atof(prev);
                    }
                    prev = tok;
                    have_prev = true;
                }
            }
        } else if (line.ptr[i] == '<') {
            i++;
            bool enc = false;
            if (i < line.len && line.ptr[i] == '<') {
                i++;
            } else if (i < line.len && line.ptr[i] == '[') {
                i++;
                enc = true;
            }
            map_skip(line, &i);
            const StrView fnt = map_word(line, &i);
            if (enc || sv_ends_with(fnt, SV_LIT(".enc"))) str_set(&m.enc_file, fnt);
            else str_set(&m.font_file, fnt);
        } else {
            const StrView w = map_word(line, &i);
            if (m.ps_name.len == 0 && !(w.ptr[0] >= '0' && w.ptr[0] <= '9')) str_set(&m.ps_name, w);
        }
    }
    if (m.ps_name.len == 0) str_set(&m.ps_name, sv_str(&m.tfm));
    if (mode == '-') {
        TexPdfMapEntry old;
        if (strmap_remove(&E->pdf_.map, sv_str(&m.tfm), &old)) tex_pdf_map_entry_free(&old);
        tex_pdf_map_entry_free(&m);
    } else if (mode == '+') {
        if (!strmap_has(&E->pdf_.map, sv_str(&m.tfm))) {
            *(TexPdfMapEntry *)strmap_put(&E->pdf_.map, sv_str(&m.tfm), NULL) = m;
        } else {
            tex_pdf_map_entry_free(&m);
        }
    } else {
        bool added = false;
        TexPdfMapEntry *slot = strmap_put(&E->pdf_.map, sv_str(&m.tfm), &added);
        if (!added) tex_pdf_map_entry_free(slot);
        *slot = m;
    }
}

const TexPdfMapEntry *tex_pdf_map_entry(TexEngine *E, StrView tfm) {
    if (!E->pdf_.map_loaded) {
        E->pdf_.map_loaded = true;
        // a \pdfmapfile without +, =, - given before the first font replaces pdftex.map
        bool replaced = false;
        for (size_t k = 0; k < E->pdf_.map_lines.len; k++) {
            const StrView l = sv_str(&E->pdf_.map_lines.items[k]);
            if (sv_starts_with(l, SV_LIT("file:")) && l.len > 5 && !strchr("+=-", l.ptr[5])) replaced = true;
        }
        if (!replaced) tex_pdf_load_map_file(E, SV_LIT("pdftex.map"));
        // (loading a map file reads lines into the map, never into map_lines)
        for (size_t k = 0; k < E->pdf_.map_lines.len; k++) {
            const StrView l = sv_str(&E->pdf_.map_lines.items[k]);
            if (sv_starts_with(l, SV_LIT("file:"))) tex_pdf_load_map_file(E, sv_tail(l, 5));
            else if (sv_starts_with(l, SV_LIT("line:"))) tex_pdf_map_line(E, sv_tail(l, 5));
        }
        strlist_free(&E->pdf_.map_lines);
        // mep's bundle draws the EC fonts with Latin Modern when nothing
        // else maps them (no cm-super): tools/tex_bundle.py
        if (E->resolver) {
            Str fb = tex_resolver_find(E->resolver, SV_LIT("mep-fallback.map"), TEX_RESOLVE_OTHER);
            const bool has = fb.len > 0;
            str_free(&fb);
            if (has) tex_pdf_load_map_file(E, SV_LIT("+mep-fallback.map"));
        }
    }
    return strmap_get(&E->pdf_.map, tfm);
}

// The charstring `gid` of `info` as a view, if it has one.
static bool t1_charstring(const T1FontInfo *info, StrView name, StrView *out) {
    const int gid = t1_gid_for_name(info, name.ptr, name.len);
    if (gid >= 0 && gid < (int)info->charstrings.len) {
        *out = sv_make((const char *)info->charstrings.items[gid].data, info->charstrings.items[gid].len);
        return true;
    }
    return false;
}

void tex_pdf_write_font(TexEngine *E, TexPdfFont *pf) {
    const int32_t fnt = pf->tex_font;
    const int32_t pf_index = (int32_t)(pf - E->pdf_.fonts.items);
    int fc = 256, lc = -1;
    for (int k = 0; k < 256; k++) {
        if (pf->used[k]) {
            if (k < fc) fc = k;
            if (k > lc) lc = k;
        }
    }
    if (lc < 0) {
        fc = 0;
        lc = 0;
    }
    Str widths = STR_INIT;
    for (int k = fc; k <= lc; k++) {
        numd_append(&widths, tex_pdf_char_width(E, pf_index, k));
        str_append_cstr(&widths, (k - fc) % 16 == 15 ? "\n" : " ");
    }
    const TexPdfMapEntry *m = tex_pdf_map_entry(E, sv_str(&pf->tfm));
    Str base = str_from(m ? sv_str(&m->ps_name) : sv_str(&pf->tfm));
    StrList enc = STRLIST_INIT;
    if (m && m->enc_file.len > 0) {
        Str path = STR_INIT;
        if (E->resolver) path = tex_resolver_find(E->resolver, sv_str(&m->enc_file), TEX_RESOLVE_OTHER);
        else str_set(&path, sv_str(&m->enc_file));
        Str text = read_file(path.len == 0 ? sv_str(&m->enc_file) : sv_str(&path));
        read_encoding(sv_str(&text), &enc);
        str_free(&text);
        str_free(&path);
        if (enc.len == 0) {
            tex_print_nl_str(E, "pdfTeX warning: cannot open encoding file (");
            tex_print_str(E, str_cstr(&m->enc_file));
            tex_print_char(E, ')');
            tex_print_ln(E);
        }
    }
    Str encoding = STR_INIT;
    if (enc.len > 0) {
        str_appendf(&encoding, " /Encoding << /Type /Encoding /Differences [%d", fc);
        for (int k = fc; k <= lc; k++) {
            str_append_cstr(&encoding, " /");
            str_append(&encoding, sv_str(&enc.items[k]));
        }
        str_append_cstr(&encoding, "] >>");
    }
    Str descriptor = STR_INIT;
    StrList code_names = STRLIST_INIT;  // each code's glyph name, for the ToUnicode map
    for (size_t k = 0; k < enc.len; k++) strlist_push(&code_names, sv_str(&enc.items[k]));
    if (m && m->font_file.len > 0 && m->embed) {
        Str path = STR_INIT;
        if (E->resolver) path = tex_resolver_find(E->resolver, sv_str(&m->font_file), TEX_RESOLVE_OTHER);
        else str_set(&path, sv_str(&m->font_file));
        Str data = read_file(path.len == 0 ? sv_str(&m->font_file) : sv_str(&path));
        str_free(&path);
        Type1Parts parts = {STR_INIT, STR_INIT};
        T1FontInfo info;
        t1_font_info_init(&info);
        if (data.len > 0 && split_type1(sv_str(&data), &parts) &&
            t1_init_font(&info, (const unsigned char *)data.ptr, (int)data.len)) {
            if (code_names.len == 0) {
                for (int k = 0; k < 256; k++) {
                    const int gid = info.builtin_encoding[k];
                    if (gid >= 0 && gid < (int)info.glyph_names.len) strlist_push_cstr(&code_names, info.glyph_names.items[gid]);
                    else strlist_push(&code_names, SV_LIT(""));
                }
            }
            // the glyphs used, by name, and the ones seac builds them from
            StrList keep = STRLIST_INIT;
            nameset_insert(&keep, SV_LIT(".notdef"));
            for (int k = fc; k <= lc; k++) {
                if (!pf->used[k]) continue;
                if (enc.len > 0) {
                    nameset_insert(&keep, sv_str(&enc.items[k]));
                } else {
                    const int gid = info.builtin_encoding[k];
                    if (gid >= 0 && gid < (int)info.glyph_names.len)
                        nameset_insert(&keep, sv_from_cstr(info.glyph_names.items[gid]));
                }
            }
            TexInt32Array subrs = ARRAY_INIT;
            {
                // a snapshot of the names, then every name (the seac parts' own Subrs):
                // the second pass meets the names the first one added after the one it is at
                StrList snapshot = STRLIST_INIT;
                for (size_t k = 0; k < keep.len; k++) strlist_push(&snapshot, sv_str(&keep.items[k]));
                for (size_t k = 0; k < snapshot.len; k++) {
                    StrView cs;
                    if (t1_charstring(&info, sv_str(&snapshot.items[k]), &cs)) scan_charstring(cs, &keep, &subrs);
                }
                strlist_free(&snapshot);
                for (size_t k = 0; k < keep.len;) {
                    Str nm = str_from(sv_str(&keep.items[k]));
                    StrView cs;
                    if (t1_charstring(&info, sv_str(&nm), &cs)) scan_charstring(cs, &keep, &subrs);
                    k = nameset_lower(&keep, sv_str(&nm)) + 1;  // on from this name: std::set's iterator
                    str_free(&nm);
                }
            }
            TexInt32Array work = ARRAY_INIT;
            for (size_t k = 0; k < subrs.len; k++) array_push(&work, subrs.items[k]);
            while (work.len > 0) {
                const int32_t k = array_pop(&work);
                if (k < 0 || k >= (int32_t)info.subrs.len) continue;
                TexInt32Array more = ARRAY_INIT;
                StrList unused = STRLIST_INIT;
                scan_charstring(sv_make((const char *)info.subrs.items[k].data, info.subrs.items[k].len), &unused, &more);
                for (size_t j = 0; j < more.len; j++) {
                    if (intset_insert(&subrs, more.items[j])) array_push(&work, more.items[j]);
                }
                array_free(&more);
                strlist_free(&unused);
            }
            array_free(&work);
            Str plain = eexec(sv_str(&parts.binary), false);
            int len_iv = 4;
            const size_t li = sv_find(sv_str(&plain), SV_LIT("/lenIV"), 0);
            if (li != SV_NPOS) len_iv = atoi(str_cstr(&plain) + li + 6);
            Str sub = subset_type1_private(sv_str(&plain), &keep, &subrs, len_iv);
            Str binary = eexec(sv_str(&sub), true);
            str_free(&sub);
            str_free(&plain);
            array_free(&subrs);
            // the subset's tag: six letters from the glyphs it has
            Str names = STR_INIT;
            for (size_t k = 0; k < keep.len; k++) {
                str_append(&names, sv_str(&keep.items[k]));
                str_push(&names, ' ');
            }
            str_append(&names, sv_str(&base));
            unsigned char md5[16];
            pdfcrypt_md5(sv_str(&names), md5);
            str_free(&names);
            Str tagged = STR_INIT;
            for (size_t k = 0; k < 6; k++) str_push(&tagged, (char)('A' + md5[k] % 26));
            str_push(&tagged, '+');
            str_append(&tagged, sv_str(&base));
            str_free(&base);
            base = tagged;
            const int32_t file_obj = tex_pdf_new_obj(E, TEX_PDF_OBJ_OTHER);
            const int32_t desc_obj = tex_pdf_new_obj(E, TEX_PDF_OBJ_OTHER);
            Str fdict = STR_INIT;
            str_appendf(&fdict, "/Length1 %zu /Length2 %zu /Length3 0", parts.clear.len, binary.len);
            Str fdata = str_from(sv_str(&parts.clear));
            str_append(&fdata, sv_str(&binary));
            tex_pdf_write_stream(E, file_obj, sv_str(&fdict), sv_str(&fdata), true);
            str_free(&fdict);
            str_free(&fdata);
            str_free(&binary);
            Str bbox = find_cleartext(sv_str(&parts.clear), "/FontBBox");
            double bb[4] = {0, 0, 0, 0};
            size_t nbb = 0;
            for (size_t k = 0; k < bbox.len;) {
                while (k < bbox.len && bbox.ptr[k] == ' ') k++;
                const size_t b = k;
                while (k < bbox.len && bbox.ptr[k] != ' ') k++;
                if (k > b) {
                    const double val = sv_atof(sv_sub(sv_str(&bbox), b, k - b));
                    if (nbb < 4) bb[nbb] = val;
                    nbb++;
                }
            }
            str_free(&bbox);
            Str italic_s = find_cleartext(sv_str(&parts.clear), "/ItalicAngle");
            const double italic = atof(str_cstr(&italic_s));
            str_free(&italic_s);
            const double xh = (double)TEX_AT(E, font_info, tc_x_height_code + TEX_AT(E, param_base, fnt)).int_ * 1000.0 /
                              TEX_AT(E, font_size, fnt);
            Str desc = STR_INIT;
            str_append_cstr(&desc, "<< /Type /FontDescriptor /FontName /");
            str_append(&desc, sv_str(&base));
            str_append_cstr(&desc, " /Flags 4 /FontBBox [");
            numd_append(&desc, bb[0]);
            str_push(&desc, ' ');
            numd_append(&desc, bb[1]);
            str_push(&desc, ' ');
            numd_append(&desc, bb[2]);
            str_push(&desc, ' ');
            numd_append(&desc, bb[3]);
            str_append_cstr(&desc, "] /Ascent ");
            numd_append(&desc, bb[3]);
            str_append_cstr(&desc, " /CapHeight ");
            numd_append(&desc, bb[3]);
            str_append_cstr(&desc, " /Descent ");
            numd_append(&desc, bb[1]);
            str_append_cstr(&desc, " /ItalicAngle ");
            numd_append(&desc, italic);
            str_append_cstr(&desc, " /StemV 80 /XHeight ");
            numd_append(&desc, xh);
            str_append_cstr(&desc, " /CharSet (");
            for (size_t k = 0; k < keep.len; k++) {
                if (sv_eq_cstr(sv_str(&keep.items[k]), ".notdef")) continue;
                str_push(&desc, '/');
                str_append(&desc, sv_str(&keep.items[k]));
            }
            str_appendf(&desc, ") /FontFile %" PRId32 " 0 R >>", file_obj);
            tex_pdf_write_object_text(E, desc_obj, sv_str(&desc));
            str_free(&desc);
            str_appendf(&descriptor, " /FontDescriptor %" PRId32 " 0 R", desc_obj);
            strlist_free(&keep);
        } else {
            tex_print_nl_str(E, "pdfTeX warning: cannot open Type 1 font file for reading (");
            tex_print_str(E, str_cstr(&m->font_file));
            tex_print_char(E, ')');
            tex_print_ln(E);
        }
        t1_font_info_free(&info);
        str_free(&parts.clear);
        str_free(&parts.binary);
        str_free(&data);
    } else if (!m) {
        tex_print_nl_str(E, "pdfTeX warning: no mapping for font ");
        tex_print_str(E, str_cstr(&pf->tfm));
        tex_print_str(E, " (it is not embedded)");
        tex_print_ln(E);
    }
    Str to_unicode = STR_INIT;
    if (int_par(tc_pdf_gen_tounicode_code) > 0) to_unicode = tex_pdf_write_to_unicode(E, pf, &code_names);
    Str body = STR_INIT;
    str_append_cstr(&body, "<< /Type /Font /Subtype /Type1 /BaseFont /");
    str_append(&body, sv_str(&base));
    str_appendf(&body, " /FirstChar %d /LastChar %d /Widths [", fc, lc);
    str_append(&body, sv_str(&widths));
    str_push(&body, ']');
    str_append(&body, sv_str(&descriptor));
    str_append(&body, sv_str(&encoding));
    str_append(&body, sv_str(&to_unicode));
    str_append_cstr(&body, " >>");
    tex_pdf_write_object_text(E, pf->obj, sv_str(&body));
    str_free(&body);
    str_free(&to_unicode);
    strlist_free(&code_names);
    str_free(&descriptor);
    str_free(&encoding);
    strlist_free(&enc);
    str_free(&base);
    str_free(&widths);
}

// One code's text as UTF-16 hex (four digits a unit), or "" if nothing says it.
static bool unicode_hex_of(const TexPdfFont *pf, StrView name, const StrMap *table, Str *out) {
    // this font's own reading of the name first
    Str key = STR_INIT;
    str_append_cstr(&key, "tfm:");
    str_append(&key, sv_str(&pf->tfm));
    str_push(&key, '/');
    str_append(&key, name);
    const Str *found = strmap_get(table, sv_str(&key));
    str_free(&key);
    if (!found) found = strmap_get(table, name);
    StrView v;
    if (found) {
        v = sv_str(found);
    } else if (name.len >= 7 && sv_starts_with(name, SV_LIT("uni"))) {
        v = sv_tail(name, 3);
    } else if (name.len >= 5 && name.len <= 7 && name.ptr[0] == 'u') {
        v = sv_tail(name, 1);
    } else {
        return false;
    }
    str_clear(out);
    for (size_t k = 0; k < v.len; k++) {
        const char ch = v.ptr[k];
        if (isxdigit((unsigned char)ch)) str_push(out, (char)toupper((unsigned char)ch));
        else if (ch != ' ') return false;
    }
    // UTF-16: four digits a unit; a code point beyond the BMP as a surrogate pair
    if (out->len == 5 || out->len == 6) {
        const unsigned long cp = strtoul(str_cstr(out), NULL, 16) - 0x10000;
        // (written as into a 16-byte buffer, as the C++ was: an out-of-range
        // code, wrapped below 0x10000, comes out cut to 15 digits)
        char buf[48];
        snprintf(buf, sizeof buf, "%04lX%04lX", 0xD800 + (cp >> 10), 0xDC00 + (cp & 0x3FF));
        buf[15] = '\0';
        str_clear(out);
        str_append_cstr(out, buf);
        return true;
    }
    return out->len % 4 == 0;
}

// The text each code stands for, as a ToUnicode CMap (when
// \pdfgentounicode is on): from the \pdfglyphtounicode table (LaTeX loads
// glyphtounicode.tex), where `tfm:<font>/<glyph>` overrides `<glyph>` for
// one font, else from names that say it (uniXXXX, uXXXX[XX]).
// Returns the font dictionary's /ToUnicode entry, or "" if nothing maps.
Str tex_pdf_write_to_unicode(TexEngine *E, const TexPdfFont *pf, const StrList *names) {
    Str cmap = STR_INIT;
    TexInt32Array codes = ARRAY_INIT;
    StrList hex = STRLIST_INIT;
    size_t count = 0;
    // every code the font has (as pdfTeX does), not only the ones used
    Str h = STR_INIT;
    for (int k = 0; k < (int)names->len; k++) {
        const StrView nm = sv_str(&names->items[k]);
        if (nm.len == 0 || sv_eq_cstr(nm, ".notdef")) continue;
        if (unicode_hex_of(pf, nm, &E->pdf_.glyph_to_unicode, &h) && h.len > 0) {
            array_push(&codes, k);
            strlist_push(&hex, sv_str(&h));
            count++;
        }
    }
    str_free(&h);
    if (count == 0) {
        strlist_free(&hex);
        array_free(&codes);
        return cmap;
    }
    str_append_cstr(&cmap,
                    "%!PS-Adobe-3.0 Resource-CMap\n/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
                    "/CIDSystemInfo << /Registry (TeX) /Ordering (");
    str_append(&cmap, sv_str(&pf->tfm));
    str_append_cstr(&cmap, ") /Supplement 0 >> def\n/CMapName /TeX-");
    str_append(&cmap, sv_str(&pf->tfm));
    str_append_cstr(&cmap, "-0 def\n/CMapType 2 def\n1 begincodespacerange\n<00> <FF>\nendcodespacerange\n");
    for (size_t i = 0; i < count; i += 100) {
        const size_t n = count - i < 100 ? count - i : 100;
        str_appendf(&cmap, "%zu beginbfchar\n", n);
        for (size_t k = i; k < i + n; k++) {
            char code[8];
            snprintf(code, sizeof code, "<%02X>", (unsigned)codes.items[k]);
            str_append_cstr(&cmap, code);
            str_append_cstr(&cmap, " <");
            str_append(&cmap, sv_str(&hex.items[k]));
            str_append_cstr(&cmap, ">\n");
        }
        str_append_cstr(&cmap, "endbfchar\n");
    }
    str_append_cstr(&cmap, "endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n");
    strlist_free(&hex);
    array_free(&codes);
    const int32_t obj = tex_pdf_new_obj(E, TEX_PDF_OBJ_OTHER);
    tex_pdf_write_stream(E, obj, SV_LIT(""), sv_str(&cmap), true);
    str_clear(&cmap);
    str_appendf(&cmap, " /ToUnicode %" PRId32 " 0 R", obj);
    return cmap;
}

// --- Pages -------------------------------------------------------------------------------------

Str tex_pdf_toks(TexEngine *E, int32_t loc) {
    const int32_t r = equiv(loc);
    if (r != tc_null) return tex_tokens_to_string(E, link(r));
    Str empty = STR_INIT;
    return empty;
}

void tex_pdf_ship_out(TexEngine *E, int32_t p) {
    if (E->job_name == 0) tex_open_log_file(E);
    tex_pdf_begin_file(E);
    if (E->pdf_.pages_obj == 0) E->pdf_.pages_obj = tex_pdf_new_obj(E, TEX_PDF_OBJ_OTHER);
    TexPdfContent pc;
    content_init(&pc);
    const int32_t page_w = dimen_par(tc_pdf_page_width_code) != 0 ? dimen_par(tc_pdf_page_width_code)
                                                                  : width(p) + 2 * dimen_par(tc_pdf_h_origin_code);
    const int32_t page_h = dimen_par(tc_pdf_page_height_code) != 0
                               ? dimen_par(tc_pdf_page_height_code)
                               : height(p) + depth(p) + 2 * dimen_par(tc_pdf_v_origin_code);
    pc.page_h = page_h;
    pc.links = &E->pdf_.page_links;
    // stacks marked `page` start each page with their current value
    for (size_t k = 0; k < E->pdf_.colorstacks.len; k++) {
        if (E->pdf_.colorstacks.items[k].page_start && E->pdf_.colorstacks.items[k].stack.len > 0)
            tex_pdf_colorstack_emit(E, &pc, (int32_t)k, 0, 0);
    }
    // the box's reference point: the origin plus \hoffset and \voffset, as in DVI output
    int32_t h = dimen_par(tc_pdf_h_origin_code) + dimen_par(tc_h_offset_code),
            v = dimen_par(tc_pdf_v_origin_code) + dimen_par(tc_v_offset_code) + height(p);
    if (type(p) == tc_vlist_node) tex_pdf_vlist_out(E, &pc, p, &h, &v);
    else tex_pdf_hlist_out(E, &pc, p, &h, &v);
    end_text(&pc);
    E->pdf_.total_pages++;
    const int32_t page_obj = tex_pdf_page_object(E, E->pdf_.total_pages);
    const int32_t content_obj = tex_pdf_new_obj(E, TEX_PDF_OBJ_OTHER);
    tex_pdf_write_stream(E, content_obj, SV_LIT(""), sv_str(&pc.s), true);
    Str annots = STR_INIT;
    if (pc.annots.len > 0) {
        str_append_cstr(&annots, " /Annots [");
        for (size_t k = 0; k < pc.annots.len; k++) str_appendf(&annots, "%" PRId32 " 0 R ", pc.annots.items[k]);
        str_append_cstr(&annots, "]");
    }
    Str attr = tex_pdf_toks(E, tc_pdf_page_attr_loc);
    Str page_res = tex_pdf_toks(E, tc_pdf_page_resources_loc);
    Str res = tex_pdf_resources(E, &pc, sv_str(&page_res));
    Str body = STR_INIT;
    str_appendf(&body, "<< /Type /Page /Contents %" PRId32 " 0 R /Resources ", content_obj);
    str_append(&body, sv_str(&res));
    str_append_cstr(&body, " /MediaBox [0 0 ");
    len_append(&body, page_w);
    str_push(&body, ' ');
    len_append(&body, page_h);
    str_appendf(&body, "] /Parent %" PRId32 " 0 R", E->pdf_.pages_obj);
    str_append(&body, sv_str(&annots));
    if (attr.len > 0) {
        str_push(&body, ' ');
        str_append(&body, sv_str(&attr));
    }
    str_append(&body, sv_str(&pc.page_put));
    str_append_cstr(&body, " >>");
    tex_pdf_write_object_text(E, page_obj, sv_str(&body));
    str_free(&body);
    str_free(&res);
    str_free(&page_res);
    str_free(&attr);
    str_free(&annots);
    array_push(&E->pdf_.page_list, page_obj);
    content_free(&pc);
}

int32_t tex_pdf_page_object(TexEngine *E, int32_t pg) {
    const int32_t *known = intmap_get(&E->pdf_.page_objs, ikey(pg));
    if (known) return *known;
    const int32_t n = tex_pdf_new_obj(E, TEX_PDF_OBJ_PAGE);
    *(int32_t *)intmap_put(&E->pdf_.page_objs, ikey(pg), NULL) = n;
    return n;
}

int32_t tex_pdf_font_resource_number(TexEngine *E, int32_t fnt) {
    const int32_t k = tex_pdf_font_index(E, fnt);
    return E->pdf_.fonts.items[k].res;
}

int32_t tex_pdf_font_object(TexEngine *E, int32_t fnt) {
    const int32_t k = tex_pdf_font_index(E, fnt);
    return E->pdf_.fonts.items[k].obj;
}

// --- The end of the job ---------------------------------------------------------------------------

bool tex_pdf_output_used(TexEngine *E) { return E->pdf_.started && E->pdf_.total_pages > 0; }

// The outline tree being built: each outline's |count| children follow it.
typedef struct OutlineTree {
    TexEngine *E;
    TexInt32Array *kids;  // by outline
    int32_t *parent;      // by outline, -1: top level
    TexInt32Array top;
    size_t next;
} OutlineTree;

static void outline_take(OutlineTree *t, int32_t par) {
    const int32_t k = (int32_t)t->next++;
    t->parent[k] = par;
    if (par < 0) array_push(&t->top, k);
    else array_push(&t->kids[par], k);
    const int32_t c = t->E->pdf_.outlines.items[k].count;
    const int32_t n = c < 0 ? -c : c;
    for (int32_t j = 0; j < n && t->next < t->E->pdf_.outlines.len; j++) outline_take(t, k);
}

int32_t tex_pdf_write_outlines(TexEngine *E) {
    const size_t count = E->pdf_.outlines.len;
    if (count == 0) return 0;
    const int32_t root = tex_pdf_new_obj(E, TEX_PDF_OBJ_OUTLINE);
    // Each outline's |count| children follow it; build the tree.
    OutlineTree t;
    t.E = E;
    t.kids = xcalloc(count, sizeof *t.kids);
    t.parent = xmalloc(count * sizeof *t.parent);
    for (size_t k = 0; k < count; k++) t.parent[k] = -1;
    t.top.items = NULL;
    t.top.len = t.top.cap = 0;
    t.next = 0;
    while (t.next < count) outline_take(&t, -1);
    for (size_t k = 0; k < count; k++) {
        const TexPdfOutline *o = &E->pdf_.outlines.items[k];
        const TexInt32Array *sibs = t.parent[k] < 0 ? &t.top : &t.kids[t.parent[k]];
        size_t pos = 0;
        while (pos < sibs->len && sibs->items[pos] != (int32_t)k) pos++;
        Str action = tex_pdf_action(E, sv_str(&o->action));
        o = &E->pdf_.outlines.items[k];
        Str d = STR_INIT;
        str_append_cstr(&d, "<< /Title (");
        str_append(&d, sv_str(&o->title));
        str_append_cstr(&d, ") ");
        str_append(&d, sv_str(&action));
        str_free(&action);
        str_appendf(&d, " /Parent %" PRId32 " 0 R",
                    t.parent[k] < 0 ? root : E->pdf_.outlines.items[t.parent[k]].obj);
        if (pos > 0) str_appendf(&d, " /Prev %" PRId32 " 0 R", E->pdf_.outlines.items[sibs->items[pos - 1]].obj);
        if (pos + 1 < sibs->len) str_appendf(&d, " /Next %" PRId32 " 0 R", E->pdf_.outlines.items[sibs->items[pos + 1]].obj);
        if (t.kids[k].len > 0) {
            str_appendf(&d, " /First %" PRId32 " 0 R /Last %" PRId32 " 0 R /Count %" PRId32,
                        E->pdf_.outlines.items[t.kids[k].items[0]].obj,
                        E->pdf_.outlines.items[t.kids[k].items[t.kids[k].len - 1]].obj, o->count);
        }
        if (o->attr.len > 0) {
            str_push(&d, ' ');
            str_append(&d, sv_str(&o->attr));
        }
        str_append_cstr(&d, " >>");
        tex_pdf_write_object_text(E, o->obj, sv_str(&d));
        str_free(&d);
    }
    Str r = STR_INIT;
    str_appendf(&r, "<< /Type /Outlines /First %" PRId32 " 0 R /Last %" PRId32 " 0 R /Count %zu >>",
                E->pdf_.outlines.items[t.top.items[0]].obj, E->pdf_.outlines.items[t.top.items[t.top.len - 1]].obj,
                t.top.len);
    tex_pdf_write_object_text(E, root, sv_str(&r));
    str_free(&r);
    for (size_t k = 0; k < count; k++) array_free(&t.kids[k]);
    free(t.kids);
    free(t.parent);
    array_free(&t.top);
    return root;
}

void tex_pdf_finish_file(TexEngine *E) {
    if (E->pdf_.total_pages == 0) {
        tex_print_nl_str(E, "No pages of output.");
        return;
    }
    // objects made and not yet written: \pdfobj's, forms never used, fonts
    for (int32_t n = 1; n < E->pdf_.next_obj; n++) {
        const TexPdfObject *o = tex_pdf_obj(E, n);
        if (o && !o->written && (o->kind == TEX_PDF_OBJ_RAW || o->kind == TEX_PDF_OBJ_STREAM)) tex_pdf_write_obj(E, n);
    }
    for (size_t k = 0; k < E->pdf_.fonts.len; k++) tex_pdf_write_font(E, &E->pdf_.fonts.items[k]);
    const int32_t outlines = tex_pdf_write_outlines(E);
    // the page tree: one level
    {
        Str attr = tex_pdf_toks(E, tc_pdf_pages_attr_loc);
        Str body = STR_INIT;
        str_appendf(&body, "<< /Type /Pages /Count %zu /Kids [", E->pdf_.page_list.len);
        for (size_t k = 0; k < E->pdf_.page_list.len; k++) str_appendf(&body, "%" PRId32 " 0 R ", E->pdf_.page_list.items[k]);
        str_push(&body, ']');
        if (attr.len > 0) {
            str_push(&body, ' ');
            str_append(&body, sv_str(&attr));
        }
        str_append_cstr(&body, " >>");
        tex_pdf_write_object_text(E, E->pdf_.pages_obj, sv_str(&body));
        str_free(&body);
        str_free(&attr);
    }
    Str names = str_from(sv_str(&E->pdf_.names));
    if (strmap_len(&E->pdf_.named_dests) > 0) {
        const int32_t dests = tex_pdf_new_obj(E, TEX_PDF_OBJ_OTHER);
        Str arr = STR_INIT;
        size_t *order = strmap_sorted_order(&E->pdf_.named_dests);
        for (size_t k = 0; k < strmap_len(&E->pdf_.named_dests); k++) {
            str_push(&arr, '(');
            str_append(&arr, strmap_key_at(&E->pdf_.named_dests, order[k]));
            str_appendf(&arr, ") %" PRId32 " 0 R\n", *(const int32_t *)strmap_value_at(&E->pdf_.named_dests, order[k]));
        }
        free(order);
        Str body = STR_INIT;
        str_append_cstr(&body, "<< /Names [");
        str_append(&body, sv_str(&arr));
        str_append_cstr(&body, "] >>");
        tex_pdf_write_object_text(E, dests, sv_str(&body));
        str_free(&body);
        str_free(&arr);
        Str nn = STR_INIT;
        str_appendf(&nn, "/Dests %" PRId32 " 0 R ", dests);
        str_append(&nn, sv_str(&names));
        str_free(&names);
        names = nn;
    }
    // objects made by pdf: specials, now that every @name has its number
    // (each body copied first, as the C++ walked a copy of the map: writing
    // one can name more)
    {
        const size_t count = intmap_len(&E->pdf_.special_objs);
        int64_t *keys = intmap_signed_keys(&E->pdf_.special_objs);
        StrList bodies = STRLIST_INIT;
        for (size_t k = 0; k < count; k++)
            strlist_push(&bodies, sv_str((const Str *)intmap_get(&E->pdf_.special_objs, (uint64_t)keys[k])));
        for (size_t k = 0; k < count; k++) {
            Str refs = tex_pdf_special_refs(E, sv_str(&bodies.items[k]));
            tex_pdf_write_object_text(E, (int32_t)keys[k], sv_str(&refs));
            str_free(&refs);
        }
        strlist_free(&bodies);
        free(keys);
    }
    {
        const size_t count = intmap_len(&E->pdf_.special_streams);
        int64_t *keys = intmap_signed_keys(&E->pdf_.special_streams);
        StrList dicts = STRLIST_INIT, datas = STRLIST_INIT;
        for (size_t k = 0; k < count; k++) {
            const TexPdfStream *sd = intmap_get(&E->pdf_.special_streams, (uint64_t)keys[k]);
            strlist_push(&dicts, sv_str(&sd->dict));
            strlist_push(&datas, sv_str(&sd->data));
        }
        for (size_t k = 0; k < count; k++) {
            Str refs = tex_pdf_special_refs(E, sv_str(&dicts.items[k]));
            tex_pdf_write_stream(E, (int32_t)keys[k], sv_str(&refs), sv_str(&datas.items[k]),
                                 sv_find(sv_str(&dicts.items[k]), SV_LIT("/Metadata"), 0) == SV_NPOS);
            str_free(&refs);
        }
        strlist_free(&dicts);
        strlist_free(&datas);
        free(keys);
    }
    const int32_t catalog = E->pdf_.catalog_obj != 0 ? E->pdf_.catalog_obj : tex_pdf_new_obj(E, TEX_PDF_OBJ_OTHER);
    Str cat = STR_INIT;
    str_appendf(&cat, "<< /Type /Catalog /Pages %" PRId32 " 0 R", E->pdf_.pages_obj);
    str_append(&cat, sv_str(&E->pdf_.catalog_extra));
    if (outlines) str_appendf(&cat, " /Outlines %" PRId32 " 0 R", outlines);
    if (names.len > 0) {
        const int32_t nobj = tex_pdf_new_obj(E, TEX_PDF_OBJ_OTHER);
        Str body = STR_INIT;
        str_append_cstr(&body, "<< ");
        str_append(&body, sv_str(&names));
        str_append_cstr(&body, " >>");
        tex_pdf_write_object_text(E, nobj, sv_str(&body));
        str_free(&body);
        str_appendf(&cat, " /Names %" PRId32 " 0 R", nobj);
    }
    str_free(&names);
    if (E->pdf_.catalog_openaction.len > 0) {
        Str a = tex_pdf_action(E, sv_str(&E->pdf_.catalog_openaction));
        str_append_cstr(&cat, " /OpenAction ");
        str_append(&cat, sv_tail(sv_str(&a), 3));
        str_free(&a);
    }
    if (E->pdf_.catalog.len > 0) {
        str_push(&cat, ' ');
        str_append(&cat, sv_str(&E->pdf_.catalog));
    }
    str_append_cstr(&cat, ">>");
    tex_pdf_write_object_text(E, catalog, sv_str(&cat));
    str_free(&cat);
    // the document information dictionary
    const int32_t info = tex_pdf_new_obj(E, TEX_PDF_OBJ_OTHER);
    {
        Str d = STR_INIT;
        str_append_cstr(&d, "<< ");
        const StrView u = sv_str(&E->pdf_.info);
        if (sv_find(u, SV_LIT("/Producer"), 0) == SV_NPOS) str_append_cstr(&d, "/Producer (mep-tex) ");
        if (sv_find(u, SV_LIT("/Creator"), 0) == SV_NPOS) str_append_cstr(&d, "/Creator (TeX) ");
        if (int_par(tc_pdf_info_omit_date_code) <= 0) {
            time_t t;
            bool utc = false;
            const char *e = getenv("SOURCE_DATE_EPOCH");
            if (e && *e) {
                t = (time_t)atoll(e);
                utc = true;
            } else {
                t = time(NULL);
            }
            struct tm tmv;
            memset(&tmv, 0, sizeof tmv);
            if (utc) tex_utc_time(t, &tmv);
            else tex_local_time(t, &tmv);
            char buf[64];
            snprintf(buf, sizeof buf, "D:%04d%02d%02d%02d%02d%02d", tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                     tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
            Str date = str_from_cstr(buf);
            const long off = utc ? 0 : tex_utc_offset(&tmv);
            if (off == 0) {
                str_push(&date, 'Z');
            } else {
                const long a = off < 0 ? -off : off;
                snprintf(buf, sizeof buf, "%c%02ld'%02ld'", off < 0 ? '-' : '+', a / 3600, (a / 60) % 60);
                str_append_cstr(&date, buf);
            }
            if (sv_find(u, SV_LIT("/CreationDate"), 0) == SV_NPOS) {
                str_append_cstr(&d, "/CreationDate (");
                str_append(&d, sv_str(&date));
                str_append_cstr(&d, ") ");
            }
            if (sv_find(u, SV_LIT("/ModDate"), 0) == SV_NPOS) {
                str_append_cstr(&d, "/ModDate (");
                str_append(&d, sv_str(&date));
                str_append_cstr(&d, ") ");
            }
            str_free(&date);
        }
        if (int_par(tc_pdf_suppress_ptex_info_code) <= 0 && sv_find(u, SV_LIT("/Trapped"), 0) == SV_NPOS)
            str_append_cstr(&d, "/Trapped /False ");
        str_append(&d, u);
        str_append(&d, sv_str(&E->pdf_.info_extra));
        str_append_cstr(&d, " >>");
        tex_pdf_write_object_text(E, info, sv_str(&d));
        str_free(&d);
    }
    // every number given out has an object, if only `null`
    for (int32_t n = 1; n < E->pdf_.next_obj; n++) {
        if (n >= (int32_t)E->pdf_.offsets.len || E->pdf_.offsets.items[n] < 0)
            tex_pdf_write_object_text(E, n, SV_LIT("null"));
    }
    const int64_t xref = (int64_t)E->pdf_.out.len;
    str_appendf(&E->pdf_.out, "xref\n0 %" PRId32 "\n0000000000 65535 f \n", E->pdf_.next_obj);
    for (int32_t n = 1; n < E->pdf_.next_obj; n++) {
        char buf[32];
        snprintf(buf, sizeof buf, "%010lld 00000 n \n", (long long)E->pdf_.offsets.items[n]);
        str_append_cstr(&E->pdf_.out, buf);
    }
    Str id = str_from(sv_str(&E->pdf_.trailer_id));
    if (id.len == 0) {
        Str in = STR_INIT;
        str_append(&in, sv_sub(sv_str(&E->pdf_.out), 0, E->pdf_.out.len < 65536 ? E->pdf_.out.len : 65536));
        str_appendf(&in, "%zu", E->pdf_.out.len);
        unsigned char md5[16];
        pdfcrypt_md5(sv_str(&in), md5);
        str_free(&in);
        char hx[33];
        for (int k = 0; k < 16; k++) snprintf(hx + 2 * k, 3, "%02X", md5[k]);
        str_appendf(&id, "[<%s> <%s>]", hx, hx);
    }
    str_appendf(&E->pdf_.out, "trailer\n<< /Size %" PRId32 " /Root %" PRId32 " 0 R /Info %" PRId32 " 0 R /ID ",
                E->pdf_.next_obj, catalog, info);
    str_append(&E->pdf_.out, sv_str(&id));
    if (E->pdf_.trailer.len > 0) {
        str_push(&E->pdf_.out, ' ');
        str_append(&E->pdf_.out, sv_str(&E->pdf_.trailer));
    }
    str_appendf(&E->pdf_.out, " >>\nstartxref\n%" PRId64 "\n%%%%EOF\n", xref);
    str_free(&id);
    // the file: <jobname>.pdf in the output directory
    tex_pack_job_name(E, tex_pool_string(E, ".pdf"));
    Str path = tex_current_file_name(E);
    if (E->opt.output_dir.len > 0 && sv_find_char(sv_str(&path), '/', 0) == SV_NPOS) {
        Str full = str_from(sv_str(&E->opt.output_dir));
        str_push(&full, '/');
        str_append(&full, sv_str(&path));
        str_free(&path);
        path = full;
    }
    FILE *outf = fopen(str_cstr(&path), "wb");
    bool ok = outf != NULL;
    if (outf) {
        if (E->pdf_.out.len > 0 && fwrite(E->pdf_.out.ptr, 1, E->pdf_.out.len, outf) != E->pdf_.out.len) ok = false;
        fclose(outf);  // as the C++ ofstream: a failure when it closes went unnoticed
    }
    if (!ok) {
        tex_print_nl_str(E, "! I can't write on file `");
        tex_print_str(E, str_cstr(&path));
        tex_print_str(E, "'.");
        str_free(&path);
        return;
    }
    tex_print_nl_str(E, "Output written on ");
    tex_print_str(E, str_cstr(&path));
    tex_print_str(E, " (");
    tex_print_int(E, E->pdf_.total_pages);
    tex_print_str(E, E->pdf_.total_pages != 1 ? " pages" : " page");
    tex_print_str(E, ", ");
    tex_print_int(E, (int32_t)E->pdf_.out.len);
    tex_print_str(E, " bytes).");
    str_free(&path);
}

// --- Images: PNG, JPEG, and pages of PDF files ----------------------------------------------------
//
// Every image becomes an XObject drawn into the unit square, so a
// reference scales it to the node's width and height: a bitmap is that
// already, and a PDF page is a form whose /Matrix maps its box there.

typedef enum ImageType { IMAGE_NONE, IMAGE_PNG, IMAGE_JPEG, IMAGE_PDF } ImageType;

static ImageType sniff_image(StrView d) {
    if (d.len >= 8 && memcmp(d.ptr, "\x89PNG\r\n\x1a\n", 8) == 0) return IMAGE_PNG;
    if (d.len >= 3 && byte_at(d, 0) == 0xFF && byte_at(d, 1) == 0xD8) return IMAGE_JPEG;
    if (d.len >= 5) {
        const size_t at = sv_find(d, SV_LIT("%PDF-"), 0);
        if (at != SV_NPOS && at < 1024) return IMAGE_PDF;
    }
    return IMAGE_NONE;
}

// d[i], or 0 past the end (std::string's operator[] gives the 0 at d.size()).
static unsigned char byte_or0(StrView d, size_t i) { return i < d.len ? byte_at(d, i) : 0; }

static uint32_t be32(StrView d, size_t i) {
    return (uint32_t)byte_or0(d, i) << 24 | (uint32_t)byte_or0(d, i + 1) << 16 | (uint32_t)byte_or0(d, i + 2) << 8 |
           (uint32_t)byte_or0(d, i + 3);
}

static uint32_t be16(StrView d, size_t i) { return (uint32_t)byte_or0(d, i) << 8 | (uint32_t)byte_or0(d, i + 1); }

typedef struct JpegInfo {
    int width, height, components, bits;
    double xdpi, ydpi;
    bool adobe;
} JpegInfo;

// Whether d[pos..pos+n) is exactly `s` (std::string::compare(pos, n, s) == 0, pos <= size).
static bool bytes_are(StrView d, size_t pos, const char *s, size_t n) {
    return pos <= d.len && d.len - pos >= n && memcmp(d.ptr + pos, s, n) == 0;
}

static bool read_jpeg_info(StrView d, JpegInfo *info) {
    size_t i = 2;
    while (i + 4 <= d.len) {
        if (byte_at(d, i) != 0xFF) return false;
        const int marker = byte_at(d, i + 1);
        if (marker == 0xD8 || (marker >= 0xD0 && marker <= 0xD7) || marker == 0x01) {
            i += 2;
            continue;
        }
        const size_t len = be16(d, i + 2);
        if (marker == 0xE0 && len >= 14 && bytes_are(d, i + 4, "JFIF\0", 5)) {
            const int units = byte_or0(d, i + 11);
            const double x = be16(d, i + 12), y = be16(d, i + 14);
            if (units == 1) {
                info->xdpi = x;
                info->ydpi = y;
            } else if (units == 2) {
                info->xdpi = x * 2.54;
                info->ydpi = y * 2.54;
            }
        } else if (marker == 0xEE && len >= 12 && bytes_are(d, i + 4, "Adobe", 5)) {
            info->adobe = true;
        } else if ((marker >= 0xC0 && marker <= 0xCF) && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
            if (i + 9 >= d.len) return false;
            info->bits = byte_at(d, i + 4);
            info->height = (int)be16(d, i + 5);
            info->width = (int)be16(d, i + 7);
            info->components = byte_at(d, i + 9);
            return info->width > 0 && info->height > 0;
        }
        i += 2 + len;
    }
    return false;
}

static void jpeg_info_init(JpegInfo *ji) {
    memset(ji, 0, sizeof *ji);
    ji->bits = 8;
}

// A PDF file being included: its bytes stay alive with the parsed document.
typedef struct IncludedPdf {
    Str data;
    PdfDocument doc;
} IncludedPdf;

// The PDF files read so far, by path (IncludedPdf *): a file \pdfximage'd
// again is parsed once, unless it changed. Kept for the process, as the
// C++ kept them.
static StrMap included_pdfs;
static bool included_pdfs_made;

static IncludedPdf *load_pdf(StrView path, StrView data) {
    if (!included_pdfs_made) {
        strmap_init(&included_pdfs, sizeof(IncludedPdf *));
        included_pdfs_made = true;
    }
    IncludedPdf **slot = strmap_get(&included_pdfs, path);
    if (slot && sv_eq(sv_str(&(*slot)->data), data)) return *slot;  // and not changed since
    IncludedPdf *p = xmalloc(sizeof *p);
    p->data = str_from(data);
    pdf_document_init(&p->doc);
    pdf_document_load(&p->doc, (const unsigned char *)p->data.ptr, p->data.len);
    slot = strmap_put(&included_pdfs, path, NULL);
    if (*slot) {
        pdf_document_free(&(*slot)->doc);
        str_free(&(*slot)->data);
        free(*slot);
    }
    *slot = p;
    return p;
}

// What an included page's objects are numbered in this file.
typedef struct Renumber {
    TexEngine *E;
    IntMap numbers;       // old number -> new (int32_t)
    TexInt32Array queue;  // old numbers still to copy
} Renumber;

static int32_t renumber(Renumber *rn, int old) {
    const int32_t *known = intmap_get(&rn->numbers, ikey(old));
    if (known) return *known;
    const int32_t nn = tex_pdf_new_obj(rn->E, TEX_PDF_OBJ_OTHER);
    *(int32_t *)intmap_put(&rn->numbers, ikey(old), NULL) = nn;
    array_push(&rn->queue, old);
    return nn;
}

static void serialize_string(StrView s, Str *out) {
    str_push(out, '<');
    for (size_t k = 0; k < s.len; k++) str_appendf(out, "%02X", (unsigned)(unsigned char)s.ptr[k]);
    str_push(out, '>');
}

static void serialize_name(StrView n, Str *out) {
    str_push(out, '/');
    for (size_t k = 0; k < n.len; k++) {
        const unsigned char c = (unsigned char)n.ptr[k];
        if (c <= 32 || c >= 127 || strchr("#%()/<>[]{}", c)) str_appendf(out, "#%02X", (unsigned)c);
        else str_push(out, (char)c);
    }
}

static void serialize_object(const PdfObj *v, Str *out, Renumber *rn) {
    switch (v->type) {
    case PDF_NULL: str_append_cstr(out, "null"); break;
    case PDF_BOOL: str_append_cstr(out, v->bool_val ? "true" : "false"); break;
    case PDF_INT: str_appendf(out, "%lld", v->int_val); break;
    case PDF_REAL: numd_append(out, v->real_val); break;
    case PDF_STRING: serialize_string(sv_str(&v->str_val), out); break;
    case PDF_NAME: serialize_name(sv_str(&v->str_val), out); break;
    case PDF_ARRAY:
        str_push(out, '[');
        for (size_t k = 0; k < v->array_val.len; k++) {
            serialize_object(&v->array_val.items[k], out, rn);
            str_push(out, ' ');
        }
        str_push(out, ']');
        break;
    case PDF_DICT:
        str_append_cstr(out, "<<");
        for (size_t k = 0; k < v->dict_val.len; k++) {  // in key order, as the C++ std::map was
            serialize_name(sv_str(&v->dict_val.items[k].key), out);
            str_push(out, ' ');
            serialize_object(&v->dict_val.items[k].value, out, rn);
            str_push(out, ' ');
        }
        str_append_cstr(out, ">>");
        break;
    case PDF_REFERENCE: str_appendf(out, "%" PRId32 " 0 R", renumber(rn, v->ref_val.num)); break;
    }
}

// std::clamp(v, lo, hi) for ints.
static int32_t clampi(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : hi < v ? hi : v; }

static int32_t px_to_sp(double px, double dpi) { return (int32_t)llround(px * 4736287.0 / dpi); }

void tex_pdf_read_image_size(TexEngine *E, TexPdfObject *o) {
    o->width = o->height = o->depth = 0;
    o->pages = 1;
    o->image_ok = false;
    Str data = read_file(sv_str(&o->file));
    const StrView d = sv_str(&data);
    const int32_t res = int_par(tc_pdf_image_resolution_code) > 0 ? int_par(tc_pdf_image_resolution_code) : 72;
    switch (sniff_image(d)) {
    case IMAGE_PNG: {
        if (d.len < 33) break;
        const uint32_t w = be32(d, 16), h = be32(d, 20);
        double xdpi = res, ydpi = res;
        // pHYs: pixels per metre
        const size_t ph = sv_find(d, SV_LIT("pHYs"), 0);
        if (ph != SV_NPOS && ph + 13 <= d.len && d.ptr[ph + 12] == 1) {
            const double xp = be32(d, ph + 4), yp = be32(d, ph + 8);
            if (xp > 0 && yp > 0) {
                xdpi = xp * 0.0254;
                ydpi = yp * 0.0254;
            }
        }
        o->width = px_to_sp(w, xdpi);
        o->height = px_to_sp(h, ydpi);
        o->colordepth = byte_at(d, 24);
        o->image_ok = true;
        break;
    }
    case IMAGE_JPEG: {
        JpegInfo ji;
        jpeg_info_init(&ji);
        if (!read_jpeg_info(d, &ji)) break;
        o->width = px_to_sp(ji.width, ji.xdpi > 0 ? ji.xdpi : res);
        o->height = px_to_sp(ji.height, ji.ydpi > 0 ? ji.ydpi : res);
        o->colordepth = ji.bits;
        o->image_ok = true;
        break;
    }
    case IMAGE_PDF: {
        IncludedPdf *pdf = load_pdf(sv_str(&o->file), d);
        o->pages = pdf_document_page_count(&pdf->doc);
        const PdfPage *pg = pdf_document_page(&pdf->doc, clampi(o->page, 1, o->pages > 1 ? o->pages : 1) - 1);
        if (!pg) break;
        const double *b = pg->effective_box;
        double w = b[2] - b[0], h = b[3] - b[1];
        if (pg->rotate == 90 || pg->rotate == 270) {
            const double t = w;
            w = h;
            h = t;
        }
        for (int k = 0; k < 4; k++) o->bbox[k] = (int32_t)llround(b[k] * kSpPerBp);
        o->width = (int32_t)llround(w * kSpPerBp);
        o->height = (int32_t)llround(h * kSpPerBp);
        o->image_ok = true;
        break;
    }
    case IMAGE_NONE:
        break;
    }
    str_free(&data);
    if (!o->image_ok) {
        tex_print_err_str(E, "pdfTeX error (ext1): cannot read image file `");
        tex_print_str(E, str_cstr(&o->file));
        tex_print_str(E, "'");
        tex_set_help(E, 1, "mep-tex reads PNG, JPEG and PDF images.");
        tex_error(E);
    }
}

// A number as the included page's /Matrix and /BBox have it: 8 decimals at most, no -0.
static void real_append(Str *out, double v) {
    char buf[40];
    snprintf(buf, sizeof buf, "%.8f", v);
    size_t n = strlen(buf);
    while (buf[n - 1] == '0') n--;
    if (buf[n - 1] == '.') n--;
    if (n == 2 && buf[0] == '-' && buf[1] == '0') {
        str_push(out, '0');
        return;
    }
    str_append_n(out, buf, n);
}

// A page's content streams, decoded and joined.
static void add_stream(const unsigned char *data, size_t len, const PdfXref *xref, const PdfObj *ref, Str *content) {
    if (!pdf_obj_is_reference(ref)) return;
    PdfObj dict = PDF_OBJ_INIT;
    Str raw = STR_INIT, dec = STR_INIT;
    if (pdf_xref_resolve_stream(data, len, xref, ref->ref_val.num, ref->ref_val.gen, &dict, &raw) &&
        pdffilter_decode_stream(sv_str(&raw), &dict, &dec)) {
        str_append(content, sv_str(&dec));
        str_push(content, '\n');
    }
    pdf_obj_free(&dict);
    str_free(&raw);
    str_free(&dec);
}

static void write_pdf_page(TexEngine *E, int32_t n, IncludedPdf *pdf, int32_t page, int32_t pages, StrView attr) {
    const PdfPage *pg = pdf_document_page(&pdf->doc, clampi(page, 1, pages > 1 ? pages : 1) - 1);
    if (!pg) {
        tex_pdf_write_object_text(E, n, SV_LIT("null"));
        return;
    }
    const unsigned char *data = (const unsigned char *)pdf->data.ptr;
    const size_t len = pdf->data.len;
    const PdfXref *xref = &pdf->doc.xref;
    // the page's content, decoded and joined
    Str content = STR_INIT;
    const PdfObj *contents = pdf_obj_find(&pg->dict, "Contents");
    if (contents) {
        PdfObj cv = PDF_OBJ_INIT;
        pdf_obj_copy(&cv, contents);
        if (pdf_obj_is_reference(&cv)) {
            PdfObj r = PDF_OBJ_INIT;
            pdf_xref_resolve_object(data, len, xref, cv.ref_val.num, cv.ref_val.gen, &r);
            if (pdf_obj_is_array(&r)) pdf_obj_move(&cv, &r);
            pdf_obj_free(&r);
        }
        if (pdf_obj_is_array(&cv)) {
            for (size_t k = 0; k < cv.array_val.len; k++) add_stream(data, len, xref, &cv.array_val.items[k], &content);
        } else {
            add_stream(data, len, xref, &cv, &content);
        }
        pdf_obj_free(&cv);
    }
    // the objects it uses, copied with numbers of this file
    Renumber rn;
    rn.E = E;
    intmap_init(&rn.numbers, sizeof(int32_t));
    rn.queue.items = NULL;
    rn.queue.len = rn.queue.cap = 0;
    Str resources = STR_INIT;
    serialize_object(&pg->resources, &resources, &rn);
    if (pdf_obj_is_null(&pg->resources)) str_set(&resources, SV_LIT("<<>>"));
    const double *b = pg->effective_box;
    const double w = b[2] - b[0], h = b[3] - b[1];
    // the box onto the unit square, turned by the page's /Rotate
    double m[6] = {1 / w, 0, 0, 1 / h, -b[0] / w, -b[1] / h};
    switch (pg->rotate) {
    case 90:
        m[0] = 0;
        m[1] = -1 / w;
        m[2] = 1 / h;
        m[3] = 0;
        m[4] = -b[1] / h;
        m[5] = 1 + b[0] / w;
        break;
    case 180:
        m[0] = -1 / w;
        m[3] = -1 / h;
        m[4] = 1 + b[0] / w;
        m[5] = 1 + b[1] / h;
        break;
    case 270:
        m[0] = 0;
        m[1] = 1 / w;
        m[2] = -1 / h;
        m[3] = 0;
        m[4] = 1 + b[1] / h;
        m[5] = -b[0] / w;
        break;
    default: break;
    }
    Str dict = STR_INIT;
    str_append_cstr(&dict, "/Type /XObject /Subtype /Form /FormType 1 /BBox [");
    for (int k = 0; k < 4; k++) {
        if (k > 0) str_push(&dict, ' ');
        real_append(&dict, b[k]);
    }
    str_append_cstr(&dict, "] /Matrix [");
    for (int k = 0; k < 6; k++) {
        real_append(&dict, m[k]);
        str_push(&dict, ' ');
    }
    str_append_cstr(&dict, "] /Resources ");
    str_append(&dict, sv_str(&resources));
    str_append(&dict, attr);
    tex_pdf_write_stream(E, n, sv_str(&dict), sv_str(&content), true);
    str_free(&dict);
    str_free(&resources);
    str_free(&content);
    while (rn.queue.len > 0) {
        const int old = array_pop(&rn.queue);
        const int32_t nn = *(const int32_t *)intmap_get(&rn.numbers, ikey(old));
        PdfObj sdict = PDF_OBJ_INIT;
        Str raw = STR_INIT;
        if (pdf_xref_resolve_stream(data, len, xref, old, 0, &sdict, &raw)) {
            if (pdf_obj_is_dict(&sdict)) pdf_dict_erase(&sdict, SV_LIT("Length"));
            Str body = STR_INIT;
            serialize_object(&sdict, &body, &rn);
            // the dictionary's own << >> wrap our /Length too
            const StrView inner = sv_sub(sv_str(&body), 2, body.len - 4);
            tex_pdf_write_stream(E, nn, inner, sv_str(&raw), false);
            str_free(&body);
        } else {
            PdfObj v = PDF_OBJ_INIT;
            pdf_xref_resolve_object(data, len, xref, old, 0, &v);
            if (pdf_obj_is_dict(&v)) pdf_dict_erase(&v, SV_LIT("Parent"));
            Str body = STR_INIT;
            serialize_object(&v, &body, &rn);
            tex_pdf_write_object_text(E, nn, sv_str(&body));
            str_free(&body);
            pdf_obj_free(&v);
        }
        pdf_obj_free(&sdict);
        str_free(&raw);
    }
    intmap_free(&rn.numbers);
    array_free(&rn.queue);
}

void tex_pdf_write_image(TexEngine *E, int32_t n) {
    TexPdfObject *o = tex_pdf_obj(E, n);
    if (!o) return;
    o->written = true;
    if (!o->image_ok) {
        tex_pdf_write_object_text(E, n, SV_LIT("null"));
        return;
    }
    Str data = read_file(sv_str(&o->file));
    const StrView d = sv_str(&data);
    Str attr = STR_INIT;
    if (o->attr.len > 0) {
        str_push(&attr, ' ');
        str_append(&attr, sv_str(&o->attr));
    }
    switch (sniff_image(d)) {
    case IMAGE_PNG: {
        int w = 0, h = 0;
        Str err = STR_INIT;
        unsigned char *px = png_decode((const unsigned char *)d.ptr, d.len, &w, &h, &err);
        str_free(&err);
        if (!px) {
            o->image_ok = false;
            tex_pdf_write_object_text(E, n, SV_LIT("null"));
            break;
        }
        const size_t count = (size_t)w * (size_t)h;
        bool gray = true, alpha = false;
        for (size_t k = 0; k < count; k++) {
            const unsigned char *q = px + k * 4;
            if (q[0] != q[1] || q[1] != q[2]) gray = false;
            if (q[3] != 255) alpha = true;
        }
        Str color = STR_INIT, mask = STR_INIT;
        str_reserve(&color, count * (gray ? 1 : 3));
        for (size_t k = 0; k < count; k++) {
            const unsigned char *q = px + k * 4;
            str_push(&color, (char)q[0]);
            if (!gray) {
                str_push(&color, (char)q[1]);
                str_push(&color, (char)q[2]);
            }
            if (alpha) str_push(&mask, (char)q[3]);
        }
        free(px);
        Str dims = STR_INIT;
        str_appendf(&dims, "/Width %d /Height %d /BitsPerComponent 8", w, h);
        Str smask = STR_INIT;
        if (alpha) {
            const int32_t m = tex_pdf_new_obj(E, TEX_PDF_OBJ_OTHER);
            Str md = STR_INIT;
            str_append_cstr(&md, "/Type /XObject /Subtype /Image ");
            str_append(&md, sv_str(&dims));
            str_append_cstr(&md, " /ColorSpace /DeviceGray");
            tex_pdf_write_stream(E, m, sv_str(&md), sv_str(&mask), true);
            str_free(&md);
            str_appendf(&smask, " /SMask %" PRId32 " 0 R", m);
        }
        Str dict = STR_INIT;
        str_append_cstr(&dict, "/Type /XObject /Subtype /Image ");
        str_append(&dict, sv_str(&dims));
        str_append_cstr(&dict, " /ColorSpace ");
        str_append_cstr(&dict, gray ? "/DeviceGray" : "/DeviceRGB");
        str_append(&dict, sv_str(&smask));
        str_append(&dict, sv_str(&attr));
        tex_pdf_write_stream(E, n, sv_str(&dict), sv_str(&color), true);
        str_free(&dict);
        str_free(&smask);
        str_free(&dims);
        str_free(&color);
        str_free(&mask);
        break;
    }
    case IMAGE_JPEG: {
        JpegInfo ji;
        jpeg_info_init(&ji);
        read_jpeg_info(d, &ji);
        const char *cs = ji.components == 1 ? "/DeviceGray" : ji.components == 4 ? "/DeviceCMYK" : "/DeviceRGB";
        Str dict = STR_INIT;
        str_appendf(&dict, "/Type /XObject /Subtype /Image /Width %d /Height %d /BitsPerComponent %d /ColorSpace %s /Filter /DCTDecode",
                    ji.width, ji.height, ji.bits, cs);
        if (ji.components == 4 && ji.adobe) str_append_cstr(&dict, " /Decode [1 0 1 0 1 0 1 0]");
        str_append(&dict, sv_str(&attr));
        tex_pdf_write_stream(E, n, sv_str(&dict), d, false);
        str_free(&dict);
        break;
    }
    case IMAGE_PDF: {
        IncludedPdf *pdf = load_pdf(sv_str(&o->file), d);
        write_pdf_page(E, n, pdf, o->page, o->pages, sv_str(&attr));
        break;
    }
    case IMAGE_NONE:
        tex_pdf_write_object_text(E, n, SV_LIT("null"));
        break;
    }
    str_free(&attr);
    str_free(&data);
}
