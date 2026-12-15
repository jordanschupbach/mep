#include "mepml_a11y.h"

#include <stdlib.h>

#include "a11y_html.h"
#include "base/array.h"
#include "math_speech.h"

typedef struct Builder {
    const MepmlDocument *doc;
    const MepmlBlock *block;
} Builder;

static A11yNode *node(A11yNode *out, A11yRole role, const char *tag, int line) {
    A11yNode *child = a11y_node_push(out);
    child->role = role;
    str_set(&child->tag, sv_from_cstr(tag));
    child->line = line;
    return child;
}

static A11yNode *leaf(A11yNode *out, A11yRole role, const char *tag, const MepmlBlock *b) {
    return node(out, role, tag, b->origin.len ? -1 : b->line_start);
}

static void add_text(A11yNode *out, StrView text, int line) {
    if (!text.len) return;
    A11yNode *last = out->nchildren ? &out->children[out->nchildren - 1] : NULL;
    if (!last || last->role != A11Y_TEXT) last = node(out, A11Y_TEXT, NULL, line);
    str_append(&last->text, text);
}

static void add_flat(A11yNode *out, StrView text, int line) {
    Str flat = STR_INIT;
    str_set(&flat, text);
    for (size_t i = 0; i < flat.len; ++i)
        if (flat.ptr[i] == '\n') flat.ptr[i] = ' ';
    add_text(out, str_view(&flat), line);
    str_free(&flat);
}

static void add_spoken(A11yNode *out, StrView tex, int line) {
    Str speech = math_speak(tex);
    if (speech.len) add_text(out, str_view(&speech), line);
    else add_flat(out, tex, line);
    str_free(&speech);
}

static int line_of(const MepmlBlock *b, int offset) {
    return b->origin.len ? -1 : mepml_block_offset_to_pos(b, offset).line;
}

static void inlines(const Builder *build, const MepmlInlines *ins, A11yNode *out) {
    for (size_t i = 0; i < ins->len; ++i) {
        const MepmlInline *x = &ins->items[i];
        const int line = line_of(build->block, x->start);
        switch (x->kind) {
            case MEPML_INLINE_TEXT:
            case MEPML_INLINE_VERBATIM:
                add_flat(out, str_view(&x->text), line);
                break;
            case MEPML_INLINE_COMMENT:
            case MEPML_INLINE_RAW: break;
            case MEPML_INLINE_MATH: {
                A11yNode *f = node(out, A11Y_FORMULA, "math", line);
                str_set(&f->alt, str_view(&x->alt));
                f->has_alt = x->alt.len != 0;
                add_spoken(f, str_view(&x->text), line);
                break;
            }
            case MEPML_INLINE_LINK: {
                A11yNode *l = node(out, A11Y_LINK, "link", line);
                inlines(build, &x->children, l);
                if (!l->nchildren) add_text(l, str_view(&x->arg), line);
                break;
            }
            case MEPML_INLINE_CITE:
            case MEPML_INLINE_CITEP: {
                Str label = STR_INIT;
                mepml_cite_label(build->doc, str_view(&x->text), x->kind == MEPML_INLINE_CITEP, &label);
                add_text(out, str_view(&label), line);
                str_free(&label);
                break;
            }
            case MEPML_INLINE_FOOTNOTE: {
                A11yNode *n = node(out, A11Y_GROUP, "footnote", line);
                add_text(n, SV_LIT(" (footnote: "), line);
                inlines(build, &x->children, n);
                add_text(n, SV_LIT(")"), line);
                break;
            }
            default: inlines(build, &x->children, out); break;
        }
    }
}

static void caption(const Builder *build, StrView label, A11yNode *out) {
    const MepmlBlock *b = build->block;
    if (!b->caption_inlines.len) return;
    A11yNode *c = leaf(out, A11Y_CAPTION, "caption", b);
    if (!b->origin.len && b->caption_line >= 0) c->line = b->caption_line;
    if (label.len) {
        add_text(c, label, c->line);
        add_text(c, SV_LIT(": "), c->line);
    }
    inlines(build, &b->caption_inlines, c);
}

