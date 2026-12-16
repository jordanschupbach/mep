#include "pdf_font.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "embedded_fonts.h"
#include "gfx/cff.h"
#include "gfx/truetype.h"
#include "gfx/type1.h"
#include "pdf_encodings.h"
#include "pdf_filters.h"

// `obj` itself, or what it references, into `*out`.
static void deref(const unsigned char *data, size_t len, const PdfXref *table, const PdfObj *obj, PdfObj *out) {
    if (!pdf_obj_is_reference(obj)) {
        pdf_obj_copy(out, obj);
        return;
    }
    pdf_xref_resolve_object(data, len, table, obj->ref_val.num, obj->ref_val.gen, out);
}

// `obj` dereferenced, read as a number (`fallback` if it is not one).
static long long deref_int(const unsigned char *data, size_t len, const PdfXref *table, const PdfObj *obj,
                           long long fallback) {
    PdfObj v = PDF_OBJ_INIT;
    deref(data, len, table, obj, &v);
    const long long r = pdf_obj_as_int(&v, fallback);
    pdf_obj_free(&v);
    return r;
}

static double deref_double(const unsigned char *data, size_t len, const PdfXref *table, const PdfObj *obj,
                           double fallback) {
    PdfObj v = PDF_OBJ_INIT;
    deref(data, len, table, obj, &v);
    const double r = pdf_obj_as_double(&v, fallback);
    pdf_obj_free(&v);
    return r;
}

typedef enum Engine { ENGINE_NONE, ENGINE_TRUETYPE, ENGINE_CFF, ENGINE_TYPE1 } Engine;

// -- Standard-14 substitution -----------------------------------------
// Matches a /BaseFont name (subset tag already stripped by the caller)
// against mep's own already-vendored Liberation Sans/Serif/Mono (see
// src/office_font_data*.h) via a family/weight/style heuristic rather
// than an exhaustive alias table -- real-world PDF producers spell
// "Arial Bold"/"Arial,Bold"/"Arial-BoldMT"/etc. too many different ways
// to enumerate, and this heuristic covers all of them uniformly.

static bool contains(StrView haystack_lower, const char *needle) {
    return sv_find(haystack_lower, sv_from_cstr(needle), 0) != SV_NPOS;
}

// Symbol/ZapfDingbats have no Liberation equivalent (custom, non-Latin
// glyph sets) -- returns true so the caller renders no glyphs for them
// (Scoping decision, see pdf_font.h's own top comment) while still
// tracking widths.
static bool is_symbol_font(StrView lower) {
    return contains(lower, "symbol") || contains(lower, "dingbat") || contains(lower, "wingding");
}

static EmbeddedFont pick_standard14_substitute(StrView base_font) {
    Str lower_s = str_from(base_font);
    for (size_t i = 0; i < lower_s.len; ++i) lower_s.ptr[i] = (char)tolower((unsigned char)lower_s.ptr[i]);
    StrView lower = str_view(&lower_s);
    bool bold = contains(lower, "bold");
    bool italic = contains(lower, "italic") || contains(lower, "oblique");

    bool mono = contains(lower, "courier") || contains(lower, "mono") || contains(lower, "consol");
    bool serif = contains(lower, "times") || contains(lower, "serif") || contains(lower, "georgia") ||
                 contains(lower, "cambria") || contains(lower, "garamond") || contains(lower, "minion") ||
                 contains(lower, "roman");
    str_free(&lower_s);

    if (mono) {
        if (bold && italic) return kLiberationMonoBoldItalicBytes;
        if (bold) return kLiberationMonoBoldBytes;
        if (italic) return kLiberationMonoItalicBytes;
        return kLiberationMonoRegularBytes;
    }
    if (serif) {
        if (bold && italic) return kLiberationSerifBoldItalicBytes;
        if (bold) return kLiberationSerifBoldBytes;
        if (italic) return kLiberationSerifItalicBytes;
        return kLiberationSerifRegularBytes;
    }
    // Default: Sans (covers Helvetica/Arial and any unrecognized name --
    // the most common real-world fallback choice).
    if (bold && italic) return kLiberationSansBoldItalicBytes;
    if (bold) return kLiberationSansBoldBytes;
    if (italic) return kLiberationSansItalicBytes;
    return kLiberationSansRegularBytes;
}

static StrView strip_subset_tag(StrView name) {
    // Spec 9.6.4: a subsetted font's BaseFont is prefixed with exactly
    // 6 uppercase letters then '+' (e.g. "IHAIZV+LMRoman12-Bold").
    if (name.len > 7 && name.ptr[6] == '+') {
        bool all_upper = true;
        for (size_t i = 0; i < 6; ++i) {
            if (!isupper((unsigned char)name.ptr[i])) {
                all_upper = false;
                break;
            }
        }
        if (all_upper) return sv_tail(name, 7);
    }
    return name;
}

// Resolves a CFF SID to its glyph-name text -- predefined (see
// pdf_encodings.h) or this font's own custom String INDEX.
static StrView cff_sid_to_name(const CffFontInfo *info, int sid) {
    if (sid < pdfenc_cff_standard_string_count()) {
        const char *s = pdfenc_cff_standard_string(sid);
        return s ? sv_from_cstr(s) : SV_LIT("");
    }
    int custom_index = sid - pdfenc_cff_standard_string_count();
    const unsigned char *p = NULL;
    uint32_t len = 0;
    if (!cff_get_index_item(&info->strings, custom_index, &p, &len)) return SV_LIT("");
    return sv_make((const char *)p, len);
}

// -- UTF-8 / UTF-16BE helpers (PDFIUM_REMOVAL_PLAN.md Phase 11's
// /ToUnicode CMap support, and GetUnicodeText's own simple-font
// fallback encoding) -------------------------------------------------

