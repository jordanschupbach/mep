#include "a11y_pdf.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/map.h"
#include "base/mem.h"
#include "pdf_content.h"
#include "pdf_struct.h"
#include "pdf_text.h"

// std::min / std::max exactly (NaN included).
static double dmin(double a, double b) { return b < a ? b : a; }
static double dmax(double a, double b) { return a < b ? b : a; }

typedef struct Box {
    bool any;
    double l, b, r, t;
} Box;

static void box_add(Box *x, double left, double bottom, double right, double top) {
    if (!x->any) {
        x->l = left, x->b = bottom, x->r = right, x->t = top;
        x->any = true;
        return;
    }
    x->l = dmin(x->l, left), x->b = dmin(x->b, bottom);
    x->r = dmax(x->r, right), x->t = dmax(x->t, top);
}

// The glyphs of one stretch of a page as text: a space where the next
// glyph starts a new word or a new line (pdf_text.h's own geometry
// rules), and a word hyphenated over a line end put back together.
typedef struct TextBuilder {
    Str text;
    bool have_prev;
    PdfTextGlyph prev;  // geometry only; its strings are not owned
    StrView last_actual;
} TextBuilder;

// Ligature expansion and the broken-word test live in pdf_text.h: a
// reader copying a passage out of the page (pdf_text_join_glyphs) wants
// exactly the same two things a screen reader does. `g` must outlive the
// builder (last_actual points into it).
static void text_builder_add(TextBuilder *tb, const PdfTextGlyph *g, Str *piece) {
    // A sequence with /ActualText reads as that text, once.
    pdf_text_expand_ligatures(str_view(g->actual_text.len == 0 ? &g->utf8_text : &g->actual_text), piece);
    const bool repeat = g->actual_text.len != 0 && tb->have_prev && sv_eq(str_view(&g->actual_text), tb->last_actual);
    tb->last_actual = str_view(&g->actual_text);
    if (tb->have_prev) {
        const PdfTextGlyph *prev = &tb->prev;
        const double height = dmax(g->top - g->bottom, 1e-6), prev_height = dmax(prev->top - prev->bottom, 1e-6);
        const double centre = (g->top + g->bottom) / 2, prev_centre = (prev->top + prev->bottom) / 2;
        const bool new_line = fabs(centre - prev_centre) > 0.5 * dmax(height, prev_height);
        const bool gap = !new_line && g->left - prev->right > 0.25 * dmax(height, prev_height);
        if (new_line && pdf_text_ends_with_letter_hyphen(str_view(&tb->text)) && piece->len != 0 &&
            islower((unsigned char)piece->ptr[0])) {
            str_truncate(&tb->text, tb->text.len - 1);
        } else if ((new_line || gap) && tb->text.len != 0 && tb->text.ptr[tb->text.len - 1] != ' ') {
            str_push(&tb->text, ' ');
        }
    }
    if (!repeat) str_append(&tb->text, str_view(piece));
    tb->prev = *g;
    tb->have_prev = true;
}

// What one page's marked content reads as, by MCID.
typedef struct McidContent {
    bool has_text;
    Str text;
    Box box;
    TextBuilder builder;  // while the page is being read
    bool has_builder;
} McidContent;

typedef struct PageContent {
    bool loaded;
    IntMap by_mcid;  // McidContent
} PageContent;

typedef struct Builder {
    const unsigned char *data;
    size_t len;
    const PdfDocument *document;
    const PdfStructTree *tree;
    PageContent *pages;  // by page index
    size_t npages;
    Str piece;  // scratch
} Builder;

static void glyphs_of(Builder *b, int page_index, PdfTextGlyphList *glyphs, PdfMarkedBoxList *marked) {
    const PdfPage *page = pdf_document_page(b->document, page_index);
    if (!page) return;
    Str content = STR_INIT;
    pdf_page_content(b->data, b->len, &b->document->xref, page, &content, NULL);
    if (content.len != 0) {
        PdfCanvas canvas;
        pdf_canvas_init_white(&canvas, 1, 1);
        const PdfMat identity = PDF_MAT_IDENTITY;
        pdf_extract_content_stream_text(str_view(&content), &canvas, &identity, &page->resources, b->data, b->len,
                                        &b->document->xref, glyphs, marked, NULL);
        pdf_canvas_free(&canvas);
    }
    str_free(&content);
}

