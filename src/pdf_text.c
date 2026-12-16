#include "pdf_text.h"

#include <ctype.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"
#include "pdf_content.h"
#include "pdf_encodings.h"

// std::min / std::max / std::max({...}) exactly, NaN included: the
// heuristics below compare raw glyph geometry, and a malformed file can
// hand them NaN, where fmin/fmax would pick differently.
static double dmin(double a, double b) { return b < a ? b : a; }
static double dmax(double a, double b) { return a < b ? b : a; }

// A glyph's geometry alone: what every heuristic below measures.
typedef struct TBox {
    double left, top, right, bottom;
} TBox;

typedef struct IntArr {
    int *items;
    size_t len, cap;
} IntArr;

// ASCII-only case fold, applied to both haystack and query before a
// plain byte-wise substring search: since every UTF-8 continuation/lead
// byte for a non-ASCII codepoint is >= 0x80, it can never fall in
// 'A'-'Z' and so is never touched here -- multi-byte sequences pass
// through unchanged and byte offsets into the folded string still line
// up 1:1 with the original.
static void ascii_lower(StrView s, Str *out) {
    str_set(out, s);
    for (size_t i = 0; i < out->len; i++) {
        const char c = out->ptr[i];
        if (c >= 'A' && c <= 'Z') out->ptr[i] = (char)(c - 'A' + 'a');
    }
}

static char str_back(const Str *s) { return s->ptr[s->len - 1]; }

// One glyph's box in the orientation the page is read in. Glyph boxes
// are in the page's own unrotated point space, so on a /Rotate 90 page
// the axis text advances along is not the one the line/word heuristics
// below assume -- without this, searching a landscape page for a word
// finds nothing, because a synthetic separator lands between every pair
// of its letters.
//
// The same glyph boxes seen from the orientation the page is actually
// read in.
//
// Glyph boxes are, and must stay, in the page's own unrotated point
// space: annotation quads round-trip through that space losslessly, so
// changing it would change what a saved highlight means. But a
// /Rotate 90 page's text runs *vertically* in that space -- the content
// is laid out so that rotating the page for display makes it read
// across -- and the row grouper buckets glyphs by `bottom`, which on
// such a page is the axis text advances along rather than the one it
// steps down. The result was a landscape page extracted one character
// per line.
//
// So grouping happens on a rotated view of the geometry, chosen to
// satisfy what the grouper assumes: reading runs left to right by
// increasing `left`, lines step down the page by decreasing `top`, and
// `top >= bottom`. Indices are untouched, so every row still refers to
// the caller's own array, and each row's reported top/bottom is
// recomputed in the original space afterwards.
//
// Derived from pdf_content.c's pdf_page_to_device_matrix for each
// /Rotate value: that maps (x,y) to (device_x, device_y), and these are
// the axes it puts reading and line advance on.
static TBox rotate_for_reading(TBox g, int rotate) {
    TBox r = g;
    switch (rotate) {
        case 90:
            // device_x = y, device_y = x: read along +y, step along +x.
            r.left = g.bottom;
            r.right = g.top;
            r.top = -g.left;
            r.bottom = -g.right;
            break;
        case 180:
            // device_x = -x, device_y = y: read along -x, step along +y.
            r.left = -g.right;
            r.right = -g.left;
            r.top = -g.bottom;
            r.bottom = -g.top;
            break;
        case 270:
            // device_x = -y, device_y = -x: read along -y, step along -x.
            r.left = -g.top;
            r.right = -g.bottom;
            r.top = g.right;
            r.bottom = g.left;
            break;
        default:
            break;
    }
    return r;
}

static TBox box_of(const PdfTextBox *g) {
    TBox b = {g->left, g->top, g->right, g->bottom};
    return b;
}

// The geometry of `glyphs`, rotated for reading (unrotated for any
// `rotate` but 90/180/270). Freed by the caller.
static TBox *geometry(const PdfTextBox *glyphs, size_t n, int rotate) {
    TBox *out = (TBox *)xmalloc((n ? n : 1) * sizeof *out);
    for (size_t i = 0; i < n; i++) out[i] = rotate_for_reading(box_of(&glyphs[i]), rotate);
    return out;
}

void pdf_text_hit_init(PdfTextHit *hit) { memset(hit, 0, sizeof *hit); }

void pdf_text_hit_free(PdfTextHit *hit) {
    array_free(&hit->rects_pt);
    str_free(&hit->context);
}

void pdf_text_hit_copy(PdfTextHit *dst, const PdfTextHit *src) {
    *dst = *src;
    dst->rects_pt = (PdfTextRectList){NULL, 0, 0};
    if (src->rects_pt.len) {
        array_reserve(&dst->rects_pt, src->rects_pt.len);
        memcpy(dst->rects_pt.items, src->rects_pt.items, src->rects_pt.len * sizeof *src->rects_pt.items);
        dst->rects_pt.len = src->rects_pt.len;
    }
    dst->context = str_from(str_view(&src->context));
}

void pdf_text_hit_list_free(PdfTextHitList *list) {
    for (size_t i = 0; i < list->len; i++) pdf_text_hit_free(&list->items[i]);
    free(list->items);
    list->items = NULL;
    list->len = list->cap = 0;
}

void pdf_text_hit_list_assign(PdfTextHitList *dst, const PdfTextHitList *src) {
    if (dst == src) return;
    PdfTextHitList out = {NULL, 0, 0};
    for (size_t i = 0; i < src->len; i++) {
        PdfTextHit h;
        pdf_text_hit_copy(&h, &src->items[i]);
        array_push(&out, h);
    }
    pdf_text_hit_list_free(dst);
    *dst = out;
}

void pdf_text_box_list_free(PdfTextBoxList *list) {
    for (size_t i = 0; i < list->len; i++) {
        str_free(&list->items[i].text);
        str_free(&list->items[i].actual_text);
    }
    free(list->items);
    list->items = NULL;
    list->len = list->cap = 0;
}

void pdf_glyph_row_list_free(PdfGlyphRowList *list) {
    for (size_t i = 0; i < list->len; i++) free(list->items[i].glyphs.items);
    free(list->items);
    list->items = NULL;
    list->len = list->cap = 0;
}

static void search_page_free(PdfSearchPage *p) {
    str_free(&p->text);
    str_free(&p->lower);
    free(p->char_glyph.items);
    free(p->glyph_new_line.items);
    free(p->glyph_boxes.items);
}

void pdf_search_index_free(PdfSearchIndex *index) {
    for (size_t i = 0; i < index->pages.len; i++) search_page_free(&index->pages.items[i]);
    free(index->pages.items);
    index->pages.items = NULL;
    index->pages.len = index->pages.cap = 0;
}

// One page's glyphs, flattened into a searchable string -- see
// pdf_text.h's own top comment for the line/word-gap heuristics used to
// decide where synthetic (rect-less) separators get inserted.
// `char_glyph` is parallel to `text` (one entry per BYTE): originating
// glyph index, or -1 for a synthetic separator; `glyph_new_line` is
// parallel to the glyphs: true if this glyph starts a new line-group
// (both text-separator and rect-merge boundary).
static void build_page_text(const PdfTextGlyphList *glyphs, int rotate, PdfSearchPage *b) {
    array_resize(&b->glyph_new_line, glyphs->len);
    for (size_t i = 0; i < glyphs->len; i++) b->glyph_new_line.items[i] = false;
    if (glyphs->len == 0) return;
    b->glyph_new_line.items[0] = true;

    for (size_t i = 0; i < glyphs->len; ++i) {
        const PdfTextGlyph *gi = &glyphs->items[i];
        const TBox g = rotate_for_reading((TBox){gi->left, gi->top, gi->right, gi->bottom}, rotate);
        double height = dmax(g.top - g.bottom, 1e-6);

        if (i > 0) {
            const PdfTextGlyph *pi = &glyphs->items[i - 1];
            const TBox prev = rotate_for_reading((TBox){pi->left, pi->top, pi->right, pi->bottom}, rotate);
            double prev_height = dmax(prev.top - prev.bottom, 1e-6);
            double center = (g.top + g.bottom) / 2.0;
            double prev_center = (prev.top + prev.bottom) / 2.0;
            double line_thresh = 0.5 * dmax(height, prev_height);
            bool new_line = fabs(center - prev_center) > line_thresh;
            bool word_gap = false;
            if (!new_line) {
                double gap = g.left - prev.right;
                double word_thresh = 0.20 * dmax(height, prev_height);
                word_gap = gap > word_thresh;
            }
            b->glyph_new_line.items[i] = new_line;
            if ((new_line || word_gap) && (b->text.len == 0 || str_back(&b->text) != ' ')) {
                str_push(&b->text, ' ');
                array_push(&b->char_glyph, -1);
            }
        }

        for (size_t k = 0; k < gi->utf8_text.len; k++) {
            str_push(&b->text, gi->utf8_text.ptr[k]);
            array_push(&b->char_glyph, (int)i);
        }
    }
}

// The page's glyphs (identity CTM: point space) into *glyphs; false,
// with nothing extracted, when the page has no content.
static bool extract_glyphs(const unsigned char *doc_data, size_t doc_len, const PdfXref *table, const PdfPage *page,
                           PdfTextGlyphList *glyphs) {
    Str content = STR_INIT;
    pdf_page_content(doc_data, doc_len, table, page, &content, NULL);
    if (content.len == 0) {
        str_free(&content);
        return false;
    }
    PdfCanvas canvas;
    pdf_canvas_init_white(&canvas, 1, 1);
    const PdfMat identity = PDF_MAT_IDENTITY;
    pdf_extract_content_stream_text(str_view(&content), &canvas, &identity, &page->resources, doc_data, doc_len,
                                    table, glyphs, NULL, NULL);
    pdf_canvas_free(&canvas);
    str_free(&content);
    return true;
}

void pdf_text_extract_page_text(const unsigned char *doc_data, size_t doc_len, const PdfXref *table,
                                const PdfPage *page, Str *out) {
    str_clear(out);
    PdfTextGlyphList glyphs = {NULL, 0, 0};
    if (extract_glyphs(doc_data, doc_len, table, page, &glyphs)) {
        PdfSearchPage b;
        memset(&b, 0, sizeof b);
        build_page_text(&glyphs, page->rotate, &b);
        str_set(out, str_view(&b.text));
        search_page_free(&b);
    }
    pdf_text_glyph_list_free(&glyphs);
}

