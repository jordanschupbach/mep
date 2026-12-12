#ifndef MEP_A11Y_PDF_H
#define MEP_A11Y_PDF_H

// A PDF as a screen reader meets it (a11y_doc.h): its structure tree
// (pdf_struct.h) with each element's text read out of the pages' marked
// content (pdf_content.h's PdfTextGlyph.mcid), figures and formulas as their
// /Alt, artifacts (page numbers, rules) left out. A PDF with no structure
// tree comes back with `tagged` false and its text as extracted, a
// paragraph per block of lines, page by page -- what a screen reader is
// left with for such a file.

#include <stddef.h>

#include "a11y_doc.h"
#include "pdf_document.h"

#ifdef __cplusplus
extern "C" {
#endif

// `data`/`len` must be the buffer `document` was loaded from. Reads every
// page's content once: O(document size). `*out` (a11y_document_init'ed)
// is replaced.
void a11y_from_pdf(const unsigned char *data, size_t len, const PdfDocument *document, A11yDocument *out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
namespace a11y {

inline Document FromPdf(const unsigned char *data, size_t len, const pdfdoc::PdfDocument &document) {
    A11yDocument d;
    a11y_document_init(&d);
    a11y_from_pdf(data, len, document.c(), &d);
    Document out = shim_detail::FromC(d);
    a11y_document_free(&d);
    return out;
}

}  // namespace a11y
#endif

#endif  // MEP_A11Y_PDF_H