static A11yNode *figure(A11yNode *out, const MepmlBlock *b, const char *tag, int line) {
    A11yNode *f = leaf(out, A11Y_FIGURE, tag, b);
    if (line >= 0 && !b->origin.len) f->line = line;
    str_set(&f->alt, str_view(&b->alt));
    f->has_alt = b->alt_line >= 0;
    f->decorative = f->has_alt && !b->alt.len;
    return f;
}

typedef struct OpenList {
    int indent;
    A11yNode *list;
} OpenList;

static void list(const Builder *build, A11yNode *out) {
    const MepmlBlock *b = build->block;
    A11yNode *root = leaf(out, A11Y_LIST, "list", b);
    OpenList *open = NULL;
    size_t count = 1, capacity = 0;
    open = array_grow_(open, &capacity, count, sizeof(*open));
    open[0] = (OpenList){b->items.len ? b->items.items[0].indent : 0, root};
    for (size_t i = 0; i < b->items.len; ++i) {
        const MepmlListItem *it = &b->items.items[i];
        while (count > 1 && it->indent < open[count - 1].indent) --count;
        A11yNode *parent = open[count - 1].list;
        const int line = b->origin.len ? -1 : it->line;
        if (it->indent > open[count - 1].indent && parent->nchildren) {
            parent = node(&parent->children[parent->nchildren - 1], A11Y_LIST, "list", line);
            open = array_grow_(open, &capacity, count + 1, sizeof(*open));
            open[count++] = (OpenList){it->indent, parent};
        }
        A11yNode *item = node(parent, A11Y_LIST_ITEM, "list-item", line);
        A11yNode *label = node(item, A11Y_LABEL, NULL, line);
        Str mark = STR_INIT;
        if (it->ordered) str_appendf(&mark, "%d.", it->number);
        else str_append(&mark, SV_LIT("\xE2\x80\xA2"));
        if (it->checkbox >= 0) str_append_cstr(&mark, it->checkbox ? " (done)" : " (to do)");
        add_text(label, str_view(&mark), line);
        inlines(build, &it->content, item);
        str_free(&mark);
    }
    free(open);
}

static void table(const Builder *build, StrView label, A11yNode *out) {
    const MepmlBlock *b = build->block;
    A11yNode *t = leaf(out, A11Y_TABLE, "table", b);
    str_set(&t->summary, str_view(&b->alt));
    caption(build, label, t);
    int line = b->line_start;
    for (size_t r = 0; r < b->rows.len; ++r) {
        const MepmlTableRow *cells = &b->rows.items[r];
        A11yNode *row = leaf(t, A11Y_ROW, "table-row", b);
        const bool header = b->header_rows > 0 && r < (size_t)b->header_rows;
        for (size_t i = 0; i < cells->len; ++i) {
            const MepmlTableCell *cell = &cells->items[i];
            A11yNode *c = node(row, header ? A11Y_HEADER_CELL : A11Y_CELL, "table-cell", line_of(b, cell->start));
            if (header) str_set(&c->scope, SV_LIT("column"));
            if (cell->image.len) {
                A11yNode *f = node(c, A11Y_FIGURE, "image", c->line);
                f->has_alt = f->decorative = b->alt.len != 0;
            } else {
                inlines(build, &cell->content, c);
            }
            if (c->line >= 0) line = c->line;
        }
        if (!b->origin.len) row->line = line;
    }
}

static void paragraph(const Builder *build, A11yNode *out, bool omit_empty) {
    A11yNode *p = leaf(out, A11Y_PARAGRAPH, "paragraph", build->block);
    inlines(build, &build->block->inlines, p);
    if (omit_empty && !p->nchildren) {
        a11y_node_free(p);
        --out->nchildren;
    }
}

