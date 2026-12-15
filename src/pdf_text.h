#ifndef MEP_PDF_TEXT_H
#define MEP_PDF_TEXT_H

// mep's own in-house document-wide text search -- see
// PDFIUM_REMOVAL_PLAN.md Phase 11. Builds on pdf_content.h's
// pdf_extract_content_stream_text (Phase 11's other half, living alongside the
// content-stream interpreter since it reuses that exact same class) to
// turn a page's glyph-by-glyph Unicode text into a searchable per-page
// string, then reproduces pdf_doc.h's PdfDoc::Search/MatchRectsForPage
// contract exactly -- same struct field names/order in
// PdfTextRectPt/PdfTextMatch/PdfHighlightRect (just namespaced here to
// avoid colliding with pdf_doc.h's own globals while both exist side by
// side pre-Phase-13) -- so Phase 13's eventual swap-in is a mechanical
// rename, not a rewrite.
//
// Scoping decision -- word/line-break reconstruction: a PDF content
// stream carries no explicit word- or line-break markers (a "new line"
// is just the next Tj/TJ run positioned lower on the page via its own
// Td/TD/Tm, and inter-word spacing is often just a wider glyph-position
// gap, not always a literal space character). This module infers both
// from glyph geometry alone: consecutive glyphs whose vertical centers
// differ by more than half either one's height start a new line (also
// where PdfTextMatch's own rects split -- matching FPDFText_CountRects'
// "merges same-line character boxes" behavior, which by construction
// never merges across a line); consecutive same-line glyphs separated by
// a horizontal gap wider than a quarter of either one's height get a
// synthetic space inserted so a multi-word query can still find them.
// Approximate by nature (a real space character already existing at that
// same spot naturally reproduces the same behavior via the geometry
// check, so this rarely double-inserts); verified against pdftotext's
// own extraction across every Phase 1 fixture, not expected to be
// byte-exact.

#include <stdbool.h>
#include <stddef.h>

#include "base/defaults.h"
#include "base/str.h"
#include "pdf_document.h"
#include "pdf_xref.h"

#ifdef __cplusplus
// PdfTextHit is shared with C++ as one struct (C_MIGRATION_PLAN.md,
// pattern 2): C++ sees its fields as mep_cxx:: field wrappers and the
// struct as pdftext::PdfTextMatch (and the global PdfTextMatch), with
// value semantics over pdf_text_hit_init/copy/free.
#include "base/cxx_fields.h"
#define MEP_PDF_TEXT_FIELD(cxx, c) cxx
#else
#define MEP_PDF_TEXT_FIELD(cxx, c) c
#endif

