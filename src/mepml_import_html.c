// HTML -> mepml (mepml_convert.h's FromHtml). See mepml_import.h.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/umap.h"
#include "html_doc.h"
#include "mepml_convert_format.h"
#include "mepml_doc.h"
#include "mepml_import.h"
#include "mepml_import_internal.h"

static StrView sv_of(const Str *s) { return sv_make(s->ptr, s->len); }
#define SV(lit) sv_from_cstr(lit)

typedef struct HtmlFootnote {
    Str href, text;
} HtmlFootnote;

typedef struct HtmlReader {
    MepmlImportOutput out;
    ARRAY(HtmlFootnote) footnotes;  // "#fn1" -> rendered mepml
    StrList citations;              // \citation blocks from a bibliography's data-bib-*
    StrList html_result_sources;    // html_result_sources(), in document order
    size_t next_html_result;
    // The SVG and HTML blocks mepml's export wrote, from the source text in
    // document order.
    StrList markup_sources;
    size_t next_markup;
    ImSegs pending;               // inline content met at block level
    const DomNode *skip_node;     // a box's title, read already
} HtmlReader;

static StrView attr(const DomNode *n, const char *name) {
    const Str *v = dom_attr(n, name);
    return v ? sv_of(v) : sv_make("", 0);
}

static bool tag_is(const DomNode *n, const char *t) { return sv_eq_cstr(sv_of(&n->tag), t); }
static bool is_el(const DomNode *n) { return n->type == DOM_ELEMENT; }

static const Str *footnote_get(const HtmlReader *r, StrView href) {
    for (size_t i = 0; i < r->footnotes.len; i++)
        if (sv_eq(sv_of(&r->footnotes.items[i].href), href)) return &r->footnotes.items[i].text;
    return NULL;
}

static void footnote_put(HtmlReader *r, StrView href, StrView text) {
    for (size_t i = 0; i < r->footnotes.len; i++) {
        if (sv_eq(sv_of(&r->footnotes.items[i].href), href)) {
            str_set(&r->footnotes.items[i].text, text);
            return;
        }
    }
    HtmlFootnote f = {str_from(href), str_from(text)};
    array_push(&r->footnotes, f);
}

// istringstream >> word over the class attribute.
static bool next_word(StrView *rest, StrView *word) {
    size_t i = 0;
    while (i < rest->len && isspace((unsigned char)rest->ptr[i])) i++;
    if (i == rest->len) return false;
    size_t j = i;
    while (j < rest->len && !isspace((unsigned char)rest->ptr[j])) j++;
    *word = sv_sub(*rest, i, j - i);
    *rest = sv_tail(*rest, j);
    return true;
}

static bool has_class(const DomNode *n, const char *cls) {
    StrView rest = attr(n, "class"), w;
    while (next_word(&rest, &w))
        if (sv_eq_cstr(w, cls)) return true;
    return false;
}

static void text_of(const DomNode *n, Str *o) {
    if (n->type == DOM_TEXT) {
        str_append(o, sv_of(&n->text));
        return;
    }
    for (size_t i = 0; i < n->children.len; i++) text_of(n->children.items[i], o);
}

static void collapse(StrView s, Str *o) {
    bool sp = false;
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (im_is_sp(c)) {
            sp = true;
            continue;
        }
        if (sp) str_push(o, ' ');
        sp = false;
        str_push(o, c);
    }
    if (sp) str_push(o, ' ');
}

// Trim(Collapse(TextOf(n))), replacing *o.
static void trimmed_text(const DomNode *n, Str *o) {
    Str t = STR_INIT, c = STR_INIT;
    text_of(n, &t);
    collapse(sv_of(&t), &c);
    str_set(o, im_trim(sv_of(&c)));
    str_free(&t);
    str_free(&c);
}

static const DomNode *child(const DomNode *n, const char *tag) {
    for (size_t i = 0; i < n->children.len; i++) {
        const DomNode *c = n->children.items[i];
        if (is_el(c) && tag_is(c, tag)) return c;
    }
    return NULL;
}

// An <img>'s src, or a <video>'s: its own, else its first <source>'s.
static StrView video_or_image_src(const DomNode *n) {
    StrView src = attr(n, "src");
    if (src.len > 0 || !tag_is(n, "video")) return src;
    for (size_t i = 0; i < n->children.len; i++) {
        const DomNode *c = n->children.items[i];
        if (is_el(c) && tag_is(c, "source") && attr(c, "src").len > 0) return attr(c, "src");
    }
    return src;
}

// "Figure 3: x" / "Table 1: x" -> "x" (mepml numbers them itself).
void im_strip_label(ImSegs *segs) {
    for (size_t i = 0; i < segs->len; i++) {
        ImSeg *s = &segs->items[i];
        if (s->kind != MEPML_IMPORT_TEXT) break;
        StrView t0 = sv_of(&s->text);
        size_t a = 0;
        while (a < t0.len && t0.ptr[a] == ' ') a++;
        if (a == t0.len) continue;
        Str t = str_from(sv_tail(t0, a));
        static const char *const kLabels[] = {"Figure ", "Table "};
        for (int l = 0; l < 2; l++) {
            if (!sv_starts_with(sv_of(&t), SV(kLabels[l]))) continue;
            size_t k = strlen(kLabels[l]);
            while (k < t.len && isdigit((unsigned char)t.ptr[k])) ++k;
            if (k < t.len && t.ptr[k] == ':') {
                Str n = str_from(im_trim(sv_tail(sv_of(&t), k + 1)));
                if (t.ptr[t.len - 1] == ' ') str_push(&n, ' ');
                str_free(&s->text);
                s->text = n;
            }
        }
        str_free(&t);
        break;
    }
}

