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

// `data`/`len` must be the buffer `document` was loaded from. Reads every
// page's content once: O(document size). `*out` (a11y_document_init'ed)
// is replaced.
void a11y_from_pdf(const unsigned char *data, size_t len, const PdfDocument *document, A11yDocument *out);

#endif  // MEP_A11Y_PDF_H
