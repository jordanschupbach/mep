#include "office_doc.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"
#include "image_doc.h"
#include "path_util.h"
#include "xml_doc.h"

// ============================================================================
// The model
// ============================================================================

void doc_format_init(DocFormat *f) {
    memset(f, 0, sizeof *f);
    f->font_family = DOC_FONT_SANS;
    f->highlight_r = 255;
    f->highlight_g = 255;
    f->highlight_b = 0;
}

bool doc_format_eq(const DocFormat *a, const DocFormat *b) {
    return a->bold == b->bold && a->italic == b->italic && a->underline == b->underline && a->strike == b->strike &&
           a->superscript == b->superscript && a->subscript == b->subscript && a->math == b->math &&
           a->font_family == b->font_family && a->font_size_pt == b->font_size_pt && a->has_color == b->has_color &&
           a->color_r == b->color_r && a->color_g == b->color_g && a->color_b == b->color_b &&
           a->has_highlight == b->has_highlight && a->highlight_r == b->highlight_r && a->highlight_g == b->highlight_g &&
           a->highlight_b == b->highlight_b;
}

bool *doc_format_flag(DocFormat *f, DocFormatFlag flag) {
    switch (flag) {
    case DOC_FLAG_BOLD: return &f->bold;
    case DOC_FLAG_ITALIC: return &f->italic;
    case DOC_FLAG_UNDERLINE: return &f->underline;
    case DOC_FLAG_STRIKE: return &f->strike;
    case DOC_FLAG_SUPERSCRIPT: return &f->superscript;
    case DOC_FLAG_SUBSCRIPT: return &f->subscript;
    case DOC_FLAG_MATH: return &f->math;
    case DOC_FLAG_HAS_COLOR: return &f->has_color;
    case DOC_FLAG_HAS_HIGHLIGHT: break;
    }
    return &f->has_highlight;
}

static bool format_is_default(const DocFormat *f) {
    DocFormat d;
    doc_format_init(&d);
    return doc_format_eq(f, &d);
}

static void span_push(DocSpanList *l, int start, int end, const DocFormat *fmt) {
    DocSpan s;
    s.start = start;
    s.end = end;
    s.fmt = *fmt;
    array_push(l, s);
}

void office_para_init(OfficePara *p) {
    memset(p, 0, sizeof *p);
    p->align = DOC_ALIGN_LEFT;
    p->list_kind = DOC_LIST_NONE;
    p->table_ref = -1;
    p->image_ref = -1;
}

void office_para_free(OfficePara *p) {
    str_free(&p->text);
    array_free(&p->spans);
}

void office_para_copy(OfficePara *dst, const OfficePara *src) {
    *dst = *src;
    dst->text = str_from(str_view(&src->text));
    dst->spans.items = NULL;
    dst->spans.len = dst->spans.cap = 0;
    for (size_t i = 0; i < src->spans.len; i++) array_push(&dst->spans, src->spans.items[i]);
}

Str *office_table_cell(const OfficeTable *t, int r, int c) {
    return &t->cells.items[(size_t)r * (size_t)t->cols + (size_t)c];
}

void office_table_init(OfficeTable *t) { memset(t, 0, sizeof *t); }

void office_table_free(OfficeTable *t) { strlist_free(&t->cells); }

void office_table_copy(OfficeTable *dst, const OfficeTable *src) {
    office_table_init(dst);
    dst->rows = src->rows;
    dst->cols = src->cols;
    for (size_t i = 0; i < src->cells.len; i++) strlist_push(&dst->cells, str_view(&src->cells.items[i]));
}

void office_image_init(OfficeImage *img) { memset(img, 0, sizeof *img); }

void office_image_free(OfficeImage *img) { str_free(&img->bytes); }

void office_image_copy(OfficeImage *dst, const OfficeImage *src) {
    dst->bytes = str_from(str_view(&src->bytes));
    dst->natural_w = src->natural_w;
    dst->natural_h = src->natural_h;
}

void office_doc_init(OfficeDocument *doc) { memset(doc, 0, sizeof *doc); }

void office_doc_copy(OfficeDocument *dst, const OfficeDocument *src) {
    office_doc_init(dst);
    for (size_t i = 0; i < src->paragraphs.len; i++) {
        OfficePara p;
        office_para_copy(&p, &src->paragraphs.items[i]);
        array_push(&dst->paragraphs, p);
    }
    for (size_t i = 0; i < src->tables.len; i++) {
        OfficeTable t;
        office_table_copy(&t, &src->tables.items[i]);
        array_push(&dst->tables, t);
    }
    for (size_t i = 0; i < src->images.len; i++) {
        OfficeImage img;
        office_image_copy(&img, &src->images.items[i]);
        array_push(&dst->images, img);
    }
    dst->source_format = str_from(str_view(&src->source_format));
}

void office_doc_clear(OfficeDocument *doc) {
    for (size_t i = 0; i < doc->paragraphs.len; i++) office_para_free(&doc->paragraphs.items[i]);
    doc->paragraphs.len = 0;
    for (size_t i = 0; i < doc->tables.len; i++) strlist_free(&doc->tables.items[i].cells);
    doc->tables.len = 0;
    for (size_t i = 0; i < doc->images.len; i++) str_free(&doc->images.items[i].bytes);
    doc->images.len = 0;
    str_clear(&doc->source_format);
}

void office_doc_free(OfficeDocument *doc) {
    office_doc_clear(doc);
    array_free(&doc->paragraphs);
    array_free(&doc->tables);
    array_free(&doc->images);
    str_free(&doc->source_format);
}

// ============================================================================
// Span-editing primitives
// ============================================================================

// std::clamp as libstdc++ computes it (min(max(v, lo), hi)).
static int clamp_int(int v, int lo, int hi) {
    const int m = v < lo ? lo : v;
    return hi < m ? hi : m;
}
static int min_int(int a, int b) { return b < a ? b : a; }
static int max_int(int a, int b) { return a < b ? b : a; }

// Delete-range clamp: maps a span endpoint through the removal of [a,b).
// x<=a unaffected; a<x<b collapses to a; x>=b shifts left by (b-a).
/**
 * @brief Maps one span endpoint through the removal of a deleted range.
 * @param x The endpoint to map.
 * @param a Start of the deleted range.
 * @param b End of the deleted range.
 * @return `x` if x<=a; `a` if a<x<b; `x-(b-a)` if x>=b.
 */
static int clamp_through_delete(int x, int a, int b) {
    if (x <= a) return x;
    if (x < b) return a;
    return x - (b - a);
}

void office_apply_delete(OfficePara *p, int a, int b) {
    a = clamp_int(a, 0, (int)p->text.len);
    b = clamp_int(b, 0, (int)p->text.len);
    if (b <= a) return;
    str_erase(&p->text, (size_t)a, (size_t)(b - a));
    DocSpanList out = ARRAY_INIT;
    for (size_t i = 0; i < p->spans.len; i++) {
        const DocSpan *s = &p->spans.items[i];
        bool was_empty = (s->start == s->end);
        int ns = clamp_through_delete(s->start, a, b);
        int ne = clamp_through_delete(s->end, a, b);
        if (ns == ne && !was_empty) continue;
        span_push(&out, ns, ne, &s->fmt);
    }
    array_free(&p->spans);
    p->spans = out;
}

void office_apply_insert(OfficePara *p, int col, StrView inserted) {
    int L = (int)inserted.len;
    if (L == 0) return;
    col = clamp_int(col, 0, (int)p->text.len);
    str_insert(&p->text, (size_t)col, inserted);
    for (size_t i = 0; i < p->spans.len; i++) {
        DocSpan *s = &p->spans.items[i];
        if (s->end <= col) {
            // Unchanged: entirely before the insertion point.
        } else if (s->start >= col) {
            // Entirely at/after the insertion point: shift both, so a
            // span starting exactly at col ends up starting after the
            // inserted text rather than "growing" to include it.
            s->start += L;
            s->end += L;
        } else {
            // s.start < col < s.end: insertion lands strictly inside --
            // extend. (col==s.end is covered by the first branch above,
            // so no "sticky" trailing extension either.)
            s->end += L;
        }
    }
}

