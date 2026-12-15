#include "a11y_html.h"

#include <ctype.h>
#include <stdlib.h>

#include "html_doc.h"

static StrView attr(const DomNode *node, const char *name) {
    const Str *value = dom_attr(node, name);
    return value ? str_view(value) : sv_make(NULL, 0);
}

static bool blank(StrView text) {
    for (size_t i = 0; i < text.len; ++i)
        if (!isspace((unsigned char)text.ptr[i])) return false;
    return true;
}

static void raw_text(const DomNode *node, Str *out) {
    if (node->type == DOM_TEXT) {
        str_append(out, str_view(&node->text));
        return;
    }
    for (size_t i = 0; i < node->children.len; ++i) raw_text(node->children.items[i], out);
}

// Keep leading and trailing collapsed spaces so adjacent inline runs stay separated.
static void collapse(StrView text, Str *out) {
    for (size_t i = 0; i < text.len; ++i) {
        const char c = text.ptr[i];
        if (!isspace((unsigned char)c)) str_append_n(out, &c, 1);
        else if (!out->len || out->ptr[out->len - 1] != ' ') str_append_cstr(out, " ");
    }
}

static void make_node(A11yNode *out, A11yRole role, const DomNode *node) {
    out->role = role;
    str_set(&out->tag, str_view(&node->tag));
    str_set(&out->lang, attr(node, "lang"));
}

static void walk(const DomNode *node, A11yNode *out);

static void children(const DomNode *node, A11yNode *out) {
    for (size_t i = 0; i < node->children.len; ++i) walk(node->children.items[i], out);
}

static A11yNode *tagged_child(A11yNode *out, A11yRole role, const DomNode *node) {
    A11yNode *child = a11y_node_push(out);
    make_node(child, role, node);
    return child;
}

static A11yNode *text_child(A11yNode *out) {
    A11yNode *child = a11y_node_push(out);
    child->role = A11Y_TEXT;
    return child;
}

static void clear_formula_text(A11yNode *formula) {
    size_t kept = 0;
    for (size_t i = 0; i < formula->nchildren; ++i) {
        A11yNode *child = &formula->children[i];
        if (child->role == A11Y_TEXT) a11y_node_free(child);
        else formula->children[kept++] = *child;
    }
    formula->nchildren = kept;
}

static void formula(const DomNode *node, A11yNode *out) {
    A11yNode *result = tagged_child(out, A11Y_FORMULA, node);
    for (const DomNode *a = node; a && !result->alt.len; a = a->parent) {
        if (a != node && !sv_eq_cstr(attr(a, "role"), "math")) break;
        str_set(&result->alt, attr(a, "aria-label"));
    }
    result->has_alt = result->alt.len != 0;
    Str raw = STR_INIT;
    raw_text(node, &raw);
    if (!blank(str_view(&raw))) collapse(str_view(&raw), &text_child(result)->text);
    for (size_t i = 0; i < node->children.len; ++i) {
        const DomNode *caption = node->children.items[i];
        if (caption->type != DOM_ELEMENT || !sv_eq_cstr(dom_node_class(caption), "caption")) continue;
        clear_formula_text(result);
        str_clear(&raw);
        for (size_t j = 0; j < node->children.len; ++j)
            if (j != i) raw_text(node->children.items[j], &raw);
        collapse(str_view(&raw), &text_child(result)->text);
        children(caption, tagged_child(result, A11Y_CAPTION, caption));
    }
    str_free(&raw);
}

static void table(const DomNode *node, A11yNode *out) {
    for (size_t i = 0; i < node->children.len; ++i) {
        const DomNode *child = node->children.items[i];
        if (child->type != DOM_ELEMENT) continue;
        const StrView tag = str_view(&child->tag);
        if (sv_eq_cstr(tag, "caption")) {
            children(child, tagged_child(out, A11Y_CAPTION, child));
        } else if (sv_eq_cstr(tag, "tr")) {
            A11yNode *row = tagged_child(out, A11Y_ROW, child);
            for (size_t j = 0; j < child->children.len; ++j) {
                const DomNode *cell = child->children.items[j];
                if (cell->type != DOM_ELEMENT) continue;
                const StrView cell_tag = str_view(&cell->tag);
                const bool header = sv_eq_cstr(cell_tag, "th");
                if (!header && !sv_eq_cstr(cell_tag, "td")) continue;
                A11yNode *item = tagged_child(row, header ? A11Y_HEADER_CELL : A11Y_CELL, cell);
                if (header) str_set(&item->scope, sv_eq_cstr(attr(cell, "scope"), "row") ? SV_LIT("row") : SV_LIT("column"));
                children(cell, item);
            }
        } else {
            table(child, out);
        }
    }
}