#ifdef __cplusplus
extern "C" {
#endif

// One text-search match's highlight rect, in PDF-point space -- see
// pdf_doc.h's own PdfTextRectPt doc comment for the exact convention
// (page-native units, scale-/rotation-independent; top/bottom use PDF's
// own y-up sense, so top >= bottom). (Also pdftext::PdfTextRectPt.)
typedef struct PdfTextRect {
    double left MEP_DEFAULT(0), top MEP_DEFAULT(0), right MEP_DEFAULT(0), bottom MEP_DEFAULT(0);
} PdfTextRect;

typedef struct PdfTextRectList {
    PdfTextRect *items;
    size_t len, cap;
} PdfTextRectList;

typedef struct PdfTextHit {
    int page;
    MEP_PDF_TEXT_FIELD(mep_cxx::ListField<PdfTextRect>, PdfTextRectList) rects_pt;
    // A snippet of the page's text around the match, for a result list,
    // and the match's byte range in it ([context_hl_start, context_hl_end)).
    MEP_PDF_TEXT_FIELD(mep_cxx::StrField, Str) context;
    int context_hl_start, context_hl_end;
#ifdef __cplusplus
    PdfTextHit();
    PdfTextHit(const PdfTextHit &o);
    PdfTextHit(PdfTextHit &&o) noexcept;
    PdfTextHit &operator=(const PdfTextHit &o);
    PdfTextHit &operator=(PdfTextHit &&o) noexcept;
    ~PdfTextHit();
#endif
} PdfTextHit;

typedef struct PdfTextHitList {
    PdfTextHit *items;
    size_t len, cap;
} PdfTextHitList;

void pdf_text_hit_init(PdfTextHit *hit);
void pdf_text_hit_free(PdfTextHit *hit);
/** @brief A deep copy of `src` into `dst` (initialised here). */
void pdf_text_hit_copy(PdfTextHit *dst, const PdfTextHit *src);
void pdf_text_hit_list_free(PdfTextHitList *list);
/** @brief Replaces `*dst` (initialised) with a deep copy of `src`. */
void pdf_text_hit_list_assign(PdfTextHitList *dst, const PdfTextHitList *src);

// (Also pdftext::PdfHighlightRect.)
typedef struct PdfTextHighlight {
    int match_index MEP_DEFAULT(0);
    float x0 MEP_DEFAULT(0), y0 MEP_DEFAULT(0), x1 MEP_DEFAULT(0), y1 MEP_DEFAULT(0);
} PdfTextHighlight;

typedef struct PdfTextHighlightList {
    PdfTextHighlight *items;
    size_t len, cap;
} PdfTextHighlightList;

// Plain concatenated text for one page, in reading order -- exposed
// mainly for verification (diffing against `pdftotext`'s own extraction
// of the same fixture); search builds and discards the same text
// internally per page, it doesn't call this. `*out` is replaced.
void pdf_text_extract_page_text(const unsigned char *doc_data, size_t doc_len, const PdfXref *table,
                                const PdfPage *page, Str *out);

// Case-insensitive (ASCII-fold) substring search across every page of
// `doc`, in page order, non-overlapping matches per page (matches
// PDFium's own FPDFText_FindNext convention of advancing past each
// found match). `doc_data`/`doc_len` must be the same buffer `doc` was
// loaded from. Matches are appended to `*out`.
void pdf_text_search_doc(const unsigned char *doc_data, size_t doc_len, const PdfDocument *doc, StrView query,
                         PdfTextHitList *out);

// Every page's searchable text, extracted once so a search per keystroke
// does not re-run each page's content stream (pdf_text_build_search_index,
// then pdf_text_search below -- the same matches as the one above).
typedef struct PdfSearchBox {
    float left, top, right, bottom;
} PdfSearchBox;

typedef struct PdfSearchPage {
    Str text, lower;  // `lower`: ASCII-folded, for matching
    // Per byte of `text`: its glyph, or -1 for a synthetic separator.
    struct {
        int *items;
        size_t len, cap;
    } char_glyph;
    // Per glyph: starts a new line.
    struct {
        bool *items;
        size_t len, cap;
    } glyph_new_line;
    // Per glyph, PDF points.
    struct {
        PdfSearchBox *items;
        size_t len, cap;
    } glyph_boxes;
} PdfSearchPage;

// Zero-initialize; release with pdf_search_index_free.
typedef struct PdfSearchIndex {
    struct {
        PdfSearchPage *items;
        size_t len, cap;
    } pages;
} PdfSearchIndex;

void pdf_search_index_free(PdfSearchIndex *index);
// `*index` is replaced.
void pdf_text_build_search_index(const unsigned char *doc_data, size_t doc_len, const PdfDocument *doc,
                                 PdfSearchIndex *index);
// `context_limit`: how many of the first matches get a `context` snippet
// (a result list shows a bounded number; building one per match of a
// one-letter query in a long document is not free). Appended to `*out`.
void pdf_text_search(const PdfSearchIndex *index, StrView query, size_t context_limit, PdfTextHitList *out);

// Converts every rect (across all of `matches`) belonging to page_index
// into device pixels at px_per_pt, via the same pdf_page_to_device_matrix
// a page render itself would use -- mirrors PdfDoc::MatchRectsForPage.
// `*out` is replaced (its storage reused).
void pdf_text_match_rects_for_page(const PdfDocument *doc, int page_index, float px_per_pt, const PdfTextHit *matches,
                                   size_t nmatches, PdfTextHighlightList *out);

// One extracted glyph's bounding box in PDF-point space (y-up, top >=
// bottom), in reading order -- the geometry the viewer point-hit-tests
// for click-drag text selection. Same convention as PdfTextRect.
//
// `text` is what the glyph reads as (more than one character for a
// ligature, whose /ToUnicode is e.g. "fi"), and `actual_text` is the
// /ActualText of the marked-content sequence it was shown in, which
// overrides it when present (spec 14.9.4). Both are what lets a
// selection be copied and quoted rather than only drawn around -- see
// pdf_text_join_glyphs.
typedef struct PdfTextBox {
    double left, top, right, bottom;
    Str text;
    Str actual_text;
    // Whether this glyph is page furniture rather than content: inside
    // an /Artifact marked-content sequence (spec 14.8.2.2), which is how
    // a tagged PDF labels its own running heads, folios and rules.
    //
    // PdfTextGlyph has carried this all along; it stopped here, so the
    // selection and AI paths were structure-blind while the
    // accessibility path (a11y_pdf) already filtered on it. A reader
    // dragging over two paragraphs has no use for the running head that
    // happens to sit between them in the file.
    bool artifact;
} PdfTextBox;

typedef struct PdfTextBoxList {
    PdfTextBox *items;
    size_t len, cap;
} PdfTextBoxList;

void pdf_text_box_list_free(PdfTextBoxList *list);

// Every glyph box on `page`, in reading order (point space) -- the raw
// material for text selection. `doc_data`/`doc_len` must be the buffer
// `table` was loaded from. `*out` is replaced.
void pdf_text_page_glyph_boxes(const unsigned char *doc_data, size_t doc_len, const PdfXref *table,
                               const PdfPage *page, PdfTextBoxList *out);

// A ligature glyph (U+FB00..FB04: ff fi fl ffi ffl) rewritten as the
// letters it stands for -- what the word actually is, which is what a
// reader copying a passage out wants rather than the typographic form.
// `*out` is replaced.
void pdf_text_expand_ligatures(StrView s, Str *out);

// Whether `s` ends in a letter followed by a hyphen, i.e. a word broken
// over a line end and not a real hyphenated compound.
bool pdf_text_ends_with_letter_hyphen(StrView s);

// The glyphs at `indices` (positions in `glyphs`, in the order given)
// as readable text: a space where the next glyph starts a new word or a
// new line, a newline between lines, a word hyphenated over a line end
// put back together, ligatures expanded, and an /ActualText sequence
// read as its own text once rather than per glyph.
//
// Uses the same geometry rules as the rest of this header -- a new line
// when vertical centres differ by more than half a glyph height, a word
// gap at more than a quarter of one -- so what is copied matches what
// search and selection already agree a line and a word are.
// `*out` is replaced.
void pdf_text_join_glyphs(const PdfTextBox *glyphs, size_t n, const int *indices, size_t nidx, Str *out);

// One visual row as one line of text: word gaps from the horizontal
// geometry, and no line breaks at all, because a row is one line of
// type however many baselines its glyphs sit on.
//
// This is the piece pdf_text_join_glyphs cannot get right on its own.
// Handed a bare run of indices, it has to infer line breaks from
// vertical steps, and inside a formula every step between baselines
// looks like one -- which extracted a real thesis page's limit as
// "\u2206 / li / t / m / \u21920" instead of "lim \u2206t\u21920". A
// caller that knows where the rows are should not pay for that guess.
// `rotate`: the page's /Rotate (0 for an upright page). `*out` is replaced.
void pdf_text_join_row(const PdfTextBox *glyphs, size_t n, const int *indices, size_t nidx, int rotate, Str *out);

typedef struct PdfTextIndices {
    int *items;
    size_t len, cap;
} PdfTextIndices;

// Whole visual rows as readable text: each row joined by
// pdf_text_join_row, exactly one newline between rows, and a word broken
// over a row end put back together. What PageText and a multi-row
// selection want. `*out` is replaced.
void pdf_text_join_rows(const PdfTextBox *glyphs, size_t n, const PdfTextIndices *rows, size_t nrows, int rotate,
                        Str *out);

// One visual line of a page's glyphs -- what a keyboard caret steps
// between, as opposed to the raw reading order pdf_text_page_glyph_boxes
// returns.
//
// The two differ more than you would hope. A content stream's order is
// whatever the producer emitted, which for a typeset book is routinely
// body text, then the running header, then the figure caption, then the
// footnotes (451 of the 485 pages of the Causality.pdf fixture jump
// back up the page at least once); and a line's own glyphs arrive
// interleaved with their subscripts, superscripts and big operators,
// which sit on their own baselines. A caret walking that order visits a
// displayed equation's summation signs, their indices and the main
// baseline in turn, bouncing up and down by a few points at a time, and
// then teleports to the top of the page.
//
// So: glyphs are grouped onto the baseline they belong to, smaller
// satellites (sub/superscripts, the arms of a fraction) are folded into
// the nearest baseline they could be attached to, and the rows come
// back top to bottom with each row left to right.
typedef struct PdfGlyphRow {
    PdfTextIndices glyphs;  // indices into the glyph boxes, left to right
    double top, bottom;
    // A dedicated equation line -- a row that is set apart from the text
    // block and whose glyphs sit on several baselines, i.e. the ones
    // whose internal structure is what makes caret motion erratic in the
    // first place. Running text with an inline subscript is NOT this: one
    // dominant baseline with a stray glyph off it stays ordinary text.
    //
    // Purely informational: these rows are navigable and selectable like
    // any other. The caret used to skip them, which made a displayed
    // equation impossible to select or yank at all; a row's glyphs are
    // now ordered so that walking one is monotonic (see the ordering
    // note above), so there is nothing to skip. The flag remains for a
    // caller that wants to treat an equation differently.
    bool display_math;
} PdfGlyphRow;

typedef struct PdfGlyphRowList {
    PdfGlyphRow *items;
    size_t len, cap;
} PdfGlyphRowList;

void pdf_glyph_row_list_free(PdfGlyphRowList *list);

// Groups a page's glyph boxes into visual lines. See PdfGlyphRow. Every
// glyph index appears in exactly one row, so a caller that ignores
// `display_math` loses nothing.
// `rotate` is the page's own /Rotate (0/90/180/270, already normalized
// by pdf_document.h). It matters because glyph boxes are in the page's
// unrotated point space -- which they must stay in, since annotation
// quads round-trip through it -- so on a landscape page the axis text
// advances along is the one this grouper would otherwise take for the
// line-advance axis, and the page comes back one character per line.
// `*rows` is replaced.
void pdf_text_page_rows(const PdfTextBox *glyphs, size_t n, int rotate, PdfGlyphRowList *rows);

// The glyph indices a click-drag between two point-space positions
// covers: everything between the glyph nearest the anchor and the one
// nearest the head, in VISUAL order -- the same order the keyboard
// caret moves in, so a drag and a keyboard selection cannot disagree
// about what is selected. (This used to be the contiguous run in
// content-stream order, which on a page that emits its running header
// after the body put the header inside a selection of two body
// paragraphs.) What pdf_text_selection_rects draws around, and what
// pdf_text_join_glyphs turns into copyable text -- shared so the two can
// never disagree about what is selected. `*out` is replaced.
void pdf_text_selection_range(const PdfTextBox *glyphs, size_t n, double ax, double ay, double bx, double by,
                              int rotate, PdfTextIndices *out);

// Given a page's glyph boxes (reading order) and two point-space points
// (a selection's anchor and head, in either order), returns the selection
// as per-line rects (point space): the union of each run of same-line
// glyphs between the glyph nearest the anchor and the glyph nearest the
// head. Uses the same vertical-center line-break heuristic as search.
// Empty if there are no glyphs. `*out` is replaced.
void pdf_text_selection_rects(const PdfTextBox *glyphs, size_t n, double ax, double ay, double bx, double by,
                              int rotate, PdfTextRectList *out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace pdftext {

using PdfTextRectPt = PdfTextRect;
using PdfHighlightRect = PdfTextHighlight;

using PdfTextMatch = PdfTextHit;

struct GlyphBox {
    double left = 0, top = 0, right = 0, bottom = 0;
    std::string text;
    std::string actual_text;
    bool artifact = false;
};

struct GlyphRow {
    std::vector<int> glyphs;
    double top = 0, bottom = 0;
    bool display_math = false;
};

namespace shim_detail {

inline std::vector<PdfTextMatch> TakeHits(PdfTextHitList &l) {
    std::vector<PdfTextMatch> out;
    out.reserve(l.len);
    for (size_t i = 0; i < l.len; ++i) out.push_back(std::move(l.items[i]));
    pdf_text_hit_list_free(&l);
    return out;
}

/** @brief A C copy of a vector of glyph boxes, freed with the holder. */
class CBoxes {
public:
    explicit CBoxes(const std::vector<GlyphBox> &v) {
        l_.items = static_cast<PdfTextBox *>(std::calloc(v.empty() ? 1 : v.size(), sizeof(PdfTextBox)));
        if (!l_.items) std::abort();
        for (const GlyphBox &g : v) {
            PdfTextBox &b = l_.items[l_.len++];
            b.left = g.left;
            b.top = g.top;
            b.right = g.right;
            b.bottom = g.bottom;
            str_set(&b.text, mepc::sv(g.text));
            str_set(&b.actual_text, mepc::sv(g.actual_text));
            b.artifact = g.artifact;
        }
        l_.cap = l_.len;
    }
    ~CBoxes() { pdf_text_box_list_free(&l_); }
    CBoxes(const CBoxes &) = delete;
    CBoxes &operator=(const CBoxes &) = delete;
    const PdfTextBox *data() const { return l_.items; }
    size_t size() const { return l_.len; }

private:
    PdfTextBoxList l_ = {nullptr, 0, 0};
};

}  // namespace shim_detail

inline std::string ExtractPageText(const unsigned char *doc_data, size_t doc_len, const pdfxref::XrefTable &table,
                                   const pdfdoc::Page &page) {
    pdfdoc::CPage p(page);
    Str s = STR_INIT;
    pdf_text_extract_page_text(doc_data, doc_len, table.c(), p.get(), &s);
    return mepc::take_std(s);
}

inline std::vector<PdfTextMatch> Search(const unsigned char *doc_data, size_t doc_len, const pdfdoc::PdfDocument &doc,
                                        const std::string &query) {
    PdfTextHitList l = {nullptr, 0, 0};
    pdf_text_search_doc(doc_data, doc_len, doc.c(), mepc::sv(query), &l);
    return shim_detail::TakeHits(l);
}

// Owns a C PdfSearchIndex (on the heap, so moving one keeps `pages` valid).
class SearchIndex {
public:
    SearchIndex() : c_(new PdfSearchIndex()), pages{c_.get()} {}
    ~SearchIndex() {
        if (c_) pdf_search_index_free(c_.get());
    }
    SearchIndex(SearchIndex &&o) noexcept : c_(std::move(o.c_)), pages{c_.get()} {}
    SearchIndex &operator=(SearchIndex &&o) noexcept {
        if (this != &o) {
            if (c_) pdf_search_index_free(c_.get());
            c_ = std::move(o.c_);
            pages.c = c_.get();
        }
        return *this;
    }
    SearchIndex(const SearchIndex &) = delete;
    SearchIndex &operator=(const SearchIndex &) = delete;
    PdfSearchIndex *c() { return c_.get(); }
    const PdfSearchIndex *c() const { return c_.get(); }

private:
    std::unique_ptr<PdfSearchIndex> c_;

public:
    // What callers asked of the old std::vector<SearchPage>.
    struct Pages {
        const PdfSearchIndex *c;
        size_t size() const { return c ? c->pages.len : 0; }
        bool empty() const { return size() == 0; }
    } pages;
};

inline SearchIndex BuildSearchIndex(const unsigned char *doc_data, size_t doc_len, const pdfdoc::PdfDocument &doc) {
    SearchIndex index;
    pdf_text_build_search_index(doc_data, doc_len, doc.c(), index.c());
    return index;
}

inline std::vector<PdfTextMatch> Search(const SearchIndex &index, const std::string &query, size_t context_limit = 0) {
    PdfTextHitList l = {nullptr, 0, 0};
    pdf_text_search(index.c(), mepc::sv(query), context_limit, &l);
    return shim_detail::TakeHits(l);
}

inline std::vector<PdfHighlightRect> MatchRectsForPage(const pdfdoc::PdfDocument &doc, int page_index, float px_per_pt,
                                                       const std::vector<PdfTextMatch> &matches) {
    PdfTextHighlightList l = {nullptr, 0, 0};
    pdf_text_match_rects_for_page(doc.c(), page_index, px_per_pt, matches.data(), matches.size(), &l);
    std::vector<PdfHighlightRect> out(l.items, l.items + l.len);
    std::free(l.items);
    return out;
}

inline std::vector<GlyphBox> PageGlyphBoxes(const unsigned char *doc_data, size_t doc_len,
                                            const pdfxref::XrefTable &table, const pdfdoc::Page &page) {
    pdfdoc::CPage p(page);
    PdfTextBoxList l = {nullptr, 0, 0};
    pdf_text_page_glyph_boxes(doc_data, doc_len, table.c(), p.get(), &l);
    std::vector<GlyphBox> out;
    out.reserve(l.len);
    for (size_t i = 0; i < l.len; ++i) {
        const PdfTextBox &b = l.items[i];
        out.push_back(GlyphBox{b.left, b.top, b.right, b.bottom, mepc::to_std(b.text), mepc::to_std(b.actual_text),
                               b.artifact});
    }
    pdf_text_box_list_free(&l);
    return out;
}

inline std::string ExpandLigatures(const std::string &s) {
    Str out = STR_INIT;
    pdf_text_expand_ligatures(mepc::sv(s), &out);
    return mepc::take_std(out);
}

inline bool EndsWithLetterHyphen(const std::string &s) { return pdf_text_ends_with_letter_hyphen(mepc::sv(s)); }

inline std::string JoinGlyphText(const std::vector<GlyphBox> &glyphs, const std::vector<int> &indices) {
    shim_detail::CBoxes c(glyphs);
    Str out = STR_INIT;
    pdf_text_join_glyphs(c.data(), c.size(), indices.data(), indices.size(), &out);
    return mepc::take_std(out);
}

inline std::string JoinGlyphRowText(const std::vector<GlyphBox> &glyphs, const std::vector<int> &indices,
                                    int rotate = 0) {
    shim_detail::CBoxes c(glyphs);
    Str out = STR_INIT;
    pdf_text_join_row(c.data(), c.size(), indices.data(), indices.size(), rotate, &out);
    return mepc::take_std(out);
}

inline std::string JoinGlyphRows(const std::vector<GlyphBox> &glyphs, const std::vector<std::vector<int>> &rows,
                                 int rotate = 0) {
    shim_detail::CBoxes c(glyphs);
    std::vector<PdfTextIndices> views(rows.size());
    for (size_t i = 0; i < rows.size(); ++i) {
        views[i].items = const_cast<int *>(rows[i].data());
        views[i].len = rows[i].size();
    }
    Str out = STR_INIT;
    pdf_text_join_rows(c.data(), c.size(), views.data(), views.size(), rotate, &out);
    return mepc::take_std(out);
}

inline std::vector<GlyphRow> PageGlyphRows(const std::vector<GlyphBox> &glyphs, int rotate = 0) {
    shim_detail::CBoxes c(glyphs);
    PdfGlyphRowList l = {nullptr, 0, 0};
    pdf_text_page_rows(c.data(), c.size(), rotate, &l);
    std::vector<GlyphRow> out;
    out.reserve(l.len);
    for (size_t i = 0; i < l.len; ++i) {
        const PdfGlyphRow &r = l.items[i];
        GlyphRow row;
        row.glyphs.assign(r.glyphs.items, r.glyphs.items + r.glyphs.len);
        row.top = r.top;
        row.bottom = r.bottom;
        row.display_math = r.display_math;
        out.push_back(std::move(row));
    }
    pdf_glyph_row_list_free(&l);
    return out;
}

inline std::vector<int> SelectionGlyphRange(const std::vector<GlyphBox> &glyphs, double ax, double ay, double bx,
                                            double by, int rotate = 0) {
    shim_detail::CBoxes c(glyphs);
    PdfTextIndices l = {nullptr, 0, 0};
    pdf_text_selection_range(c.data(), c.size(), ax, ay, bx, by, rotate, &l);
    std::vector<int> out(l.items, l.items + l.len);
    std::free(l.items);
    return out;
}

inline std::vector<PdfTextRectPt> SelectionRects(const std::vector<GlyphBox> &glyphs, double ax, double ay, double bx,
                                                 double by, int rotate = 0) {
    shim_detail::CBoxes c(glyphs);
    PdfTextRectList l = {nullptr, 0, 0};
    pdf_text_selection_rects(c.data(), c.size(), ax, ay, bx, by, rotate, &l);
    std::vector<PdfTextRectPt> out(l.items, l.items + l.len);
    std::free(l.items);
    return out;
}

}  // namespace pdftext

// PdfTextHit's C++ value semantics (pattern 2), over its C init/copy/free.
inline PdfTextHit::PdfTextHit() { pdf_text_hit_init(this); }
inline PdfTextHit::PdfTextHit(const PdfTextHit &o) { pdf_text_hit_copy(this, &o); }
inline PdfTextHit::PdfTextHit(PdfTextHit &&o) noexcept {
    std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof o);
    pdf_text_hit_init(&o);
}
inline PdfTextHit &PdfTextHit::operator=(const PdfTextHit &o) {
    if (this != &o) {
        pdf_text_hit_free(this);
        pdf_text_hit_copy(this, &o);
    }
    return *this;
}
inline PdfTextHit &PdfTextHit::operator=(PdfTextHit &&o) noexcept {
    if (this != &o) {
        pdf_text_hit_free(this);
        std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof o);
        pdf_text_hit_init(&o);
    }
    return *this;
}
inline PdfTextHit::~PdfTextHit() { pdf_text_hit_free(this); }
static_assert(sizeof(mep_cxx::ListField<PdfTextRect>) == sizeof(PdfTextRectList), "ListField must match PdfTextRectList");
#endif

#endif  // MEP_PDF_TEXT_H