void office_split_para(OfficePara *p, int col, OfficePara *second) {
    col = clamp_int(col, 0, (int)p->text.len);
    office_para_init(second);
    second->align = p->align;
    second->heading_level = p->heading_level;
    second->list_kind = p->list_kind;
    // A table/image anchor stays with whichever half still ends at the
    // paragraph's own end (always the second half, since an anchor renders
    // *after* the paragraph's text -- splitting mid-text never moves what
    // comes after the whole paragraph); the first half is a genuinely new
    // paragraph boundary with nothing anchored to it yet.
    second->table_ref = p->table_ref;
    second->image_ref = p->image_ref;
    p->table_ref = -1;
    p->image_ref = -1;
    str_set(&second->text, sv_tail(str_view(&p->text), (size_t)col));
    str_truncate(&p->text, (size_t)col);

    DocSpanList first_spans = ARRAY_INIT, second_spans = ARRAY_INIT;
    for (size_t i = 0; i < p->spans.len; i++) {
        const DocSpan *s = &p->spans.items[i];
        if (s->end <= col) {
            array_push(&first_spans, *s);
        } else if (s->start >= col) {
            span_push(&second_spans, s->start - col, s->end - col, &s->fmt);
        } else {
            // Straddles the cut: split into two spans, same format.
            span_push(&first_spans, s->start, col, &s->fmt);
            span_push(&second_spans, 0, s->end - col, &s->fmt);
        }
    }
    array_free(&p->spans);
    p->spans = first_spans;
    second->spans = second_spans;
}

void office_merge_paras(OfficePara *p, const OfficePara *next) {
    int base = (int)p->text.len;
    str_append(&p->text, str_view(&next->text));
    for (size_t i = 0; i < next->spans.len; i++) {
        const DocSpan *s = &next->spans.items[i];
        span_push(&p->spans, s->start + base, s->end + base, &s->fmt);
    }
    // p keeps its own align/heading_level/list_kind (matches Word's own
    // merge behavior). `next`'s own table/image anchor (if any) carries
    // over only when p doesn't already have one of its own -- the rare
    // case of merging two paragraphs that both anchor something loses
    // `next`'s anchor rather than either one silently overwriting the
    // other's index into OfficeDocument::tables/images.
    if (p->table_ref < 0) p->table_ref = next->table_ref;
    if (p->image_ref < 0) p->image_ref = next->image_ref;
}

// Comparator: orders spans by ascending start offset.
static int span_start_cmp(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const DocSpan *a = (const DocSpan *)x, *b = (const DocSpan *)y;
    return a->start < b->start ? -1 : b->start < a->start ? 1 : 0;
}

static void sort_spans(DocSpanList *spans) {
    sort_like_std(spans->items, spans->len, sizeof(DocSpan), span_start_cmp, NULL);
}

void office_coalesce_spans(DocSpanList *spans) {
    sort_spans(spans);
    DocSpanList out = ARRAY_INIT;
    for (size_t i = 0; i < spans->len; i++) {
        const DocSpan *s = &spans->items[i];
        if (s->start == s->end) continue;
        if (out.len && doc_format_eq(&array_last(&out).fmt, &s->fmt) && s->start <= array_last(&out).end) {
            array_last(&out).end = max_int(array_last(&out).end, s->end);
        } else {
            array_push(&out, *s);
        }
    }
    array_free(spans);
    *spans = out;
}

void office_format_at(const DocSpan *spans, size_t n, int col, DocFormat *out) {
    for (size_t i = 0; i < n; i++) {
        if (col >= spans[i].start && col < spans[i].end) {
            *out = spans[i].fmt;
            return;
        }
    }
    doc_format_init(out);
}

// How the segments inside [a,b) get their new format: a toggle forces one
// flag to a value, a setter runs a callback.
typedef struct FormatEdit {
    bool *(*field)(DocFormat *f, const struct FormatEdit *e);
    DocFormatFlag flag;
    bool value;
    void (*apply)(DocFormat *fmt, void *ctx);
    void *ctx;
} FormatEdit;

static void edit_format(DocFormat *f, const FormatEdit *e) {
    if (e->apply) e->apply(f, e->ctx);
    else *doc_format_flag(f, e->flag) = e->value;
}

// The shared body of office_toggle_format and office_set_format_over_range,
// once [a,b) is clamped and non-empty.
static void rebuild_range(OfficePara *p, int a, int b, const FormatEdit *e) {
    // Keep everything strictly outside [a,b) untouched (including the
    // non-overlapping remainder of a span that only partially overlaps).
    DocSpanList out = ARRAY_INIT;
    for (size_t i = 0; i < p->spans.len; i++) {
        const DocSpan *s = &p->spans.items[i];
        if (s->end <= a || s->start >= b) {
            array_push(&out, *s);
            continue;
        }
        if (s->start < a) span_push(&out, s->start, a, &s->fmt);
        if (s->end > b) span_push(&out, b, s->end, &s->fmt);
    }

    // Rebuild [a,b) itself by walking the original segmentation (spans +
    // implicit gaps) again, re-emitting each segment with the edit applied
    // while preserving every OTHER field from whatever was there -- a flat
    // single replacement span would lose e.g. "was bold+italic, toggling
    // italic off should stay bold".
    int cursor = a;
    for (size_t i = 0; i < p->spans.len; i++) {
        const DocSpan *s = &p->spans.items[i];
        if (s->end <= a || s->start >= b) continue;
        int seg_s = max_int(s->start, a), seg_e = min_int(s->end, b);
        if (seg_s > cursor) {
            DocFormat gap_fmt;
            doc_format_init(&gap_fmt);
            edit_format(&gap_fmt, e);
            span_push(&out, cursor, seg_s, &gap_fmt);
        }
        DocFormat f = s->fmt;
        edit_format(&f, e);
        span_push(&out, seg_s, seg_e, &f);
        cursor = seg_e;
    }
    if (cursor < b) {
        DocFormat gap_fmt;
        doc_format_init(&gap_fmt);
        edit_format(&gap_fmt, e);
        span_push(&out, cursor, b, &gap_fmt);
    }

    // Orders the rebuilt segments by ascending start offset.
    sort_spans(&out);
    array_free(&p->spans);
    p->spans = out;
    office_coalesce_spans(&p->spans);
}

void office_toggle_format(OfficePara *p, int a, int b, DocFormatFlag field) {
    a = clamp_int(a, 0, (int)p->text.len);
    b = clamp_int(b, 0, (int)p->text.len);
    if (b <= a) return;

    // Uniformly "on" already? Walk spans left-to-right across [a,b);
    // any gap (implicit default/off) or any overlapping span with the
    // field off makes it "not uniformly on".
    bool all_on = true;
    {
        int cursor = a;
        for (size_t i = 0; i < p->spans.len; i++) {
            DocSpan *s = &p->spans.items[i];
            if (s->end <= cursor) continue;
            if (s->start >= b) break;
            if (s->start > cursor) {
                all_on = false;
                break;
            }
            if (!*doc_format_flag(&s->fmt, field)) {
                all_on = false;
                break;
            }
            cursor = min_int(s->end, b);
        }
        if (all_on && cursor < b) all_on = false;
    }
    FormatEdit e = {NULL, field, !all_on, NULL, NULL};
    rebuild_range(p, a, b, &e);
}

void office_set_format_over_range(OfficePara *p, int a, int b, void (*apply)(DocFormat *fmt, void *ctx), void *ctx) {
    a = clamp_int(a, 0, (int)p->text.len);
    b = clamp_int(b, 0, (int)p->text.len);
    if (b <= a) return;
    // Same "keep everything strictly outside [a,b) untouched, clip a span
    // that only partially overlaps" shape as office_toggle_format, minus
    // the "detect uniform on/off first" step that only makes sense for a
    // boolean.
    FormatEdit e = {NULL, DOC_FLAG_BOLD, false, apply, ctx};
    rebuild_range(p, a, b, &e);
}

void office_para_range(size_t n, int first, int last, int *lo, int *hi) {
    if (n == 0) {
        // (The C++ original indexed paragraphs[-1] here.)
        *lo = 0;
        *hi = -1;
        return;
    }
    first = clamp_int(first, 0, (int)n - 1);
    last = clamp_int(last, 0, (int)n - 1);
    if (first > last) {
        const int t = first;
        first = last;
        last = t;
    }
    *lo = first;
    *hi = last;
}

