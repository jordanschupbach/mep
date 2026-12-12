// gmtime_r (POSIX).
#define _POSIX_C_SOURCE 200809L

#include "pdf_writer.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"
#include "deflate.h"
#include "pdf_crypt.h"

// -- small PdfObj constructors ---------------------------------------

static PdfObj obj_name(const char *n) {
    PdfObj o = PDF_OBJ_INIT;
    o.type = PDF_NAME;
    o.str_val = str_from_cstr(n);
    return o;
}
static PdfObj obj_int(long long v) {
    PdfObj o = PDF_OBJ_INIT;
    o.type = PDF_INT;
    o.int_val = v;
    return o;
}
static PdfObj obj_real(double v) {
    PdfObj o = PDF_OBJ_INIT;
    o.type = PDF_REAL;
    o.real_val = v;
    return o;
}
static PdfObj obj_raw_string(StrView bytes) {
    PdfObj o = PDF_OBJ_INIT;
    o.type = PDF_STRING;
    o.str_val = str_from(bytes);
    return o;
}
static PdfObj obj_bool(bool b) {
    PdfObj o = PDF_OBJ_INIT;
    o.type = PDF_BOOL;
    o.bool_val = b;
    return o;
}
static PdfObj obj_ref(int num, int gen) {
    PdfObj o = PDF_OBJ_INIT;
    o.type = PDF_REFERENCE;
    o.ref_val.num = num;
    o.ref_val.gen = gen;
    return o;
}
static PdfObj obj_array(void) {
    PdfObj o = PDF_OBJ_INIT;
    o.type = PDF_ARRAY;
    return o;
}
static PdfObj obj_dict(void) {
    PdfObj o = PDF_OBJ_INIT;
    o.type = PDF_DICT;
    return o;
}
// d[key] = *v, taking `*v`.
static void dict_set(PdfObj *d, const char *key, PdfObj v) { pdf_obj_move(pdf_dict_put(d, sv_from_cstr(key)), &v); }
static void array_add(PdfObj *a, PdfObj v) { pdf_array_push(a, &v); }

// A PDF *text* string (spec 7.9.2.2): pure-ASCII goes out as-is; anything
// with a byte >= 0x80 is emitted as UTF-16BE with a leading BOM so readers
// render Unicode correctly. The returned bytes go into a String Object and
// are literal-escaped by the serializer. (pdf_annots.c reverses this: a
// FEFF-prefixed /Contents is decoded back to UTF-8.)
static Str to_pdf_text_bytes(StrView utf8) {
    bool ascii = true;
    for (size_t i = 0; i < utf8.len; ++i) {
        if ((unsigned char)utf8.ptr[i] >= 0x80) {
            ascii = false;
            break;
        }
    }
    if (ascii) return str_from(utf8);
    Str out = str_from_cstr("\xFE\xFF");  // UTF-16BE BOM
    size_t i = 0;
    while (i < utf8.len) {
        unsigned char c = (unsigned char)utf8.ptr[i];
        uint32_t cp = 0;
        int n = 0;
        if (c < 0x80) {
            cp = c;
            n = 1;
        } else if ((c >> 5) == 0x6) {
            cp = c & 0x1F;
            n = 2;
        } else if ((c >> 4) == 0xE) {
            cp = c & 0x0F;
            n = 3;
        } else if ((c >> 3) == 0x1E) {
            cp = c & 0x07;
            n = 4;
        } else {
            cp = 0xFFFD;
            n = 1;
        }
        if (i + (size_t)n > utf8.len) {
            cp = 0xFFFD;
            n = 1;
        }
        for (int k = 1; k < n; ++k) cp = (cp << 6) | (uint32_t)((unsigned char)utf8.ptr[i + (size_t)k] & 0x3F);
        i += (size_t)n;
        uint32_t units[2];
        int nunits = 0;
        if (cp <= 0xFFFF) {
            units[nunits++] = cp;
        } else {
            cp -= 0x10000;
            units[nunits++] = 0xD800 + (cp >> 10);
            units[nunits++] = 0xDC00 + (cp & 0x3FF);
        }
        for (int k = 0; k < nunits; ++k) {
            str_push(&out, (char)((units[k] >> 8) & 0xFF));
            str_push(&out, (char)(units[k] & 0xFF));
        }
    }
    return out;
}

