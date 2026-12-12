#ifndef MEP_PDF_STRUCT_H
#define MEP_PDF_STRUCT_H

// mep's own reader for a PDF's logical structure (spec 14.7) -- what makes
// a PDF a *tagged* one (14.8), readable by a screen reader: the tree under
// the catalog's /StructTreeRoot says what every piece of every page is (a
// heading, a paragraph, a table's header cell, a figure) and carries the
// text that stands for what cannot be read as text (a figure's /Alt, a
// formula's). Like pdf_outline.h, successor work to PDFIUM_REMOVAL_PLAN.md:
// built on pdf_object.h / pdf_xref.h / pdf_document.h, raylib-free.
//
// An element's content is named, not held: a kid of an element is another
// element, or a marked-content sequence of some page (its /MCID -- the
// content stream marks the glyphs, see pdf_content.h's PdfTextGlyph.mcid), or
// a whole object (an annotation, an XObject). a11y_pdf.h puts the two
// halves together into the document as it is read.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "pdf_document.h"
#include "pdf_object.h"
#include "pdf_xref.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum PdfStructKidKind { PDF_STRUCT_KID_ELEMENT, PDF_STRUCT_KID_CONTENT, PDF_STRUCT_KID_OBJECT } PdfStructKidKind;

typedef struct PdfStructKid {
    PdfStructKidKind kind;
    int element;  // Element: index into PdfStructTree.elements
    int page;     // Content / Object: 0-based page index, -1 if it names no page of the document
    int mcid;     // Content: the marked-content identifier on that page
} PdfStructKid;

typedef struct PdfStructElement {
    Str type;  // /S as the file writes it ("H1", "Figure", or a name of the producer's own)
    // The standard structure type it stands for (spec 14.8.4): `type`
    // itself, or what the tree's /RoleMap maps it to.
    Str role;
    // Text strings, as UTF-8; has_alt tells an empty /Alt from none.
    Str alt, actual_text, title, lang, expansion, id;
    bool has_alt;
    // From the element's attribute objects (/A, spec 14.8.5): a table's
    // /Summary, a header cell's /Scope ("Column", "Row", "Both"), a list's
    // /ListNumbering.
    Str summary, scope, list_numbering;
    int page;  // its /Pg: the page its integer kids are on
    int parent;
    struct {
        PdfStructKid *items;
        size_t len, cap;
    } kids;
} PdfStructElement;

typedef struct PdfIntList {
    int *items;
    size_t len, cap;
} PdfIntList;

// Start from pdf_struct_tree_init, release with pdf_struct_tree_free.
typedef struct PdfStructTree {
    bool present;  // the catalog has a /StructTreeRoot
    bool marked;   // /MarkInfo << /Marked true >>: the file says it is tagged
    Str lang;      // the catalog's /Lang
    Str title;     // the document information's /Title
    bool display_title;  // /ViewerPreferences << /DisplayDocTitle true >>
    struct {
        PdfStructElement *items;
        size_t len, cap;
    } elements;
    PdfIntList roots;  // the elements straight under the root, in order
    // Whether the root has a /ParentTree (spec 14.7.4.4): what a reader
    // going from a page's content to its element needs.
    bool parent_tree;
    // That tree, for the pages: page_parents[p][mcid] is the element
    // (index into `elements`) the marked-content sequence `mcid` of page
    // `p` belongs to, -1 where the tree has no element for it. Empty for a
    // page with no /StructParents or no entry in the tree.
    struct {
        PdfIntList *items;
        size_t len, cap;
    } page_parents;
} PdfStructTree;

void pdf_struct_tree_init(PdfStructTree *tree);
void pdf_struct_tree_free(PdfStructTree *tree);

// True when every marked-content kid of every element is found in
// page_parents under that element: the two directions agree.
bool pdf_struct_tree_parents_consistent(const PdfStructTree *tree);