void pdf_text_build_search_index(const unsigned char *doc_data, size_t doc_len, const PdfDocument *doc,
                                 PdfSearchIndex *index) {
    pdf_search_index_free(index);
    const int count = pdf_document_page_count(doc);
    const size_t n = (size_t)(count > 0 ? count : 0);
    array_reserve(&index->pages, n);
    if (n) memset(index->pages.items, 0, n * sizeof *index->pages.items);
    index->pages.len = n;
    for (int p = 0; p < count; ++p) {
        const PdfPage *page = pdf_document_page(doc, p);
        if (!page) continue;
        PdfTextGlyphList glyphs = {NULL, 0, 0};
        PdfSearchPage *out = &index->pages.items[p];
        if (extract_glyphs(doc_data, doc_len, &doc->xref, page, &glyphs)) build_page_text(&glyphs, page->rotate, out);
        ascii_lower(str_view(&out->text), &out->lower);
        array_reserve(&out->glyph_boxes, glyphs.len);
        for (size_t i = 0; i < glyphs.len; i++) {
            const PdfTextGlyph *g = &glyphs.items[i];
            PdfSearchBox box = {(float)g->left, (float)g->top, (float)g->right, (float)g->bottom};
            array_push(&out->glyph_boxes, box);
        }
        pdf_text_glyph_list_free(&glyphs);
    }
}

static bool is_utf8_continuation(char c) { return ((unsigned char)c & 0xC0) == 0x80; }

// Up to ~kBefore bytes before and ~kAfter after [pos, end), cut at a space
// where there is one near the edge and never inside a UTF-8 sequence, with
// an ellipsis where the page's text goes on.
static void fill_context(const Str *text, size_t pos, size_t end, PdfTextHit *m) {
    enum { kBefore = 16, kAfter = 100 };
    const size_t size = text->len;
    size_t from = pos > kBefore ? pos - kBefore : 0;
    size_t to = size < end + kAfter ? size : end + kAfter;
    if (from > 0) {
        const size_t sp = sv_find_char(str_view(text), ' ', from);
        if (sp != SV_NPOS && sp < pos) from = sp + 1;
        while (from < pos && is_utf8_continuation(text->ptr[from])) ++from;
    }
    if (to < size) {
        // rfind(' ', to): the last space at or before `to`.
        size_t sp = SV_NPOS;
        for (size_t i = to + 1; i-- > 0;) {
            if (text->ptr[i] == ' ') {
                sp = i;
                break;
            }
        }
        if (sp != SV_NPOS && sp >= end) to = sp;
        while (to > end && to < size && is_utf8_continuation(text->ptr[to])) --to;
    }
    const size_t lead = from > 0 ? 3 : 0;
    str_clear(&m->context);
    if (lead) str_append_cstr(&m->context, "...");
    str_append_n(&m->context, text->ptr + from, to - from);
    if (to < size) str_append_cstr(&m->context, "...");
    m->context_hl_start = (int)(lead + (pos - from));
    m->context_hl_end = (int)(lead + (end - from));
}

void pdf_text_search(const PdfSearchIndex *index, StrView query, size_t context_limit, PdfTextHitList *results) {
    if (query.len == 0) return;
    Str query_lower = STR_INIT;
    ascii_lower(query, &query_lower);
    const size_t base = results->len;
    IntArr covered = {NULL, 0, 0};
    for (size_t p = 0; p < index->pages.len; ++p) {
        const PdfSearchPage *page = &index->pages.items[p];
        if (page->text.len == 0) continue;
        const StrView haystack_lower = str_view(&page->lower);

        size_t pos = 0;
        while ((pos = sv_find(haystack_lower, str_view(&query_lower), pos)) != SV_NPOS) {
            const size_t end = pos + query_lower.len;

            covered.len = 0;
            for (size_t i = pos; i < end; ++i) {
                int gi = page->char_glyph.items[i];
                if (gi < 0) continue;
                if (covered.len == 0 || array_last(&covered) != gi) array_push(&covered, gi);
            }

            if (covered.len != 0) {
                PdfTextHit m;
                memset(&m, 0, sizeof m);
                m.page = (int)p;
                size_t k = 0;
                while (k < covered.len) {
                    size_t j = k + 1;
                    const PdfSearchBox *g0 = &page->glyph_boxes.items[covered.items[k]];
                    double left = (double)g0->left, right = (double)g0->right, top = (double)g0->top,
                           bottom = (double)g0->bottom;
                    while (j < covered.len && !page->glyph_new_line.items[covered.items[j]]) {
                        const PdfSearchBox *g = &page->glyph_boxes.items[covered.items[j]];
                        left = dmin(left, (double)g->left);
                        right = dmax(right, (double)g->right);
                        top = dmax(top, (double)g->top);
                        bottom = dmin(bottom, (double)g->bottom);
                        ++j;
                    }
                    PdfTextRect r = {left, top, right, bottom};
                    array_push(&m.rects_pt, r);
                    k = j;
                }
                if (results->len - base < context_limit) fill_context(&page->text, pos, end, &m);
                array_push(results, m);
            }

            pos = end > pos ? end : pos + 1;
        }
    }
    free(covered.items);
    str_free(&query_lower);
}

void pdf_text_search_doc(const unsigned char *doc_data, size_t doc_len, const PdfDocument *doc, StrView query,
                         PdfTextHitList *out) {
    if (query.len == 0) return;
    PdfSearchIndex index;
    memset(&index, 0, sizeof index);
    pdf_text_build_search_index(doc_data, doc_len, doc, &index);
    pdf_text_search(&index, query, 0, out);
    pdf_search_index_free(&index);
}

void pdf_text_page_glyph_boxes(const unsigned char *doc_data, size_t doc_len, const PdfXref *table,
                               const PdfPage *page, PdfTextBoxList *out) {
    pdf_text_box_list_free(out);
    PdfTextGlyphList glyphs = {NULL, 0, 0};
    if (extract_glyphs(doc_data, doc_len, table, page, &glyphs)) {
        array_reserve(out, glyphs.len);
        for (size_t i = 0; i < glyphs.len; i++) {
            PdfTextGlyph *g = &glyphs.items[i];
            PdfTextBox b = {g->left, g->top, g->right, g->bottom, g->utf8_text, g->actual_text, g->artifact};
            g->utf8_text = (Str)STR_INIT;
            g->actual_text = (Str)STR_INIT;
            array_push(out, b);
        }
    }
    pdf_text_glyph_list_free(&glyphs);
}

void pdf_text_expand_ligatures(StrView s, Str *out) {
    static const char *const kLetters[] = {"ff", "fi", "fl", "ffi", "ffl"};
    str_clear(out);
    str_reserve(out, s.len);
    for (size_t i = 0; i < s.len; ++i) {
        const unsigned char c0 = (unsigned char)s.ptr[i];
        if (i + 2 < s.len && c0 == 0xEF && (unsigned char)s.ptr[i + 1] == 0xAC && (unsigned char)s.ptr[i + 2] >= 0x80 &&
            (unsigned char)s.ptr[i + 2] <= 0x84) {
            str_append_cstr(out, kLetters[(unsigned char)s.ptr[i + 2] - 0x80]);
            i += 2;
        } else {
            str_push(out, s.ptr[i]);
        }
    }
}

bool pdf_text_ends_with_letter_hyphen(StrView s) {
    return s.len >= 2 && s.ptr[s.len - 1] == '-' && isalpha((unsigned char)s.ptr[s.len - 2]) != 0;
}

// Whether an /ActualText span should be taken at its word.
//
// Spec 14.9.4 makes /ActualText the text a span really is, and both this
// code and poppler honour it by emitting it once for the whole span
// instead of the glyphs' own text. That is right for what it is for --
// an "fi" ligature, a dropped cap, a decorative glyph standing in for a
// word.
//
// Real producers also do something else with it: a tagged list wraps a
// whole item, marker and body together, in one marked-content sequence
// whose /ActualText is just the bullet. Honouring that erases the item.
// It is where "I highlighted a bulleted item and the model only knew it
// was bulleted" comes from -- the passage genuinely was one bullet
// character and nothing else.
//
// So a span is honoured only when its replacement is a plausible
// stand-in for what it replaces: at most a handful of glyphs, or a
// replacement long enough to be standing in for them rather than
// labelling them. A two-character /ActualText across forty glyphs is a
// marker, not a transcription.
//
// Span identity here is "a consecutive run of glyphs carrying the same
// /ActualText", which is what the geometry gives us -- PdfTextBox does not
// carry the marked-content id that would make it exact.
// Decided once per span, not per glyph: a span is a consecutive run of
// indices carrying the same /ActualText, and the whole run shares one
// answer. Deciding per glyph would look only at the glyphs still ahead,
// so the tail of a long span would look short and be honoured -- which
// turned the last word of a wrongly-tagged list item into the bullet.
// Returns one flag per index (freed by the caller).
static char *honour_actual_text_per_index(const PdfTextBox *glyphs, size_t n, const int *indices, size_t nidx) {
    char *out = (char *)xcalloc(nidx ? nidx : 1, 1);
    size_t i = 0;
    while (i < nidx) {
        const int gi = indices[i];
        if (gi < 0 || gi >= (int)n) {
            ++i;
            continue;
        }
        const StrView actual = str_view(&glyphs[gi].actual_text);
        if (actual.len == 0) {
            ++i;
            continue;
        }
        // The run's extent, and how much text its glyphs carry of their own.
        size_t j = i;
        size_t own_text = 0;
        while (j < nidx) {
            const int g = indices[j];
            if (g < 0 || g >= (int)n) break;
            if (!sv_eq(str_view(&glyphs[g].actual_text), actual)) break;
            own_text += glyphs[g].text.len;
            ++j;
        }
        const size_t span = j - i;
        const bool honour = (span <= 4) || (actual.len * 2 >= own_text);
        for (size_t k = i; k < j; ++k) out[k] = honour ? 1 : 0;
        i = j;
    }
    return out;
}

// Minimal UTF-8, local to the accent composition below -- the rest of
// this file only ever concatenates already-encoded pieces.
static int decode_single_utf8(StrView s) {
    if (s.len == 0) return -1;
    const unsigned char c0 = (unsigned char)s.ptr[0];
    size_t len = 1;
    int cp = c0;
    if (c0 >= 0xF0) {
        len = 4;
        cp = c0 & 0x07;
    } else if (c0 >= 0xE0) {
        len = 3;
        cp = c0 & 0x0F;
    } else if (c0 >= 0xC0) {
        len = 2;
        cp = c0 & 0x1F;
    } else if (c0 >= 0x80) {
        return -1;
    }
    if (s.len != len) return -1;  // exactly one character, or not interesting
    for (size_t i = 1; i < len; ++i) {
        const unsigned char c = (unsigned char)s.ptr[i];
        if ((c & 0xC0) != 0x80) return -1;
        cp = (cp << 6) | (c & 0x3F);
    }
    return cp;
}