static PdfObj obj_text(StrView utf8) {
    PdfObj o = PDF_OBJ_INIT;
    o.type = PDF_STRING;
    o.str_val = to_pdf_text_bytes(utf8);
    return o;
}

static bool is_regular_name_char(unsigned char c) {
    if (c < 0x21 || c > 0x7E) return false;
    switch (c) {
        case '#':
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
            return false;
        default:
            return true;
    }
}

void pdfwrite_format_real(double x, Str *out) {
    if (x == 0.0) {  // also normalises -0
        str_push(out, '0');
        return;
    }
    char buf[64];
    snprintf(buf, sizeof buf, "%.5f", x);
    size_t n = strlen(buf);
    // Trim trailing zeros, then a trailing '.'.
    while (n > 0 && buf[n - 1] == '0') --n;
    if (n > 0 && buf[n - 1] == '.') --n;
    if (n == 2 && buf[0] == '-' && buf[1] == '0') {
        str_push(out, '0');
        return;
    }
    str_append_n(out, buf, n);
}

void pdfwrite_encode_name(StrView name, Str *out) {
    for (size_t i = 0; i < name.len; ++i) {
        unsigned char c = (unsigned char)name.ptr[i];
        if (is_regular_name_char(c))
            str_push(out, (char)c);
        else
            str_appendf(out, "#%02X", c);
    }
}

void pdfwrite_encode_literal_string(StrView bytes, Str *out) {
    str_push(out, '(');
    for (size_t i = 0; i < bytes.len; ++i) {
        unsigned char c = (unsigned char)bytes.ptr[i];
        switch (c) {
            case '(': str_append_cstr(out, "\\("); break;
            case ')': str_append_cstr(out, "\\)"); break;
            case '\\': str_append_cstr(out, "\\\\"); break;
            case '\r': str_append_cstr(out, "\\r"); break;
            case '\n': str_append_cstr(out, "\\n"); break;
            case '\t': str_append_cstr(out, "\\t"); break;
            case '\b': str_append_cstr(out, "\\b"); break;
            case '\f': str_append_cstr(out, "\\f"); break;
            default:
                if (c < 0x20 || c >= 0x7F)
                    str_appendf(out, "\\%03o", c);
                else
                    str_push(out, (char)c);
        }
    }
    str_push(out, ')');
}

void pdfwrite_date_string(time_t t, Str *out) {
    struct tm tm_utc;
    memset(&tm_utc, 0, sizeof tm_utc);
#if defined(_WIN32)
    gmtime_s(&tm_utc, &t);
#else
    gmtime_r(&t, &tm_utc);
#endif
    char buf[32];
    snprintf(buf, sizeof buf, "D:%04d%02d%02d%02d%02d%02d+00'00'", tm_utc.tm_year + 1900, tm_utc.tm_mon + 1,
             tm_utc.tm_mday, tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec);
    str_append_cstr(out, buf);
}