void office_set_alignment(OfficeParaList *paragraphs, int first, int last, DocAlign align) {
    int lo = 0, hi = -1;
    office_para_range(paragraphs->len, first, last, &lo, &hi);
    for (int i = lo; i <= hi; i++) paragraphs->items[i].align = align;
}

void office_set_list_kind(OfficeParaList *paragraphs, int first, int last, DocListKind kind) {
    int lo = 0, hi = -1;
    office_para_range(paragraphs->len, first, last, &lo, &hi);
    for (int i = lo; i <= hi; i++) paragraphs->items[i].list_kind = kind;
}

// ============================================================================
// File path helpers
// ============================================================================

static bool ext_is(StrView path, const char *ext) {
    Str e = path_util_lower_ext(path);
    const bool r = sv_eq(str_view(&e), sv_from_cstr(ext));
    str_free(&e);
    return r;
}

bool office_is_docx_path(StrView path) { return ext_is(path, "docx"); }
bool office_is_odt_path(StrView path) { return ext_is(path, "odt"); }

const char *office_sniff_image_ext(StrView bytes) {
    static const unsigned char png_sig[] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    static const unsigned char jpeg_sig[] = {0xFF, 0xD8, 0xFF};
    if (bytes.len >= sizeof png_sig && memcmp(bytes.ptr, png_sig, sizeof png_sig) == 0) return "png";
    if (bytes.len >= sizeof jpeg_sig && memcmp(bytes.ptr, jpeg_sig, sizeof jpeg_sig) == 0) return "jpeg";
    if (bytes.len >= 4 && bytes.ptr[0] == 'G' && bytes.ptr[1] == 'I' && bytes.ptr[2] == 'F' && bytes.ptr[3] == '8') return "gif";
    if (bytes.len >= 2 && bytes.ptr[0] == 'B' && bytes.ptr[1] == 'M') return "bmp";
    return "png";
}

const char *office_mime_for_image_ext(StrView ext) {
    if (sv_eq_cstr(ext, "jpeg")) return "image/jpeg";
    if (sv_eq_cstr(ext, "gif")) return "image/gif";
    if (sv_eq_cstr(ext, "bmp")) return "image/bmp";
    return "image/png";
}

// ============================================================================
// DOCX parsing (word/document.xml via xml_doc.h, word/document.xml's bytes
// extracted from the .docx ZIP container via zip_archive.h)
// ============================================================================

bool office_read_zip_entry(const unsigned char *zip_bytes, size_t zip_len, const char *entry_name, Str *out) {
    Str content = STR_INIT;
    if (!zip_extract(zip_bytes, zip_len, entry_name, &content)) {
        str_free(&content);
        return false;
    }
    str_free(out);
    *out = content;
    return true;
}

bool office_write_zip_replacing_entry(const unsigned char *orig_bytes, size_t orig_len, const char *entry_name,
                                      StrView new_content, Str *out, Str *error) {
    ZipEntries entries = {NULL, 0, 0};
    if (!zip_list_all(orig_bytes, orig_len, &entries, error)) {
        if (error->len == 0) str_set(error, SV_LIT("not a valid zip archive"));
        zip_entries_free(&entries);
        return false;
    }
    bool replaced = false;
    for (size_t i = 0; i < entries.len; i++) {
        ZipEntry *e = &entries.items[i];
        if (sv_eq(str_view(&e->name), sv_from_cstr(entry_name))) {
            str_set(&e->data, new_content);
            e->store = false;
            replaced = true;
            break;
        }
    }
    if (!replaced) zip_entries_push(&entries, sv_from_cstr(entry_name), new_content, false);
    Str archive = STR_INIT;
    zip_build_archive(entries.items, entries.len, &archive);
    zip_entries_free(&entries);
    str_free(out);
    *out = archive;
    return true;
}

bool office_write_zip_replacing_entries(const unsigned char *orig_bytes, size_t orig_len, const ZipEntry *entries,
                                        size_t n, Str *out, Str *error) {
    ZipEntries zip_entries = {NULL, 0, 0};
    if (!zip_list_all(orig_bytes, orig_len, &zip_entries, error)) {
        if (error->len == 0) str_set(error, SV_LIT("not a valid zip archive"));
        zip_entries_free(&zip_entries);
        return false;
    }
    bool *replaced = (bool *)xcalloc(n ? n : 1, sizeof(bool));
    for (size_t i = 0; i < zip_entries.len; i++) {
        ZipEntry *e = &zip_entries.items[i];
        for (size_t j = 0; j < n; j++) {
            if (sv_eq(str_view(&entries[j].name), str_view(&e->name))) {
                str_set(&e->data, str_view(&entries[j].data));
                e->store = false;
                replaced[j] = true;
                break;
            }
        }
    }
    for (size_t j = 0; j < n; j++) {
        if (!replaced[j]) zip_entries_push(&zip_entries, str_view(&entries[j].name), str_view(&entries[j].data), false);
    }
    free(replaced);
    Str archive = STR_INIT;
    zip_build_archive(zip_entries.items, zip_entries.len, &archive);
    zip_entries_free(&zip_entries);
    str_free(out);
    *out = archive;
    return true;
}

// -- small XML helpers ---------------------------------------------------------

static bool node_named(const XmlNode *c, const char *name) {
    return c->type == XML_NODE_ELEMENT && sv_eq(str_view(&c->name), sv_from_cstr(name));
}
static size_t nkids(const XmlNode *n) { return n ? n->nchildren : 0; }
static const char *attr_str(const XmlNode *n, const char *name) {
    return xml_attr_as_string(n, xml_node_attribute(n, name), "");
}
static bool has_attr(const XmlNode *n, const char *name) { return xml_attr_valid(n, xml_node_attribute(n, name)); }
static void set_attr(XmlNode *n, const char *name, const char *value) {
    xml_attr_set_value(n, xml_node_append_attribute(n, name), value);
}
static void set_attr_int(XmlNode *n, const char *name, int value) {
    char buf[16];
    snprintf(buf, sizeof buf, "%d", value);
    set_attr(n, name, buf);
}
static bool cstr_is(const char *a, const char *b) { return strcmp(a, b) == 0; }

// Maps a DOCX heading paragraph style name ("Heading1".."Heading6", any
// casing/spacing DOCX producers commonly use) to a 1-6 level, or 0 if it
// isn't recognized as a heading -- deliberately just name recognition,
// not resolving the full w:basedOn style-cascade (out of v1 scope).
/**
 * @brief Maps a DOCX heading paragraph style id to a 1-6 heading level.
 * @param style_id The style id, e.g. "Heading1"/"Heading 1"/"heading1".
 * @return 1-6 if `style_id` is recognized as a heading style; 0 otherwise.
 */
static int docx_heading_level_from_style_name(const char *style_id) {
    // Common forms: "Heading1", "Heading 1", "heading1".
    Str s = STR_INIT;
    for (const char *c = style_id; *c; c++)
        if (!isspace((unsigned char)*c)) str_push(&s, (char)tolower((unsigned char)*c));
    int level = 0;
    if (sv_starts_with(str_view(&s), SV_LIT("heading")) && s.len == 8 && isdigit((unsigned char)s.ptr[7])) {
        level = s.ptr[7] - '0';
        if (!(level >= 1 && level <= 6)) level = 0;
    }
    str_free(&s);
    return level;
}

// True if a <w:b/>/<w:i/>/<w:u/>/<w:strike/> toggle element is "on":
// present with no w:val, or w:val is a recognized true-ish token. OOXML
// booleans can be explicitly disabled (w:val="false"/"0"); anything else
// present is treated as on, matching how these elements are used in
// practice by real producers.
/**
 * @brief Determines whether an OOXML boolean toggle element (e.g. <w:b/>) is "on".
 * @param toggle_node The toggle element node (may be NULL).
 * @return False if the node is absent; otherwise true unless w:val is "false"/"0"/"off".
 */
static bool ooxml_bool_on(const XmlNode *toggle_node) {
    if (!toggle_node) return false;
    const size_t val = xml_node_attribute(toggle_node, "w:val");
    if (!xml_attr_valid(toggle_node, val)) return true;
    const char *v = xml_attr_as_string(toggle_node, val, "");
    return !(cstr_is(v, "false") || cstr_is(v, "0") || cstr_is(v, "off"));
}

