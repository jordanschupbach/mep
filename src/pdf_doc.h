#ifndef MEP_PDF_DOC_H
#define MEP_PDF_DOC_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

#include "a11y_doc.h"
#include "base/defaults.h"
#include "base/str.h"
#include "pdf_annots.h"
#include "pdf_content.h"
#include "pdf_links.h"
#include "pdf_outline.h"
#include "pdf_text.h"
#include "pdf_writer.h"

// Deliberately raylib-free (same reasoning as image_doc.h): rendering is
// pure CPU-side work (a rendered page's RGBA8 buffer, produced by mep's
// own pdf_content.h content-stream interpreter), so this is usable/
// testable without a GL context. main.cpp is the only place that turns a
// rendered page's RGBA8 buffer into a raylib Texture2D.
//
// Backed by mep's own in-house PDF parser/interpreter/rasterizer
// (pdf_object.h/pdf_xref.h/pdf_crypt.h/pdf_filters.h/pdf_document.h/
// pdf_content.h/pdf_font.h/pdf_encodings.h/pdf_text.h, plus gfx::tt/
// gfx::cff for glyph outlines) rather than a third-party library. This
// was originally backed by PDFium (vendored as a prebuilt shared
// library, not source), substituted in to get a fully working viewer
// (including text) immediately after an even earlier hand-rolled
// implementation covered vector graphics but not text -- see
// PDFIUM_REMOVAL_PLAN.md for that full history and the 14-phase
// from-scratch replacement that made this swap possible. Kept behind
// this exact same interface deliberately, so swapping backends again
// later would again only touch this one file.

#include "base/thread.h"

#ifdef __cplusplus
// PdfAnnotOverlay and PdfDescribedRegion are shared with C++ as one struct
// each (C_MIGRATION_PLAN.md, pattern 2): C++ sees their fields as mep_cxx::
// field wrappers and the structs as PdfAnnotDraw and PdfDescribedBox, with
// value semantics over their C init/copy/free.
#include "base/cxx_fields.h"
#define MEP_PDF_DOC_FIELD(cxx, c) cxx
#else
#define MEP_PDF_DOC_FIELD(cxx, c) c
#endif