void pdfwrite_serialize_value(const PdfObj *v, Str *out) {
    switch (v->type) {
        case PDF_NULL:
            str_append_cstr(out, "null");
            break;
        case PDF_BOOL:
            str_append_cstr(out, v->bool_val ? "true" : "false");
            break;
        case PDF_INT:
            str_appendf(out, "%lld", v->int_val);
            break;
        case PDF_REAL:
            pdfwrite_format_real(v->real_val, out);
            break;
        case PDF_NAME:
            str_push(out, '/');
            pdfwrite_encode_name(str_view(&v->str_val), out);
            break;
        case PDF_STRING:
            pdfwrite_encode_literal_string(str_view(&v->str_val), out);
            break;
        case PDF_REFERENCE:
            str_appendf(out, "%d %d R", v->ref_val.num, v->ref_val.gen);
            break;
        case PDF_ARRAY:
            str_push(out, '[');
            for (size_t i = 0; i < v->array_val.len; ++i) {
                if (i) str_push(out, ' ');
                pdfwrite_serialize_value(&v->array_val.items[i], out);
            }
            str_push(out, ']');
            break;
        case PDF_DICT:
            str_append_cstr(out, "<<");
            for (size_t i = 0; i < v->dict_val.len; ++i) {
                str_append_cstr(out, " /");
                pdfwrite_encode_name(str_view(&v->dict_val.items[i].key), out);
                str_push(out, ' ');
                pdfwrite_serialize_value(&v->dict_val.items[i].value, out);
            }
            str_append_cstr(out, " >>");
            break;
    }
}

void pdfwrite_serialize_indirect_object(int num, int gen, const PdfObj *dict, const StrView *stream_body, bool compress,
                                        Str *out) {
    str_appendf(out, "%d %d obj\n", num, gen);
    if (stream_body) {
        Str payload = STR_INIT;
        PdfObj d = PDF_OBJ_INIT;  // augment a copy with /Length (+ /Filter)
        pdf_obj_copy(&d, dict);
        if (compress) {
            deflate_zlib((const unsigned char *)stream_body->ptr, stream_body->len, &payload);
            dict_set(&d, "Filter", obj_name("FlateDecode"));
        } else {
            str_append(&payload, *stream_body);
        }
        dict_set(&d, "Length", obj_int((long long)payload.len));
        pdfwrite_serialize_value(&d, out);
        str_append_cstr(out, "\nstream\n");
        str_append(out, str_view(&payload));
        str_append_cstr(out, "\nendstream\nendobj\n");
        pdf_obj_free(&d);
        str_free(&payload);
    } else {
        pdfwrite_serialize_value(dict, out);
        str_append_cstr(out, "\nendobj\n");
    }
}

// The byte offset the file's most recent `startxref` points at -- the
// /Prev target for our appended section. Same backward scan pdf_xref.c
// uses. Returns -1 if none (should not happen for a loaded document).
static long long find_last_startxref(const unsigned char *data, size_t len) {
    static const char kKey[] = "startxref";
    const size_t klen = sizeof kKey - 1;
    if (len < klen) return -1;
    size_t p = len - klen;
    while (memcmp(data + p, kKey, klen) != 0) {
        if (p == 0) return -1;
        --p;
    }
    p += klen;
    while (p < len && (data[p] == ' ' || data[p] == '\r' || data[p] == '\n' || data[p] == '\t')) ++p;
    long long v = 0;
    bool any = false;
    while (p < len && data[p] >= '0' && data[p] <= '9') {
        // Wraps like the signed arithmetic it stands for, without the overflow.
        v = (long long)((unsigned long long)v * 10u + (unsigned long long)(data[p] - '0'));
        ++p;
        any = true;
    }
    return any ? v : -1;
}

static PdfObj rect_array(const double r[4]) {
    PdfObj a = obj_array();
    for (int i = 0; i < 4; ++i) array_add(&a, obj_real(r[i]));
    return a;
}

static PdfObj color_array(const double c[3]) {
    PdfObj a = obj_array();
    for (int i = 0; i < 3; ++i) array_add(&a, obj_real(c[i]));
    return a;
}

static void date_or_now(const PdfMarkupAnnot *a, time_t now, Str *out) {
    if (a->modified.len == 0)
        pdfwrite_date_string(now, out);
    else
        str_append(out, str_view(&a->modified));
}

