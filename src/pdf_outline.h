#ifndef MEP_PDF_OUTLINE_H
#define MEP_PDF_OUTLINE_H

// mep's own in-house PDF outline (bookmarks) tree reader -- spec 12.3.3.
// Independent successor work to PDFIUM_REMOVAL_PLAN.md's own 14 phases
// (which fully replaced PDFium before this file existed): reads the
// `/Root /Outlines` dictionary tree a PDF viewer's own "bookmarks"/
// "table of contents" panel shows, for mep's Structure sidebar
// (kBuiltinStructure, main.cpp) to display for a PDF-backed buffer the
// same way it already shows LaTeX sections/code symbols for others.

#include <stddef.h>

#include "base/str.h"
#include "pdf_document.h"
#include "pdf_object.h"
#include "pdf_xref.h"

#ifdef __cplusplus
extern "C" {
#endif

// Resolves a /Dest value (or an /A action dict's own /D) to a 0-based
// page index -- shared with pdf_links.c (spec 12.5.6.5 Link
// annotations use exactly the same /Dest-or-/A shapes an outline item's
// own destination does, see this header's own pdf_outline_read comment for
// which ones). Returns -1 for anything unresolvable (a malformed
// destination, or a named one whose name isn't actually in
// /Root/Names/Dests) rather than failing outright, matching every other
// tolerant fallback in this PDF engine.
int pdf_outline_resolve_dest_page(const unsigned char *data, size_t len, const PdfXref *table,
                                  const PdfDocument *document, const PdfObj *dest_or_action);

// One bookmark entry, flattened out of the tree with a `depth` field --
// the same "flat list + depth, not a real nested structure" convention
// pdf_content.h's own PdfTextGlyph/pdf_text.h's search-match siblings use,
// chosen for the identical reason: the consuming side (here, main.cpp's
// generic structure-sidebar rendering, which already expects exactly
// this shape for LaTeX/Treesitter items) never needs to walk a real
// tree, just indent by depth.
typedef struct PdfOutlineEntry {
    Str title;
    // 0-based target page index, or -1 if this bookmark's destination
    // couldn't be resolved to a page (a malformed/unresolvable
    // destination, or a named destination whose name isn't actually in
    // /Root/Names/Dests -- see pdf_outline_read's own doc comment) -- still
    // listed with its title, just not click-to-jump-able.
    int page;  // default -1
    int depth;
} PdfOutlineEntry;

typedef struct PdfOutlineList {
    PdfOutlineEntry *items;
    size_t len, cap;
} PdfOutlineList;

void pdf_outline_list_free(PdfOutlineList *list);

// Reads the document's own outline tree (appended to `out`; nothing if it has no /Outlines
// dict at all -- most PDFs don't; only ones from tools like LaTeX's
// hyperref package, or "Save As PDF" from Word/LibreOffice with heading
// styles, typically do). `data`/`len` must be the same buffer `table`
// was loaded from; `document` supplies the object-number -> page-index
// lookup (pdf_document_page_index_for_object_num) a destination's page
// reference needs resolving against.
//
// Destination resolution handles both shapes real bookmark-generating
// tools emit: a /Dest array (or an /A GoTo action's own /D array) whose
// first element is an indirect reference to a Page object, and a named
// destination (a /Dest or /A-/D given as a String, resolved through the
// /Root/Names/Dests name tree, spec 7.9.6) -- hyperref's own default
// output for LaTeX's \section/\chapter/etc. bookmarks uses exactly this
// named-destination shape, so this is the common case for a
// tectonic/pdflatex-produced PDF, not a rare one. Anything else
// (a malformed destination, or a named one whose name isn't actually in
// the Dests tree) is tolerated the same way this whole PDF engine
// tolerates anything else it doesn't fully resolve -- the bookmark still
// appears, with page -1.
void pdf_outline_read(const unsigned char *data, size_t len, const PdfXref *table, const PdfDocument *document,
                      PdfOutlineList *out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstddef>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace pdfoutline {

inline int ResolveDestPage(const unsigned char *data, size_t len, const pdfxref::XrefTable &table,
                           const pdfdoc::PdfDocument &document, const pdfobj::Object &dest_or_action) {
    pdfobj::CObj d(dest_or_action);
    return pdf_outline_resolve_dest_page(data, len, table.c(), document.c(), d.get());
}

struct OutlineItem {
    std::string title;
    int page = -1;
    int depth = 0;
};

inline std::vector<OutlineItem> GetOutline(const unsigned char *data, size_t len, const pdfxref::XrefTable &table,
                                           const pdfdoc::PdfDocument &document) {
    PdfOutlineList list = {nullptr, 0, 0};
    pdf_outline_read(data, len, table.c(), document.c(), &list);
    std::vector<OutlineItem> out;
    for (size_t i = 0; i < list.len; ++i) out.push_back({mepc::to_std(list.items[i].title), list.items[i].page, list.items[i].depth});
    pdf_outline_list_free(&list);
    return out;
}

}  // namespace pdfoutline
#endif

#endif  // MEP_PDF_OUTLINE_H
