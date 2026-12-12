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

#include "base/defaults.h"
#include "base/str.h"
#include "pdf_document.h"
#include "pdf_xref.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum PdfAnnotKind { PDF_ANNOT_HIGHLIGHT, PDF_ANNOT_TEXT } PdfAnnotKind;

// One highlight quadrilateral, in point space, in the spec's /QuadPoints
// ordering (Table 179): (x1,y1)=upper-left, (x2,y2)=upper-right,
// (x3,y3)=lower-left, (x4,y4)=lower-right -- top edge first, then the
// bottom edge (NOT a consistent winding order). Preserved verbatim so the
// writer can emit it back unchanged.
// (Also pdfannots::Quad, used straight from C++.)
typedef struct PdfQuad {
    double x1 MEP_DEFAULT(0), y1 MEP_DEFAULT(0), x2 MEP_DEFAULT(0), y2 MEP_DEFAULT(0), x3 MEP_DEFAULT(0),
        y3 MEP_DEFAULT(0), x4 MEP_DEFAULT(0), y4 MEP_DEFAULT(0);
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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstddef>
#include <cstdlib>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace pdfannots {

enum class Kind { Highlight, Text };

using Quad = PdfQuad;

struct PdfAnnot {
    int page = 0;
    Kind kind = Kind::Highlight;
    double rect[4] = {0, 0, 0, 0};
    std::vector<Quad> quads;
    double color[3] = {1, 1, 0};
    double opacity = 0.4;
    std::string contents;
    std::string author;
    std::string modified;
    bool open = false;
    std::string icon = "Note";

    bool from_file = false;
    int src_obj = 0, src_gen = 0;
};

inline PdfAnnot FromC(const PdfMarkupAnnot &a) {
    PdfAnnot out;
    out.page = a.page;
    out.kind = static_cast<Kind>(static_cast<int>(a.kind));
    for (int i = 0; i < 4; ++i) out.rect[i] = a.rect[i];
    out.quads.assign(a.quads.items, a.quads.items + a.quads.len);
    for (int i = 0; i < 3; ++i) out.color[i] = a.color[i];
    out.opacity = a.opacity;
    out.contents = mepc::to_std(a.contents);
    out.author = mepc::to_std(a.author);
    out.modified = mepc::to_std(a.modified);
    out.open = a.open;
    out.icon = mepc::to_std(a.icon);
    out.from_file = a.from_file;
    out.src_obj = a.src_obj;
    out.src_gen = a.src_gen;
    return out;
}

/** @brief The C form of `a` (release with pdf_markup_annot_free). */
inline PdfMarkupAnnot ToC(const PdfAnnot &a) {
    PdfMarkupAnnot out;
    pdf_markup_annot_init(&out);
    out.page = a.page;
    out.kind = static_cast<PdfAnnotKind>(static_cast<int>(a.kind));
    for (int i = 0; i < 4; ++i) out.rect[i] = a.rect[i];
    if (!a.quads.empty()) {
        out.quads.items = static_cast<PdfQuad *>(std::malloc(a.quads.size() * sizeof(PdfQuad)));
        if (!out.quads.items) std::abort();
        for (size_t i = 0; i < a.quads.size(); ++i) out.quads.items[i] = a.quads[i];
        out.quads.len = out.quads.cap = a.quads.size();
    }
    for (int i = 0; i < 3; ++i) out.color[i] = a.color[i];
    out.opacity = a.opacity;
    str_set(&out.contents, mepc::sv(a.contents));
    str_set(&out.author, mepc::sv(a.author));
    str_set(&out.modified, mepc::sv(a.modified));
    out.open = a.open;
    str_set(&out.icon, mepc::sv(a.icon));
    out.from_file = a.from_file;
    out.src_obj = a.src_obj;
    out.src_gen = a.src_gen;
    return out;
}

/** @brief A PdfMarkupAnnotList copy of a vector, freed with the holder. */
class CAnnotList {
public:
    explicit CAnnotList(const std::vector<PdfAnnot> &v) {
        for (const PdfAnnot &a : v) {
            if (list_.len == list_.cap) {
                list_.cap = list_.cap ? list_.cap * 2 : 4;
                list_.items = static_cast<PdfMarkupAnnot *>(std::realloc(list_.items, list_.cap * sizeof(PdfMarkupAnnot)));
                if (!list_.items) std::abort();
            }
            list_.items[list_.len++] = ToC(a);
        }
    }
    ~CAnnotList() { pdf_markup_annot_list_free(&list_); }
    CAnnotList(const CAnnotList &) = delete;
    CAnnotList &operator=(const CAnnotList &) = delete;
    const PdfMarkupAnnot *items() const { return list_.items; }
    size_t len() const { return list_.len; }

private:
    PdfMarkupAnnotList list_ = {nullptr, 0, 0};
};

inline std::vector<PdfAnnot> GetPageAnnots(const unsigned char *data, size_t len, const pdfxref::XrefTable &table,
                                           const pdfdoc::PdfDocument &document, int page_index) {
    PdfMarkupAnnotList list = {nullptr, 0, 0};
    pdf_annots_page(data, len, table.c(), document.c(), page_index, &list);
    std::vector<PdfAnnot> out;
    for (size_t i = 0; i < list.len; ++i) out.push_back(FromC(list.items[i]));
    pdf_markup_annot_list_free(&list);
    return out;
}

}  // namespace pdfannots
#endif

#endif  // MEP_PDF_ANNOTS_H