// Reads the catalog's accessibility entries and the whole structure tree.
// Tolerant like the rest of this engine: a kid that cannot be resolved is
// skipped, a cycle is cut, and a document with no tree at all gives a tree
// with `present` false and its title and language still filled in.
// `data`/`len` must be the buffer `table` was loaded from.
// `*out` must be freshly initialized.
void pdf_struct_read(const unsigned char *data, size_t len, const PdfXref *table, const PdfDocument *document,
                     PdfStructTree *out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstddef>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace pdfstruct {

struct Kid {
    enum class Kind { Element, Content, Object };
    Kind kind = Kind::Element;
    int element = -1;
    int page = -1;
    int mcid = -1;
};

struct Element {
    std::string type;
    std::string role;
    std::string alt, actual_text, title, lang, expansion, id;
    bool has_alt = false;
    std::string summary, scope, list_numbering;
    int page = -1;
    int parent = -1;
    std::vector<Kid> kids;
};

struct Tree {
    bool present = false;
    bool marked = false;
    std::string lang;
    std::string title;
    bool display_title = false;
    std::vector<Element> elements;
    std::vector<int> roots;
    bool parent_tree = false;
    std::vector<std::vector<int>> page_parents;
    bool ParentsConsistent() const {
        for (size_t e = 0; e < elements.size(); ++e)
            for (const Kid &k : elements[e].kids) {
                if (k.kind != Kid::Kind::Content) continue;
                if (k.page < 0 || k.page >= static_cast<int>(page_parents.size()) || k.mcid < 0) return false;
                const std::vector<int> &page = page_parents[static_cast<size_t>(k.page)];
                if (k.mcid >= static_cast<int>(page.size()) || page[static_cast<size_t>(k.mcid)] != static_cast<int>(e))
                    return false;
            }
        return true;
    }
};

inline Tree Read(const unsigned char *data, size_t len, const pdfxref::XrefTable &table,
                 const pdfdoc::PdfDocument &document) {
    PdfStructTree c;
    pdf_struct_tree_init(&c);
    pdf_struct_read(data, len, table.c(), document.c(), &c);
    Tree t;
    t.present = c.present;
    t.marked = c.marked;
    t.lang = mepc::to_std(c.lang);
    t.title = mepc::to_std(c.title);
    t.display_title = c.display_title;
    t.elements.reserve(c.elements.len);
    for (size_t i = 0; i < c.elements.len; ++i) {
        const PdfStructElement &ce = c.elements.items[i];
        Element e;
        e.type = mepc::to_std(ce.type);
        e.role = mepc::to_std(ce.role);
        e.alt = mepc::to_std(ce.alt);
        e.actual_text = mepc::to_std(ce.actual_text);
        e.title = mepc::to_std(ce.title);
        e.lang = mepc::to_std(ce.lang);
        e.expansion = mepc::to_std(ce.expansion);
        e.id = mepc::to_std(ce.id);
        e.has_alt = ce.has_alt;
        e.summary = mepc::to_std(ce.summary);
        e.scope = mepc::to_std(ce.scope);
        e.list_numbering = mepc::to_std(ce.list_numbering);
        e.page = ce.page;
        e.parent = ce.parent;
        for (size_t k = 0; k < ce.kids.len; ++k) {
            const PdfStructKid &ck = ce.kids.items[k];
            Kid kid;
            kid.kind = static_cast<Kid::Kind>(static_cast<int>(ck.kind));
            kid.element = ck.element;
            kid.page = ck.page;
            kid.mcid = ck.mcid;
            e.kids.push_back(kid);
        }
        t.elements.push_back(std::move(e));
    }
    t.roots.assign(c.roots.items, c.roots.items + c.roots.len);
    t.parent_tree = c.parent_tree;
    for (size_t p = 0; p < c.page_parents.len; ++p)
        t.page_parents.emplace_back(c.page_parents.items[p].items, c.page_parents.items[p].items + c.page_parents.items[p].len);
    pdf_struct_tree_free(&c);
    return t;
}

}  // namespace pdfstruct
#endif

#endif  // MEP_PDF_STRUCT_H