static void append_utf8(Str *out, uint32_t cp) {
    if (cp <= 0x7F) {
        str_push(out, (char)cp);
    } else if (cp <= 0x7FF) {
        str_push(out, (char)(0xC0 | (cp >> 6)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        str_push(out, (char)(0xE0 | (cp >> 12)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else {
        str_push(out, (char)(0xF0 | (cp >> 18)));
        str_push(out, (char)(0x80 | ((cp >> 12) & 0x3F)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    }
}

typedef ARRAY(uint16_t) U16Array;

// Decodes UTF-16BE bytes (the encoding /ToUnicode destination hex
// strings always use, per spec 9.10.3) to UTF-8, handling surrogate
// pairs for supplementary-plane codepoints.
static Str utf16be_to_utf8(const uint16_t *units, size_t n) {
    Str out = STR_INIT;
    for (size_t i = 0; i < n; ++i) {
        uint32_t cp = units[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n && units[i + 1] >= 0xDC00 && units[i + 1] <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (units[i + 1] - 0xDC00u);
            ++i;
        }
        append_utf8(&out, cp);
    }
    return out;
}

static void bytes_to_utf16_units(StrView be_bytes, U16Array *units) {
    array_clear(units);
    for (size_t i = 0; i + 1 < be_bytes.len; i += 2) {
        array_push(units, (uint16_t)(((unsigned char)be_bytes.ptr[i] << 8) | (unsigned char)be_bytes.ptr[i + 1]));
    }
}

static uint32_t bytes_to_code(StrView bytes) {
    uint32_t v = 0;
    for (size_t i = 0; i < bytes.len; ++i) v = (v << 8) | (unsigned char)bytes.ptr[i];
    return v;
}

// -- Minimal CMap tokenizer (bfchar/bfrange blocks only -- everything
// else in a /ToUnicode CMap program, e.g. the surrounding PostScript
// dict/procset boilerplate, is simply skipped) -- reuses
// pdf_parse_object for hex strings/arrays/numbers, same "bare
// letter-led run = keyword" convention as pdf_content.c's own
// content-stream tokenizer (a small deliberate duplication rather than
// sharing that file's private static code).

static bool is_cmap_ws(unsigned char c) { return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32; }
static bool is_cmap_delim(unsigned char c) {
    switch (c) {
        case '(':
        case ')':
        case '<':
        case '>':
        case '[':
        case ']':
        case '{':
        case '}':
        case '/':
        case '%':
            return true;
        default:
            return false;
    }
}

typedef struct CMapToken {
    bool is_keyword;
    PdfObj operand;
    StrView keyword;  // borrowed from the CMap's bytes
} CMapToken;

static bool next_cmap_token(const unsigned char *data, size_t len, size_t *pos, CMapToken *out) {
    while (true) {
        pdf_skip_ws(data, len, pos);
        if (*pos >= len) return false;
        unsigned char c = data[*pos];
        if (c == '/' || c == '(' || c == '[' || c == '<' || c == '+' || c == '-' || c == '.' || (c >= '0' && c <= '9')) {
            out->is_keyword = false;
            return pdf_parse_object(data, len, pos, &out->operand);
        }
        size_t start = *pos;
        while (*pos < len && !is_cmap_ws(data[*pos]) && !is_cmap_delim(data[*pos])) ++*pos;
        if (*pos == start) {
            ++*pos;  // stray delimiter (e.g. a lone ']'): skip one byte, keep going
            continue;
        }
        out->is_keyword = true;
        out->keyword = sv_make((const char *)data + start, *pos - start);
        return true;
    }
}

struct PdfFont {
    Engine engine;
    // The font program tt_info/cff_info point into: font_bytes (owned,
    // decoded) or a substitute's static data.
    Str font_bytes;
    const unsigned char *font_data;
    size_t font_len;
    TtFontInfo tt_info;
    CffFontInfo cff_info;
    T1FontInfo t1_info;
    double unit_scale;  // font units -> text space (1/1000 em); TrueType: 1.0/unitsPerEm, CFF: its own FontMatrix[0]
    bool skip_glyphs;   // Symbol/ZapfDingbats substitution: track widths, draw nothing
    bool is_composite;

    // Simple-font state (bytes per code 1).
    int code_to_unicode[256];       // -1 if unmapped; TrueType named-encoding path
    int code_to_gid[256];           // >=0 if resolved directly (CFF name->GID, or TrueType symbolic/no-cmap fallback); -1 otherwise
    double code_width[256];         // -1.0 sentinel = not in /Widths, falls back to code_engine_width then missing_width
    double code_engine_width[256];  // -1.0 sentinel = not computed (CFF, or an unmapped code); else the resolved glyph's own advance, in 1/1000-em -- see pdf_font.h's own "use the substitute's own metrics" design note
    double missing_width;
    bool has_missing_width;  // true only if /FontDescriptor /MissingWidth was actually present -- see pdf_font_width's own precedence note

    // Composite-font state (bytes per code 2).
    bool cid_to_gid_identity;
    U16Array cid_to_gid_map;  // only when !cid_to_gid_identity -- CIDFontType2 (TrueType) /CIDToGIDMap stream
    IntMap cff_cid_to_gid;    // int -> int; CIDFontType0 (CFF) only -- see gid_for_cid's own comment
    IntMap cid_width;         // int -> double
    double default_width;

    // /ToUnicode CMap (spec 9.10.3), code -> UTF-8 text (a Str) --
    // independent of the 1-vs-2-byte code split (simple and composite
    // fonts both key this the same way, by whatever raw code value
    // pdf_font_bytes_per_code already extracts). Populated by
    // load_to_unicode; empty if the font dict has no /ToUnicode at all,
    // in which case pdf_font_unicode_text falls back to the
    // encoding-implied code_to_unicode table above (simple fonts only).
    IntMap to_unicode;

    // Type 3 state (spec 9.6.5): glyphs are content streams, not
    // outlines -- pdf_content.c runs them through its own interpreter
    // via pdf_font_type3_char_proc/_matrix/_resources.
    bool is_type3;
    double type3_matrix[6];
    PdfObj type3_resources;  // Null if the font has no /Resources of its own
    IntMap type3_procs;      // code -> decoded /CharProcs stream (a Str)
};

static uint64_t int_key(int v) { return (uint64_t)(int64_t)v; }

PdfFont *pdf_font_new(void) {
    PdfFont *f = (PdfFont *)xcalloc(1, sizeof *f);
    f->engine = ENGINE_NONE;
    str_init(&f->font_bytes);
    memset(&f->tt_info, 0, sizeof f->tt_info);
    f->tt_info.units_per_em = 1000;
    cff_font_info_init(&f->cff_info);
    t1_font_info_init(&f->t1_info);
    f->unit_scale = 0.001;
    for (int i = 0; i < 256; ++i) {
        f->code_to_unicode[i] = -1;
        f->code_to_gid[i] = -1;
        f->code_width[i] = -1.0;
        f->code_engine_width[i] = -1.0;
    }
    f->cid_to_gid_identity = true;
    intmap_init(&f->cff_cid_to_gid, sizeof(int));
    intmap_init(&f->cid_width, sizeof(double));
    f->default_width = 1000;
    intmap_init(&f->to_unicode, sizeof(Str));
    double m[6] = {0.001, 0, 0, 0.001, 0, 0};
    memcpy(f->type3_matrix, m, sizeof m);
    pdf_obj_init(&f->type3_resources);
    intmap_init(&f->type3_procs, sizeof(Str));
    return f;
}

static void free_str_map(IntMap *m) {
    for (size_t i = 0; i < intmap_len(m); ++i) str_free((Str *)intmap_value_at(m, i));
    intmap_free(m);
}

void pdf_font_free(PdfFont *f) {
    if (!f) return;
    str_free(&f->font_bytes);
    cff_font_info_free(&f->cff_info);
    t1_font_info_free(&f->t1_info);
    array_free(&f->cid_to_gid_map);
    intmap_free(&f->cff_cid_to_gid);
    intmap_free(&f->cid_width);
    free_str_map(&f->to_unicode);
    pdf_obj_free(&f->type3_resources);
    free_str_map(&f->type3_procs);
    free(f);
}

// Sets `m[key]` to `value`, freeing whatever Str was there.
static void str_map_set(IntMap *m, uint64_t key, Str value) {
    bool added = false;
    Str *slot = (Str *)intmap_put(m, key, &added);
    if (!added) str_free(slot);
    *slot = value;
}

// **Real bug found and fixed here**: CID -> GID resolution is
// fundamentally different between the 2 composite font subtypes,
// and an earlier version of this function treated them the same
// way (always identity or always the PDF's own /CIDToGIDMap),
// silently producing garbage-or-out-of-range GIDs for every
// CIDFontType0C font -- caught by a live end-to-end render of a
// real Identity-H CIDFontType0C fixture showing a correctly
// positioned/spaced but completely BLANK text run (every glyph
// bitmap nullptr, since the raw CID was being used directly as an
// out-of-range GID into a small subsetted font).
//   - CIDFontType2 (TrueType): /CIDToGIDMap is the PDF's own
//     explicit instruction (an embedded stream, or /Identity) --
//     `cid_to_gid_map`/`cid_to_gid_identity` above, unchanged.
//   - CIDFontType0 (CFF): spec 9.7.4.2 says there is NO
//     /CIDToGIDMap for this subtype at all -- the CID is mapped to
//     a GID via the CFF font's OWN internal charset, which for a
//     CID-keyed CFF font holds CIDs (not SIDs) per GID (spec CFF
//     Annex, same `CffFontInfo.charset` field Phase 9
//     already parses for the non-CID SID case) -- `cff_cid_to_gid`
//     above, built once from that charset by load_composite_font.
static int gid_for_cid(const PdfFont *f, int cid) {
    if (f->engine == ENGINE_CFF) {
        const int *g = (const int *)intmap_get(&f->cff_cid_to_gid, int_key(cid));
        if (g) return *g;
        return cid;  // no charset info at all (predefined charset, vanishingly rare): identity fallback
    }
    if (f->cid_to_gid_identity) return cid;
    if (cid < 0 || (size_t)cid >= f->cid_to_gid_map.len) return 0;
    return f->cid_to_gid_map.items[cid];
}

// What the PDF's own /Encoding entry says, kept separate from any
// implicit default so the engine-specific resolution in
// load_simple_font_engine can apply spec 9.6.6's real precedence: an
// explicit /Differences name wins, then an explicitly named base
// encoding, then -- for an embedded font -- the font program's OWN
// built-in encoding, and only then StandardEncoding (non-symbolic fonts
// and every standard-14 substitute). An earlier version collapsed all
// of that into one "StandardEncoding unless symbolic, else code-as-GID"
// table, which drew nothing (or the wrong glyph) for every "Builtin"-
// encoded font: exactly what dvipdfmx/xdvipdfmx emit for Computer
// Modern math fonts (CMMI/CMSY/CMEX...), whose glyphs live at codes the
// font's own custom encoding defines, not at their GIDs. Caught by a
// live render of a tectonic-produced page whose display math was blank
// apart from the fraction rule.
typedef struct SimpleEncoding {
    bool has_base;  // a named /Encoding, or a dict with /BaseEncoding
    PdfEncBase base;
    Str differences[256];
} SimpleEncoding;

// The PDF's explicit instruction for `code`, or "" if it gave none.
static StrView simple_encoding_explicit(const SimpleEncoding *enc, int code) {
    if (enc->differences[code].len > 0) return str_view(&enc->differences[code]);
    if (enc->has_base) {
        const char *n = pdfenc_encoding_name(enc->base, code);
        if (n) return sv_from_cstr(n);
    }
    return SV_LIT("");
}

static void simple_encoding_free(SimpleEncoding *enc) {
    for (int i = 0; i < 256; ++i) str_free(&enc->differences[i]);
}

static bool base_from_name(SimpleEncoding *enc, StrView n) {
    if (sv_eq_cstr(n, "WinAnsiEncoding"))
        enc->base = PDF_ENC_WIN_ANSI;
    else if (sv_eq_cstr(n, "MacRomanEncoding"))
        enc->base = PDF_ENC_MAC_ROMAN;
    else if (sv_eq_cstr(n, "StandardEncoding") || sv_eq_cstr(n, "MacExpertEncoding"))
        enc->base = PDF_ENC_STANDARD;
    else
        return false;
    return true;
}

static void read_simple_encoding(const unsigned char *doc_data, size_t doc_len, const PdfXref *table,
                                 const PdfObj *encoding_obj, SimpleEncoding *enc) {
    enc->has_base = false;
    enc->base = PDF_ENC_STANDARD;
    for (int i = 0; i < 256; ++i) str_init(&enc->differences[i]);
    if (!encoding_obj) return;
    PdfObj resolved = PDF_OBJ_INIT;
    deref(doc_data, doc_len, table, encoding_obj, &resolved);
    const PdfObj *differences = NULL;
    if (pdf_obj_is_name(&resolved)) {
        enc->has_base = base_from_name(enc, str_view(&resolved.str_val));
    } else if (pdf_obj_is_dict(&resolved)) {
        const PdfObj *be = pdf_obj_find(&resolved, "BaseEncoding");
        if (be) enc->has_base = base_from_name(enc, pdf_obj_as_sv(be, SV_LIT("")));
        differences = pdf_obj_find(&resolved, "Differences");
    }
    if (differences && pdf_obj_is_array(differences)) {
        int cur = 0;
        for (size_t i = 0; i < differences->array_val.len; ++i) {
            const PdfObj *item = &differences->array_val.items[i];
            if (pdf_obj_is_number(item)) {
                cur = (int)pdf_obj_as_int(item, 0);
            } else if (pdf_obj_is_name(item) && cur >= 0 && cur < 256) {
                str_set(&enc->differences[cur], str_view(&item->str_val));
                ++cur;
            }
        }
    }
    pdf_obj_free(&resolved);
}

// Locates the 'CFF ' table inside an OpenType (OTTO) wrapper -- what a
// /FontFile3 with /Subtype /OpenType holds -- so the bare-CFF parser
// can run on it. Returns false if `bytes` isn't an sfnt with a CFF table.
static bool find_open_type_cff_table(const unsigned char *p, size_t size, size_t *off, size_t *len) {
    if (size < 12) return false;
    uint32_t tag = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
    if (tag != 0x4F54544F && tag != 0x00010000 && tag != 0x74727565) return false;  // 'OTTO', 1.0, 'true'
    int num_tables = (p[4] << 8) | p[5];
    for (int i = 0; i < num_tables; ++i) {
        size_t rec = 12 + (size_t)i * 16;
        if (rec + 16 > size) return false;
        if (memcmp(p + rec, "CFF ", 4) == 0) {
            uint32_t o = ((uint32_t)p[rec + 8] << 24) | ((uint32_t)p[rec + 9] << 16) | ((uint32_t)p[rec + 10] << 8) | p[rec + 11];
            uint32_t l = ((uint32_t)p[rec + 12] << 24) | ((uint32_t)p[rec + 13] << 16) | ((uint32_t)p[rec + 14] << 8) | p[rec + 15];
            if (o >= size || l > size - o) return false;
            *off = o;
            *len = l;
            return true;
        }
    }
    return false;
}

static void load_simple_font_widths(PdfFont *f, const unsigned char *doc_data, size_t doc_len, const PdfXref *table,
                                    const PdfObj *font_dict) {
    int first_char = 0;
    const PdfObj *fc = pdf_obj_find(font_dict, "FirstChar");
    // Dereferenced like every other entry here: pdfeTeX writes even
    // /FirstChar as an indirect object for some fonts (the NixOS paper's
    // CMSS9/CMSS8/CMSSI9 have `/FirstChar 140 0 R`). Read raw it was 0,
    // which shifted the whole /Widths table by dozens of codes -- every
    // glyph in those fonts got a neighbour's width, and words set in them
    // came out scrambled ("PATH" as "AP TH", "config" as "congfix").
    if (fc) first_char = (int)deref_int(doc_data, doc_len, table, fc, 0);
    // **Real bug found and fixed here**: /Widths is virtually always an
    // indirect reference in real-world PDFs (confirmed via
    // test/pdf_fixtures/tectonic_test.pdf's own font objects) -- the
    // same class of bug already found and fixed for /Resources back in
    // Phase 8 (pdf_document.cpp), recurring here because this function
    // read the raw dict entry without dereferencing it. Caught by a
    // live end-to-end render: every glyph advanced by 0 (silently
    // falling through to code_engine_width or missing_width instead of
    // the PDF's own real per-glyph widths), producing severely
    // overlapping text -- not a crash, another instance of this
    // codebase's broader lesson that an un-dereferenced indirect
    // reference tends to fail silently (pdf_obj_find/pdf_obj_is_array simply return
    // false/empty on a bare Reference object) rather than loudly.
    const PdfObj *widths_entry = pdf_obj_find(font_dict, "Widths");
    PdfObj widths = PDF_OBJ_INIT;
    if (widths_entry) deref(doc_data, doc_len, table, widths_entry, &widths);
    if (pdf_obj_is_array(&widths)) {
        for (size_t i = 0; i < widths.array_val.len; ++i) {
            // first_char + i as the int add wraps, without the overflow.
            int code = (int)((unsigned)first_char + (unsigned)i);
            if (code < 0 || code > 255) continue;
            // Each element is dereferenced too, not just the array: the
            // spec allows any of them to be an indirect reference, and
            // pdfeTeX writes repeated widths that way -- the NixOS paper
            // (SIGPLAN 2008) has `/Widths [... 722 217 0 R 217 0 R ...]`
            // for B, C and R. A raw Reference reads as 0, so every
            // glyph after an "R" on a line was placed one R too far left,
            // overlapping it -- "RPM" sorted into visual order as "PR M".
            f->code_width[code] = deref_double(doc_data, doc_len, table, &widths.array_val.items[i], 0.0);
        }
    }
    pdf_obj_free(&widths);
    // Note: FontDescriptor is resolved by the caller (load_simple_font_engine
    // already derefs it for the engine/symbolic lookup) -- MissingWidth
    // itself is read there too, to avoid re-deriving the same
    // dereferenced dict a second time here.
}

// Resolves `ref` (a stream reference) and filter-decodes it into *decoded.
static bool load_stream(const unsigned char *doc_data, size_t doc_len, const PdfXref *table, const PdfObj *ref,
                        Str *decoded) {
    if (!ref || !pdf_obj_is_reference(ref)) return false;
    PdfObj stream_dict = PDF_OBJ_INIT;
    Str raw = STR_INIT;
    bool ok = pdf_xref_resolve_stream(doc_data, doc_len, table, ref->ref_val.num, ref->ref_val.gen, &stream_dict, &raw) &&
              pdffilter_decode_stream(str_view(&raw), &stream_dict, decoded);
    str_free(&raw);
    pdf_obj_free(&stream_dict);
    return ok;
}

// Makes `*bytes` the font program the engines point into.
static void take_font_bytes(PdfFont *f, Str *bytes) {
    str_free(&f->font_bytes);
    f->font_bytes = *bytes;
    str_init(bytes);
    f->font_data = (const unsigned char *)f->font_bytes.ptr;
    f->font_len = f->font_bytes.len;
}

static bool init_truetype(PdfFont *f, const unsigned char *data, size_t len) {
    if (!tt_init_font(&f->tt_info, data, (int)len, 0)) return false;
    f->engine = ENGINE_TRUETYPE;
    f->unit_scale = f->tt_info.units_per_em > 0 ? 1.0 / f->tt_info.units_per_em : 0.001;
    return true;
}

// The glyph name -> GID map of a non-CID CFF font (first GID wins).
static int cff_gid_for_name(const StrMap *name_to_gid, StrView n) {
    const int *g = (const int *)strmap_get(name_to_gid, n);
    return g ? *g : -1;
}

static void load_simple_font_engine(PdfFont *f, const unsigned char *doc_data, size_t doc_len, const PdfXref *table,
                                    const PdfObj *font_dict) {
    const PdfObj *descriptor_ref = pdf_obj_find(font_dict, "FontDescriptor");
    PdfObj descriptor = PDF_OBJ_INIT;
    if (descriptor_ref) deref(doc_data, doc_len, table, descriptor_ref, &descriptor);

    // The FontDescriptor's Symbolic flag (bit 3, value 0x4) only decides
    // whether StandardEncoding is an acceptable last-resort default for
    // a code the PDF and the font program itself both say nothing about
    // (spec 9.6.6.2); everything else below is driven by what the
    // /Encoding entry and the embedded font actually contain.
    bool symbolic = false;
    const PdfObj *flags = pdf_obj_find(&descriptor, "Flags");
    if (flags) symbolic = (deref_int(doc_data, doc_len, table, flags, 0) & 0x4) != 0;
    const PdfObj *mw = pdf_obj_find(&descriptor, "MissingWidth");
    if (mw) {
        f->missing_width = deref_double(doc_data, doc_len, table, mw, 0.0);
        f->has_missing_width = true;
    }

    // Embedded font program, by descriptor key: /FontFile2 (TrueType),
    // /FontFile3 (bare CFF, or an OpenType wrapper around either), or
    // /FontFile (Type 1 -- what pdflatex/dvips embed for everything,
    // previously unsupported entirely and silently substituted).
    Str decoded = STR_INIT;
    if (load_stream(doc_data, doc_len, table, pdf_obj_find(&descriptor, "FontFile2"), &decoded)) {
        take_font_bytes(f, &decoded);
        init_truetype(f, f->font_data, f->font_len);
    }
    if (f->engine == ENGINE_NONE && load_stream(doc_data, doc_len, table, pdf_obj_find(&descriptor, "FontFile3"), &decoded)) {
        take_font_bytes(f, &decoded);
        size_t cff_off = 0, cff_len = f->font_len;
        bool is_sfnt = find_open_type_cff_table(f->font_data, f->font_len, &cff_off, &cff_len);
        if (cff_init_font(&f->cff_info, f->font_data + cff_off, (int)cff_len)) {
            f->engine = ENGINE_CFF;
            f->unit_scale = f->cff_info.font_matrix[0];
        } else if (!is_sfnt) {
            init_truetype(f, f->font_data, f->font_len);  // glyf-flavored OpenType mislabeled as FontFile3
        }
    }
    if (f->engine == ENGINE_NONE && load_stream(doc_data, doc_len, table, pdf_obj_find(&descriptor, "FontFile"), &decoded)) {
        if (t1_init_font(&f->t1_info, (const unsigned char *)decoded.ptr, (int)decoded.len)) {
            f->engine = ENGINE_TYPE1;  // t1_info copies what it needs; `decoded` need not outlive this
            f->unit_scale = f->t1_info.font_matrix[0];
        }
    }
    str_free(&decoded);
    bool embedded = f->engine != ENGINE_NONE;

    if (f->engine == ENGINE_NONE) {
        // No (usable) embedded font program: standard-14 substitution.
        StrView base_font = SV_LIT("");
        const PdfObj *bf = pdf_obj_find(font_dict, "BaseFont");
        if (bf) base_font = strip_subset_tag(pdf_obj_as_sv(bf, SV_LIT("")));
        Str lower = str_from(base_font);
        for (size_t i = 0; i < lower.len; ++i) lower.ptr[i] = (char)tolower((unsigned char)lower.ptr[i]);
        f->skip_glyphs = is_symbol_font(str_view(&lower));
        str_free(&lower);
        if (!f->skip_glyphs) {
            EmbeddedFont sub = pick_standard14_substitute(base_font);
            str_free(&f->font_bytes);
            f->font_data = sub.data;
            f->font_len = sub.size;
            init_truetype(f, f->font_data, f->font_len);
        }
    }

    SimpleEncoding enc;
    read_simple_encoding(doc_data, doc_len, table, pdf_obj_find(font_dict, "Encoding"), &enc);
    // StandardEncoding as the last resort: always for a substitute (its
    // glyphs are only reachable by name), and for a non-symbolic
    // embedded font (spec 9.6.6.2's default).
    bool standard_fallback = !embedded || !symbolic;

    if (f->engine == ENGINE_CFF) {
        // Name -> GID once (charset walk), rather than per code.
        StrMap name_to_gid;
        strmap_init(&name_to_gid, sizeof(int));
        const CffFontInfo *ci = &f->cff_info;
        if (!ci->is_cid) {
            for (int gid = 1; gid < ci->num_glyphs; ++gid) {
                int sid = gid < (int)ci->charset.len ? ci->charset.items[gid] : ((ci->charset.len == 0) ? gid : 0);
                StrView n = cff_sid_to_name(ci, sid);
                if (n.len > 0) {
                    bool added = false;
                    int *slot = (int *)strmap_put(&name_to_gid, n, &added);
                    if (added) *slot = gid;
                }
            }
        }
        for (int c = 0; c < 256; ++c) {
            StrView name = simple_encoding_explicit(&enc, c);
            int gid = name.len == 0 ? -1 : cff_gid_for_name(&name_to_gid, name);
            if (gid < 0) {
                int builtin = cff_builtin_encoding_gid(ci, c);
                if (builtin >= 0) {
                    gid = builtin;
                    if (name.len == 0) {
                        int sid = builtin < (int)ci->charset.len ? ci->charset.items[builtin] : 0;
                        name = cff_sid_to_name(ci, sid);
                    }
                }
            }
            if (gid < 0 && name.len == 0) {
                const char *n = standard_fallback ? pdfenc_encoding_name(PDF_ENC_STANDARD, c) : NULL;
                name = n ? sv_from_cstr(n) : SV_LIT("");
                if (name.len > 0) gid = cff_gid_for_name(&name_to_gid, name);
            }
            f->code_to_gid[c] = gid;
            if (name.len > 0) {
                int unicode = pdfenc_glyph_name_to_unicode(name);
                if (unicode >= 0) f->code_to_unicode[c] = unicode;
            }
        }
        strmap_free(&name_to_gid);
    } else if (f->engine == ENGINE_TYPE1) {
        const T1FontInfo *ti = &f->t1_info;
        for (int c = 0; c < 256; ++c) {
            StrView name = simple_encoding_explicit(&enc, c);
            int gid = name.len == 0 ? -1 : t1_gid_for_name(ti, name.ptr, name.len);
            if (gid < 0 && ti->builtin_encoding[c] >= 0) {
                gid = ti->builtin_encoding[c];
                if (name.len == 0) name = sv_from_cstr(ti->glyph_names.items[gid]);
            }
            if (gid < 0 && name.len == 0) {
                const char *n = standard_fallback ? pdfenc_encoding_name(PDF_ENC_STANDARD, c) : NULL;
                name = n ? sv_from_cstr(n) : SV_LIT("");
                if (name.len > 0) gid = t1_gid_for_name(ti, name.ptr, name.len);
            }
            f->code_to_gid[c] = gid;
            if (name.len > 0) {
                int unicode = pdfenc_glyph_name_to_unicode(name);
                if (unicode >= 0) f->code_to_unicode[c] = unicode;
            }
            if (gid >= 0) {
                double adv = t1_get_glyph_advance(ti, gid);
                if (adv > 0) f->code_engine_width[c] = adv * f->unit_scale * 1000.0;
            }
        }
    } else if (f->engine == ENGINE_TRUETYPE) {
        const TtFontInfo *tt = &f->tt_info;
        bool has_cmap = tt->cmap_format != 0;
        for (int c = 0; c < 256; ++c) {
            StrView name = simple_encoding_explicit(&enc, c);
            if (name.len == 0) {
                const char *n = standard_fallback ? pdfenc_encoding_name(PDF_ENC_STANDARD, c) : NULL;
                name = n ? sv_from_cstr(n) : SV_LIT("");
            }
            int gid = 0;
            if (name.len > 0) {
                int unicode = pdfenc_glyph_name_to_unicode(name);
                if (unicode >= 0) {
                    f->code_to_unicode[c] = unicode;
                    gid = tt_find_glyph_index(tt, unicode);
                }
            }
            if (gid == 0 && embedded && has_cmap) {
                // Symbolic-font convention (spec 9.6.6.4): a (3,0) cmap
                // keyed by 0xF000+code, or plain code.
                gid = tt_find_glyph_index(tt, 0xF000 + c);
                if (gid == 0) gid = tt_find_glyph_index(tt, c);
            }
            if (gid == 0 && embedded && !has_cmap) gid = c;  // cmap-less subset font: code IS the glyph index
            if (gid > 0 || (embedded && !has_cmap)) {
                f->code_to_gid[c] = gid;
                int advance = 0, lsb = 0;
                tt_get_glyph_h_metrics(tt, gid, &advance, &lsb);
                if (advance > 0) f->code_engine_width[c] = (double)advance * f->unit_scale * 1000.0;
            }
        }
    }
    simple_encoding_free(&enc);
    pdf_obj_free(&descriptor);

    load_simple_font_widths(f, doc_data, doc_len, table, font_dict);
}

// Type 3 (spec 9.6.5): no outline engine at all -- /CharProcs are
// content streams pdf_content.c executes per glyph, in the glyph
// space /FontMatrix maps to text space. Widths (/Widths) are in that
// same glyph space, so GetWidth converts them through the matrix.
// Previously these fonts (matplotlib's default PDF output, pdflatex with
// bitmap PK fonts, many scanned/OCR'd documents) fell through to a
// Liberation substitute keyed by /Differences names -- passable for
// plain Latin text, blank or wrong for anything else.
static void load_type3_font(PdfFont *f, const unsigned char *doc_data, size_t doc_len, const PdfXref *table,
                            const PdfObj *font_dict) {
    f->is_type3 = true;
    const PdfObj *fm = pdf_obj_find(font_dict, "FontMatrix");
    if (fm) {
        PdfObj m = PDF_OBJ_INIT;
        deref(doc_data, doc_len, table, fm, &m);
        if (pdf_obj_is_array(&m) && m.array_val.len == 6) {
            for (size_t k = 0; k < 6; ++k) f->type3_matrix[k] = pdf_obj_as_double(&m.array_val.items[k], 0.0);
        }
        pdf_obj_free(&m);
    }
    const PdfObj *r = pdf_obj_find(font_dict, "Resources");
    if (r) deref(doc_data, doc_len, table, r, &f->type3_resources);

    const PdfObj *descriptor_ref = pdf_obj_find(font_dict, "FontDescriptor");
    PdfObj descriptor = PDF_OBJ_INIT;
    if (descriptor_ref) deref(doc_data, doc_len, table, descriptor_ref, &descriptor);
    const PdfObj *mw = pdf_obj_find(&descriptor, "MissingWidth");
    if (mw) {
        f->missing_width = deref_double(doc_data, doc_len, table, mw, 0.0);
        f->has_missing_width = true;
    }
    pdf_obj_free(&descriptor);

    PdfObj procs = PDF_OBJ_INIT;
    const PdfObj *cp = pdf_obj_find(font_dict, "CharProcs");
    if (cp) deref(doc_data, doc_len, table, cp, &procs);
    SimpleEncoding enc;
    read_simple_encoding(doc_data, doc_len, table, pdf_obj_find(font_dict, "Encoding"), &enc);
    for (int c = 0; c < 256; ++c) {
        StrView name = simple_encoding_explicit(&enc, c);
        if (name.len == 0) continue;
        // A name that provably spells its own character code is read
        // that way FIRST, before the name table is consulted at all.
        //
        // Order matters because the table's fallbacks are speculative
        // while this is not. TeX's size-variant rule strips a trailing
        // 1-4 ("parenleft1" is a parenleft), and base-36 glyph names
        // collide with it head-on: /D1 /D2 /D3 /D4 are codes 109-112,
        // i.e. m n o p, and stripping the digit resolved all four to the
        // letter "D". A page of one book came out as "self-cDDtaiDed
        // textb D Dk DD real algebra" -- and because the name resolved
        // to *something*, the code reading below never ran to correct
        // it.
        int unicode = -1;
        if (pdfenc_glyph_name_encodes_code(name, c)) {
            const char *std_name = pdfenc_encoding_name(PDF_ENC_STANDARD, c);
            if (std_name) unicode = pdfenc_glyph_name_to_unicode(sv_from_cstr(std_name));
        }
        if (unicode < 0) unicode = pdfenc_glyph_name_to_unicode(name);
        if (unicode < 0) {
            // A glyph name that says nothing. dvips-style Type 3 bitmap
            // fonts -- what a TeX document from before outline fonts
            // looks like -- name every glyph `/aNN` where NN *is* the
            // character code, so the name carries no information the
            // code does not already have. Reading the code through
            // StandardEncoding is then the only available reading, and
            // it is the right one: these fonts are bitmaps of ordinary
            // text fonts laid out on ordinary text codes.
            //
            // Only for names that provably spell the code itself
            // (pdfenc_glyph_name_encodes_code).
            // A real but unlisted name like `/sq`, a square, means
            // something specific, and reading its code as a letter would
            // invent text the page does not contain.
            //
            // Without this such a page extracted as nothing at all --
            // one book's bibliography pages came back with three
            // characters between them, while poppler, which applies the
            // same fallback, read them in full.
            if (pdfenc_glyph_name_encodes_code(name, c)) {
                const char *std_name = pdfenc_encoding_name(PDF_ENC_STANDARD, c);
                if (std_name) unicode = pdfenc_glyph_name_to_unicode(sv_from_cstr(std_name));
            }
        }
        if (unicode >= 0) f->code_to_unicode[c] = unicode;
        const PdfObj *proc = pdf_obj_is_dict(&procs) ? pdf_obj_find_sv(&procs, name) : NULL;
        if (!proc || !pdf_obj_is_reference(proc)) continue;
        Str decoded = STR_INIT;
        if (load_stream(doc_data, doc_len, table, proc, &decoded)) {
            str_map_set(&f->type3_procs, (uint64_t)(uint32_t)c, decoded);
        } else {
            str_free(&decoded);
        }
    }
    simple_encoding_free(&enc);
    pdf_obj_free(&procs);
    load_simple_font_widths(f, doc_data, doc_len, table, font_dict);
}

// Reads a CIDFont's /W array (spec Table 121) into cid_width.
static void load_cid_widths(PdfFont *f, const unsigned char *doc_data, size_t doc_len, const PdfXref *table,
                            const PdfObj *w_obj) {
    const PdfObjArray *arr = &w_obj->array_val;
    size_t i = 0;
    PdfObj first = PDF_OBJ_INIT, second = PDF_OBJ_INIT, third = PDF_OBJ_INIT, w = PDF_OBJ_INIT;
            // Every element is dereferenced before it is looked at.
            // Both forms the spec allows for /W (Table 121) -- `c [w1 w2
            // ...]` and `cFirst cLast w` -- can have any of their parts
            // written as an indirect reference, and real producers do:
            // one book's whole /W was `[ 1 240 0 R ]`, the width list
            // behind a reference. Testing the raw element's type sent
            // that straight to the `break` below, leaving the map empty
            // so every CID fell back to the 1000-unit default width.
            //
            // Not a cosmetic error: the advance comes from this width,
            // so every glyph position after the first on a line is
            // wrong, and text that reads correctly in content-stream
            // order scrambles the moment it is sorted into visual order.
            // "The Singular Value Decomposition" came out as "ThSegi
            // unVllaauDreeo cpmsoition", every glyph reporting the same
            // width.
    while (i < arr->len) {
        deref(doc_data, doc_len, table, &arr->items[i], &first);
        if (!pdf_obj_is_number(&first)) break;
        const int c_first = (int)pdf_obj_as_int(&first, 0);
        if (i + 1 >= arr->len) break;
        deref(doc_data, doc_len, table, &arr->items[i + 1], &second);
        if (pdf_obj_is_array(&second)) {
            const PdfObjArray *widths = &second.array_val;
            for (size_t k = 0; k < widths->len; ++k) {
                deref(doc_data, doc_len, table, &widths->items[k], &w);
                // c_first + k as the int add wraps, without the overflow.
                int cid = (int)((unsigned)c_first + (unsigned)k);
                *(double *)intmap_put(&f->cid_width, int_key(cid), NULL) = pdf_obj_as_double(&w, 0.0);
            }
            i += 2;
        } else if (pdf_obj_is_number(&second) && i + 2 < arr->len) {
            deref(doc_data, doc_len, table, &arr->items[i + 2], &third);
            if (!pdf_obj_is_number(&third)) break;
            const int c_last = (int)pdf_obj_as_int(&second, 0);
            const double width = pdf_obj_as_double(&third, 0.0);
            // Guarded: a corrupt range must not spin for ages or
            // allocate a map entry per integer in it. (Computed in long
            // long: an int subtraction or loop counter could overflow.)
            if (c_last < c_first || (long long)c_last - c_first > 65535) break;
            for (long long c = c_first; c <= c_last; ++c)
                *(double *)intmap_put(&f->cid_width, int_key((int)c), NULL) = width;
            i += 3;
        } else {
            break;
        }
    }
    pdf_obj_free(&first);
    pdf_obj_free(&second);
    pdf_obj_free(&third);
    pdf_obj_free(&w);
}

static void load_composite_font(PdfFont *f, const unsigned char *doc_data, size_t doc_len, const PdfXref *table,
                                const PdfObj *font_dict) {
    const PdfObj *descendants_entry = pdf_obj_find(font_dict, "DescendantFonts");
    if (!descendants_entry) return;
    // Dereferenced before the type check, because /DescendantFonts is
    // very often `21 0 R` rather than an inline array -- the same
    // indirect-reference-not-dereferenced bug class the /W entry below
    // already documents, one level further up.
    //
    // Missing it meant returning here, before /DW, /W and /CIDToGIDMap
    // were read at all, so every CID fell back to the 1000-unit default
    // width. Not a subtle failure: a glyph's advance, and therefore
    // every position derived from it, was wrong for the whole font, so
    // text that extracted perfectly in content-stream order scrambled
    // the moment it was sorted into visual order. One real book came
    // out as "ThSegi unVllaauDreeo cpmsoition" for "The Singular Value
    // Decomposition", every glyph of it reporting the identical width.
    PdfObj descendants = PDF_OBJ_INIT, cid_font = PDF_OBJ_INIT, descriptor = PDF_OBJ_INIT;
    deref(doc_data, doc_len, table, descendants_entry, &descendants);
    if (!pdf_obj_is_array(&descendants) || descendants.array_val.len == 0) goto done;
    deref(doc_data, doc_len, table, &descendants.array_val.items[0], &cid_font);
    if (!pdf_obj_is_dict(&cid_font)) goto done;

    const PdfObj *dw = pdf_obj_find(&cid_font, "DW");
    if (dw) f->default_width = deref_double(doc_data, doc_len, table, dw, 1000);
    // Same indirect-reference-not-dereferenced bug class as /Widths
    // above and /Resources back in Phase 8 -- confirmed for real via
    // test/pdf_fixtures/jpeg_test.pdf, whose CIDFontType0 dict has
    // `/W 20 0 R`, not an inline array.
    const PdfObj *w_entry = pdf_obj_find(&cid_font, "W");
    if (w_entry) {
        PdfObj w_obj = PDF_OBJ_INIT;
        deref(doc_data, doc_len, table, w_entry, &w_obj);
        if (pdf_obj_is_array(&w_obj)) load_cid_widths(f, doc_data, doc_len, table, &w_obj);
        pdf_obj_free(&w_obj);
    }

    const PdfObj *c2g = pdf_obj_find(&cid_font, "CIDToGIDMap");
    if (c2g) {
        Str c2g_decoded = STR_INIT;
        if (load_stream(doc_data, doc_len, table, c2g, &c2g_decoded)) {
            f->cid_to_gid_identity = false;
            array_resize(&f->cid_to_gid_map, c2g_decoded.len / 2);
            for (size_t i = 0; i + 1 < c2g_decoded.len; i += 2) {
                f->cid_to_gid_map.items[i / 2] =
                    (uint16_t)(((unsigned char)c2g_decoded.ptr[i] << 8) | (unsigned char)c2g_decoded.ptr[i + 1]);
            }
        }
        str_free(&c2g_decoded);
        // A Name value (only legal value is /Identity) keeps the default identity mapping.
    }

    const PdfObj *descriptor_ref = pdf_obj_find(&cid_font, "FontDescriptor");
    if (descriptor_ref) deref(doc_data, doc_len, table, descriptor_ref, &descriptor);
    const PdfObj *ff2 = pdf_obj_find(&descriptor, "FontFile2");
    const PdfObj *ff3 = pdf_obj_find(&descriptor, "FontFile3");
    Str decoded = STR_INIT;

    if (load_stream(doc_data, doc_len, table, ff2, &decoded)) {
        take_font_bytes(f, &decoded);
        init_truetype(f, f->font_data, f->font_len);
    } else if (load_stream(doc_data, doc_len, table, ff3, &decoded)) {
        take_font_bytes(f, &decoded);
        if (cff_init_font(&f->cff_info, f->font_data, (int)f->font_len)) {
            f->engine = ENGINE_CFF;
            f->unit_scale = f->cff_info.font_matrix[0];
            // CID-keyed CFF: charset[gid] holds that glyph's CID (see
            // gid_for_cid's own comment) -- invert once into a CID->GID
            // map. gid 0 (.notdef) is always CID 0, matching the SID
            // convention Phase 9's charset parser already established.
            if (f->cff_info.is_cid) {
                *(int *)intmap_put(&f->cff_cid_to_gid, int_key(0), NULL) = 0;
                for (int gid = 1; gid < f->cff_info.num_glyphs && gid < (int)f->cff_info.charset.len; ++gid) {
                    *(int *)intmap_put(&f->cff_cid_to_gid, int_key(f->cff_info.charset.items[gid]), NULL) = gid;
                }
            }
        }
    }
    str_free(&decoded);
    // No embedded font on a composite font: standard-14 substitution is
    // out of scope here (composite non-embedded standard fonts are rare
    // to nonexistent in practice -- Identity-H composite fonts are
    // themselves almost always produced BECAUSE the font is embedded,
    // to access glyphs beyond 256 codes). Falls through with
    // engine == ENGINE_NONE, i.e. no glyphs drawn but widths still tracked.
done:
    pdf_obj_free(&descriptor);
    pdf_obj_free(&cid_font);
    pdf_obj_free(&descendants);
}

typedef enum CMapMode { CMAP_NONE, CMAP_BFCHAR, CMAP_BFRANGE } CMapMode;

static void load_to_unicode(PdfFont *f, const unsigned char *doc_data, size_t doc_len, const PdfXref *table,
                            const PdfObj *font_dict) {
    const PdfObj *tu = pdf_obj_find(font_dict, "ToUnicode");
    if (!tu || !pdf_obj_is_reference(tu)) return;
    Str decoded = STR_INIT;
    if (!load_stream(doc_data, doc_len, table, tu, &decoded)) {
        str_free(&decoded);
        return;
    }

    const unsigned char *data = (const unsigned char *)decoded.ptr;
    size_t len = decoded.len;
    size_t pos = 0;
    CMapMode mode = CMAP_NONE;
    ARRAY(PdfObj) stack = ARRAY_INIT;
    U16Array units = ARRAY_INIT;
    CMapToken tok;
    tok.is_keyword = false;
    pdf_obj_init(&tok.operand);
    tok.keyword = SV_LIT("");
#define CLEAR_STACK()                                                               \
    do {                                                                            \
        for (size_t si = 0; si < stack.len; ++si) pdf_obj_free(&stack.items[si]); \
        array_clear(&stack);                                                        \
    } while (0)
    while (next_cmap_token(data, len, &pos, &tok)) {
        if (!tok.is_keyword) {
            array_push(&stack, tok.operand);
            pdf_obj_init(&tok.operand);
        } else if (sv_eq_cstr(tok.keyword, "beginbfchar")) {
            mode = CMAP_BFCHAR;
            CLEAR_STACK();
        } else if (sv_eq_cstr(tok.keyword, "beginbfrange")) {
            mode = CMAP_BFRANGE;
            CLEAR_STACK();
        } else if (sv_eq_cstr(tok.keyword, "endbfchar") || sv_eq_cstr(tok.keyword, "endbfrange")) {
            mode = CMAP_NONE;
            CLEAR_STACK();
        } else {
            CLEAR_STACK();  // any other keyword (dict/procset boilerplate): not accumulated across it
        }

        if (mode == CMAP_BFCHAR && stack.len == 2) {
            if (pdf_obj_is_string(&stack.items[0]) && pdf_obj_is_string(&stack.items[1])) {
                uint32_t code = bytes_to_code(str_view(&stack.items[0].str_val));
                bytes_to_utf16_units(str_view(&stack.items[1].str_val), &units);
                str_map_set(&f->to_unicode, code, utf16be_to_utf8(units.items, units.len));
            }
            CLEAR_STACK();
        } else if (mode == CMAP_BFRANGE && stack.len == 3) {
            if (pdf_obj_is_string(&stack.items[0]) && pdf_obj_is_string(&stack.items[1])) {
                uint32_t lo = bytes_to_code(str_view(&stack.items[0].str_val));
                uint32_t hi = bytes_to_code(str_view(&stack.items[1].str_val));
                const PdfObj *dst = &stack.items[2];
                if (pdf_obj_is_array(dst)) {
                    // <srcLo> <srcHi> [<dst0> <dst1> ...]: one explicit destination per code.
                    for (size_t i = 0; i < dst->array_val.len && (size_t)lo + i <= hi; ++i) {
                        if (pdf_obj_is_string(&dst->array_val.items[i])) {
                            bytes_to_utf16_units(str_view(&dst->array_val.items[i].str_val), &units);
                            str_map_set(&f->to_unicode, lo + (uint32_t)i, utf16be_to_utf8(units.items, units.len));
                        }
                    }
                } else if (pdf_obj_is_string(dst) && hi >= lo && hi - lo < 65536) {
                    // <srcLo> <srcHi> <dst>: sequential codes increment only
                    // the destination's OWN LAST UTF-16 code unit (spec
                    // 9.10.3), leaving any preceding units (a multi-char
                    // dst prefix) unchanged.
                    // (Counted in 64 bits: a range ending at 0xFFFFFFFF must
                    // still end.)
                    U16Array base = ARRAY_INIT;
                    bytes_to_utf16_units(str_view(&dst->str_val), &base);
                    for (uint64_t c = lo; c <= hi; ++c) {
                        array_clear(&units);
                        for (size_t k = 0; k < base.len; ++k) array_push(&units, base.items[k]);
                        if (units.len > 0) units.items[units.len - 1] = (uint16_t)(units.items[units.len - 1] + (c - lo));
                        str_map_set(&f->to_unicode, c, utf16be_to_utf8(units.items, units.len));
                    }
                    array_free(&base);
                }
            }
            CLEAR_STACK();
        }
    }
    CLEAR_STACK();
#undef CLEAR_STACK
    array_free(&stack);
    array_free(&units);
    pdf_obj_free(&tok.operand);
    str_free(&decoded);
}

void pdf_font_unicode_text(const PdfFont *f, uint32_t code, Str *out) {
    str_clear(out);
    const Str *mapped = (const Str *)intmap_get(&f->to_unicode, code);
    if (mapped) {
        str_append(out, str_view(mapped));
        return;
    }
    if (!f->is_composite && code <= 255 && f->code_to_unicode[code] >= 0)
        append_utf8(out, (uint32_t)f->code_to_unicode[code]);
}

void pdf_font_load(PdfFont *f, const unsigned char *doc_data, size_t doc_len, const PdfXref *table,
                   const PdfObj *font_dict) {
    const PdfObj *subtype = pdf_obj_find(font_dict, "Subtype");
    f->is_composite = subtype && pdf_obj_text_is(subtype, "Type0");
    if (f->is_composite) {
        load_composite_font(f, doc_data, doc_len, table, font_dict);
    } else if (subtype && pdf_obj_text_is(subtype, "Type3")) {
        load_type3_font(f, doc_data, doc_len, table, font_dict);
    } else {
        load_simple_font_engine(f, doc_data, doc_len, table, font_dict);
    }
    // /ToUnicode lives on the top-level Font dict for BOTH simple and
    // composite fonts (spec 9.10.3) -- loaded once here rather than
    // duplicated in each of the 2 branches above.
    load_to_unicode(f, doc_data, doc_len, table, font_dict);
}

int pdf_font_bytes_per_code(const PdfFont *f) { return f->is_composite ? 2 : 1; }

bool pdf_font_word_spacing_applies(const PdfFont *f, uint32_t code) { return !f->is_composite && code == 32; }

double pdf_font_width(const PdfFont *f, uint32_t code) {
    if (f->is_composite) {
        const double *w = (const double *)intmap_get(&f->cid_width, int_key((int)code));
        return w ? *w : f->default_width;
    }
    if (code > 255) return f->missing_width;
    if (f->is_type3) {
    // Glyph space -> text space: the advance vector (w, 0) through
        // /FontMatrix has x component w*a; then to the 1/1000 units
        // every other simple font's /Widths already use.
        double w = f->code_width[code] >= 0 ? f->code_width[code] : f->missing_width;
        return w * f->type3_matrix[0] * 1000.0;
    }
    if (f->code_width[code] >= 0) return f->code_width[code];
    // Precedence (see pdf_font.h's own design note): the PDF's own
    // explicit /MissingWidth, when given, is the document author's
    // real instruction and wins over this module's own added
    // substitute-font-metrics guess -- that guess exists only to avoid
    // a literal 0-width default (stacked glyphs) when the PDF gives no
    // guidance at all. **Precedence bug found and fixed here**: an
    // earlier version always preferred the engine-metrics fallback over
    // missing_width whenever it was available, backwards from what
    // pdf_font.h's own header comment already documented -- caught by
    // a real explicit-MissingWidth test expecting 250 and getting the
    // substitute font's own unrelated advance instead.
    if (f->has_missing_width) return f->missing_width;
    if (f->code_engine_width[code] >= 0) return f->code_engine_width[code];
    return f->missing_width;
}

unsigned char *pdf_font_glyph_bitmap_matrix(const PdfFont *f, uint32_t code, float a, float b, float c, float d,
                                            int *width, int *height, int *xoff, int *yoff, float dx, float dy) {
    *width = *height = *xoff = *yoff = 0;
    if (f->skip_glyphs || f->engine == ENGINE_NONE) return NULL;

    // Callers pass [a b; c d] as text-space em units -> device pixels.
    // Prepend the font program's own units -> em transform (its full
    // FontMatrix for CFF/Type 1 -- a skewed one, e.g. a synthetic
    // oblique, now renders skewed -- or the uniform 1/unitsPerEm for
    // TrueType) to get font units -> device pixels, the convention every
    // engine's *_get_glyph_bitmap_matrix expects. (An earlier scale-only
    // version of this multiplied by an extra 1000.0 here, conflating
    // this with pdf_font_width's unrelated 1/1000-em /Widths units -- caught
    // by a live render of wildly oversized glyphs.)
    double fm[4] = {f->unit_scale, 0, 0, f->unit_scale};
    if (f->engine == ENGINE_CFF) {
        for (int k = 0; k < 4; ++k) fm[k] = f->cff_info.font_matrix[k];
    } else if (f->engine == ENGINE_TYPE1) {
        for (int k = 0; k < 4; ++k) fm[k] = f->t1_info.font_matrix[k];
    }
    double da = (double)a, db = (double)b, dc = (double)c, dd = (double)d;
    float ma = (float)(fm[0] * da + fm[1] * dc);
    float mb = (float)(fm[0] * db + fm[1] * dd);
    float mc = (float)(fm[2] * da + fm[3] * dc);
    float md = (float)(fm[2] * db + fm[3] * dd);

    int gid = -1;
    if (f->is_composite) {
        gid = gid_for_cid(f, (int)code);
    } else {
        if (code > 255) return NULL;
        gid = f->code_to_gid[code];
    }
    if (gid < 0) return NULL;
    switch (f->engine) {
        case ENGINE_TRUETYPE:
            return tt_get_glyph_bitmap_matrix(&f->tt_info, ma, mb, mc, md, gid, width, height, xoff, yoff, dx, dy);
        case ENGINE_CFF:
            return cff_get_glyph_bitmap_matrix(&f->cff_info, ma, mb, mc, md, gid, width, height, xoff, yoff, dx, dy);
        case ENGINE_TYPE1:
            return t1_get_glyph_bitmap_matrix(&f->t1_info, ma, mb, mc, md, gid, width, height, xoff, yoff, dx, dy);
        case ENGINE_NONE:
            break;
    }
    return NULL;
}

unsigned char *pdf_font_glyph_bitmap(const PdfFont *f, uint32_t code, float scale_x, float scale_y, int *width,
                                     int *height, int *xoff, int *yoff) {
    return pdf_font_glyph_bitmap_matrix(f, code, scale_x, 0, 0, -scale_y, width, height, xoff, yoff, 0.0f, 0.0f);
}

void pdf_font_free_glyph_bitmap(const PdfFont *f, unsigned char *bitmap) {
    if (!bitmap) return;
    switch (f->engine) {
        case ENGINE_TRUETYPE:
            tt_free_bitmap(bitmap);
            break;
        case ENGINE_CFF:
            cff_free_bitmap(bitmap);
            break;
        case ENGINE_TYPE1:
            t1_free_bitmap(bitmap);
            break;
        case ENGINE_NONE:
            break;
    }
}

bool pdf_font_is_type3(const PdfFont *f) { return f->is_type3; }
const double *pdf_font_type3_matrix(const PdfFont *f) { return f->type3_matrix; }
const PdfObj *pdf_font_type3_resources(const PdfFont *f) { return &f->type3_resources; }
bool pdf_font_type3_char_proc(const PdfFont *f, uint32_t code, StrView *out_content) {
    const Str *s = (const Str *)intmap_get(&f->type3_procs, code);
    if (!s) return false;
    *out_content = str_view(s);
    return true;
}
