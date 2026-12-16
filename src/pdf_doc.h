#ifndef MEP_PDF_DOC_H
#define MEP_PDF_DOC_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

#include "a11y_doc.h"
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
// testable without a GL context. The UI is the only place that turns a
// rendered page's RGBA8 buffer into a GPU texture.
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
// so the UI's draw code never touches the PDF stack.
typedef struct PdfAnnotRect {
    float x0 /* default: 0 */, y0 /* default: 0 */, x1 /* default: 0 */, y1 /* default: 0 */;
} PdfAnnotRect;

typedef struct PdfAnnotRectList {
    PdfAnnotRect *items;
    size_t len, cap;
} PdfAnnotRectList;

// One glyph's bounding box in PDF-point space (y-up, top >= bottom), for
// keyboard-caret navigation / visual selection.
typedef struct PdfGlyphBox {
    double left /* default: 0 */, top /* default: 0 */, right /* default: 0 */, bottom /* default: 0 */;
} PdfGlyphBox;

typedef struct PdfGlyphBoxList {
    PdfGlyphBox *items;
    size_t len, cap;
} PdfGlyphBoxList;

typedef struct PdfQuadList {
    PdfQuad *items;
    size_t len, cap;
} PdfQuadList;

// (PdfAnnotDraw in C++.)
typedef struct PdfAnnotOverlay {
    int kind;                        // 0 = highlight, 1 = note
    PdfAnnotRectList rects;  // highlight: one device-px rect per quad; note: one icon rect
    float bx0, by0, bx1, by1;        // overall device-px bbox (the click/hover hit region)
    float r, g, b, a;                // colour + opacity
    Str contents;  // note body / highlight comment (UTF-8)
    bool from_file;                  // false for a not-yet-saved annotation created this session
    int pending_index;               // index into the `pending` list passed to pdf_file_annot_draw_for_page (from_file==false), else -1
    int src_obj, src_gen;            // originating file object (from_file==true), for edit/delete; 0 for session annots
    int page;                        // 0-based page this annotation is on (for edit/delete routing)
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
    Str kind;  // "Figure", "Formula", "Table"
    Str text;  // its /Alt (a table's /Summary); never empty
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
// its reference on its own thread). It is also usable by value
// (pdf_doc_init/pdf_doc_free); `a11y` is its
// cached accessibility tree, released through `a11y_free`.
typedef struct PdfDocCore {
    PdfFile *file;
    Str error;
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

#endif  // MEP_PDF_DOC_H