static void html_inl(HtmlReader *r, const DomNode *n, const ImFmt *f0, ImSegs *segs);

static void html_inl_children(HtmlReader *r, const DomNode *n, const ImFmt *f, ImSegs *segs) {
    for (size_t i = 0; i < n->children.len; i++) html_inl(r, n->children.items[i], f, segs);
}

static void html_inl_of(HtmlReader *r, const DomNode *n, ImSegs *segs) {
    ImFmt f;
    im_fmt_init(&f);
    html_inl_children(r, n, &f, segs);
}

static void push_footnote(ImSegs *segs, const Str *text) {
    ImSeg *s = im_segs_push(segs);
    s->kind = MEPML_IMPORT_FOOTNOTE;
    s->text = str_from(sv_of(text));
}

static void apply_style(StrView style, ImFmt *f) {
    // getline(ss, decl, ';')
    size_t start = 0;
    while (start < style.len) {
        size_t end = sv_find_char(style, ';', start);
        if (end == SV_NPOS) end = style.len;
        const StrView decl = sv_sub(style, start, end - start);
        start = end + 1;
        const size_t colon = sv_find_char(decl, ':', 0);
        if (colon == SV_NPOS) continue;
        Str prop = STR_INIT;
        im_lower(im_trim(sv_sub(decl, 0, colon)), &prop);
        const StrView val = im_trim(sv_tail(decl, colon + 1));
        Str v0 = str_from(val);  // (a C string for atof / atoi)
        if (sv_eq_cstr(sv_of(&prop), "color")) {
            str_set(&f->color, val);
        } else if (sv_eq_cstr(sv_of(&prop), "font-family")) {
            const size_t comma = sv_find_char(val, ',', 0);
            str_set(&f->font, im_trim(comma == SV_NPOS ? val : sv_sub(val, 0, comma)));
        } else if (sv_eq_cstr(sv_of(&prop), "font-size")) {
            double v = atof(str_cstr(&v0));
            if (sv_find(val, SV("px"), 0) != SV_NPOS) v *= 0.75;
            if (v > 0) {
                char buf[16];
                snprintf(buf, sizeof buf, "%g", v);
                str_set(&f->size, SV(buf));
            }
        } else if (sv_eq_cstr(sv_of(&prop), "text-decoration") && sv_find(val, SV("underline"), 0) != SV_NPOS) {
            f->u = true;
        } else if (sv_eq_cstr(sv_of(&prop), "text-decoration") && sv_find(val, SV("line-through"), 0) != SV_NPOS) {
            f->s = true;
        } else if (sv_eq_cstr(sv_of(&prop), "font-weight") && (sv_eq_cstr(val, "bold") || atoi(str_cstr(&v0)) >= 600)) {
            f->b = true;
        } else if (sv_eq_cstr(sv_of(&prop), "font-style") && sv_eq_cstr(val, "italic")) {
            f->i = true;
        }
        str_free(&v0);
        str_free(&prop);
    }
}

