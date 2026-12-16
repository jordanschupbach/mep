#ifndef MEP_PDF_DOCUMENT_H
#define MEP_PDF_DOCUMENT_H

// mep's own in-house PDF document model: xref + trailer (pdf_xref.h)
// flattened into a linear page list -- see PDFIUM_REMOVAL_PLAN.md
// Phase 5. This is the object Phase 7+'s content-stream rendering and
// Phase 13's final pdf_doc.c swap-in build on; Phase 5 itself only
// adds what's needed to answer PageCount/PageWidthPt/PageHeightPt
// against pdf_doc.h's existing documented contract.

#include <stdbool.h>
#include <stddef.h>

#include "pdf_object.h"
#include "pdf_xref.h"

// One flattened page, with every inheritable attribute already resolved
// down from its ancestor /Pages nodes -- callers never need to walk back
// up the tree.
typedef struct PdfPage {
    int object_num;  // the Page dict's own object number (0 if unresolvable, e.g. a malformed tree)
    PdfObj dict;     // the page's own (unmerged) dict, as parsed
    // Own /Resources if present, else the nearest ancestor's -- Null
    // (pdf_obj_is_null) if none was found anywhere in the ancestor chain
    // (a genuinely empty resource dict is a rare but legal edge case
    // Phase 7+'s content-stream interpreter will need to tolerate).
    PdfObj resources;
    // llx, lly, urx, ury, in default user-space points, BEFORE /Rotate
    // is applied. Defaults to US Letter [0 0 612 792] if no /MediaBox is
    // found anywhere in the ancestor chain (tolerant fallback; a
    // conforming file always has one somewhere, but this codebase's
    // convention is to degrade gracefully rather than fail the whole
    // document over it).
    double media_box[4];
    // The *effective* box pdf_document_page_width_pt/height_pt measure:
    // /CropBox if one was found anywhere in the ancestor chain
    // (intersected with media_box, since spec 7.7.3.3 says CropBox never
    // extends the page beyond its physical MediaBox -- matches PDFium's
    // own real CPDF_Page box computation, confirmed via `pdf_doc.c`'s
    // comment that FPDF_GetPageWidthF/HeightF "already reflect the
    // page's own /Rotate", which in turn is computed from this same
    // effective box, not raw MediaBox), else equal to media_box.
    double effective_box[4];
    // Normalized to one of 0/90/180/270 (spec requires a multiple of
    // 90; a negative or non-multiple value from a nonconforming
    // producer is folded into that range rather than rejected).
    int rotate;
} PdfPage;

#define PDF_PAGE_INIT {0, PDF_OBJ_INIT, PDF_OBJ_INIT, {0, 0, 612, 792}, {0, 0, 612, 792}, 0}

void pdf_page_free(PdfPage *page);

// Start from pdf_document_init, release with pdf_document_free.
typedef struct PdfDocument {
    PdfXref xref;
    struct {
        PdfPage *items;
        size_t len, cap;
    } pages;
} PdfDocument;

void pdf_document_init(PdfDocument *doc);
void pdf_document_free(PdfDocument *doc);

// Parses the xref/trailer (pdf_xref_load, into a fresh table) and
// flattens the page tree starting at the trailer's /Root -> /Pages.
// `data` must outlive this object -- unlike PdfDoc's own public contract
// (which copies bytes internally, see pdf_doc.h), this is an
// internal-only model within pdf_doc.c's implementation.
void pdf_document_load(PdfDocument *doc, const unsigned char *data, size_t len);

int pdf_document_page_count(const PdfDocument *doc);
// Returns NULL for an out-of-range index.
const PdfPage *pdf_document_page(const PdfDocument *doc, int index);
// Width/height in PDF points, after accounting for the page's
// effective (CropBox-clipped) box and /Rotate (90/270 swap width
// and height) -- matches pdf_doc.h's PageWidthPt/PageHeightPt
// contract exactly. Returns 0 for an out-of-range index.
double pdf_document_page_width_pt(const PdfDocument *doc, int index);
double pdf_document_page_height_pt(const PdfDocument *doc, int index);

// Returns the 0-based index of the page whose own Page dict has this
// exact object number (PdfPage.object_num, set during page-tree
// flattening), or -1 if no page matches -- used to resolve a PDF
// outline (bookmarks) entry's destination page reference
// (PDFIUM_REMOVAL_PLAN.md's own successor work, pdf_outline.h) back
// to a page index. A plain linear scan: page counts are small and
// this only runs a handful of times per document open, not per frame.
int pdf_document_page_index_for_object_num(const PdfDocument *doc, int object_num);

#endif  // MEP_PDF_DOCUMENT_H