// Appends run text (handling <w:t>, <w:tab/>, <w:br/>) into `text`,
// returning the appended length so the caller can build a DocSpan for it
// if the run carries any formatting.
/**
 * @brief Appends one <w:r> run's text (including <w:tab/>/<w:br/> as '\t'/'\n') onto `text`.
 * @param run The <w:r> run node to read.
 * @param text The string to append onto.
 * @return The number of characters appended.
 */
static int append_docx_run_text(const XmlNode *run, Str *text) {
    int start = (int)text->len;
    for (size_t i = 0; i < nkids(run); i++) {
        const XmlNode *child = run->children[i];
        const char *name = xml_node_name(child);
        if (cstr_is(name, "w:t")) {
            str_append_cstr(text, xml_text_get(child));
        } else if (cstr_is(name, "w:tab")) {
            str_push(text, '\t');
        } else if (cstr_is(name, "w:br") || cstr_is(name, "w:cr")) {
            str_push(text, '\n');
        }
        // Other run children (drawings, footnote refs, etc.) are silently
        // skipped -- out of v1 scope, not a text-loss bug since they carry
        // no plain-text content this model represents.
    }
    return (int)text->len - start;
}

// Maps a DOCX <w:rFonts w:ascii="..."> value to one of the 3 embedded
// families -- exact-name match against Liberation's own family names,
// plus the handful of metric-compatible substitutes those names are
// commonly used as drop-in replacements for (Arial/Helvetica -> Sans,
// Times New Roman/Times/Georgia/Cambria -> Serif, Courier New/Consolas ->
// Mono) so a document authored in real Word still gets a *sensible*
// mep-side family rather than silently falling back to Sans for every
// font name it doesn't recognize verbatim.
/**
 * @brief Maps a DOCX <w:rFonts> ascii font name to one of the 3 embedded logical families.
 * @param name The font name as it appears in <w:rFonts w:ascii="...">.
 * @return Serif/Mono if `name` matches a recognized family or metric-compatible substitute; Sans otherwise.
 */
static DocFontFamily docx_font_family_from_name(const char *name) {
    Str lower = str_from_cstr(name);
    str_ascii_lower(&lower);
    const StrView l = str_view(&lower);
    DocFontFamily fam = DOC_FONT_SANS;
    if (sv_find(l, SV_LIT("serif"), 0) != SV_NPOS || sv_find(l, SV_LIT("times"), 0) != SV_NPOS ||
        sv_find(l, SV_LIT("georgia"), 0) != SV_NPOS || sv_find(l, SV_LIT("cambria"), 0) != SV_NPOS ||
        sv_find(l, SV_LIT("garamond"), 0) != SV_NPOS) {
        fam = DOC_FONT_SERIF;
    } else if (sv_find(l, SV_LIT("mono"), 0) != SV_NPOS || sv_find(l, SV_LIT("courier"), 0) != SV_NPOS ||
               sv_find(l, SV_LIT("consolas"), 0) != SV_NPOS) {
        fam = DOC_FONT_MONO;
    }
    str_free(&lower);
    return fam;
}

// A six-hex-digit colour value as "%x" reads it (v.size() == 6 already
// rules out "auto" (4 chars) on its own).
static bool parse_hex6(const char *v, unsigned int *rgb) {
    return strlen(v) == 6 && sscanf(v, "%x", rgb) == 1;
}

// Walks a <w:p>'s children collecting run text/spans -- recurses into
// <w:hyperlink> (which wraps <w:r> runs) so hyperlinked text isn't
// silently dropped; hyperlink *behavior* (click/navigate) isn't modeled.
/**
 * @brief Walks a <w:p>'s run/hyperlink children, appending text and building DocSpans for formatted runs.
 * @param p_node The <w:p> paragraph node to walk.
 * @param out The paragraph to append text/spans onto.
 */
static void collect_docx_paragraph_runs(const XmlNode *p_node, OfficePara *out) {
    for (size_t i = 0; i < nkids(p_node); i++) {
        const XmlNode *child = p_node->children[i];
        const char *name = xml_node_name(child);
        if (cstr_is(name, "w:r")) {
            const XmlNode *rpr = xml_node_child(child, "w:rPr");
            DocFormat fmt;
            doc_format_init(&fmt);
            if (rpr) {
                fmt.bold = ooxml_bool_on(xml_node_child(rpr, "w:b"));
                fmt.italic = ooxml_bool_on(xml_node_child(rpr, "w:i"));
                fmt.underline = xml_node_child(rpr, "w:u") != NULL;  // presence-only: any w:u val != "none"
                if (fmt.underline) fmt.underline = !cstr_is(attr_str(xml_node_child(rpr, "w:u"), "w:val"), "none");
                fmt.strike = ooxml_bool_on(xml_node_child(rpr, "w:strike"));
                const XmlNode *va = xml_node_child(rpr, "w:vertAlign");
                if (va) {
                    const char *v = attr_str(va, "w:val");
                    fmt.superscript = cstr_is(v, "superscript");
                    fmt.subscript = cstr_is(v, "subscript");
                }
                const XmlNode *rfonts = xml_node_child(rpr, "w:rFonts");
                if (rfonts && has_attr(rfonts, "w:ascii")) fmt.font_family = docx_font_family_from_name(attr_str(rfonts, "w:ascii"));
                const XmlNode *sz = xml_node_child(rpr, "w:sz");
                if (sz) {
                    // w:sz is in half-points.
                    fmt.font_size_pt = (float)xml_attr_as_int(sz, xml_node_attribute(sz, "w:val"), 0) / 2.0f;
                }
                const XmlNode *color = xml_node_child(rpr, "w:color");
                unsigned int rgb = 0;
                if (color && parse_hex6(attr_str(color, "w:val"), &rgb)) {
                    fmt.has_color = true;
                    fmt.color_r = (unsigned char)((rgb >> 16) & 0xff);
                    fmt.color_g = (unsigned char)((rgb >> 8) & 0xff);
                    fmt.color_b = (unsigned char)(rgb & 0xff);
                }
                const XmlNode *shd = xml_node_child(rpr, "w:shd");
                rgb = 0;
                if (shd && parse_hex6(attr_str(shd, "w:fill"), &rgb)) {
                    fmt.has_highlight = true;
                    fmt.highlight_r = (unsigned char)((rgb >> 16) & 0xff);
                    fmt.highlight_g = (unsigned char)((rgb >> 8) & 0xff);
                    fmt.highlight_b = (unsigned char)(rgb & 0xff);
                }
            }
            int start = (int)out->text.len;
            int len = append_docx_run_text(child, &out->text);
            if (len > 0 && !format_is_default(&fmt)) span_push(&out->spans, start, start + len, &fmt);
        } else if (cstr_is(name, "w:hyperlink")) {
            collect_docx_paragraph_runs(child, out);  // recurse: hyperlink wraps <w:r> runs
        }
        // Other paragraph children (bookmarks, fields, etc.) skipped.
    }
}

// Extracts one <w:tc> cell's plain text: concatenates every <w:r>/<w:t> run
// across the cell's <w:p> children (a cell is required by OOXML to hold at
// least one paragraph), joining multiple paragraphs with '\n' -- OfficeTable
// cells are a single flat string (no per-paragraph structure), matching
// this file's own "plain text only" scope note for tables. <w:tab>/<w:br>
// map to '\t'/'\n' the same way collect_docx_paragraph_runs does for
// ordinary paragraph text; run-level formatting (bold/color/etc.) inside a
// cell is dropped, also matching OfficeTable's documented scope.
/**
 * @brief Extracts a <w:tc> table cell's plain text, joining multiple paragraphs with '\n'.
 * @param tc_node The <w:tc> cell node to read.
 * @return The cell's flattened plain text.
 */
static Str docx_cell_text(const XmlNode *tc_node) {
    Str text = STR_INIT;
    bool first_p = true;
    for (size_t i = 0; i < nkids(tc_node); i++) {
        const XmlNode *p = tc_node->children[i];
        if (!node_named(p, "w:p")) continue;
        if (!first_p) str_push(&text, '\n');
        first_p = false;
        for (size_t j = 0; j < p->nchildren; j++) {
            const XmlNode *r = p->children[j];
            if (!node_named(r, "w:r")) continue;
            for (size_t k = 0; k < r->nchildren; k++)
                if (node_named(r->children[k], "w:t")) str_append_cstr(&text, xml_text_get(r->children[k]));
            if (xml_node_child(r, "w:tab")) str_push(&text, '\t');
            if (xml_node_child(r, "w:br")) str_push(&text, '\n');
        }
    }
    return text;
}