static void html_inl(HtmlReader *r, const DomNode *n, const ImFmt *f0, ImSegs *segs) {
    if (n->type == DOM_TEXT) {
        Str t = STR_INIT;
        collapse(sv_of(&n->text), &t);
        if (t.len > 0) {
            ImSeg *s = im_segs_push(segs);
            s->text = t;
            im_fmt_copy(&s->f, f0);
        }
        return;
    }
    if (n->type != DOM_ELEMENT) return;
    if (tag_is(n, "script") || tag_is(n, "style") || tag_is(n, "template")) return;
    if (tag_is(n, "br")) {
        im_segs_push(segs)->kind = MEPML_IMPORT_BREAK;
        return;
    }
    if (tag_is(n, "math")) {
        ImSeg *s = im_segs_push(segs);
        s->kind = sv_eq_cstr(attr(n, "display"), "1") ? MEPML_IMPORT_DISPLAY_MATH : MEPML_IMPORT_MATH;
        text_of(n, &s->text);
        return;
    }
    if (tag_is(n, "code") || tag_is(n, "kbd") || tag_is(n, "samp") || tag_is(n, "tt")) {
        ImSeg *s = im_segs_push(segs);
        s->kind = MEPML_IMPORT_CODE;
        text_of(n, &s->text);
        im_fmt_copy(&s->f, f0);
        return;
    }
    if (tag_is(n, "img")) {
        ImSeg *s = im_segs_push(segs);
        s->text = str_from(attr(n, "alt").len == 0 ? attr(n, "src") : attr(n, "alt"));
        im_fmt_copy(&s->f, f0);
        str_set(&s->f.link, attr(n, "src"));
        return;
    }
    if (tag_is(n, "input")) {
        Str type = STR_INIT;
        im_lower(attr(n, "type"), &type);
        if (sv_eq_cstr(sv_of(&type), "checkbox")) im_segs_push_text(segs, SV(dom_has_attr(n, "checked") ? "[x] " : "[ ] "), NULL);
        str_free(&type);
        return;
    }
    if (tag_is(n, "sup") && has_class(n, "fnref")) {
        const DomNode *a = child(n, "a");
        const StrView href = a ? attr(a, "href") : sv_make("", 0);
        const Str *fn = footnote_get(r, href);
        if (fn) {
            push_footnote(segs, fn);
            return;
        }
    }
    if (tag_is(n, "a") && (has_class(n, "footnote-ref") || sv_eq_cstr(attr(n, "role"), "doc-noteref"))) {
        // pandoc's footnote reference
        const Str *fn = footnote_get(r, attr(n, "href"));
        if (fn) {
            push_footnote(segs, fn);
            return;
        }
    }
    ImFmt f;
    im_fmt_init(&f);
    im_fmt_copy(&f, f0);
    if (tag_is(n, "a")) {
        if (attr(n, "data-key").len > 0) {
            ImSeg *s = im_segs_push(segs);
            s->kind = sv_eq_cstr(attr(n, "data-kind"), "citep") ? MEPML_IMPORT_CITE_P : MEPML_IMPORT_CITE;
            s->text = str_from(attr(n, "data-key"));
            im_fmt_free(&f);
            return;
        }
        const StrView href = attr(n, "href");
        if (sv_starts_with(href, SV("#fnref"))) {  // a footnote's back-link
            im_fmt_free(&f);
            return;
        }
        if (href.len > 0 && href.ptr[0] != '#') str_set(&f.link, href);
    }
    if (tag_is(n, "b") || tag_is(n, "strong")) f.b = true;
    else if (tag_is(n, "i") || tag_is(n, "em") || tag_is(n, "cite") || tag_is(n, "var") || tag_is(n, "dfn")) f.i = true;
    else if (tag_is(n, "u")) f.u = true;
    else if (tag_is(n, "s") || tag_is(n, "strike")) f.s = true;
    else if (tag_is(n, "del")) f.del = true;
    else if (tag_is(n, "ins")) f.ins = true;
    else if (tag_is(n, "mark")) f.mark = true;
    else if (tag_is(n, "sup")) f.sup = true;
    else if (tag_is(n, "sub")) f.sub = true;
    else if (tag_is(n, "small")) f.small = true;
    else if (tag_is(n, "big") || has_class(n, "big")) f.big = true;
    if (has_class(n, "mono")) f.mono = true;
    // mep's own classes (\class(name, ...) is <span class="mep-name">).
    if (tag_is(n, "span")) {
        StrView rest = attr(n, "class"), one;
        while (next_word(&rest, &one))
            if (sv_starts_with(one, SV("mep-")) && !sv_eq_cstr(one, "mep-raw") && !sv_eq_cstr(one, "mep-style") &&
                mepml_is_box_kind_name(sv_tail(one, 4)))
                str_set(&f.cls, sv_tail(one, 4));
    }
    const StrView style = attr(n, "style");
    if (style.len > 0) apply_style(style, &f);
    html_inl_children(r, n, &f, segs);
    im_fmt_free(&f);
}

static bool is_block_tag(StrView t) {
    static const char *const k[] = {"p",    "div",   "section", "article", "main",    "header", "footer",  "nav",     "aside", "h1",
                                    "h2",   "h3",    "h4",      "h5",      "h6",      "ul",     "ol",      "li",      "table", "pre",
                                    "blockquote", "figure", "hr", "dl", "dt", "dd", "body", "html", "head", "form", "address",
                                    "details", "summary", "figcaption", "center"};
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (sv_eq_cstr(t, k[i])) return true;
    return false;
}

static bool is_markup_div(const DomNode *n) { return tag_is(n, "div") && (has_class(n, "mepml-svg") || has_class(n, "mepml-html")); }

// Such a block: its markup as written, and what its wrapper says of it to
// a reader who cannot see it as its \alttext.
static void html_markup(HtmlReader *r, const DomNode *n) {
    if (r->next_markup >= r->markup_sources.len) return;
    mepml_import_add_block(&r->out, sv_of(&r->markup_sources.items[r->next_markup++]), MEPML_IMPORT_BLOCK_FIGURE);
    const StrView label = im_trim(attr(n, "aria-label")), description = im_trim(attr(n, "aria-description"));
    if (label.len > 0) im_attach_alttext(&r->out, label);
    else if (description.len > 0) im_attach_alttext(&r->out, description);
    else if (sv_eq_cstr(attr(n, "aria-hidden"), "true")) mepml_import_attach(&r->out, SV("\\alttext()"));
}

static void html_list(HtmlReader *r, const DomNode *n, int indent, ImItems *items) {
    const bool ordered = tag_is(n, "ol");
    Str start = str_from(attr(n, "start"));
    int number = atoi(str_cstr(&start));
    if (number < 1) number = 1;
    str_free(&start);
    for (size_t i = 0; i < n->children.len; i++) {
        const DomNode *c = n->children.items[i];
        if (!is_el(c) || !tag_is(c, "li")) continue;
        const size_t at = items->len;
        ImItem *it = im_items_push(items);
        it->indent = indent;
        it->ordered = ordered;
        it->number = number++;
        ARRAY(const DomNode *) nested = ARRAY_INIT;
        for (size_t j = 0; j < c->children.len; j++) {
            const DomNode *k = c->children.items[j];
            if (is_el(k) && (tag_is(k, "ul") || tag_is(k, "ol"))) {
                array_push(&nested, k);
                continue;
            }
            if (is_el(k) && tag_is(k, "input")) {
                Str type = STR_INIT;
                im_lower(attr(k, "type"), &type);
                const bool box = sv_eq_cstr(sv_of(&type), "checkbox");
                str_free(&type);
                if (box) {
                    items->items[at].checkbox = dom_has_attr(k, "checked") ? 1 : 0;
                    continue;
                }
            }
            html_inl(r, k, &(ImFmt){0}, &items->items[at].segs);
        }
        for (size_t j = 0; j < nested.len; j++) html_list(r, nested.items[j], indent + 2, items);
        array_free(&nested);
    }
}