static bool tag_in(StrView tag, const char *const *names, size_t count) {
    for (size_t i = 0; i < count; ++i)
        if (sv_eq_cstr(tag, names[i])) return true;
    return false;
}

static void block(const DomNode *node, A11yNode *out, bool section) {
    A11yNode group;
    a11y_node_init(&group);
    make_node(&group, section ? A11Y_SECTION : A11Y_PARAGRAPH, node);
    children(node, &group);
    if (group.nchildren) {
        bool flatten = false;
        if (!section) {
            for (size_t i = 0; i < group.nchildren; ++i) {
                const A11yRole role = group.children[i].role;
                if (role != A11Y_TEXT && role != A11Y_LINK) {
                    flatten = true;
                    break;
                }
            }
        }
        if (flatten) {
            for (size_t i = 0; i < group.nchildren; ++i) *a11y_node_push(out) = group.children[i];
            group.nchildren = 0;
        } else {
            *a11y_node_push(out) = group;
            return;
        }
    }
    a11y_node_free(&group);
}

static void walk(const DomNode *node, A11yNode *out) {
    if (node->type == DOM_TEXT) {
        if (!node->text.len) return;
        A11yNode *last = out->nchildren ? &out->children[out->nchildren - 1] : NULL;
        // Collapse each DOM text node independently, including at inline boundaries.
        Str text = STR_INIT;
        collapse(str_view(&node->text), &text);
        if (last && last->role == A11Y_TEXT) {
            str_append(&last->text, str_view(&text));
            str_free(&text);
        } else {
            text_child(out)->text = text;
        }
        return;
    }
    if (node->type != DOM_ELEMENT) {
        children(node, out);
        return;
    }
    static const char *const skipped[] = {"script", "style", "head", "template", "noscript"};
    static const char *const sections[] = {"section", "article", "aside", "nav"};
    static const char *const blocks[] = {"div", "figure", "body", "html", "main", "header", "footer", "li", "dl", "dt", "dd"};
    const StrView tag = str_view(&node->tag);
    if (tag_in(tag, skipped, sizeof(skipped) / sizeof(skipped[0])) ||
        sv_eq_cstr(attr(node, "aria-hidden"), "true") || dom_attr(node, "hidden")) return;
    const StrView role = attr(node, "role");
    const bool heading = tag.len == 2 && tag.ptr[0] == 'h' && tag.ptr[1] >= '1' && tag.ptr[1] <= '6';
    if (heading || sv_eq_cstr(role, "heading")) {
        A11yNode *item = tagged_child(out, A11Y_HEADING, node);
        const Str *level = dom_attr(node, "aria-level");
        const int number = heading ? tag.ptr[1] - '0' : level && level->ptr ? atoi(level->ptr) : 0;
        item->level = number < 1 ? 1 : number > 6 ? 6 : number;
        children(node, item);
    } else if (sv_eq_cstr(tag, "img") || sv_eq_cstr(role, "img")) {
        A11yNode *item = tagged_child(out, A11Y_FIGURE, node);
        const Str *label = dom_attr(node, "aria-label");
        if (!label) label = dom_attr(node, "alt");
        item->has_alt = label != NULL;
        if (label) str_set(&item->alt, str_view(label));
        item->decorative = sv_eq_cstr(role, "presentation") || sv_eq_cstr(role, "none") ||
                           (label && blank(str_view(label)));
    } else if (sv_eq_cstr(tag, "math") || sv_eq_cstr(role, "math")) {
        formula(node, out);
    } else if (sv_eq_cstr(tag, "p")) {
        const bool caption = sv_eq_cstr(dom_node_class(node), "caption");
        children(node, tagged_child(out, caption ? A11Y_CAPTION : A11Y_PARAGRAPH, node));
    } else if (sv_eq_cstr(tag, "figcaption") || sv_eq_cstr(tag, "caption") ||
               (sv_eq_cstr(tag, "div") && sv_eq_cstr(dom_node_class(node), "caption"))) {
        children(node, tagged_child(out, A11Y_CAPTION, node));
    } else if (sv_eq_cstr(tag, "ul") || sv_eq_cstr(tag, "ol")) {
        A11yNode *list = tagged_child(out, A11Y_LIST, node);
        size_t number = 0;
        for (size_t i = 0; i < node->children.len; ++i) {
            const DomNode *child = node->children.items[i];
            if (child->type != DOM_ELEMENT || !sv_eq_cstr(str_view(&child->tag), "li")) continue;
            A11yNode *item = tagged_child(list, A11Y_LIST_ITEM, child);
            A11yNode *label = a11y_node_push(item);
            label->role = A11Y_LABEL;
            A11yNode *text = text_child(label);
            if (sv_eq_cstr(tag, "ol")) str_appendf(&text->text, "%zu.", ++number);
            else str_set(&text->text, SV_LIT("\xE2\x80\xA2"));
            children(child, item);
        }
    } else if (sv_eq_cstr(tag, "table")) {
        A11yNode *item = tagged_child(out, A11Y_TABLE, node);
        StrView summary = attr(node, "aria-description");
        if (!summary.len) summary = attr(node, "summary");
        str_set(&item->summary, summary);
        table(node, item);
    } else if (sv_eq_cstr(tag, "blockquote")) {
        children(node, tagged_child(out, A11Y_QUOTE, node));
    } else if (sv_eq_cstr(tag, "pre")) {
        A11yNode *item = tagged_child(out, A11Y_CODE, node);
        Str raw = STR_INIT;
        raw_text(node, &raw);
        const size_t start = raw.len && raw.ptr[0] == '\n' ? 1 : 0;
        str_set(&text_child(item)->text, sv_sub(str_view(&raw), start, raw.len - start));
        str_free(&raw);
    } else if (sv_eq_cstr(tag, "a")) {
        A11yNode *item = tagged_child(out, A11Y_LINK, node);
        const Str *label = dom_attr(node, "aria-label");
        item->has_alt = label != NULL;
        if (label) str_set(&item->alt, str_view(label));
        children(node, item);
    } else if (tag_in(tag, sections, sizeof(sections) / sizeof(sections[0]))) {
        block(node, out, true);
    } else if (sv_eq_cstr(tag, "br")) {
        str_set(&text_child(out)->text, SV_LIT(" "));
    } else if (tag_in(tag, blocks, sizeof(blocks) / sizeof(blocks[0]))) {
        block(node, out, false);
    } else {
        children(node, out);
    }
}