// Parses a <w:tbl> into an OfficeTable. Column count is taken from the
// widest <w:tr> (not <w:tblGrid>, which can disagree with actual cell
// counts in the wild) -- shorter rows are padded with empty cells.
/**
 * @brief Parses a <w:tbl> into an OfficeTable, padding shorter rows with empty cells.
 * @param tbl_node The <w:tbl> table node to parse.
 * @return The parsed table, sized rows x (widest row's column count).
 */
static OfficeTable parse_docx_table(const XmlNode *tbl_node) {
    typedef ARRAY(StrList) RowList;
    RowList rows = ARRAY_INIT;
    int max_cols = 0;
    for (size_t i = 0; i < nkids(tbl_node); i++) {
        const XmlNode *tr = tbl_node->children[i];
        if (!node_named(tr, "w:tr")) continue;
        StrList row = STRLIST_INIT;
        for (size_t j = 0; j < tr->nchildren; j++) {
            const XmlNode *tc = tr->children[j];
            if (!node_named(tc, "w:tc")) continue;
            Str cell = docx_cell_text(tc);
            strlist_push(&row, str_view(&cell));
            str_free(&cell);
        }
        max_cols = max_int(max_cols, (int)row.len);
        array_push(&rows, row);
    }
    OfficeTable t;
    t.rows = (int)rows.len;
    t.cols = max_int(1, max_cols);
    t.cells = (StrList)STRLIST_INIT;
    for (size_t i = 0; i < (size_t)t.rows * (size_t)t.cols; i++) strlist_push(&t.cells, SV_LIT(""));
    for (int r = 0; r < t.rows; r++) {
        const StrList *row = &rows.items[r];
        for (int c = 0; c < (int)row->len && c < t.cols; c++) str_set(office_table_cell(&t, r, c), str_view(&row->items[c]));
    }
    for (size_t i = 0; i < rows.len; i++) strlist_free(&rows.items[i]);
    array_free(&rows);
    return t;
}

// Recursively searches a <w:p> for an embedded inline image's
// <a:blip r:embed="rIdN"/> (inside <w:r><w:drawing>...) and returns its
// relationship id. Plain tag-name string matching, not real namespace
// resolution -- consistent with how every other w:/a:/pic: element in this
// file is matched (xml_doc.h has no namespace-aware mode at all).
/**
 * @brief Recursively searches a node's descendants for an <a:blip r:embed="..."/> and returns its relationship id.
 * @param node The node to search within (typically a <w:p>).
 * @param rel_id Receives the relationship id if found.
 * @return True if a blip was found (`rel_id` set); false otherwise.
 */
static bool find_docx_blip_rel_id(const XmlNode *node, Str *rel_id) {
    for (size_t i = 0; i < nkids(node); i++) {
        const XmlNode *child = node->children[i];
        if (cstr_is(xml_node_name(child), "a:blip") && has_attr(child, "r:embed")) {
            str_set(rel_id, sv_from_cstr(attr_str(child, "r:embed")));
            return true;
        }
        if (find_docx_blip_rel_id(child, rel_id)) return true;
    }
    return false;
}

// Loads word/_rels/document.xml.rels (if present -- a docx with no
// relationships at all, e.g. one that never had an image/hyperlink, simply
// yields an empty list) into an Id -> Target lookup, used to resolve an
// <a:blip r:embed="rIdN"/> to its word/media/... zip entry path. A later
// duplicate Id overrides an earlier one (strlist pairs: id, target).
/**
 * @brief Loads word/_rels/document.xml.rels (if present) into id/target pairs.
 * @param bytes Pointer to the .docx file's raw bytes.
 * @param len Length of `bytes` in bytes.
 * @param out Receives alternating id, target strings (empty if the rels part is missing or unreadable).
 */
static void load_docx_relationships(const unsigned char *bytes, size_t len, StrList *out) {
    Str rel_bytes = STR_INIT;
    if (!office_read_zip_entry(bytes, len, "word/_rels/document.xml.rels", &rel_bytes)) return;
    XmlDocument rel_doc;
    xml_document_init(&rel_doc);
    if (xml_document_load(&rel_doc, rel_bytes.ptr, rel_bytes.len, NULL)) {
        const XmlNode *root = xml_node_child(rel_doc.root, "Relationships");
        for (size_t i = 0; i < nkids(root); i++) {
            const XmlNode *rel = root->children[i];
            if (!node_named(rel, "Relationship")) continue;
            const char *id = attr_str(rel, "Id");
            if (!*id) continue;
            bool found = false;
            for (size_t k = 0; k + 1 < out->len; k += 2)
                if (sv_eq_cstr(str_view(&out->items[k]), id)) {
                    str_set(&out->items[k + 1], sv_from_cstr(attr_str(rel, "Target")));
                    found = true;
                    break;
                }
            if (!found) {
                strlist_push_cstr(out, id);
                strlist_push_cstr(out, attr_str(rel, "Target"));
            }
        }
    }
    xml_document_free(&rel_doc);
    str_free(&rel_bytes);
}

/**
 * @brief Parses a <w:p>'s paragraph properties (heading/alignment/list) and run text/spans into `out`.
 * @param p_node The <w:p> paragraph node to parse.
 * @param out The paragraph to populate.
 */
static void parse_docx_paragraph(const XmlNode *p_node, OfficePara *out) {
    const XmlNode *ppr = xml_node_child(p_node, "w:pPr");
    if (ppr) {
        const XmlNode *pstyle = xml_node_child(ppr, "w:pStyle");
        if (pstyle) out->heading_level = docx_heading_level_from_style_name(attr_str(pstyle, "w:val"));
        const XmlNode *jc = xml_node_child(ppr, "w:jc");
        if (jc) {
            const char *v = attr_str(jc, "w:val");
            if (cstr_is(v, "center")) out->align = DOC_ALIGN_CENTER;
            else if (cstr_is(v, "right") || cstr_is(v, "end")) out->align = DOC_ALIGN_RIGHT;
            else if (cstr_is(v, "both") || cstr_is(v, "distribute")) out->align = DOC_ALIGN_JUSTIFY;
        }
        // v1: any <w:numPr> reads as a bullet list -- distinguishing
        // bullet vs. numbered would need resolving numbering.xml's
        // abstractNum format (out of scope, same simplification this file
        // already documents for w:basedOn style cascades). Authoring a
        // *new* Numbered list from inside mep still works (SetOfficeListKind/
        // DOC_LIST_NUMBERED) -- it just doesn't survive a save/reload
        // round-trip as "numbered" specifically (see serialize_docx_paragraph's
        // own comment on why list membership isn't re-emitted on save at
        // all yet).
        if (xml_node_child(ppr, "w:numPr")) out->list_kind = DOC_LIST_BULLET;
    }
    collect_docx_paragraph_runs(p_node, out);
    office_coalesce_spans(&out->spans);
}

static OfficePara *push_para(OfficeDocument *doc) {
    OfficePara p;
    office_para_init(&p);
    array_push(&doc->paragraphs, p);
    return &array_last(&doc->paragraphs);
}