// Appearance-stream Form XObject for a highlight: one Multiply-blended
// filled rectangle per quad, in the annotation's own colour, so the
// underlying glyphs stay visible. BBox == /Rect, identity matrix, so the
// content coordinates are the page coordinates the QuadPoints use.
static PdfObj build_highlight_ap_dict(const PdfMarkupAnnot *a) {
    PdfObj gs0 = obj_dict();  // << /BM /Multiply /ca <opacity> >>
    dict_set(&gs0, "BM", obj_name("Multiply"));
    dict_set(&gs0, "ca", obj_real(a->opacity));
    PdfObj ext = obj_dict();
    dict_set(&ext, "GS0", gs0);
    PdfObj resources = obj_dict();
    dict_set(&resources, "ExtGState", ext);
    PdfObj group = obj_dict();
    dict_set(&group, "S", obj_name("Transparency"));
    dict_set(&group, "CS", obj_name("DeviceRGB"));
    PdfObj d = obj_dict();
    dict_set(&d, "Type", obj_name("XObject"));
    dict_set(&d, "Subtype", obj_name("Form"));
    dict_set(&d, "FormType", obj_int(1));
    dict_set(&d, "BBox", rect_array(a->rect));
    dict_set(&d, "Group", group);
    dict_set(&d, "Resources", resources);
    return d;
}

static double min4(double a, double b, double c, double d) {
    double m = a;
    if (b < m) m = b;
    if (c < m) m = c;
    if (d < m) m = d;
    return m;
}

static double max4(double a, double b, double c, double d) {
    double m = a;
    if (m < b) m = b;
    if (m < c) m = c;
    if (m < d) m = d;
    return m;
}

static void build_highlight_ap_stream(const PdfMarkupAnnot *a, Str *s) {
    str_append_cstr(s, "/GS0 gs\n");
    pdfwrite_format_real(a->color[0], s);
    str_push(s, ' ');
    pdfwrite_format_real(a->color[1], s);
    str_push(s, ' ');
    pdfwrite_format_real(a->color[2], s);
    str_append_cstr(s, " rg\n");
    for (size_t i = 0; i < a->quads.len; ++i) {
        const PdfQuad *q = &a->quads.items[i];
        double minx = min4(q->x1, q->x2, q->x3, q->x4);
        double maxx = max4(q->x1, q->x2, q->x3, q->x4);
        double miny = min4(q->y1, q->y2, q->y3, q->y4);
        double maxy = max4(q->y1, q->y2, q->y3, q->y4);
        pdfwrite_format_real(minx, s);
        str_push(s, ' ');
        pdfwrite_format_real(miny, s);
        str_push(s, ' ');
        pdfwrite_format_real(maxx - minx, s);
        str_push(s, ' ');
        pdfwrite_format_real(maxy - miny, s);
        str_append_cstr(s, " re\n");
    }
    str_append_cstr(s, "f\n");
}

static PdfObj date_obj(const PdfMarkupAnnot *a, time_t now) {
    Str date = STR_INIT;
    date_or_now(a, now, &date);
    PdfObj o = PDF_OBJ_INIT;
    o.type = PDF_STRING;
    o.str_val = date;
    return o;
}

static PdfObj build_highlight_dict(const PdfMarkupAnnot *a, int ap_num, time_t now) {
    PdfObj d = obj_dict();
    dict_set(&d, "Type", obj_name("Annot"));
    dict_set(&d, "Subtype", obj_name("Highlight"));
    dict_set(&d, "Rect", rect_array(a->rect));
    PdfObj qp = obj_array();
    for (size_t i = 0; i < a->quads.len; ++i) {
        const PdfQuad *q = &a->quads.items[i];
        const double v[8] = {q->x1, q->y1, q->x2, q->y2, q->x3, q->y3, q->x4, q->y4};
        for (int k = 0; k < 8; ++k) array_add(&qp, obj_real(v[k]));
    }
    dict_set(&d, "QuadPoints", qp);
    dict_set(&d, "C", color_array(a->color));
    dict_set(&d, "CA", obj_real(a->opacity));
    if (a->contents.len > 0) dict_set(&d, "Contents", obj_text(str_view(&a->contents)));
    if (a->author.len > 0) dict_set(&d, "T", obj_text(str_view(&a->author)));
    dict_set(&d, "M", date_obj(a, now));
    dict_set(&d, "F", obj_int(4));  // Print flag
    if (ap_num > 0) {
        PdfObj ap = obj_dict();
        dict_set(&ap, "N", obj_ref(ap_num, 0));
        dict_set(&d, "AP", ap);
    }
    return d;
}