static McidContent *mcid_entry(IntMap *m, int mcid) {
    bool added = false;
    McidContent *c = (McidContent *)intmap_put(m, (uint64_t)(int64_t)mcid, &added);
    if (added) memset(c, 0, sizeof *c);
    return c;
}

// The page's content by MCID, read the first time it is asked for. NULL
// for a page the document does not have (nothing is marked on it).
static const PageContent *page_content(Builder *b, int page_index) {
    if (page_index < 0 || (size_t)page_index >= b->npages) return NULL;
    PageContent *pc = &b->pages[page_index];
    if (pc->loaded) return pc;
    pc->loaded = true;
    intmap_init(&pc->by_mcid, sizeof(McidContent));
    PdfTextGlyphList glyphs = {NULL, 0, 0};
    PdfMarkedBoxList marked = {NULL, 0, 0};
    glyphs_of(b, page_index, &glyphs, &marked);
    for (size_t i = 0; i < glyphs.len; i++) {
        const PdfTextGlyph *g = &glyphs.items[i];
        if (g->mcid < 0 || g->artifact) continue;
        McidContent *c = mcid_entry(&pc->by_mcid, g->mcid);
        c->has_builder = true;
        text_builder_add(&c->builder, g, &b->piece);
        box_add(&c->box, g->left, g->bottom, g->right, g->top);
    }
    for (size_t i = 0; i < intmap_len(&pc->by_mcid); i++) {
        McidContent *c = (McidContent *)intmap_value_at(&pc->by_mcid, i);
        if (!c->has_builder) continue;
        c->has_text = true;
        c->text = c->builder.text;
        memset(&c->builder, 0, sizeof c->builder);
        c->has_builder = false;
    }
    for (size_t i = 0; i < marked.len; i++) {
        const PdfMarkedBox *m = &marked.items[i];
        box_add(&mcid_entry(&pc->by_mcid, m->mcid)->box, m->left, m->bottom, m->right, m->top);
    }
    pdf_text_glyph_list_free(&glyphs);
    free(marked.items);
    return pc;
}

static A11yRole role_of(const PdfStructElement *e, int *level) {
    const StrView r = str_view(&e->role);
    if (sv_eq_cstr(str_view(&e->type), "Title") || sv_eq_cstr(r, "Title")) return A11Y_TITLE;
    if (sv_eq_cstr(r, "Document")) return A11Y_DOCUMENT;
    if (sv_eq_cstr(r, "Part") || sv_eq_cstr(r, "Art") || sv_eq_cstr(r, "Sect") || sv_eq_cstr(r, "Index"))
        return A11Y_SECTION;
    if (sv_eq_cstr(r, "H")) return *level = 1, A11Y_HEADING;
    if (r.len == 2 && r.ptr[0] == 'H' && r.ptr[1] >= '1' && r.ptr[1] <= '6') return *level = r.ptr[1] - '0', A11Y_HEADING;
    if (sv_eq_cstr(r, "P")) return A11Y_PARAGRAPH;
    if (sv_eq_cstr(r, "L") || sv_eq_cstr(r, "TOC")) return A11Y_LIST;
    if (sv_eq_cstr(r, "LI") || sv_eq_cstr(r, "TOCI")) return A11Y_LIST_ITEM;
    if (sv_eq_cstr(r, "Lbl")) return A11Y_LABEL;
    if (sv_eq_cstr(r, "Table")) return A11Y_TABLE;
    if (sv_eq_cstr(r, "TR")) return A11Y_ROW;
    if (sv_eq_cstr(r, "TH")) return A11Y_HEADER_CELL;
    if (sv_eq_cstr(r, "TD")) return A11Y_CELL;
    if (sv_eq_cstr(r, "Figure")) return A11Y_FIGURE;
    if (sv_eq_cstr(r, "Formula")) return A11Y_FORMULA;
    if (sv_eq_cstr(r, "Caption")) return A11Y_CAPTION;
    if (sv_eq_cstr(r, "Code")) return A11Y_CODE;
    if (sv_eq_cstr(r, "BlockQuote") || sv_eq_cstr(r, "Quote")) return A11Y_QUOTE;
    if (sv_eq_cstr(r, "Note")) return A11Y_NOTE;
    if (sv_eq_cstr(r, "Link")) return A11Y_LINK;
    return A11Y_GROUP;
}

