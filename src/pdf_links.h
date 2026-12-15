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
// PdfPageLink is shared with C++ as one struct (C_MIGRATION_PLAN.md,
// pattern 2): `uri` reads as a std::string there, and pdf_doc.h names the
// struct PdfLinkAnnot, with value semantics over pdf_page_link_init/
// copy/free.
#include "base/cxx_fields.h"
#define MEP_PDF_LINKS_FIELD(cxx, c) cxx
#else
#define MEP_PDF_LINKS_FIELD(cxx, c) c
#endif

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
    MEP_PDF_LINKS_FIELD(mep_cxx::StrField, Str) uri;
#ifdef __cplusplus
    PdfPageLink();
    PdfPageLink(const PdfPageLink &o);
    PdfPageLink(PdfPageLink &&o) noexcept;
    PdfPageLink &operator=(const PdfPageLink &o);
    PdfPageLink &operator=(PdfPageLink &&o) noexcept;
    ~PdfPageLink();
#endif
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
        out.push_back({l.x0, l.y0, l.x1, l.y1, l.target_page, l.uri.str()});
    }
    pdf_page_link_list_free(&list);
    return out;
}

}  // namespace pdflinks

// PdfPageLink's C++ value semantics (pattern 2), over its C init/copy/free.
inline PdfPageLink::PdfPageLink() { pdf_page_link_init(this); }
inline PdfPageLink::PdfPageLink(const PdfPageLink &o) { pdf_page_link_copy(this, &o); }
inline PdfPageLink::PdfPageLink(PdfPageLink &&o) noexcept {
    std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof o);
    pdf_page_link_init(&o);
}
inline PdfPageLink &PdfPageLink::operator=(const PdfPageLink &o) {
    if (this != &o) {
        pdf_page_link_free(this);
        pdf_page_link_copy(this, &o);
    }
    return *this;
}
inline PdfPageLink &PdfPageLink::operator=(PdfPageLink &&o) noexcept {
    if (this != &o) {
        pdf_page_link_free(this);
        std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof o);
        pdf_page_link_init(&o);
    }
    return *this;
}
inline PdfPageLink::~PdfPageLink() { pdf_page_link_free(this); }
#endif

#endif  // MEP_PDF_LINKS_H