bool office_load_docx(const unsigned char *bytes, size_t len, OfficeDocument *out, Str *error) {
    Str xml_bytes = STR_INIT;
    if (!office_read_zip_entry(bytes, len, "word/document.xml", &xml_bytes)) {
        str_set(error, SV_LIT("not a valid .docx (missing word/document.xml)"));
        return false;
    }
    XmlDocument doc;
    xml_document_init(&doc);
    Str desc = STR_INIT;
    bool ok = xml_document_load(&doc, xml_bytes.ptr, xml_bytes.len, &desc);
    str_free(&xml_bytes);
    const XmlNode *body = NULL;
    if (!ok) {
        str_set(error, SV_LIT("malformed word/document.xml: "));
        str_append(error, str_view(&desc));
    } else {
        body = xml_node_child(xml_node_child(doc.root, "w:document"), "w:body");
        if (!body) {
            str_set(error, SV_LIT("word/document.xml has no <w:body>"));
            ok = false;
        }
    }
    str_free(&desc);
    if (!ok) {
        xml_document_free(&doc);
        return false;
    }
    office_doc_clear(out);
    str_set(&out->source_format, SV_LIT("docx"));
    StrList rels = STRLIST_INIT;
    load_docx_relationships(bytes, len, &rels);
    // Walks every direct <w:body> child in document order (not just <w:p>)
    // so a <w:tbl>'s position relative to surrounding paragraphs is
    // preserved -- a table isn't itself a paragraph, so it gets its own
    // fresh empty anchor paragraph pointing at it (OfficePara::table_ref),
    // matching how Editor::InsertOfficeTablePrompt anchors a freshly
    // inserted table to the (usually empty) paragraph the cursor was on.
    // An inline image lives *inside* one of the paragraph's own <w:r>
    // elements (<w:r><w:drawing>...<a:blip r:embed="rIdN"/>...), so unlike
    // a table it needs no synthetic anchor -- the paragraph it's already
    // part of becomes the anchor via OfficePara::image_ref.
    for (size_t i = 0; i < body->nchildren; i++) {
        const XmlNode *child = body->children[i];
        const char *name = xml_node_name(child);
        if (cstr_is(name, "w:p")) {
            OfficePara p;
            office_para_init(&p);
            parse_docx_paragraph(child, &p);
            Str rel_id = STR_INIT;
            if (find_docx_blip_rel_id(child, &rel_id)) {
                const Str *target = NULL;
                for (size_t k = 0; k + 1 < rels.len; k += 2)
                    if (sv_eq(str_view(&rels.items[k]), str_view(&rel_id))) target = &rels.items[k + 1];
                if (target) {
                    Str media_path = STR_INIT;
                    if (target->len && target->ptr[0] == '/') {
                        str_set(&media_path, sv_tail(str_view(target), 1));
                    } else {
                        str_set(&media_path, SV_LIT("word/"));
                        str_append(&media_path, str_view(target));
                    }
                    Str img_bytes = STR_INIT;
                    if (office_read_zip_entry(bytes, len, str_cstr(&media_path), &img_bytes)) {
                        ImageData probe;
                        image_data_init(&probe);
                        if (image_data_load(&probe, (const unsigned char *)img_bytes.ptr, img_bytes.len)) {
                            OfficeImage img;
                            img.bytes = img_bytes;
                            img_bytes = (Str)STR_INIT;
                            img.natural_w = probe.width;
                            img.natural_h = probe.height;
                            array_push(&out->images, img);
                            p.image_ref = (int)out->images.len - 1;
                        }
                        image_data_free(&probe);
                    }
                    str_free(&img_bytes);
                    str_free(&media_path);
                }
            }
            str_free(&rel_id);
            array_push(&out->paragraphs, p);
        } else if (cstr_is(name, "w:tbl")) {
            OfficeTable t = parse_docx_table(child);
            array_push(&out->tables, t);
            push_para(out)->table_ref = (int)out->tables.len - 1;
        }
    }
    if (out->paragraphs.len == 0) push_para(out);  // never render a zero-paragraph doc
    strlist_free(&rels);
    xml_document_free(&doc);
    return true;
}

// ============================================================================
// DOCX save-back
// ============================================================================

// Appends <w:t xml:space="preserve"> / <w:tab/> / <w:br/> children to `r`
// for text[s,e), split on embedded '\t'/'\n' -- the reverse of
// append_docx_run_text's <w:tab/>/<w:br/> -> character mapping -- so
// multiple sibling elements share one run's <w:rPr>, matching how a real
// producer represents "bold text<tab/>more bold text".
static void append_docx_text_segments(XmlNode *r, StrView text, size_t s, size_t e) {
    size_t seg_start = s;
    for (size_t i = s; i <= e; i++) {
        bool at_end = i == e;
        bool is_tab = !at_end && text.ptr[i] == '\t';
        bool is_br = !at_end && text.ptr[i] == '\n';
        if (is_tab || is_br || at_end) {
            if (i > seg_start) {
                XmlNode *t = xml_node_append_element(r, "w:t");
                set_attr(t, "xml:space", "preserve");
                Str seg = str_from(sv_sub(text, seg_start, i - seg_start));
                xml_text_set(t, str_cstr(&seg));
                str_free(&seg);
            }
            if (is_tab) xml_node_append_element(r, "w:tab");
            else if (is_br) xml_node_append_element(r, "w:br");
            seg_start = i + 1;
        }
    }
}

/**
 * @brief Appends one <w:r> run covering [s,e) of `p->text`, with `fmt`'s properties and tab/break splitting.
 * @param p The paragraph being serialized.
 * @param p_node The <w:p> node to append onto.
 * @param s Start offset into `p->text`.
 * @param e End offset into `p->text` (no-op if e<=s).
 * @param fmt The format to render as this run's <w:rPr>.
 */
static void emit_docx_run(const OfficePara *p, XmlNode *p_node, int s, int e, const DocFormat *fmt) {
    if (e <= s) return;
    XmlNode *r = xml_node_append_element(p_node, "w:r");
    if (!format_is_default(fmt)) {
        XmlNode *rpr = xml_node_append_element(r, "w:rPr");
        if (fmt->font_family != DOC_FONT_SANS) {
            const char *fam = fmt->font_family == DOC_FONT_SERIF ? "Liberation Serif" : "Liberation Mono";
            XmlNode *rfonts = xml_node_append_element(rpr, "w:rFonts");
            set_attr(rfonts, "w:ascii", fam);
            set_attr(rfonts, "w:hAnsi", fam);
        }
        if (fmt->bold) xml_node_append_element(rpr, "w:b");
        if (fmt->italic) xml_node_append_element(rpr, "w:i");
        if (fmt->underline) set_attr(xml_node_append_element(rpr, "w:u"), "w:val", "single");
        if (fmt->strike) xml_node_append_element(rpr, "w:strike");
        if (fmt->superscript) set_attr(xml_node_append_element(rpr, "w:vertAlign"), "w:val", "superscript");
        else if (fmt->subscript) set_attr(xml_node_append_element(rpr, "w:vertAlign"), "w:val", "subscript");
        if (fmt->font_size_pt > 0.0f) {
            // w:sz is in half-points.
            int half_pt = max_int(1, (int)lroundf(fmt->font_size_pt * 2.0f));
            set_attr_int(xml_node_append_element(rpr, "w:sz"), "w:val", half_pt);
        }
        if (fmt->has_color) {
            char hex[7];
            snprintf(hex, sizeof(hex), "%02X%02X%02X", fmt->color_r, fmt->color_g, fmt->color_b);
            set_attr(xml_node_append_element(rpr, "w:color"), "w:val", hex);
        }
        if (fmt->has_highlight) {
            char hex[7];
            snprintf(hex, sizeof(hex), "%02X%02X%02X", fmt->highlight_r, fmt->highlight_g, fmt->highlight_b);
            XmlNode *shd = xml_node_append_element(rpr, "w:shd");
            set_attr(shd, "w:val", "clear");
            set_attr(shd, "w:color", "auto");
            set_attr(shd, "w:fill", hex);
        }
    }
    append_docx_text_segments(r, str_view(&p->text), (size_t)s, (size_t)e);
}

// Builds `p_node`'s children (<w:pPr>, then a <w:r> per format run) from
// `p`. Walks `p->spans` plus the implicit default-format gaps between them
// -- the same segmentation BuildOfficeFormatRuns (main.cpp) computes for
// rendering, duplicated here in miniature rather than shared across the
// raylib/non-raylib boundary those two files deliberately keep (see
// office_doc.h's own top-of-file comment).
/**
 * @brief Builds a <w:p> node's paragraph properties and format-run children from an OfficePara.
 * @param p The paragraph to serialize.
 * @param p_node The <w:p> XML node to append children onto.
 */