static void code(const Builder *build, StrView label, A11yNode *out) {
    const MepmlBlock *b = build->block;
    bool show_code = true, show_results = true;
    mepml_code_exports(build->doc, b, &show_code, &show_results, SV_LIT("both"));
    if (show_code) {
        A11yNode *c = leaf(out, A11Y_CODE, "code", b);
        add_text(c, str_view(&b->code), c->line);
    }
    if (!show_results) return;
    if (!b->result_format.len || sv_eq_cstr(str_view(&b->result_format), "terminal")) {
        Str text = STR_INIT, image = STR_INIT;
        for (size_t i = 0; i < b->result_lines.len; ++i) {
            StrView line = str_view(&b->result_lines.items[i]);
            if (!mepml_result_image_path(line, &image, NULL)) {
                str_append(&text, line);
                str_append(&text, SV_LIT("\n"));
            }
        }
        if (text.len) {
            A11yNode *r = leaf(out, A11Y_CODE, "results", b);
            if (!b->origin.len && b->result_line_start >= 0) r->line = b->result_line_start;
            add_text(r, str_view(&text), r->line);
        }
        str_free(&image);
        str_free(&text);
    }
    for (size_t i = 0; i < b->result_images.len; ++i) {
        const MepmlLineText *image = &b->result_images.items[i];
        const char *tag = mepml_is_video_path(str_view(&image->text)) ? "video" : "image";
        A11yNode *f = figure(out, b, tag, image->line);
        if (i + 1 == b->result_images.len) caption(build, label, f);
    }
}

static void abstract(const Builder *build, A11yNode *out) {
    const MepmlBlock *b = build->block;
    A11yNode *s = leaf(out, A11Y_SECTION, "abstract", b);
    A11yNode *h = leaf(s, A11Y_HEADING, "abstract-title", b);
    h->level = 2;
    add_text(h, SV_LIT("Abstract"), h->line);
    MepmlInlinesList paragraphs = {0};
    mepml_abstract_paragraphs(b, &paragraphs);
    for (size_t i = 0; i < paragraphs.len; ++i)
        inlines(build, &paragraphs.items[i], leaf(s, A11Y_PARAGRAPH, "paragraph", b));
    mepml_inlines_list_free(&paragraphs);
}

static void bibliography(const Builder *build, A11yNode *out) {
    const MepmlBlock *b = build->block;
    if (!build->doc->cite_order.len) return;
    A11yNode *s = leaf(out, A11Y_SECTION, "bibliography", b);
    A11yNode *h = leaf(s, A11Y_HEADING, "bibliography-title", b);
    h->level = 2;
    add_text(h, SV_LIT("References"), h->line);
    A11yNode *l = leaf(s, A11Y_LIST, "list", b);
    size_t number = 0;
    for (size_t i = 0; i < build->doc->cite_order.len; ++i) {
        const StrView key = str_view(&build->doc->cite_order.items[i]);
        const MepmlCitation *cite = mepml_document_citation(build->doc, key);
        if (!cite) continue;
        A11yNode *item = leaf(l, A11Y_LIST_ITEM, "list-item", b);
        A11yNode *label = node(item, A11Y_LABEL, NULL, -1);
        Str mark = STR_INIT;
        str_appendf(&mark, "[%zu]", ++number);
        add_text(label, str_view(&mark), item->line);
        str_free(&mark);
        MepmlBibEntryParts entry = {0};
        mepml_bib_entry(cite, &entry);
        add_text(item, str_view(&entry.lead), item->line);
        add_text(item, str_view(&entry.title), item->line);
        add_text(item, str_view(&entry.rest), item->line);
        mepml_bib_entry_parts_free(&entry);
    }
}

static A11yNode *box(const Builder *build, A11yNode *out) {
    const MepmlBlock *b = build->block;
    A11yNode *section = leaf(out, A11Y_SECTION, "box", b);
    A11yNode *title = leaf(section, A11Y_PARAGRAPH, "box-title", b);
    Str label = STR_INIT;
    mepml_box_label(str_view(&b->keyword), &label);
    add_text(title, str_view(&label), title->line);
    str_free(&label);
    if (b->caption_inlines.len) add_text(title, SV_LIT(": "), title->line);
    inlines(build, &b->caption_inlines, title);
    if (b->inlines.len) paragraph(build, section, false);
    return section;
}