#ifdef __cplusplus
extern "C" {
#endif

// One text-search match, in PDF-point space (page-native units, scale- and
// rotation-independent) -- a match can cover more than one rect when it
// wraps a line (pdf_text.h's own search merges same-line character boxes
// for us, mirroring the original PDFium-backed contract's own
// FPDFText_CountRects behavior exactly -- see that header's own doc
// comment). Converting to device pixels for a given render scale is a
// separate step (pdf_file_match_rects_for_page) so a search doesn't need
// re-running just because the user zoomed. The match itself is
// pdf_text.h's PdfTextHit (PdfTextMatch in C++).
typedef PdfTextRect PdfTextRectPt;

// A search match's highlight rect already converted to device pixels at a
// specific px_per_pt (same convention as rendering) for one page --
// match_index indexes back into whatever matches were passed to
// pdf_file_match_rects_for_page, so the caller can tell "this is the
// currently-selected match" apart from "just another match" for coloring.
typedef PdfTextHighlight PdfHighlightRect;

// A markup annotation (highlight or sticky note) converted to device
// pixels for a given render scale, ready for the viewer to draw over a
// rasterized page -- the drawable counterpart of the point-space
// PdfMarkupAnnot the reader/writer use. Same point-space->device split
// as PdfHighlightRect: pdf_file_annot_draw_for_page does the conversion
// so main.cpp's draw code never touches the PDF stack.
typedef struct PdfAnnotRect {
    float x0 MEP_DEFAULT(0), y0 MEP_DEFAULT(0), x1 MEP_DEFAULT(0), y1 MEP_DEFAULT(0);
} PdfAnnotRect;

typedef struct PdfAnnotRectList {
    PdfAnnotRect *items;
    size_t len, cap;
} PdfAnnotRectList;

// One glyph's bounding box in PDF-point space (y-up, top >= bottom), for
// keyboard-caret navigation / visual selection.
typedef struct PdfGlyphBox {
    double left MEP_DEFAULT(0), top MEP_DEFAULT(0), right MEP_DEFAULT(0), bottom MEP_DEFAULT(0);
} PdfGlyphBox;

typedef struct PdfGlyphBoxList {
    PdfGlyphBox *items;
    size_t len, cap;
} PdfGlyphBoxList;

typedef struct PdfQuadList {
    PdfQuad *items;
    size_t len, cap;
} PdfQuadList;

#ifdef __cplusplus
#define MEP_PDF_DOC_VALUE_MEMBERS(T) \
    T();                             \
    T(const T &o);                   \
    T(T &&o) noexcept;               \
    T &operator=(const T &o);        \
    T &operator=(T &&o) noexcept;    \
    ~T();
#endif

// (PdfAnnotDraw in C++.)
typedef struct PdfAnnotOverlay {
    int kind;                        // 0 = highlight, 1 = note
    MEP_PDF_DOC_FIELD(mep_cxx::ListField<PdfAnnotRect>, PdfAnnotRectList) rects;  // highlight: one device-px rect per quad; note: one icon rect
    float bx0, by0, bx1, by1;        // overall device-px bbox (the click/hover hit region)
    float r, g, b, a;                // colour + opacity
    MEP_PDF_DOC_FIELD(mep_cxx::StrField, Str) contents;  // note body / highlight comment (UTF-8)
    bool from_file;                  // false for a not-yet-saved annotation created this session
    int pending_index;               // index into the `pending` list passed to pdf_file_annot_draw_for_page (from_file==false), else -1
    int src_obj, src_gen;            // originating file object (from_file==true), for edit/delete; 0 for session annots
    int page;                        // 0-based page this annotation is on (for edit/delete routing)
#ifdef __cplusplus
    MEP_PDF_DOC_VALUE_MEMBERS(PdfAnnotOverlay)
#endif
} PdfAnnotOverlay;

typedef struct PdfAnnotOverlayList {
    PdfAnnotOverlay *items;
    size_t len, cap;
} PdfAnnotOverlayList;

/** @brief The defaults: a yellow 0.4-alpha highlight from the file, pending_index -1. */
void pdf_annot_overlay_init(PdfAnnotOverlay *o);
void pdf_annot_overlay_free(PdfAnnotOverlay *o);
/** @brief A deep copy of `src` into `dst` (initialised here). */
void pdf_annot_overlay_copy(PdfAnnotOverlay *dst, const PdfAnnotOverlay *src);
void pdf_annot_overlay_list_free(PdfAnnotOverlayList *list);

// Something on a page that a tagged PDF describes in words -- a figure and
// its alternative text, a formula and how it is read, a table and what it
// shows -- with its place on the page in device pixels for a given render
// scale: what the viewer shows when the pointer rests on it.
// (PdfDescribedBox in C++.)
typedef struct PdfDescribedRegion {
    float x0, y0, x1, y1;
    MEP_PDF_DOC_FIELD(mep_cxx::StrField, Str) kind;  // "Figure", "Formula", "Table"
    MEP_PDF_DOC_FIELD(mep_cxx::StrField, Str) text;  // its /Alt (a table's /Summary); never empty
#ifdef __cplusplus
    MEP_PDF_DOC_VALUE_MEMBERS(PdfDescribedRegion)
#endif
} PdfDescribedRegion;

typedef struct PdfDescribedRegionList {
    PdfDescribedRegion *items;
    size_t len, cap;
} PdfDescribedRegionList;

void pdf_described_region_init(PdfDescribedRegion *r);
void pdf_described_region_free(PdfDescribedRegion *r);
/** @brief A deep copy of `src` into `dst` (initialised here). */
void pdf_described_region_copy(PdfDescribedRegion *dst, const PdfDescribedRegion *src);
void pdf_described_region_list_free(PdfDescribedRegionList *list);

// A loaded PDF (PdfDoc in C++). Every list-returning function below
// appends to `*out`; a Str result is replaced.
typedef struct PdfFile PdfFile;

PdfFile *pdf_file_new(void);
void pdf_file_free(PdfFile *f);

// Parses the PDF's cross-reference table/trailer and flattens its page
// tree. Copies `bytes` internally (unlike ImageDoc, which decodes once
// and discards the source -- this keeps parsing lazily from the raw
// file on every render, so the caller's buffer isn't assumed to outlive
// this call). Returns false (and sets the error) if the file has no
// readable xref/trailer/page tree, keeping whatever was loaded before.
bool pdf_file_load_from_memory(PdfFile *f, const unsigned char *bytes, size_t len);

// The error message from the most recent failed load (or annotation
// save), "" if there was none.
StrView pdf_file_error(const PdfFile *f);

int pdf_file_page_count(const PdfFile *f);
double pdf_file_page_width_pt(const PdfFile *f, int page_index);  // 1pt = 1/72in; post-/Rotate
double pdf_file_page_height_pt(const PdfFile *f, int page_index);

// Rendering page_index scales PDF points to pixels by px_per_pt (e.g.
// 2.0 == 144dpi) onto an opaque white background. Tolerant of
// malformed/unsupported content -- individual bad objects/operators are
// skipped rather than failing the whole page; these only return false
// for an out-of-range page_index or a doc that failed to load.
//
// pdf_file_render_size gives the raster's size; pdf_file_render_page_into
// renders onto a white canvas of exactly that size (false otherwise),
// and pdf_file_render_page allocates one (pdf_canvas_free).
// `out_warning` (may be NULL) is set to a human-readable message when
// the page rendered with missing content (one or more /Contents streams
// couldn't be resolved/decoded, so the page is blank or partial) and
// left untouched when the page rendered its content fully -- so the
// caller can surface a diagnostic instead of a silently-blank page.
// Safe to call from a worker thread alongside the UI thread's reads.
bool pdf_file_render_size(const PdfFile *f, int page_index, float px_per_pt, int *out_w, int *out_h);
bool pdf_file_render_page_into(PdfFile *f, int page_index, float px_per_pt, PdfCanvas *canvas, Str *out_warning);
bool pdf_file_render_page(PdfFile *f, int page_index, float px_per_pt, PdfCanvas *out, Str *out_warning);

// Case-insensitive substring search (pdf_text.h's own ASCII-fold
// matching -- ordinary 'A'-'Z' lowering, applied to both query and
// extracted text -- see that header's own doc comment for why that's
// close enough to PDFium's original MATCHCASE-unset default for this
// codebase's needs) across every page, in page order. The first search
// extracts every page's text (O(document size)) and keeps it, so later
// ones -- the `/` picker searches per keystroke -- only scan it. The
// first `context_limit` matches get a context snippet. UI thread only.
void pdf_file_search(PdfFile *f, StrView query, size_t context_limit, PdfTextHitList *out);

// Converts every rect (across all of `matches`) belonging to
// page_index into device pixels at px_per_pt, in one page-load round
// trip regardless of how many matches/rects that page has -- intended
// to be called once per page-render event (a page entering the
// viewer's small rendered-page window, or a rescale), not per frame.
// `*out` is replaced.
void pdf_file_match_rects_for_page(const PdfFile *f, int page_index, float px_per_pt, const PdfTextHit *matches,
                                   size_t nmatches, PdfTextHighlightList *out);

// The document's own outline (bookmarks) tree, flattened with a
// depth field -- empty if it has no /Outlines dict at all (most
// PDFs don't; only ones from tools like LaTeX's hyperref package, or
// "Save As PDF" from Word/LibreOffice with heading styles, typically
// do). See pdf_outline.h for exactly which destination shapes
// resolve to a real page vs. leave `page` at -1.
void pdf_file_outline(const PdfFile *f, PdfOutlineList *out);

// Every /Subtype /Link annotation on page_index, converted to device
// pixels at px_per_pt (same convention as rendering/match rects) --
// empty if the page has no links or isn't loaded. See pdf_links.h for
// exactly which action shapes resolve to a real target_page/uri.
void pdf_file_page_links(const PdfFile *f, int page_index, float px_per_pt, PdfPageLinkList *out);

// Every /Highlight and /Text (sticky-note) markup annotation on
// page_index, in the page's own unrotated POINT space (unlike
// pdf_file_page_links, which returns device pixels) so the geometry
// round-trips losslessly through pdf_file_bytes_with_annot_changes.
// Empty if the page has none or the document isn't loaded. See
// pdf_annots.h for the model.
void pdf_file_page_annots(const PdfFile *f, int page_index, PdfMarkupAnnotList *out);

// Device-pixel draw data for every markup annotation on page_index at
// px_per_pt: the page's own /Highlight and /Text annotations (with an
// unsaved edit in `edits`, matched by src_obj, applied live, and those
// scheduled for deletion in `deletes` left out) plus any in `pending`
// that target this page (annotations created this session but not yet
// written to the file). `pending` entries come back with
// from_file==false and pending_index set to their position in
// `pending`, so the viewer can hit-test/select them. Empty if the page
// has no annotations or the document isn't loaded.
void pdf_file_annot_draw_for_page(const PdfFile *f, int page_index, float px_per_pt, const PdfMarkupAnnot *pending,
                                  size_t npending, const PdfMarkupAnnot *edits, size_t nedits,
                                  const PdfAnnotDelete *deletes, size_t ndeletes, PdfAnnotOverlayList *out);

// --- accessibility (a tagged PDF's structure, spec 14.7-14.8) ---

// Whether the document has a structure tree to read it by.
bool pdf_file_is_tagged(PdfFile *f);

// The document as a screen reader meets it (a11y_doc.h): its structure
// tree with each element's text and alternative text; for a PDF that
// is not tagged, just its text in page order. Reads every page's
// content the first time (O(document size)) and is kept after that.
// NULL when nothing is loaded.
const A11yDocument *pdf_file_accessibility(PdfFile *f);

// What page_index describes in words (see PdfDescribedRegion), in device
// pixels at px_per_pt. Reads the structure tree once per document and
// this page's content per call; empty for a PDF that is not tagged.
void pdf_file_described_boxes(PdfFile *f, int page_index, float px_per_pt, PdfDescribedRegionList *out);

// --- text selection (click-drag highlighting) ---
//
// The glyph-space functions extract the page's glyphs once and cache
// them (one page at a time), so repeated calls during a drag are cheap.
// UI thread only.

// Inverse of the page-to-device transform: maps a device-pixel
// position on page_index (at px_per_pt) back to that page's own point
// space. Returns false if nothing is loaded or the page is missing.
bool pdf_file_device_px_to_point(const PdfFile *f, int page_index, float px_per_pt, double dx, double dy,
                                 double *out_px, double *out_py);

// Text-selection quads (point space) for a click-drag on page_index
// between two device-pixel points at px_per_pt (anchor and head, in
// either order): the union of same-line glyph boxes between the glyphs
// nearest each end. Empty if the page has no text.
void pdf_file_selection_quads(PdfFile *f, int page_index, float px_per_pt, double dax, double day, double dbx,
                              double dby, PdfQuadList *out);

// Per-page glyph boxes in reading order, POINT space (y-up, top>=bottom)
// -- the geometry a keyboard caret navigates and a visual selection is
// built from. Empty if the page has no text or nothing is loaded.
void pdf_file_page_glyphs(PdfFile *f, int page_index, PdfGlyphBoxList *out);

// The same glyphs grouped into visual lines, top to bottom -- the
// order a keyboard caret actually moves in, as opposed to reading
// order. Indices are into pdf_file_page_glyphs' result for the same
// page; see pdf_text.h's PdfGlyphRow for how these are formed and what
// `display_math` means. `*out` is replaced; false (and `*out`
// untouched) when nothing is loaded or the page is missing.
bool pdf_file_page_text_rows(PdfFile *f, int page_index, PdfGlyphRowList *out);

// --- the text behind a selection (copying, quoting) ---

// What the glyphs at `glyph_indices` (positions in the page's glyphs/
// rows' own order) read as: words and lines reconstructed from glyph
// geometry, ligatures expanded, a word hyphenated over a line end put
// back together. See pdf_text.h's pdf_text_join_glyphs.
void pdf_file_text_for_glyphs(PdfFile *f, int page_index, const int *glyph_indices, size_t n, Str *out);

// The text a click-drag between two device-pixel points covers --
// the exact run pdf_file_selection_quads draws around, given the same
// arguments, so what is copied is what was highlighted.
void pdf_file_selection_text(PdfFile *f, int page_index, float px_per_pt, double dax, double day, double dbx,
                             double dby, Str *out);

// A whole page as readable text, same reconstruction -- the
// surrounding context for a short quoted passage.
void pdf_file_page_text(PdfFile *f, int page_index, Str *out);

// Point-space selection quads spanning glyphs [min(gi_a,gi_b) ..
// max(gi_a,gi_b)] on page_index (reusing the same line-grouping as text
// search/mouse-selection) -- for a keyboard visual selection.
void pdf_file_selection_quads_for_glyphs(PdfFile *f, int page_index, int gi_a, int gi_b, PdfQuadList *out);

// Converts point-space quads on page_index to device-pixel rects at
// px_per_pt (one rect per quad bounding box) -- for drawing a live
// selection overlay before it becomes a saved highlight.
void pdf_file_quads_to_device_rects(const PdfFile *f, int page_index, float px_per_pt, const PdfQuad *quads,
                                    size_t nquads, PdfAnnotRectList *out);

// Produces the full bytes of this PDF with `adds` appended as new
// objects (each carries its 0-based target page), `edits` (existing
// file annotations, from_file and src_obj>0) re-emitted at their own
// object number with new contents/colour, and `deletes` removed from
// their page's /Annots -- as a single appended incremental-update
// revision (spec 7.5.6); the original bytes are preserved verbatim.
// Pure: the caller writes the result to disk (and typically reloads it
// so the just-added annotations become ordinary existing ones). `*out`
// is replaced; it is empty, with the error set, on refusal (e.g. an
// encrypted document) or if nothing is loaded. `now` stamps new
// annotations with no /M of their own.
void pdf_file_bytes_with_annot_changes(PdfFile *f, const PdfMarkupAnnot *adds, size_t nadds,
                                       const PdfMarkupAnnot *edits, size_t nedits, const PdfAnnotDelete *deletes,
                                       size_t ndeletes, time_t now, Str *out);

// Case-insensitive ".pdf" extension check, mirrors IsImagePath.
bool pdf_is_pdf_path(StrView path);

// --- a document shared by reference (PdfDoc in C++) ---
//
// A loaded PdfFile with its last load error, counted so the editor's panes
// and a worker thread rendering one of its pages can each hold it: what a
// std::shared_ptr<PdfDoc> was. The count is atomic (a render worker drops
// its reference on its own thread). C++'s PdfDoc is this struct with
// methods, also usable by value (pdf_doc_init/pdf_doc_free); `a11y` is its
// cached accessibility tree, released through `a11y_free`.
typedef struct PdfDocCore {
    PdfFile *file;
    MEP_PDF_DOC_FIELD(mep_cxx::StrField, Str) error;
    AtomicInt refs;
    void *a11y;
    void (*a11y_free)(void *a11y);
} PdfDocCore;

void pdf_doc_init(PdfDocCore *doc);
void pdf_doc_free(PdfDocCore *doc);
/** @brief A new empty document holding one reference. */
PdfDocCore *pdf_doc_new(void);
/** @brief Adds a reference (any thread); returns `doc`. */
PdfDocCore *pdf_doc_ref(PdfDocCore *doc);
/** @brief Drops a reference (any thread), freeing the document with the last one. NULL is a no-op. */
void pdf_doc_unref(PdfDocCore *doc);
/** @brief pdf_file_load_from_memory, keeping the error and dropping the cached accessibility tree on success. */
bool pdf_doc_load(PdfDocCore *doc, const unsigned char *bytes, size_t len);
/** @brief pdf_file_bytes_with_annot_changes, keeping the error (*out empty on failure). */
void pdf_doc_bytes_with_annot_changes(PdfDocCore *doc, const PdfMarkupAnnot *adds, size_t nadds, const PdfMarkupAnnot *edits,
                                      size_t nedits, const PdfAnnotDelete *deletes, size_t ndeletes, time_t now, Str *out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// PdfDoc owns a PdfFile; the value types the editor keeps (matches,
// overlays, rows) stay C++ and are converted per call.
#include <cstdlib>
#include <ctime>
#include <memory>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

using PdfTextMatch = pdftext::PdfTextMatch;

// One entry of the document's own outline (bookmarks) tree -- spec
// 12.3.3, what a PDF viewer's own "bookmarks"/"table of contents" panel
// shows -- flattened out of the tree with a `depth` field rather than
// returned as a real nested structure, since the only consumer (mep's
// Structure sidebar, main.cpp's kBuiltinStructure) already expects
// exactly this "flat list + depth" shape for every other filetype it
// supports (Treesitter symbols, LaTeX sections). See pdf_outline.h for
// the full contract (which destination shapes resolve to a real `page`,
// which don't).
struct PdfOutlineItem {
    std::string title;
    int page = -1;  // 0-based target page index, or -1 if unresolvable (e.g. a named destination)
    int depth = 0;
};

// One Link annotation (spec 12.5.6.5) on a page, already converted to
// device pixels for a given render scale -- same "point-space vs.
// device-pixel-space is a separate conversion step" split as
// PdfTextMatch/PdfHighlightRect above, except a link's own /Rect is
// already in the page's coordinate space (no separate point-space form
// exists to search-then-convert like text matches do), so PageLinks
// below does both steps in one call. See pdf_links.h for exactly which
// action shapes resolve to `target_page` vs. `uri` vs. neither.
using PdfLinkAnnot = PdfPageLink;

// One visual line of a page's text, as a keyboard caret meets it:
// indices into PageGlyphs' result, left to right, with the rows
// themselves top to bottom. Not the same thing as the page's reading
// order, which is whatever the producer emitted -- see pdf_text.h's
// PdfGlyphRow for how these are formed and what `display_math` means.
struct PdfTextRow {
    std::vector<int> glyphs;
    bool display_math = false;
};
using PdfAnnotDraw = PdfAnnotOverlay;

using PdfDescribedBox = PdfDescribedRegion;

// The C struct with methods: no members of its own, so a PdfDocCore the
// editor's C code shares by reference (pdf_doc_new) is viewed as a PdfDoc
// through a pointer cast (mep_cxx::PdfDocRef below).
class PdfDoc : public PdfDocCore {
public:
    /**
     * @brief Constructs an empty, unloaded PdfDoc.
     */
    PdfDoc() { pdf_doc_init(this); }
    /**
     * @brief Releases the underlying PDF document (and any backend resources it owns), if one was loaded.
     */
    ~PdfDoc() { pdf_doc_free(this); }
    /**
     * @brief Deleted: PdfDoc owns non-copyable backend document state, so copying is disallowed.
     */
    PdfDoc(const PdfDoc &) = delete;
    /**
     * @brief Deleted: PdfDoc owns non-copyable backend document state, so copy-assignment is disallowed.
     */
    PdfDoc &operator=(const PdfDoc &) = delete;
    /**
     * @brief Move-constructs from another PdfDoc, transferring ownership of its backend state.
     */
    PdfDoc(PdfDoc &&o) noexcept {
        pdf_doc_init(this);
        Swap(o);
    }
    /**
     * @brief Move-assigns from another PdfDoc, transferring ownership of its backend state.
     */
    PdfDoc &operator=(PdfDoc &&o) noexcept {
        if (this != &o) {
            pdf_doc_free(this);
            pdf_doc_init(this);
            Swap(o);
        }
        return *this;
    }

    /**
     * @brief Parses a PDF file from an in-memory byte buffer and loads its page tree.
     * @param bytes Pointer to the raw PDF file bytes.
     * @param len Length of the buffer pointed to by bytes, in bytes.
     * @return true on success; false (with Error() set) if the file has no readable xref/trailer/page tree.
     */
    bool LoadFromMemory(const unsigned char *bytes, size_t len) { return pdf_doc_load(this, bytes, len); }

    /**
     * @brief Returns the number of pages in the loaded document.
     * @return Page count, or 0 if no document is loaded.
     */
    int PageCount() const { return pdf_file_page_count(file); }
    /**
     * @brief Returns a page's width in PDF points, after accounting for the page's /Rotate.
     * @param page_index Zero-based page index.
     * @return Width in points (1pt = 1/72in), or 0 if no document is loaded or the page can't be opened.
     */
    double PageWidthPt(int page_index) const { return pdf_file_page_width_pt(file, page_index); }
    /**
     * @brief Returns a page's height in PDF points, after accounting for the page's /Rotate.
     * @param page_index Zero-based page index.
     * @return Height in points (1pt = 1/72in), or 0 if no document is loaded or the page can't be opened.
     */
    double PageHeightPt(int page_index) const { return pdf_file_page_height_pt(file, page_index); }

    /**
     * @brief Rasterizes one page of the loaded document into an RGBA8 pixel buffer.
     * @param page_index Zero-based page index to render.
     * @param px_per_pt Scale factor from PDF points to output pixels (e.g. 2.0 == 144dpi).
     * @param out_rgba Output buffer, resized to out_w*out_h*4 bytes and filled with the rendered page over an opaque white background.
     * @param out_w Output: rendered width in pixels.
     * @param out_h Output: rendered height in pixels.
     * @param out_warning Optional output: set to a human-readable message when the page rendered
     *        with missing content (one or more /Contents streams couldn't be resolved/decoded, so
     *        the page is blank or partial); left untouched when the page rendered its content fully.
     *        Lets the caller surface a diagnostic instead of a silently-blank page.
     * @return true on success; false if page_index is out of range or the document failed to load.
     */
    bool RenderPage(int page_index, float px_per_pt, std::vector<unsigned char> &out_rgba, int &out_w, int &out_h,
                    std::string *out_warning = nullptr) {
        int w = 0, h = 0;
        if (!pdf_file_render_size(file, page_index, px_per_pt, &w, &h)) return false;
        std::vector<unsigned char> rgba(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 255);
        PdfCanvas canvas = {w, h, rgba.data()};
        Str warning = STR_INIT;
        const bool ok = pdf_file_render_page_into(file, page_index, px_per_pt, &canvas, out_warning ? &warning : nullptr);
        if (out_warning && warning.len) *out_warning = mepc::to_std(warning);
        str_free(&warning);
        if (!ok) return false;
        out_rgba = std::move(rgba);
        out_w = w;
        out_h = h;
        return true;
    }

    /**
     * @brief Performs a case-insensitive substring search for query text across every page.
     * @param query The text to search for.
     * @param context_limit How many of the first matches get a context snippet.
     * @return All matches found, in page order, each with its highlight rects in PDF-point space.
     */
    std::vector<PdfTextMatch> Search(const std::string &query, size_t context_limit = 0) const {
        PdfTextHitList l = {nullptr, 0, 0};
        pdf_file_search(file, mepc::sv(query), context_limit, &l);
        return pdftext::shim_detail::TakeHits(l);
    }

    /**
     * @brief Converts the point-space rects of every match on one page into device pixels for a given render scale.
     * @param page_index Zero-based page index whose matches should be converted.
     * @param px_per_pt Scale factor from PDF points to device pixels, matching the convention used by RenderPage.
     * @param matches Search results (as returned by Search) to filter down to page_index and convert.
     * @return Highlight rects in device-pixel space for page_index, each tagged with its index into matches.
     */
    template <class Matches>
    std::vector<PdfHighlightRect> MatchRectsForPage(int page_index, float px_per_pt, const Matches &matches) const {
        PdfTextHighlightList l = {nullptr, 0, 0};
        pdf_file_match_rects_for_page(file, page_index, px_per_pt, matches.data(), matches.size(), &l);
        std::vector<PdfHighlightRect> out(l.items, l.items + l.len);
        std::free(l.items);
        return out;
    }

    /**
     * @brief Returns the document's own outline/bookmarks tree, flattened with a depth field.
     * @return Outline entries in document order; empty if the document has no /Outlines dict, or isn't loaded.
     */
    std::vector<PdfOutlineItem> Outline() const {
        PdfOutlineList l = {nullptr, 0, 0};
        pdf_file_outline(file, &l);
        std::vector<PdfOutlineItem> out;
        out.reserve(l.len);
        for (size_t i = 0; i < l.len; ++i) out.push_back({mepc::to_std(l.items[i].title), l.items[i].page, l.items[i].depth});
        pdf_outline_list_free(&l);
        return out;
    }

    /**
     * @brief Returns the /Highlight and /Text annotations on one page, in point space.
     * @param page_index Zero-based page index to read annotations from.
     * @return Markup annotations on page_index; empty if it has none or the document isn't loaded.
     */
    std::vector<pdfannots::PdfAnnot> PageAnnots(int page_index) const {
        PdfMarkupAnnotList l = {nullptr, 0, 0};
        pdf_file_page_annots(file, page_index, &l);
        std::vector<pdfannots::PdfAnnot> out;
        out.reserve(l.len);
        for (size_t i = 0; i < l.len; ++i) out.push_back(pdfannots::FromC(l.items[i]));
        pdf_markup_annot_list_free(&l);
        return out;
    }

    // --- accessibility (a tagged PDF's structure, spec 14.7-14.8) ---

    /**
     * @brief Reports whether the document is a tagged PDF (has a structure tree with content).
     */
    bool IsTagged() const { return pdf_file_is_tagged(file); }

    /**
     * @brief Returns the document as its accessibility tree, built on first use and cached.
     */
    const a11y::Document &Accessibility() const {
        static const a11y::Document kNone;
        const A11yDocument *d = pdf_file_accessibility(file);
        if (!d) return kNone;
        PdfDocCore *self = const_cast<PdfDoc *>(this);
        if (!self->a11y) {
            self->a11y = new a11y::Document(a11y::shim_detail::FromC(*d));
            self->a11y_free = [](void *p) { delete static_cast<a11y::Document *>(p); };
        }
        return *static_cast<const a11y::Document *>(self->a11y);
    }

    // --- text selection (click-drag highlighting) ---

    /**
     * @brief Maps a device-pixel position on a page back to the page's point space.
     */
    bool DevicePxToPoint(int page_index, float px_per_pt, double dx, double dy, double *out_px, double *out_py) const {
        return pdf_file_device_px_to_point(file, page_index, px_per_pt, dx, dy, out_px, out_py);
    }

    /**
     * @brief Returns the point-space selection quads for a device-pixel click-drag on a page.
     */
    std::vector<pdfannots::Quad> SelectionQuads(int page_index, float px_per_pt, double dax, double day, double dbx,
                                                double dby) const {
        PdfQuadList l = {nullptr, 0, 0};
        pdf_file_selection_quads(file, page_index, px_per_pt, dax, day, dbx, dby, &l);
        return TakeQuads(l);
    }

    /**
     * @brief Returns a page's glyph boxes in reading order (point space).
     */
    std::vector<PdfGlyphBox> PageGlyphs(int page_index) const {
        PdfGlyphBoxList l = {nullptr, 0, 0};
        pdf_file_page_glyphs(file, page_index, &l);
        std::vector<PdfGlyphBox> out(l.items, l.items + l.len);
        std::free(l.items);
        return out;
    }

    /**
     * @brief Returns a page's glyphs grouped into visual rows, top to bottom.
     */
    std::vector<PdfTextRow> PageTextRows(int page_index) const {
        PdfGlyphRowList l = {nullptr, 0, 0};
        std::vector<PdfTextRow> out;
        if (!pdf_file_page_text_rows(file, page_index, &l)) return out;
        out.reserve(l.len);
        for (size_t i = 0; i < l.len; ++i) {
            PdfTextRow row;
            row.glyphs.assign(l.items[i].glyphs.items, l.items[i].glyphs.items + l.items[i].glyphs.len);
            row.display_math = l.items[i].display_math;
            out.push_back(std::move(row));
        }
        pdf_glyph_row_list_free(&l);
        return out;
    }

    // --- the text behind a selection (copying, quoting) ---

    /**
     * @brief Returns the readable text of a set of glyphs on one page.
     */
    std::string TextForGlyphs(int page_index, const std::vector<int> &glyph_indices) const {
        Str s = STR_INIT;
        pdf_file_text_for_glyphs(file, page_index, glyph_indices.data(), glyph_indices.size(), &s);
        return mepc::take_std(s);
    }

    /**
     * @brief Returns the text of a device-pixel click-drag selection on one page.
     */
    std::string SelectionText(int page_index, float px_per_pt, double dax, double day, double dbx, double dby) const {
        Str s = STR_INIT;
        pdf_file_selection_text(file, page_index, px_per_pt, dax, day, dbx, dby, &s);
        return mepc::take_std(s);
    }

    /**
     * @brief Returns one page's full text in reading order.
     */
    std::string PageText(int page_index) const {
        Str s = STR_INIT;
        pdf_file_page_text(file, page_index, &s);
        return mepc::take_std(s);
    }

    /**
     * @brief Returns point-space selection quads spanning a glyph-index range on a page.
     */
    std::vector<pdfannots::Quad> SelectionQuadsForGlyphs(int page_index, int gi_a, int gi_b) const {
        PdfQuadList l = {nullptr, 0, 0};
        pdf_file_selection_quads_for_glyphs(file, page_index, gi_a, gi_b, &l);
        return TakeQuads(l);
    }

    /**
     * @brief Converts point-space quads to device-pixel rects for a page at a given scale.
     */
    std::vector<PdfAnnotRect> QuadsToDeviceRects(int page_index, float px_per_pt,
                                                 const std::vector<pdfannots::Quad> &quads) const {
        return QuadsToDeviceRects<std::vector<pdfannots::Quad>>(page_index, px_per_pt, quads);
    }
    template <class Quads>
    std::vector<PdfAnnotRect> QuadsToDeviceRects(int page_index, float px_per_pt, const Quads &quads) const {
        PdfAnnotRectList l = {nullptr, 0, 0};
        pdf_file_quads_to_device_rects(file, page_index, px_per_pt, quads.data(), quads.size(), &l);
        std::vector<PdfAnnotRect> out(l.items, l.items + l.len);
        std::free(l.items);
        return out;
    }

    /**
     * @brief Returns this PDF's bytes with annotation additions, edits, and deletions applied as one incremental-update revision.
     * @param adds Markup annotations (point space, from_file==false) to append as new objects; each carries its 0-based target page.
     * @param edits Existing file annotations (from_file==true, src_obj>0) re-emitted at their own object number with new contents/colour.
     * @param deletes Annotations to remove from their page's /Annots (by page + object number).
     * @return The new full PDF bytes, or an empty string with Error() set on failure/refusal.
     */
    std::string BytesWithAnnotChanges(const std::vector<pdfannots::PdfAnnot> &adds,
                                      const std::vector<pdfannots::PdfAnnot> &edits,
                                      const std::vector<pdfwrite::AnnotDelete> &deletes) {
        pdfannots::CAnnotList a(adds), e(edits);
        Str s = STR_INIT;
        pdf_doc_bytes_with_annot_changes(this, a.items(), a.len(), e.items(), e.len(), deletes.data(), deletes.size(),
                                         std::time(nullptr), &s);
        return mepc::take_std(s);
    }

    /**
     * @brief Returns the error message from the most recent failed LoadFromMemory call.
     * @return Human-readable error description, or an empty string if the last load succeeded.
     */
    std::string Error() const { return error.str(); }

    PdfFile *c() const { return file; }

private:
    void Swap(PdfDoc &o) noexcept {
        std::swap(file, o.file);
        std::swap(*error.c(), *o.error.c());
        std::swap(a11y, o.a11y);
        std::swap(a11y_free, o.a11y_free);
    }

    static std::vector<pdfannots::Quad> TakeQuads(PdfQuadList &l) {
        std::vector<pdfannots::Quad> out(l.items, l.items + l.len);
        std::free(l.items);
        return out;
    }

};
static_assert(sizeof(PdfDoc) == sizeof(PdfDocCore), "PdfDoc adds no members to PdfDocCore");

// C++ value semantics of the pattern-2 structs above, over their C init/copy/free.
#define MEP_PDF_DOC_VALUE_DEFS(T, prefix)                                                \
    inline T::T() { prefix##_init(this); }                                               \
    inline T::T(const T &o) { prefix##_copy(this, &o); }                                 \
    inline T::T(T &&o) noexcept {                                                        \
        std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof o); \
        prefix##_init(&o);                                                               \
    }                                                                                    \
    inline T &T::operator=(const T &o) {                                                 \
        if (this != &o) {                                                                \
            prefix##_free(this);                                                         \
            prefix##_copy(this, &o);                                                     \
        }                                                                                \
        return *this;                                                                    \
    }                                                                                    \
    inline T &T::operator=(T &&o) noexcept {                                             \
        if (this != &o) {                                                                \
            prefix##_free(this);                                                         \
            std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof o); \
            prefix##_init(&o);                                                           \
        }                                                                                \
        return *this;                                                                    \
    }                                                                                    \
    inline T::~T() { prefix##_free(this); }
MEP_PDF_DOC_VALUE_DEFS(PdfAnnotOverlay, pdf_annot_overlay)
MEP_PDF_DOC_VALUE_DEFS(PdfDescribedRegion, pdf_described_region)
#undef MEP_PDF_DOC_VALUE_DEFS
static_assert(sizeof(mep_cxx::ListField<PdfAnnotRect>) == sizeof(PdfAnnotRectList), "ListField must match PdfAnnotRectList");

namespace mep_cxx {

// A counted reference to a shared document (C: `PdfDocCore *`, owned by the
// struct holding it, which drops it through pdf_doc_unref), read like the
// std::shared_ptr<PdfDoc> it was: `->`, get(), a bool test, comparison with
// a std::shared_ptr<PdfDoc>, and conversion to one that holds its own
// reference (for a C++ worker thread).
struct PdfDocRef {
    PdfDocCore *p;

    PdfDocRef() = default;
    PdfDocRef(const PdfDocRef &) = delete;
    PdfDocRef &operator=(const PdfDocRef &) = delete;
    PdfDoc *get() const { return static_cast<PdfDoc *>(p); }
    PdfDoc *operator->() const { return get(); }
    PdfDoc &operator*() const { return *get(); }
    explicit operator bool() const { return p != nullptr; }
    operator std::shared_ptr<PdfDoc>() const {
        if (!p) return nullptr;
        pdf_doc_ref(p);
        return std::shared_ptr<PdfDoc>(get(), [](PdfDoc *d) { pdf_doc_unref(d); });
    }
};
inline bool operator==(const PdfDocRef &a, std::nullptr_t) { return a.p == nullptr; }
inline bool operator!=(const PdfDocRef &a, std::nullptr_t) { return a.p != nullptr; }
inline bool operator==(const std::shared_ptr<PdfDoc> &a, const PdfDocRef &b) { return a.get() == b.get(); }
inline bool operator!=(const std::shared_ptr<PdfDoc> &a, const PdfDocRef &b) { return a.get() != b.get(); }
inline bool operator==(const PdfDocRef &a, const std::shared_ptr<PdfDoc> &b) { return a.get() == b.get(); }
inline bool operator!=(const PdfDocRef &a, const std::shared_ptr<PdfDoc> &b) { return a.get() != b.get(); }

}  // namespace mep_cxx
static_assert(sizeof(mep_cxx::PdfDocRef) == sizeof(PdfDocCore *), "PdfDocRef must match PdfDocCore *");

/**
 * @brief Checks whether a path's extension is ".pdf" (case-insensitive).
 * @param path File path (or bare filename) to check.
 * @return true if the extension is "pdf" (any case); false otherwise.
 */
inline bool IsPdfPath(const std::string &path) { return pdf_is_pdf_path(mepc::sv(path)); }
#endif

#endif  // MEP_PDF_DOC_H