typedef struct TableWalk {
    ImRows rows;
    int header;
    ARRAY(MepmlImportAlignment) aligns;
    ImSegs caption;
} TableWalk;

static void table_walk(HtmlReader *r, const DomNode *t, TableWalk *w) {
    for (size_t i = 0; i < t->children.len; i++) {
        const DomNode *c = t->children.items[i];
        if (!is_el(c)) continue;
        if (tag_is(c, "caption")) {
            im_segs_clear(&w->caption);
            html_inl_of(r, c, &w->caption);
        } else if (tag_is(c, "thead") || tag_is(c, "tbody") || tag_is(c, "tfoot")) {
            table_walk(r, c, w);
        } else if (tag_is(c, "tr")) {
            ImRow row = {NULL, 0, 0};
            bool all_th = true;
            size_t col = 0;
            for (size_t j = 0; j < c->children.len; j++) {
                const DomNode *cell = c->children.items[j];
                if (!is_el(cell) || (!tag_is(cell, "td") && !tag_is(cell, "th"))) continue;
                if (!tag_is(cell, "th")) all_th = false;
                html_inl_of(r, cell, im_row_push(&row));
                Str st = STR_INIT, al = STR_INIT;
                im_lower(attr(cell, "style"), &st);
                im_lower(attr(cell, "align"), &al);
                str_push(&st, ' ');
                str_append(&st, sv_of(&al));
                const StrView sv = sv_of(&st);
                const MepmlImportAlignment a = sv_find(sv, SV("center"), 0) != SV_NPOS  ? MEPML_IMPORT_ALIGN_CENTER
                                               : sv_find(sv, SV("right"), 0) != SV_NPOS ? MEPML_IMPORT_ALIGN_RIGHT
                                               : sv_find(sv, SV("left"), 0) != SV_NPOS  ? MEPML_IMPORT_ALIGN_LEFT
                                                                                        : MEPML_IMPORT_ALIGN_DEFAULT;
                while (w->aligns.len <= col) array_push(&w->aligns, MEPML_IMPORT_ALIGN_DEFAULT);
                if (a != MEPML_IMPORT_ALIGN_DEFAULT) w->aligns.items[col] = a;
                ++col;
                str_free(&st);
                str_free(&al);
            }
            if (all_th && (int)w->rows.len == w->header && row.len > 0) ++w->header;
            array_push(&w->rows, row);
        }
    }
}

static void html_table(HtmlReader *r, const DomNode *n) {
    TableWalk w;
    memset(&w, 0, sizeof w);
    table_walk(r, n, &w);
    bool any_align = false;
    for (size_t i = 0; i < w.aligns.len; i++) any_align = any_align || w.aligns.items[i] != MEPML_IMPORT_ALIGN_DEFAULT;
    const bool use = any_align || w.header > 0;
    im_table(&r->out, &w.rows, w.header, use ? w.aligns.items : NULL, use ? w.aligns.len : 0, NULL, sv_make(NULL, 0));
    if (w.caption.len > 0) {
        im_strip_label(&w.caption);
        im_caption(&r->out, &w.caption);
    }
    // What the table shows, for a reader who cannot see it.
    StrView alt = attr(n, "aria-description");
    if (alt.len == 0) alt = attr(n, "summary");
    if (im_trim(alt).len > 0 && w.rows.len > 0) {
        Str c = STR_INIT;
        collapse(alt, &c);
        im_attach_alttext(&r->out, im_trim(sv_of(&c)));
        str_free(&c);
    }
    im_rows_free(&w.rows);
    array_free(&w.aligns);
    im_segs_free(&w.caption);
}

static void html_blocks(HtmlReader *r, const DomNode *n);

typedef struct ResultWalk {
    StrList srcs;
    ImSegs cap;
} ResultWalk;

static void result_walk(HtmlReader *r, const DomNode *t, ResultWalk *w) {
    for (size_t i = 0; i < t->children.len; i++) {
        const DomNode *c = t->children.items[i];
        if (!is_el(c)) continue;
        if (tag_is(c, "img") || tag_is(c, "video")) {
            strlist_push(&w->srcs, video_or_image_src(c));
        } else if (tag_is(c, "figcaption")) {
            im_segs_clear(&w->cap);
            html_inl_of(r, c, &w->cap);
        } else {
            result_walk(r, c, w);
        }
    }
}

typedef struct FigureFind {
    const DomNode *img, *markup;
    ImSegs caption;
} FigureFind;

static void figure_find(HtmlReader *r, const DomNode *t, FigureFind *w) {
    for (size_t i = 0; i < t->children.len; i++) {
        const DomNode *c = t->children.items[i];
        if (!is_el(c)) continue;
        if (is_markup_div(c)) {
            if (!w->markup && !w->img) w->markup = c;
        } else if ((tag_is(c, "img") || tag_is(c, "video")) && !w->img && !w->markup) {
            w->img = c;
        } else if (tag_is(c, "figcaption")) {
            im_segs_clear(&w->caption);
            html_inl_of(r, c, &w->caption);
        } else {
            figure_find(r, c, w);
        }
    }
}

