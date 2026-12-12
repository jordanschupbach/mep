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

#ifdef __cplusplus
extern "C" {
#endif

// One Link annotation, already resolved to a device-pixel rect at the
// `px_per_pt` scale the caller rendered/rasterized the page at -- the
// same space pdf_text.h's highlight rects use, so a caller
// already converting one of those to screen pixels (DrawPane's PDF
// branch, main.cpp) converts one of these identically.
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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstddef>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace pdflinks {

struct PdfLinkAnnot {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    int target_page = -1;
    std::string uri;
};

inline std::vector<PdfLinkAnnot> GetPageLinks(const unsigned char *data, size_t len, const pdfxref::XrefTable &table,
                                              const pdfdoc::PdfDocument &document, int page_index, float px_per_pt) {
    PdfPageLinkList list = {nullptr, 0, 0};
    pdf_links_page(data, len, table.c(), document.c(), page_index, px_per_pt, &list);
    std::vector<PdfLinkAnnot> out;
    for (size_t i = 0; i < list.len; ++i) {
        const PdfPageLink &l = list.items[i];
        out.push_back({l.x0, l.y0, l.x1, l.y1, l.target_page, mepc::to_std(l.uri)});
    }
    pdf_page_link_list_free(&list);
    return out;
}

}  // namespace pdflinks
#endif

#endif  // MEP_PDF_LINKS_H
