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

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// PdfDocument owns a C PdfDocument and keeps a C++ copy of each page,
// made at load; ToC turns a Page back into the C form for the C APIs.
#include <cstddef>
#include <memory>
#include <vector>

namespace pdfdoc {

struct Page {
    int object_num = 0;
    pdfobj::Object dict;
    pdfobj::Object resources;
    double media_box[4] = {0, 0, 612, 792};
    double effective_box[4] = {0, 0, 612, 792};
    int rotate = 0;
};

inline Page FromC(const PdfPage &p) {
    Page out;
    out.object_num = p.object_num;
    out.dict = pdfobj::FromC(p.dict);
    out.resources = pdfobj::FromC(p.resources);
    for (int i = 0; i < 4; ++i) {
        out.media_box[i] = p.media_box[i];
        out.effective_box[i] = p.effective_box[i];
    }
    out.rotate = p.rotate;
    return out;
}

/** @brief A PdfPage copy of a Page, freed with the holder. */
class CPage {
public:
    explicit CPage(const Page &p) {
        c_.object_num = p.object_num;
        pdfobj::ToC(p.dict, &c_.dict);
        pdfobj::ToC(p.resources, &c_.resources);
        for (int i = 0; i < 4; ++i) {
            c_.media_box[i] = p.media_box[i];
            c_.effective_box[i] = p.effective_box[i];
        }
        c_.rotate = p.rotate;
    }
    ~CPage() { pdf_page_free(&c_); }
    CPage(const CPage &) = delete;
    CPage &operator=(const CPage &) = delete;
    const PdfPage *get() const { return &c_; }

private:
    PdfPage c_ = PDF_PAGE_INIT;
};

class PdfDocument {
public:
    PdfDocument() : c_(new ::PdfDocument) {
        pdf_document_init(c_.get());
        table_ = pdfxref::XrefTable(&c_->xref);
    }
    ~PdfDocument() {
        table_ = pdfxref::XrefTable(static_cast<PdfXref *>(nullptr));
        if (c_) pdf_document_free(c_.get());
    }
    PdfDocument(const PdfDocument &) = delete;
    PdfDocument &operator=(const PdfDocument &) = delete;
    PdfDocument(PdfDocument &&) noexcept = default;
    PdfDocument &operator=(PdfDocument &&o) noexcept {
        if (this != &o) {
            table_ = pdfxref::XrefTable(static_cast<PdfXref *>(nullptr));
            if (c_) pdf_document_free(c_.get());
            c_ = std::move(o.c_);
            table_ = std::move(o.table_);
            pages_ = std::move(o.pages_);
        }
        return *this;
    }

    void Load(const unsigned char *data, size_t len) {
        pdf_document_load(c_.get(), data, len);
        table_.Sync();
        pages_.clear();
        for (size_t i = 0; i < c_->pages.len; ++i) pages_.push_back(FromC(c_->pages.items[i]));
    }

    int PageCount() const { return static_cast<int>(pages_.size()); }
    const Page *GetPage(int index) const {
        if (index < 0 || index >= static_cast<int>(pages_.size())) return nullptr;
        return &pages_[static_cast<size_t>(index)];
    }
    double PageWidthPt(int index) const { return pdf_document_page_width_pt(c_.get(), index); }
    double PageHeightPt(int index) const { return pdf_document_page_height_pt(c_.get(), index); }
    const pdfxref::XrefTable &Xref() const { return table_; }
    int PageIndexForObjectNum(int object_num) const {
        return pdf_document_page_index_for_object_num(c_.get(), object_num);
    }

    const ::PdfDocument *c() const { return c_.get(); }

private:
    std::unique_ptr<::PdfDocument> c_;
    pdfxref::XrefTable table_{static_cast<PdfXref *>(nullptr)};
    std::vector<Page> pages_;
};

}  // namespace pdfdoc
#endif

#endif  // MEP_PDF_DOCUMENT_H