static void html_figure(HtmlReader *r, const DomNode *n) {
    if (has_class(n, "code")) {
        Str lang = STR_INIT, code = STR_INIT;
        StrList results = STRLIST_INIT;
        bool has_results = false, html_results = false;
        for (size_t i = 0; i < n->children.len; i++) {
            const DomNode *c = n->children.items[i];
            if (!is_el(c)) continue;
            if (tag_is(c, "figcaption") && has_class(c, "lang")) {
                Str t = STR_INIT;
                text_of(c, &t);
                str_set(&lang, im_trim(sv_of(&t)));
                str_free(&t);
            }
            if (tag_is(c, "pre") && has_class(c, "results")) {
                has_results = true;
                Str t = STR_INIT;
                text_of(c, &t);
                strlist_free(&results);
                im_split_lines(sv_of(&t), &results);
                str_free(&t);
            } else if (tag_is(c, "div") && has_class(c, "results-html")) {
                // HTML the block produced: its markup as written in the source.
                has_results = true;
                html_results = true;
                strlist_free(&results);
                if (r->next_html_result < r->html_result_sources.len)
                    im_split_lines(sv_of(&r->html_result_sources.items[r->next_html_result++]), &results);
            } else if (tag_is(c, "pre")) {
                str_clear(&code);
                text_of(c, &code);
            }
        }
        StrList keys = STRLIST_INIT, values = STRLIST_INIT;
        if (html_results) {
            strlist_push_cstr(&keys, "results");
            strlist_push_cstr(&values, "html");
        }
        im_code(&r->out, sv_of(&lang), &keys, &values, sv_of(&code));
        if (has_results) im_results(&r->out, &results, SV(html_results ? "html" : ""));
        strlist_free(&keys);
        strlist_free(&values);
        strlist_free(&results);
        str_free(&lang);
        str_free(&code);
        return;
    }
    // The plots a code block printed: every picture in the figure joins
    // that block's results.
    if (has_class(n, "result-images") && r->out.last == MEPML_IMPORT_BLOCK_CODE) {
        ResultWalk w = {STRLIST_INIT, {NULL, 0, 0}};
        result_walk(r, n, &w);
        const bool ok = im_result_images(&r->out, &w.srcs);
        if (ok && w.cap.len > 0) {
            im_strip_label(&w.cap);
            im_caption(&r->out, &w.cap);
        }
        strlist_free(&w.srcs);
        im_segs_free(&w.cap);
        if (ok) return;
    }
    FigureFind w = {NULL, NULL, {NULL, 0, 0}};
    figure_find(r, n, &w);
    if (w.markup) {
        html_markup(r, w.markup);
    } else if (w.img && tag_is(w.img, "video")) {
        // (Its accessible name stands for an alt text; aria-hidden for a decoration.)
        mepml_import_figure(&r->out, video_or_image_src(w.img), attr(w.img, "aria-label"), true, sv_eq_cstr(attr(w.img, "aria-hidden"), "true"));
    } else if (w.img) {
        const StrView role = attr(w.img, "role");
        mepml_import_figure(&r->out, attr(w.img, "src"), attr(w.img, "alt"), false,
                            dom_has_attr(w.img, "alt") && (sv_eq_cstr(role, "presentation") || sv_eq_cstr(role, "none")));
    } else {
        html_blocks(r, n);
        im_segs_free(&w.caption);
        return;
    }
    if (w.caption.len > 0) {
        im_strip_label(&w.caption);
        im_caption(&r->out, &w.caption);
    }
    im_segs_free(&w.caption);
}

static void html_flush(HtmlReader *r) {
    bool any = false;
    for (size_t i = 0; i < r->pending.len; i++)
        any = any || r->pending.items[i].kind != MEPML_IMPORT_TEXT || im_trim(sv_of(&r->pending.items[i].text)).len > 0;
    if (any) im_paragraph(&r->out, &r->pending);
    im_segs_clear(&r->pending);
}

static void add_block(HtmlReader *r, const char *text) { mepml_import_add_block(&r->out, SV(text), MEPML_IMPORT_BLOCK_OTHER); }

static void bibliography_entries(HtmlReader *r, const DomNode *s) {
    for (size_t i = 0; i < s->children.len; i++) {
        const DomNode *k = s->children.items[i];
        if (!is_el(k)) continue;
        if (tag_is(k, "li") && attr(k, "data-key").len > 0) {
            Str fields = STR_INIT;
            for (const UMapNode *kv = umap_first(&k->attrs); kv; kv = kv->next) {
                if (!sv_starts_with(sv_of(&kv->key), SV("data-bib-"))) continue;
                str_append_cstr(&fields, "\n  ");
                str_append(&fields, sv_tail(sv_of(&kv->key), 9));
                str_append_cstr(&fields, " = {");
                im_group_esc(sv_of(&kv->value), &fields);
                str_append_cstr(&fields, "},");
            }
            if (fields.len > 0) str_truncate(&fields, fields.len - 1);
            Str entry = STR_INIT;
            mepml_import_citation_entry(attr(k, "data-key"), sv_of(&fields), &entry);
            strlist_push(&r->citations, sv_of(&entry));
            str_free(&entry);
            str_free(&fields);
        }
        bibliography_entries(r, k);
    }
}