static void append_utf8(Str *out, int cp) {
    if (cp < 0x80) {
        str_push(out, (char)cp);
    } else if (cp < 0x800) {
        str_push(out, (char)(0xC0 | (cp >> 6)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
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

// The last whole character of `text`, and where it starts.
static int last_codepoint(const Str *text, size_t *start) {
    if (text->len == 0) return -1;
    size_t i = text->len - 1;
    while (i > 0 && ((unsigned char)text->ptr[i] & 0xC0) == 0x80) --i;
    *start = i;
    return decode_single_utf8(sv_tail(str_view(text), i));
}

// Whether `accent` is drawn *over* `base` rather than beside it: its ink
// sits inside the other glyph's horizontal span and higher up. That is
// how a font without precomposed letters builds an accented one, and it
// is the only way to tell such a pair from a real apostrophe or prime
// that merely follows a letter.
static bool sits_over(const TBox *accent, const TBox *base) {
    const double base_w = base->right - base->left;
    if (base_w <= 0) return false;
    const double overlap = dmin(accent->right, base->right) - dmax(accent->left, base->left);
    if (overlap < 0.5 * (accent->right - accent->left)) return false;  // mostly inside
    return accent->top > base->top - 0.25 * (base->top - base->bottom);  // and riding high
}

// One visual row as one line of text: word gaps inserted from the
// horizontal geometry, but no line breaks, because a row is by
// definition one line however many baselines its glyphs sit on.
// `geo` is the glyphs' geometry as read (rotate_for_reading).
static void join_row_text(const PdfTextBox *glyphs, size_t n, const TBox *geo, const int *indices, size_t nidx,
                          Str *text) {
    char *honour = honour_actual_text_per_index(glyphs, n, indices, nidx);
    str_clear(text);
    bool have_prev = false;
    TBox prev = {0, 0, 0, 0};
    StrView last_actual = sv_make("", 0);
    bool have_actual = false;
    Str piece = STR_INIT;
    for (size_t ii = 0; ii < nidx; ++ii) {
        const int gi = indices[ii];
        if (gi < 0 || gi >= (int)n) continue;
        const PdfTextBox *g = &glyphs[gi];
        // An /ActualText span replaces its glyphs' own text, but only
        // when it is a plausible replacement for them -- see
        // honour_actual_text_per_index.
        const bool use_actual = honour[ii] != 0;
        pdf_text_expand_ligatures(str_view(use_actual ? &g->actual_text : &g->text), &piece);
        const bool repeat = use_actual && have_actual && sv_eq(str_view(&g->actual_text), last_actual);
        last_actual = use_actual ? str_view(&g->actual_text) : sv_make("", 0);
        have_actual = true;
        const TBox *gg = &geo[gi];
        // An accent drawn over the letter before it becomes one
        // character with it. Fonts without precomposed glyphs build
        // "é" as "e" plus a floating acute, which extracted as
        // "FRE´DE´RIC" -- not a word any search finds, and not
        // what a reader copying the name wants.
        const bool over_previous = have_prev && !repeat && piece.len != 0 && text->len != 0 && sits_over(gg, &prev);
        if (over_previous) {
            const int accent = decode_single_utf8(str_view(&piece));
            size_t at = 0;
            const int base = last_codepoint(text, &at);
            if (accent > 0 && base > 0) {
                const int composed = pdfenc_compose_accented(base, accent);
                if (composed > 0) {
                    str_truncate(text, at);
                    append_utf8(text, composed);
                    // prev stays the letter: the accent is part of it
                    // now, and the next glyph's gap should be measured
                    // from the letter's own box.
                    continue;
                }
            }
            // No single-character form for this pair (an accent over a
            // letter that has none, or something else drawn on top).
            // The two still belong together, so the separator logic
            // below is skipped: a mark sitting on a letter is not a new
            // word, and the baseline-step rule would otherwise put a
            // space inside it.
            str_append(text, str_view(&piece));
            prev = *gg;
            have_prev = true;
            continue;
        }
        if (have_prev && !repeat) {
            const double height = dmax(gg->top - gg->bottom, 1e-6);
            const double prev_height = dmax(prev.top - prev.bottom, 1e-6);
            // A gap wide enough to be a word break, measured against
            // the taller of the two glyphs -- the same unit the rest of
            // this header's heuristics use. Measuring against the
            // shorter one instead sets the bar so low that the ordinary
            // letter spacing beside a capital reads as a word break
            // ("T his page carries a /R otate entry").
            //
            // 0.20 of a glyph box, not the 0.25 this started at: a glyph
            // box is 0.95em tall (0.75 ascent + 0.2 descent), so 0.25 of
            // it is 0.2375em -- and TeX shrinks the spaces in a
            // justified line below that. A real justified line in
            // test/pdf_fixtures/cid_unicode.pdf has 0.232em spaces, so
            // every word on it ran together ("Thispageistypesetby").
            // Letter spacing within a word in the same fixture is
            // exactly 0, and kerning generally stays under 0.05em, so
            // there is a wide margin below a shrunk space to aim at.
            //
            // 0.15 now: a tightly justified line of the NixOS paper
            // (SIGPLAN 2008, Times at 9pt) shrinks the space before a
            // typewriter word to 1.70pt -- exactly 0.20 of the box -- and
            // "is derivation" read "isderivation". 0.15 of the box is
            // 0.14em, still three times the largest kern.
            // The em, as well as it can be known. Normally the glyph
            // box's height is it (0.95em by construction), and it is
            // bigger than any single glyph's width, so this is just the
            // height.
            //
            // The widths are there because a Type 3 font can report a
            // nonsense height: its glyph space is defined by /FontMatrix
            // rather than the usual 1/1000 em, which the vertical
            // estimate does not account for. One real book's Type 3
            // glyphs measured 5.5pt wide and 0.114pt tall, which put the
            // word-gap threshold at 0.023pt -- so the ordinary 0.24pt
            // space between two letters read as a word break and
            // "number" came out as "numb er". Taking the larger
            // dimension costs nothing where the height is right and
            // rescues the case where it is not.
            // (The width is the unrotated glyph's own; prev's is as read.)
            const double unit = dmax(dmax(dmax(height, prev_height), g->right - g->left), prev.right - prev.left);
            const bool gap = gg->left - prev.right > 0.15 * unit;
            // Stepping onto a different baseline within the row, onto
            // something that is a separate structure rather than a
            // sub- or superscript of what precedes it.
            //
            // The telling difference is horizontal, not vertical. By
            // offset alone the two cases are indistinguishable: in real
            // pdflatex output an inline superscript sits 0.60 of its own
            // height off the baseline and a displayed limit 0.645, so no
            // threshold separates them. But a displayed limit is
            // *centred under its operator* and so overlaps it in x,
            // while a sub/superscript sits beside its base and does not.
            // Since a row is ordered main-baseline-first, that overlap
            // shows up as x stepping backwards.
            //
            // Getting this right is what turns "lim" and its own limit
            // from the single run-together word "lim∆t" into the two
            // words a reader (or a model being handed the passage) needs,
            // while leaving "x_i" as the word "xi" -- which is how
            // poppler reads it too.
            const bool off_baseline = fabs(gg->bottom - prev.bottom) > 0.3 * unit;
            const bool steps_back = gg->left < prev.right - 0.05 * unit;
            const bool step = off_baseline && steps_back;
            if ((gap || step) && text->len != 0 && str_back(text) != ' ') str_push(text, ' ');
        }
        if (!repeat) str_append(text, str_view(&piece));
        prev = *gg;
        have_prev = true;
    }
    str_free(&piece);
    free(honour);
}

void pdf_text_join_row(const PdfTextBox *glyphs, size_t n, const int *indices, size_t nidx, int rotate, Str *out) {
    // The gap and baseline-step tests are about the direction text
    // reads, so on a rotated page they need the rotated view of the
    // geometry -- otherwise they test the line-advance axis for word
    // gaps and a landscape page comes out as "T his page".
    TBox *geo = geometry(glyphs, n, rotate);
    join_row_text(glyphs, n, geo, indices, nidx, out);
    free(geo);
}

void pdf_text_join_glyphs(const PdfTextBox *glyphs, size_t n, const int *indices, size_t nidx, Str *text) {
    char *honour = honour_actual_text_per_index(glyphs, n, indices, nidx);
    str_clear(text);
    bool have_prev = false;
    const PdfTextBox *prev = NULL;
    StrView last_actual = sv_make("", 0);
    Str piece = STR_INIT;
    for (size_t ii = 0; ii < nidx; ++ii) {
        const int gi = indices[ii];
        if (gi < 0 || gi >= (int)n) continue;
        const PdfTextBox *g = &glyphs[gi];
        // A sequence with /ActualText reads as that text, once -- every
        // glyph in the sequence carries the same string -- but only when
        // it is a plausible replacement for them (honour_actual_text_per_index).
        const bool use_actual = honour[ii] != 0;
        pdf_text_expand_ligatures(str_view(use_actual ? &g->actual_text : &g->text), &piece);
        const bool repeat = use_actual && have_prev && sv_eq(str_view(&g->actual_text), last_actual);
        last_actual = use_actual ? str_view(&g->actual_text) : sv_make("", 0);
        if (have_prev) {
            const double height = dmax(g->top - g->bottom, 1e-6);
            const double prev_height = dmax(prev->top - prev->bottom, 1e-6);
            const double centre = (g->top + g->bottom) / 2, prev_centre = (prev->top + prev->bottom) / 2;
            const bool new_line = fabs(centre - prev_centre) > 0.5 * dmax(height, prev_height);
            const bool gap = !new_line && g->left - prev->right > 0.25 * dmax(height, prev_height);
            if (new_line && pdf_text_ends_with_letter_hyphen(str_view(text)) && piece.len != 0 &&
                islower((unsigned char)piece.ptr[0])) {
                str_truncate(text, text->len - 1);  // "investiga-" + "tor" is one word
            } else if (new_line) {
                if (text->len != 0 && str_back(text) == ' ') str_truncate(text, text->len - 1);
                str_push(text, '\n');
            } else if (gap && text->len != 0 && str_back(text) != ' ' && str_back(text) != '\n') {
                str_push(text, ' ');
            }
        }
        if (!repeat) str_append(text, str_view(&piece));
        prev = g;
        have_prev = true;
    }
    str_free(&piece);
    free(honour);
}

// --- ordering a row --------------------------------------------------------

static int cmp_double_less(double a, double b) { return a < b ? -1 : (b < a ? 1 : 0); }

static int cmp_doubles(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return cmp_double_less(*(const double *)a, *(const double *)b);
}

typedef struct GeoCtx {
    const TBox *g;
} GeoCtx;

static int cmp_by_left(const void *a, const void *b, void *ctx) {
    const TBox *g = ((const GeoCtx *)ctx)->g;
    return cmp_double_less(g[*(const int *)a].left, g[*(const int *)b].left);
}

typedef struct Cluster {
    IntArr glyphs;
    double base, right, top;
} Cluster;

// By x, ties on x in index (content-stream) order.
static int cmp_by_left_then_index(const void *a, const void *b, void *ctx) {
    const TBox *g = ((const GeoCtx *)ctx)->g;
    const int l = *(const int *)a, r = *(const int *)b;
    if (g[l].left != g[r].left) return g[l].left < g[r].left ? -1 : 1;
    return l < r ? -1 : (r < l ? 1 : 0);
}

// Superscript before subscript (higher top first), then by right edge.
static int cmp_cluster(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const Cluster *l = *(const Cluster *const *)a, *r = *(const Cluster *const *)b;
    if (l->top != r->top) return l->top > r->top ? -1 : 1;
    return l->right < r->right ? -1 : 1;
}

// Leading clusters by right edge.
static int cmp_cluster_right(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const Cluster *l = *(const Cluster *const *)a, *r = *(const Cluster *const *)b;
    return cmp_double_less(l->right, r->right);
}

// Order one visual row's glyphs the way the row reads, rather than
// purely left to right.
//
// Sorting a row by `left` alone is right for prose and wrong for
// anything with a subscript. A row holding more than one baseline --
// `\lim` with its limit beneath, a summation with its indices, a
// fraction's numerator over its denominator -- interleaves the two
// baselines when sorted by x, and the text assembled from that order
// comes out shredded: the limit row of a real thesis page extracted as
// "∆ / li / t / m / →0" rather than "lim ∆t→0",
// because every hop between the two baselines reads as a line break.
//
// So: the glyphs on the row's dominant baseline are the main sequence,
// and everything off it is a satellite. Satellites are clustered by
// their own baseline and adjacency, and each cluster is emitted
// immediately after the main glyph it belongs to -- the last one that
// starts at or before the cluster ends, which is the base a sub- or
// superscript is attached to, and for a centred limit is the operator
// it sits under. Clusters sharing an anchor come out top to bottom, so
// a superscript precedes a subscript.
// A combining mark (an accent, the \vec arrow) whose box comes first in
// x but is drawn over the glyph after it. Unicode puts a combining mark
// AFTER its base, so it has to follow it in the row: sorted by x alone,
// the arrow over an italic x -- set slightly left, on the main baseline
// -- came out before the x and combined with the brace in front ("{\u20d7x}").
static bool is_combining_mark(const Str *t) {
    if (t->len == 0) return false;
    const int cp = decode_single_utf8(str_view(t));
    return (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x20D0 && cp <= 0x20FF);
}

// `glyphs` is the geometry as read; `texts` the boxes themselves, for
// each glyph's text (same indices).
static void move_combining_marks_after_base(const TBox *glyphs, const PdfTextBox *texts, IntArr *row) {
    for (size_t i = 0; i + 1 < row->len; ++i) {
        const TBox *m = &glyphs[row->items[i]];
        const TBox *b = &glyphs[row->items[i + 1]];
        if (!is_combining_mark(&texts[row->items[i]].text) || is_combining_mark(&texts[row->items[i + 1]].text))
            continue;
        const double overlap = dmin(m->right, b->right) - dmax(m->left, b->left);
        if (overlap > 0.3 * dmin(m->right - m->left, b->right - b->left)) {
            const int t = row->items[i];
            row->items[i] = row->items[i + 1];
            row->items[i + 1] = t;
            ++i;
        }
    }
}

static void order_row_glyphs_by_baseline(const TBox *glyphs, double h_med, IntArr *row) {
    // Ties on x go to content-stream order. A glyph the font gives no
    // advance (the zero-width "L" of a small-caps "Linux", the caps of
    // "RPM") starts exactly where the next one does, and an unstable sort
    // on x alone put them either way round: "iLnux", "PRM" read as "PR M".
    GeoCtx ctx = {glyphs};
    sort_like_std(row->items, row->len, sizeof *row->items, cmp_by_left_then_index, &ctx);
    if (row->len < 2) return;

    // The row's dominant baseline: the one the most glyphs share, to
    // within a tolerance tight enough that a superscript's own baseline
    // cannot merge with it.
    const double tol = 0.15 * h_med;
    double *sorted = (double *)xmalloc(row->len * sizeof *sorted);
    for (size_t i = 0; i < row->len; i++) sorted[i] = glyphs[row->items[i]].bottom;
    sort_like_std(sorted, row->len, sizeof *sorted, cmp_doubles, NULL);
    double dom = sorted[0];
    size_t best = 0;
    for (size_t i = 0; i < row->len;) {
        size_t j = i;
        while (j < row->len && sorted[j] - sorted[i] <= tol) ++j;
        if (j == i) ++j;  // a NaN or infinite baseline is a run of its own (the C++ looped forever)
        if (j - i > best) {
            best = j - i;
            dom = sorted[i];
        }
        i = j;
    }
    free(sorted);

    IntArr main_seq = {NULL, 0, 0};
    IntArr satellites = {NULL, 0, 0};
    for (size_t i = 0; i < row->len; i++) {
        const int gi = row->items[i];
        if (fabs(glyphs[gi].bottom - dom) <= tol) array_push(&main_seq, gi);
        else array_push(&satellites, gi);
    }
    // Nothing off the baseline, or nothing on it: the x order already is
    // the reading order.
    if (satellites.len == 0 || main_seq.len == 0) {
        free(main_seq.items);
        free(satellites.items);
        return;
    }

    // Cluster the satellites: same baseline and horizontally adjacent
    // (no main-sequence-sized gap between them) means one run of
    // sub/superscript text, e.g. the three glyphs of "i=1".
    ARRAY(Cluster) clusters = ARRAY_INIT;
    for (size_t s = 0; s < satellites.len; s++) {
        const int gi = satellites.items[s];
        Cluster *into = NULL;
        for (size_t c = 0; c < clusters.len; c++) {
            Cluster *cl = &clusters.items[c];
            if (fabs(cl->base - glyphs[gi].bottom) <= tol && glyphs[gi].left - cl->right <= 0.6 * h_med) {
                into = cl;
                break;
            }
        }
        if (into == NULL) {
            Cluster fresh;
            memset(&fresh, 0, sizeof fresh);
            array_push(&clusters, fresh);
            into = &array_last(&clusters);
            into->base = glyphs[gi].bottom;
            into->top = glyphs[gi].top;
        }
        array_push(&into->glyphs, gi);
        into->right = dmax(into->right, glyphs[gi].right);
        into->top = dmax(into->top, glyphs[gi].top);
    }

    // Anchor each cluster to a main glyph, then emit the row.
    //
    // A cluster that ends before the main sequence even starts -- a
    // footnote's own superscript number at the head of the footnote --
    // has no glyph to follow, and leads the row instead. It used to be
    // hung after the first main glyph, so "1 Revision" read "R 1 evision".
    typedef ARRAY(const Cluster *) ClusterRefs;
    ClusterRefs *attached = (ClusterRefs *)xcalloc(main_seq.len, sizeof *attached);
    ClusterRefs leading = ARRAY_INIT;
    for (size_t c = 0; c < clusters.len; c++) {
        const Cluster *cl = &clusters.items[c];
        if (cl->right <= glyphs[main_seq.items[0]].left) {
            array_push(&leading, cl);
            continue;
        }
        size_t anchor_at = 0;
        for (size_t i = 0; i < main_seq.len; ++i)
            if (glyphs[main_seq.items[i]].left <= cl->right) anchor_at = i;
        // A cluster drawn over (or under) a glyph -- an accent, a limit --
        // belongs to the glyph it overlaps most, not to whichever starts
        // last before it ends: the \vec arrow over an italic x is set a
        // little to the left, ends before the x begins, and was hung on
        // the brace before it ("{\u20d7x}" for "{x\u20d7}").
        double c_left = 1e30;
        for (size_t k = 0; k < cl->glyphs.len; k++) c_left = dmin(c_left, glyphs[cl->glyphs.items[k]].left);
        double best_overlap = 0.3 * (cl->right - c_left);
        for (size_t i = 0; i < main_seq.len; ++i) {
            const TBox *m = &glyphs[main_seq.items[i]];
            const double ov = dmin(cl->right, m->right) - dmax(c_left, m->left);
            if (ov > best_overlap) {
                best_overlap = ov;
                anchor_at = i;
            }
        }
        array_push(&attached[anchor_at], cl);
    }
    IntArr out = {NULL, 0, 0};
    array_reserve(&out, row->len);
    sort_like_std(leading.items, leading.len, sizeof *leading.items, cmp_cluster_right, NULL);
    for (size_t c = 0; c < leading.len; c++)
        for (size_t k = 0; k < leading.items[c]->glyphs.len; k++) array_push(&out, leading.items[c]->glyphs.items[k]);
    free(leading.items);
    for (size_t i = 0; i < main_seq.len; ++i) {
        array_push(&out, main_seq.items[i]);
        ClusterRefs *here = &attached[i];
        sort_like_std(here->items, here->len, sizeof *here->items, cmp_cluster, NULL);
        for (size_t c = 0; c < here->len; c++)
            for (size_t k = 0; k < here->items[c]->glyphs.len; k++) array_push(&out, here->items[c]->glyphs.items[k]);
        free(here->items);
    }
    free(attached);
    for (size_t c = 0; c < clusters.len; c++) free(clusters.items[c].glyphs.items);
    free(clusters.items);
    free(main_seq.items);
    free(satellites.items);
    free(row->items);
    *row = out;
}

static void order_row_glyphs(const TBox *glyphs, const PdfTextBox *texts, double h_med, IntArr *row) {
    order_row_glyphs_by_baseline(glyphs, h_med, row);
    move_combining_marks_after_base(glyphs, texts, row);
}

// --- joining rows ----------------------------------------------------------

// Whether a row begins with a list marker -- a bullet of some kind, or
// a number or letter followed by a dot or bracket.
//
// Used only to decide whether that row's indentation is worth keeping.
// A paragraph's first line is indented too, and reproducing that would
// put stray spaces through ordinary prose; a list's indentation is the
// only thing that says which item is nested under which.
static bool starts_with_list_marker(StrView line) {
    static const char *const kBullets[] = {"•", "–", "—", "‣", "◦",
                                           "·", "▪", "⁃", "*"};
    for (size_t b = 0; b < sizeof kBullets / sizeof *kBullets; b++)
        if (sv_starts_with(line, sv_from_cstr(kBullets[b]))) return true;
    // "1." / "12)" / "a." / "iv)" -- up to three digits, one letter, or
    // a short roman numeral, then a dot or bracket. Any run of up to five
    // letters used to qualify, so the tail of a hyphenated word that ends
    // a sentence -- "tions. A derivation consists ..." after "deriva-" --
    // read as a list item: it was indented, and the indent then stopped
    // the hyphenated word from being rejoined.
    size_t i = 0;
    bool digits = true, roman = true;
    while (i < line.len && i < 4 && isalnum((unsigned char)line.ptr[i]) != 0) {
        const char c = (char)tolower((unsigned char)line.ptr[i]);
        if (!isdigit((unsigned char)c)) digits = false;
        if (strchr("ivxlc", c) == NULL) roman = false;
        ++i;
    }
    if (i == 0 || i >= line.len || (line.ptr[i] != '.' && line.ptr[i] != ')')) return false;
    return (digits && i <= 3) || i == 1 || roman;
}

// The median of `n` values (destroyed: partially sorted as
// std::nth_element leaves them).
static double median_in_place(double *vals, size_t n) {
    nth_element_like_std(vals, n, n / 2, sizeof *vals, cmp_doubles, NULL);
    return vals[n / 2];
}

// Join whole visual rows: exactly one newline between rows, and never
// one inside a row.
//
// pdf_text_join_glyphs has to infer line breaks from geometry, because it
// is handed a bare run of glyph indices with no structure. That inference
// is what shreds an equation: every step between a formula's baselines
// looks like a new line. A caller that already knows where the rows are
// should not pay for the guess, so this takes the rows and uses them.
void pdf_text_join_rows(const PdfTextBox *glyphs, size_t n, const PdfTextIndices *rows, size_t nrows, int rotate,
                        Str *text) {
    TBox *geo = geometry(glyphs, n, rotate);
    Str line = STR_INIT;
    // The leftmost edge of any row that starts with a list marker: the
    // outermost list level on this page, which deeper ones are measured
    // against.
    double base_indent = 0;
    bool have_base = false;
    for (size_t r = 0; r < nrows; r++) {
        const PdfTextIndices *row = &rows[r];
        if (row->len == 0) continue;
        join_row_text(glyphs, n, geo, row->items, row->len, &line);
        if (line.len == 0 || !starts_with_list_marker(str_view(&line))) continue;
        const double left = glyphs[row->items[0]].left;
        if (!have_base || left < base_indent) {
            base_indent = left;
            have_base = true;
        }
    }
    // One indent step, in points. Derived from the text size rather than
    // fixed, so it travels between a 9pt paper and a 14pt one.
    double step = 18.0;
    if (n != 0) {
        double *h = (double *)xmalloc(n * sizeof *h);
        for (size_t i = 0; i < n; i++) h[i] = dmax(glyphs[i].top - glyphs[i].bottom, 1e-6);
        step = dmax(6.0, median_in_place(h, n) * 1.5);
        free(h);
    }

    str_clear(text);
    for (size_t r = 0; r < nrows; r++) {
        const PdfTextIndices *row = &rows[r];
        join_row_text(glyphs, n, geo, row->items, row->len, &line);
        if (line.len == 0) continue;
        if (text->len != 0) {
            // A word broken over a row end is one word, same rule
            // pdf_text_join_glyphs applies between lines. Decided on the
            // row's own text, before any indentation below is added.
            if (pdf_text_ends_with_letter_hyphen(str_view(text)) && islower((unsigned char)line.ptr[0])) {
                str_truncate(text, text->len - 1);
                str_append(text, str_view(&line));
                continue;
            }
            str_push(text, '\n');
        }
        // A nested list item keeps its indentation, so which item sits
        // under which survives being copied out. Only list rows: a
        // paragraph's own first-line indent is not structure, and
        // reproducing it would scatter spaces through prose.
        if (have_base && row->len != 0 && starts_with_list_marker(str_view(&line))) {
            const double left = glyphs[row->items[0]].left;
            // (A NaN or far-off-page edge: the INT_MIN x86 gave the old
            // C++ cast, which was undefined there.)
            const double steps = (left - base_indent) / step + 0.5;
            const int depth = steps > -2147483649.0 && steps < 2147483648.0 ? (int)steps : INT_MIN;
            if (depth > 0) {
                const size_t pad = (size_t)(depth < 8 ? depth : 8) * 2;
                for (size_t k = 0; k < pad; k++) str_insert(&line, 0, SV_LIT(" "));
            }
        }
        str_append(text, str_view(&line));
    }
    str_free(&line);
    free(geo);
}

// --- grouping glyphs into rows ---------------------------------------------

typedef struct Group {
    double base;
    IntArr glyphs;
} Group;

typedef struct Groups {
    Group *items;
    size_t len, cap;
} Groups;

static int cmp_by_bottom_desc(const void *a, const void *b, void *ctx) {
    const TBox *g = ((const GeoCtx *)ctx)->g;
    const double l = g[*(const int *)a].bottom, r = g[*(const int *)b].bottom;
    return l > r ? -1 : (r > l ? 1 : 0);
}

static int cmp_group_size(const void *a, const void *b, void *ctx) {
    const Groups *groups = (const Groups *)ctx;
    const size_t l = groups->items[*(const size_t *)a].glyphs.len, r = groups->items[*(const size_t *)b].glyphs.len;
    return l < r ? -1 : (l > r ? 1 : 0);
}

static int cmp_row_top_desc(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const double l = ((const PdfGlyphRow *)a)->top, r = ((const PdfGlyphRow *)b)->top;
    return l > r ? -1 : (r > l ? 1 : 0);
}

// Whether every glyph of `sat` is set noticeably smaller than the
// typical (median) glyph of `host`.
static bool set_smaller(const TBox *glyphs, const IntArr *sat, const IntArr *host) {
    double *hh = (double *)xmalloc((host->len ? host->len : 1) * sizeof *hh);
    for (size_t k = 0; k < host->len; k++) hh[k] = glyphs[host->items[k]].top - glyphs[host->items[k]].bottom;
    const double host_h = median_in_place(hh, host->len);
    free(hh);
    for (size_t k = 0; k < sat->len; k++)
        if (glyphs[sat->items[k]].top - glyphs[sat->items[k]].bottom > 0.9 * host_h) return false;
    return true;
}

// Horizontal distance between two groups' extents (0 if they overlap).
static double x_gap(const TBox *glyphs, const IntArr *a, const IntArr *b) {
    double alo = 1e30, ahi = -1e30, blo = 1e30, bhi = -1e30;
    for (size_t k = 0; k < a->len; k++) {
        alo = dmin(alo, glyphs[a->items[k]].left);
        ahi = dmax(ahi, glyphs[a->items[k]].right);
    }
    for (size_t k = 0; k < b->len; k++) {
        blo = dmin(blo, glyphs[b->items[k]].left);
        bhi = dmax(bhi, glyphs[b->items[k]].right);
    }
    return dmax(dmax(0.0, alo - bhi), blo - ahi);
}

// Step 2 of grouping: fold satellites in. A sub/superscript, or the
// summation sign it hangs off, is a *small* group close to a bigger one;
// two lines of running text are two big groups a full line pitch apart.
// Folding smallest-first into the nearest group at least its own size,
// and only within 0.8 of the dominant text height, keeps those two cases
// apart: leading is never that tight (a line pitch runs ~1.3x the glyph
// box height even in dense typesetting), while a subscript drops well
// under it.
//
// Smallest group first each round, so a sub-subscript settles onto its
// subscript before that subscript settles onto the main line.
// `host_must_be_bigger` is what stops two full text lines from
// collapsing into each other: neither is a satellite of the other.
static void fold_groups(const TBox *glyphs, double h_med, Groups *groups, double max_dist, bool host_must_be_bigger,
                        size_t satellite_max) {
    size_t *by_size = NULL;
    for (;;) {
        by_size = (size_t *)xrealloc(by_size, (groups->len ? groups->len : 1) * sizeof *by_size);
        for (size_t i = 0; i < groups->len; ++i) by_size[i] = i;
        sort_stable(by_size, groups->len, sizeof *by_size, cmp_group_size, groups);
        bool merged = false;
        for (size_t f = 0; f < groups->len; f++) {
            const size_t from = by_size[f];
            if (groups->items[from].glyphs.len > satellite_max) continue;
            size_t to = groups->len;
            double best = max_dist;
            for (size_t j = 0; j < groups->len; ++j) {
                if (j == from) continue;
                if (host_must_be_bigger && groups->items[j].glyphs.len < groups->items[from].glyphs.len) continue;
                if (!host_must_be_bigger && groups->items[j].glyphs.len <= satellite_max) continue;
                const IntArr *sat = &groups->items[from].glyphs, *host = &groups->items[j].glyphs;
                // The lone-leftover pass only takes what is set
                // smaller than the row it would join -- an index
                // under a summation is script size. A short line at
                // full size is a line: the `};` closing a block in a
                // code listing, two glyphs a line pitch below the
                // `sha256 = ...` line above it, was folded into that
                // line as if it were its index, and read "s }; ha256".
                if (!host_must_be_bigger && !set_smaller(glyphs, sat, host)) continue;
                // And only what sits beside or under the row it
                // joins. A sub/superscript, a limit or a fraction's arm
                // is next to or beneath its base; something well off
                // to the side is not part of it. An inference rule's
                // label -- "(select)", centred between premise and
                // conclusion far to the right -- was close enough in y
                // to both that it folded into one and the other folded
                // into it, welding premise, label and conclusion into
                // the single row "e ->* {b} x = ' e.x -> e e' in b".
                if (x_gap(glyphs, sat, host) > 3.0 * h_med) continue;
                // Full-size text has to overlap its host outright.
                // What sits BESIDE a row and joins it is script size (a
                // subscript, an exponent); full-size satellites -- a
                // fraction's numerator, a \vec arrow, whose box is
                // full height -- sit over or under it. Two full-size
                // groups side by side are separate things: the premise
                // of an inference rule and its "(matchnonempty)" label,
                // which outnumbered it, absorbed it as a "satellite"
                // and shredded its order. Runs of text only (three
                // glyphs or more): a lone big operator -- the summation
                // sign beside its fraction's numerator -- is part of
                // the expression next to it.
                if (sat->len >= 3 && !set_smaller(glyphs, sat, host) && x_gap(glyphs, sat, host) > 0) continue;
                const double d = fabs(groups->items[j].base - groups->items[from].base);
                if (d > best) continue;
                // A tie (equidistant neighbours above and below) goes
                // to the bigger of the two, so the result doesn't
                // depend on which was seen first.
                if (d < best || to == groups->len || groups->items[j].glyphs.len > groups->items[to].glyphs.len) {
                    best = d;
                    to = j;
                }
            }
            if (to == groups->len) continue;
            IntArr *dst = &groups->items[to].glyphs;
            const IntArr *src = &groups->items[from].glyphs;
            array_reserve(dst, dst->len + src->len);
            if (src->len) memcpy(dst->items + dst->len, src->items, src->len * sizeof *src->items);
            dst->len += src->len;
            free(groups->items[from].glyphs.items);
            array_remove(groups, from);
            merged = true;
            break;
        }
        if (!merged) break;
    }
    free(by_size);
}

// The value the most entries agree on, to within `tol`. Ties keep the
// lowest, which only matters for a page too sparse to have a real
// margin anyway. Sorts `vals`.
static double modal(double *vals, size_t n, double tol) {
    if (n == 0) return 0.0;
    sort_like_std(vals, n, sizeof *vals, cmp_doubles, NULL);
    double best = vals[0];
    size_t best_n = 0;
    for (size_t i = 0; i < n;) {
        size_t j = i;
        while (j < n && vals[j] - vals[i] <= tol) ++j;
        if (j == i) ++j;  // a NaN or infinite value is a run of its own (the C++ looped forever)
        if (j - i > best_n) {
            best_n = j - i;
            best = vals[i];
        }
        i = j;
    }
    return best;
}

// Groups one block of glyphs (`subset`, `nsub` indices into `glyphs`,
// which are already in the read orientation) into visual rows, top to
// bottom, and appends them to `*rows` -- steps 1-3 of page_rows_geo
// below, which calls this once per column of a multi-column page (or
// once for the whole page otherwise). `h_med` is the page's dominant
// text height. `texts` are the boxes themselves, for each glyph's text.
static void group_block_rows(const TBox *glyphs, const PdfTextBox *texts, const int *subset, size_t nsub,
                             double h_med, PdfGlyphRowList *rows) {
    if (nsub == 0) return;

    // Step 1: bucket glyphs by baseline. Glyphs set on the same line of
    // type share a baseline exactly, so this needs only enough slack to
    // absorb a producer's rounding.
    int *order = (int *)xmalloc(nsub * sizeof *order);
    memcpy(order, subset, nsub * sizeof *order);
    GeoCtx ctx = {glyphs};
    sort_like_std(order, nsub, sizeof *order, cmp_by_bottom_desc, &ctx);
    Groups groups = {NULL, 0, 0};
    for (size_t k = 0; k < nsub; k++) {
        const int gi = order[k];
        const double base = glyphs[gi].bottom;
        if (groups.len != 0 && array_last(&groups).base - base <= 0.25 * h_med) {
            array_push(&array_last(&groups).glyphs, gi);
        } else {
            Group g;
            g.base = base;
            g.glyphs = (IntArr){NULL, 0, 0};
            array_push(&g.glyphs, gi);
            array_push(&groups, g);
        }
    }
    free(order);

    // Step 2: fold satellites in (fold_groups).
    fold_groups(glyphs, h_med, &groups, 0.8 * h_med, true, SIZE_MAX);
    // A lone leftover -- the index under a summation that ended up
    // further from its row than anything else is from anything -- joins
    // the nearest real row rather than becoming a row of its own that
    // the caret would stop on for one keystroke.
    fold_groups(glyphs, h_med, &groups, 1.3 * h_med, false, 2);

    // Step 3: order, and classify. The block's rows are built on their
    // own, so the sort and the margins below see this block only.
    PdfGlyphRowList block = {NULL, 0, 0};
    array_reserve(&block, groups.len);
    for (size_t k = 0; k < groups.len; k++) {
        Group *g = &groups.items[k];
        order_row_glyphs(glyphs, texts, h_med, &g->glyphs);
        PdfGlyphRow row;
        memset(&row, 0, sizeof row);
        row.glyphs.items = g->glyphs.items;
        row.glyphs.len = g->glyphs.len;
        row.glyphs.cap = g->glyphs.cap;
        row.top = glyphs[row.glyphs.items[0]].top;
        row.bottom = glyphs[row.glyphs.items[0]].bottom;
        for (size_t i = 0; i < row.glyphs.len; i++) {
            row.top = dmax(row.top, glyphs[row.glyphs.items[i]].top);
            row.bottom = dmin(row.bottom, glyphs[row.glyphs.items[i]].bottom);
        }
        array_push(&block, row);
    }
    free(groups.items);
    sort_like_std(block.items, block.len, sizeof *block.items, cmp_row_top_desc, NULL);

    // The text block's own margins: the row start and row end shared by
    // more rows than any other, which on a page of justified prose is
    // the measure itself.
    double *lefts = (double *)xmalloc((block.len ? block.len : 1) * sizeof *lefts);
    double *rights = (double *)xmalloc((block.len ? block.len : 1) * sizeof *rights);
    for (size_t r = 0; r < block.len; r++) {
        const PdfGlyphRow *row = &block.items[r];
        lefts[r] = glyphs[row->glyphs.items[0]].left;
        double right = 0;
        for (size_t i = 0; i < row->glyphs.len; i++) right = dmax(right, glyphs[row->glyphs.items[i]].right);
        rights[r] = right;
    }
    // A point of slack on the margins: justified text lines up exactly,
    // but a producer's rounding can wobble the odd row. `modal` sorts
    // what it is given, so it gets copies -- `lefts`/`rights` stay
    // parallel to `rows` for the per-row test below.
    double *sorted = (double *)xmalloc((block.len ? block.len : 1) * sizeof *sorted);
    memcpy(sorted, lefts, block.len * sizeof *sorted);
    const double margin_l = modal(sorted, block.len, 1.0);
    memcpy(sorted, rights, block.len * sizeof *sorted);
    const double margin_r = modal(sorted, block.len, 1.0);
    free(sorted);

    for (size_t i = 0; i < block.len; ++i) {
        PdfGlyphRow *row = &block.items[i];
        // How far off the row's own dominant baseline its furthest glyph
        // sits. Running text with a subscript lands around 0.35 of the
        // text height; a displayed equation, with indices under big
        // operators, is comfortably past 0.7.
        double *bases = (double *)xmalloc(row->glyphs.len * sizeof *bases);
        for (size_t k = 0; k < row->glyphs.len; k++) bases[k] = glyphs[row->glyphs.items[k]].bottom;
        // Glyphs set on one line of type share a baseline exactly, so
        // this wants to be essentially an exact count, not a cluster --
        // slack here would let a superscript's own baseline merge with
        // the main one and hide the very thing being looked for.
        const double dom = modal(bases, row->glyphs.len, 0.05 * h_med);
        double spread = 0;
        int off = 0;
        for (size_t k = 0; k < row->glyphs.len; k++) {
            const double b = bases[k];
            spread = dmax(spread, fabs(b - dom));
            if (fabs(b - dom) > 0.3 * h_med) ++off;
        }
        free(bases);
        // ...and whether the row is set apart from the text block at all.
        // A line of prose that happens to carry an inline fraction still
        // runs margin to margin; a displayed equation is indented,
        // centred, or both. Requiring this is what keeps the handful of
        // very formula-dense sentences in a maths book navigable.
        const double left = lefts[i];
        const bool full_measure = left <= margin_l + 0.5 * h_med && rights[i] >= margin_r - 0.5 * h_med;
        row->display_math = spread > 0.6 * h_med && off * 25 >= (int)row->glyphs.len && !full_measure;
    }
    free(lefts);
    free(rights);

    array_reserve(rows, rows->len + block.len);
    if (block.len) memcpy(rows->items + rows->len, block.items, block.len * sizeof *block.items);
    rows->len += block.len;
    free(block.items);
}

// --- Multi-column pages ---
//
// A two-column paper sets a line of its left column on the same baseline
// as a line of its right column, so grouping a page by baseline alone
// welds the two into one "row" that reads straight across the gutter:
// "tools are stateful; they destructively update ... configuration
// changes are typically not under the", half of each column at a time.
// A caret walking those rows hops between columns on every `l` past the
// gutter, `j` never follows the text down a column, and a selection or
// yank of one paragraph comes back interleaved with the column beside it.
//
// So the gutter is found first, and each column is grouped into rows on
// its own (see page_rows_geo).

typedef struct IntArrList {
    IntArr *items;
    size_t len, cap;
} IntArrList;

static void int_arr_list_free(IntArrList *l) {
    for (size_t i = 0; i < l->len; i++) free(l->items[i].items);
    free(l->items);
    *l = (IntArrList){NULL, 0, 0};
}

// A page's glyphs bucketed by baseline -- the same coarse grouping as
// step 1 of group_block_rows, top to bottom. Used to look for a gutter
// and to decide which parts of the page span it.
static void baseline_buckets(const TBox *glyphs, size_t n, double h_med, IntArrList *buckets) {
    int *order = (int *)xmalloc((n ? n : 1) * sizeof *order);
    for (size_t i = 0; i < n; ++i) order[i] = (int)i;
    GeoCtx ctx = {glyphs};
    sort_like_std(order, n, sizeof *order, cmp_by_bottom_desc, &ctx);
    double base = 0;
    for (size_t k = 0; k < n; k++) {
        const int gi = order[k];
        const double b = glyphs[gi].bottom;
        if (buckets->len != 0 && base - b <= 0.25 * h_med) {
            array_push(&array_last(buckets), gi);
        } else {
            IntArr fresh = {NULL, 0, 0};
            array_push(&fresh, gi);
            array_push(buckets, fresh);
            base = b;
        }
    }
    free(order);
}

// One line's glyphs split into horizontal runs: a gap of at least
// `min_gap` separates two runs.
typedef struct Run {
    double left, right;
    IntArr glyphs;
} Run;

typedef struct RunList {
    Run *items;
    size_t len, cap;
} RunList;

static void run_list_free(RunList *l) {
    for (size_t i = 0; i < l->len; i++) free(l->items[i].glyphs.items);
    free(l->items);
    *l = (RunList){NULL, 0, 0};
}

// `*runs` is replaced.
static void line_runs(const TBox *glyphs, const IntArr *line_in, double min_gap, RunList *runs) {
    run_list_free(runs);
    int *line = (int *)xmalloc((line_in->len ? line_in->len : 1) * sizeof *line);
    if (line_in->len) memcpy(line, line_in->items, line_in->len * sizeof *line);
    GeoCtx ctx = {glyphs};
    sort_like_std(line, line_in->len, sizeof *line, cmp_by_left, &ctx);
    for (size_t k = 0; k < line_in->len; k++) {
        const int gi = line[k];
        const TBox *g = &glyphs[gi];
        if (runs->len == 0 || g->left - array_last(runs).right >= min_gap) {
            Run r;
            r.left = g->left;
            r.right = g->right;
            r.glyphs = (IntArr){NULL, 0, 0};
            array_push(&r.glyphs, gi);
            array_push(runs, r);
        } else {
            array_last(runs).right = dmax(array_last(runs).right, g->right);
            array_push(&array_last(runs).glyphs, gi);
        }
    }
    free(line);
}

// The x position of a two-column page's gutter, or NaN when the page is
// not set in two columns.
//
// A gutter is a vertical strip near the middle of the text that lines
// stop short of: many lines end just before it or start just after it,
// and few run straight across. Counting lines that come up to the strip
// -- rather than only lines with a gap at it -- matters, because the two
// columns' baselines need not line up at all: a column that starts with
// a heading puts every line of it a few points off the other column's,
// and then no single line has text on both sides. Requiring more lines
// to stop at the strip than cross it is what keeps a single-column page
// with the odd table (whose rows have wide gaps too) from being cut in
// half: its prose crosses the middle on every line.
static double find_column_gutter(const TBox *glyphs, size_t n, const RunList *line_runs_, size_t nlines, double h_med,
                                 double *strip_width) {
    double xmin = DBL_MAX, xmax = -DBL_MAX;
    for (size_t i = 0; i < n; i++) {
        xmin = dmin(xmin, glyphs[i].left);
        xmax = dmax(xmax, glyphs[i].right);
    }
    const double width = xmax - xmin;
    if (!(width > 0) || nlines < 6) return (double)NAN;
    const double near = 3.0 * h_med;
    const double min_run = 10.0 * h_med;

    // Scan the middle of the text block in half-point steps.
    const double x0 = xmin + 0.3 * width, x1 = xmin + 0.7 * width, dx = 0.5;
    // (A page whose glyphs span an absurd or infinite width -- only a
    // malformed file -- has no gutter to find: the C++ cast that count to
    // size_t undefined, or tried to allocate it.)
    const double span = (x1 - x0) / dx;
    if (!(span < 1e8)) return (double)NAN;
    const size_t steps = (size_t)span + 1;
    //
    // A gutter has text on both sides of it, so lines have to end just
    // before it AND start just after it, each in numbers. Lines merely
    // ending around the same place is the ragged right edge of a
    // single-column page whose prose stops short of its centred
    // equations' numbers -- not a gutter.
    int *cross = (int *)xcalloc(steps, sizeof *cross);
    int *stop = (int *)xcalloc(steps, sizeof *stop);
    int *ends = (int *)xcalloc(steps, sizeof *ends);
    int *starts = (int *)xcalloc(steps, sizeof *starts);
    for (size_t k = 0; k < steps; ++k) {
        const double x = x0 + (double)k * dx;
        for (size_t l = 0; l < nlines; l++) {
            const RunList *runs = &line_runs_[l];
            bool crosses = false, ends_here = false, starts_here = false;
            for (size_t ri = 0; ri < runs->len; ri++) {
                const Run *r = &runs->items[ri];
                if (r->left < x && x < r->right) crosses = true;
                // Only a run as long as a column line is evidence: the
                // numerator of a fraction or the limits of a summation sign
                // in a centred equation also stop near the middle of the
                // page, a line of their own each, and enough of them made a
                // single-column page of displayed maths look like two.
                const bool long_run = r->right - r->left >= min_run;
                if (long_run && r->right <= x && x - r->right <= near) ends_here = true;
                if (long_run && r->left >= x && r->left - x <= near) starts_here = true;
            }
            if (crosses) {
                ++cross[k];
            } else if (ends_here || starts_here) {
                ++stop[k];
                ends[k] += ends_here ? 1 : 0;
                starts[k] += starts_here ? 1 : 0;
            }
        }
    }
    // The best position: the fewest lines crossing, then the most lines
    // stopping at it.
    size_t best = steps;
    for (size_t k = 0; k < steps; ++k) {
        if (stop[k] < 6 || stop[k] < 2 * cross[k]) continue;
        if (ends[k] < 3 || starts[k] < 3 || 4 * ends[k] < stop[k] || 4 * starts[k] < stop[k]) continue;
        if (best == steps || cross[k] < cross[best] || (cross[k] == cross[best] && stop[k] > stop[best])) best = k;
    }
    double gx = (double)NAN;
    if (best != steps) {
        // Centre it in the white strip: the run of positions around it that
        // no more lines cross, so the gutter sits in the middle of the white
        // space rather than hard against one column.
        size_t lo = best, hi = best;
        while (lo > 0 && cross[lo - 1] <= cross[best]) --lo;
        while (hi + 1 < steps && cross[hi + 1] <= cross[best]) ++hi;
        gx = x0 + (double)(lo + hi) / 2 * dx;
        *strip_width = (double)(hi - lo) * dx;
        // Both sides have to carry real text: a page with a short caption off
        // to one side is not two columns.
        size_t n_left = 0;
        for (size_t i = 0; i < n; i++)
            if ((glyphs[i].left + glyphs[i].right) / 2 < gx) ++n_left;
        const size_t n_right = n - n_left;
        if (n_left * 5 < n || n_right * 5 < n) gx = (double)NAN;
    }
    free(cross);
    free(stop);
    free(ends);
    free(starts);
    return gx;
}

typedef enum Side { SIDE_LEFT = 0, SIDE_RIGHT = 1, SIDE_FULL = 2 } Side;

typedef struct SidedGlyph {
    int gi;
    Side side;
} SidedGlyph;

typedef struct Line {
    bool full;
    double base, top, bottom;
    ARRAY(SidedGlyph) glyphs;
} Line;

typedef struct Block {
    bool full;
    IntArr left, right;
} Block;

// Groups `n` boxes (already in the read orientation) into rows, appended
// to `*rows`. `texts` are the boxes themselves, for each glyph's text.
static void page_rows_geo(const TBox *glyphs, const PdfTextBox *texts, size_t n, PdfGlyphRowList *rows) {
    if (n == 0) return;

    // The page's dominant text size, which every threshold below is a
    // fraction of. Median rather than mean so a page's running header,
    // footnotes and footer (all smaller) don't drag it.
    double *heights = (double *)xmalloc(n * sizeof *heights);
    for (size_t i = 0; i < n; i++) heights[i] = dmax(glyphs[i].top - glyphs[i].bottom, 1e-6);
    const double h_med = median_in_place(heights, n);
    free(heights);

    // Multi-column pages (see find_column_gutter): find the gutter, if any.
    IntArrList buckets = {NULL, 0, 0};
    baseline_buckets(glyphs, n, h_med, &buckets);
    // Looking for the gutter, a line breaks into runs at anything wider
    // than an ordinary word space: a gutter can be as narrow as LaTeX's
    // default \columnsep, 10pt -- one text height. The odd loose word
    // space this also breaks at does no harm, since the search wants
    // many lines stopping at the same place.
    RunList *runs = (RunList *)xcalloc(buckets.len ? buckets.len : 1, sizeof *runs);
    for (size_t i = 0; i < buckets.len; i++) line_runs(glyphs, &buckets.items[i], 0.4 * h_med, &runs[i]);
    double strip = 0;
    const double gx = find_column_gutter(glyphs, n, runs, buckets.len, h_med, &strip);
    if (isnan(gx)) {
        int *all = (int *)xmalloc(n * sizeof *all);
        for (size_t i = 0; i < n; i++) all[i] = (int)i;
        group_block_rows(glyphs, texts, all, n, h_med, rows);
        free(all);
    } else {
        // Deciding which side of the gutter each part of a line is on wants
        // gaps the size of the gutter itself, so a full-width line is not
        // split at a word space that happens to fall at the gutter.
        const double split_gap = dmax(0.4 * h_med, 0.6 * strip);
        for (size_t i = 0; i < buckets.len; ++i) line_runs(glyphs, &buckets.items[i], split_gap, &runs[i]);

        // Each baseline either spans the gutter -- a running header, the
        // title, a wide figure's caption, a centred page number -- or falls
        // on one side or both. A run that reaches only a little way across
        // (an overfull line poking into the gutter) stays with the column it
        // belongs to; one that reaches well into both columns, or is narrow
        // and centred on the gutter, is full width.
        Line *lines = (Line *)xcalloc(buckets.len ? buckets.len : 1, sizeof *lines);
        const size_t nlines = buckets.len;
        const double reach = 2.0 * h_med;
        for (size_t i = 0; i < nlines; ++i) {
            Line *line = &lines[i];
            const IntArr *bucket = &buckets.items[i];
            line->base = glyphs[bucket->items[0]].bottom;
            line->top = -DBL_MAX;
            line->bottom = DBL_MAX;
            for (size_t k = 0; k < bucket->len; k++) {
                line->top = dmax(line->top, glyphs[bucket->items[k]].top);
                line->bottom = dmin(line->bottom, glyphs[bucket->items[k]].bottom);
            }
            for (size_t ri = 0; ri < runs[i].len; ri++) {
                const Run *run = &runs[i].items[ri];
                Side side;
                if (run->right <= gx) {
                    side = SIDE_LEFT;
                } else if (run->left >= gx) {
                    side = SIDE_RIGHT;
                } else {
                    const double into_left = gx - run->left, into_right = run->right - gx;
                    if ((into_left >= reach && into_right >= reach) || (into_left < reach && into_right < reach))
                        side = SIDE_FULL;
                    else
                        side = into_left > into_right ? SIDE_LEFT : SIDE_RIGHT;
                }
                if (side == SIDE_FULL) line->full = true;
                for (size_t k = 0; k < run->glyphs.len; k++) {
                    const SidedGlyph sg = {run->glyphs.items[k], side};
                    array_push(&line->glyphs, sg);
                }
            }
        }
        // A sub/superscript hanging off a full-width line (an author's
        // affiliation mark, an index in a wide equation) sits on its own
        // baseline and on one side of the gutter; left alone it would open a
        // two-column block of its own between two full-width lines. Small and
        // close to a bigger full-width line, it goes with that line.
        for (size_t i = 0; i < nlines; ++i) {
            if (lines[i].full || lines[i].glyphs.len > 3) continue;
            for (size_t j = 0; j < nlines; ++j) {
                if (j == i || !lines[j].full || lines[j].glyphs.len <= lines[i].glyphs.len) continue;
                if (fabs(lines[j].base - lines[i].base) <= 0.8 * h_med) {
                    lines[i].full = true;
                    break;
                }
            }
        }

        // Consecutive lines of the same kind make one block: a full-width
        // block is read as it stands, a two-column block as its whole left
        // column and then its whole right column. Each column is grouped on
        // its own, so its rows cannot weld to the other column's however the
        // two columns' baselines happen to line up.
        //
        // A band of white running right across the page also ends a block.
        // It is what sets a paper's author block (one author over each
        // column) apart from the abstract below it -- without it the second
        // author was read after the whole of the first column -- and what
        // divides the columns around a full-width figure that has no text of
        // its own. The band has to be well over a line's own leading, and
        // blank in both columns at once, so a section heading's extra space
        // in one column never cuts the page in two.
        const double band = 2.5 * h_med;
        ARRAY(Block) blocks = ARRAY_INIT;
        double prev_bottom = DBL_MAX;
        for (size_t i = 0; i < nlines; i++) {
            const Line *line = &lines[i];
            const bool gap_above = prev_bottom - line->top >= band;
            prev_bottom = dmin(prev_bottom, line->bottom);
            if (blocks.len == 0 || array_last(&blocks).full != line->full || gap_above) {
                Block fresh;
                memset(&fresh, 0, sizeof fresh);
                fresh.full = line->full;
                array_push(&blocks, fresh);
            }
            Block *b = &array_last(&blocks);
            for (size_t k = 0; k < line->glyphs.len; k++) {
                const SidedGlyph *sg = &line->glyphs.items[k];
                if (line->full || sg->side == SIDE_LEFT)
                    array_push(&b->left, sg->gi);
                else
                    array_push(&b->right, sg->gi);
            }
        }
        for (size_t i = 0; i < blocks.len; i++) {
            const Block *b = &blocks.items[i];
            group_block_rows(glyphs, texts, b->left.items, b->left.len, h_med, rows);
            group_block_rows(glyphs, texts, b->right.items, b->right.len, h_med, rows);
            free(b->left.items);
            free(b->right.items);
        }
        free(blocks.items);
        for (size_t i = 0; i < nlines; i++) free(lines[i].glyphs.items);
        free(lines);
    }
    for (size_t i = 0; i < buckets.len; i++) run_list_free(&runs[i]);
    free(runs);
    int_arr_list_free(&buckets);
}

void pdf_text_page_rows(const PdfTextBox *glyphs, size_t n, int rotate, PdfGlyphRowList *rows) {
    pdf_glyph_row_list_free(rows);
    // 90/270 swap the reading and line-advance axes; 180 flips both.
    // Either way the grouping wants the read orientation, and the caller
    // wants row extents back in its own space.
    TBox *geo = geometry(glyphs, n, rotate);
    page_rows_geo(geo, glyphs, n, rows);
    free(geo);
    if (rotate == 90 || rotate == 180 || rotate == 270) {
        for (size_t r = 0; r < rows->len; r++) {
            PdfGlyphRow *row = &rows->items[r];
            if (row->glyphs.len == 0) continue;
            row->top = glyphs[row->glyphs.items[0]].top;
            row->bottom = glyphs[row->glyphs.items[0]].bottom;
            for (size_t i = 0; i < row->glyphs.len; i++) {
                const PdfTextBox *g = &glyphs[row->glyphs.items[i]];
                row->top = dmax(row->top, g->top);
                row->bottom = dmin(row->bottom, g->bottom);
            }
        }
    }
}

// --- selection -------------------------------------------------------------

// Distance^2 from a point to a glyph box (0 if inside), y-up boxes.
static double dist2(const PdfTextBox *g, double px, double py) {
    double dx = dmax(dmax(g->left - px, 0.0), px - g->right);
    double dy = dmax(dmax(g->bottom - py, 0.0), py - g->top);
    return dx * dx + dy * dy;
}

static size_t nearest(const PdfTextBox *glyphs, size_t n, double px, double py) {
    size_t best = 0;
    double best_d = dist2(&glyphs[0], px, py);
    for (size_t i = 1; i < n; ++i) {
        double d = dist2(&glyphs[i], px, py);
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

void pdf_text_selection_range(const PdfTextBox *glyphs, size_t n, double ax, double ay, double bx, double by,
                              int rotate, PdfTextIndices *out) {
    out->len = 0;
    if (n == 0) return;
    const size_t ai = nearest(glyphs, n, ax, ay), bi = nearest(glyphs, n, bx, by);

    // The run between the two ends in VISUAL order, not in the order the
    // content stream happened to emit its glyphs.
    //
    // Taking the contiguous range of glyph *indices* is what this did,
    // and it is wrong on most real pages: a typeset page routinely emits
    // the body, then the running header, then the footnotes, so the
    // indices between two points in the body can include the header
    // (451 of the 485 pages of one real book jump back up the page at
    // least once -- see pdf_text_page_rows). A reader dragging over two
    // paragraphs got the page furniture in between as well.
    //
    // So the ends are located in the row structure and everything
    // between them, row by row, is taken. That is the same order the
    // keyboard caret moves in, so the two selection paths can no longer
    // disagree about what is selected.
    PdfGlyphRowList rows = {NULL, 0, 0};
    pdf_text_page_rows(glyphs, n, rotate, &rows);
    // Where each glyph sits visually: which row, and how far along it.
    int *row_of = (int *)xmalloc(n * sizeof *row_of);
    int *col_of = (int *)xmalloc(n * sizeof *col_of);
    for (size_t i = 0; i < n; i++) row_of[i] = col_of[i] = -1;
    for (size_t r = 0; r < rows.len; ++r) {
        const PdfTextIndices *row = &rows.items[r].glyphs;
        for (size_t c = 0; c < row->len; ++c) {
            const size_t gi = (size_t)row->items[c];
            if (gi < n) {
                row_of[gi] = (int)r;
                col_of[gi] = (int)c;
            }
        }
    }
    // A glyph pdf_text_page_rows somehow left out (it puts every glyph in
    // exactly one row, so this is belt and braces) falls back to the old
    // index-range behaviour rather than vanishing.
    if (row_of[ai] < 0 || row_of[bi] < 0) {
        const size_t lo = ai < bi ? ai : bi, hi = ai < bi ? bi : ai;
        array_reserve(out, hi - lo + 1);
        for (size_t i = lo; i <= hi; ++i) array_push(out, (int)i);
    } else {
        int start_r = row_of[ai], start_c = col_of[ai], end_r = row_of[bi], end_c = col_of[bi];
        if (end_r < start_r || (end_r == start_r && end_c < start_c)) {
            int t = start_r;
            start_r = end_r;
            end_r = t;
            t = start_c;
            start_c = end_c;
            end_c = t;
        }
        for (int r = start_r; r <= end_r && r < (int)rows.len; ++r) {
            const PdfTextIndices *row = &rows.items[r].glyphs;
            const int from = (r == start_r) ? start_c : 0;
            const int to = (r == end_r) ? end_c : (int)row->len - 1;
            for (int c = from; c <= to && c < (int)row->len; ++c)
                if (c >= 0) array_push(out, row->items[c]);
        }
    }
    free(row_of);
    free(col_of);
    pdf_glyph_row_list_free(&rows);
}

void pdf_text_selection_rects(const PdfTextBox *glyphs, size_t n, double ax, double ay, double bx, double by,
                              int rotate, PdfTextRectList *out) {
    out->len = 0;
    PdfTextIndices range = {NULL, 0, 0};
    pdf_text_selection_range(glyphs, n, ax, ay, bx, by, rotate, &range);
    if (range.len == 0) {
        free(range.items);
        return;
    }
    const size_t lo = (size_t)range.items[0], hi = (size_t)array_last(&range);
    free(range.items);

    // Group the selected run into per-line rects, splitting on the same
    // vertical-center jump the search text (build_page_text) uses.
    PdfTextRect cur = {0, 0, 0, 0};
    bool have = false;
    double prev_center = 0, prev_height = 0;
    for (size_t i = lo; i <= hi; ++i) {
        const PdfTextBox *g = &glyphs[i];
        double height = dmax(g->top - g->bottom, 1e-6);
        double center = (g->top + g->bottom) / 2.0;
        bool new_line = have && fabs(center - prev_center) > 0.5 * dmax(height, prev_height);
        if (!have || new_line) {
            if (have) array_push(out, cur);
            cur = (PdfTextRect){g->left, g->top, g->right, g->bottom};
            have = true;
        } else {
            cur.left = dmin(cur.left, g->left);
            cur.right = dmax(cur.right, g->right);
            cur.top = dmax(cur.top, g->top);
            cur.bottom = dmin(cur.bottom, g->bottom);
        }
        prev_center = center;
        prev_height = height;
    }
    if (have) array_push(out, cur);
}

void pdf_text_match_rects_for_page(const PdfDocument *doc, int page_index, float px_per_pt, const PdfTextHit *matches,
                                   size_t nmatches, PdfTextHighlightList *out) {
    out->len = 0;
    const PdfPage *page = pdf_document_page(doc, page_index);
    if (!page) return;
    const PdfMat m = pdf_page_to_device_matrix(page->effective_box[0], page->effective_box[1], page->effective_box[2],
                                               page->effective_box[3], page->rotate, (double)px_per_pt);
    for (size_t mi = 0; mi < nmatches; ++mi) {
        if (matches[mi].page != page_index) continue;
        for (size_t k = 0; k < matches[mi].rects_pt.len; k++) {
            const PdfTextRect *r = &matches[mi].rects_pt.items[k];
            double x0, y0, x1, y1;
            pdf_mat_transform(&m, r->left, r->top, &x0, &y0);
            pdf_mat_transform(&m, r->right, r->bottom, &x1, &y1);
            PdfTextHighlight hr;
            hr.match_index = (int)mi;
            hr.x0 = (float)dmin(x0, x1);
            hr.x1 = (float)dmax(x0, x1);
            hr.y0 = (float)dmin(y0, y1);
            hr.y1 = (float)dmax(y0, y1);
            array_push(out, hr);
        }
    }
}