static void head(const DomNode *node, A11yDocument *doc) {
    if (node->type != DOM_ELEMENT && !node->children.len) return;
    const StrView tag = str_view(&node->tag);
    if (sv_eq_cstr(tag, "html") && !doc->lang.len) str_set(&doc->lang, attr(node, "lang"));
    if (sv_eq_cstr(tag, "title") && !doc->title.len) {
        Str raw = STR_INIT;
        Str title = STR_INIT;
        raw_text(node, &raw);
        collapse(str_view(&raw), &title);
        str_set(&doc->title, sv_trim(str_view(&title)));
        str_free(&title);
        str_free(&raw);
    }
    if (sv_eq_cstr(tag, "body")) return;
    for (size_t i = 0; i < node->children.len; ++i) head(node->children.items[i], doc);
}

void a11y_from_html_dom(const DomNode *root, A11yDocument *out) {
    a11y_document_init(out);
    str_set(&out->format, SV_LIT("html"));
    out->root.role = A11Y_DOCUMENT;
    if (root) {
        head(root, out);
        walk(root, &out->root);
    }
}

void a11y_from_html(StrView html, A11yDocument *out) {
    HtmlDoc parsed;
    html_doc_init(&parsed);
    html_parse(html, &parsed, true, false);
    a11y_from_html_dom(parsed.root, out);
    html_doc_free(&parsed);
}
