#ifndef MEP_PDF_ANNOTS_H
#define MEP_PDF_ANNOTS_H

// mep's own in-house reader/model for PDF markup annotations -- text
// highlights (spec 12.5.6.10) and text (sticky-note) annotations (spec
// 12.5.6.4). A sibling of pdf_links.h (which reads /Subtype /Link for the
// hint system): this reads /Subtype /Highlight and /Subtype /Text into a
// shared point-space model that the viewer renders and the pdf_writer.h
// incremental-update writer round-trips back into the file's /Annots.
//
// Unlike pdf_links_page, geometry here stays in the page's own
// unrotated user-space POINTS (not device pixels): highlight quads and
// note rects are stored exactly as they appear in the file so a
// read->edit->write cycle is lossless, and the viewer converts to device
// pixels at draw time (same split search highlights use, pdf_text.h).

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "pdf_document.h"
#include "pdf_xref.h"

typedef enum PdfAnnotKind { PDF_ANNOT_HIGHLIGHT, PDF_ANNOT_TEXT } PdfAnnotKind;

// One highlight quadrilateral, in point space, in the spec's /QuadPoints
// ordering (Table 179): (x1,y1)=upper-left, (x2,y2)=upper-right,
// (x3,y3)=lower-left, (x4,y4)=lower-right -- top edge first, then the
// bottom edge (NOT a consistent winding order). Preserved verbatim so the
// writer can emit it back unchanged.
// (Also pdfannots::Quad, used straight from C++.)
typedef struct PdfQuad {
    double x1 /* default: 0 */, y1 /* default: 0 */, x2 /* default: 0 */, y2 /* default: 0 */, x3 /* default: 0 */,
        y3 /* default: 0 */, x4 /* default: 0 */, y4 /* default: 0 */;
} PdfQuad;

// A markup annotation, point space. The same struct is produced by the
// reader (from_file == true), created interactively by the editor, and
// consumed by the writer.
// Start from pdf_markup_annot_init (the defaults below), release with
// pdf_markup_annot_free.
typedef struct PdfMarkupAnnot {
    int page;                // 0-based page index
    PdfAnnotKind kind;       // default Highlight
    double rect[4];          // /Rect, point space, unrotated (x0,y0,x1,y1); for a highlight, the union bbox of `quads`
    struct {
        PdfQuad *items;
        size_t len, cap;
    } quads;                 // /QuadPoints, one per text line -- Highlight only
    double color[3];         // /C as RGB 0..1 (default yellow)
    double opacity;          // /CA (constant alpha), default 0.4
    Str contents;            // /Contents (note body / highlight comment), UTF-8
    Str author;              // /T (annotation author)
    Str modified;            // /M date string, "" -> writer stamps "now"
    bool open;               // /Open (Text note popup initially open) -- Text only
    Str icon;                // /Name icon (Text only): Note/Comment/Help/..., default "Note"

    // Editor/session provenance -- not serialized by the writer. Set by the
    // reader for annotations already in the file so the editor can tell
    // them apart from ones created this session (and, later, edit/delete
    // them by rewriting their object).
    bool from_file;
    int src_obj, src_gen;
} PdfMarkupAnnot;

void pdf_markup_annot_init(PdfMarkupAnnot *a);
void pdf_markup_annot_free(PdfMarkupAnnot *a);
/** @brief Replaces `*dst` (initialized) with a deep copy of `*src`. */
void pdf_markup_annot_copy(PdfMarkupAnnot *dst, const PdfMarkupAnnot *src);

typedef struct PdfMarkupAnnotList {
    PdfMarkupAnnot *items;
    size_t len, cap;
} PdfMarkupAnnotList;

/** @brief Frees every annotation and the list itself. */
void pdf_markup_annot_list_free(PdfMarkupAnnotList *list);

// Reads every /Highlight and /Text annotation on `page_index` into the
// point-space model above, appended to `out` (nothing if the page has no /Annots, or none are
// markup annotations). `data`/`len` must be the same buffer `table`/
// `document` were loaded from. Tolerant like the rest of this engine: a
// malformed /Rect or /QuadPoints degrades to skipping that one
// annotation, never a failure of the whole read.
void pdf_annots_page(const unsigned char *data, size_t len, const PdfXref *table, const PdfDocument *document,
                     int page_index, PdfMarkupAnnotList *out);

#endif  // MEP_PDF_ANNOTS_H