static PdfObj build_text_dict(const PdfMarkupAnnot *a, time_t now) {
    PdfObj d = obj_dict();
    dict_set(&d, "Type", obj_name("Annot"));
    dict_set(&d, "Subtype", obj_name("Text"));
    dict_set(&d, "Rect", rect_array(a->rect));
    if (a->contents.len > 0) dict_set(&d, "Contents", obj_text(str_view(&a->contents)));
    if (a->author.len > 0) dict_set(&d, "T", obj_text(str_view(&a->author)));
    dict_set(&d, "M", date_obj(a, now));
    PdfObj icon = PDF_OBJ_INIT;
    icon.type = PDF_NAME;
    icon.str_val = a->icon.len == 0 ? str_from_cstr("Note") : str_from(str_view(&a->icon));
    dict_set(&d, "Name", icon);
    dict_set(&d, "Open", obj_bool(a->open));
    dict_set(&d, "C", color_array(a->color));
    dict_set(&d, "F", obj_int(4));
    return d;
}

typedef struct Written {
    int num, gen;
    size_t offset;
} Written;

typedef ARRAY(Written) WrittenArray;

typedef struct Writer {
    Str *out;
    WrittenArray written;
    long long next_num;
    time_t now;
} Writer;

// Emits a highlight/text annotation dict (+ AP stream for a highlight)
// at `obj_num` (0 = allocate a fresh number). Returns the object number.
static int emit_annot(Writer *w, const PdfMarkupAnnot *a, int obj_num) {
    int ap_num = 0;
    if (a->kind == PDF_ANNOT_HIGHLIGHT && a->quads.len > 0) {
        ap_num = (int)w->next_num++;
        PdfObj ap_dict = build_highlight_ap_dict(a);
        Str ap_stream = STR_INIT;
        build_highlight_ap_stream(a, &ap_stream);
        Written wr = {ap_num, 0, w->out->len};
        array_push(&w->written, wr);
        StrView body = str_view(&ap_stream);
        pdfwrite_serialize_indirect_object(ap_num, 0, &ap_dict, &body, false, w->out);
        pdf_obj_free(&ap_dict);
        str_free(&ap_stream);
    }
    int num = obj_num > 0 ? obj_num : (int)w->next_num++;
    PdfObj adict = a->kind == PDF_ANNOT_HIGHLIGHT ? build_highlight_dict(a, ap_num, w->now) : build_text_dict(a, w->now);
    Written wr = {num, 0, w->out->len};
    array_push(&w->written, wr);
    pdfwrite_serialize_indirect_object(num, 0, &adict, NULL, false, w->out);
    pdf_obj_free(&adict);
    return num;
}

static int int_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    int x = *(const int *)a, y = *(const int *)b;
    return x < y ? -1 : x > y;
}

static int written_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    int x = ((const Written *)a)->num, y = ((const Written *)b)->num;
    return x < y ? -1 : x > y;
}

static bool fail(Str *err, const char *why) {
    if (err) str_set(err, sv_from_cstr(why));
    return false;
}