static void html_block_element(HtmlReader *r, const DomNode *c) {
    const StrView t = sv_of(&c->tag);
    if (t.len == 2 && t.ptr[0] == 'h' && t.ptr[1] >= '1' && t.ptr[1] <= '6') {
        if (has_class(c, "title")) {
            Str line = str_from_cstr("//? Title: "), text = STR_INIT;
            trimmed_text(c, &text);
            str_append(&line, sv_of(&text));
            mepml_import_add_metadata(&r->out, sv_of(&line), false);
            str_free(&line);
            str_free(&text);
        } else {
            ImSegs segs = {NULL, 0, 0};
            html_inl_of(r, c, &segs);
            im_heading(&r->out, t.ptr[1] - '0', &segs);
            im_segs_free(&segs);
        }
    } else if (tag_is(c, "p") && (has_class(c, "author") || has_class(c, "date") || has_class(c, "subtitle"))) {
        // pandoc's title block
        const char *key = has_class(c, "author") ? "Author" : has_class(c, "date") ? "Date" : "Subtitle";
        Str line = str_printf("//? %s: ", key), text = STR_INIT;
        trimmed_text(c, &text);
        str_append(&line, sv_of(&text));
        mepml_import_add_metadata(&r->out, sv_of(&line), false);
        str_free(&line);
        str_free(&text);
    } else if (tag_is(c, "p")) {
        ImSegs segs = {NULL, 0, 0};
        html_inl_of(r, c, &segs);
        if (has_class(c, "caption")) {
            im_strip_label(&segs);
            im_caption(&r->out, &segs);
        } else {
            im_paragraph(&r->out, &segs);
        }
        im_segs_free(&segs);
    } else if (tag_is(c, "pre")) {
        Str text = STR_INIT;
        text_of(c, &text);
        if (has_class(c, "results")) {
            StrList lines = STRLIST_INIT;
            im_split_lines(sv_of(&text), &lines);
            im_results(&r->out, &lines, SV(""));
            strlist_free(&lines);
        } else {
            StrView lang = sv_make("", 0);
            const DomNode *code = child(c, "code");
            if (code) {
                StrView rest = attr(code, "class"), cls;
                while (next_word(&rest, &cls))
                    if (sv_starts_with(cls, SV("language-"))) lang = sv_tail(cls, 9);
            }
            im_code(&r->out, lang, NULL, NULL, sv_of(&text));
        }
        str_free(&text);
    } else if (tag_is(c, "ul") || tag_is(c, "ol")) {
        ImItems items = {NULL, 0, 0};
        html_list(r, c, 0, &items);
        im_list(&r->out, &items);
        im_items_free(&items);
    } else if (tag_is(c, "table")) {
        html_table(r, c);
    } else if (tag_is(c, "figure")) {
        html_figure(r, c);
    } else if (is_markup_div(c)) {
        html_markup(r, c);
    } else if (tag_is(c, "img")) {
        mepml_import_figure(&r->out, attr(c, "src"), attr(c, "alt"), false, false);
    } else if (tag_is(c, "video")) {
        mepml_import_figure(&r->out, video_or_image_src(c), attr(c, "aria-label"), true, sv_eq_cstr(attr(c, "aria-hidden"), "true"));
    } else if (tag_is(c, "hr")) {
        add_block(r, "---");
    } else if (tag_is(c, "blockquote")) {
        ImSegs segs = {NULL, 0, 0};
        html_inl_of(r, c, &segs);
        im_callout(&r->out, SV("NOTE"), &segs);
        im_segs_free(&segs);
    } else if (tag_is(c, "nav") && has_class(c, "toc")) {
        add_block(r, "\\toc");
    } else if (tag_is(c, "div") && mepml_is_box_kind_name(attr(c, "data-kind")) &&
               (mepml_find_box_kind(attr(c, "data-kind")) || has_class(c, "mbox"))) {
        // mep's own boxes: the title paragraph, then the content, read as blocks.
        ImSegs title = {NULL, 0, 0};
        const DomNode *title_p = NULL;
        for (size_t i = 0; i < c->children.len; i++) {
            const DomNode *k = c->children.items[i];
            if (is_el(k) && has_class(k, "mbox-title")) title_p = k;
        }
        if (title_p) {
            for (size_t i = 0; i < title_p->children.len; i++) {
                const DomNode *k = title_p->children.items[i];
                if (is_el(k) && has_class(k, "mbox-name")) {
                    im_segs_clear(&title);
                    html_inl_of(r, k, &title);
                }
            }
        }
        im_box_open(&r->out, attr(c, "data-kind"), &title);
        im_segs_free(&title);
        const DomNode *outer = r->skip_node;
        r->skip_node = title_p;
        html_blocks(r, c);
        r->skip_node = outer;
        html_flush(r);
        add_block(r, ")");
    } else if (tag_is(c, "div") && has_class(c, "mtabs")) {
        // mep's own tabs: each label the title of the panel after it.
        html_flush(r);
        add_block(r, "\\tabs(");
        Str title = STR_INIT;
        for (size_t i = 0; i < c->children.len; i++) {
            const DomNode *k = c->children.items[i];
            if (!is_el(k) || tag_is(k, "input")) continue;
            if (has_class(k, "mtab-label")) {
                trimmed_text(k, &title);
                continue;
            }
            if (!has_class(k, "mtab")) {
                html_blocks(r, k);
                html_flush(r);
                continue;
            }
            if (title.len == 0) str_set(&title, attr(k, "data-title"));
            Str open = str_from_cstr("\\tab(");
            str_append(&open, sv_of(&title));
            str_push(&open, ',');
            mepml_import_add_block(&r->out, sv_of(&open), MEPML_IMPORT_BLOCK_OTHER);
            str_free(&open);
            str_clear(&title);
            html_blocks(r, k);
            html_flush(r);
            add_block(r, ")");
        }
        str_free(&title);
        add_block(r, ")");
    } else if (tag_is(c, "div") && has_class(c, "mcols")) {
        // mep's own columns: each column's content, read as blocks.
        html_flush(r);
        add_block(r, "\\columns(");
        for (size_t i = 0; i < c->children.len; i++) {
            const DomNode *k = c->children.items[i];
            if (!is_el(k)) continue;
            if (!has_class(k, "mcol")) {
                html_blocks(r, k);
                html_flush(r);
                continue;
            }
            const StrView width = attr(k, "data-width");
            bool pct = width.len > 0;
            for (size_t j = 0; j < width.len; j++)
                if (!isdigit((unsigned char)width.ptr[j])) pct = false;
            Str open = str_from_cstr("\\column(");
            if (pct) {
                str_append(&open, width);
                str_append_cstr(&open, "%,");
            }
            mepml_import_add_block(&r->out, sv_of(&open), MEPML_IMPORT_BLOCK_OTHER);
            str_free(&open);
            html_blocks(r, k);
            html_flush(r);
            add_block(r, ")");
        }
        add_block(r, ")");
    } else if ((tag_is(c, "section") || tag_is(c, "div")) && has_class(c, "abstract")) {
        // mep's own and pandoc's: a title element, then paragraphs.
        ARRAY(ImSegs) paras = ARRAY_INIT;
        for (size_t i = 0; i < c->children.len; i++) {
            const DomNode *k = c->children.items[i];
            if (!is_el(k) || has_class(k, "abstract-title")) continue;
            ImSegs p = {NULL, 0, 0};
            html_inl_of(r, k, &p);
            array_push(&paras, p);
        }
        im_abstract(&r->out, paras.items, paras.len);
        for (size_t i = 0; i < paras.len; i++) im_segs_free(&paras.items[i]);
        array_free(&paras);
    } else if (tag_is(c, "section") && has_class(c, "footnotes")) {
        // folded into the \fn{} they belong to
    } else if (tag_is(c, "section") && has_class(c, "bibliography")) {
        bibliography_entries(r, c);
        add_block(r, "\\bibliography");
    } else if (tag_is(c, "div") && has_class(c, "callout")) {
        Str kind = str_from_cstr("NOTE");
        ImSegs body = {NULL, 0, 0};
        for (size_t i = 0; i < c->children.len; i++) {
            const DomNode *k = c->children.items[i];
            if (is_el(k) && has_class(k, "callout-title")) {
                Str title = STR_INIT;
                text_of(k, &title);
                str_set(&kind, im_trim(sv_of(&title)));
                str_free(&title);
                continue;
            }
            html_inl(r, k, &(ImFmt){0}, &body);
        }
        im_callout(&r->out, sv_of(&kind), &body);
        im_segs_free(&body);
        str_free(&kind);
    } else if (tag_is(c, "div") && has_class(c, "math-display")) {
        Str tex = STR_INIT;
        ImSegs cap = {NULL, 0, 0};
        for (size_t i = 0; i < c->children.len; i++) {
            const DomNode *k = c->children.items[i];
            if (is_el(k) && tag_is(k, "math")) {
                str_clear(&tex);
                text_of(k, &tex);
            } else if (is_el(k) && has_class(k, "caption")) {
                im_segs_clear(&cap);
                html_inl_of(r, k, &cap);
            }
        }
        mepml_import_math(&r->out, sv_of(&tex));
        if (attr(c, "aria-label").len > 0) im_attach_alttext(&r->out, attr(c, "aria-label"));
        if (cap.len > 0) im_caption(&r->out, &cap);
        im_segs_free(&cap);
        str_free(&tex);
    } else if (tag_is(c, "dl")) {
        for (size_t i = 0; i < c->children.len; i++) {
            const DomNode *k = c->children.items[i];
            if (!is_el(k)) continue;
            ImSegs segs = {NULL, 0, 0};
            html_inl_of(r, k, &segs);
            if (tag_is(k, "dt"))
                for (size_t j = 0; j < segs.len; j++) segs.items[j].f.b = true;
            im_paragraph(&r->out, &segs);
            im_segs_free(&segs);
        }
    } else {
        html_blocks(r, c);
    }
}