void mepml_accessibility(const MepmlDocument *doc, A11yDocument *out) {
    a11y_document_init(out);
    str_set(&out->format, SV_LIT("mepml"));
    str_set(&out->title, str_view(&doc->title));
    mepml_document_language(doc, &out->lang);
    out->root.role = A11Y_DOCUMENT;

    StrList labels = {0};
    MepmlBools hidden = {0};
    mepml_block_labels(doc, &labels);
    mepml_export_hidden(doc, &hidden);
    // A section is the last child of its parent until it closes. Its
    // address stays valid while only descendants are being appended.
    A11yNode **sections = NULL;
    size_t depth = 1, capacity = 0;
    sections = array_grow_(sections, &capacity, depth, sizeof(*sections));
    sections[0] = &out->root;
    for (size_t i = 0; i < doc->blocks.len; ++i) {
        if (hidden.items[i]) continue;
        const MepmlBlock *b = &doc->blocks.items[i];
        const Builder build = {doc, b};
        const StrView label = str_view(&labels.items[i]);
        A11yNode *parent = sections[depth - 1];
        switch (b->kind) {
            case MEPML_BLOCK_HEADING: {
                A11yNode *h = leaf(parent, A11Y_HEADING, "heading", b);
                h->level = b->level;
                inlines(&build, &b->inlines, h);
                break;
            }
            case MEPML_BLOCK_PARAGRAPH:
            case MEPML_BLOCK_COMMAND: paragraph(&build, parent, true); break;
            case MEPML_BLOCK_MATH_BLOCK: {
                A11yNode *f = leaf(parent, A11Y_FORMULA, "math-block", b);
                str_set(&f->alt, str_view(&b->alt));
                f->has_alt = b->alt.len != 0;
                add_spoken(f, str_view(&b->code), f->line);
                caption(&build, label, f);
                break;
            }
            case MEPML_BLOCK_IMAGE:
            case MEPML_BLOCK_VIDEO:
            case MEPML_BLOCK_SVG: {
                const char *tag = b->kind == MEPML_BLOCK_SVG ? "svg" : b->kind == MEPML_BLOCK_VIDEO ? "video" : "image";
                caption(&build, label, figure(parent, b, tag, -1));
                break;
            }
            case MEPML_BLOCK_HTML: {
                A11yDocument html;
                a11y_from_html(str_view(&b->code), &html);
                A11yNode *h = leaf(parent, A11Y_GROUP, "html", b);
                str_set(&h->summary, str_view(&b->alt));
                h->children = html.root.children;
                h->nchildren = html.root.nchildren;
                h->children_cap = html.root.children_cap;
                html.root.children = NULL;
                html.root.nchildren = html.root.children_cap = 0;
                a11y_document_free(&html);
                caption(&build, label, h);
                if (!h->nchildren) {
                    a11y_node_free(h);
                    --parent->nchildren;
                }
                break;
            }
            case MEPML_BLOCK_CODE: code(&build, label, parent); break;
            case MEPML_BLOCK_TABLE: table(&build, label, parent); break;
            case MEPML_BLOCK_LIST: list(&build, parent); break;
            case MEPML_BLOCK_ABSTRACT: abstract(&build, parent); break;
            case MEPML_BLOCK_SLIDE_BEGIN:
                depth = 1;
                sections = array_grow_(sections, &capacity, depth + 1, sizeof(*sections));
                sections[depth++] = leaf(&out->root, A11Y_SECTION, "slide", b);
                break;
            case MEPML_BLOCK_SLIDE_END: depth = 1; break;
            case MEPML_BLOCK_BOX_BEGIN: {
                A11yNode *section = box(&build, parent);
                if (!b->box_closed) {
                    sections = array_grow_(sections, &capacity, depth + 1, sizeof(*sections));
                    sections[depth++] = section;
                }
                break;
            }
            case MEPML_BLOCK_BOX_END:
                if (depth > 1 && sv_eq_cstr(str_view(&parent->tag), "box")) --depth;
                break;
            case MEPML_BLOCK_BIBLIOGRAPHY: bibliography(&build, parent); break;
            case MEPML_BLOCK_CALLOUT:
            case MEPML_BLOCK_RULE:
            case MEPML_BLOCK_TABLE_OF_CONTENTS:
            case MEPML_BLOCK_COMMENT:
            case MEPML_BLOCK_META:
            case MEPML_BLOCK_IMPORT:
            case MEPML_BLOCK_CITATION:
            case MEPML_BLOCK_DEFINE:
            case MEPML_BLOCK_RAW:
            case MEPML_BLOCK_LAYOUT_BEGIN:
            case MEPML_BLOCK_LAYOUT_END: break;
        }
    }
    free(sections);
    free(hidden.items);
    strlist_free(&labels);
}