bool pdfwrite_build_incremental_update(const unsigned char *data, size_t len, const PdfXref *table,
                                       const PdfDocument *document, const PdfMarkupAnnot *adds, size_t nadds,
                                       const PdfMarkupAnnot *edits, size_t nedits, const PdfAnnotDelete *deletes,
                                       size_t ndeletes, time_t now, Str *out, Str *err) {
    str_clear(out);
    if (pdf_xref_is_encrypted(table)) return fail(err, "cannot add annotations to an encrypted PDF");
    if (nadds == 0 && nedits == 0 && ndeletes == 0) return fail(err, "no annotation changes to write");

    str_append_n(out, (const char *)data, len);
    if (out->len == 0 || out->ptr[out->len - 1] != '\n') str_push(out, '\n');

    // Next free object number: past both the trailer /Size and the highest
    // xref key actually present.
    long long size = 0;
    const PdfObj *sz = pdf_obj_find(&table->trailer, "Size");
    if (sz) size = pdf_obj_as_int(sz, 0);
    long long next_num = size;
    int *nums = pdf_xref_sorted_nums(table);
    for (size_t i = 0, n = pdf_xref_count(table); i < n; ++i)
        if ((long long)nums[i] + 1 > next_num) next_num = (long long)nums[i] + 1;
    free(nums);
    if (next_num < 1) next_num = 1;

    // Group each change kind by page; the set of touched pages is their union.
    ARRAY(int) touched = ARRAY_INIT;
    for (size_t i = 0; i < nadds; ++i) array_push(&touched, adds[i].page);
    for (size_t i = 0; i < nedits; ++i) array_push(&touched, edits[i].page);
    for (size_t i = 0; i < ndeletes; ++i) array_push(&touched, deletes[i].page);
    sort_stable(touched.items, touched.len, sizeof touched.items[0], int_cmp, NULL);

    Writer w;
    w.out = out;
    w.written.items = NULL;
    w.written.len = w.written.cap = 0;
    w.next_num = next_num;
    w.now = now;

    for (size_t ti = 0; ti < touched.len; ++ti) {
        const int page_index = touched.items[ti];
        if (ti > 0 && touched.items[ti - 1] == page_index) continue;  // each page once
        const PdfPage *page = pdf_document_page(document, page_index);
        if (!page) continue;

        // Preserve the page's existing /Annots refs, minus any being deleted.
        PdfObj annot_array = obj_array();
        const PdfObj *ar = pdf_obj_find(&page->dict, "Annots");
        if (ar) {
            PdfObj resolved = PDF_OBJ_INIT;
            if (pdf_obj_is_reference(ar))
                pdf_xref_resolve_object(data, len, table, ar->ref_val.num, ar->ref_val.gen, &resolved);
            else
                pdf_obj_copy(&resolved, ar);
            if (pdf_obj_is_array(&resolved)) {
                for (size_t i = 0; i < resolved.array_val.len; ++i) {
                    const PdfObj *r = &resolved.array_val.items[i];
                    bool deleted = false;
                    if (pdf_obj_is_reference(r))
                        for (size_t k = 0; k < ndeletes; ++k)
                            if (deletes[k].page == page_index && deletes[k].obj_num == r->ref_val.num) deleted = true;
                    if (deleted) continue;  // deleted
                    PdfObj copy = PDF_OBJ_INIT;
                    pdf_obj_copy(&copy, r);
                    array_add(&annot_array, copy);
                }
            }
            pdf_obj_free(&resolved);
        }

        // Edits: re-emit the rebuilt dict at the annotation's OWN object
        // number (its existing ref stays in annot_array, now shadowed).
        for (size_t i = 0; i < nedits; ++i)
            if (edits[i].page == page_index && edits[i].src_obj > 0) emit_annot(&w, &edits[i], edits[i].src_obj);
        // Adds: fresh object number + a new ref.
        for (size_t i = 0; i < nadds; ++i) {
            if (adds[i].page != page_index) continue;
            int num = emit_annot(&w, &adds[i], 0);
            array_add(&annot_array, obj_ref(num, 0));
        }

        // Rewrite the page object in place (same number) with the new
        // /Annots array. Pages that lived in an ObjStm become top-level;
        // this classic entry shadows the old compressed one.
        PdfObj pdict = PDF_OBJ_INIT;
        pdf_obj_copy(&pdict, &page->dict);
        dict_set(&pdict, "Annots", annot_array);
        Written wr = {page->object_num, 0, out->len};
        array_push(&w.written, wr);
        pdfwrite_serialize_indirect_object(page->object_num, 0, &pdict, NULL, false, out);
        pdf_obj_free(&pdict);
    }
    array_free(&touched);
    next_num = w.next_num;

    if (w.written.len == 0) {
        array_free(&w.written);
        str_clear(out);
        return fail(err, "no writable pages for the given annotation changes");
    }

    // -- classic cross-reference section over exactly the written objects.
    // (std::sort's own algorithm: which of two writes of one number comes
    // last -- and so is kept below -- is the order it gave them.)
    sort_like_std(w.written.items, w.written.len, sizeof w.written.items[0], written_cmp, NULL);
    // De-dup by object number (a page can only appear once, but be safe):
    // keep the last write for any repeated number.
    size_t nw = 0;
    for (size_t i = 0; i < w.written.len; ++i) {
        if (nw > 0 && w.written.items[nw - 1].num == w.written.items[i].num)
            w.written.items[nw - 1] = w.written.items[i];
        else
            w.written.items[nw++] = w.written.items[i];
    }
    w.written.len = nw;

    size_t xref_off = out->len;
    str_append_cstr(out, "xref\n");
    // Emit contiguous runs.
    size_t it = 0;
    while (it < w.written.len) {
        int start = w.written.items[it].num;
        size_t run_from = it;
        int expect = start;
        while (it < w.written.len && w.written.items[it].num == expect) {
            ++it;
            ++expect;
        }
        str_appendf(out, "%d %zu\n", start, it - run_from);
        for (size_t k = run_from; k < it; ++k)
            str_appendf(out, "%010lld %05d n \n", (long long)w.written.items[k].offset, w.written.items[k].gen);
    }
    array_free(&w.written);

    long long new_size = next_num < size ? size : next_num;
    long long prev = find_last_startxref(data, len);

    PdfObj trailer = obj_dict();
    dict_set(&trailer, "Size", obj_int(new_size));
    const PdfObj *root = pdf_obj_find(&table->trailer, "Root");
    if (root) {
        PdfObj copy = PDF_OBJ_INIT;
        pdf_obj_copy(&copy, root);
        dict_set(&trailer, "Root", copy);
    }
    const PdfObj *info = pdf_obj_find(&table->trailer, "Info");
    if (info) {
        PdfObj copy = PDF_OBJ_INIT;
        pdf_obj_copy(&copy, info);
        dict_set(&trailer, "Info", copy);
    }
    if (prev >= 0) dict_set(&trailer, "Prev", obj_int(prev));

    // /ID: keep id0 from the original (if any), regenerate id1 (spec 14.4).
    StrView id0 = SV_LIT("");
    const PdfObj *id = pdf_obj_find(&table->trailer, "ID");
    if (id && pdf_obj_is_array(id) && id->array_val.len == 2) {
        if (pdf_obj_is_string(&id->array_val.items[0])) id0 = str_view(&id->array_val.items[0].str_val);
    }
    Str seed = STR_INIT;
    str_append_n(&seed, (const char *)data, len);
    str_appendf(&seed, "%lld", (long long)now);
    unsigned char id1[16];
    pdfcrypt_md5(str_view(&seed), id1);
    str_free(&seed);
    const StrView id1v = sv_make((const char *)id1, 16);
    if (id0.len == 0) id0 = id1v;
    PdfObj ids = obj_array();
    array_add(&ids, obj_raw_string(id0));
    array_add(&ids, obj_raw_string(id1v));
    dict_set(&trailer, "ID", ids);

    str_append_cstr(out, "trailer\n");
    pdfwrite_serialize_value(&trailer, out);
    pdf_obj_free(&trailer);
    str_appendf(out, "\nstartxref\n%zu\n%%%%EOF\n", xref_off);
    return true;
}