static void grow(A11yNode *n, int page, const Box *b) {
    if (!b->any) return;
    if (n->page < 0) n->page = page;
    if (n->page != page) return;  // (a node's box is on its first page)
    Box u = {false, 0, 0, 0, 0};
    if (n->has_box) box_add(&u, n->box[0], n->box[1], n->box[2], n->box[3]);
    box_add(&u, b->l, b->b, b->r, b->t);
    n->has_box = true;
    n->box[0] = u.l, n->box[1] = u.b, n->box[2] = u.r, n->box[3] = u.t;
}

// Fills `n` (freshly initialized) from structure element `index`.
static void element(Builder *b, int index, int depth, A11yNode *n) {
    const PdfStructElement *e = &b->tree->elements.items[index];
    n->role = role_of(e, &n->level);
    str_set(&n->tag, str_view(&e->type));
    str_set(&n->alt, str_view(&e->alt));
    n->has_alt = e->has_alt;
    str_set(&n->summary, str_view(&e->summary));
    str_set(&n->lang, str_view(&e->lang));
    if (n->role == A11Y_HEADER_CELL) {
        const StrView scope = str_view(&e->scope);
        str_set(&n->scope, sv_from_cstr(sv_eq_cstr(scope, "Row")    ? "row"
                                        : sv_eq_cstr(scope, "Both") ? "both"
                                        : scope.len == 0            ? ""
                                                                    : "column"));
    }
    for (size_t ki = 0; ki < e->kids.len; ki++) {
        const PdfStructKid *k = &e->kids.items[ki];
        if (k->kind == PDF_STRUCT_KID_ELEMENT) {
            if (depth > 200) continue;
            A11yNode child;
            a11y_node_init(&child);
            element(b, k->element, depth + 1, &child);
            if (child.has_box) {
                const Box cb = {true, child.box[0], child.box[1], child.box[2], child.box[3]};
                grow(n, child.page, &cb);
            } else if (n->page < 0) {
                n->page = child.page;
            }
            *a11y_node_push(n) = child;  // (a pushed node owns nothing yet)
        } else if (k->kind == PDF_STRUCT_KID_CONTENT && k->page >= 0 && k->mcid >= 0) {
            const PageContent *pc = page_content(b, k->page);
            const McidContent *c =
                pc ? (const McidContent *)intmap_get(&pc->by_mcid, (uint64_t)(int64_t)k->mcid) : NULL;
            if (c && c->box.any) grow(n, k->page, &c->box);
            else if (n->page < 0) n->page = k->page;
            if (!c || !c->has_text || c->text.len == 0) continue;
            A11yNode *t = a11y_node_push(n);
            t->role = A11Y_TEXT;
            str_set(&t->text, str_view(&c->text));
            t->page = k->page;
        }
    }
    // What the element says its content reads as replaces the content.
    if (e->actual_text.len != 0) {
        for (size_t i = 0; i < n->nchildren; i++) a11y_node_free(&n->children[i]);
        n->nchildren = 0;
        A11yNode *t = a11y_node_push(n);
        t->role = A11Y_TEXT;
        str_set(&t->text, str_view(&e->actual_text));
        t->page = n->page;
    }
}

