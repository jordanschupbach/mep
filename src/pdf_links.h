#ifndef MEP_PDF_LINKS_H
#define MEP_PDF_LINKS_H

// mep's own in-house PDF Link annotation reader -- spec 12.5.6.5. Reads a
// page's /Annots array for /Subtype /Link entries, for the hint system's
// "jump to a hyperlink visible in the pane" targets (HINT_SYSTEM.md) --
// the PDF-viewer counterpart of html_doc.h's <a href> cascade. Independent
// successor work to pdf_outline.h/.c, whose destination-resolution logic
// (pdf_outline_resolve_dest_page) this reuses as-is: a Link annotation's own
// /Dest or /A GoTo action is exactly the same shape an outline item's is.

#include <stddef.h>

#include "base/str.h"
#include "pdf_document.h"
#include "pdf_xref.h"



// One Link annotation, already resolved to a device-pixel rect at the
// `px_per_pt` scale the caller rendered/rasterized the page at -- the
// same space pdf_text.h's highlight rects use, so a caller
// already converting one of those to screen pixels (DrawPane's PDF
// branch, ui_pane_pdf.c) converts one of these identically.
typedef struct PdfPageLink {
    float x0, y0, x1, y1;
    // 0-based target page, or -1 if this link isn't an internal GoTo (an
    // unresolvable/malformed destination, or a URI/other action type --
    // see `uri` below).
    int target_page;
    // Non-empty for a URI action (spec 12.6.4.7); empty for a GoTo (or
    // any other/malformed) action. At most one of target_page>=0 / uri
    // non-empty is meaningful for a given link, never both.
    Str uri;
} PdfPageLink;

typedef struct PdfPageLinkList {
    PdfPageLink *items;
    size_t len, cap;
} PdfPageLinkList;

/** @brief Zeroes `link` with target_page -1 (no internal destination). */
void pdf_page_link_init(PdfPageLink *link);
void pdf_page_link_free(PdfPageLink *link);
/** @brief A deep copy of `src` into `dst` (initialised here). */
void pdf_page_link_copy(PdfPageLink *dst, const PdfPageLink *src);
void pdf_page_link_list_free(PdfPageLinkList *list);

// Reads every /Subtype /Link annotation on `page_index` (appended to `out`; nothing if
// the page has no /Annots array, or none of its annotations are links).
// `data`/`len` must be the same buffer `table`/`document` were loaded
// from. Tolerant like the rest of this PDF engine: a malformed /Rect,
// missing action, or unresolvable destination degrades to that one
// annotation being skipped (or listed with target_page==-1 and an empty
// uri), never a failure of the whole read.
void pdf_links_page(const unsigned char *data, size_t len, const PdfXref *table, const PdfDocument *document,
                    int page_index, float px_per_pt, PdfPageLinkList *out);

#endif  // MEP_PDF_LINKS_H