static void html_blocks(HtmlReader *r, const DomNode *n) {
    for (size_t i = 0; i < n->children.len; i++) {
        const DomNode *c = n->children.items[i];
        if (c == r->skip_node) continue;
        if (c->type == DOM_TEXT) {
            html_inl(r, c, &(ImFmt){0}, &r->pending);
            continue;
        }
        if (c->type != DOM_ELEMENT) continue;
        const StrView t = sv_of(&c->tag);
        if (!is_block_tag(t) && !sv_eq_cstr(t, "img") && !sv_eq_cstr(t, "video")) {
            html_inl(r, c, &(ImFmt){0}, &r->pending);
            continue;
        }
        html_flush(r);
        if (sv_eq_cstr(t, "head") || sv_eq_cstr(t, "script") || sv_eq_cstr(t, "style")) continue;
        html_block_element(r, c);
        html_flush(r);
    }
    html_flush(r);
}

static void collect_footnotes(HtmlReader *r, const DomNode *n) {
    for (size_t i = 0; i < n->children.len; i++) {
        const DomNode *c = n->children.items[i];
        if (!is_el(c)) continue;
        if (tag_is(c, "li") && sv_starts_with(attr(c, "id"), SV("fn"))) {
            ImSegs segs = {NULL, 0, 0};
            html_inl_of(r, c, &segs);
            im_coalesce(&segs);
            Str rendered = STR_INIT;
            im_render(&segs, &rendered);
            Str t = str_from(im_trim(sv_of(&rendered)));
            for (size_t k = 0; k < t.len; k++)
                if (t.ptr[k] == '\n') t.ptr[k] = ' ';
            Str key = str_from_cstr("#");
            str_append(&key, attr(c, "id"));
            footnote_put(r, sv_of(&key), sv_of(&t));
            str_free(&key);
            str_free(&t);
            str_free(&rendered);
            im_segs_free(&segs);
        }
        collect_footnotes(r, c);
    }
}