static void serialize_docx_paragraph(const OfficePara *p, XmlNode *p_node) {
    if (p->heading_level > 0 || p->align != DOC_ALIGN_LEFT) {
        XmlNode *ppr = xml_node_append_element(p_node, "w:pPr");
        if (p->heading_level > 0) {
            char style[32];
            snprintf(style, sizeof style, "Heading%d", p->heading_level);
            set_attr(xml_node_append_element(ppr, "w:pStyle"), "w:val", style);
        }
        if (p->align != DOC_ALIGN_LEFT) {
            const char *val = p->align == DOC_ALIGN_CENTER ? "center" : p->align == DOC_ALIGN_RIGHT ? "right" : "both";
            set_attr(xml_node_append_element(ppr, "w:jc"), "w:val", val);
        }
    }

    DocFormat def;
    doc_format_init(&def);
    int pos = 0;
    for (size_t i = 0; i < p->spans.len; i++) {
        const DocSpan *sp = &p->spans.items[i];
        if (sp->start > pos) emit_docx_run(p, p_node, pos, sp->start, &def);
        emit_docx_run(p, p_node, sp->start, sp->end, &sp->fmt);
        pos = max_int(pos, sp->end);
    }
    if (pos < (int)p->text.len) emit_docx_run(p, p_node, pos, (int)p->text.len, &def);
    // An empty paragraph (p->text empty, no spans) legitimately ends up
    // with zero <w:r> children -- Word tolerates a bare <w:p/>.
}

// Builds a <w:tbl> from an OfficeTable: explicit single-line borders on
// every edge (so the grid mep itself always draws is visible when the file
// is reopened elsewhere too, rather than depending on a table style being
// present) and equal-width columns via a fixed <w:tblGrid> -- OfficeTable
// has no per-column width model (office_doc.h's own scope note), so this
// is a deliberate v1 simplification, not a preserved original width. Every
// cell gets exactly one <w:p> (OOXML requires at least one), with a run
// per non-empty '\t'/'\n'-delimited segment, mirroring emit_docx_run's own
// segmentation above but without per-run <w:rPr> since table cells carry
// no formatting.
/**
 * @brief Builds a <w:tbl> node from an OfficeTable, with visible borders and equal-width columns.
 * @param t The table to serialize.
 * @param tbl_node The <w:tbl> XML node to append children onto.
 */
static void serialize_docx_table(const OfficeTable *t, XmlNode *tbl_node) {
    static const char *const edges[] = {"w:top", "w:left", "w:bottom", "w:right", "w:insideH", "w:insideV"};
    XmlNode *tbl_pr = xml_node_append_element(tbl_node, "w:tblPr");
    XmlNode *borders = xml_node_append_element(tbl_pr, "w:tblBorders");
    for (size_t i = 0; i < sizeof edges / sizeof edges[0]; i++) {
        XmlNode *b = xml_node_append_element(borders, edges[i]);
        set_attr(b, "w:val", "single");
        set_attr_int(b, "w:sz", 4);
        set_attr_int(b, "w:space", 0);
        set_attr(b, "w:color", "000000");
    }
    enum { kColWidthTwips = 2000 };
    XmlNode *grid = xml_node_append_element(tbl_node, "w:tblGrid");
    for (int c = 0; c < t->cols; c++) set_attr_int(xml_node_append_element(grid, "w:gridCol"), "w:w", kColWidthTwips);
    for (int r = 0; r < t->rows; r++) {
        XmlNode *tr = xml_node_append_element(tbl_node, "w:tr");
        for (int c = 0; c < t->cols; c++) {
            XmlNode *tc = xml_node_append_element(tr, "w:tc");
            XmlNode *tc_pr = xml_node_append_element(tc, "w:tcPr");
            XmlNode *tc_w = xml_node_append_element(tc_pr, "w:tcW");
            set_attr_int(tc_w, "w:w", kColWidthTwips);
            set_attr(tc_w, "w:type", "dxa");
            XmlNode *p_node = xml_node_append_element(tc, "w:p");
            const Str *txt = office_table_cell(t, r, c);
            if (txt->len == 0) continue;
            XmlNode *run = xml_node_append_element(p_node, "w:r");
            append_docx_text_segments(run, str_view(txt), 0, txt->len);
        }
    }
}

// Builds a minimal-but-valid inline <w:drawing> (WordprocessingML's
// wp:inline shape, wrapping a:graphic/a:graphicData/pic:pic) referencing
// `rel_id` inside `r_node` (a fresh <w:r> the caller already appended to
// the paragraph). Every namespace this needs (wp/a/pic/r) is declared
// directly on the elements that introduce them rather than relying on the
// document root already declaring them -- self-contained regardless of
// what the original document.xml's root happened to declare. Width/height
// are converted px -> EMU at a 96 DPI assumption (the same implicit
// assumption OfficeImage::natural_w/h's pixel dimensions carry everywhere
// else in this codebase) and capped to 6 inches wide, matching main.cpp's
// own render-time "cap to the pane's content width" behavior.
/**
 * @brief Builds a minimal inline <w:drawing> referencing an image relationship inside a run node.
 * @param img The image whose natural dimensions size the drawing (converted px -> EMU, capped to 6in wide).
 * @param r_node The <w:r> run node to append the drawing onto.
 * @param rel_id The relationship id (<a:blip r:embed="...">) pointing at the image part.
 */
static void serialize_docx_drawing(const OfficeImage *img, XmlNode *r_node, const char *rel_id) {
    const long long kEmuPerPx = 9525;
    const long long kMaxWidthEmu = 5486400;  // 6 inches
    long long w = (long long)img->natural_w * kEmuPerPx;
    long long h = (long long)img->natural_h * kEmuPerPx;
    if (w > kMaxWidthEmu) {
        h = h * kMaxWidthEmu / w;
        w = kMaxWidthEmu;
    }
    char w_str[32], h_str[32];
    snprintf(w_str, sizeof w_str, "%lld", w < 1 ? 1LL : w);
    snprintf(h_str, sizeof h_str, "%lld", h < 1 ? 1LL : h);

    XmlNode *drawing = xml_node_append_element(r_node, "w:drawing");
    XmlNode *inline_node = xml_node_append_element(drawing, "wp:inline");
    set_attr(inline_node, "xmlns:wp", "http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing");
    set_attr(inline_node, "distT", "0");
    set_attr(inline_node, "distB", "0");
    set_attr(inline_node, "distL", "0");
    set_attr(inline_node, "distR", "0");
    XmlNode *extent = xml_node_append_element(inline_node, "wp:extent");
    set_attr(extent, "cx", w_str);
    set_attr(extent, "cy", h_str);
    XmlNode *doc_pr = xml_node_append_element(inline_node, "wp:docPr");
    set_attr(doc_pr, "id", "1");
    set_attr(doc_pr, "name", "Picture");
    XmlNode *graphic = xml_node_append_element(inline_node, "a:graphic");
    set_attr(graphic, "xmlns:a", "http://schemas.openxmlformats.org/drawingml/2006/main");
    XmlNode *graphic_data = xml_node_append_element(graphic, "a:graphicData");
    set_attr(graphic_data, "uri", "http://schemas.openxmlformats.org/drawingml/2006/picture");
    XmlNode *pic = xml_node_append_element(graphic_data, "pic:pic");
    set_attr(pic, "xmlns:pic", "http://schemas.openxmlformats.org/drawingml/2006/picture");
    XmlNode *nv_pic_pr = xml_node_append_element(pic, "pic:nvPicPr");
    XmlNode *cnv_pr = xml_node_append_element(nv_pic_pr, "pic:cNvPr");
    set_attr(cnv_pr, "id", "0");
    set_attr(cnv_pr, "name", "Picture");
    xml_node_append_element(nv_pic_pr, "pic:cNvPicPr");
    XmlNode *blip_fill = xml_node_append_element(pic, "pic:blipFill");
    XmlNode *blip = xml_node_append_element(blip_fill, "a:blip");
    set_attr(blip, "xmlns:r", "http://schemas.openxmlformats.org/officeDocument/2006/relationships");
    set_attr(blip, "r:embed", rel_id);
    xml_node_append_element(xml_node_append_element(blip_fill, "a:stretch"), "a:fillRect");
    XmlNode *sp_pr = xml_node_append_element(pic, "pic:spPr");
    XmlNode *xfrm = xml_node_append_element(sp_pr, "a:xfrm");
    XmlNode *off = xml_node_append_element(xfrm, "a:off");
    set_attr(off, "x", "0");
    set_attr(off, "y", "0");
    XmlNode *ext = xml_node_append_element(xfrm, "a:ext");
    set_attr(ext, "cx", w_str);
    set_attr(ext, "cy", h_str);
    XmlNode *prst_geom = xml_node_append_element(sp_pr, "a:prstGeom");
    set_attr(prst_geom, "prst", "rect");
    xml_node_append_element(prst_geom, "a:avLst");
}