// No structure: the page's lines, a paragraph per block of them (a gap
// wider than a line and a half starts a new one).
static void flush_paragraph(A11yNode *root, int p, TextBuilder *para, Box *box) {
    if (para->text.len == 0) return;
    A11yNode *n = a11y_node_push(root);
    n->role = A11Y_PARAGRAPH;
    n->page = p;
    n->has_box = box->any;
    n->box[0] = box->l, n->box[1] = box->b, n->box[2] = box->r, n->box[3] = box->t;
    A11yNode *t = a11y_node_push(n);
    t->role = A11Y_TEXT;
    t->text = para->text;
    t->page = p;
    memset(para, 0, sizeof *para);
    memset(box, 0, sizeof *box);
}

static void untagged(Builder *b, A11yNode *root) {
    const int count = pdf_document_page_count(b->document);
    for (int p = 0; p < count; ++p) {
        TextBuilder para;
        memset(&para, 0, sizeof para);
        Box box = {false, 0, 0, 0, 0};
        PdfTextGlyphList glyphs = {NULL, 0, 0};
        glyphs_of(b, p, &glyphs, NULL);
        for (size_t i = 0; i < glyphs.len; i++) {
            const PdfTextGlyph *g = &glyphs.items[i];
            if (g->artifact) continue;
            if (para.have_prev) {
                const double height = dmax(g->top - g->bottom, 1e-6);
                const double drop = (para.prev.top + para.prev.bottom) / 2 - (g->top + g->bottom) / 2;
                if (drop > 1.9 * height || drop < -1.9 * height) flush_paragraph(root, p, &para, &box);
            }
            text_builder_add(&para, g, &b->piece);
            box_add(&box, g->left, g->bottom, g->right, g->top);
        }
        flush_paragraph(root, p, &para, &box);
        str_free(&para.text);
        pdf_text_glyph_list_free(&glyphs);
    }
}

void a11y_from_pdf(const unsigned char *data, size_t len, const PdfDocument *document, A11yDocument *doc) {
    a11y_document_free(doc);
    PdfStructTree tree;
    pdf_struct_tree_init(&tree);
    pdf_struct_read(data, len, &document->xref, document, &tree);
    str_set(&doc->format, SV_LIT("pdf"));
    str_set(&doc->title, str_view(&tree.title));
    str_set(&doc->lang, str_view(&tree.lang));
    doc->spaced = false;
    doc->root.role = A11Y_DOCUMENT;
    Builder b;
    memset(&b, 0, sizeof b);
    b.data = data;
    b.len = len;
    b.document = document;
    b.tree = &tree;
    const int count = pdf_document_page_count(document);
    b.npages = (size_t)(count > 0 ? count : 0);
    b.pages = (PageContent *)xcalloc(b.npages ? b.npages : 1, sizeof *b.pages);
    doc->tagged = tree.present && tree.roots.len != 0;
    if (!doc->tagged) {
        untagged(&b, &doc->root);
    } else {
        for (size_t ri = 0; ri < tree.roots.len; ri++) {
            A11yNode n;
            a11y_node_init(&n);
            element(&b, tree.roots.items[ri], 0, &n);
            // (The tree's one Document element is the document itself.)
            if (n.role == A11Y_DOCUMENT) {
                if (doc->lang.len == 0) str_set(&doc->lang, str_view(&n.lang));
                for (size_t i = 0; i < n.nchildren; i++) *a11y_node_push(&doc->root) = n.children[i];
                n.nchildren = 0;
                a11y_node_free(&n);
            } else {
                *a11y_node_push(&doc->root) = n;
            }
        }
    }
    for (size_t p = 0; p < b.npages; p++) {
        PageContent *pc = &b.pages[p];
        if (!pc->loaded) continue;
        for (size_t i = 0; i < intmap_len(&pc->by_mcid); i++)
            str_free(&((McidContent *)intmap_value_at(&pc->by_mcid, i))->text);
        intmap_free(&pc->by_mcid);
    }
    free(b.pages);
    str_free(&b.piece);
    pdf_struct_tree_free(&tree);
}