// The markup inside each wrapper div of the given classes (the HTML a code
// block produced, or an SVG / HTML block), in document order: read from the
// source text itself, matching nested divs, so it comes back exactly as
// written.
static void html_result_sources(StrView html, const char *const *classes, size_t class_count, StrList *out) {
    Str low = STR_INIT;
    im_lower(html, &low);
    const StrView lower = sv_of(&low);
    size_t at = 0;
    for (;;) {
        size_t best = SV_NPOS;
        for (size_t i = 0; i < class_count; i++) {
            const size_t f = sv_find(lower, SV(classes[i]), at);
            if (f < best) best = f;
        }
        at = best;
        if (at == SV_NPOS) break;
        // rfind("<div", at): the last "<div" starting at or before `at`.
        size_t open = SV_NPOS;
        for (size_t p = (at + 4 <= lower.len ? at : (lower.len >= 4 ? lower.len - 4 : 0)) + 1; p-- > 0;) {
            if (p + 4 <= lower.len && memcmp(lower.ptr + p, "<div", 4) == 0) {
                open = p;
                break;
            }
        }
        const size_t gt = sv_find_char(lower, '>', at);
        if (open == SV_NPOS || gt == SV_NPOS) break;
        int depth = 1;
        size_t k = gt + 1, end = SV_NPOS;
        while (depth > 0) {
            const size_t o = sv_find(lower, SV("<div"), k), c = sv_find(lower, SV("</div"), k);
            if (c == SV_NPOS) break;
            if (o != SV_NPOS && o < c) {
                ++depth;
                k = o + 4;
            } else {
                if (--depth == 0) end = c;
                k = c + 5;
            }
        }
        if (end == SV_NPOS) break;
        StrView inner = sv_sub(html, gt + 1, end - gt - 1);
        while (inner.len > 0 && (inner.ptr[0] == '\n' || inner.ptr[0] == '\r')) inner = sv_tail(inner, 1);
        while (inner.len > 0 && (inner.ptr[inner.len - 1] == '\n' || inner.ptr[inner.len - 1] == '\r' || inner.ptr[inner.len - 1] == ' '))
            inner.len--;
        strlist_push(out, inner);
        at = end;
    }
    str_free(&low);
}

void mepml_from_html(StrView html_in, Str *result) {
    Str html = STR_INIT;
    mepml_convert_strip_notice(html_in, &html);
    HtmlDoc dom;
    html_doc_init(&dom);
    // The reader walks tags, attributes and text; the CSS cascade was most of the import.
    html_parse(sv_of(&html), &dom, true, false);
    HtmlReader r;
    memset(&r, 0, sizeof r);
    static const char *const kResults[] = {"results-html"};
    static const char *const kMarkup[] = {"mepml-svg", "mepml-html"};
    html_result_sources(sv_of(&html), kResults, 1, &r.html_result_sources);
    html_result_sources(sv_of(&html), kMarkup, 2, &r.markup_sources);
    if (dom.root) {
        collect_footnotes(&r, dom.root);
        html_blocks(&r, dom.root);
        const bool has_title = mepml_import_has_metadata(&r.out, SV("//? Title:"), false);
        if (!has_title && im_trim(sv_of(&dom.title)).len > 0) {
            Str line = str_from_cstr("//? Title: ");
            str_append(&line, im_trim(sv_of(&dom.title)));
            mepml_import_add_metadata(&r.out, sv_of(&line), true);
            str_free(&line);
        }
        // The page's language (<html lang>), unless its own header names one.
        const bool has_lang = mepml_import_has_metadata(&r.out, SV("//? lang:"), true) || mepml_import_has_metadata(&r.out, SV("//? language:"), true);
        for (size_t i = 0; i < dom.root->children.len; i++) {
            const DomNode *c = dom.root->children.items[i];
            if (!has_lang && is_el(c) && tag_is(c, "html") && im_trim(attr(c, "lang")).len > 0) {
                Str line = str_from_cstr("//? Lang: ");
                str_append(&line, im_trim(attr(c, "lang")));
                mepml_import_add_metadata(&r.out, sv_of(&line), false);
                str_free(&line);
            }
        }
        for (size_t i = 0; i < r.citations.len; i++) strlist_push(&r.out.blocks, sv_of(&r.citations.items[i]));
        mepml_import_assemble(&r.out, result);
    }
    for (size_t i = 0; i < r.footnotes.len; i++) {
        str_free(&r.footnotes.items[i].href);
        str_free(&r.footnotes.items[i].text);
    }
    array_free(&r.footnotes);
    strlist_free(&r.citations);
    strlist_free(&r.html_result_sources);
    strlist_free(&r.markup_sources);
    im_segs_free(&r.pending);
    mepml_import_output_free(&r.out);
    html_doc_free(&dom);
    str_free(&html);
}