// Loads `name` out of the archive and parses it; false (doc left empty)
// when it is missing or does not parse.
static bool load_zip_xml(const unsigned char *bytes, size_t len, const char *name, XmlDocument *doc) {
    Str data = STR_INIT;
    bool ok = office_read_zip_entry(bytes, len, name, &data) && xml_document_load(doc, data.ptr, data.len, NULL);
    str_free(&data);
    return ok;
}

static void push_entry(ZipEntries *entries, const char *name, StrView data) {
    zip_entries_push(entries, sv_from_cstr(name), data, false);
}

static void push_xml_entry(ZipEntries *entries, const char *name, const XmlDocument *doc) {
    Str s = STR_INIT;
    xml_document_save(doc, &s);
    push_entry(entries, name, str_view(&s));
    str_free(&s);
}

bool office_save_docx(const OfficeDocument *doc, const unsigned char *original_bytes, size_t original_len, Str *out,
                      Str *error) {
    Str xml_bytes = STR_INIT;
    if (!office_read_zip_entry(original_bytes, original_len, "word/document.xml", &xml_bytes)) {
        str_set(error, SV_LIT("not a valid .docx (missing word/document.xml)"));
        return false;
    }
    XmlDocument xml;
    xml_document_init(&xml);
    Str desc = STR_INIT;
    bool ok = xml_document_load(&xml, xml_bytes.ptr, xml_bytes.len, &desc);
    str_free(&xml_bytes);
    XmlNode *body = NULL;
    if (!ok) {
        str_set(error, SV_LIT("malformed word/document.xml: "));
        str_append(error, str_view(&desc));
    } else {
        body = xml_node_child(xml_node_child(xml.root, "w:document"), "w:body");
        if (!body) {
            str_set(error, SV_LIT("word/document.xml has no <w:body>"));
            ok = false;
        }
    }
    str_free(&desc);
    if (!ok) {
        xml_document_free(&xml);
        return false;
    }

    // Removes every existing <w:p>/<w:tbl>, remembering the first <w:sectPr>
    // (page setup) as the insertion anchor so freshly-built paragraphs/
    // tables land before it -- OOXML requires w:sectPr, if present, to be
    // w:body's last child.
    const XmlNode *anchor = NULL;
    for (XmlNode *child = xml_node_first_child(body); child;) {
        XmlNode *next = xml_node_next_sibling(child);
        const char *name = xml_node_name(child);
        if (cstr_is(name, "w:p") || cstr_is(name, "w:tbl")) {
            xml_node_remove_child(body, child);
        } else if (cstr_is(name, "w:sectPr") && !anchor) {
            anchor = child;
        }
        child = next;
    }
    // Every image in doc->images gets a fresh word/media/ part + relationship
    // this save, in index order -- rel_id/filename are namespaced with a
    // "mep" prefix specifically so they can never collide with whatever
    // Word-generated rIds/media names the original document.xml.rels
    // already has, sidestepping the need to scan for the highest existing
    // rId. A pre-existing (round-tripped, unchanged) image gets re-added as
    // a new part too rather than reusing its original one -- simpler than
    // tracking per-image provenance, at the cost of leaving the original
    // now-unreferenced media part+relationship behind as harmless (if
    // slightly wasteful) dead weight in the saved file, a documented v1
    // simplification. (rel ids are "rIdMep<i+1>", files
    // "mepimage<i+1>.<ext>".)
    const size_t nimg = doc->images.len;

    for (size_t i = 0; i < doc->paragraphs.len; i++) {
        const OfficePara *p = &doc->paragraphs.items[i];
        XmlNode *p_node = anchor ? xml_node_insert_element_before(body, "w:p", anchor) : xml_node_append_element(body, "w:p");
        serialize_docx_paragraph(p, p_node);
        if (p->table_ref >= 0 && p->table_ref < (int)doc->tables.len) {
            XmlNode *tbl_node =
                anchor ? xml_node_insert_element_before(body, "w:tbl", anchor) : xml_node_append_element(body, "w:tbl");
            serialize_docx_table(&doc->tables.items[p->table_ref], tbl_node);
        }
        if (p->image_ref >= 0 && p->image_ref < (int)nimg) {
            char rel_id[40];
            snprintf(rel_id, sizeof rel_id, "rIdMep%d", p->image_ref + 1);
            XmlNode *r_node = xml_node_append_element(p_node, "w:r");
            serialize_docx_drawing(&doc->images.items[p->image_ref], r_node, rel_id);
        }
    }

    ZipEntries entries = {NULL, 0, 0};
    push_xml_entry(&entries, "word/document.xml", &xml);
    xml_document_free(&xml);

    if (nimg) {
        // word/_rels/document.xml.rels: load the original (if the document
        // never had any relationships at all -- no hyperlinks, no styles
        // reference, vanishingly rare but possible -- build a fresh minimal
        // one) and append one <Relationship> per new image.
        XmlDocument rels_doc;
        xml_document_init(&rels_doc);
        XmlNode *rels_root = NULL;
        if (load_zip_xml(original_bytes, original_len, "word/_rels/document.xml.rels", &rels_doc))
            rels_root = xml_node_child(rels_doc.root, "Relationships");
        if (!rels_root) {
            xml_document_reset(&rels_doc);
            rels_root = xml_node_append_element(rels_doc.root, "Relationships");
            set_attr(rels_root, "xmlns", "http://schemas.openxmlformats.org/package/2006/relationships");
        }
        for (size_t i = 0; i < nimg; i++) {
            const char *ext = office_sniff_image_ext(str_view(&doc->images.items[i].bytes));
            char buf[64];
            XmlNode *rel = xml_node_append_element(rels_root, "Relationship");
            snprintf(buf, sizeof buf, "rIdMep%zu", i + 1);
            set_attr(rel, "Id", buf);
            set_attr(rel, "Type", "http://schemas.openxmlformats.org/officeDocument/2006/relationships/image");
            snprintf(buf, sizeof buf, "media/mepimage%zu.%s", i + 1, ext);
            set_attr(rel, "Target", buf);
        }
        push_xml_entry(&entries, "word/_rels/document.xml.rels", &rels_doc);
        xml_document_free(&rels_doc);

        // [Content_Types].xml: add a <Default Extension="..."> for any
        // image extension not already declared (a docx that never had an
        // image before commonly lacks these entirely).
        XmlDocument ct_doc;
        xml_document_init(&ct_doc);
        XmlNode *types_root = NULL;
        if (load_zip_xml(original_bytes, original_len, "[Content_Types].xml", &ct_doc))
            types_root = xml_node_child(ct_doc.root, "Types");
        if (types_root) {
            StrList seen_exts = STRLIST_INIT;
            for (size_t i = 0; i < nimg; i++) {
                const char *ext = office_sniff_image_ext(str_view(&doc->images.items[i].bytes));
                bool seen = false;
                for (size_t k = 0; k < seen_exts.len; k++) seen = seen || sv_eq_cstr(str_view(&seen_exts.items[k]), ext);
                if (seen) continue;
                strlist_push_cstr(&seen_exts, ext);
                bool found = false;
                for (size_t k = 0; k < types_root->nchildren; k++) {
                    const XmlNode *d = types_root->children[k];
                    if (node_named(d, "Default") && cstr_is(attr_str(d, "Extension"), ext)) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    XmlNode *d = xml_node_append_element(types_root, "Default");
                    set_attr(d, "Extension", ext);
                    set_attr(d, "ContentType", office_mime_for_image_ext(sv_from_cstr(ext)));
                }
            }
            strlist_free(&seen_exts);
            push_xml_entry(&entries, "[Content_Types].xml", &ct_doc);
        }
        xml_document_free(&ct_doc);

        for (size_t i = 0; i < nimg; i++) {
            char name[64];
            snprintf(name, sizeof name, "word/media/mepimage%zu.%s", i + 1,
                     office_sniff_image_ext(str_view(&doc->images.items[i].bytes)));
            push_entry(&entries, name, str_view(&doc->images.items[i].bytes));
        }
    }

    ok = office_write_zip_replacing_entries(original_bytes, original_len, entries.items, entries.len, out, error);
    zip_entries_free(&entries);
    return ok;
}
